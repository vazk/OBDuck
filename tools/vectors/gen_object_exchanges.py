#!/usr/bin/env python3
"""Write schema/testvectors/usb_object_exchanges_v1.json, the typed object transfer (D-094).

    python3 tools/vectors/gen_object_exchanges.py            write the corpus
    python3 tools/vectors/gen_object_exchanges.py --check    fail if the committed file is stale

The scenarios of D-094 for USB message types 0x0060 to 0x0065 and IdentifyGauge (0x0023), on a
Gauge built from `fixture`: install, resume, the chunk rules, every BeginObjectTransfer refusal,
D-085's staging rules on a refused commit, content refusals, idempotent commits, abort, rollback
by reinstalling, the boot fallback and refusal for a bundle's content, a slot holding another
Gauge's bundle ignored at boot, a Hub and a Bridge, and identification.

Every expectation below is written by hand from docs/17-mvp-usb-protocol.md section "Object
transfer and layout install", never computed: `state` arguments declare what a step leaves, and
the builder only carries them forward. tools/tests/test_object_exchange_vector.py replays every
step through a model of the Gauge written from the same section. Every payload and response
hex is protoc --encode of the protoc_text beside it, except where payload_note says otherwise.

The lost generator of usb_exchanges_v1.json stays lost; this corpus is new and has its own.
"""

import argparse
import hashlib
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import display_v2_fixture as fx  # noqa: E402
from vector_common import (  # noqa: E402
    EXIT_FAILED, GeneratorError, VECTORS_DIR, protoc_encode, text_bytes, text_string,
    write_or_check)

OUT = os.path.join(VECTORS_DIR, "usb_object_exchanges_v1.json")

TYPES = {
    "IdentifyGauge": (0x0023, "IdentifyGaugeRequest", "IdentifyGaugeResponse"),
    "BeginObjectTransfer": (0x0060, "BeginObjectTransferRequest", "BeginObjectTransferResponse"),
    "WriteObjectChunk": (0x0061, "WriteObjectChunkRequest", "WriteObjectChunkResponse"),
    "GetObjectTransferStatus": (0x0062, "GetObjectTransferStatusRequest",
                                "GetObjectTransferStatusResponse"),
    "CommitObjectTransfer": (0x0063, "CommitObjectTransferRequest",
                             "CommitObjectTransferResponse"),
    "AbortObjectTransfer": (0x0064, "AbortObjectTransferRequest", "AbortObjectTransferResponse"),
    "GetObjectStatus": (0x0065, "GetObjectStatusRequest", "GetObjectStatusResponse"),
}

STATUS = {"OK": 0, "INVALID_ARGUMENT": 1, "UNSUPPORTED": 2, "WRONG_STATE": 3, "BUSY": 5,
          "NOT_FOUND": 6, "INTEGRITY_FAILED": 7, "OUT_OF_SPACE": 8, "INTERNAL_ERROR": 11}
DETAIL = {"NONE": 0, "NOT_IMPLEMENTED_IN_THIS_BUILD": 4, "HELLO_REQUIRED": 5,
          "MALFORMED_PAYLOAD": 6, "WRONG_TARGET": 7, "UNSUPPORTED_BUNDLE_FORMAT": 8,
          "BUNDLE_TOO_LARGE": 10, "TRANSACTION_BUSY": 11, "NO_TRANSACTION": 12,
          "TRANSACTION_MISMATCH": 13, "NON_CONTIGUOUS_CHUNK": 14, "OVERLAP_CONFLICT": 15,
          "INCOMPLETE_BUNDLE": 16, "DIGEST_MISMATCH": 17, "DECLARED_SIZE_MISMATCH": 18,
          "DICTIONARY_MISMATCH": 19, "INVALID_IDENTIFIER": 21, "BUNDLE_CONTENT_INVALID": 23,
          "CONFIGURATION_STORE_FAILED": 24, "OBJECT_TYPE_UNSUPPORTED": 25,
          "NOT_PROVISIONED": 26, "DISPLAY_UNAVAILABLE": 27}

DISPLAY_BUNDLE = 3
FIRMWARE_IMAGE = 5
NONE_OUTCOME, ACTIVE, FELL_BACK, REFUSED = 1, 2, 3, 4
CO5300 = fx.PROFILES["DISPLAY_PROFILE_WAVESHARE_143_CO5300"]
# A Gauge decodes display bundle format 2 only (D-100), up to obduck_display_DisplayBundleV2_size.
FORMAT = 2
MAX_ENCODED_BYTES = 31302

# docs/17 GetObjectStatus: the GaugeStyle, ValueFont and DisplayUnit values the image draws. The
# fixture Gauge's image has every value display.proto lists (display_v2_fixture.IMAGE).
GAUGE_STYLES = list(range(1, len(fx.GAUGE_STYLES)))
VALUE_FONTS = list(range(1, len(fx.VALUE_FONTS)))
DISPLAY_UNITS = list(range(len(fx.DISPLAY_UNITS)))

GAUGE = fx.DEVICES["gauge_143_co5300"]
FIXTURE = {
    "device": {
        "kind": 3,
        "kind_name": "DEVICE_ROLE_GAUGE",
        "device_id_hex": GAUGE["device_id_hex"],
        "hardware": GAUGE["hardware"],
        "provisioning_state": 2,
        "provisioning_state_name": "PROVISIONING_STATE_PROVISIONED",
        "panel": CO5300,
        "panel_name": GAUGE["panel"],
        "dictionary_sha256_hex": fx.FIXTURE_SHA256,
        "max_chunk_bytes": 1024,
        "supported_formats": [FORMAT],
        "max_encoded_bytes": MAX_ENCODED_BYTES,
        "gauge_styles": GAUGE_STYLES,
        "value_fonts": VALUE_FONTS,
        "display_units": DISPLAY_UNITS,
        "display_slots": "two, both empty at the start",
        "object_staging": "empty at the start",
    },
    "dictionary": {"canonical_text": fx.FIXTURE_DICTIONARY, "sha256_hex": fx.FIXTURE_SHA256},
    "hello": {
        "message": "obduck.usb.HelloRequest",
        "protoc_text": 'console_protocol_major: 1\nconsole_protocol_minor: 0\n'
                       'console_version: "0.1.0"\n',
    },
}


