"""Canonical serialization of a `SignalDictionary`, and its SHA-256 identity.

`docs/14-wire-format.md` and `docs/09-versioning.md` both require the dictionary's
identity to be "the full SHA-256 of its canonical serialization". D-056 freezes
that serialization as `obduck/sigdict-canonical/v1`, and
`docs/14-wire-format.md` § "The dictionary hash is over
`obduck/sigdict-canonical/v1`" now defines it normatively. **That document is the
specification; this module is one implementation of it.** Where the two disagree,
the document wins and this module is the thing that is wrong.

The form is frozen, so a later change takes a new name rather than redefining
this one — which is why every generated artifact carries the tag: a consumer
knows which form it holds before parsing anything else.

Rules, all of them from that section, chosen so a C or TypeScript
re-implementation cannot drift:

1.  The canonical form is the hashed artifact. `signals.yaml` is its source, not
    its identity. That is what makes invariant 11 hold: the bytes stored in a run
    directory are exactly the bytes the SHA-256 covers.
2.  US-ASCII only, LF line endings, no trailing whitespace, one final newline.
3.  Every line is `key=value`. Keys are emitted in the fixed order below, never
    sorted by locale, and slot indices are zero padded to three digits.
4.  Numbers are the canonical decimal text from `model.canonical_decimal`. No
    float formatting is involved anywhere.
5.  Free text is excluded: `description`, `note`, comments and YAML layout carry
    no meaning to a consumer and must not change the identity.
6.  The vehicle profile's *id* is included; its *content hash* is not. A Gauge
    binds to the wire contract, not to how the Hub obtained the bytes. The
    profile hash travels beside the dictionary hash in the project document and
    the run header (`rollout/MVP.md` § Logging), where it belongs.
7.  Retired slots are part of the contract. A tombstone says "never interpret
    this index", so it is serialized and it changes the identity.
"""

import hashlib
import re

CANONICAL_TAG = "obduck/sigdict-canonical/v1"

SLOT_KEY_ORDER_ACTIVE = (
    "status",
    "name",
    "unit",
    "type",
    "group",
    "max_age_ms",
    "log_hz",
    "source",
)
# D-062: a tombstone is exactly these four lines. When the slot was retired is registry
# provenance, not identity.
SLOT_KEY_ORDER_RETIRED = ("status", "name", "unit", "type")


def serialize(dictionary):
    """Return the canonical serialization as `bytes`."""
    lines = [CANONICAL_TAG]
    lines.append("dictionary.name={0}".format(dictionary.name))
    lines.append("dictionary.revision={0}".format(dictionary.revision))
    lines.append("dictionary.vehicle_profile={0}".format(dictionary.vehicle_profile))
    lines.append("dictionary.provisional={0}".format(1 if dictionary.provisional else 0))
    lines.append("topic.id={0}".format(dictionary.topic_id))
    lines.append("topic.name={0}".format(dictionary.topic_name))

    for group in sorted(dictionary.groups, key=lambda item: item.name):
        lines.append("group.{0}.rate_hz={1}".format(group.name, group.rate_hz))

    for signal in sorted(dictionary.signals, key=lambda item: item.slot):
        prefix = "slot.{0:03d}".format(signal.slot)
        if signal.is_active:
            values = {
                "status": signal.status,
                "name": signal.name,
                "unit": signal.unit,
                "type": signal.type,
                "group": signal.group,
                "max_age_ms": str(signal.max_age_ms),
                "log_hz": signal.log_hz,
                "source": signal.source.canonical(),
            }
            order = SLOT_KEY_ORDER_ACTIVE
        else:
            values = {
                "status": signal.status,
                "name": signal.name,
                "unit": signal.unit,
                "type": signal.type,
            }
            order = SLOT_KEY_ORDER_RETIRED
        for key in order:
            lines.append("{0}.{1}={2}".format(prefix, key, values[key]))

    text = "\n".join(lines) + "\n"
    data = text.encode("ascii")
    return data


def sha256_hex(data):
    return hashlib.sha256(data).hexdigest()


