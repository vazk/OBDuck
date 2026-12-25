#!/usr/bin/env python3
"""Record a sniffing session at the car, one capture file per phase.

    python3 tools/sniff_session.py --list
    python3 tools/sniff_session.py --out ~/obduck-captures/ap-session-1
    python3 tools/sniff_session.py --out ~/obduck-captures/ap-session-1 --phases 2,4-7

The Hub stays listen-only; this tool only reads its SLCAN port. It walks the phases
below, one at a time: it prints what to do, waits for Enter, logs frames to
`NN-slug.log` in `candump -l` format with host wall-clock timestamps until Enter is
pressed again, asks for a note, and records start, end, frame count and note in
`session.json` and `notes.md`. The phases are designed so that a diff against phase
00 attributes every new frame to one Accessport action, and so that the one that
matters most, the Accessport identifying the car, is captured on its own.

`tools/classify_tester.py` reads the directory afterwards. The directory must be
outside any git work tree, because the files hold the car's identity.
"""

import argparse
import datetime
import json
import os
import sys
import threading
import time

TOOLS_DIR = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS_DIR)

from can_monitor import monitor  # noqa: E402
from obduck_schema import candump  # noqa: E402

FORMAT = "obduck/sniff-session/v1"
INTERFACE = "slcan0"
SESSION_FILE = "session.json"
NOTES_FILE = "notes.md"

ACCESSPORT_QUESTIONS = [
    ("model", "Accessport model (e.g. AP3-SUB-003)"),
    ("firmware", "Accessport firmware"),
    ("map", "installed map name"),
    ("logging_type", "Tune > Show Custom Features > Logging Type (K-Line or CAN)"),
]


class Phase:
    def __init__(self, number, slug, engine, do, learn):
        self.number = number
        self.slug = slug
        self.engine = engine
        self.do = do
        self.learn = learn

    @property
    def filename(self):
        return "{0:02d}-{1}.log".format(self.number, self.slug)


PHASES = [
    Phase(0, "ign-on-no-ap", "off",
          "Ignition on, engine off, Accessport unplugged. Touch nothing.",
          "The ECU's broadcast set. Every later phase is diffed against this."),
    Phase(1, "idle-no-ap", "idle",
          "Engine idling, Accessport unplugged.",
          "The broadcast set under load, and that nothing uses 0x7E0/0x7E8 without a tester."),
    Phase(2, "ap-boot", "off",
          "Engine off. Start logging first, THEN plug the Accessport in and let it reach its menu. Touch nothing. "
          "In the note, say whether it showed Identify Vehicle or went straight to the menu, and roughly how long it took.",
          "Identify Vehicle: the SSM AA/EA init with the ECU ID, OBD 09 02/09 04, or something else. The most useful file; "
          "its first exchange is what the emulator must answer before anything else."),
    Phase(3, "ap-menu-idle", "off",
          "Leave the Accessport at its main menu.",
          "Whether it polls in the background with no gauge shown."),
    Phase(4, "gauges-rpm-engine-off", "off",
          "Open the gauge screen with RPM only.",
          "Request shape and rate for one parameter."),
    Phase(5, "gauges-rpm-idle", "idle",
          "Start the engine. Same single RPM gauge.",
          "Values change, so the decode can be checked against a known RPM."),
    Phase(6, "gauges-many", "idle",
          "Add throttle, MAP, coolant, knock correction, DAM and AF learning to the gauge list.",
          "Multi-frame ISO-TP, extended 0xFFxxxx addresses versus standard ones, how the rate falls."),
    Phase(7, "gauges-rev", "rev",
          "Same gauge list. 5 s idle, 5 s rising gently to 2000 rpm, 5 s steady, 5 s back to idle. Neutral, parking brake on.",
          "The clip the emulator will play."),
    Phase(8, "datalog", "idle",
          "Engine idling. Start an Accessport datalog, wait 20 s, stop it.",
          "Whether logging differs from gauges in rate, parameter set or continuous mode."),
    Phase(9, "read-dtc", "off",
          "Engine off. Troubleshooting > read codes.",
          "The DTC path: SSM A8 on 0x8E../0xAE.., or OBD mode 03/07."),
    Phase(10, "reset", "off",
          "Reset ECU / clear codes. This wipes learned fuel and knock tables; the car relearns.",
          "The first write: SSM B8 (an ECU reset writes address 0x000060) or OBD 04."),
    Phase(11, "ap-unplug", "off",
          "Keep logging. Unplug the Accessport and wait 30 s.",
          "Whether the ECU says or does anything on disconnect."),
    Phase(12, "ap-boot-again", "off",
          "Start logging, then plug the Accessport in a second time.",
          "Whether identification is deterministic. Two samples beat one."),
]