# --- Bundles ---------------------------------------------------------------------------------

def large_bundle():
    """Five views of eight single-channel widgets on known signals: three chunks of 1024."""
    kinds = (("WIDGET_KIND_DIAL", 0, fx.rpm_channel),
             ("WIDGET_KIND_NUMBER", 1, fx.coolant_channel),
             ("WIDGET_KIND_BAR", 2, fx.boost_channel),
             ("WIDGET_KIND_LAMP", 3, None))
    bundle = fx.envelope("gauge_143_co5300")
    bundle["styles"] = [fx.style(), fx.style("GAUGE_STYLE_NEEDLE_DIAL", "VALUE_FONT_OSWALD_500"),
                        fx.style("GAUGE_STYLE_FLAT_BLOCK", "VALUE_FONT_TEKO_600"),
                        fx.style("GAUGE_STYLE_LED_SEGMENTS", "VALUE_FONT_ORBITRON_600")]
    for view_index in range(5):
        widgets = []
        for widget_index in range(8):
            kind, style_index, make = kinds[widget_index % 4]
            label = "W{0}{1}".format(view_index, widget_index)
            channel = fx.lamp_channel(label=label) if make is None else make(label=label)
            widgets.append(fx.widget(
                kind, style_index, 10 + 50 * (widget_index % 4), 60 + 160 * (widget_index // 4),
                48, 140, [channel]))
        bundle["views"].append(fx.view("Page {0}".format(view_index), widgets))
    return bundle


def bundle_entry(model, description):
    text = fx.to_protoc_text(model)
    data = protoc_encode("obduck.display.DisplayBundleV2", "display.proto", text)
    return {"description": description, "protoc_text": text, "hex": data.hex(),
            "encoded_size": len(data), "sha256_hex": hashlib.sha256(data).hexdigest()}


def make_bundles():
    bad = fx.rich_bundle()
    # Outside the water channel's scale of -40 to 160: refused at install and at boot alike.
    bad["views"][1]["channels"][2]["warn_hi"] = fx.f32(200.0)
    other_dictionary = fx.rich_bundle()
    other_dictionary["dictionary_sha256_hex"] = fx.OTHER_SHA256
    other_panel = fx.rich_bundle()
    other_panel["display_profile"] = "DISPLAY_PROFILE_WAVESHARE_143_SH8601"
    foreign = fx.minimal_bundle()
    foreign["target_device_id_hex"] = fx.STRANGER_DEVICE_ID_HEX
    large = large_bundle()
    return {
        "X": bundle_entry(fx.minimal_bundle(), "display_bundle_v2.json's minimal: one chunk."),
        "Y": bundle_entry(large, "Five views of eight widgets: three 1024-byte chunks."),
        "BAD": bundle_entry(bad, "A threshold outside its channel's scale: THRESHOLD_INVALID "
                                 "view 1 widget 1 channel 1."),
        "OTHER_DICTIONARY": bundle_entry(other_dictionary,
                                         "Compiled against another dictionary."),
        "OTHER_PANEL": bundle_entry(other_panel, "Compiled for the SH8601 panel."),
        "FOREIGN": bundle_entry(foreign, "minimal, for another Gauge. Only a slot holds it, "
                                         "never a transfer."),
    }


BUNDLES = make_bundles()
# The scenarios send Y as three chunks of 1024 and stage two of them before a reboot.
if not 2048 < BUNDLES["Y"]["encoded_size"] <= 3072:
    raise GeneratorError("Y is {0} bytes, not three chunks".format(BUNDLES["Y"]["encoded_size"]))

TRANSACTIONS = {name: bytes(range(base, base + 16)).hex()
                for name, base in (("T1", 0x10), ("T2", 0x20), ("T3", 0x30), ("T4", 0x40),
                                   ("T5", 0x50))}


def sha(name):
    return BUNDLES[name]["sha256_hex"]


def size(name):
    return BUNDLES[name]["encoded_size"]


def data(name):
    return bytes.fromhex(BUNDLES[name]["hex"])


def stored(name):
    return {"sha256_hex": sha(name), "encoded_size": size(name), "format_version": FORMAT}


def manifest(name, **overrides):
    fields = {
        "object_id_hex": sha(name),
        "object_type": DISPLAY_BUNDLE,
        "target_device_id_hex": GAUGE["device_id_hex"],
        "target_hw": GAUGE["hardware"],
        "format_version": FORMAT,
        "encoded_size": size(name),
        "decoded_size_limit": size(name),
        "sha256_hex": sha(name),
    }
    fields.update(overrides)
    return fields


# --- Text ----------------------------------------------------------------------------------

def to_text(fields):
    parts = []
    for key, value in fields.items():
        if value is None:
            continue
        if key.endswith("_hex"):
            parts.append("{0}: {1}".format(key[:-4], text_bytes(bytes.fromhex(value))))
        elif isinstance(value, bool):
            parts.append("{0}: {1}".format(key, "true" if value else "false"))
        elif isinstance(value, dict):
            inner = to_text(value)
            parts.append("{0} {{ {1}}}".format(key, inner + " " if inner else ""))
        elif isinstance(value, list):
            parts.extend("{0}: {1}".format(key, item) for item in value)
        elif isinstance(value, str):
            parts.append("{0}: {1}".format(key, text_string(value)))
        else:
            parts.append("{0}: {1}".format(key, value))
    return " ".join(parts)


# --- Scenarios -----------------------------------------------------------------------------

class Scenario:
    def __init__(self, name, item, description, device=None):
        self.name = name
        self.entry = {"name": name, "item": item, "description": description,
                      "device": dict(device or {}), "steps": []}
        self.state = {"active_sha256_hex": "", "previous_sha256_hex": "", "staged": None}

    def done(self):
        return self.entry

    def op(self, op, note=None, state=None, **parameters):
        step = {"op": op}
        step.update(parameters)
        if state:
            self.state.update(state)
        if op not in ("hello", "replace_slot"):
            step["state_after"] = dict(self.state)
        if note:
            step["note"] = note
        self.entry["steps"].append(step)

    def hello(self):
        self.op("hello")

    def request(self, step_name, type_name, fields, status="OK", detail="NONE", response=None,
                human_detail=None, state=None, raw_payload_hex=None, note=None, retry_of=None):
        message_type, request_message, response_message = TYPES[type_name]
        text = to_text(fields)
        text = text + "\n" if text else ""
        if raw_payload_hex is None:
            payload = protoc_encode("obduck.usb." + request_message, "usb.proto", text).hex()
        else:
            payload = raw_payload_hex
        if state:
            self.state.update(state)
        if status == "OK":
            response_fields = dict({"status": {}}, **(response or {}))
            expect_fields = dict(response or {})
        else:
            preamble = {"status": STATUS[status], "detail_code": DETAIL[detail]}
            if human_detail:
                preamble["human_detail"] = human_detail
            response_fields = {"status": preamble}
            expect_fields = {}
        response_text = to_text(response_fields) + "\n"
        response_hex = protoc_encode("obduck.usb." + response_message, "usb.proto",
                                     response_text).hex()
        # A retry reuses the request ID of the step it retries; every other step has its own.
        request_id = int.from_bytes(hashlib.sha256(
            "{0}/{1}".format(self.name, retry_of or step_name).encode()).digest()[:4],
            "little") | 1
        step = {
            "op": "request",
            "name": step_name,
            "message_type": message_type,
            "type_name": type_name,
            "request_id": request_id,
            "request": {"message": "obduck.usb." + request_message,
                        "protoc_text": text, "payload_hex": payload},
            "expect": {
                "status": STATUS[status], "status_name": status,
                "detail_code": DETAIL[detail], "detail_name": detail,
                "fields": expect_fields,
                "state_after": dict(self.state),
            },
            "response": {"message": "obduck.usb." + response_message,
                         "protoc_text": response_text, "hex": response_hex},
        }
        if raw_payload_hex is not None:
            step["request"]["payload_note"] = ("payload_hex is these bytes as written, not "
                                               "protoc's encoding of protoc_text.")
        if human_detail:
            step["expect"]["human_detail_starts_with"] = human_detail.split(" ")[0]
        if note:
            step["note"] = note
        self.entry["steps"].append(step)

    # Shorthands. Each still states the answer it expects.

    def begin(self, step_name, tid, bundle, status="OK", detail="NONE", resumed_at=None,
              chunk=1024, state=None, **manifest_overrides):
        fields = {"transaction_id_hex": TRANSACTIONS[tid],
                  "manifest": manifest(bundle, **manifest_overrides)}
        response = None
        if status == "OK":
            response = {"transaction_id_hex": TRANSACTIONS[tid],
                        "next_offset": resumed_at or 0, "max_chunk_bytes": chunk,
                        "resumed": resumed_at is not None}
            if state is None:
                state = {"staged": {"transaction_id_hex": TRANSACTIONS[tid],
                                    "next_offset": resumed_at or 0}}
        self.request(step_name, "BeginObjectTransfer", fields, status, detail, response,
                     state=state)

    def write(self, step_name, tid, bundle, start, end, status="OK", detail="NONE",
              duplicate=False, payload=None, staged_after=None):
        chunk = payload if payload is not None else data(bundle)[start:end]
        fields = {"transaction_id_hex": TRANSACTIONS[tid], "offset": start,
                  "data_hex": chunk.hex()}
        response, state = None, None
        if status == "OK":
            response = {"next_offset": staged_after if staged_after is not None else end,
                        "duplicate_accepted": duplicate}
            state = {"staged": {"transaction_id_hex": TRANSACTIONS[tid],
                                "next_offset": response["next_offset"]}}
        self.request(step_name, "WriteObjectChunk", fields, status, detail, response, state=state)

    def write_all(self, prefix, tid, bundle, chunk=1024, start=0):
        offset = start
        index = 0
        while offset < size(bundle):
            end = min(offset + chunk, size(bundle))
            self.write("{0}_{1}".format(prefix, index), tid, bundle, offset, end)
            offset = end
            index += 1

    def commit(self, step_name, tid, bundle, status="OK", detail="NONE", human_detail=None,
               state=None, response=None, retry_of=None, **overrides):
        fields = {"transaction_id_hex": TRANSACTIONS[tid],
                  "sha256_hex": overrides.get("sha256_hex", sha(bundle)),
                  "encoded_size": overrides.get("encoded_size", size(bundle))}
        self.request(step_name, "CommitObjectTransfer", fields, status, detail, response,
                     human_detail=human_detail, state=state, retry_of=retry_of)

    def activate(self, step_name, tid, bundle, previous):
        self.commit(step_name, tid, bundle,
                    response={"object_type": DISPLAY_BUNDLE, "active_sha256_hex": sha(bundle),
                              "reboot_required": True, "already_active": False},
                    state={"active_sha256_hex": sha(bundle),
                           "previous_sha256_hex": "" if previous is None else sha(previous),
                           "staged": None})

    def install(self, prefix, tid, bundle, previous):
        """Begin, every chunk, commit, the restart the commit asks for, and Hello again."""
        self.begin(prefix + "_begin", tid, bundle)
        self.write_all(prefix + "_chunk", tid, bundle)
        self.activate(prefix + "_commit", tid, bundle, previous)
        self.op("reboot", note="The restart the commit asked for, once its reply was queued.")
        self.hello()

    def object_status(self, step_name, active=None, previous=None, outcome=ACTIVE,
                      detail_text="", profile=CO5300, current=None, built_in=None,
                      pending=None):
        if current is None:
            current = active is not None and BUNDLES_DICTIONARY.get(active, True)
        if built_in is None:
            built_in = active is None
        response = {
            "object_type": DISPLAY_BUNDLE,
            "supported_formats": [FORMAT],
            "max_encoded_bytes": MAX_ENCODED_BYTES,
            "active": None if active is None else stored(active),
            "previous": None if previous is None else stored(previous),
            "boot_outcome": outcome,
            "boot_detail": detail_text,
            "display": {"display_profile": profile, "dictionary_current": current,
                        "built_in_layout": built_in,
                        "supported": {"gauge_styles": GAUGE_STYLES, "value_fonts": VALUE_FONTS,
                                      "display_units": DISPLAY_UNITS}},
            "pending_transaction_id_hex": "" if pending is None else TRANSACTIONS[pending],
        }
        self.request(step_name, "GetObjectStatus", {"object_type": DISPLAY_BUNDLE},
                     response=response)

    def transfer_status(self, step_name, tid=None, bundle=None, next_offset=0):
        if tid is None:
            response = {"transaction_active": False}
        else:
            response = {"transaction_active": True, "transaction_id_hex": TRANSACTIONS[tid],
                        "object_type": DISPLAY_BUNDLE, "manifest_sha256_hex": sha(bundle),
                        "next_offset": next_offset, "declared_size": size(bundle)}
        self.request(step_name, "GetObjectTransferStatus", {}, response=response)


# Whether each bundle was compiled against the fixture dictionary.
BUNDLES_DICTIONARY = {"OTHER_DICTIONARY": False}


def fresh_install():
    s = Scenario("fresh_install", 1, "A Gauge with no installed layout takes Y in three chunks, "
                 "restarts, and reports it active.")
    s.hello()
    s.object_status("status_before", outcome=NONE_OUTCOME)
    s.begin("begin", "T1", "Y")
    s.write_all("chunk", "T1", "Y")
    s.transfer_status("transfer_status", "T1", "Y", size("Y"))
    s.activate("commit", "T1", "Y", None)
    s.op("reboot", note="The restart the commit asked for, once its reply was queued.")
    s.hello()
    s.object_status("status_after", active="Y")
    return s.done()


def resume_after_disconnect():
    s = Scenario("resume_after_disconnect", 2, "The cable is pulled after one chunk; the Console "
                 "reads the resume point and resumes the same transaction.")
    s.hello()
    s.begin("begin", "T1", "Y")
    s.write("chunk_0", "T1", "Y", 0, 1024)
    s.op("reconnect")
    s.hello()
    s.transfer_status("transfer_status", "T1", "Y", 1024)
    s.begin("resume", "T1", "Y", resumed_at=1024)
    s.write_all("chunk", "T1", "Y", start=1024)
    s.activate("commit", "T1", "Y", None)
    return s.done()


def resume_after_reboot():
    s = Scenario("resume_after_reboot", 2, "Power is lost after two chunks; staging survives the "
                 "reboot to its last durable byte, and the transaction resumes.")
    s.hello()
    s.begin("begin", "T1", "Y")
    s.write("chunk_0", "T1", "Y", 0, 1024)
    s.write("chunk_1", "T1", "Y", 1024, 2048)
    s.op("reboot")
    s.hello()
    s.object_status("status", outcome=NONE_OUTCOME, pending="T1")
    s.transfer_status("transfer_status", "T1", "Y", 2048)
    s.begin("resume", "T1", "Y", resumed_at=2048)
    s.write_all("chunk", "T1", "Y", start=2048)
    s.activate("commit", "T1", "Y", None)
    return s.done()


def chunk_rules():
    s = Scenario("chunk_rules", 3, "A Gauge that advertises 512-byte chunks: the Console must "
                 "honour it. A duplicate chunk, an overlap conflict, a gap, an oversized chunk, "
                 "another transaction and a chunk past the declared size.",
                 device={"max_chunk_bytes": 512})
    s.hello()
    s.write("no_transaction", "T1", "Y", 0, 512, "NOT_FOUND", "NO_TRANSACTION")
    s.begin("begin", "T1", "Y", chunk=512)
    s.write("chunk_0", "T1", "Y", 0, 512)
    s.write("duplicate", "T1", "Y", 0, 512, duplicate=True, staged_after=512)
    changed = bytearray(data("Y")[0:512])
    changed[7] ^= 0xFF
    s.write("overlap_conflict", "T1", "Y", 0, 512, "INTEGRITY_FAILED", "OVERLAP_CONFLICT",
            payload=bytes(changed))
    s.write("gap", "T1", "Y", 1024, 1536, "INVALID_ARGUMENT", "NON_CONTIGUOUS_CHUNK")
    s.write("over_advertised", "T1", "Y", 512, 1536, "INVALID_ARGUMENT", "MALFORMED_PAYLOAD")
    s.write("other_transaction", "T2", "Y", 512, 1024, "NOT_FOUND", "TRANSACTION_MISMATCH")
    offset = 512
    index = 1
    while offset + 512 < size("Y"):
        s.write("chunk_{0}".format(index), "T1", "Y", offset, offset + 512)
        offset += 512
        index += 1
    past = data("Y")[offset:] + b"\x00"
    s.write("past_declared_size", "T1", "Y", offset, offset + len(past), "INVALID_ARGUMENT",
            "DECLARED_SIZE_MISMATCH", payload=past)
    s.write("chunk_last", "T1", "Y", offset, size("Y"))
    s.activate("commit", "T1", "Y", None)
    return s.done()


def begin_refusals():
    s = Scenario("begin_refusals", 4, "Each BeginObjectTransfer refusal in check order, none of "
                 "which writes to staging; then a transaction, and a second one refused busy.")
    s.begin("before_hello", "T1", "X", "WRONG_STATE", "HELLO_REQUIRED")
    s.hello()
    s.request("malformed", "BeginObjectTransfer", {}, "INVALID_ARGUMENT", "MALFORMED_PAYLOAD",
              raw_payload_hex="ff")
    s.request("transaction_id_15_bytes", "BeginObjectTransfer",
              {"transaction_id_hex": TRANSACTIONS["T1"][:30], "manifest": manifest("X")},
              "INVALID_ARGUMENT", "INVALID_IDENTIFIER")
    s.request("no_manifest", "BeginObjectTransfer", {"transaction_id_hex": TRANSACTIONS["T1"]},
              "INVALID_ARGUMENT", "INVALID_IDENTIFIER")
    s.begin("sha256_31_bytes", "T1", "X", "INVALID_ARGUMENT", "INVALID_IDENTIFIER",
            sha256_hex=sha("X")[:62])
    s.begin("object_id_not_sha256", "T1", "X", "INVALID_ARGUMENT", "INVALID_IDENTIFIER",
            object_id_hex=sha("Y"))
    s.begin("target_id_15_bytes", "T1", "X", "INVALID_ARGUMENT", "INVALID_IDENTIFIER",
            target_device_id_hex=GAUGE["device_id_hex"][:30])
    s.begin("firmware_image", "T1", "X", "UNSUPPORTED", "OBJECT_TYPE_UNSUPPORTED",
            object_type=FIRMWARE_IMAGE)
    s.begin("format_1", "T1", "X", "UNSUPPORTED", "UNSUPPORTED_BUNDLE_FORMAT", format_version=1)
    s.begin("another_device", "T1", "X", "INVALID_ARGUMENT", "WRONG_TARGET",
            target_device_id_hex=fx.STRANGER_DEVICE_ID_HEX)
    s.begin("another_hardware", "T1", "X", "INVALID_ARGUMENT", "WRONG_TARGET",
            target_hw=fx.HARDWARE_OTHER)
    s.begin("size_0", "T1", "X", "INVALID_ARGUMENT", "MALFORMED_PAYLOAD", encoded_size=0,
            decoded_size_limit=0)
    s.begin("size_over_maximum", "T1", "X", "OUT_OF_SPACE", "BUNDLE_TOO_LARGE",
            encoded_size=MAX_ENCODED_BYTES + 1, decoded_size_limit=MAX_ENCODED_BYTES + 1)
    s.begin("decoded_limit_differs", "T1", "X", "INVALID_ARGUMENT", "DECLARED_SIZE_MISMATCH",
            decoded_size_limit=size("X") + 1)
    s.request("status_of_firmware_images", "GetObjectStatus", {"object_type": FIRMWARE_IMAGE},
              "UNSUPPORTED", "OBJECT_TYPE_UNSUPPORTED")
    s.begin("begin", "T1", "X")
    s.begin("another_transaction", "T2", "Y", "BUSY", "TRANSACTION_BUSY")
    s.begin("same_id_other_manifest", "T1", "Y", "BUSY", "TRANSACTION_BUSY")
    s.object_status("status", outcome=NONE_OUTCOME, pending="T1")
    return s.done()


def factory_gauge():
    s = Scenario("factory_gauge", 4, "A Gauge with no configuration takes no layout: its status "
                 "is NONE without the built-in layout, which is a provisioned Gauge's. It can "
                 "still identify itself.", device={"provisioning_state": 1})
    s.hello()
    s.object_status("status", outcome=NONE_OUTCOME, built_in=False)
    s.begin("begin", "T1", "X", "WRONG_STATE", "NOT_PROVISIONED")
    s.request("identify", "IdentifyGauge", {"duration_ms": 1000},
              response={"duration_ms": 1000})
    return s.done()


def faulted_gauge():
    s = Scenario("faulted_gauge", 4, "A Gauge whose stored configuration failed at boot (D-087) "
                 "has no configuration: it considers no layout, its status is NONE without the "
                 "built-in layout, and it takes none.", device={"provisioning_state": 4})
    s.hello()
    s.object_status("status", outcome=NONE_OUTCOME, built_in=False)
    s.begin("begin", "T1", "X", "WRONG_STATE", "NOT_PROVISIONED")
    return s.done()


def display_unavailable():
    s = Scenario("display_unavailable", 4, "A Gauge whose panel did not start reports no display "
                 "profile and refuses every display bundle and IdentifyGauge.",
                 device={"panel": 0})
    s.hello()
    s.object_status("status", outcome=NONE_OUTCOME, profile=0)
    s.begin("begin", "T1", "X", "WRONG_STATE", "DISPLAY_UNAVAILABLE")
    s.request("identify", "IdentifyGauge", {"duration_ms": 5000}, "WRONG_STATE",
              "DISPLAY_UNAVAILABLE")
    return s.done()


def commit_staging_rules():
    s = Scenario("commit_staging_rules", 5, "D-085: a commit refused before the staged bytes are "
                 "examined keeps staging; staged bytes that fail their SHA-256 drop it.")
    s.hello()
    s.begin("begin", "T1", "Y")
    s.write("chunk_0", "T1", "Y", 0, 1024)
    s.commit("early", "T1", "Y", "WRONG_STATE", "INCOMPLETE_BUNDLE")
    s.commit("early_wrong_size", "T1", "Y", "INVALID_ARGUMENT", "DECLARED_SIZE_MISMATCH",
             encoded_size=size("Y") - 1)
    s.write("chunk_1", "T1", "Y", 1024, 2048)
    s.write("chunk_2", "T1", "Y", 2048, size("Y"))
    s.commit("wrong_size", "T1", "Y", "INVALID_ARGUMENT", "DECLARED_SIZE_MISMATCH",
             encoded_size=size("Y") - 1)
    s.commit("other_transaction", "T2", "Y", "NOT_FOUND", "TRANSACTION_MISMATCH")
    s.commit("wrong_digest", "T1", "Y", "INVALID_ARGUMENT", "DIGEST_MISMATCH",
             sha256_hex=sha("X"))
    s.request("malformed", "CommitObjectTransfer", {}, "INVALID_ARGUMENT", "MALFORMED_PAYLOAD",
              raw_payload_hex="ff")
    s.op("corrupt_staged_byte", offset=100,
         note="The runner inverts staged byte 100, simulating storage that lost it. The "
              "manifest and its digest are unchanged.")
    s.commit("staged_bytes_corrupt", "T1", "Y", "INTEGRITY_FAILED", "DIGEST_MISMATCH",
             human_detail="STAGED_BYTES_MISMATCH", state={"staged": None})
    s.commit("nothing_staged", "T1", "Y", "NOT_FOUND", "NO_TRANSACTION")
    s.object_status("status", outcome=NONE_OUTCOME)
    return s.done()


def commit_kept_without_panel():
    s = Scenario("commit_kept_without_panel", 5, "D-085: a commit the activator refuses on the "
                 "device's state, before it reads the staged bytes, keeps staging. A transfer "
                 "staged while the panel ran meets a boot whose panel did not start: the commit is "
                 "DISPLAY_UNAVAILABLE and the transfer stays; once the panel runs again, the same "
                 "transfer commits without being sent again.")
    s.hello()
    s.begin("begin", "T1", "Y")
    s.write_all("chunk", "T1", "Y")
    s.op("reboot", device={"panel": 0},
         note="The Gauge restarts and its panel does not identify this time.")
    s.hello()
    s.object_status("status_no_panel", outcome=NONE_OUTCOME, profile=0, pending="T1")
    s.commit("commit_no_panel", "T1", "Y", "WRONG_STATE", "DISPLAY_UNAVAILABLE")
    s.transfer_status("transfer_status", "T1", "Y", size("Y"))
    s.op("reboot", device={"panel": CO5300},
         note="The Gauge restarts and its panel identifies again.")
    s.hello()
    s.activate("commit", "T1", "Y", None)
    return s.done()


def commit_retried_after_drop():
    s = Scenario("commit_retried_after_drop", 5, "D-090 part 5: the per-connection cache records "
                 "a handler's refusal. A commit whose staged bytes fail their SHA-256 drops "
                 "staging; its retry, the same request ID and payload (commit_retried reuses "
                 "commit's request_id), is answered from the cache with the same refusal rather "
                 "than run again, which would answer NO_TRANSACTION and lose the reason. A new "
                 "request ID runs and is NO_TRANSACTION, and so is the retry once a reconnect has "
                 "cleared the cache.")
    s.hello()
    s.begin("begin", "T1", "Y")
    s.write_all("chunk", "T1", "Y")
    s.op("corrupt_staged_byte", offset=100,
         note="The runner inverts staged byte 100, as in commit_staging_rules.")
    s.commit("commit", "T1", "Y", "INTEGRITY_FAILED", "DIGEST_MISMATCH",
             human_detail="STAGED_BYTES_MISMATCH", state={"staged": None})
    s.commit("commit_retried", "T1", "Y", "INTEGRITY_FAILED", "DIGEST_MISMATCH",
             human_detail="STAGED_BYTES_MISMATCH", retry_of="commit")
    s.commit("commit_new_request", "T1", "Y", "NOT_FOUND", "NO_TRANSACTION")
    s.op("reconnect")
    s.hello()
    s.commit("commit_retried_after_reconnect", "T1", "Y", "NOT_FOUND", "NO_TRANSACTION",
             retry_of="commit")
    s.transfer_status("transfer_status")
    return s.done()


def content_refusals():
    s = Scenario("content_refusals", 6, "With X installed: a content refusal, a dictionary "
                 "refusal, a panel refusal and a store failure each drop staging and leave X "
                 "active.")
    s.hello()
    s.install("install_x", "T1", "X", None)
    for tid, bundle, status, detail, human in (
            ("T2", "BAD", "INVALID_ARGUMENT", "BUNDLE_CONTENT_INVALID",
             "THRESHOLD_INVALID view 1 widget 1 channel 1"),
            ("T3", "OTHER_DICTIONARY", "WRONG_STATE", "DICTIONARY_MISMATCH", None),
            ("T4", "OTHER_PANEL", "INVALID_ARGUMENT", "WRONG_TARGET",
             "DISPLAY_PROFILE_MISMATCH")):
        prefix = bundle.lower()
        s.begin(prefix + "_begin", tid, bundle)
        s.write_all(prefix + "_chunk", tid, bundle)
        s.commit(prefix + "_commit", tid, bundle, status, detail, human_detail=human,
                 state={"staged": None})
    s.op("fail_next_store_write",
         note="The runner makes the next write to a display slot fail.")
    s.begin("store_begin", "T5", "Y")
    s.write_all("store_chunk", "T5", "Y")
    s.commit("store_commit", "T5", "Y", "INTERNAL_ERROR", "CONFIGURATION_STORE_FAILED",
             state={"staged": None})
    s.object_status("status", active="X")
    return s.done()


def idempotent_commits():
    s = Scenario("idempotent_commits", 7, "After the restart, a commit naming the active object "
                 "is answered already_active; so are staged bytes equal to it, which write no "
                 "slot.")
    s.hello()
    s.install("install_x", "T1", "X", None)
    s.commit("repeat_after_restart", "T1", "X",
             response={"object_type": DISPLAY_BUNDLE, "active_sha256_hex": sha("X"),
                       "reboot_required": False, "already_active": True})
    s.begin("again_begin", "T2", "X")
    s.write_all("again_chunk", "T2", "X")
    s.commit("again_commit", "T2", "X",
             response={"object_type": DISPLAY_BUNDLE, "active_sha256_hex": sha("X"),
                       "reboot_required": False, "already_active": True},
             state={"staged": None})
    s.object_status("status", active="X")
    return s.done()


def abort():
    s = Scenario("abort", 8, "Abort with another ID leaves staging; with the staged ID it erases "
                 "it; a repeat is harmless.")
    s.hello()
    s.begin("begin", "T1", "X")
    s.write_all("chunk", "T1", "X")
    s.request("abort_other", "AbortObjectTransfer", {"transaction_id_hex": TRANSACTIONS["T2"]},
              response={"staging_cleared": False})
    s.request("abort", "AbortObjectTransfer", {"transaction_id_hex": TRANSACTIONS["T1"]},
              response={"staging_cleared": True}, state={"staged": None})
    s.transfer_status("transfer_status")
    s.request("abort_again", "AbortObjectTransfer", {"transaction_id_hex": TRANSACTIONS["T1"]},
              response={"staging_cleared": False})
    s.object_status("status", outcome=NONE_OUTCOME)
    return s.done()


def rollback_by_reinstall():
    s = Scenario("rollback_by_reinstall", 9, "Install X, then Y, then X again: each commit "
                 "writes the slot not in use, so active and previous swap.")
    s.hello()
    s.install("install_x", "T1", "X", None)
    s.install("install_y", "T2", "Y", "X")
    s.object_status("status_y", active="Y", previous="X")
    s.install("reinstall_x", "T3", "X", "Y")
    s.object_status("status_x", active="X", previous="Y")
    return s.done()


def boot_fallback():
    s = Scenario("boot_fallback", 10, "The newest slot becomes unacceptable for its content: the "
                 "Gauge falls back to the other at boot, and the next commit writes over the "
                 "refused slot, never the one in use.")
    s.hello()
    s.install("install_x", "T1", "X", None)
    s.install("install_y", "T2", "Y", "X")
    s.op("replace_slot", which="newest", bundle="BAD",
         note="The runner overwrites the newest display slot's payload with this bundle, "
              "digest recomputed, so the slot is intact and its bundle, for this Gauge, is "
              "refused at boot for its content.")
    s.op("reboot", state={"active_sha256_hex": sha("X"), "previous_sha256_hex": ""})
    s.hello()
    s.object_status("status_fell_back", active="X", outcome=FELL_BACK,
                    detail_text="THRESHOLD_INVALID")
    s.install("install_y_again", "T3", "Y", "X")
    s.object_status("status_after", active="Y", previous="X")
    return s.done()


def boot_refused():
    s = Scenario("boot_refused", 10, "The only stored bundle becomes unacceptable for its "
                 "content: the Gauge shows its built-in layout and says so.")
    s.hello()
    s.install("install_x", "T1", "X", None)
    s.op("replace_slot", which="newest", bundle="BAD",
         note="As in boot_fallback. The other slot was never written.")
    s.op("reboot", state={"active_sha256_hex": "", "previous_sha256_hex": ""})
    s.hello()
    s.object_status("status", outcome=REFUSED, detail_text="THRESHOLD_INVALID")
    return s.done()


def boot_foreign_newest():
    s = Scenario("boot_foreign_newest", 10, "The newest slot holds another Gauge's bundle. "
                 "docs/17: such a slot is ignored, so the Gauge renders the other as ACTIVE, "
                 "never FELL_BACK, and the next commit writes over the ignored slot.")
    s.hello()
    s.install("install_x", "T1", "X", None)
    s.install("install_y", "T2", "Y", "X")
    s.op("replace_slot", which="newest", bundle="FOREIGN",
         note="The runner overwrites the newest display slot's payload with this bundle, "
              "digest recomputed, so the slot is intact and the bundle is for another device.")
    s.op("reboot", state={"active_sha256_hex": sha("X"), "previous_sha256_hex": ""})
    s.hello()
    s.object_status("status_ignored", active="X")
    s.install("install_y_again", "T3", "Y", "X")
    s.object_status("status_after", active="Y", previous="X")
    return s.done()


def boot_foreign_only():
    s = Scenario("boot_foreign_only", 10, "The only stored bundle is another Gauge's. docs/17: "
                 "it is ignored, so nothing is stored for this device: NONE and the built-in "
                 "layout, never REFUSED. boot_detail names the rule that set it aside.")
    s.hello()
    s.install("install_x", "T1", "X", None)
    s.op("replace_slot", which="newest", bundle="FOREIGN",
         note="As in boot_foreign_newest. The other slot was never written.")
    s.op("reboot", state={"active_sha256_hex": "", "previous_sha256_hex": ""})
    s.hello()
    s.object_status("status", outcome=NONE_OUTCOME, detail_text="DEVICE_MISMATCH")
    return s.done()


def not_a_gauge(name, kind, kind_name):
    s = Scenario(name, 11, "A {0} answers the object family and IdentifyGauge as not "
                 "implemented in this build.".format(kind_name), device={"kind": kind})
    s.hello()
    s.begin("begin", "T1", "X", "UNSUPPORTED", "NOT_IMPLEMENTED_IN_THIS_BUILD")
    s.write("write", "T1", "X", 0, size("X"), "UNSUPPORTED", "NOT_IMPLEMENTED_IN_THIS_BUILD")
    s.request("transfer_status", "GetObjectTransferStatus", {}, "UNSUPPORTED",
              "NOT_IMPLEMENTED_IN_THIS_BUILD")
    s.commit("commit", "T1", "X", "UNSUPPORTED", "NOT_IMPLEMENTED_IN_THIS_BUILD")
    s.request("abort", "AbortObjectTransfer", {"transaction_id_hex": TRANSACTIONS["T1"]},
              "UNSUPPORTED", "NOT_IMPLEMENTED_IN_THIS_BUILD")
    s.request("object_status", "GetObjectStatus", {"object_type": DISPLAY_BUNDLE},
              "UNSUPPORTED", "NOT_IMPLEMENTED_IN_THIS_BUILD")
    s.request("identify", "IdentifyGauge", {"duration_ms": 5000}, "UNSUPPORTED",
              "NOT_IMPLEMENTED_IN_THIS_BUILD")
    return s.done()


def identify():
    s = Scenario("identify", 12, "IdentifyGauge shows the pattern, clamps to 30 seconds, and "
                 "ends on 0.")
    s.hello()
    s.request("five_seconds", "IdentifyGauge", {"duration_ms": 5000},
              response={"duration_ms": 5000})
    s.request("clamped", "IdentifyGauge", {"duration_ms": 60000},
              response={"duration_ms": 30000})
    s.request("end", "IdentifyGauge", {"duration_ms": 0}, response={})
    return s.done()


def build():
    return {
        "spec": "OBDuck MVP Console USB typed object transfer exchanges v1",
        "source": "D-094; docs/17-mvp-usb-protocol.md sections Message registry and Object "
                  "transfer and layout install; docs/14-wire-format.md section Display bundle "
                  "format 2 - candidate; schema/usb.proto and display.proto; D-085, D-087, "
                  "D-088, D-090, D-100.",
        "generated_by": "tools/vectors/gen_object_exchanges.py. Do not edit by hand: change the "
                        "generator and run it. make schema-test fails while this file is stale.",
        "note": "Every expectation is written from the documents. payload_hex and every "
                "response hex are protoc --encode of the protoc_text beside them, except where "
                "payload_note says otherwise. Enum values are numbers: object_type 3 is "
                "OBJECT_TYPE_DISPLAY_BUNDLE, display_profile 2 is the CO5300 panel, "
                "boot_outcome 1 to 4 are NONE, ACTIVE, FELL_BACK and REFUSED, and "
                "gauge_styles, value_fonts and display_units are display.proto's GaugeStyle, "
                "ValueFont and DisplayUnit numbers. Every bundle is display bundle format 2 "
                "(D-100).",
        "how_to_run": {
            "scenarios": "Each scenario starts from a fresh Gauge built from fixture.device, "
                         "with the scenario's `device` overrides: kind, provisioning_state, "
                         "panel (0 means the display did not start) and max_chunk_bytes. Both "
                         "display slots and object staging are empty, the device is freshly "
                         "booted, and one USB connection is open on which nothing was sent.",
            "ops": {
                "hello": "The fixture Hello request; the runner checks only that it is OK.",
                "request": "One request record of message_type with request_id and payload_hex. "
                           "A step that retries another reuses its request_id; the device's "
                           "per-connection cache answers it (D-090 part 5).",
                "reconnect": "The USB connection ends and a new one opens. The device keeps "
                             "running.",
                "reboot": "The device restarts from what it persisted, and a new connection "
                          "opens. After a commit that answered reboot_required, this is that "
                          "restart. Where the op carries `device`, those properties of the "
                          "scenario's device change from this restart on (panel 0: the display "
                          "did not start).",
                "corrupt_staged_byte": "The runner inverts the staged byte at `offset`.",
                "fail_next_store_write": "The next write to a display slot fails.",
                "replace_slot": "The runner overwrites the payload of the display slot "
                                "`which` names (newest: the highest sequence) with `bundle`, "
                                "and recomputes its digest so the slot is intact.",
            },
            "firmware": "Firmware runs every scenario against a Gauge built as product_stack "
                        "builds one: flash object staging, real SHA-256, the display-bundle "
                        "activator and its two slots, boot selection on every reboot over the "
                        "same simulated flash. It compares each answer under `comparison` and "
                        "checks state_after: the active and previous slots' SHA-256 (empty for "
                        "none) and the staged transaction ID and next offset (or none).",
            "console": "The Console's object session plays every scenario against a device that "
                       "answers each request with response.hex, re-headed with the Console's "
                       "own request ID, and checks what it sends: chunks no longer than the "
                       "advertised max_chunk_bytes, a resume only when the transaction ID and "
                       "manifest SHA-256 match its own, and the outcome it reports.",
        },
        "comparison": {
            "status": "Compared always, with detail_code.",
            "fields": "For an OK answer, `fields` is the whole response after the preamble: "
                      "each listed field compared exactly, an unlisted field must be absent or "
                      "default, null means an absent submessage, and _hex keys are bytes where "
                      "empty means absent. A refusal is the preamble alone.",
            "human_detail_starts_with": "Where given, human_detail begins with this rule name. "
                                        "Logic never branches on it.",
        },
        "fixture": FIXTURE,
        "bundles": BUNDLES,
        "transaction_ids": TRANSACTIONS,
        "scenarios": [
            fresh_install(), resume_after_disconnect(), resume_after_reboot(), chunk_rules(),
            begin_refusals(), factory_gauge(), faulted_gauge(), display_unavailable(),
            commit_staging_rules(), commit_kept_without_panel(), commit_retried_after_drop(),
            content_refusals(), idempotent_commits(), abort(),
            rollback_by_reinstall(), boot_fallback(), boot_refused(), boot_foreign_newest(),
            boot_foreign_only(),
            not_a_gauge("hub_does_not_implement", 1, "Hub"),
            not_a_gauge("bridge_does_not_implement", 2, "Bridge"), identify(),
        ],
    }


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--check", action="store_true",
                        help="fail if the committed file differs from what this writes")
    arguments = parser.parse_args(argv)
    try:
        return write_or_check(OUT, build(), arguments.check)
    except GeneratorError as error:
        sys.stderr.write("gen_object_exchanges: {0}\n".format(error))
        return EXIT_FAILED


if __name__ == "__main__":
    sys.exit(main())
