#!/usr/bin/env python3
"""Bench monitor for the Hub: live CAN traffic from its SLCAN port, in a browser page.

    python3 tools/can_monitor/monitor.py
    python3 tools/can_monitor/monitor.py --slcan /dev/cu.usbmodemXXXX1 --log /dev/cu.usbmodemXXXX3

It opens http://127.0.0.1:8765/ in the default browser; --no-browser only prints the address.

A DEVELOPMENT TOOL, not the Console. It reads the Hub's two step-1 USB interfaces: the SLCAN
port (D-038), which it opens at a fixed bitrate, and the development log port, whose status
line it shows. It never sends a transmit command. The Hub refuses them in this build anyway,
but a monitor that only listens cannot be the reason a frame reached the car.

Decoding is the user's, on the page: an ID, a byte range and a scale. Nothing here knows
which frame carries what on the 2014 STI - that is MVP-PLAN.md step 2's output, and the
committed DBC is a placeholder. A decode typed into this page is a candidate, shown as one.

Needs pyserial (`pip install pyserial`, or `pip install "python-can[serial]"`). Everything
else is the standard library.
"""

import argparse
import glob
import json
import os
import re
import sys
import threading
import time
import webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

PAGE_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "page.html")

BELL = 0x07
CR = 0x0D

# LAWICEL S-codes, as the Hub's slcan component numbers them.
BITRATE_CODES = {
    10000: "S0",
    20000: "S1",
    50000: "S2",
    100000: "S3",
    125000: "S4",
    250000: "S5",
    500000: "S6",
    800000: "S7",
    1000000: "S8",
}

HEX_DIGITS = set(b"0123456789ABCDEFabcdef")

# A byte that changed within this many seconds is highlighted on the page.
CHANGE_HIGHLIGHT_SECONDS = 1.0
# An ID not seen for this long is shown as stale.
STALE_SECONDS = 2.0


# ---------------------------------------------------------------------------
# LAWICEL parsing. Pure functions; tools/tests/test_can_monitor.py covers them.
# ---------------------------------------------------------------------------


def _is_hex(data):
    return len(data) > 0 and all(byte in HEX_DIGITS for byte in data)


def parse_frame_line(line):
    """Parses one received-frame line, without its CR.

    Returns a dict with id, extended, remote, dlc and data, or None when the line is not a
    well-formed frame. A 4-digit timestamp after the data is accepted and returned.
    """
    if not line:
        return None
    kind = chr(line[0])
    if kind not in "tTrR":
        return None
    extended = kind in "TR"
    remote = kind in "rR"
    id_digits = 8 if extended else 3
    if len(line) < 1 + id_digits + 1:
        return None
    id_text = line[1 : 1 + id_digits]
    dlc_text = line[1 + id_digits : 2 + id_digits]
    if not _is_hex(id_text) or dlc_text not in (b"0", b"1", b"2", b"3", b"4", b"5", b"6", b"7", b"8"):
        return None
    frame_id = int(id_text, 16)
    if frame_id > (0x1FFFFFFF if extended else 0x7FF):
        return None
    dlc = int(dlc_text)
    data_digits = 0 if remote else dlc * 2
    body = line[2 + id_digits :]
    if len(body) == data_digits:
        timestamp = None
    elif len(body) == data_digits + 4 and _is_hex(body[data_digits:]):
        timestamp = int(body[data_digits:], 16)
    else:
        return None
    data_text = body[:data_digits]
    if data_digits and not _is_hex(data_text):
        return None
    return {
        "id": frame_id,
        "extended": extended,
        "remote": remote,
        "dlc": dlc,
        "data": bytes.fromhex(data_text.decode("ascii")) if data_digits else b"",
        "timestamp": timestamp,
    }


class LineSplitter:
    """Splits the SLCAN byte stream into events. A BELL is an event on its own: LAWICEL
    sends it without a CR."""

    MAX_LINE = 64

    def __init__(self):
        self._buffer = bytearray()
        self._overlong = False

    def feed(self, data):
        events = []
        for byte in data:
            if byte == BELL:
                events.append(("bell", b""))
                continue
            if byte == CR:
                if self._overlong:
                    events.append(("garbage", b""))
                else:
                    events.append(("line", bytes(self._buffer)))
                self._buffer.clear()
                self._overlong = False
                continue
            if byte == 0x0A:
                continue
            if len(self._buffer) >= self.MAX_LINE:
                self._overlong = True
                continue
            self._buffer.append(byte)
        return events


