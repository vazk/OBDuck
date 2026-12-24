#!/usr/bin/env python3
"""The protocol bench's host tool: capture the boards' records, send them commands, and report.

    python3 tools/protocol_bench/bench.py ports
    python3 tools/protocol_bench/bench.py capture --mac 28:84:85:b0:8a:e4 --out bench-b.log
    python3 tools/protocol_bench/bench.py send --mac 44:bd:8d:7c:2e:04 "rate 60"
    python3 tools/protocol_bench/bench.py report bench-b.log --tx bench-a.log

Role B, board 2, streams one record per received frame on its USB-Serial-JTAG port; role A,
board 1, one per transmitted frame. `capture` writes a board's lines to a file, `report` reads
role B's file (and role A's, with --tx) and judges rollout/PROTOCOL-BENCH.md's acceptance gates
with p50, p95, p99 and maximum. Every gate is PASS, FAIL or NOT MEASURED, and NOT MEASURED says
why: a gate the run did not exercise is never reported as passing.

Record format: one line per record, `OBB1 <type> key=value ...`, as
tools/protocol_bench/components/bench_core/src/records.cpp writes it. Lines that are not
records - the ROM banner, ESP-IDF log lines - are skipped. Times are the board's microseconds
since boot; latencies are nanoseconds. A record that did not fit its line on the board ends
with `truncated=1`.

A board's port holds what the board printed while nobody read it, and hands it over when a
capture opens. So `capture` starts with a marker the board echoes, and nothing before the
echo is kept: not by `capture`, and not by `report`, which also never measures an interval
across a marker.

`report` needs only the standard library. `capture`, `send` and `ports` need pyserial, which
ESP-IDF's Python has: run them in a shell where export.sh has been sourced.
"""

import argparse
import collections
import json
import os
import secrets
import sys
import time

RECORD_PREFIX = "OBB1"

ONE_HOUR_US = 3600 * 1_000_000
# The 60 Hz gates apply to a stream whose median interval is 60 Hz's, within this tolerance.
PERIOD_60HZ_US = 1_000_000 / 60
RATE_TOLERANCE = 0.10
GAP_LIMIT_US = 500_000
P99_LIMIT_US = 100_000
LATENCY_LIMIT_NS = 1_000_000
BODY_LIMIT_BYTES = 180
FRAME_LIMIT_BYTES = 250
# Stat records in the first seconds after boot are warm-up; allocated blocks are judged after.
WARM_UP_US = 10_000_000
# ESP-IDF's esp_reset_reason_t: power-on, software restart, deep sleep. Anything else - a
# panic, a watchdog, a brownout - is a restart nobody asked for.
EXPECTED_RESETS = {"1", "3", "8"}
HOSTILE_REASONS = ("BAD_TAG", "REPLAY", "STALE_EPOCH", "FOREIGN_PROJECT")
INTEGRITY_COUNTERS = ("val_err", "age_err", "bind_err", "struct_err")

PASS = "PASS"
FAIL = "FAIL"
NOT_MEASURED = "NOT MEASURED"

# The capture's start. A board's USB-Serial-JTAG port holds what the board printed while nobody
# read it - the 4 KB its driver buffers, from as long ago as its boot, even a ROM banner - and
# hands it over when a capture opens. The capture reads and drops whatever arrives until the
# port has been quiet for DRAIN_QUIET_S, or for DRAIN_LIMIT_S at most: a streaming board is
# never quiet. Then it sends `mark <token>`, a fresh token each time, and drops every line until
# the board echoes it, so nothing it writes is older than the echo.
READ_TIMEOUT_S = 0.5
DRAIN_QUIET_S = 0.5
DRAIN_LIMIT_S = 3.0
MARK_WAIT_S = 5.0
# Longer than any record: a line still without its end at this length is passed on as it is.
MAX_LINE_BYTES = 8192


# ---------------------------------------------------------------------------------------
# Parsing
# ---------------------------------------------------------------------------------------

def parse_record(line):
    """(type, {key: text}) for a record line, or None. The record may follow anything, such
    as the host timestamp `capture` puts first."""
    if not line:
        return None
    start = line.find(RECORD_PREFIX + " ")
    if start < 0:
        return None
    words = line[start:].strip().split()
    if len(words) < 2:
        return None
    fields = {}
    for word in words[2:]:
        key, separator, value = word.partition("=")
        if separator and key:
            fields[key] = value
    return words[1], fields


def as_int(fields, key, default=None):
    try:
        return int(fields[key])
    except (KeyError, ValueError):
        return default


class Segment:
    """An unbroken stretch of one board's records: from a boot, where its clock starts again, or
    from a capture marker, before which the capture heard nothing the board said."""

    def __init__(self, boot):
        self.boot = boot
        self.rx = []
        self.status = []


