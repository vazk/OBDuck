"""Emit the committed test vectors for the schema formats.

`docs/14-wire-format.md`: "Every production endpoint that implements a format
must pass that format's vectors." Two formats belong to step 2:

* the dictionary identity — canonical serialization and its SHA-256;
* the decode pipeline — CAN frame bytes to engineering units.

Each file carries a `negative` array. An endpoint runner that only checks the
positive cases has not proved it can fail, which is a step-2 exit criterion.
"""

import json

from . import canonical, obd

DECODE_TOLERANCE = 1e-6


def _write(path, document):
    text = json.dumps(document, indent=2) + "\n"
    with open(path, "w", encoding="utf-8") as handle:
        handle.write(text)
    return text


def _slot_table(dictionary):
    """The per-slot table a runner compares against the canonical text.

    A retired slot lists exactly the four fields its tombstone carries (D-062). When a
    slot was retired is provenance and lives in the slot registry, not here.
    """
    slots = []
    for signal in sorted(dictionary.signals, key=lambda item: item.slot):
        entry = {
            "slot": signal.slot,
            "status": signal.status,
            "name": signal.name,
            "unit": signal.unit,
            "type": signal.type,
        }
        if signal.is_active:
            entry.update(
                {
                    "group": signal.group,
                    "max_age_ms": signal.max_age_ms,
                    "log_hz": float(signal.log_hz),
                    "source": signal.source.canonical(),
                }
            )
        slots.append(entry)
    return slots


def emit_identity(path, dictionary, canonical_text, sha256_hex, generator_command):
    slots = _slot_table(dictionary)

    document = {
        "spec": "OBDuck signal dictionary identity v1",
        "generated_by": generator_command,
        "canonical_form": canonical.CANONICAL_TAG,
        "hash": "SHA-256",
        "rules": [
            "US-ASCII only, LF line endings, no trailing whitespace, exactly one final newline.",
            "Line 1 is the canonical-form tag; every other line is key=value.",
            "Slot indices are zero padded to three digits and emitted in ascending order.",
            "Numbers are canonical decimal text; no float formatting is involved.",
            "description and note are documentation and are excluded from the identity.",
            "The hashed artifact is the canonical text itself, so a stored copy verifies.",
        ],
        "dictionary": {
            "name": dictionary.name,
            "revision": dictionary.revision,
            "topic_id": dictionary.topic_id,
            "topic_name": dictionary.topic_name,
            "vehicle_profile": dictionary.vehicle_profile,
            "provisional": dictionary.provisional,
        },
        "expected": {
            "canonical_sha256_hex": sha256_hex,
            "canonical_length_bytes": len(canonical_text.encode("ascii")),
            "canonical_text": canonical_text,
            "slots": slots,
        },
        "negative": _identity_negative_cases(canonical_text),
    }
    return _write(path, document)


def emit_tombstone(path, dictionary, canonical_text, sha256_hex, generator_command,
                   fixture_relative_path):
    """The tombstone vector: a dictionary with a retired slot, from a fixture (D-062).

    The committed dictionary has no retired slot, so nothing in the identity vector
    proves that a consumer accepts the four-line tombstone the generator produces or
    refuses the shapes it must not. This vector is generated from a fixture that has
    one, and it is checked for staleness by the same `--check` path as the identity
    vector, so it cannot rot quietly.
    """
    retired = [
        signal for signal in sorted(dictionary.signals, key=lambda item: item.slot)
        if not signal.is_active
    ]
    if not retired:
        raise ValueError("the tombstone fixture {0} has no retired slot".format(fixture_relative_path))

    document = {
        "spec": "OBDuck signal dictionary tombstone v1",
        "generated_by": generator_command,
        "source_fixture": fixture_relative_path,
        "canonical_form": canonical.CANONICAL_TAG,
        "hash": "SHA-256",
        "rules": [
            "A retired slot serializes as exactly four lines: status=retired, name, unit, type (D-062).",
            "No other slot key may appear on a retired slot; retired_in is registry provenance, not identity.",
            "A retired slot's name is reserved forever and never resolves for a layout.",
            "Every other rule of the identity vector applies unchanged.",
        ],
        "dictionary": {
            "name": dictionary.name,
            "revision": dictionary.revision,
            "topic_id": dictionary.topic_id,
            "topic_name": dictionary.topic_name,
            "vehicle_profile": dictionary.vehicle_profile,
            "provisional": dictionary.provisional,
        },
        "expected": {
            "canonical_sha256_hex": sha256_hex,
            "canonical_length_bytes": len(canonical_text.encode("ascii")),
            "canonical_text": canonical_text,
            "slots": _slot_table(dictionary),
            "retired_slots": [signal.slot for signal in retired],
        },
        "negative": _tombstone_negative_cases(canonical_text, dictionary, retired[0]),
    }
    return _write(path, document)


