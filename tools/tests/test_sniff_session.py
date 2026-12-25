"""The sniffing session recorder (tools/sniff_session.py), against a fake SLCAN port."""

import json
import os
import tempfile
import threading
import time
import unittest

import support

import sniff_session
from obduck_schema import candump, tester


class FakeSerial:
    """Replays queued SLCAN bytes, then times out with b"" like pyserial does."""

    def __init__(self, incoming):
        self.incoming = bytearray(incoming)
        self.written = bytearray()
        self.resets = 0
        self.closed = False
        self.lock = threading.Lock()

    def read(self, size):
        with self.lock:
            if not self.incoming:
                time.sleep(0.002)
                return b""
            chunk = bytes(self.incoming[:size])
            del self.incoming[:size]
            return chunk

    def write(self, data):
        self.written += data

    def reset_input_buffer(self):
        self.resets += 1

    def close(self):
        self.closed = True

    def drained(self):
        with self.lock:
            return not self.incoming


class ScriptedAsk:
    """Answers prompts in order; the stop prompt waits until the port is drained."""

    def __init__(self, answers, port_holder):
        self.answers = list(answers)
        self.prompts = []
        self.port_holder = port_holder

    def __call__(self, prompt):
        self.prompts.append(prompt)
        if "Enter to stop" in prompt:
            deadline = time.time() + 5.0
            while time.time() < deadline and not self.port_holder[0].drained():
                time.sleep(0.005)
            time.sleep(0.02)
        return self.answers.pop(0) if self.answers else ""


class PhaseTableTests(unittest.TestCase):
    def test_numbers_and_files_are_unique_and_in_order(self):
        numbers = [phase.number for phase in sniff_session.PHASES]
        self.assertEqual(numbers, list(range(len(numbers))))
        self.assertEqual(len(set(phase.filename for phase in sniff_session.PHASES)), len(numbers))
        self.assertEqual(sniff_session.PHASES[0].filename, "00-ign-on-no-ap.log")
        for phase in sniff_session.PHASES:
            self.assertIn(phase.engine, ("off", "idle", "rev"))

    def test_phase_selection(self):
        selected = sniff_session.select_phases("2,4-6")
        self.assertEqual([phase.number for phase in selected], [2, 4, 5, 6])
        self.assertEqual(len(sniff_session.select_phases(None)), len(sniff_session.PHASES))
        with self.assertRaises(ValueError):
            sniff_session.select_phases("99")

    def test_the_list_mentions_every_phase(self):
        completed = support.run_tool("sniff_session.py", "--list")
        self.assertEqual(completed.returncode, 0, completed.stderr)
        for phase in sniff_session.PHASES:
            self.assertIn(phase.slug, completed.stdout)


class GitWorkTreeTests(unittest.TestCase):
    def test_a_directory_inside_the_repository_is_refused(self):
        self.assertTrue(sniff_session.inside_git_work_tree(os.path.join(support.REPO_ROOT, "captures")))
        with tempfile.TemporaryDirectory() as directory:
            self.assertFalse(sniff_session.inside_git_work_tree(directory))

    def test_the_command_line_refuses_it_before_touching_a_port(self):
        completed = support.run_tool("sniff_session.py", "--out", os.path.join(support.REPO_ROOT, "captures"), "--port", "/dev/null")
        self.assertNotEqual(completed.returncode, 0)
        self.assertIn("inside a git work tree", completed.stderr)
        self.assertFalse(os.path.exists(os.path.join(support.REPO_ROOT, "captures")))


