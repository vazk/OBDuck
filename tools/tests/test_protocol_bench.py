"""tools/protocol_bench/bench.py reads the boards' records and judges the acceptance gates.

The gates are rollout/PROTOCOL-BENCH.md's, and the numbers that decide them are computed here,
on the laptop, from the per-frame records role B streams. So the parsing and the arithmetic are
what is tested: a wrong percentile or a gap judged "explained" when it was not would let the
bench pass a radio that fails.

The records' text format is pinned on the firmware side by bench_core_test; these tests use the
same lines.
"""

import argparse
import contextlib
import functools
import io
import os
import re
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

import support  # noqa: F401  (puts tools/ on sys.path)

from protocol_bench import bench

BENCH_DIR = os.path.join(support.TOOLS_DIR, "protocol_bench")
PERIOD_60HZ_US = 16667


def rx_line(t, c, e=1, sz=65, topic=1, g=1, open_ns=30000, dec_ns=2000, val_ns=1000, ok=1):
    return (f"OBB1 rx t={t} e={e} c={c} sz={sz} topic={topic} g={g} tus={t} open={open_ns} "
            f"dec={dec_ns} val={val_ns} rssi=-41 ok={ok}")


def status_line(t, c, streaming, e=1):
    return (f"OBB1 bcn t={t} e={e} c={c} kind=status flags={1 if streaming else 0} exact=1 "
            f"rssi=-40")


def boot_line(role, t=1000):
    return (f"OBB1 boot t={t} role={role} mac=44bd8d7c2e04 idf=v5.5.5 app=test cpu_mhz=160 "
            f"opt=debug reset=1 image=817760 channel=6 epoch_state=loaded epoch=3 radio=ESP_OK "
            f"crypto=mbedtls heap_free=200000 heap_min=190000 heap_blocks=300 heap_largest=100000")


def stat_line(t, blocks=300, ring_drop=0, **counts):
    fields = {"rej_BAD_TAG": 0, "rej_REPLAY": 0, "rej_STALE_EPOCH": 0, "rej_FOREIGN_PROJECT": 0,
              "val_err": 0, "age_err": 0, "bind_err": 0, "struct_err": 0, "link_drop": 0}
    fields.update(counts)
    text = " ".join(f"{key}={value}" for key, value in fields.items())
    return (f"OBB1 stat t={t} role=B {text} ring_drop={ring_drop} heap_free=200000 "
            f"heap_min=190000 heap_blocks={blocks} heap_largest=100000 stack_rx=3000")


def mark_line(t=45_000_000, role="B", token="5eedf00d5eedf00d"):
    return f"OBB1 mark t={t} role={role} token={token}"


def vec_lines(fail_class=None, without=()):
    classes = [(1, "nonce"), (2, "aead"), (3, "rt_body"), (4, "rt_float"), (5, "rt_time"),
               (6, "replay"), (7, "pair_root_kdf"), (8, "beacon"), (13, "ctl_fragment")]
    lines = []
    for number, label in classes:
        if number in without:
            continue
        failed = 1 if number == fail_class else 0
        lines.append(f"OBB1 vec class={number} label={label} pass=5 fail={failed} first=-")
    return lines


def streaming_run(seconds, period_us=PERIOD_60HZ_US, start_us=2_000_000, gap_at=None, gap_us=0):
    """Role B's lines for a stream at `period_us`, with an optional hole after frame
    `gap_at`, and a StatusBeacon each second saying it is streaming. Cached: an hour at
    60 Hz is 216,000 lines, and several tests start from the same one."""
    return list(_streaming_run(seconds, period_us, start_us, gap_at, gap_us))


@functools.lru_cache(maxsize=8)
def _streaming_run(seconds, period_us, start_us, gap_at, gap_us):
    lines = [boot_line("B")] + vec_lines()
    frames = int(seconds * 1_000_000 / period_us)
    t = start_us
    counter = 0
    next_status = start_us
    for index in range(frames):
        if gap_at is not None and index == gap_at:
            t = t + gap_us
        if t >= next_status:
            lines.append(status_line(t - 100, counter, True))
            counter = counter + 1
            next_status = next_status + 1_000_000
        lines.append(rx_line(t, counter))
        counter = counter + 1
        t = t + period_us
    lines.append(stat_line(t))
    return tuple(lines)


def log_from(lines):
    log = bench.BenchLog()
    for line in lines:
        log.feed(line)
    return log


def gate(result, name):
    for entry in result["gates"]:
        if entry["name"] == name:
            return entry
    raise AssertionError(f"no gate named {name}: {[g['name'] for g in result['gates']]}")


class ParseTests(unittest.TestCase):
    def test_a_record_is_found_after_a_host_timestamp(self):
        kind, fields = bench.parse_record("@1767000000.125 OBB1 rx t=77 e=2 c=5 ok=1\r\n")
        self.assertEqual(kind, "rx")
        self.assertEqual(fields["t"], "77")
        self.assertEqual(fields["ok"], "1")

    def test_log_lines_and_the_rom_banner_are_not_records(self):
        self.assertIsNone(bench.parse_record("I (312) bench: up on channel 6"))
        self.assertIsNone(bench.parse_record("ESP-ROM:esp32s3-20210327"))
        self.assertIsNone(bench.parse_record(""))
        self.assertIsNone(bench.parse_record("OBB1"))

    def test_a_token_without_a_value_does_not_poison_the_rest(self):
        kind, fields = bench.parse_record("OBB1 stat t=5 junk role=B")
        self.assertEqual(kind, "stat")
        self.assertEqual(fields["role"], "B")
        self.assertNotIn("junk", fields)