def _tombstone_negative_cases(canonical_text, dictionary, tombstone):
    prefix = "slot.{0:03d}.".format(tombstone.slot)
    type_line = "{0}type={1}\n".format(prefix, tombstone.type)
    name_line = "{0}name={1}\n".format(prefix, tombstone.name)
    status_line = "{0}status=retired\n".format(prefix)
    for line in (type_line, name_line, status_line):
        if canonical_text.count(line) != 1:
            raise ValueError("tombstone fixture lacks the line {0!r}".format(line))
    first_group = sorted(group.name for group in dictionary.groups)[0]
    highest = max(signal.slot for signal in dictionary.signals)
    reuse_prefix = "slot.{0:03d}.".format(highest + 1)
    reused = canonical_text + "".join(
        "{0}{1}\n".format(reuse_prefix, line)
        for line in (
            "status=active",
            "name={0}".format(tombstone.name),
            "unit={0}".format(tombstone.unit),
            "type={0}".format(tombstone.type),
            "group={0}".format(first_group),
            "max_age_ms=1000",
            "log_hz=1",
            "source=obd_pid:01.0c",
        )
    )
    return [
        {
            "name": "retired_in_inside_the_identity",
            "expect": "reject",
            "reason": "retired_in is registry provenance. Inside the canonical form it is an unknown key (D-062).",
            "canonical_text": canonical_text.replace(type_line, type_line + prefix + "retired_in=2\n"),
        },
        {
            "name": "active_key_on_a_tombstone",
            "expect": "reject",
            "reason": "A tombstone carrying an active-only key is a second spelling of one dictionary.",
            "canonical_text": canonical_text.replace(type_line, type_line + prefix + "group=" + first_group + "\n"),
        },
        {
            "name": "tombstone_without_a_name",
            "expect": "reject",
            "reason": "The name is what a tombstone reserves; without it the reservation cannot be enforced.",
            "canonical_text": canonical_text.replace(name_line, ""),
        },
        {
            "name": "retired_name_reused_by_a_later_slot",
            "expect": "reject",
            "reason": "A name is never reused, not even from a retired slot (invariant 7).",
            "canonical_text": reused,
        },
        {
            "name": "tombstone_relabelled_active",
            "expect": "reject",
            "reason": "An active slot carries eight keys; four with status=active is malformed, not a resurrection.",
            "canonical_text": canonical_text.replace(status_line, prefix + "status=active\n"),
        },
    ]


def _identity_negative_cases(canonical_text):
    lines = canonical_text.split("\n")
    mutated = None
    for index, line in enumerate(lines):
        if line.endswith(".unit=degC"):
            mutated = list(lines)
            mutated[index] = line.replace(".unit=degC", ".unit=kPa")
            break
    if mutated is None:
        for index, line in enumerate(lines):
            if ".max_age_ms=" in line:
                mutated = list(lines)
                mutated[index] = line.split("=")[0] + "=1"
                break
    cases = [
        {
            "name": "unit_changed",
            "expect": "hash_differs",
            "reason": (
                "Changing a signal's unit is a rename, not an edit (invariant 7). The identity "
                "must move so no consumer keeps rendering under the old contract."
            ),
            "canonical_text": "\n".join(mutated),
        },
        {
            "name": "crlf_line_endings",
            "expect": "reject",
            "reason": "CRLF would change the bytes and therefore the identity on one platform.",
            "canonical_text": canonical_text.replace("\n", "\r\n"),
        },
        {
            "name": "missing_final_newline",
            "expect": "reject",
            "reason": "The canonical form ends with exactly one newline.",
            "canonical_text": canonical_text.rstrip("\n"),
        },
        {
            "name": "wrong_canonical_tag",
            "expect": "reject",
            "reason": "A consumer must refuse a serialization whose canonical form it does not know.",
            "canonical_text": canonical_text.replace(
                canonical.CANONICAL_TAG, "obduck/sigdict-canonical/v0", 1
            ),
        },
        {
            "name": "trailing_whitespace",
            "expect": "reject",
            "reason": "Invisible whitespace must never be able to change an identity silently.",
            "canonical_text": canonical_text.replace("\n", " \n", 1),
        },
    ]
    return cases


