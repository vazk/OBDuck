"""schema/testvectors/command_authority_v1.json, wire-format class 9 (D-045, D-064, D-082, D-083).

The endpoints that must pass this vector are the Hub firmware and the Console (docs/14-wire-format.md:
class 9 is a command format, and both are its endpoints). This test is neither. It checks that the
committed file says what it claims: every payload and response re-encodes from its protoc text, and
every scenario, replayed through a model of the Hub written here from docs/17's check order, D-077
rules 11 and 12 and D-083, ends each step where the file says it does. A hand edit that leaves a
step and its expectation disagreeing fails here before any endpoint runner sees it.
"""

import json
import os
import shutil
import subprocess
import unittest

import support

VECTOR = os.path.join(support.VECTORS, "command_authority_v1.json")
AUTHORITY = os.path.join(support.VECTORS, "usb_authority_v1.json")

ZERO = "00" * 16
MUTATIONS = ("set_streaming", "select_telemetry_plan", "start_log", "stop_log", "add_log_marker")
COMMANDS = MUTATIONS + ("get_status", "get_log_status")


def load(path):
    with open(path, "r", encoding="utf-8") as handle:
        return json.load(handle)


def protoc_encode(message, proto, text):
    completed = subprocess.run(
        ["protoc", "--proto_path=" + support.SCHEMA_DIR, "--encode=" + message,
         os.path.join(support.SCHEMA_DIR, proto)],
        input=text.encode("utf-8"), capture_output=True, check=True)
    return completed.stdout.hex()


class NotFixed(Exception):
    """The documents do not fix this outcome, so the corpus must not contain it."""