class PercentileTests(unittest.TestCase):
    def test_nearest_rank_matches_the_firmware(self):
        values = list(range(100, 0, -1))
        summary = bench.summarize(values)
        self.assertEqual(summary["count"], 100)
        self.assertEqual(summary["min"], 1)
        self.assertEqual(summary["p50"], 50)
        self.assertEqual(summary["p95"], 95)
        self.assertEqual(summary["p99"], 99)
        self.assertEqual(summary["max"], 100)

    def test_a_single_sample_is_every_percentile(self):
        summary = bench.summarize([7])
        self.assertEqual((summary["p50"], summary["p99"], summary["max"]), (7, 7, 7))

    def test_no_samples_is_none_rather_than_zero(self):
        self.assertIsNone(bench.summarize([]))


class InterArrivalGateTests(unittest.TestCase):
    NAME = "60 Hz inter-arrival over the one-hour run"

    def test_a_clean_hour_at_60_hz_passes(self):
        result = bench.evaluate(log_from(streaming_run(3601)))
        entry = gate(result, self.NAME)
        self.assertEqual(entry["verdict"], "PASS", entry)
        self.assertIn("p99", entry["value"])

    def test_a_run_shorter_than_an_hour_is_not_measured(self):
        result = bench.evaluate(log_from(streaming_run(600)))
        entry = gate(result, self.NAME)
        self.assertEqual(entry["verdict"], "NOT MEASURED")
        self.assertIn("3600", entry["detail"])

    def test_the_hour_is_not_shortened_by_a_parameter_left_lying_around(self):
        self.assertEqual(bench.ONE_HOUR_US, 3600 * 1_000_000)

    def test_an_unexplained_gap_of_half_a_second_fails(self):
        result = bench.evaluate(log_from(streaming_run(3601, gap_at=1000, gap_us=600_000)))
        entry = gate(result, self.NAME)
        self.assertEqual(entry["verdict"], "FAIL")
        self.assertIn("unexplained", entry["detail"])

    def test_a_gap_while_streaming_is_stopped_is_explained(self):
        lines = streaming_run(3601, gap_at=1000, gap_us=3_000_000)
        # The StatusBeacon said streaming stopped just after the last frame before the hole.
        frames = [(i, int(re.search(r" t=(\d+)", line).group(1)))
                  for i, line in enumerate(lines) if line.startswith("OBB1 rx")]
        hole, t_last = next(frames[k] for k in range(len(frames) - 1)
                            if frames[k + 1][1] - frames[k][1] > 1_000_000)
        lines.insert(hole + 1, status_line(t_last + 1000, 999999, False))
        result = bench.evaluate(log_from(lines))
        entry = gate(result, self.NAME)
        self.assertEqual(entry["verdict"], "PASS", entry)
        self.assertIn("1 explained", entry["detail"])

    def test_a_p99_above_100_ms_fails(self):
        # One frame in fifty is 150 ms late: 2 % of intervals, so the p99 is late.
        lines = [boot_line("B")]
        t = 1_000_000
        for index in range(int(3601 * 1_000_000 / PERIOD_60HZ_US)):
            t = t + (150_000 if index % 50 == 0 else PERIOD_60HZ_US)
            lines.append(rx_line(t, index))
        result = bench.evaluate(log_from(lines))
        self.assertEqual(gate(result, self.NAME)["verdict"], "FAIL")

    def test_a_receiver_reboot_does_not_count_as_an_interval(self):
        lines = streaming_run(10) + streaming_run(10, start_us=500)
        log = log_from(lines)
        intervals = bench.rx_intervals(log)
        self.assertTrue(all(interval > 0 for interval in intervals["all"]))
        self.assertEqual(len(intervals["segments"]), 2)

    def test_records_the_board_dropped_make_the_per_frame_gates_unmeasured(self):
        lines = streaming_run(3601)
        lines.append(stat_line(4_000_000_000, ring_drop=12))
        result = bench.evaluate(log_from(lines))
        entry = gate(result, self.NAME)
        self.assertEqual(entry["verdict"], "NOT MEASURED")
        self.assertIn("dropped", entry["detail"])


class LatencyGateTests(unittest.TestCase):
    RX = "Authenticate and decode on the receiver, 1 ms"
    TX = "Encode and encrypt on the sender, 1 ms"

    def test_receiver_latency_is_open_plus_decode_per_frame(self):
        lines = [boot_line("B")] + [rx_line(1000 + i * 16667, i, open_ns=900_000, dec_ns=50_000)
                                    for i in range(100)]
        entry = gate(bench.evaluate(log_from(lines)), self.RX)
        self.assertEqual(entry["verdict"], "PASS")
        self.assertIn("950.0", entry["value"])

    def test_a_single_slow_frame_fails_the_receiver_gate_on_its_maximum(self):
        lines = [boot_line("B")] + [rx_line(1000 + i * 16667, i) for i in range(100)]
        lines.append(rx_line(1000 + 100 * 16667, 100, open_ns=1_000_500))
        entry = gate(bench.evaluate(log_from(lines)), self.RX)
        self.assertEqual(entry["verdict"], "FAIL")

    def test_the_sender_gate_reads_role_as_tx_records(self):
        rx = log_from([boot_line("B")])
        tx = log_from([boot_line("A")] + [
            f"OBB1 tx t={1000 + i} plane=rt e=1 c={i} sz=113 enc=6000 seal=70000 link=20000 st=OK"
            for i in range(50)])
        entry = gate(bench.evaluate(rx, tx), self.TX)
        self.assertEqual(entry["verdict"], "PASS")
        self.assertIn("76.0", entry["value"])

    def test_without_role_as_records_the_sender_gate_falls_back_to_the_microbenchmark(self):
        lines = [boot_line("B"),
                 "OBB1 mb role=A case=sixteen_full body=77 frame=105 n=1000 bad=0 "
                 "enc_p50=5000 enc_p95=5100 enc_p99=5200 enc_max=9000 enc_min=4900 "
                 "seal_p50=60000 seal_p95=61000 seal_p99=62000 seal_max=90000 seal_min=59000 "
                 "open_p50=70000 open_p95=71000 open_p99=72000 open_max=99000 open_min=69000 "
                 "dec_p50=3000 dec_p95=3100 dec_p99=3200 dec_max=5000 dec_min=2900"]
        entry = gate(bench.evaluate(log_from(lines)), self.TX)
        self.assertEqual(entry["verdict"], "PASS")
        self.assertIn("microbenchmark", entry["detail"])


