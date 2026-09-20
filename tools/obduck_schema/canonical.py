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
SLOT_KEY_ORDER_RETIRED = ("status", "name", "unit", "type", "retired_in")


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
                "retired_in": signal.retired_in,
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


def parse(data):
    """Parse a canonical serialization back into an ordered key/value list.

    A consumer that only needs to verify or display a dictionary does not need
    the YAML source. Kept deliberately small: this is the shape a firmware or
    TypeScript re-implementation has to match.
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
        entries.append((key, value))
    return entries