class RecordingTests(unittest.TestCase):
    SLCAN_STREAM = (
        b"\rV0101\r"
        b"t1408D00C010000000000\r"
        b"t7E0802AA000000000000\r"
        b"t7E88103 9EAA210118F12\r"  # a garbage line with a space: must be counted, not crash
        b"t7E881039EAA210118F12\r"
        b"r1400\r"  # a remote frame is dropped
        b"\x07"  # a BELL
        b"t3608000000550000000012AB\r"  # with a 4-digit timestamp
    )

    def run_one_phase(self, directory):
        holder = [None]

        def open_port(path):
            holder[0] = FakeSerial(self.SLCAN_STREAM)
            return holder[0]

        said = []
        ask = ScriptedAsk(
            ["AP3-SUB-003", "1.7.4.2-23702", "Stage 1 v400", "", "", "", "ap reached the menu"],
            holder,
        )
        clock_value = [1700000000.0]

        def clock():
            clock_value[0] += 0.001
            return clock_value[0]

        session = sniff_session.Session(
            directory, "/dev/fake", 500000, open_port, ask, say=said.append, clock=clock, sleep=lambda seconds: None
        )
        code = session.run(sniff_session.select_phases("2"))
        return code, holder[0], said, ask, session

    def test_a_phase_is_recorded_as_candump_with_its_note(self):
        with tempfile.TemporaryDirectory() as directory:
            code, port, said, ask, session = self.run_one_phase(directory)
            self.assertEqual(code, 0, said)

            # The channel was opened at 500 kbit/s and closed again.
            self.assertEqual(port.written, b"C\rV\rS6\rO\rC\r")
            self.assertTrue(port.closed)

            path = os.path.join(directory, "02-ap-boot.log")
            frames = candump.load(path)
            self.assertEqual([frame.frame_id for frame in frames], [0x140, 0x7E0, 0x7E8, 0x360])
            self.assertEqual(frames[1].data, bytes.fromhex("02AA000000000000"))
            self.assertEqual(frames[3].data, bytes.fromhex("0000005500000000"))
            self.assertTrue(all(frame.interface == "slcan0" for frame in frames))
            self.assertTrue(all(frame.t_us > 1700000000 * 1000000 for frame in frames))
            self.assertEqual(frames, sorted(frames, key=lambda frame: frame.t_us))

            with open(os.path.join(directory, "session.json"), "r", encoding="utf-8") as handle:
                data = json.load(handle)
            self.assertEqual(data["format"], sniff_session.FORMAT)
            self.assertEqual(data["hub_slcan_version"], "0101")
            self.assertEqual(data["accessport"]["model"], "AP3-SUB-003")
            self.assertEqual(data["accessport"]["logging_type"], "unknown")
            self.assertEqual(len(data["phases"]), 1)
            phase = data["phases"][0]
            self.assertEqual((phase["number"], phase["file"], phase["frames"]), (2, "02-ap-boot.log", 4))
            self.assertEqual(phase["note"], "ap reached the menu")
            self.assertEqual(phase["bells"], 1)
            self.assertEqual(phase["malformed"], 1)

            with open(os.path.join(directory, "notes.md"), "r", encoding="utf-8") as handle:
                notes = handle.read()
            self.assertIn("Accessport: model AP3-SUB-003", notes)
            self.assertIn("phase 02 ap-boot: 4 frames", notes)
            self.assertIn("ap reached the menu", notes)

            # The recording feeds the classifier directly.
            report = tester.analyze(frames, "02-ap-boot.log")
            self.assertEqual(len(report.exchanges), 1)
            self.assertEqual(report.exchanges[0].classification.service, 0xAA)

    def test_a_session_resumes_and_a_rerun_phase_replaces_its_record(self):
        with tempfile.TemporaryDirectory() as directory:
            self.run_one_phase(directory)
            code, port, said, ask, session = self.run_one_phase(directory)
            self.assertEqual(code, 0, said)
            self.assertTrue(any("resuming" in line for line in said))
            # The Accessport questions are not asked again.
            self.assertFalse(any("Accessport model" in prompt for prompt in ask.prompts))
            with open(os.path.join(directory, "session.json"), "r", encoding="utf-8") as handle:
                data = json.load(handle)
            self.assertEqual(len(data["phases"]), 1)

    def test_skip_and_quit(self):
        with tempfile.TemporaryDirectory() as directory:
            answers = ["s", "q"]
            session = sniff_session.Session(
                directory, "/dev/fake", 500000, lambda path: self.fail("no port should open"), lambda prompt: answers.pop(0), say=lambda text: None
            )
            code = session.run(sniff_session.select_phases("0,1"), skip_questions=True)
            self.assertEqual(code, 1)
            self.assertFalse(os.path.exists(os.path.join(directory, "00-ign-on-no-ap.log")))

    def test_a_session_directory_inside_a_work_tree_is_refused(self):
        session = sniff_session.Session(
            os.path.join(support.REPO_ROOT, "captures"), "/dev/fake", 500000, None, lambda prompt: "", say=lambda text: None
        )
        with self.assertRaises(ValueError):
            session.run([])


if __name__ == "__main__":
    unittest.main()