class SizeAndVectorGateTests(unittest.TestCase):
    MB = ("OBB1 mb role=B case={case} body={body} frame={frame} n=10 bad=0 enc_p50=1 enc_p95=1 "
          "enc_p99=1 enc_max=1 enc_min=1 seal_p50=1 seal_p95=1 seal_p99=1 seal_max=1 seal_min=1 "
          "open_p50=1 open_p95=1 open_p99=1 open_max=1 open_min=1 dec_p50=1 dec_p95=1 dec_p99=1 "
          "dec_max=1 dec_min=1")

    def test_the_size_gates_read_the_measured_bodies_and_frames(self):
        lines = [boot_line("B"), self.MB.format(case="sixteen_full", body=77, frame=105),
                 self.MB.format(case="max_frame", body=222, frame=250)]
        result = bench.evaluate(log_from(lines))
        self.assertEqual(gate(result, "Full 16-value RT body, 180 bytes")["verdict"], "PASS")
        self.assertEqual(gate(result, "Protected ESP-NOW payload, 250 bytes")["verdict"], "PASS")

    def test_a_frame_over_250_bytes_fails(self):
        lines = [boot_line("B"), self.MB.format(case="max_frame", body=223, frame=251)]
        result = bench.evaluate(log_from(lines))
        self.assertEqual(gate(result, "Protected ESP-NOW payload, 250 bytes")["verdict"], "FAIL")

    def test_a_round_trip_mismatch_in_any_microbenchmark_fails_the_vector_gate(self):
        lines = [boot_line("B")] + vec_lines() + [
            self.MB.format(case="eight_sparse", body=45, frame=73).replace("bad=0", "bad=3")]
        result = bench.evaluate(log_from(lines))
        self.assertEqual(gate(result, "Vector classes 1 to 8 and 13 on board B")["verdict"], "FAIL")

    def test_each_board_must_pass_classes_three_to_five(self):
        rx = log_from([boot_line("B")] + vec_lines())
        tx = log_from([boot_line("A")] + vec_lines(fail_class=4))
        result = bench.evaluate(rx, tx)
        self.assertEqual(gate(result, "Vector classes 1 to 8 and 13 on board B")["verdict"], "PASS")
        self.assertEqual(gate(result, "Vector classes 1 to 8 and 13 on board A")["verdict"], "FAIL")

    def test_a_board_with_no_vector_records_is_not_measured(self):
        result = bench.evaluate(log_from([boot_line("B")]))
        self.assertEqual(gate(result, "Vector classes 1 to 8 and 13 on board B")["verdict"], "NOT MEASURED")
        self.assertEqual(gate(result, "Vector classes 1 to 8 and 13 on board A")["verdict"], "NOT MEASURED")


class CtlVectorClassTests(unittest.TestCase):
    def test_a_board_that_does_not_report_class_13_is_not_measured(self):
        result = bench.evaluate(log_from([boot_line("B")] + vec_lines(without=(13,))))
        entry = gate(result, "Vector classes 1 to 8 and 13 on board B")
        self.assertEqual(entry["verdict"], "NOT MEASURED")
        self.assertIn("13", entry["detail"])

    def test_a_failure_in_class_13_fails_the_board(self):
        result = bench.evaluate(log_from([boot_line("B")] + vec_lines(fail_class=13)))
        self.assertEqual(gate(result, "Vector classes 1 to 8 and 13 on board B")["verdict"], "FAIL")


class AllocationAndFailClosedGateTests(unittest.TestCase):
    ALLOC = "Zero dynamic allocation in steady state"
    CLOSED = "Hostile inputs fail closed"

    def test_a_heap_window_with_no_allocation_and_steady_blocks_passes(self):
        lines = [boot_line("B")] + [stat_line(1_000_000 * s) for s in range(1, 40)]
        lines.append("OBB1 heap t=40000000 role=B window_s=10 allocs=0 capacity=64")
        entry = gate(bench.evaluate(log_from(lines)), self.ALLOC)
        self.assertEqual(entry["verdict"], "PASS", entry)

    def test_any_traced_allocation_fails(self):
        lines = [boot_line("B"), "OBB1 heap t=4 role=B window_s=10 allocs=2 capacity=64"]
        self.assertEqual(gate(bench.evaluate(log_from(lines)), self.ALLOC)["verdict"], "FAIL")

    def test_allocated_blocks_that_keep_growing_after_warm_up_fail(self):
        lines = [boot_line("B")] + [stat_line(1_000_000 * s, blocks=300 + s) for s in range(1, 40)]
        lines.append("OBB1 heap t=40000000 role=B window_s=10 allocs=0 capacity=64")
        self.assertEqual(gate(bench.evaluate(log_from(lines)), self.ALLOC)["verdict"], "FAIL")

    def test_no_heap_window_is_not_measured(self):
        lines = [boot_line("B"), stat_line(1_000_000)]
        self.assertEqual(gate(bench.evaluate(log_from(lines)), self.ALLOC)["verdict"],
                         "NOT MEASURED")

    def test_every_hostile_input_refused_with_no_reset_and_no_corruption_passes(self):
        lines = [boot_line("B"), stat_line(5_000_000, rej_BAD_TAG=10, rej_REPLAY=12,
                                           rej_STALE_EPOCH=3, rej_FOREIGN_PROJECT=4)]
        entry = gate(bench.evaluate(log_from(lines)), self.CLOSED)
        self.assertEqual(entry["verdict"], "PASS", entry)
        self.assertIn("unknown-critical", entry["detail"])

    def test_a_fault_never_injected_leaves_the_gate_unmeasured(self):
        lines = [boot_line("B"), stat_line(5_000_000, rej_BAD_TAG=10, rej_REPLAY=12)]
        entry = gate(bench.evaluate(log_from(lines)), self.CLOSED)
        self.assertEqual(entry["verdict"], "NOT MEASURED")
        self.assertIn("STALE_EPOCH", entry["detail"])

    def test_a_value_that_got_through_fails_it(self):
        lines = [boot_line("B"), stat_line(5_000_000, rej_BAD_TAG=10, rej_REPLAY=12,
                                           rej_STALE_EPOCH=3, rej_FOREIGN_PROJECT=4, val_err=1)]
        self.assertEqual(gate(bench.evaluate(log_from(lines)), self.CLOSED)["verdict"], "FAIL")

    def test_an_unplanned_restart_of_the_receiver_fails_it(self):
        lines = [boot_line("B"), stat_line(5_000_000, rej_BAD_TAG=10, rej_REPLAY=12,
                                           rej_STALE_EPOCH=3, rej_FOREIGN_PROJECT=4),
                 boot_line("B").replace("reset=1", "reset=4")]
        entry = gate(bench.evaluate(log_from(lines)), self.CLOSED)
        self.assertEqual(entry["verdict"], "FAIL")
        self.assertIn("restart", entry["detail"])


