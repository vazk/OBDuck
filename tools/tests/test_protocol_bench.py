"""tools/protocol_bench/bench.py reads the boards' records and judges the acceptance gates.

The gates are rollout/PROTOCOL-BENCH.md's, and the numbers that decide them are computed here,
on the laptop, from the per-frame records role B streams. So the parsing and the arithmetic are
what is tested: a wrong percentile or a gap judged "explained" when it was not would let the
bench pass a radio that fails.

The records' text format is pinned on the firmware side by bench_core_test; these tests use the
same lines.
"""

import functools
import os
import re
import subprocess
import sys
import tempfile
import unittest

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


def vec_lines(fail_class=None):
    labels = ["nonce", "aead", "rt_body", "rt_float", "rt_time", "replay", "pair_root_kdf", "beacon"]
    lines = []
    for number, label in enumerate(labels, start=1):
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
        self.assertEqual(gate(result, "Vector classes 1 to 8 on board B")["verdict"], "FAIL")

    def test_each_board_must_pass_classes_three_to_five(self):
        rx = log_from([boot_line("B")] + vec_lines())
        tx = log_from([boot_line("A")] + vec_lines(fail_class=4))
        result = bench.evaluate(rx, tx)
        self.assertEqual(gate(result, "Vector classes 1 to 8 on board B")["verdict"], "PASS")
        self.assertEqual(gate(result, "Vector classes 1 to 8 on board A")["verdict"], "FAIL")

    def test_a_board_with_no_vector_records_is_not_measured(self):
        result = bench.evaluate(log_from([boot_line("B")]))
        self.assertEqual(gate(result, "Vector classes 1 to 8 on board B")["verdict"], "NOT MEASURED")
        self.assertEqual(gate(result, "Vector classes 1 to 8 on board A")["verdict"], "NOT MEASURED")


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


class ReportTests(unittest.TestCase):
    def test_the_ctl_gate_waits_for_the_transport_decision(self):
        entry = gate(bench.evaluate(log_from([boot_line("B")])),
                     "Pairwise CTL query within 500 ms under 60 Hz RT")
        self.assertEqual(entry["verdict"], "NOT MEASURED")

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