def identity(dictionary):
    """Return `(canonical_bytes, sha256_hex)` for a dictionary."""
    data = serialize(dictionary)
    return data, sha256_hex(data)


HEADER_KEYS = (
    "dictionary.name",
    "dictionary.revision",
    "dictionary.vehicle_profile",
    "dictionary.provisional",
    "topic.id",
    "topic.name",
)

# The v1 grammar and bounds as docs/14-wire-format.md states them. Spelled out here rather
# than imported from model.py so this parser stands alone, the way a second
# implementation would.
_IDENT_RE = re.compile(r"^[a-z][a-z0-9_]*$")
_UNIT_RE = re.compile(r"^[A-Za-z][A-Za-z0-9_]*$")
_PROFILE_RE = re.compile(r"^[a-z0-9][a-z0-9\-]*$")
_UINT_RE = re.compile(r"^(?:0|[1-9][0-9]*)$")
_DECIMAL_RE = re.compile(r"^(?:0|[1-9][0-9]*)(?:\.[0-9]*[1-9])?$")
_SOURCE_RE = re.compile(r"^[!-~]+$")
MAX_SLOTS_PER_TOPIC = 16
MAX_ACQUISITION_GROUPS = 8
MAX_REVISION = 0xFFFF
MAX_NAME_BYTES = 39
MAX_GROUP_NAME_BYTES = 31
MAX_UNIT_BYTES = 11


def parse(data):
    """Parse a canonical serialization back into an ordered key/value list.

    Validates the full v1 grammar from docs/14-wire-format.md, so it refuses exactly what
    the Gauge parser refuses: unknown keys, keys out of order, a tombstone with more or
    fewer than its four lines, a reused name, a slot the wire cannot carry. A consumer that
    only needs to verify or display a dictionary does not need the YAML source, and a
    second implementation has this and the document to match.
    """
    if isinstance(data, bytes):
        try:
            text = data.decode("ascii")
        except UnicodeDecodeError:
            raise ValueError("canonical serialization must be ASCII")
    else:
        text = data
    if not text.endswith("\n"):
        raise ValueError("canonical serialization must end with exactly one newline")
    if "\r" in text:
        raise ValueError("canonical serialization must use LF line endings")
    lines = text[:-1].split("\n")
    if not lines or lines[0] != CANONICAL_TAG:
        raise ValueError("canonical serialization must begin with {0}".format(CANONICAL_TAG))
    entries = []
    for number, line in enumerate(lines[1:], start=2):
        if line != line.strip():
            raise ValueError("line {0} has leading or trailing whitespace".format(number))
        if "=" not in line:
            raise ValueError("line {0} is not key=value".format(number))
        key, value = line.split("=", 1)
        if not key:
            raise ValueError("line {0} has an empty key".format(number))
        if not value:
            raise ValueError("line {0} has an empty value".format(number))
        entries.append((key, value))
    _validate(entries)
    return entries