CTL_STATUS = "ctl GetStatus on a clean link: every one complete, matched, within 500 ms"
CTL_ECHO = "ctl Echo byte-identical at every size, both ways"
CTL_MUTATE = "ctl mutation from a radio peer refused, nothing changed"
CTL_ENDS = "ctl every opened stream ends exactly once"
CTL_LOSS = "ctl under receive loss: every stream ends explicitly, in bound"
CTL_KEYS = "ctl keys: a wrong LMK or no encrypted peer delivers nothing"
ECHO_SIZES = (0, 64, 200, 211, 212, 600, 1024)


def ctl_pair(t, sid, kind, close="COMPLETE", us=30_000, app="OK", check="1", size=0, drop=0,
             keys="good", rtx=0, peer=1):
    """One stream: its open record and its end record, as the initiating board prints them."""
    common = f"peer={peer} sid={sid} kind={kind} bytes={size} drop={drop} keys={keys}"
    return [f"OBB1 ctl_open t={t} {common}",
            f"OBB1 ctl_end t={t + us} {common} close={close} us={us} rtx={rtx} app={app} check={check}"]


def ctl_log(role, streams, tail_us=5_000_000):
    """A capture of `role` holding these streams, and a stat record `tail_us` after the last."""
    lines = [boot_line(role)]
    last = 1000
    for stream in streams:
        lines.extend(stream)
        last = max(last, int(stream[-1].split("t=")[1].split()[0]))
    lines.append(stat_line(last + tail_us))
    return log_from(lines)


def status_streams(count, **overrides):
    return [ctl_pair(10_000 + 100_000 * index, 0x8000 + index, "status", **overrides)
            for index in range(count)]


def echo_streams(start_sid, sizes):
    return [ctl_pair(20_000_000 + 200_000 * index, start_sid + index, "echo", app="-", size=size)
            for index, size in enumerate(sizes)]