def inside_git_work_tree(path):
    current = os.path.abspath(os.path.expanduser(path))
    while True:
        if os.path.exists(os.path.join(current, ".git")):
            return True
        parent = os.path.dirname(current)
        if parent == current:
            return False
        current = parent


def select_phases(spec, phases=PHASES):
    """`2,4-7` → the phases with those numbers. None → all of them."""
    if spec is None:
        return list(phases)
    wanted = set()
    for part in spec.split(","):
        part = part.strip()
        if not part:
            continue
        if "-" in part:
            low, high = part.split("-", 1)
            wanted.update(range(int(low), int(high) + 1))
        else:
            wanted.add(int(part))
    selected = [phase for phase in phases if phase.number in wanted]
    unknown = wanted - set(phase.number for phase in selected)
    if unknown:
        raise ValueError("no such phase: {0}".format(", ".join(str(number) for number in sorted(unknown))))
    return selected


def format_phase_list(phases=PHASES):
    lines = []
    for phase in phases:
        lines.append("{0:2d}  {1:<24} engine {2:<5} {3}".format(phase.number, phase.slug, phase.engine, phase.do))
        lines.append("    {0:<24}              -> {1}".format("", phase.learn))
    return "\n".join(lines)


# ---------------------------------------------------------------------------
# Recording. Pure enough to run against a fake serial port in the tests.
# ---------------------------------------------------------------------------


class FrameSink:
    """Writes candump lines to a file and keeps the counts the summary prints."""

    def __init__(self, path):
        self.path = path
        self.frames = 0
        self.ids = {}
        self.bells = 0
        self.malformed = 0
        self.version = None
        self._handle = open(path, "w", encoding="ascii")

    def add(self, frame):
        self._handle.write(frame.format_line() + "\n")
        self.frames += 1
        self.ids[frame.frame_id] = self.ids.get(frame.frame_id, 0) + 1

    def close(self):
        self._handle.close()


def open_channel(port, bitrate, sleep=time.sleep):
    """Close any open channel, ask the version, set the rate and open. `O`, not `L`: in
    mode 0 the Hub is listen-only either way, and `O` is what the common tools send."""
    port.reset_input_buffer()
    port.write(b"C\r")
    sleep(0.1)
    port.write(b"V\r")
    port.write(monitor.BITRATE_CODES[bitrate].encode() + b"\r")
    port.write(b"O\r")


def close_channel(port):
    try:
        port.write(b"C\r")
    except Exception:
        pass


def record(port, stop_event, sink, clock=time.time):
    """Read the SLCAN stream into `sink` until `stop_event` is set."""
    splitter = monitor.LineSplitter()
    while not stop_event.is_set():
        data = port.read(4096)
        if not data:
            continue
        now_us = int(clock() * 1000000)
        for kind, line in splitter.feed(data):
            if kind == "bell":
                sink.bells += 1
                continue
            if kind == "garbage":
                sink.malformed += 1
                continue
            if not line:
                continue
            parsed = monitor.parse_frame_line(line)
            if parsed is not None:
                if parsed["remote"]:
                    continue
                sink.add(candump.Frame(now_us, INTERFACE, parsed["id"], parsed["extended"], parsed["data"]))
                continue
            if line[0:1] == b"V" and len(line) == 5:
                sink.version = line[1:].decode("ascii", "replace")
            else:
                sink.malformed += 1