class BenchLog:
    """The records of one board's capture, grouped by boot and by capture marker.

    Everything before the first marker may have waited on the board from before anyone
    listened, so it is dropped and counted in `discarded`. A log with no marker, from an older
    capture, is read whole, and `evaluate` warns that stale records could not be excluded."""

    def __init__(self):
        self.marks = []
        self.discarded = 0
        self.clear()

    def clear(self):
        self.record_count = 0
        self.truncated = []
        self.boots = []
        self.segments = []
        self.tx = []
        self.rejects = []
        self.stale = []
        self.stats = []
        self.microbench = []
        self.vectors = []
        self.heap = []
        self.sweep = []
        self.scan = []
        self.persist_resets = []
        self.project_beacons = []
        # ctl_open and ctl_end records, in the order the board printed them.
        self.ctl_events = []
        self.ctl_end = []
        self.last_t = None

    def segment(self):
        if not self.segments:
            self.segments.append(Segment(None))
        return self.segments[-1]

    def feed(self, line):
        record = parse_record(line)
        if record is None:
            return
        kind, fields = record
        if kind == "mark":
            if not self.marks:
                self.discarded = self.record_count
                self.clear()
            self.marks.append(fields)
            self.segments.append(Segment(None))
            return
        self.record_count = self.record_count + 1
        t = as_int(fields, "t")
        if t is not None:
            self.last_t = t
        if fields.get("truncated") == "1":
            self.truncated.append(kind)
        if kind == "boot":
            self.boots.append(fields)
            self.segments.append(Segment(fields))
        elif kind == "rx":
            self.segment().rx.append(fields)
        elif kind == "bcn":
            if fields.get("kind") == "status":
                self.segment().status.append(fields)
            else:
                self.project_beacons.append(fields)
        elif kind == "tx":
            self.tx.append(fields)
        elif kind == "rej":
            self.rejects.append(fields)
        elif kind == "stale":
            self.stale.append(fields)
        elif kind == "stat":
            self.stats.append(fields)
        elif kind == "mb":
            self.microbench.append(fields)
        elif kind == "vec":
            self.vectors.append(fields)
        elif kind == "heap":
            self.heap.append(fields)
        elif kind == "sweep":
            self.sweep.append(fields)
        elif kind == "scan":
            self.scan.append(fields)
        elif kind == "persist_reset":
            self.persist_resets.append(fields)
        elif kind in ("ctl_open", "ctl_end"):
            self.ctl_events.append((kind, fields))
            if kind == "ctl_end":
                self.ctl_end.append(fields)

    def role(self):
        for record in self.boots + self.marks:
            if "role" in record:
                return record["role"]
        return None


def load_lines(lines):
    log = BenchLog()
    for line in lines:
        log.feed(line)
    return log


def load(path):
    with open(path, "r", encoding="utf-8", errors="replace") as handle:
        return load_lines(handle)


# ---------------------------------------------------------------------------------------
# Arithmetic
# ---------------------------------------------------------------------------------------