class CtlGateTests(unittest.TestCase):
    def test_with_no_ctl_records_every_ctl_gate_is_not_measured(self):
        result = bench.evaluate(log_from([boot_line("B")]))
        for name in (CTL_STATUS, CTL_ECHO, CTL_MUTATE, CTL_ENDS, CTL_LOSS, CTL_KEYS):
            self.assertEqual(gate(result, name)["verdict"], "NOT MEASURED", name)

    def test_getstatus_passes_only_when_every_one_completes_matched_within_500_ms(self):
        entry = gate(bench.evaluate(ctl_log("B", status_streams(100))), CTL_STATUS)
        self.assertEqual(entry["verdict"], "PASS")
        self.assertIn("p99", entry["value"])
        late = status_streams(99) + [ctl_pair(50_000_000, 0x9999, "status", us=600_000)]
        self.assertEqual(gate(bench.evaluate(ctl_log("B", late)), CTL_STATUS)["verdict"], "FAIL")
        unmatched = status_streams(99) + [ctl_pair(50_000_000, 0x9999, "status", check="0")]
        self.assertEqual(gate(bench.evaluate(ctl_log("B", unmatched)), CTL_STATUS)["verdict"], "FAIL")

    def test_a_link_where_every_getstatus_times_out_explicitly_fails(self):
        # Ending explicitly is the floor, not the gate: on a clean link the answer must arrive.
        timeouts = status_streams(50, close="TIMEOUT", app="-", check="-", us=500_000)
        self.assertEqual(gate(bench.evaluate(ctl_log("B", timeouts)), CTL_STATUS)["verdict"], "FAIL")

    def test_echo_needs_every_size_both_ways_and_identical_bytes(self):
        role_b = ctl_log("B", echo_streams(0x8100, ECHO_SIZES))
        role_a = ctl_log("A", echo_streams(0x0100, ECHO_SIZES))
        self.assertEqual(gate(bench.evaluate(role_b, role_a), CTL_ECHO)["verdict"], "PASS")
        missing = ctl_log("A", echo_streams(0x0100, [size for size in ECHO_SIZES if size != 200]))
        entry = gate(bench.evaluate(role_b, missing), CTL_ECHO)
        self.assertEqual(entry["verdict"], "NOT MEASURED")
        self.assertIn("200", entry["detail"])
        changed = echo_streams(0x8100, ECHO_SIZES)
        changed[3] = ctl_pair(30_000_000, 0x8199, "echo", app="-", size=211, check="0")
        self.assertEqual(gate(bench.evaluate(ctl_log("B", changed), role_a), CTL_ECHO)["verdict"], "FAIL")

    def test_a_mutation_passes_only_refused_exactly_with_nothing_changed(self):
        refused = [ctl_pair(10_000, 0x8001, "mutate", app="PERMISSION_DENIED")]
        self.assertEqual(gate(bench.evaluate(ctl_log("B", refused)), CTL_MUTATE)["verdict"], "PASS")
        applied = [ctl_pair(10_000, 0x8001, "mutate", app="OK")]
        self.assertEqual(gate(bench.evaluate(ctl_log("B", applied)), CTL_MUTATE)["verdict"], "FAIL")
        changed = [ctl_pair(10_000, 0x8001, "mutate", app="PERMISSION_DENIED", check="0")]
        self.assertEqual(gate(bench.evaluate(ctl_log("B", changed)), CTL_MUTATE)["verdict"], "FAIL")

    def test_every_opened_stream_must_end_exactly_once(self):
        self.assertEqual(gate(bench.evaluate(ctl_log("B", status_streams(10))), CTL_ENDS)["verdict"],
                         "PASS")
        orphan = status_streams(10) + [["OBB1 ctl_open t=60000000 peer=1 sid=40000 kind=status "
                                        "bytes=0 drop=0 keys=good"]]
        self.assertEqual(gate(bench.evaluate(ctl_log("B", orphan)), CTL_ENDS)["verdict"], "FAIL")
        # A capture that stops before the longest deadline cannot judge the last open.
        too_soon = ctl_log("B", orphan, tail_us=1_000_000)
        self.assertEqual(gate(bench.evaluate(too_soon), CTL_ENDS)["verdict"], "NOT MEASURED")
        twice = status_streams(10)
        twice[0] = twice[0] + [twice[0][1]]
        self.assertEqual(gate(bench.evaluate(ctl_log("B", twice)), CTL_ENDS)["verdict"], "FAIL")

    def test_under_loss_every_stream_ends_explicitly_within_its_bound(self):
        lossy = status_streams(20, drop=100000) + status_streams(5, drop=100000, close="TIMEOUT",
                                                                  app="-", check="-", us=500_000)
        self.assertEqual(gate(bench.evaluate(ctl_log("B", lossy)), CTL_LOSS)["verdict"], "PASS")
        slow = lossy + [ctl_pair(90_000_000, 0x9000, "status", drop=100000, us=3_500_000)]
        self.assertEqual(gate(bench.evaluate(ctl_log("B", slow)), CTL_LOSS)["verdict"], "FAIL")

    def test_keys_a_wrong_lmk_or_no_peer_delivers_nothing_and_the_pmk_is_only_recorded(self):
        cases = (status_streams(3)
                 + [ctl_pair(70_000_000 + i, 0xA000 + i, "status", keys="lmk_bad", close="TIMEOUT",
                             app="-", check="-", us=500_000) for i in range(3)]
                 + [ctl_pair(80_000_000 + i, 0xB000 + i, "status", keys="unpeer", close="TIMEOUT",
                             app="-", check="-", us=500_000) for i in range(3)]
                 + [ctl_pair(90_000_000 + i, 0xC000 + i, "status", keys="pmk_bad") for i in range(3)])
        entry = gate(bench.evaluate(ctl_log("B", cases)), CTL_KEYS)
        self.assertEqual(entry["verdict"], "PASS")
        self.assertIn("pmk_bad", entry["detail"])
        leaked = cases + [ctl_pair(95_000_000, 0xA999, "status", keys="lmk_bad")]
        self.assertEqual(gate(bench.evaluate(ctl_log("B", leaked)), CTL_KEYS)["verdict"], "FAIL")


CTL_TRANSCRIPT_DIR = os.path.join(BENCH_DIR, "components", "bench_core", "test")


def ctl_transcript(role):
    """What the firmware's ctl driver printed on `role`'s board in bench_ctl_test, which runs
    both roles over two radio sessions on link_loopback and fails when these committed lines are
    not what the driver prints."""
    return support.read(os.path.join(CTL_TRANSCRIPT_DIR, f"ctl_records_{role.lower()}.txt")).splitlines()


class CtlRecordContractTests(unittest.TestCase):
    """The ctl records are one contract tested from both ends: bench_ctl_test pins what the
    driver prints to the committed transcripts, and here bench.py reads those same lines. A
    field renamed on either side fails one of the two."""

    OPEN_FIELDS = {"t", "peer", "sid", "kind", "bytes", "drop", "keys"}
    END_FIELDS = OPEN_FIELDS | {"close", "us", "rtx", "app", "check"}

    def captures(self):
        logs = {}
        for role in ("A", "B"):
            lines = ctl_transcript(role)
            times = [int(record[1]["t"]) for record in map(bench.parse_record, lines) if record]
            # A capture that runs on past the longest deadline, so every open can be judged.
            logs[role] = log_from([boot_line(role)] + lines + [stat_line(max(times) + 5_000_000)])
        return logs

    def test_the_drivers_records_carry_exactly_the_fields_the_gates_read(self):
        for role in ("A", "B"):
            records = [record for record in map(bench.parse_record, ctl_transcript(role)) if record]
            self.assertTrue(records, role)
            for kind, fields in records:
                self.assertIn(kind, ("ctl_open", "ctl_end"))
                self.assertEqual(set(fields), self.END_FIELDS if kind == "ctl_end" else self.OPEN_FIELDS,
                                 (role, kind, fields))
                self.assertIn(fields["kind"], ("status", "echo", "mutate"))
                self.assertIn(fields["keys"], ("good", "lmk_bad", "pmk_bad", "unpeer"))
                if kind == "ctl_end":
                    self.assertIn(fields["check"], ("1", "0", "-"))

    def test_every_ctl_gate_passes_on_what_the_driver_prints(self):
        logs = self.captures()
        result = bench.evaluate(logs["B"], logs["A"])
        for name in (CTL_STATUS, CTL_ECHO, CTL_MUTATE, CTL_ENDS, CTL_LOSS, CTL_KEYS):
            entry = gate(result, name)
            self.assertEqual(entry["verdict"], "PASS", entry)