STATUS_FIELDS = re.compile(
    r"can mode (?P<mode>\w+), tx gate (?P<gate>\w+), channel (?P<channel>[\w -]+?), "
    r"rx (?P<rx>\d+), dropped (?P<dropped>\d+), refused tx (?P<refused>\d+), "
    r"errors\s*(?P<errors>[\w -]*?), slcan host (?P<host>\w+)"
    r"(?:, last reset (?P<reset>[\w -]+))?\s*$"
)


def parse_status_line(text):
    """Reads the Hub's 10-second status line (fw_hub/main/hub_main.cpp). None if it is not
    one. Tolerates the older form without `last reset`."""
    match = STATUS_FIELDS.search(text)
    if match is None:
        return None
    fields = match.groupdict()
    errors = fields["errors"].strip()
    return {
        "mode": fields["mode"],
        "tx_gate": fields["gate"],
        "channel": fields["channel"].strip(),
        "rx": int(fields["rx"]),
        "dropped": int(fields["dropped"]),
        "refused_tx": int(fields["refused"]),
        "errors": errors if errors else "none",
        "slcan_host": fields["host"],
        "last_reset": (fields["reset"] or "").strip() or None,
    }


def describe_status_flags(value):
    names = []
    if value & 0x04:
        names.append("error warning")
    if value & 0x08:
        names.append("data overrun")
    if value & 0x20:
        names.append("error passive")
    if value & 0x80:
        names.append("bus error")
    return names


# ---------------------------------------------------------------------------
# State shared between the reader threads and the HTTP handler.
# ---------------------------------------------------------------------------


class MonitorState:
    def __init__(self, bitrate):
        self.lock = threading.Lock()
        self.bitrate = bitrate
        self.started = time.time()
        self.slcan_port = None
        self.slcan_state = "searching"
        self.slcan_detail = ""
        self.version = None
        self.serial = None
        self.log_port = None
        self.log_state = "searching"
        self.hub_status = None
        self.hub_status_at = None
        self.log_tail = []
        self.flags = None
        self.flags_at = None
        self.valid_frames = 0
        self.malformed_lines = 0
        self.bells = 0
        self.ids = {}
        self._rate_window = []

    def record_frame(self, frame, now):
        self.valid_frames += 1
        self._rate_window.append(now)
        key = ("X" if frame["extended"] else "S") + format(frame["id"], "X")
        entry = self.ids.get(key)
        if entry is None:
            entry = {
                "key": key,
                "id": frame["id"],
                "extended": frame["extended"],
                "count": 0,
                "first_seen": now,
                "last_seen": now,
                "data": b"",
                "dlc": 0,
                "remote": False,
                "changed_at": [0.0] * 8,
                "times": [],
            }
            self.ids[key] = entry
        old = entry["data"]
        new = frame["data"]
        for index in range(len(new)):
            if index >= len(old) or old[index] != new[index]:
                if entry["count"] > 0:
                    entry["changed_at"][index] = now
        entry["data"] = new
        entry["dlc"] = frame["dlc"]
        entry["remote"] = frame["remote"]
        entry["count"] += 1
        entry["last_seen"] = now
        entry["times"].append(now)

    def snapshot(self):
        now = time.time()
        with self.lock:
            cutoff = now - 1.0
            self._rate_window = [t for t in self._rate_window if t >= cutoff]
            ids = []
            for entry in self.ids.values():
                entry["times"] = [t for t in entry["times"] if t >= now - 2.0]
                ids.append(
                    {
                        "key": entry["key"],
                        "id": entry["id"],
                        "id_hex": format(entry["id"], "08X" if entry["extended"] else "03X"),
                        "extended": entry["extended"],
                        "count": entry["count"],
                        "rate_hz": round(len(entry["times"]) / 2.0, 1),
                        "dlc": entry["dlc"],
                        "remote": entry["remote"],
                        "data": list(entry["data"]),
                        "changed": [
                            (now - t) < CHANGE_HIGHLIGHT_SECONDS for t in entry["changed_at"][: entry["dlc"]]
                        ],
                        "age_s": round(now - entry["last_seen"], 2),
                        "stale": (now - entry["last_seen"]) > STALE_SECONDS,
                    }
                )
            ids.sort(key=lambda item: (item["extended"], item["id"]))
            return {
                "now": now,
                "uptime_s": round(now - self.started, 1),
                "bitrate": self.bitrate,
                "slcan": {
                    "port": self.slcan_port,
                    "state": self.slcan_state,
                    "detail": self.slcan_detail,
                    "version": self.version,
                    "serial": self.serial,
                },
                "log": {"port": self.log_port, "state": self.log_state, "tail": self.log_tail[-12:]},
                "hub_status": self.hub_status,
                "hub_status_age_s": round(now - self.hub_status_at, 1) if self.hub_status_at else None,
                "flags": self.flags,
                "flags_age_s": round(now - self.flags_at, 1) if self.flags_at else None,
                "valid_frames": self.valid_frames,
                "frames_per_s": len(self._rate_window),
                "malformed_lines": self.malformed_lines,
                "bells": self.bells,
                "ids": ids,
            }


