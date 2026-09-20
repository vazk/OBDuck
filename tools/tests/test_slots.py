"""Invariant 7, proved by watching the check reject deliberately broken files.

Each fixture in tools/testdata/slots/ breaks exactly one rule. A check nobody
has seen fail is not a check.
"""

import os
import tempfile
import unittest

import support

from obduck_schema import lock

BASELINE_LOCK = os.path.join(support.SLOT_FIXTURES, "baseline.lock.json")
TOMBSTONED_LOCK = os.path.join(support.SLOT_FIXTURES, "tombstoned.lock.json")


def fixture(name):
    return os.path.join(support.SLOT_FIXTURES, name)


class SlotCheckTests(unittest.TestCase):
    def check(self, signals, lock_path):
        return support.run_tool(
            "check_slots.py", "--signals", signals, "--lock", lock_path, "--no-git"
        )

    def assert_rejected(self, name, lock_path, fragment):
        completed = self.check(fixture(name), lock_path)
        output = completed.stdout + completed.stderr
        self.assertNotEqual(completed.returncode, 0, "{0} was accepted:\n{1}".format(name, output))
        self.assertIn(fragment, output)

    def test_the_committed_dictionary_passes(self):
        completed = support.run_tool("check_slots.py")
        self.assertEqual(completed.returncode, 0, completed.stdout + completed.stderr)

    def test_a_legal_append_is_not_a_violation_but_leaves_the_registry_stale(self):
        # The append breaks no rule, so it is not reported as an invariant-7 violation. But
        # until --update-lock records the new slot the durable record is incomplete, and a
        # later renumbering of that slot would go unnoticed. So the check still fails, and
        # says why.
        completed = self.check(fixture("legal_append.yaml"), BASELINE_LOCK)
        output = completed.stdout + completed.stderr
        self.assertNotEqual(completed.returncode, 0, output)
        self.assertNotIn("FAIL — invariant 7", output)
        self.assertIn("registry is stale", output)
        self.assertIn("slot 3 ('intake_air_c') is not recorded", output)

    def test_retiring_an_active_locked_slot_is_a_legal_transition(self):
        # The supported workflow: an active locked signal becomes a tombstone. The registry
        # entry is still active, the tombstone has no source, and that difference is the
        # retirement itself, not a rename. Before this test the check read it as
        # "source changed" and blocked every retirement.
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        candidate = os.path.join(directory.name, "retire_coolant.yaml")
        text = support.read(fixture("baseline.yaml"))
        active = (
            "  - slot: 1\n    name: coolant_c\n    unit: degC\n    type: f32\n"
            "    group: polled_obd\n    max_age_ms: 2000\n    log_hz: 2\n"
            "    source: {kind: obd_pid, mode: 0x01, pid: 0x05}\n"
        )
        tombstone = (
            "  - slot: 1\n    status: retired\n    name: coolant_c\n    unit: degC\n"
            "    type: f32\n    retired_in: 2\n    note: Retired by the transition test.\n"
        )
        self.assertIn(active, text)
        support.write(candidate, text.replace(active, tombstone))
        completed = self.check(candidate, BASELINE_LOCK)
        output = completed.stdout + completed.stderr
        self.assertNotIn("source changed", output)
        self.assertNotIn("FAIL — invariant 7", output)
        # Not yet recorded, so stale, and nothing else.
        self.assertIn("registry is stale", output)

    def test_a_correct_tombstone_passes(self):
        completed = self.check(fixture("tombstoned.yaml"), TOMBSTONED_LOCK)
        self.assertEqual(completed.returncode, 0, completed.stdout + completed.stderr)

    def test_renumbering_is_rejected(self):
        self.assert_rejected("renumbered.yaml", BASELINE_LOCK, "name changed")

    def test_reusing_a_slot_is_rejected(self):
        self.assert_rejected("reused_slot.yaml", BASELINE_LOCK, "slot 1")

    def test_changing_a_unit_in_place_is_rejected(self):
        self.assert_rejected("unit_changed.yaml", BASELINE_LOCK, "unit changed")

    def test_changing_a_meaning_in_place_is_rejected(self):
        self.assert_rejected("meaning_changed.yaml", BASELINE_LOCK, "source changed")

    def test_reusing_a_name_is_rejected(self):
        self.assert_rejected("name_reused.yaml", BASELINE_LOCK, "already used by slot")

    def test_un_retiring_a_slot_is_rejected(self):
        self.assert_rejected("unretired.yaml", TOMBSTONED_LOCK, "retired and is now active")

    def test_rewriting_a_recorded_retirement_point_is_rejected(self):
        # D-062: retired_in leaves the canonical form and is frozen in the registry instead.
        self.assert_rejected("retired_in_changed.yaml", TOMBSTONED_LOCK, "retired_in changed")

    def test_deleting_a_tombstone_is_rejected(self):
        self.assert_rejected("deleted_tombstone.yaml", TOMBSTONED_LOCK, "stays tombstoned")

    def test_a_slot_the_wire_cannot_carry_is_refused_before_the_registry_is_consulted(self):
        # D-055: 16 slots, indices 0 to 15. A legal-looking append at slot 16 must fail here,
        # because once the registry records it invariant 7 forbids renumbering it away.
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        candidate = os.path.join(directory.name, "slot_16.yaml")
        support.write(
            candidate,
            support.read(fixture("baseline.yaml"))
            + "\n  - slot: 16\n    name: one_too_many\n    unit: rpm\n    type: f32\n"
            "    group: passive_engine\n    max_age_ms: 200\n    log_hz: 1\n"
            "    source: {kind: dbc_signal, message: ENGINE_DATA, signal: Extra}\n",
        )
        completed = self.check(candidate, BASELINE_LOCK)
        output = completed.stdout + completed.stderr
        self.assertNotEqual(completed.returncode, 0, output)
        self.assertIn("slot 16 is beyond the 16-slot topic", output)

    def test_every_broken_fixture_is_covered(self):
        broken = {
            name
            for name in os.listdir(support.SLOT_FIXTURES)
            if name.endswith(".yaml")
            and "DELIBERATELY BROKEN" in support.read(fixture(name))
        }
        covered = {
            "renumbered.yaml",
            "reused_slot.yaml",
            "unit_changed.yaml",
            "meaning_changed.yaml",
            "name_reused.yaml",
            "unretired.yaml",
            "deleted_tombstone.yaml",
        }
        self.assertEqual(broken, covered, "a broken fixture exists that no test runs")