class ReportTests(unittest.TestCase):

    def test_the_rendered_report_names_every_gate_and_its_verdict(self):
        result = bench.evaluate(log_from(streaming_run(5)))
        text = bench.render(result)
        for entry in result["gates"]:
            self.assertIn(entry["name"], text)
            self.assertIn(entry["verdict"], text)

    def test_the_report_command_exits_nonzero_on_a_failed_gate(self):
        with tempfile.TemporaryDirectory() as directory:
            good = os.path.join(directory, "b.log")
            with open(good, "w", encoding="utf-8") as handle:
                handle.write("\n".join(streaming_run(5)) + "\n")
            bad = os.path.join(directory, "bad.log")
            with open(bad, "w", encoding="utf-8") as handle:
                handle.write("\n".join([boot_line("B")] + vec_lines(fail_class=3)) + "\n")
            tool = os.path.join(BENCH_DIR, "bench.py")
            ran_good = subprocess.run([sys.executable, tool, "report", good],
                                      capture_output=True, text=True, check=False)
            ran_bad = subprocess.run([sys.executable, tool, "report", bad],
                                     capture_output=True, text=True, check=False)
        self.assertEqual(ran_good.returncode, 0, ran_good.stderr)
        self.assertEqual(ran_bad.returncode, 1, ran_bad.stdout + ran_bad.stderr)
        self.assertIn("FAIL", ran_bad.stdout)

    def test_documented_commands_are_single_lines(self):
        # The owner's terminal does not take backslash continuations.
        for name in ("README.md", "bench.py"):
            with open(os.path.join(BENCH_DIR, name), "r", encoding="utf-8") as handle:
                for number, line in enumerate(handle, start=1):
                    self.assertFalse(line.rstrip("\n").endswith(" \\"),
                                     f"{name}:{number} continues a command onto another line")


class CaptureMarkerTests(unittest.TestCase):
    """A board's USB-Serial-JTAG port holds what the board printed while nobody read it, and a
    capture opens on that. The report keeps nothing from before the board's echo of the
    capture's marker, and never measures an interval across a marker."""

    NAME = "60 Hz inter-arrival over the one-hour run"

    @staticmethod
    def held_lines():
        # Role B booted and streamed while nobody listened. Its USB driver kept the first
        # records and dropped the rest until the capture opened, 43 s later.
        return [boot_line("B")] + [rx_line(2_000_000 + i * PERIOD_60HZ_US, i) for i in range(20)]

    def test_records_held_from_before_the_capture_are_not_a_43_second_outage(self):
        fresh = streaming_run(3601, start_us=45_000_000)[1:]
        result = bench.evaluate(log_from(self.held_lines() + [mark_line()] + fresh))
        entry = gate(result, self.NAME)
        self.assertEqual(entry["verdict"], "PASS", entry)

    def test_records_before_the_first_marker_are_dropped_and_counted(self):
        fresh = [rx_line(45_000_000 + i * PERIOD_60HZ_US, 100 + i) for i in range(5)]
        log = log_from(self.held_lines() + [mark_line()] + fresh)
        self.assertEqual([len(segment.rx) for segment in log.segments], [5])
        self.assertEqual(log.boots, [])
        warnings = bench.evaluate(log)["warnings"]
        self.assertTrue(any("21 records" in note for note in warnings), warnings)

    def test_an_interval_never_spans_two_captures(self):
        # Two captures appended to one file: the board ran on unheard between them.
        first = [rx_line(2_000_000 + i * PERIOD_60HZ_US, i) for i in range(600)]
        second = [rx_line(60_000_000 + i * PERIOD_60HZ_US, 5000 + i) for i in range(600)]
        log = log_from([mark_line(t=1_000_000, token="aa")] + first + [mark_line(t=59_000_000, token="bb")] + second)
        intervals = bench.rx_intervals(log)
        self.assertEqual(len(intervals["segments"]), 2)
        self.assertEqual(intervals["unexplained"], [])
        self.assertLess(max(intervals["all"]), 20_000)

    def test_a_log_without_a_marker_still_reports_and_says_stale_records_cannot_be_excluded(self):
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "b.log")
            with open(path, "w", encoding="utf-8") as handle:
                handle.write("\n".join(streaming_run(5)) + "\n")
            ran = subprocess.run([sys.executable, os.path.join(BENCH_DIR, "bench.py"), "report", path],
                                 capture_output=True, text=True, check=False)
        self.assertEqual(ran.returncode, 0, ran.stderr)
        self.assertIn("no capture marker", ran.stdout)
        self.assertIn("cannot be excluded", ran.stdout)
        self.assertIn("60 Hz inter-arrival", ran.stdout)

    def test_the_role_comes_from_the_marker_when_the_capture_saw_no_boot(self):
        self.assertEqual(log_from([mark_line(role="A")]).role(), "A")

    def test_after_a_marker_every_boot_is_a_restart_during_the_capture(self):
        lines = [mark_line(), stat_line(5_000_000, rej_BAD_TAG=10, rej_REPLAY=12, rej_STALE_EPOCH=3,
                                        rej_FOREIGN_PROJECT=4),
                 boot_line("B").replace("reset=1", "reset=4")]
        entry = gate(bench.evaluate(log_from(lines)), "Hostile inputs fail closed")
        self.assertEqual(entry["verdict"], "FAIL", entry)
        self.assertIn("reset reason 4", entry["detail"])