class HubModel:
    """docs/17 § Live telemetry and commands, steps 1 to 6, and the radio rules of D-083."""

    def __init__(self, fixture, codes, details):
        self.fixture = fixture
        self.s = codes
        self.d = details
        self.nonce = None
        self.cache = []
        self.hello_done = False
        self.streaming = True
        self.logging = False
        self.revision = 0

    # Lifecycle ---------------------------------------------------------------------------

    def boot(self, name):
        self.nonce = None if name is None else self.fixture["boot_nonces"][name]
        self.cache = []
        self.hello_done = False
        self.streaming = True
        self.logging = False
        self.revision = self.fixture["boot_state_revision"]

    def hello(self):
        self.hello_done = True

    def reconnect(self):
        self.hello_done = False

    def state(self):
        return {"streaming": self.streaming, "logging": self.logging,
                "state_revision": self.revision}

    def report(self):
        return {"boot_nonce": self.nonce, "project_revision": self.fixture["active_project_revision"],
                "state_revision": self.revision, "streaming": self.streaming,
                "logging": self.logging}

    # Answers -----------------------------------------------------------------------------

    # `at` is the step of docs/17's check order that decided a USB answer, the corpus's
    # decided_at. A radio answer has none: D-083 orders the radio's checks on their own.

    def preamble_only(self, status, detail):
        return {"status": self.s[status], "detail_code": self.d[detail], "result": None,
                "report": None, "decided_at": 1}

    def refused(self, request_id, status, detail, at=None):
        answer = {"status": self.s[status], "detail_code": self.d[detail],
                  "result": {"request_id": request_id, "status": self.s[status],
                             "detail_code": self.d[detail], "state_revision": 0},
                  "report": None}
        if at is not None:
            answer["decided_at"] = at
        return answer

    def ok(self, request_id, report=None):
        return {"status": 0, "detail_code": 0,
                "result": {"request_id": request_id, "status": 0, "detail_code": 0,
                           "state_revision": self.revision},
                "report": report, "decided_at": 6}

    # USB ---------------------------------------------------------------------------------

    def usb(self, step):
        # 1. Authority, before the payload is read: the preamble only (D-083).
        if step["peer"] == "gauge":
            return self.preamble_only("PERMISSION_DENIED", "GAUGE_MAY_NOT_MUTATE")
        if not self.hello_done:
            return self.preamble_only("WRONG_STATE", "HELLO_REQUIRED")

        header_id = step["header_request_id"]
        command = step["command"]
        # 2. The payload.
        if command is None or command["request_id"] != header_id:
            return self.refused(header_id, "INVALID_ARGUMENT", "MALFORMED_PAYLOAD", 2)
        if command["kind"] is None:
            return self.refused(header_id, "UNSUPPORTED", "UNKNOWN_MESSAGE_TYPE", 2)
        if len(command["sender_id"]) != 32 or len(command["boot_nonce"]) != 32:
            return self.refused(header_id, "INVALID_ARGUMENT", "INVALID_IDENTIFIER", 2)

        # 3. The boot identity.
        if self.nonce is None:
            return self.refused(header_id, "INTERNAL_ERROR", "NONE", 3)
        presented = command["boot_nonce"]
        if command["kind"] == "get_status":
            if presented != ZERO and presented != self.nonce:
                return self.refused(header_id, "WRONG_STATE", "NONE", 3)
            return self.ok(header_id, self.report())
        if presented == ZERO or presented != self.nonce:
            return self.refused(header_id, "WRONG_STATE", "NONE", 3)

        # 4. The result cache, keyed by sender, nonce and request ID.
        key = (command["sender_id"], presented, header_id)
        for entry_key, payload, answer in self.cache:
            if entry_key == key:
                if payload == step["payload_hex"]:
                    return dict(answer, replayed=True, decided_at=4)
                return self.refused(header_id, "REQUEST_ID_CONFLICT", "NONE", 4)

        # 5. The project revision. A refusal, so not recorded.
        if command["project_revision"] != self.fixture["active_project_revision"]:
            return self.refused(header_id, "WRONG_STATE", "NONE", 5)

        # 6. The command runs, and its result is recorded unless it is a query.
        answer = self.execute(header_id, command)
        if command["kind"] != "get_log_status":
            self.cache.append((key, step["payload_hex"], answer))
            if len(self.cache) > self.fixture["result_cache_entries"]:
                self.cache.pop(0)
        return answer

    def execute(self, request_id, command):
        kind, args = command["kind"], command["args"]
        if kind == "set_streaming":
            if self.streaming != args["enabled"]:
                self.streaming = args["enabled"]
                self.revision += 1
            return self.ok(request_id)
        if kind == "select_telemetry_plan":
            # docs/17: the one plan is the dictionary's topic; selecting it changes nothing, and
            # any other plan is NOT_FOUND. That refusal is the command's own, at step 6, so it
            # is recorded. docs/17 names no detail for it; the corpus's NONE is noted there.
            if args["plan_id"] == self.fixture["active_plan_id"]:
                return self.ok(request_id)
            return self.refused(request_id, "NOT_FOUND", "NONE", 6)
        if kind in ("start_log", "stop_log", "add_log_marker", "get_log_status"):
            # D-093 and D-095: until the Hub has log storage these are a feature the build does
            # not have. Each ran, so each but the query GetLogStatus is recorded (step 6).
            return self.refused(request_id, "UNSUPPORTED", "NOT_IMPLEMENTED_IN_THIS_BUILD", 6)
        raise NotFixed("{0} {1}".format(kind, args))

    # Radio -------------------------------------------------------------------------------

    def radio(self, step):
        command = step["command"]
        request_id = command["request_id"]

        def result(status, detail):
            answer = self.refused(request_id, status, detail)
            return {"reply": "command_result", "status": answer["status"],
                    "detail_code": answer["detail_code"], "result": answer["result"]}

        # D-077 rule 12, then permission from the command alone, then the request ID and nonce.
        if command["sender_id"] != self.fixture["gauge_device_id"]:
            return result("PERMISSION_DENIED", "INVALID_IDENTIFIER")
        if command["kind"] is None:
            return result("UNSUPPORTED", "UNKNOWN_MESSAGE_TYPE")
        if command["kind"] == "get_log_status":
            return result("UNSUPPORTED", "NOT_IMPLEMENTED_IN_THIS_BUILD")
        if command["kind"] != "get_status":
            return result("PERMISSION_DENIED", "LOCAL_USB_ONLY")
        if request_id == 0:
            return result("INVALID_ARGUMENT", "MALFORMED_PAYLOAD")
        if len(command["boot_nonce"]) != 32:
            return result("INVALID_ARGUMENT", "INVALID_IDENTIFIER")
        if self.nonce is None:
            return result("INTERNAL_ERROR", "NONE")
        presented = command["boot_nonce"]
        if presented != ZERO and presented != self.nonce:
            return result("WRONG_STATE", "NONE")
        return {"reply": "status_report", "report": self.report()}


class CommandVectorTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.document = load(VECTOR)
        authority = load(AUTHORITY)
        cls.codes = authority["status_codes"]
        cls.details = authority["detail_codes"]
        cls.fixture = cls.document["fixture"]

    def requests(self):
        for scenario in self.document["scenarios"]:
            for step in scenario["steps"]:
                if step["op"] == "request":
                    yield scenario, step

    @staticmethod
    def alternatives(expect):
        """Every answer an expectation allows: its one_of, or itself."""
        return expect["one_of"] if "one_of" in expect else [expect]

    def test_names_agree_with_the_usb_registries(self):
        for scenario, step in self.requests():
            for expect in self.alternatives(step["expect"]):
                if "status_name" not in expect:
                    continue
                label = scenario["name"] + "/" + step["name"]
                self.assertEqual(self.codes[expect["status_name"]], expect["status"], label)
                self.assertEqual(self.details[expect["detail_name"]], expect["detail_code"],
                                 label)

    def test_every_usb_answer_says_where_it_was_decided(self):
        for scenario, step in self.requests():
            label = scenario["name"] + "/" + step["name"]
            for expect in self.alternatives(step["expect"]):
                if step["origin"] == "local_usb":
                    self.assertIn(expect["decided_at"], range(1, 7), label)
                    # Steps 1 and 2 are refusals with a detail of their own; 3 to 5 carry NONE
                    # (D-083); a replay is step 4, and carries the detail it recorded.
                    if expect["decided_at"] in (3, 4, 5) and "same_response_as" not in expect:
                        self.assertEqual(expect["detail_name"], "NONE", label)
                    if "same_response_as" in expect:
                        self.assertEqual(expect["decided_at"], 4, label)
                    if expect["decided_at"] == 1:
                        self.assertIsNone(expect["result"], label)
                else:
                    self.assertNotIn("decided_at", expect, label)

    def test_every_row_of_d083s_radio_table_has_a_step(self):
        rows = {("PERMISSION_DENIED", "INVALID_IDENTIFIER"), ("UNSUPPORTED", "UNKNOWN_MESSAGE_TYPE"),
                ("UNSUPPORTED", "NOT_IMPLEMENTED_IN_THIS_BUILD"),
                ("PERMISSION_DENIED", "LOCAL_USB_ONLY"), ("INVALID_ARGUMENT", "MALFORMED_PAYLOAD"),
                ("INVALID_ARGUMENT", "INVALID_IDENTIFIER"), ("INTERNAL_ERROR", "NONE"),
                ("WRONG_STATE", "NONE")}
        seen = {(step["expect"]["status_name"], step["expect"]["detail_name"])
                for _, step in self.requests()
                if step["origin"] == "radio" and step["expect"]["reply"] == "command_result"}
        self.assertEqual(rows - seen, set())

    def test_one_of_offers_a_replay_and_an_execution_that_differ(self):
        seen = 0
        for scenario in self.document["scenarios"]:
            names = {step["name"] for step in scenario["steps"] if step["op"] == "request"}
            bound = scenario.get("at_least_executed")
            either = [step["name"] for step in scenario["steps"]
                      if step["op"] == "request" and "one_of" in step["expect"]]
            if bound is None:
                self.assertEqual(either, [], scenario["name"])
                continue
            self.assertEqual(sorted(bound["steps"]), sorted(either), scenario["name"])
            self.assertTrue(set(bound["steps"]) <= names)
            self.assertGreater(bound["count"], 0)
            for step in scenario["steps"]:
                if step["op"] != "request" or "one_of" not in step["expect"]:
                    continue
                replayed, executed = step["expect"]["one_of"]
                self.assertEqual((replayed["answered"], executed["answered"]),
                                 ("replayed", "executed"))
                self.assertIn("same_response_as", replayed)
                self.assertNotIn("same_response_as", executed)
                # Told apart by their bytes, or a runner could not count the misses.
                self.assertNotEqual(replayed["response_hex"], executed["response_hex"])
                seen += 1
        self.assertGreater(seen, 0)

    def test_the_fixture_matches_the_documents(self):
        self.assertEqual(self.fixture["result_cache_entries"], 16)  # D-082
        for value in self.fixture["boot_nonces"].values():
            self.assertEqual(len(bytes.fromhex(value)), 16)
            self.assertNotEqual(value, ZERO)
        self.assertEqual(len(bytes.fromhex(self.fixture["console_sender_id"])), 16)
        # Ends in zero so that fifteen bytes of it, zero-filled, would equal it.
        self.assertTrue(self.fixture["gauge_device_id"].endswith("00"))

    def test_every_command_of_the_operation_set_appears(self):
        seen = {step["command"]["kind"] for _, step in self.requests()
                if step["command"] is not None}
        self.assertTrue(set(COMMANDS) <= seen)

    def test_steps_are_named_once_and_replays_point_backwards(self):
        for scenario in self.document["scenarios"]:
            names = []
            for step in scenario["steps"]:
                if step["op"] != "request":
                    continue
                self.assertNotIn(step["name"], names, scenario["name"])
                for expect in self.alternatives(step["expect"]):
                    target = expect.get("same_response_as")
                    if target is not None:
                        self.assertIn(target, names, scenario["name"] + "/" + step["name"])
                names.append(step["name"])

    def test_the_console_builds_only_what_a_console_may_send(self):
        for scenario, step in self.requests():
            if step["origin"] != "local_usb" or not step["console_builds"]:
                continue
            label = scenario["name"] + "/" + step["name"]
            command = step["command"]
            self.assertEqual(step["peer"], "console", label)
            self.assertEqual(command["sender_id"], self.fixture["console_sender_id"], label)
            self.assertEqual(command["request_id"], step["header_request_id"], label)
            self.assertNotEqual(command["request_id"], 0, label)
            self.assertIn(command["kind"], COMMANDS, label)
            self.assertEqual(len(command["boot_nonce"]), 32, label)
            if command["kind"] != "get_status":
                self.assertNotEqual(command["boot_nonce"], ZERO, label)

    @unittest.skipIf(shutil.which("protoc") is None, "protoc is not installed")
    def test_every_payload_and_response_reencodes_from_its_text(self):
        for scenario, step in self.requests():
            label = scenario["name"] + "/" + step["name"]
            if "protoc_text" in step:
                self.assertEqual(
                    protoc_encode("obduck.ctl.CommandRequest", "control.proto",
                                  step["protoc_text"]),
                    step["payload_hex"], label)
            else:
                self.assertTrue(step["payload_note"].strip(), label)
            for expect in self.alternatives(step["expect"]):
                if "response_protoc_text" in expect:
                    self.assertEqual(
                        protoc_encode("obduck.usb.ExecuteCommandResponse", "usb.proto",
                                      expect["response_protoc_text"]),
                        expect["response_hex"], label)

    def test_every_scenario_replays_through_the_model(self):
        for scenario in self.document["scenarios"]:
            hub = HubModel(self.fixture, self.codes, self.details)
            executed = 0
            bound = scenario.get("at_least_executed", {"steps": [], "count": 0})
            for step in scenario["steps"]:
                if step["op"] == "boot":
                    hub.boot(step["boot"])
                    self.assertEqual(step["state"], hub.state(), scenario["name"])
                    continue
                if step["op"] == "hello":
                    hub.hello()
                    continue
                if step["op"] == "reconnect":
                    hub.reconnect()
                    continue
                label = scenario["name"] + "/" + step["name"]
                state_after = step["expect"]["state_after"]
                if step["origin"] == "local_usb":
                    answer = hub.usb(step)
                    replayed = answer.pop("replayed", False)
                    expect = step["expect"]
                    if "one_of" in expect:
                        # The model's cache is the simplest one docs/17 allows, oldest out
                        # first; the corpus allows either answer, and the model must give one.
                        expect = expect["one_of"][0 if replayed else 1]
                        if not replayed and step["name"] in bound["steps"]:
                            executed += 1
                    self.assertEqual("same_response_as" in expect, replayed, label)
                    keys = ("status", "detail_code", "result", "report", "decided_at")
                else:
                    answer = hub.radio(step)
                    expect = step["expect"]
                    keys = tuple(key for key in ("reply", "status", "detail_code", "result",
                                                 "report") if key in expect or key in answer)
                for key in keys:
                    self.assertEqual(expect.get(key), answer.get(key), label + " " + key)
                self.assertEqual(state_after, hub.state(), label)
            self.assertGreaterEqual(executed, bound["count"], scenario["name"])

    def test_a_replay_carries_the_bytes_it_replays(self):
        for scenario in self.document["scenarios"]:
            responses = {}
            for step in scenario["steps"]:
                if step["op"] != "request" or step["origin"] != "local_usb":
                    continue
                for expect in self.alternatives(step["expect"]):
                    target = expect.get("same_response_as")
                    if target is not None:
                        self.assertEqual(responses[target], expect["response_hex"])
                if "one_of" not in step["expect"]:
                    responses[step["name"]] = step["expect"]["response_hex"]


if __name__ == "__main__":
    unittest.main()