# ---------------------------------------------------------------------------
# Port discovery and the two reader threads.
# ---------------------------------------------------------------------------


def candidate_ports():
    return sorted(glob.glob("/dev/cu.usbmodem*") + glob.glob("/dev/ttyACM*"))


def probe_is_slcan(serial_module, path):
    """Sends LAWICEL `V` to a closed port and reads the answer, the way the Console's probe
    does (app_console/src/serial/slcan_identification.ts). The log port ignores input."""
    try:
        port = serial_module.Serial(path, 115200, timeout=0.3)
    except Exception:
        return False
    try:
        port.reset_input_buffer()
        port.write(b"C\rV\r")
        deadline = time.time() + 0.8
        data = b""
        while time.time() < deadline:
            data += port.read(256)
            if re.search(rb"V[0-9A-Fa-f]{4}\r", data):
                return True
        return False
    finally:
        port.close()


def discover(serial_module, state, args):
    """Returns (slcan_path, log_path); either may be None."""
    slcan_path = args.slcan
    log_path = args.log
    if slcan_path and log_path:
        return slcan_path, log_path
    ports = candidate_ports()
    if slcan_path is None:
        for path in ports:
            if path == log_path:
                continue
            if probe_is_slcan(serial_module, path):
                slcan_path = path
                break
    if log_path is None and slcan_path is not None:
        # The Hub's ports differ only in their last digit: interface 0 is SLCAN, 2 is log.
        base = slcan_path[:-1]
        for path in ports:
            if path != slcan_path and path.startswith(base):
                log_path = path
                break
    return slcan_path, log_path


def slcan_thread(serial_module, state, args):
    while True:
        with state.lock:
            state.slcan_state = "searching"
        path, log_path = discover(serial_module, state, args)
        with state.lock:
            if log_path and state.log_port is None:
                state.log_port = log_path
        if path is None:
            with state.lock:
                state.slcan_detail = "no port answered the SLCAN version query; is the Hub plugged in?"
            time.sleep(1.0)
            continue
        try:
            port = serial_module.Serial(path, 115200, timeout=0.1)
        except Exception as error:
            with state.lock:
                state.slcan_state = "error"
                state.slcan_detail = str(error)
            time.sleep(1.0)
            continue

        splitter = LineSplitter()
        try:
            with state.lock:
                state.slcan_port = path
                state.slcan_state = "opening"
                state.slcan_detail = ""
            port.reset_input_buffer()
            port.write(b"C\r")
            time.sleep(0.1)
            port.write(b"V\rN\r")
            port.write(BITRATE_CODES[args.bitrate].encode() + b"\r")
            # `O`, not `L`: in mode 0 the Hub runs listen-only either way, and `O` is what
            # the common tools send, so this exercises the same path they do.
            port.write(b"O\r")
            with state.lock:
                state.slcan_state = "open"
            last_flags_query = 0.0
            while True:
                now = time.time()
                if now - last_flags_query > 2.0:
                    port.write(b"F\r")
                    last_flags_query = now
                data = port.read(4096)
                if not data:
                    continue
                now = time.time()
                with state.lock:
                    for kind, line in splitter.feed(data):
                        if kind == "bell":
                            state.bells += 1
                            continue
                        if kind == "garbage":
                            state.malformed_lines += 1
                            continue
                        if not line:
                            continue
                        frame = parse_frame_line(line)
                        if frame is not None:
                            state.record_frame(frame, now)
                            continue
                        lead = chr(line[0])
                        if lead == "V" and len(line) == 5:
                            state.version = line[1:].decode("ascii", "replace")
                        elif lead == "N" and len(line) == 5:
                            state.serial = line[1:].decode("ascii", "replace")
                        elif lead == "F" and len(line) == 3 and _is_hex(line[1:]):
                            value = int(line[1:], 16)
                            state.flags = {"hex": format(value, "02X"), "names": describe_status_flags(value)}
                            state.flags_at = now
                        else:
                            state.malformed_lines += 1
        except Exception as error:
            with state.lock:
                state.slcan_state = "disconnected"
                state.slcan_detail = str(error)
                state.slcan_port = None
                state.flags = None
        finally:
            try:
                port.write(b"C\r")
            except Exception:
                pass
            try:
                port.close()
            except Exception:
                pass
        time.sleep(1.0)