class TruncatedRecordTests(unittest.TestCase):
    """A line that did not fit its buffer on the board ends with `truncated=1`."""

    CUT_STAT = ("OBB1 stat t=5000000 role=B rej_BAD_TAG=10 rej_REPLAY=12 rej_STALE_EPOCH=3 "
                "rej_FOREIGN_PROJECT=4 truncated=1")

    def test_a_record_cut_on_the_board_is_reported(self):
        warnings = bench.evaluate(log_from([mark_line(), self.CUT_STAT]))["warnings"]
        self.assertTrue(any("cut on the board" in note and "stat 1" in note for note in warnings), warnings)

    def test_a_cut_final_stat_record_does_not_pass_the_fail_closed_gate(self):
        # val_err and the other integrity counters were cut off, not zero.
        entry = gate(bench.evaluate(log_from([mark_line(), self.CUT_STAT])), "Hostile inputs fail closed")
        self.assertEqual(entry["verdict"], "NOT MEASURED", entry)
        self.assertIn("cut", entry["detail"])

    def test_every_key_the_firmware_writes_fits_the_key_bound(self):
        header = support.read(os.path.join(BENCH_DIR, "components", "bench_core", "include", "obduck",
                                           "bench", "records.hpp"))
        bound = re.search(r"MAX_KEY_CHARS\s*=\s*(\d+)", header)
        self.assertIsNotNone(bound, "records.hpp declares no MAX_KEY_CHARS")
        source = support.read(os.path.join(BENCH_DIR, "firmware", "main", "bench_main.cpp"))
        keys = re.findall(r"\.add(?:_unsigned|_text|_fixed|_hex)?\(\s*\"([^\"]+)\"", source)
        self.assertGreater(len(keys), 50)
        self.assertEqual([key for key in keys if len(key) > int(bound.group(1))], [])


class FakeBoard:
    """A bench board on its USB-Serial-JTAG port, as pyserial shows it to `capture`, and the
    capture's clock. `held` is what the board queued while nobody read the port. Once the port
    is open it sends `live`, one chunk every `period` seconds whatever the host does, and answers
    `mark <token>` as the firmware does, `busy_s` later when its command task is busy, or
    refuses it as an image older than the marker does. A read that finds nothing waits for the
    next chunk or the port's timeout."""

    def __init__(self, held=(), live=(), period=0.02, knows_mark=True, busy_s=0):
        self.now = 1_767_000_000.0
        self.timeout = 0.5
        self.ready = [self.chunk(item) for item in held]
        self.live = [self.chunk(item) for item in live]
        self.period = period
        self.next_live = self.now + period
        self.knows_mark = knows_mark
        self.busy_s = busy_s
        self.answers = []
        self.written = []

    @staticmethod
    def chunk(item):
        return item if isinstance(item, bytes) else (item + "\n").encode("ascii")

    def time(self):
        return self.now

    def monotonic(self):
        return self.now

    def sleep(self, seconds):
        self.now = self.now + seconds

    def arrive(self):
        while self.answers and self.answers[0][0] <= self.now:
            self.ready.append(self.answers.pop(0)[1])
        while self.live and self.next_live <= self.now:
            self.ready.append(self.live.pop(0))
            self.next_live = self.next_live + self.period

    def read(self, size=1):
        self.arrive()
        if not self.ready:
            limit = self.now + (self.timeout or 0)
            if not self.live or self.next_live > limit:
                self.now = limit
                return b""
            self.now = self.next_live
            self.arrive()
        self.now = self.now + 0.0005
        return self.ready.pop(0)

    def readline(self):
        return self.read()

    @property
    def in_waiting(self):
        self.arrive()
        return sum(len(chunk) for chunk in self.ready)

    def write(self, data):
        self.written.append(bytes(data))
        words = bytes(data).decode("ascii").split()
        if words and words[0] == "mark":
            if self.knows_mark:
                answers = [b"OBB1 cmd t=1 result=OK\n", f"OBB1 mark t=2 role=B token={words[1]}\n".encode("ascii")]
            else:
                answers = [b"OBB1 cmd t=1 result=UNKNOWN_COMMAND\n"]
            self.answers.extend((self.now + self.busy_s, answer) for answer in answers)
            self.arrive()
        return len(data)

    def flush(self):
        pass

    def close(self):
        pass


def run_capture(board, reset=False, duration=40):
    """`bench.py capture` against a FakeBoard: (exit status, the file it wrote, its stderr)."""
    with tempfile.TemporaryDirectory() as directory:
        out = os.path.join(directory, "capture.log")
        args = argparse.Namespace(port="/dev/cu.fake", mac=None, out=out, duration=duration, reset=reset)
        errors = io.StringIO()
        with contextlib.ExitStack() as stack:
            stack.enter_context(mock.patch.object(bench, "open_port", lambda *_args, **_kwargs: board))
            stack.enter_context(mock.patch.object(bench, "time", board))
            stack.enter_context(mock.patch.object(bench.sys, "stdin", io.StringIO()))
            stack.enter_context(contextlib.redirect_stdout(io.StringIO()))
            stack.enter_context(contextlib.redirect_stderr(errors))
            status = bench.command_capture(args)
        text = support.read(out) if os.path.exists(out) else ""
    return status, text, errors.getvalue()