# ---------------------------------------------------------------------------
# The session.
# ---------------------------------------------------------------------------


def now_iso(clock=time.time):
    return datetime.datetime.fromtimestamp(clock(), datetime.timezone.utc).isoformat(timespec="seconds")


class Session:
    def __init__(self, out_dir, port_path, bitrate, open_port, ask, say=print, clock=time.time, sleep=time.sleep):
        self.out_dir = os.path.abspath(os.path.expanduser(out_dir))
        self.port_path = port_path
        self.bitrate = bitrate
        self.open_port = open_port
        self.ask = ask
        self.say = say
        self.clock = clock
        self.sleep = sleep
        self.data = None

    @property
    def session_path(self):
        return os.path.join(self.out_dir, SESSION_FILE)

    def load_or_create(self):
        if inside_git_work_tree(self.out_dir):
            raise ValueError("{0} is inside a git work tree; captures hold the car's identity".format(self.out_dir))
        os.makedirs(self.out_dir, exist_ok=True)
        if os.path.exists(self.session_path):
            with open(self.session_path, "r", encoding="utf-8") as handle:
                self.data = json.load(handle)
            if self.data.get("format") != FORMAT:
                raise ValueError("{0} is not a {1} file".format(self.session_path, FORMAT))
            self.say("resuming {0}: {1} phase(s) recorded".format(self.session_path, len(self.data["phases"])))
        else:
            self.data = {
                "format": FORMAT,
                "started_at": now_iso(self.clock),
                "port": self.port_path,
                "bitrate": self.bitrate,
                "hub_slcan_version": None,
                "accessport": {},
                "phases": [],
            }
            self.save()

    def save(self):
        with open(self.session_path, "w", encoding="utf-8") as handle:
            json.dump(self.data, handle, indent=2)
            handle.write("\n")

    def note_line(self, text):
        with open(os.path.join(self.out_dir, NOTES_FILE), "a", encoding="utf-8") as handle:
            handle.write(text + "\n")

    def ask_accessport(self):
        if self.data["accessport"]:
            return
        self.say("Read these off the Accessport itself. Enter leaves a field unknown.")
        for key, question in ACCESSPORT_QUESTIONS:
            answer = self.ask("  {0}: ".format(question)).strip()
            self.data["accessport"][key] = answer or "unknown"
        self.save()
        self.note_line("# Sniff session {0}\n\nAccessport: {1}\n".format(
            self.data["started_at"],
            ", ".join("{0} {1}".format(key, value) for key, value in self.data["accessport"].items()),
        ))

    def run(self, phases, skip_questions=False):
        self.load_or_create()
        if not skip_questions:
            self.ask_accessport()
        for phase in phases:
            outcome = self.run_phase(phase)
            if outcome == "quit":
                self.say("stopped; run again with --phases to continue")
                return 1
        self.say("done: {0}".format(self.out_dir))
        self.say("next: python3 tools/classify_tester.py {0}".format(self.out_dir))
        return 0

    def run_phase(self, phase):
        self.say("")
        self.say("== phase {0:02d} {1}, engine {2} ==".format(phase.number, phase.slug, phase.engine))
        self.say("do:    " + phase.do)
        self.say("learn: " + phase.learn)
        existing = os.path.join(self.out_dir, phase.filename)
        if os.path.exists(existing):
            self.say("note:  {0} exists and will be overwritten".format(phase.filename))
        answer = self.ask("Enter to start logging, s to skip, q to quit: ").strip().lower()
        if answer == "q":
            return "quit"
        if answer == "s":
            self.say("skipped")
            return "skipped"

        port = self.open_port(self.port_path)
        sink = FrameSink(existing)
        stop_event = threading.Event()
        started_at = now_iso(self.clock)
        started = self.clock()
        try:
            open_channel(port, self.bitrate, self.sleep)
            worker = threading.Thread(target=record, args=(port, stop_event, sink, self.clock), daemon=True)
            worker.start()
            self.ask("Logging {0} ... Enter to stop: ".format(phase.filename))
            stop_event.set()
            worker.join(timeout=5.0)
        finally:
            close_channel(port)
            try:
                port.close()
            except Exception:
                pass
            sink.close()
        ended = self.clock()
        duration = max(ended - started, 0.0)

        if sink.version and not self.data["hub_slcan_version"]:
            self.data["hub_slcan_version"] = sink.version
        self.say("{0} frames in {1:.1f} s across {2} ID(s){3}{4}".format(
            sink.frames,
            duration,
            len(sink.ids),
            "" if not sink.bells else ", {0} BELL(s)".format(sink.bells),
            "" if not sink.malformed else ", {0} malformed line(s)".format(sink.malformed),
        ))
        if sink.frames == 0:
            self.say("no frames: check the port, the bitrate and that the ignition is on")
        note = self.ask("Note for this phase (Enter for none): ").strip()

        record_entry = {
            "number": phase.number,
            "slug": phase.slug,
            "file": phase.filename,
            "engine": phase.engine,
            "started_at": started_at,
            "ended_at": now_iso(self.clock),
            "duration_s": round(duration, 1),
            "frames": sink.frames,
            "ids": len(sink.ids),
            "bells": sink.bells,
            "malformed": sink.malformed,
            "note": note,
        }
        self.data["phases"] = [item for item in self.data["phases"] if item["file"] != phase.filename]
        self.data["phases"].append(record_entry)
        self.data["phases"].sort(key=lambda item: item["number"])
        self.save()
        self.note_line("- {0} phase {1:02d} {2}: {3} frames, {4:.1f} s. {5}".format(
            started_at, phase.number, phase.slug, sink.frames, duration, note or "(no note)"
        ))
        return "recorded"