class RegistryHistoryTests(unittest.TestCase):
    """The registry itself only grows.

    Without this, a violation is laundered by regenerating the registry in the
    same commit that breaks the dictionary. The `git show HEAD:` plumbing is
    exercised only in its no-committed-copy path here, because nothing in this
    work has been committed; the comparison it feeds is covered directly.
    """

    def setUp(self):
        self.committed = {
            "format": "obduck/slot-registry/v1",
            "slots": [
                {
                    "slot": 0,
                    "status": "active",
                    "name": "engine_rpm",
                    "unit": "rpm",
                    "type": "f32",
                    "source": "dbc_signal:ENGINE_DATA.EngineSpeed",
                },
                {
                    "slot": 1,
                    "status": "retired",
                    "name": "map_kpa_gauge",
                    "unit": "kPa",
                    "type": "f32",
                    "source": "",
                },
            ],
        }

    def compare(self, current):
        return lock.compare_registries(self.committed, current)

    def test_an_unchanged_registry_passes(self):
        self.assertEqual(self.compare(self.committed), [])

    def test_an_appended_registry_passes(self):
        grown = {"slots": list(self.committed["slots"]) + [
            {
                "slot": 2,
                "status": "active",
                "name": "map_kpa",
                "unit": "kPa",
                "type": "f32",
                "source": "obd_pid:01.0b",
            }
        ]}
        self.assertEqual(self.compare(grown), [])

    def test_a_deleted_registry_entry_is_caught(self):
        shrunk = {"slots": self.committed["slots"][:1]}
        self.assertIn("was removed", " ".join(self.compare(shrunk)))

    def test_a_rewritten_registry_entry_is_caught(self):
        rewritten = {"slots": [dict(entry) for entry in self.committed["slots"]]}
        rewritten["slots"][0]["unit"] = "kph"
        self.assertIn("was rewritten", " ".join(self.compare(rewritten)))

    def test_an_un_retired_registry_entry_is_caught(self):
        revived = {"slots": [dict(entry) for entry in self.committed["slots"]]}
        revived["slots"][1]["status"] = "active"
        self.assertIn("was un-retired", " ".join(self.compare(revived)))


class GeneratorRefusesViolationsTests(unittest.TestCase):
    def test_the_generator_itself_refuses_a_renumbered_slot(self):
        # The check is not only a CI step: a developer running the generator
        # locally must be stopped too.
        completed = support.run_tool(
            "gen_schema.py",
            "--signals",
            fixture("renumbered.yaml"),
            "--lock",
            BASELINE_LOCK,
            "--out-dir",
            os.path.join(support.REPO_ROOT, "build", "never-written"),
            "--vectors-dir",
            os.path.join(support.REPO_ROOT, "build", "never-written"),
        )
        self.assertEqual(completed.returncode, 3, completed.stdout + completed.stderr)
        self.assertIn("invariant 7", completed.stderr)
        self.assertFalse(os.path.exists(os.path.join(support.REPO_ROOT, "build", "never-written")))


if __name__ == "__main__":
    unittest.main()