class CaptureTests(unittest.TestCase):
    """What `capture` writes, from a board that held stale lines and streams fresh ones."""

    HELD = (["ESP-ROM:esp32s3-20210327", "OBB1 boot t=900000 role=B reset=1 epoch=3"] +
            [rx_line(2_000_000 + i * PERIOD_60HZ_US, i) for i in range(20)] +
            [b"OBB1 rx t=2400000 e=1 c=2"])
    LIVE = [rx_line(45_000_000 + i * PERIOD_60HZ_US, 2000 + i) for i in range(600)]

    def assert_only_fresh(self, text):
        lines = text.splitlines()
        self.assertTrue(lines, "the capture wrote nothing")
        self.assertEqual((bench.parse_record(lines[0]) or (None,))[0], "mark", lines[0])
        self.assertNotIn("ESP-ROM", text)
        self.assertNotIn("t=900000 ", text)
        log = bench.load_lines(lines)
        times = [int(record["t"]) for segment in log.segments for record in segment.rx]
        self.assertTrue(times)
        self.assertGreaterEqual(min(times), 45_000_000)
        self.assertIn(self.LIVE[-1], text)

    def test_a_capture_writes_nothing_the_board_held_from_before_it_opened(self):
        status, text, _ = run_capture(FakeBoard(self.HELD, self.LIVE))
        self.assertEqual(status, 0)
        self.assert_only_fresh(text)

    def test_the_marker_alone_keeps_out_held_lines_when_the_drain_ends_early(self):
        # A streaming board is never quiet, so the drain stops at its limit; here, at once.
        with mock.patch.object(bench, "DRAIN_LIMIT_S", 0, create=True):
            status, text, _ = run_capture(FakeBoard(self.HELD, self.LIVE))
        self.assertEqual(status, 0)
        self.assert_only_fresh(text)

    def test_a_line_split_across_reads_is_written_whole(self):
        # readline() returned at its timeout half way through a line; the rest came next.
        live = [b"OBB1 rx t=100 e=1 c=", "7 sz=65 topic=1 g=1 tus=100 open=1 dec=1 val=1 rssi=-40 ok=1",
                rx_line(16767, 8)]
        status, text, _ = run_capture(FakeBoard((), live, period=1.0), duration=10)
        self.assertEqual(status, 0)
        self.assertIn("OBB1 rx t=100 e=1 c=7 sz=65 topic=1 g=1 tus=100 open=1 dec=1 val=1 rssi=-40 ok=1\n",
                      text)
        rx = [record for segment in bench.load_lines(text.splitlines()).segments for record in segment.rx]
        self.assertEqual([(record.get("c"), record.get("ok")) for record in rx], [("7", "1"), ("8", "1")])

    def test_a_board_that_does_not_know_the_marker_is_captured_with_a_warning(self):
        status, text, errors = run_capture(FakeBoard((), self.LIVE, knows_mark=False))
        self.assertEqual(status, 0)
        self.assertIn("marker", errors)
        self.assertIn("UNKNOWN_COMMAND", errors)
        self.assertIn(self.LIVE[-1], text)
        self.assertNotIn("OBB1 mark", text)

    def test_a_marker_echoed_late_is_kept_and_said_to_cut_off_what_came_before_it(self):
        # The board was in a sweep when the capture opened; the echo came 8 s later.
        status, text, errors = run_capture(FakeBoard((), self.LIVE, busy_s=8))
        self.assertEqual(status, 0)
        self.assertIn("had not echoed", errors)
        self.assertIn("echoed the capture marker late", errors)
        log = bench.load_lines(text.splitlines())
        self.assertEqual(len(log.marks), 1)
        self.assertGreater(log.discarded, 0)
        self.assertIn(self.LIVE[-1], text)

    def test_reset_restarts_the_board_after_its_marker_so_the_boot_record_is_kept(self):
        board = FakeBoard((), self.LIVE)
        run_capture(board, reset=True)
        self.assertEqual(len(board.written), 2, board.written)
        self.assertTrue(board.written[0].startswith(b"mark "), board.written)
        self.assertEqual(board.written[1], b"reboot\n")


class ProductIsolationTests(unittest.TestCase):
    """D-060: no product build links bench keys or bench code. The bench keeps its code
    outside lib_firmware/components, which is the only directory the products search."""

    PRODUCTS = ("fw_hub", "fw_gauge", "fw_bridge")

    def test_no_product_searches_a_directory_the_bench_lives_in(self):
        for product in self.PRODUCTS:
            path = os.path.join(support.REPO_ROOT, product, "CMakeLists.txt")
            if not os.path.isfile(path):
                continue
            text = support.read(path)
            self.assertNotIn("protocol_bench", text, product)
            for directory in re.findall(r"EXTRA_COMPONENT_DIRS\s+\"([^\"]+)\"", text):
                self.assertTrue(directory.endswith("lib_firmware/components"), (product, directory))

    def test_bench_code_is_not_a_shared_component_and_no_shared_component_names_it(self):
        components = os.path.join(support.REPO_ROOT, "lib_firmware", "components")
        self.assertFalse(os.path.exists(os.path.join(components, "bench_core")))
        for root, _, files in os.walk(components):
            for name in files:
                if name == "CMakeLists.txt":
                    self.assertNotIn("bench_core", support.read(os.path.join(root, name)), root)

    def test_the_bench_broadcast_key_is_written_into_no_product_source(self):
        # The generated tables live only in build directories. The vector's broadcast key,
        # as a C array would spell it, must appear in no source a product compiles.
        needle = "0xa0, 0xa1, 0xa2, 0xa3, 0xa4, 0xa5"
        for top in ("lib_firmware/components",) + self.PRODUCTS:
            base = os.path.join(support.REPO_ROOT, top)
            for root, dirs, files in os.walk(base):
                dirs[:] = [d for d in dirs if d not in ("managed_components", "build")]
                for name in files:
                    if name.endswith((".c", ".cpp", ".h", ".hpp", ".inc")):
                        text = support.read(os.path.join(root, name))
                        self.assertNotIn(needle, text, os.path.join(root, name))


if __name__ == "__main__":
    unittest.main()
