"""The host replay fixture: a capture in, engineering units out."""

import os
import tempfile
import unittest

import support

from obduck_schema import candump, model, replay


class ReplayTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dictionary = model.load_dictionary(support.SIGNALS)
        cls.profile = replay.load_profile(support.PROFILE)
        cls.frames = replay.load_capture(support.CAPTURE)
        cls.samples, cls.stats = replay.decode_capture(
            cls.profile, cls.dictionary, cls.frames, publish_hz=20.0
        )

    def test_the_committed_capture_decodes_without_errors(self):
        self.assertEqual(self.stats.errors, [])
        self.assertGreater(self.stats.frames_decoded, 0)
        self.assertEqual(
            self.stats.frames_total, self.stats.frames_decoded + self.stats.frames_ignored
        )

    def test_frames_outside_the_profile_are_ignored_not_decoded(self):
        self.assertGreater(self.stats.frames_ignored, 0)

    def test_every_active_slot_is_produced(self):
        produced = set()
        for sample in self.samples:
            for group in sample.groups:
                produced.update(group.values)
        self.assertEqual(produced, {signal.slot for signal in self.dictionary.active_signals})

    def test_values_land_in_plausible_engineering_ranges(self):
        limits = {
            "engine_rpm": (700.0, 7000.0),
            "vehicle_speed": (0.0, 200.0),
            "throttle_pct": (0.0, 100.0),
            "coolant_c": (-40.0, 150.0),
            "intake_air_c": (-40.0, 120.0),
            "map_kpa": (0.0, 255.0),
            "control_module_voltage_v": (9.0, 16.0),
            "mil_on": (0.0, 1.0),
        }
        by_slot = {signal.slot: signal.name for signal in self.dictionary.active_signals}
        for sample in self.samples:
            for group in sample.groups:
                for slot, value in group.values.items():
                    low, high = limits[by_slot[slot]]
                    self.assertGreaterEqual(value, low, by_slot[slot])
                    self.assertLessEqual(value, high, by_slot[slot])

    def test_each_acquisition_group_carries_its_own_age(self):
        # Invariant 2: freshness is per group, never per frame. The polled group
        # is sampled at 5 Hz round robin and is always older than the passive
        # engine frame in the same sample.
        late = self.samples[len(self.samples) // 2]
        ages = {group.name: group.age_ms for group in late.groups}
        self.assertEqual(set(ages), {"passive_engine", "passive_vehicle", "polled_obd"})
        self.assertGreater(ages["polled_obd"], ages["passive_engine"])

    def test_a_group_with_no_data_yet_is_stale_not_zero(self):
        first = self.samples[0]
        polled = [group for group in first.groups if group.name == "polled_obd"][0]
        self.assertEqual(polled.age_ms, replay.AGE_UNKNOWN)
        polled_slots = {
            signal.slot
            for signal in self.dictionary.active_signals
            if signal.group == "polled_obd"
        }
        self.assertEqual(set(polled.stale_slots), polled_slots)

    def test_the_status_bit_changes_state_during_the_capture(self):
        mil_slot = self.dictionary.signal_named("mil_on").slot
        seen = set()
        for sample in self.samples:
            for group in sample.groups:
                if mil_slot in group.values:
                    seen.add(group.values[mil_slot])
        self.assertEqual(seen, {0.0, 1.0})

    def test_a_signal_stops_updating_and_its_group_goes_stale(self):
        # Frames keep flowing while one acquisition group stops responding. This
        # is the case "no frame in 500 ms" cannot catch.
        cutoff = self.frames[0].t_us + 3 * 1000000
        trimmed = [
            frame
            for frame in self.frames
            if frame.frame_id != self.profile.diagnostics.response_id or frame.t_us < cutoff
        ]
        samples, _stats = replay.decode_capture(
            self.profile, self.dictionary, trimmed, publish_hz=20.0
        )
        last = samples[-1]
        polled = [group for group in last.groups if group.name == "polled_obd"][0]
        passive = [group for group in last.groups if group.name == "passive_engine"][0]
        self.assertGreater(polled.age_ms, 2000)
        self.assertLess(passive.age_ms, 200)
        self.assertTrue(polled.stale_slots)
        self.assertFalse(passive.stale_slots)

    def test_per_signal_max_age_is_what_decides_staleness(self):
        # Two signals in the same group with different max_age_ms must reach the
        # stale state at different ages.
        group = [g for g in self.samples[-1].groups if g.name == "polled_obd"][0]
        by_slot = {signal.slot: signal for signal in self.dictionary.active_signals}
        thresholds = {by_slot[slot].max_age_ms for slot in group.values}
        self.assertGreater(len(thresholds), 1)
        for slot in group.values:
            expected = group.age_ms > by_slot[slot].max_age_ms
            self.assertEqual(slot in group.stale_slots, expected, by_slot[slot].name)


class ProfileBindingTests(unittest.TestCase):
    def test_a_dictionary_the_profile_cannot_serve_is_rejected(self):
        baseline = support.read(os.path.join(support.SLOT_FIXTURES, "baseline.yaml"))
        broken = baseline.replace("signal: EngineSpeed", "signal: NoSuchSignal")
        profile = replay.load_profile(support.PROFILE)
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "broken.yaml")
            support.write(path, broken)
            dictionary = model.load_dictionary(path)
            with self.assertRaises(replay.ProfileError) as caught:
                replay.resolve_sources(profile, dictionary)
        self.assertIn("NoSuchSignal", str(caught.exception))

    def test_a_bit_source_must_agree_with_the_profile(self):
        baseline = support.read(os.path.join(support.SLOT_FIXTURES, "baseline.yaml"))
        broken = baseline.replace("pid: 0x01, bit: 7", "pid: 0x01, bit: 3")
        profile = replay.load_profile(support.PROFILE)
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "broken.yaml")
            support.write(path, broken)
            dictionary = model.load_dictionary(path)
            with self.assertRaises(replay.ProfileError) as caught:
                replay.resolve_sources(profile, dictionary)
        self.assertIn("bit", str(caught.exception))


class CaptureSeamTests(unittest.TestCase):
    def test_a_capture_is_an_ordinary_candump_file(self):
        # The seam for a real capture: no schema, no wrapper, no metadata.
        # `candump -l` output drops straight in.
        text = support.read(support.CAPTURE)
        first = text.splitlines()[0]
        frame = candump.parse_line(first)
        self.assertIsNotNone(frame)

    def test_the_committed_capture_contains_no_vin_response(self):
        # CLAUDE.md: never commit keys, VINs or vehicle logs. Service 09 PID 02
        # is the VIN. This capture is synthetic, and the check stays so that a
        # real capture cannot be dropped in carrying one.
        for frame in replay.load_capture(support.CAPTURE):
            body = frame.data
            self.assertFalse(
                len(body) >= 3 and body[1] == 0x49 and body[2] == 0x02,
                "a VIN response is present in a committed capture",
            )


if __name__ == "__main__":
    unittest.main()