def log_thread(serial_module, state, args):
    while True:
        with state.lock:
            path = args.log or state.log_port
        if path is None:
            time.sleep(0.5)
            continue
        try:
            port = serial_module.Serial(path, 115200, timeout=0.2)
        except Exception as error:
            with state.lock:
                state.log_state = f"cannot open: {error}"
            time.sleep(1.0)
            continue
        buffer = b""
        try:
            with state.lock:
                state.log_port = path
                state.log_state = "open"
            while True:
                data = port.read(1024)
                if not data:
                    continue
                buffer += data
                while b"\n" in buffer:
                    raw, buffer = buffer.split(b"\n", 1)
                    text = re.sub(r"\x1b\[[0-9;]*m", "", raw.decode("utf-8", "replace")).strip()
                    if not text:
                        continue
                    with state.lock:
                        state.log_tail.append(text)
                        del state.log_tail[:-50]
                        status = parse_status_line(text)
                        if status is not None:
                            state.hub_status = status
                            state.hub_status_at = time.time()
        except Exception as error:
            with state.lock:
                state.log_state = f"disconnected: {error}"
                if not args.log:
                    state.log_port = None
        finally:
            try:
                port.close()
            except Exception:
                pass
        time.sleep(1.0)


# ---------------------------------------------------------------------------
# HTTP: the page, and a JSON snapshot it polls.
# ---------------------------------------------------------------------------


def make_handler(state):
    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path in ("/", "/index.html"):
                with open(PAGE_PATH, "rb") as handle:
                    body = handle.read()
                self._send(200, "text/html; charset=utf-8", body)
            elif self.path == "/state":
                self._send(200, "application/json", json.dumps(state.snapshot()).encode())
            else:
                self._send(404, "text/plain", b"not found")

        def _send(self, code, content_type, body):
            self.send_response(code)
            self.send_header("Content-Type", content_type)
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, format_string, *arguments):
            pass

    return Handler


def parse_args(argv):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--slcan", help="SLCAN port; found by probing when omitted")
    parser.add_argument("--log", help="Hub log port; derived from the SLCAN port when omitted")
    parser.add_argument("--bitrate", type=int, default=500000, choices=sorted(BITRATE_CODES))
    parser.add_argument("--port", type=int, default=8765, help="HTTP port on 127.0.0.1")
    parser.add_argument("--no-browser", dest="browser", action="store_false",
                        help="print the page's address instead of opening it in the default browser")
    return parser.parse_args(argv)


def page_url(port):
    return f"http://127.0.0.1:{port}/"


def main(argv=None):
    args = parse_args(argv)

    try:
        import serial  # pyserial
    except ImportError:
        print("pyserial is not installed: pip install pyserial", file=sys.stderr)
        return 2

    state = MonitorState(args.bitrate)
    threading.Thread(target=slcan_thread, args=(serial, state, args), daemon=True).start()
    threading.Thread(target=log_thread, args=(serial, state, args), daemon=True).start()

    # Loopback only. This page shows live vehicle traffic and is not for the network.
    server = ThreadingHTTPServer(("127.0.0.1", args.port), make_handler(state))
    url = page_url(args.port)
    print(f"OBDuck CAN monitor on {url}  (Ctrl-C to stop)")
    if args.browser:
        # Only once the socket is bound and listening, so the browser's first request waits in
        # the backlog rather than being refused. On its own thread, because the opener can take
        # a moment and serving should not wait for it. With no browser to open it does nothing,
        # and the address printed above is still there.
        threading.Thread(target=webbrowser.open, args=(url,), daemon=True).start()
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
