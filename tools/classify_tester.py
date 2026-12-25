#!/usr/bin/env python3
"""Say what a diagnostic tester did in a capture, phase by phase.

    python3 tools/classify_tester.py ~/obduck-captures/ap-session-1
    python3 tools/classify_tester.py 02-ap-boot.log 04-gauges.log --baseline 00-ign-on-no-ap.log
    python3 tools/classify_tester.py ~/obduck-captures/ap-session-1 --json > report.json

Reads `candump -l` files, the format `tools/sniff_session.py` writes and the replay
fixture reads. For each file it reports the CAN IDs new relative to the baseline,
every exchange on the diagnostic IDs reassembled from ISO-TP and named (SSM over
CAN, OBD-II, UDS, or unrecognised), the SSM ECU ID if an init was answered, the
address lists of every A8 request, request rate, first-response latency and the
ISO-TP anomalies, then a verdict. A directory is read as a session: its `.log`
files in name order, the file whose name starts with `00` as the baseline, and
`session.json`'s notes beside each phase.

A VIN in a mode 09 reply is never printed. The files themselves stay where they
are: CLAUDE.md forbids committing vehicle logs.
"""

import argparse
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from obduck_schema import candump, tester  # noqa: E402


def collect_files(paths):
    """Expand directories into their `.log` files, in name order."""
    files = []
    session = None
    for path in paths:
        if os.path.isdir(path):
            for name in sorted(os.listdir(path)):
                if name.endswith(".log"):
                    files.append(os.path.join(path, name))
            candidate = os.path.join(path, "session.json")
            if os.path.exists(candidate):
                session = candidate
        else:
            files.append(path)
    return files, session


def pick_baseline(files, explicit):
    if explicit:
        return explicit
    for path in files:
        if os.path.basename(path).startswith("00"):
            return path
    return None


def load_frames(path):
    try:
        return candump.load(path), None
    except candump.CaptureError as error:
        return [], str(error)


def load_session(path):
    if path is None:
        return None
    with open(path, "r", encoding="utf-8") as handle:
        return json.load(handle)


def phase_note(session, path):
    if session is None:
        return None
    name = os.path.basename(path)
    for phase in session.get("phases", []):
        if phase.get("file") == name:
            return phase
    return None


def run(files, baseline_path, session, as_json, show_exchanges, max_exchanges, out):
    baseline_ids = None
    if baseline_path is not None:
        frames, error = load_frames(baseline_path)
        if error is None:
            baseline_ids = frozenset(frame.frame_id for frame in frames)
    reports = []
    for path in files:
        frames, error = load_frames(path)
        name = os.path.basename(path)
        if error is not None:
            report = tester.PhaseReport(name)
            report.error = error
        else:
            report = tester.analyze(
                frames, name, None if path == baseline_path else baseline_ids
            )
            report.error = None
        report.phase = phase_note(session, path)
        reports.append(report)

    if as_json:
        payload = {
            "baseline": None if baseline_path is None else os.path.basename(baseline_path),
            "accessport": None if session is None else session.get("accessport"),
            "phases": [],
        }
        for report in reports:
            item = report.to_dict() if report.error is None else {"name": report.name, "error": report.error}
            if report.phase is not None:
                item["note"] = report.phase.get("note")
                item["started_at"] = report.phase.get("started_at")
            payload["phases"].append(item)
        out.write(json.dumps(payload, indent=2) + "\n")
        return 0

    if session is not None and session.get("accessport"):
        out.write("Accessport: {0}\n".format(
            ", ".join("{0} {1}".format(key, value) for key, value in session["accessport"].items() if value)
        ))
    if baseline_path is not None:
        out.write("baseline: {0}\n".format(os.path.basename(baseline_path)))
    for report in reports:
        out.write("\n")
        if report.error is not None:
            out.write("== {0} ==\n{1}\n".format(report.name, report.error))
            continue
        out.write(tester.format_report(report, show_exchanges, max_exchanges) + "\n")
        if report.phase is not None and report.phase.get("note"):
            out.write("note: {0}\n".format(report.phase["note"]))
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("paths", nargs="+", help="capture files or a session directory")
    parser.add_argument("--baseline", help="the capture whose IDs count as the car alone")
    parser.add_argument("--json", action="store_true", help="machine-readable output")
    parser.add_argument("--no-exchanges", action="store_true", help="omit the exchange list")
    parser.add_argument("--max-exchanges", type=int, default=40)
    arguments = parser.parse_args(argv)

    files, session_path = collect_files(arguments.paths)
    if not files:
        parser.error("no capture files found")
    missing = [path for path in files if not os.path.exists(path)]
    if missing:
        parser.error("not found: {0}".format(", ".join(missing)))
    baseline = pick_baseline(files, arguments.baseline)
    return run(
        files,
        baseline,
        load_session(session_path),
        arguments.json,
        not arguments.no_exchanges,
        arguments.max_exchanges,
        sys.stdout,
    )


if __name__ == "__main__":
    sys.exit(main())