# ---------------------------------------------------------------------------
# Entry point.
# ---------------------------------------------------------------------------


def find_port(serial_module, say=print):
    for path in monitor.candidate_ports():
        if monitor.probe_is_slcan(serial_module, path):
            return path
    say("no port answered the SLCAN version query; is the Hub plugged in? Use --port.")
    return None


def default_out_dir(clock=time.time):
    stamp = datetime.datetime.fromtimestamp(clock()).strftime("%Y-%m-%d")
    return os.path.join("~", "obduck-captures", "ap-session-" + stamp)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--list", action="store_true", help="print the phases and exit")
    parser.add_argument("--out", default=None, help="session directory, outside any git work tree (default ~/obduck-captures/ap-session-<date>)")
    parser.add_argument("--port", help="the Hub's SLCAN port (default: probe /dev/cu.usbmodem* and /dev/ttyACM*)")
    parser.add_argument("--bitrate", type=int, default=500000, choices=sorted(monitor.BITRATE_CODES))
    parser.add_argument("--phases", help="which phases to run, e.g. 2,4-7 (default all)")
    parser.add_argument("--skip-questions", action="store_true", help="do not ask for the Accessport's details")
    arguments = parser.parse_args(argv)

    if arguments.list:
        print(format_phase_list())
        return 0
    try:
        phases = select_phases(arguments.phases)
    except ValueError as error:
        parser.error(str(error))
    out_dir = arguments.out or default_out_dir()
    if inside_git_work_tree(out_dir):
        parser.error("{0} is inside a git work tree; captures hold the car's identity. Use --out.".format(out_dir))

    try:
        import serial  # noqa: F401  pyserial, installed with python-can[serial] or miniterm
    except ImportError:
        parser.error("pyserial is not installed: python3 -m pip install pyserial")
    port_path = arguments.port or find_port(serial)
    if port_path is None:
        return 2

    def open_port(path):
        return serial.Serial(path, 115200, timeout=0.1)

    session = Session(out_dir, port_path, arguments.bitrate, open_port, input)
    try:
        return session.run(phases, arguments.skip_questions)
    except (KeyboardInterrupt, EOFError):
        print("\ninterrupted; the phases recorded so far are in {0}".format(session.out_dir))
        return 1


if __name__ == "__main__":
    sys.exit(main())