def _validate(entries):
    """Refuse anything outside the v1 grammar. Line numbers count the tag as line 1."""

    def fail(index, message):
        raise ValueError("line {0}: {1}".format(index + 2, message))

    index = 0
    for key in HEADER_KEYS:
        if index >= len(entries) or entries[index][0] != key:
            fail(index, "expected {0}".format(key))
        value = entries[index][1]
        if key in ("dictionary.name", "topic.name"):
            if not _IDENT_RE.match(value) or len(value) > MAX_NAME_BYTES:
                fail(index, "{0} is not an identifier of at most {1} bytes".format(key, MAX_NAME_BYTES))
        elif key == "dictionary.revision":
            if not _UINT_RE.match(value) or int(value) > MAX_REVISION:
                fail(index, "revision must be an unsigned integer up to {0}".format(MAX_REVISION))
        elif key == "dictionary.vehicle_profile":
            if not _PROFILE_RE.match(value):
                fail(index, "vehicle_profile must be a lowercase directory id")
        elif key == "dictionary.provisional":
            if value not in ("0", "1"):
                fail(index, "provisional must be 0 or 1")
        elif key == "topic.id":
            if not _UINT_RE.match(value) or int(value) > 0xFF:
                fail(index, "topic.id must be an unsigned integer up to 255")
        index += 1

    groups = []
    while index < len(entries) and entries[index][0].startswith("group."):
        key, value = entries[index]
        if not key.endswith(".rate_hz"):
            fail(index, "the only group key is rate_hz")
        name = key[len("group."):-len(".rate_hz")]
        if not _IDENT_RE.match(name) or len(name) > MAX_GROUP_NAME_BYTES:
            fail(index, "group name is not an identifier of at most {0} bytes".format(MAX_GROUP_NAME_BYTES))
        if groups and not name > groups[-1]:
            fail(index, "group lines are sorted by name in byte order, each once")
        if not _DECIMAL_RE.match(value) or float(value) <= 0.0:
            fail(index, "rate_hz must be a positive canonical decimal")
        groups.append(name)
        index += 1
    if not groups:
        fail(index, "at least one group line is required")
    if len(groups) > MAX_ACQUISITION_GROUPS:
        fail(index, "more than {0} groups".format(MAX_ACQUISITION_GROUPS))

    names = set()
    previous_slot = -1
    while index < len(entries):
        key, value = entries[index]
        parts = key.split(".")
        if parts[0] != "slot" or len(parts) != 3 or len(parts[1]) != 3 or not parts[1].isdigit():
            fail(index, "only slot.NNN.<key> lines may follow the group lines; got {0}".format(key))
        slot = int(parts[1])
        if slot == previous_slot:
            fail(index, "slot {0} carries an extra key {1}: a retired slot has exactly four "
                        "lines and an active slot eight".format(slot, parts[2]))
        if slot < previous_slot:
            fail(index, "slot blocks are in ascending index order")
        if slot >= MAX_SLOTS_PER_TOPIC:
            fail(index, "slot {0} is beyond the {1}-slot topic".format(slot, MAX_SLOTS_PER_TOPIC))
        if parts[2] != "status":
            fail(index, "a slot block begins with status")
        if value not in ("active", "retired"):
            fail(index, "status must be active or retired")
        order = SLOT_KEY_ORDER_ACTIVE if value == "active" else SLOT_KEY_ORDER_RETIRED
        block = {}
        for expected_key in order:
            wanted = "slot.{0:03d}.{1}".format(slot, expected_key)
            if index >= len(entries) or entries[index][0] != wanted:
                fail(index, "slot {0}: expected {1}".format(slot, wanted))
            block[expected_key] = entries[index][1]
            index += 1
        name = block["name"]
        if not _IDENT_RE.match(name) or len(name) > MAX_NAME_BYTES:
            fail(index, "slot {0}: name is not an identifier of at most {1} bytes".format(slot, MAX_NAME_BYTES))
        if name in names:
            fail(index, "slot {0}: name {1} is already used; a name is never reused, not even "
                        "from a retired slot".format(slot, name))
        names.add(name)
        if not _UNIT_RE.match(block["unit"]) or len(block["unit"]) > MAX_UNIT_BYTES:
            fail(index, "slot {0}: unit is not a unit token of at most {1} bytes".format(slot, MAX_UNIT_BYTES))
        if block["type"] not in ("f32", "bool"):
            fail(index, "slot {0}: type must be f32 or bool".format(slot))
        if value == "active":
            if block["group"] not in groups:
                fail(index, "slot {0}: group {1} is not declared".format(slot, block["group"]))
            if not _UINT_RE.match(block["max_age_ms"]) or not 1 <= int(block["max_age_ms"]) <= 0xFFFE:
                fail(index, "slot {0}: max_age_ms must be 1 to 65534".format(slot))
            if not _DECIMAL_RE.match(block["log_hz"]) or float(block["log_hz"]) <= 0.0:
                fail(index, "slot {0}: log_hz must be a positive canonical decimal".format(slot))
            if not _SOURCE_RE.match(block["source"]):
                fail(index, "slot {0}: source must be printable US-ASCII without spaces".format(slot))
        previous_slot = slot
    if previous_slot < 0:
        fail(index, "at least one slot block is required")