def nearest_rank(sorted_values, per_mille):
    """The nearest-rank percentile, as bench_core's summarize() computes it on the board."""
    count = len(sorted_values)
    if count == 0:
        return None
    rank = max(1, min(count, (count * per_mille + 999) // 1000))
    return sorted_values[rank - 1]


def summarize(values):
    if not values:
        return None
    ordered = sorted(values)
    return {
        "count": len(ordered),
        "min": ordered[0],
        "p50": nearest_rank(ordered, 500),
        "p95": nearest_rank(ordered, 950),
        "p99": nearest_rank(ordered, 990),
        "max": ordered[-1],
    }


def describe(summary, scale=1.0, unit=""):
    if summary is None:
        return "no samples"
    return ", ".join(f"{key} {summary[key] / scale:.1f}{unit}" for key in ("p50", "p95", "p99", "max"))


def stopped_spans(segment):
    """(start, end) spans of the segment during which the latest StatusBeacon said streaming
    was off. An open span ends at the end of time."""
    spans = []
    start = None
    for status in segment.status:
        t = as_int(status, "t", 0)
        streaming = (as_int(status, "flags", 0) & 1) != 0
        if not streaming and start is None:
            start = t
        elif streaming and start is not None:
            spans.append((start, t))
            start = None
    if start is not None:
        spans.append((start, float("inf")))
    return spans


def explain_gap(segment, previous, current, sweeps):
    """Why there were no frames between two consecutive RT frames, or None."""
    begin = as_int(previous, "t", 0)
    end = as_int(current, "t", 0)
    for span_start, span_end in stopped_spans(segment):
        if span_start <= end and span_end >= begin:
            return "streaming stopped"
    if previous.get("e") != current.get("e"):
        return "sender restarted"
    for sweep_start, sweep_end in sweeps:
        if sweep_start <= end and sweep_end >= begin:
            return "channel sweep"
    return None


def sweep_spans(log):
    """Role B prints one sweep record per channel after its dwell; the dwell before each is
    off the home channel."""
    spans = []
    for record in log.sweep:
        t = as_int(record, "t")
        dwell = as_int(record, "dwell_ms")
        if t is not None and dwell is not None:
            spans.append((t - dwell * 1000, t))
    return spans


def rx_intervals(log):
    """RT inter-arrival intervals within each boot, split into ordinary and explained ones."""
    sweeps = sweep_spans(log)
    result = {"all": [], "ordinary": [], "explained": [], "unexplained": [], "segments": []}
    for segment in log.segments:
        frames = [record for record in segment.rx if record.get("topic") in ("1", "2")]
        intervals = []
        for previous, current in zip(frames, frames[1:]):
            interval = as_int(current, "t", 0) - as_int(previous, "t", 0)
            if interval <= 0:
                continue
            intervals.append(interval)
            result["all"].append(interval)
            reason = explain_gap(segment, previous, current, sweeps) if interval >= GAP_LIMIT_US else None
            if reason is not None:
                result["explained"].append((interval, reason, as_int(previous, "t", 0)))
                continue
            result["ordinary"].append(interval)
            if interval >= GAP_LIMIT_US:
                result["unexplained"].append((interval, as_int(previous, "t", 0)))
        if frames:
            span = as_int(frames[-1], "t", 0) - as_int(frames[0], "t", 0)
            result["segments"].append({"frames": len(frames), "span_us": span,
                                       "intervals": intervals})
    return result


def latest(stats, key):
    for record in reversed(stats):
        if key in record:
            return as_int(record, key, 0)
    return None


# ---------------------------------------------------------------------------------------
# Gates
# ---------------------------------------------------------------------------------------

def gate(name, verdict, value="", detail=""):
    return {"name": name, "verdict": verdict, "value": value, "detail": detail}


def microbench_cases(*logs):
    cases = []
    for log in logs:
        if log is not None:
            cases.extend(log.microbench)
    return cases


def gate_body_size(cases):
    name = f"Full 16-value RT body, {BODY_LIMIT_BYTES} bytes"
    sixteen = [as_int(case, "body") for case in cases if case.get("case") == "sixteen_full"]
    sixteen = [value for value in sixteen if value is not None]
    if not sixteen:
        return gate(name, NOT_MEASURED, detail="no microbenchmark record for case sixteen_full")
    largest = max(sixteen)
    verdict = PASS if largest <= BODY_LIMIT_BYTES else FAIL
    return gate(name, verdict, f"{largest} bytes",
                "the RT body alone; docs/14's 105-byte frame is this plus 12 + 16")


def gate_frame_size(cases, rx_log, tx_log):
    name = f"Protected ESP-NOW payload, {FRAME_LIMIT_BYTES} bytes"
    sizes = [as_int(case, "frame") for case in cases]
    for log in (rx_log, tx_log):
        if log is None:
            continue
        sizes.extend(as_int(record, "sz") for record in log.tx)
        for segment in log.segments:
            sizes.extend(as_int(record, "sz") for record in segment.rx)
    sizes = [size for size in sizes if size is not None]
    if not sizes:
        return gate(name, NOT_MEASURED, detail="no frame sizes recorded")
    largest = max(sizes)
    return gate(name, PASS if largest <= FRAME_LIMIT_BYTES else FAIL, f"largest {largest} bytes",
                f"{len(sizes)} frames and cases")


def gate_sender_latency(tx_log, cases):
    name = "Encode and encrypt on the sender, 1 ms"
    samples = []
    if tx_log is not None:
        for record in tx_log.tx:
            if record.get("plane") != "rt" or record.get("st") != "OK":
                continue
            enc = as_int(record, "enc")
            seal = as_int(record, "seal")
            if enc is not None and seal is not None:
                samples.append(enc + seal)
    if samples:
        summary = summarize(samples)
        verdict = PASS if summary["max"] <= LATENCY_LIMIT_NS else FAIL
        return gate(name, verdict, describe(summary, 1000.0, " us"),
                    f"{summary['count']} frames from role A's tx records, encode + seal")
    worst = None
    for case in cases:
        if case.get("role") != "A":
            continue
        total = (as_int(case, "enc_max", 0) or 0) + (as_int(case, "seal_max", 0) or 0)
        if worst is None or total > worst[0]:
            worst = (total, case)
    if worst is None:
        return gate(name, NOT_MEASURED, detail="no tx records and no role A microbenchmark")
    total, case = worst
    value = (f"p50 {(as_int(case, 'enc_p50', 0) + as_int(case, 'seal_p50', 0)) / 1000.0:.1f} us, "
             f"max {total / 1000.0:.1f} us")
    return gate(name, PASS if total <= LATENCY_LIMIT_NS else FAIL, value,
                f"from the microbenchmark, worst case {case.get('case')}; no tx records")


def gate_receiver_latency(rx_log, cases):
    name = "Authenticate and decode on the receiver, 1 ms"
    samples = []
    for segment in rx_log.segments:
        for record in segment.rx:
            opened = as_int(record, "open")
            decoded = as_int(record, "dec")
            if opened is not None and decoded is not None:
                samples.append(opened + decoded)
    if samples:
        summary = summarize(samples)
        verdict = PASS if summary["max"] <= LATENCY_LIMIT_NS else FAIL
        return gate(name, verdict, describe(summary, 1000.0, " us"),
                    f"{summary['count']} frames from role B's rx records, open + decode")
    worst = None
    for case in cases:
        if case.get("role") != "B":
            continue
        total = (as_int(case, "open_max", 0) or 0) + (as_int(case, "dec_max", 0) or 0)
        if worst is None or total > worst[0]:
            worst = (total, case)
    if worst is None:
        return gate(name, NOT_MEASURED, detail="no rx records and no role B microbenchmark")
    total, case = worst
    return gate(name, PASS if total <= LATENCY_LIMIT_NS else FAIL, f"max {total / 1000.0:.1f} us",
                f"from the microbenchmark, worst case {case.get('case')}; no rx records")


def gate_inter_arrival(rx_log):
    name = "60 Hz inter-arrival over the one-hour run"
    dropped = latest(rx_log.stats, "ring_drop")
    if dropped:
        return gate(name, NOT_MEASURED,
                    detail=f"role B dropped {dropped} records on the board, so the per-frame "
                           "timeline is incomplete; keep the capture running for the whole test")
    intervals = rx_intervals(rx_log)
    longest = max(intervals["segments"], key=lambda item: item["span_us"], default=None)
    if longest is None:
        return gate(name, NOT_MEASURED, detail="no RT frames")
    median = summarize(longest["intervals"])
    if median is None:
        return gate(name, NOT_MEASURED, detail="one RT frame")
    if abs(median["p50"] - PERIOD_60HZ_US) > PERIOD_60HZ_US * RATE_TOLERANCE:
        return gate(name, NOT_MEASURED,
                    detail=f"the longest run's median interval is {median['p50']} us, not 60 Hz")
    if longest["span_us"] < ONE_HOUR_US:
        return gate(name, NOT_MEASURED,
                    detail=f"the longest 60 Hz run is {longest['span_us'] // 1_000_000} s of the "
                           f"{ONE_HOUR_US // 1_000_000} s the gate needs")
    summary = summarize(intervals["ordinary"])
    detail = (f"{summary['count']} intervals over {longest['span_us'] // 1_000_000} s; "
              f"{len(intervals['explained'])} explained gaps")
    if intervals["unexplained"]:
        worst = max(intervals["unexplained"])
        return gate(name, FAIL, describe(summary, 1000.0, " ms"),
                    f"{len(intervals['unexplained'])} unexplained gaps of 500 ms or more, the "
                    f"longest {worst[0] / 1000.0:.0f} ms at t={worst[1]}; " + detail)
    verdict = PASS if summary["p99"] <= P99_LIMIT_US else FAIL
    return gate(name, verdict, describe(summary, 1000.0, " ms"), detail)


def gate_allocation(*logs):
    name = "Zero dynamic allocation in steady state"
    windows = []
    problems = []
    for log in logs:
        if log is None:
            continue
        for record in log.heap:
            allocs = as_int(record, "allocs")
            if allocs is not None:
                windows.append((log.role(), allocs, as_int(record, "window_s", 0)))
        steady = [as_int(stat, "heap_blocks") for stat in log.stats
                  if as_int(stat, "t", 0) >= WARM_UP_US and "heap_blocks" in stat]
        if len(steady) >= 2 and max(steady) != min(steady):
            problems.append(f"role {log.role()}'s allocated blocks moved from {min(steady)} to "
                            f"{max(steady)} after warm-up")
    if not windows:
        return gate(name, NOT_MEASURED,
                    detail="no heap window; run `heap 60` on each board while streaming")
    allocations = sum(allocs for _, allocs, _ in windows)
    if allocations:
        problems.append(f"{allocations} allocations traced; the alloc records give their callers")
    value = "; ".join(f"role {role}: {allocs} in {seconds} s" for role, allocs, seconds in windows)
    return gate(name, FAIL if problems else PASS, value, "; ".join(problems) or "heap trace and "
                "allocated-block count both steady")


def gate_vectors(log, role):
    name = f"Vector classes 1 to 8 and 13 on board {role}"
    if log is None or not log.vectors:
        return gate(name, NOT_MEASURED, detail=f"no vec records from role {role}")
    classes = {}
    for record in log.vectors:
        if record.get("class") != "all":
            classes[record.get("class")] = record
    failed = [f"class {number} ({record.get('label')}) failed {record.get('fail')}, first "
              f"{record.get('first')}" for number, record in sorted(classes.items())
              if as_int(record, "fail", 1) != 0]
    missing = [str(number) for number in list(range(1, 9)) + [13] if str(number) not in classes]
    mismatched = [case.get("case") for case in log.microbench if as_int(case, "bad", 0) != 0]
    if mismatched:
        failed.append(f"microbenchmark round trips mismatched in {', '.join(mismatched)}")
    if failed:
        return gate(name, FAIL, detail="; ".join(failed))
    if missing:
        return gate(name, NOT_MEASURED, detail=f"classes {', '.join(missing)} not reported")
    passed = sum(as_int(record, "pass", 0) for record in classes.values())
    return gate(name, PASS, f"{passed} cases",
                "classes 3 to 5 are the RT layout's; class 13 is the ctl fragment framing")


def gate_fail_closed(rx_log):
    name = "Hostile inputs fail closed"
    final = rx_log.stats[-1] if rx_log.stats else {}
    counts = {reason: as_int(final, f"rej_{reason}", 0) or 0 for reason in HOSTILE_REASONS}
    problems = []
    for counter in INTEGRITY_COUNTERS:
        value = as_int(final, counter, 0) or 0
        if value:
            problems.append(f"{counter}={value}")
    # A marked capture begins at its marker, so every boot after it is a restart during the
    # capture; an unmarked one is taken to begin at its first boot.
    restarts = rx_log.boots if rx_log.marks else rx_log.boots[1:]
    for boot in restarts:
        if boot.get("reset") not in EXPECTED_RESETS:
            problems.append(f"role B restarted with reset reason {boot.get('reset')}")
    detail = ("ctl's unknown-critical input waits for the ctl transport (D-074), not built yet; "
              + ", ".join(f"{reason} {count}" for reason, count in counts.items()))
    if problems:
        return gate(name, FAIL, detail="; ".join(problems) + "; " + detail)
    if final.get("truncated") == "1":
        return gate(name, NOT_MEASURED, detail="role B's last stat record was cut on the board, so a "
                    "counter missing from it is unknown, not zero; " + detail)
    unexercised = [reason for reason, count in counts.items() if count == 0]
    if unexercised:
        return gate(name, NOT_MEASURED, detail=f"never injected: {', '.join(unexercised)}; " + detail)
    return gate(name, PASS, "refused, no restart, no value corrupted", detail)


# The ctl gates, rollout/execution/01-ctl-transport.md section 1.6. The board that opens a
# stream prints `ctl_open` and, when the stream closes, `ctl_end`; both carry peer, sid, kind,
# bytes, drop (the receive loss in force, parts per million) and keys (good, lmk_bad, pmk_bad or
# unpeer). `ctl_end` adds close (the close code), us (latency), rtx, app (the application
# status, or -) and check: 1 when the content is right (a StatusReport naming the right Hub and
# its current boot nonce, an echo byte for byte, a mutation that changed nothing), 0 when not,
# - when there was no content to check.
CTL_QUERY_BOUND_US = 500_000
# The longest bound of any bench stream: 2 s + 100 ms for each of five fragments, and a margin.
CTL_LONGEST_BOUND_US = 3_000_000
ECHO_SIZES = (0, 64, 200, 211, 212, 600, 1024)


def ctl_streams(*logs):
    """Every ended stream, with the role of the board that opened it."""
    return [dict(record, role=log.role()) for log in logs if log is not None for record in log.ctl_end]


def on_a_clean_link(record):
    return record.get("drop") == "0" and record.get("keys") == "good"


def first_problem(record):
    return " ".join(f"{key}={record.get(key)}" for key in ("role", "sid", "close", "app", "check", "us"))


def gate_ctl_status(ends):
    name = "ctl GetStatus on a clean link: every one complete, matched, within 500 ms"
    streams = [r for r in ends if r.get("kind") == "status" and on_a_clean_link(r)]
    if not streams:
        return gate(name, NOT_MEASURED, detail="no GetStatus on a clean link was captured")
    value = describe(summarize([as_int(r, "us", 0) for r in streams]), 1000.0, " ms")
    # Ending explicitly is the floor, not this gate: on a clean link every answer must arrive.
    bad = [r for r in streams if r.get("close") != "COMPLETE" or r.get("app") != "OK"
           or r.get("check") != "1" or as_int(r, "us", CTL_QUERY_BOUND_US + 1) > CTL_QUERY_BOUND_US]
    if bad:
        return gate(name, FAIL, value, f"{len(bad)} of {len(streams)} were not complete, matched and "
                                       f"within 500 ms; first: {first_problem(bad[0])}")
    return gate(name, PASS, value, f"{len(streams)} requests")


def gate_ctl_echo(ends):
    name = "ctl Echo byte-identical at every size, both ways"
    streams = [r for r in ends if r.get("kind") == "echo" and on_a_clean_link(r)]
    if not streams:
        return gate(name, NOT_MEASURED, detail="no Echo on a clean link was captured")
    bad = [r for r in streams if r.get("close") != "COMPLETE" or r.get("check") != "1"]
    if bad:
        return gate(name, FAIL, f"{len(streams)} echoes",
                    f"{len(bad)} did not come back byte for byte; first: {first_problem(bad[0])}")
    missing = []
    for role in ("A", "B"):
        sizes = {as_int(r, "bytes") for r in streams if r.get("role") == role}
        lacking = [str(size) for size in ECHO_SIZES if size not in sizes]
        if lacking:
            missing.append(f"from role {role}: {', '.join(lacking)} bytes")
    if missing:
        return gate(name, NOT_MEASURED, f"{len(streams)} echoes", "not captured " + "; ".join(missing))
    return gate(name, PASS, f"{len(streams)} echoes")


def gate_ctl_mutate(ends):
    name = "ctl mutation from a radio peer refused, nothing changed"
    streams = [r for r in ends if r.get("kind") == "mutate" and on_a_clean_link(r)]
    if not streams:
        return gate(name, NOT_MEASURED, detail="no mutation attempt was captured")
    bad = [r for r in streams if r.get("close") != "COMPLETE" or r.get("app") != "PERMISSION_DENIED"
           or r.get("check") != "1"]
    if bad:
        return gate(name, FAIL, f"{len(streams)} attempts",
                    f"{len(bad)} not refused exactly or changed state; first: {first_problem(bad[0])}")
    return gate(name, PASS, f"{len(streams)} attempts")


def gate_ctl_ends(*logs):
    name = "ctl every opened stream ends exactly once"
    opened = 0
    problems = []
    unjudged = 0
    for log in logs:
        if log is None:
            continue
        pending = {}
        for kind, record in log.ctl_events:
            key = (record.get("peer"), record.get("sid"))
            if kind == "ctl_open":
                opened = opened + 1
                if key in pending:
                    problems.append(f"role {log.role()} opened stream {key[1]} twice")
                pending[key] = as_int(record, "t", 0)
            elif key in pending:
                del pending[key]
            else:
                problems.append(f"role {log.role()} ended stream {key[1]}, which was not open")
        for key, t in pending.items():
            if log.last_t is not None and log.last_t - t >= CTL_LONGEST_BOUND_US:
                problems.append(f"role {log.role()} never ended stream {key[1]}")
            else:
                unjudged = unjudged + 1
    if opened == 0:
        return gate(name, NOT_MEASURED, detail="no ctl stream was opened")
    if problems:
        return gate(name, FAIL, f"{opened} streams", "; ".join(problems[:3]))
    if unjudged:
        return gate(name, NOT_MEASURED, f"{opened} streams",
                    f"the capture ended within {CTL_LONGEST_BOUND_US // 1_000_000} s of {unjudged} "
                    "open streams, so whether they end cannot be judged")
    return gate(name, PASS, f"{opened} streams")


def gate_ctl_loss(ends):
    name = "ctl under receive loss: every stream ends explicitly, in bound"
    streams = [r for r in ends if as_int(r, "drop", 0) > 0]
    if not streams:
        return gate(name, NOT_MEASURED, detail="no stream ran under `ctl drop`")
    complete = sum(1 for r in streams if r.get("close") == "COMPLETE")
    bad = [r for r in streams if not r.get("close")
           or as_int(r, "us", CTL_LONGEST_BOUND_US + 1) > CTL_LONGEST_BOUND_US]
    value = f"{complete} of {len(streams)} complete"
    if bad:
        return gate(name, FAIL, value, f"{len(bad)} ran past {CTL_LONGEST_BOUND_US // 1000} ms or "
                                       f"ended without a close code; first: {first_problem(bad[0])}")
    return gate(name, PASS, value)


def gate_ctl_keys(ends):
    name = "ctl keys: a wrong LMK or no encrypted peer delivers nothing"
    wrong_lmk = [r for r in ends if r.get("keys") == "lmk_bad"]
    no_peer = [r for r in ends if r.get("keys") == "unpeer"]
    wrong_pmk = [r for r in ends if r.get("keys") == "pmk_bad"]
    # D-079: what a PMK that differs does is recorded, not judged.
    if wrong_pmk:
        pmk_note = (f"pmk_bad: {sum(1 for r in wrong_pmk if r.get('close') == 'COMPLETE')} of "
                    f"{len(wrong_pmk)} complete (recorded, not judged: D-079)")
    else:
        pmk_note = "pmk_bad: not captured"
    leaked = [r for r in wrong_lmk + no_peer if r.get("close") == "COMPLETE"]
    if leaked:
        return gate(name, FAIL, detail=f"{len(leaked)} delivered; first: {first_problem(leaked[0])}; "
                                       f"{pmk_note}")
    missing = [label for label, streams in (("lmk_bad", wrong_lmk), ("unpeer", no_peer)) if not streams]
    if missing:
        return gate(name, NOT_MEASURED, detail=f"not captured: {', '.join(missing)}; {pmk_note}")
    return gate(name, PASS, detail=f"lmk_bad {len(wrong_lmk)} and unpeer {len(no_peer)} delivered "
                                   f"nothing; {pmk_note}")


def gates_ctl(rx_log, tx_log):
    ends = ctl_streams(rx_log, tx_log)
    return [gate_ctl_status(ends), gate_ctl_echo(ends), gate_ctl_mutate(ends),
            gate_ctl_ends(rx_log, tx_log), gate_ctl_loss(ends), gate_ctl_keys(ends)]


def sections(rx_log, tx_log):
    """The rest of what the decision record needs: distributions, not verdicts."""
    result = {}
    intervals = rx_intervals(rx_log)
    result["inter_arrival_us"] = summarize(intervals["ordinary"])
    result["explained_gaps"] = [{"us": interval, "why": why, "t": t}
                                for interval, why, t in intervals["explained"]]
    sizes = {}
    for segment in rx_log.segments:
        for record in segment.rx:
            size = as_int(record, "sz")
            sizes[size] = sizes.get(size, 0) + 1
    result["rx_frame_sizes"] = dict(sorted(sizes.items()))
    validation = [as_int(record, "val") for segment in rx_log.segments for record in segment.rx]
    result["validation_ns"] = summarize([value for value in validation if value is not None])
    stale = [as_int(record, "silence_ms") for record in rx_log.stale if record.get("cause") == "expired"]
    result["stale_detection_ms"] = summarize([value for value in stale if value is not None])
    result["rejected"] = {reason: as_int(rx_log.stats[-1], f"rej_{reason}", 0)
                          for reason in ("OVERSIZED", "MALFORMED", "NOT_OURS", "INCOMPATIBLE_MAJOR",
                                         "UNKNOWN_PLANE", "NOT_ADDRESSED", "UNKNOWN_SENDER") +
                          HOSTILE_REASONS} if rx_log.stats else {}
    if rx_log.stats:
        final = rx_log.stats[-1]
        result["sequence"] = {key: as_int(final, key) for key in
                              ("gaps", "missing", "maxgap", "reorder", "epochs", "link_drop")}
        result["beacons"] = {key: as_int(final, key) for key in
                             ("pb", "pb_inexact", "pb_nocand", "sb", "sb_imm", "sb_ratev",
                              "sb_maxint_us", "sb_missed", "rt_stopped")}
        result["rssi"] = {key: final.get(key) for key in ("rssi_min", "rssi_avg", "rssi_max", "noise")}
    stacks = {}
    for log in (rx_log, tx_log):
        if log is None:
            continue
        for stat in log.stats:
            for key, value in stat.items():
                if key.startswith("stack_"):
                    label = f"{log.role()}.{key}"
                    number = as_int(stat, key)
                    if number is not None and (label not in stacks or number < stacks[label]):
                        stacks[label] = number
    result["stack_free_min_bytes"] = stacks
    result["microbench"] = [{key: case.get(key) for key in
                             ("role", "case", "body", "frame", "enc_p50", "enc_max", "seal_p50",
                              "seal_max", "open_p50", "open_max", "dec_p50", "dec_max")}
                            for case in microbench_cases(rx_log, tx_log)]
    result["sweep"] = [record for record in rx_log.sweep if record.get("role") == "B"]
    result["scan"] = rx_log.scan + (tx_log.scan if tx_log is not None else [])
    result["boots"] = [{key: boot.get(key) for key in ("role", "reset", "epoch", "epoch_state", "image",
                                                       "cpu_mhz", "opt")}
                       for log in (rx_log, tx_log) if log is not None for boot in log.boots]
    return result


def capture_warnings(rx_log, tx_log):
    """What the reader needs before trusting the gates: records the capture could not vouch for."""
    notes = []
    for label, log in (("rx", rx_log), ("tx", tx_log)):
        if log is None:
            continue
        name = f"role {log.role()}'s capture" if log.role() else f"the {label} capture"
        if not log.marks:
            notes.append(f"{name} has no capture marker, so records the board held from before the "
                         "capture began cannot be excluded; they would show as one long false gap")
        elif log.discarded:
            notes.append(f"{name}: {log.discarded} records before its first capture marker were dropped")
        if log.truncated:
            kinds = ", ".join(f"{kind} {count}" for kind, count
                              in sorted(collections.Counter(log.truncated).items()))
            notes.append(f"{name}: records cut on the board, their trailing fields missing: {kinds}")
    return notes


def evaluate(rx_log, tx_log=None):
    cases = microbench_cases(rx_log, tx_log)
    gates = [
        gate_body_size(cases),
        gate_frame_size(cases, rx_log, tx_log),
        gate_sender_latency(tx_log, cases),
        gate_receiver_latency(rx_log, cases),
        gate_allocation(rx_log, tx_log),
        gate_inter_arrival(rx_log),
        *gates_ctl(rx_log, tx_log),
        gate_vectors(rx_log, "B"),
        gate_vectors(tx_log, "A"),
        gate_fail_closed(rx_log),
    ]
    return {"gates": gates, "warnings": capture_warnings(rx_log, tx_log), "sections": sections(rx_log, tx_log)}


def render(result):
    lines = ["Protocol bench acceptance gates (rollout/PROTOCOL-BENCH.md)", ""]
    if result["warnings"]:
        lines.append("Warnings")
        lines.extend(f"  {note}" for note in result["warnings"])
        lines.append("")
    width = max(len(entry["name"]) for entry in result["gates"])
    for entry in result["gates"]:
        lines.append(f"  {entry['verdict']:<13} {entry['name']:<{width}}  {entry['value']}")
        if entry["detail"]:
            lines.append(f"  {'':<13} {'':<{width}}  {entry['detail']}")
    lines.append("")
    lines.append("Measurements")
    for key, value in result["sections"].items():
        lines.append(f"  {key}: {json.dumps(value, default=str)}")
    return "\n".join(lines) + "\n"


# ---------------------------------------------------------------------------------------
# The boards
# ---------------------------------------------------------------------------------------

def tools_directory():
    return os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def find_port(mac):
    """The USB-Serial-JTAG port of the board with this MAC: the bench's own port."""
    sys.path.insert(0, tools_directory())
    import flash_board  # noqa: E402  (the same port rules the flashing tool uses)
    ports = flash_board.list_ports()
    plan = flash_board.plan_for_mac(mac, ports)
    if plan is None or plan[0] != "reset":
        print(f"no bench board with MAC {mac}; boards present: {flash_board.describe_boards(ports)}",
              file=sys.stderr)
        return None
    return plan[1]


def open_port(device):
    """The port with pyserial's defaults, which leave the board running."""
    import serial
    port = serial.Serial()
    port.port = device
    port.baudrate = 115200
    port.timeout = READ_TIMEOUT_S
    port.open()
    return port


class LineReader:
    """Whole lines from a port. readline() returns at its timeout with whatever it has, which
    can be half a line; that half is kept and joined to the rest, never passed on as a line of
    its own, whose remainder would lack the OBB1 prefix and be dropped."""

    def __init__(self, port):
        self.port = port
        self.partial = b""

    def readline(self):
        """The next whole line without its ending, or None when the read ended first."""
        raw = self.port.readline()
        if not raw:
            return None
        self.partial = self.partial + raw
        if not self.partial.endswith(b"\n") and len(self.partial) < MAX_LINE_BYTES:
            return None
        raw, self.partial = self.partial, b""
        return raw.decode("utf-8", errors="replace").rstrip("\r\n")


def drain(port):
    """Reads and drops what the board queued before the port opened (see DRAIN_QUIET_S). A read
    takes what is waiting, or waits one read timeout for a byte."""
    started = time.monotonic()
    heard = started
    while time.monotonic() - heard < DRAIN_QUIET_S and time.monotonic() - started < DRAIN_LIMIT_S:
        if port.read(max(1, port.in_waiting)):
            heard = time.monotonic()


def await_marker(port, reader, token):
    """Sends `mark <token>` and drops every line until the board echoes it. (echo, None), or
    (None, why) when the board refused the command or had not echoed it after MARK_WAIT_S."""
    port.write(f"mark {token}\n".encode("ascii"))
    port.flush()
    deadline = time.monotonic() + MARK_WAIT_S
    while time.monotonic() < deadline:
        text = reader.readline()
        record = parse_record(text) if text is not None else None
        if record is None:
            continue
        kind, fields = record
        if kind == "mark" and fields.get("token") == token:
            return text, None
        if kind == "cmd" and fields.get("result") != "OK":
            return None, (f"the board refused the capture marker ({fields.get('result')}): its bench "
                          "image is older than `mark`")
    return None, (f"the board had not echoed the capture marker after {MARK_WAIT_S:.0f} s: busy with a "
                  "sweep, a heap window or the microbenchmarks, or not the bench")


def forward_typed_commands(port):
    """Sends each line typed into this terminal to the board. A second process opening the
    same port would take some of the board's lines from the capture, so commands go through
    the capture's own connection."""
    for line in sys.stdin:
        command = line.strip()
        if command:
            port.write((command + "\n").encode("ascii", errors="replace"))
            port.flush()


def command_capture(args):
    device = args.port or find_port(args.mac)
    if device is None:
        return 2
    port = open_port(device)
    reader = LineReader(port)
    drain(port)
    token = secrets.token_hex(8)
    echo, problem = await_marker(port, reader, token)
    if problem is not None:
        print(f"warning: {problem}. Capturing without a marker: records the board held from before "
              "the capture cannot be excluded, and `report` will say so.", file=sys.stderr, flush=True)
    if args.reset:
        # After the marker, so the boot record that follows is kept.
        port.write(b"reboot\n")
        port.flush()
    if sys.stdin is not None and sys.stdin.isatty():
        import threading
        threading.Thread(target=forward_typed_commands, args=(port,), daemon=True).start()
    deadline = time.time() + args.duration if args.duration else None
    counts = {}
    last_note = time.time()
    with open(args.out, "a", encoding="utf-8") as out:
        if echo is not None:
            out.write(f"@{time.time():.3f} {echo}\n")
        try:
            while deadline is None or time.time() < deadline:
                text = reader.readline()
                if text is None:
                    continue
                out.write(f"@{time.time():.3f} {text}\n")
                record = parse_record(text)
                if record is not None:
                    counts[record[0]] = counts.get(record[0], 0) + 1
                    if echo is None and record[0] == "mark" and record[1].get("token") == token:
                        print("note: the board echoed the capture marker late. In a file with no earlier "
                              "marker, `report` drops every line before it.", file=sys.stderr, flush=True)
                if time.time() - last_note >= 10:
                    out.flush()
                    last_note = time.time()
                    print(" ".join(f"{kind}={count}" for kind, count in sorted(counts.items())),
                          flush=True)
        except KeyboardInterrupt:
            pass
    port.close()
    return 0


def command_send(args):
    device = args.port or find_port(args.mac)
    if device is None:
        return 2
    port = open_port(device)
    reader = LineReader(port)
    port.write((args.command.strip() + "\n").encode("ascii"))
    port.flush()
    deadline = time.time() + args.wait
    while time.time() < deadline:
        text = reader.readline()
        if text is not None and RECORD_PREFIX in text:
            print(text)
    port.close()
    return 0


def command_ports(_args):
    sys.path.insert(0, tools_directory())
    import flash_board  # noqa: E402
    for port in flash_board.list_ports():
        if port.vid == flash_board.ESPRESSIF_VID:
            kind = "usb-serial-jtag" if port.pid == flash_board.USB_SERIAL_JTAG_PID else "tinyusb"
            print(f"{port.device} {kind} {port.serial_number}")
    return 0


def command_report(args):
    rx_log = load(args.rx)
    tx_log = load(args.tx) if args.tx else None
    result = evaluate(rx_log, tx_log)
    if args.json:
        print(json.dumps(result, indent=2, default=str))
    else:
        sys.stdout.write(render(result))
    return 1 if any(entry["verdict"] == FAIL for entry in result["gates"]) else 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True)

    report = commands.add_parser("report", help="judge the gates from captured records")
    report.add_argument("rx", help="role B's capture")
    report.add_argument("--tx", help="role A's capture, for the sender's latencies")
    report.add_argument("--json", action="store_true", help="machine-readable output")
    report.set_defaults(handler=command_report)

    capture = commands.add_parser("capture", help="append a board's lines to a file; lines typed "
                                  "into the terminal are sent to the board as commands")
    capture.add_argument("--mac", help="the board, by MAC")
    capture.add_argument("--port", help="the port, when not found by MAC")
    capture.add_argument("--out", required=True)
    capture.add_argument("--duration", type=float, default=0, help="seconds; 0 runs until Ctrl-C")
    capture.add_argument("--reset", action="store_true", help="restart the board's application once "
                         "its marker is echoed, by typing `reboot`")
    capture.set_defaults(handler=command_capture)

    send = commands.add_parser("send", help="send one console command to a board that is not "
                               "being captured")
    send.add_argument("--mac", help="the board, by MAC")
    send.add_argument("--port", help="the port, when not found by MAC")
    send.add_argument("--wait", type=float, default=2.0, help="seconds to print replies for")
    send.add_argument("command")
    send.set_defaults(handler=command_send)

    ports = commands.add_parser("ports", help="list the Espressif ports and their serial numbers")
    ports.set_defaults(handler=command_ports)

    args = parser.parse_args(argv)
    if args.command in ("capture", "send") and not (args.mac or args.port):
        print("name the board with --mac or --port", file=sys.stderr)
        return 2
    return args.handler(args)


if __name__ == "__main__":
    sys.exit(main())