def emit_decode(path, profile, dictionary, sha256_hex, generator_command):
    cases = []
    for signal in sorted(dictionary.active_signals, key=lambda item: item.slot):
        cases.append(_decode_case(profile, signal))

    document = {
        "spec": "OBDuck signal decode v1",
        "generated_by": generator_command,
        "provisional": bool(profile.provisional or dictionary.provisional),
        "provisional_note": (
            "Frame ids, bit offsets and PID availability are placeholders until the step-2 "
            "vehicle capture replaces schema/vehicle/{0}/. The decode arithmetic is real; the "
            "numbers it is applied to are not.".format(dictionary.vehicle_profile)
        ),
        "vehicle_profile": dictionary.vehicle_profile,
        "dictionary_sha256_hex": sha256_hex,
        "tolerance": DECODE_TOLERANCE,
        "diagnostics": {
            "request_id_hex": "{0:03x}".format(profile.diagnostics.request_id),
            "response_id_hex": "{0:03x}".format(profile.diagnostics.response_id),
        },
        "cases": cases,
        "negative": _decode_negative_cases(profile, dictionary),
    }
    return _write(path, document)


def _decode_case(profile, signal):
    source = signal.source
    if source.kind == "dbc_signal":
        message = profile.dbc.message_named(source.message)
        target = _representative_value(signal)
        data = message.encode({source.signal: target})
        decoded = message.decode(data)[source.signal]
        return {
            "name": signal.name,
            "source": source.canonical(),
            "frame": {
                "id_hex": "{0:03x}".format(message.frame_id),
                "extended": message.extended,
                "data_hex": data.hex(),
            },
            "expect": {
                "slot": signal.slot,
                "signal": signal.name,
                "unit": signal.unit,
                "value": decoded,
            },
        }

    definition = profile.diagnostics.pid_for(source.mode, source.pid)
    payload = _representative_pid_payload(definition, signal)
    frame = obd.build_response(source.mode, source.pid, payload)
    _mode, _pid, value = obd.decode_response(profile.diagnostics, frame)
    return {
        "name": signal.name,
        "source": source.canonical(),
        "frame": {
            "id_hex": "{0:03x}".format(profile.diagnostics.response_id),
            "extended": False,
            "data_hex": frame.hex(),
        },
        "expect": {
            "slot": signal.slot,
            "signal": signal.name,
            "unit": signal.unit,
            "value": value,
        },
    }


def _representative_value(signal):
    """A value in the middle of the plausible range for this unit."""
    return {
        "rpm": 3250.0,
        "kph": 88.0,
        "pct": 42.0,
        "degC": 87.0,
        "kPa": 154.0,
        "V": 13.8,
        "bool": 1.0,
    }[signal.unit]


def _representative_pid_payload(definition, signal):
    if definition.transform == "bit":
        return bytes([1 << definition.fields["bit_index"]])
    target = _representative_value(signal)
    scale = definition.fields["scale_num"] / definition.fields["scale_den"]
    raw = int(round((target - definition.fields["offset"]) / scale))
    width = definition.fields["width"]
    raw = max(0, min(raw, (1 << (8 * width)) - 1))
    return raw.to_bytes(width, "big")


def _decode_negative_cases(profile, dictionary):
    first_dbc = None
    for signal in dictionary.active_signals:
        if signal.source.kind == "dbc_signal":
            first_dbc = profile.dbc.message_named(signal.source.message)
            break

    cases = []
    if first_dbc is not None:
        cases.append(
            {
                "name": "short_dbc_frame",
                "expect": "reject",
                "reason": (
                    "The message declares {0} data bytes. A shorter frame must be rejected, "
                    "never zero-extended.".format(first_dbc.dlc)
                ),
                "frame": {
                    "id_hex": "{0:03x}".format(first_dbc.frame_id),
                    "extended": first_dbc.extended,
                    "data_hex": bytes(first_dbc.dlc - 1).hex(),
                },
            }
        )
    cases.append(
        {
            "name": "multi_frame_isotp_response",
            "expect": "reject",
            "reason": (
                "A first-frame PCI means the response needs ISO-TP reassembly. The host "
                "fixture does not implement it and must say so rather than decode the "
                "fragment."
            ),
            "frame": {
                "id_hex": "{0:03x}".format(profile.diagnostics.response_id),
                "extended": False,
                "data_hex": "100a410001020304",
            },
        }
    )
    cases.append(
        {
            "name": "negative_response",
            "expect": "ignore",
            "reason": "A 0x7F negative response carries no signal value and updates nothing.",
            "frame": {
                "id_hex": "{0:03x}".format(profile.diagnostics.response_id),
                "extended": False,
                "data_hex": "037f0112555555",
            },
        }
    )
    cases.append(
        {
            "name": "isotp_length_past_end",
            "expect": "reject",
            "reason": "A declared ISO-TP length longer than the frame must not read past it.",
            "frame": {
                "id_hex": "{0:03x}".format(profile.diagnostics.response_id),
                "extended": False,
                "data_hex": "07410c1a",
            },
        }
    )
    return cases
