"""Load and validate `schema/signals.yaml` into a `SignalDictionary`.

Every scalar keeps its authored text. Numbers are normalised by a pure string
algorithm rather than by parsing to float and printing it back, so the canonical
serialization — and therefore the dictionary identity — never depends on a
language's float formatting.
"""

import re

try:
    import yaml
except ImportError:  # pragma: no cover - environment problem, not a data problem
    raise SystemExit(
        "PyYAML is required. Install it with: python3 -m pip install -r tools/requirements.txt"
    )

FORMAT_TAG = "obduck/signal-dictionary/v1"

# D-055: a topic carries at most 16 slots under either RT candidate, which is why
# the RT `present` bitmap is a u16 (docs/14-wire-format.md). Slot indices are 0 to
# 15. A slot the wire cannot carry is an error at the source, never a warning,
# because invariant 7 makes an accepted slot permanent.
MAX_SLOTS_PER_TOPIC = 16

# The remaining v1 static bounds, stated in the grammar in docs/14-wire-format.md.
# They are the Gauge's allocation limits (lib_firmware/components/gauge_ui,
# dictionary.hpp) and therefore part of the contract: a dictionary this toolchain
# accepts must never be one every Gauge refuses for a size it could have known.
MAX_ACQUISITION_GROUPS = 8
MAX_DICTIONARY_REVISION = 0xFFFF
MAX_SIGNAL_NAME_BYTES = 39
MAX_DICTIONARY_NAME_BYTES = 39
MAX_GROUP_NAME_BYTES = 31
MAX_UNIT_BYTES = 11

# `0xFFFF` is the stale/unknown sentinel in the RT acquisition group header.
MAX_AGE_MS_SENTINEL = 0xFFFF

IDENT_RE = re.compile(r"^[a-z][a-z0-9_]*$")
UNIT_RE = re.compile(r"^[A-Za-z][A-Za-z0-9_]*$")
DECIMAL_RE = re.compile(r"^[+-]?(?:0|[1-9][0-9]*)(?:\.[0-9]+)?$")
INTEGER_RE = re.compile(r"^(?:0|[1-9][0-9]*)$")
HEX_RE = re.compile(r"^0x[0-9a-f]{1,2}$")

# The shared units layer. A unit token is code-reviewed here rather than being
# created by a typo in signals.yaml. ASCII only: the canonical serialization is
# hashed and re-implemented in C and TypeScript, and a stray degree sign is a
# cross-language encoding bug waiting to happen.
UNIT_REGISTRY = {
    "rpm": "angular rate, revolutions per minute",
    "kph": "speed, kilometres per hour",
    "pct": "ratio, percent of full scale",
    "degC": "temperature, degrees Celsius",
    "kPa": "absolute pressure, kilopascal",
    "V": "electrical potential, volt",
    "bool": "dimensionless two-state flag",
}

SIGNAL_TYPES = ("f32", "bool")
SIGNAL_STATUSES = ("active", "retired")
SOURCE_KINDS = ("dbc_signal", "obd_pid")


class SchemaError(Exception):
    """A problem in the authored schema. Carries a file position when known."""

    def __init__(self, message, where=None):
        if where is not None:
            message = "{0}: {1}".format(where, message)
        super().__init__(message)


class Scalar:
    """One authored YAML scalar, with its exact text and source position."""

    def __init__(self, text, line, path):
        self.text = text
        self.line = line
        self.path = path

    @property
    def where(self):
        return "{0}:{1}".format(self.path, self.line)

    def fail(self, message):
        raise SchemaError(message, self.where)

    def as_ident(self):
        if not IDENT_RE.match(self.text):
            self.fail("'{0}' is not a lower_snake_case identifier".format(self.text))
        return self.text

    def as_text(self):
        return self.text

    def as_bool(self):
        if self.text not in ("true", "false"):
            self.fail("expected true or false, got '{0}'".format(self.text))
        return self.text == "true"

    def as_uint(self, low=0, high=None):
        if not INTEGER_RE.match(self.text):
            self.fail("expected an unsigned decimal integer, got '{0}'".format(self.text))
        value = int(self.text, 10)
        if value < low or (high is not None and value > high):
            self.fail("value {0} is outside {1}..{2}".format(value, low, high))
        return value

    def as_hex_byte(self):
        if not HEX_RE.match(self.text):
            self.fail("expected a lowercase hex byte such as 0x0c, got '{0}'".format(self.text))
        return int(self.text, 16)

    def as_decimal(self, minimum=None):
        """Return the canonical decimal text, never a float."""
        if not DECIMAL_RE.match(self.text):
            self.fail(
                "expected a plain decimal number without an exponent, got '{0}'".format(self.text)
            )
        canonical = canonical_decimal(self.text)
        if minimum is not None and float(canonical) < minimum:
            self.fail("value {0} must be >= {1}".format(canonical, minimum))
        return canonical


def canonical_decimal(text):
    """Normalise an authored decimal literal to one canonical spelling.

    `0.250`, `+0.25` and `0.25` all become `0.25`; `-0` becomes `0`. Pure string
    work, so every language produces the same bytes.
    """
    sign = "-" if text.startswith("-") else ""
    body = text.lstrip("+-")
    if "." in body:
        whole, frac = body.split(".", 1)
        frac = frac.rstrip("0")
    else:
        whole, frac = body, ""
    whole = whole.lstrip("0") or "0"
    result = whole if not frac else "{0}.{1}".format(whole, frac)
    if result == "0":
        return "0"
    return sign + result


def load_raw(path):
    """Parse YAML into plain dict/list structures whose leaves are `Scalar`."""
    with open(path, "r", encoding="utf-8") as handle:
        text = handle.read()
    if any(ord(character) > 0x7E for character in text):
        raise SchemaError(
            "schema files are US-ASCII only; the canonical serialization is hashed and "
            "re-implemented in C and TypeScript, where a stray non-ASCII byte is a silent "
            "identity difference",
            path,
        )
    node = yaml.compose(text)
    if node is None:
        raise SchemaError("file is empty", path)
    return _convert(node, path)


def _convert(node, path):
    if isinstance(node, yaml.ScalarNode):
        return Scalar(node.value, node.start_mark.line + 1, path)
    if isinstance(node, yaml.SequenceNode):
        return [_convert(child, path) for child in node.value]
    if isinstance(node, yaml.MappingNode):
        result = {}
        for key_node, value_node in node.value:
            if not isinstance(key_node, yaml.ScalarNode):
                raise SchemaError(
                    "mapping keys must be plain scalars",
                    "{0}:{1}".format(path, key_node.start_mark.line + 1),
                )
            key = key_node.value
            if key in result:
                raise SchemaError(
                    "duplicate key '{0}'".format(key),
                    "{0}:{1}".format(path, key_node.start_mark.line + 1),
                )
            result[key] = _convert(value_node, path)
        return result
    raise SchemaError("unsupported YAML node", path)


def require_keys(mapping, required, optional, where):
    if not isinstance(mapping, dict):
        raise SchemaError("expected a mapping", where)
    missing = [key for key in required if key not in mapping]
    if missing:
        raise SchemaError("missing key(s): {0}".format(", ".join(missing)), where)
    allowed = set(required) | set(optional)
    unknown = [key for key in mapping if key not in allowed]
    if unknown:
        raise SchemaError(
            "unknown key(s): {0} (allowed: {1})".format(
                ", ".join(sorted(unknown)), ", ".join(sorted(allowed))
            ),
            where,
        )


class Source:
    """Where a signal's bytes come from, inside the `VehicleProfile`."""

    def __init__(self, kind, message=None, signal=None, mode=None, pid=None, bit=None):
        self.kind = kind
        self.message = message
        self.signal = signal
        self.mode = mode
        self.pid = pid
        self.bit = bit

    def canonical(self):
        if self.kind == "dbc_signal":
            return "dbc_signal:{0}.{1}".format(self.message, self.signal)
        parts = "obd_pid:{0:02x}.{1:02x}".format(self.mode, self.pid)
        if self.bit is not None:
            parts += ".bit{0}".format(self.bit)
        return parts

    def describe(self):
        if self.kind == "dbc_signal":
            return "DBC {0}.{1}".format(self.message, self.signal)
        if self.bit is not None:
            return "OBD mode 0x{0:02X} PID 0x{1:02X} bit {2}".format(self.mode, self.pid, self.bit)
        return "OBD mode 0x{0:02X} PID 0x{1:02X}".format(self.mode, self.pid)


class Signal:
    def __init__(self, slot, name, unit, kind, status):
        self.slot = slot
        self.name = name
        self.unit = unit
        self.type = kind
        self.status = status
        self.group = None
        self.max_age_ms = None
        self.log_hz = None
        self.source = None
        self.description = ""
        self.retired_in = None
        self.note = ""

    @property
    def is_active(self):
        return self.status == "active"

    def identity(self):
        """The fields whose change is a rename, never an edit (invariant 7)."""
        return {
            "name": self.name,
            "unit": self.unit,
            "type": self.type,
            "source": self.source.canonical() if self.source else "",
        }


class AcquisitionGroup:
    def __init__(self, name, rate_hz, note=""):
        self.name = name
        self.rate_hz = rate_hz
        self.note = note


class SignalDictionary:
    def __init__(self):
        self.name = ""
        self.revision = 0
        self.topic_id = 0
        self.topic_name = ""
        self.vehicle_profile = ""
        self.provisional = True
        self.provisional_reason = ""
        self.groups = []
        self.signals = []
        self.source_path = ""
        self.warnings = []

    @property
    def active_signals(self):
        return [signal for signal in self.signals if signal.is_active]

    @property
    def retired_signals(self):
        return [signal for signal in self.signals if not signal.is_active]

    def group_named(self, name):
        for group in self.groups:
            if group.name == name:
                return group
        return None

    def signal_named(self, name):
        for signal in self.signals:
            if signal.name == name:
                return signal
        return None


def load_dictionary(path):
    raw = load_raw(path)
    require_keys(
        raw,
        required=["format", "dictionary", "acquisition_groups", "signals"],
        optional=[],
        where=path,
    )

    fmt = raw["format"].as_text()
    if fmt != FORMAT_TAG:
        raw["format"].fail("format must be '{0}', got '{1}'".format(FORMAT_TAG, fmt))

    dictionary = SignalDictionary()
    dictionary.source_path = path

    header = raw["dictionary"]
    require_keys(
        header,
        required=[
            "name",
            "revision",
            "topic_id",
            "topic_name",
            "vehicle_profile",
            "provisional",
            "provisional_reason",
        ],
        optional=[],
        where=path,
    )
    dictionary.name = header["name"].as_ident()
    if len(dictionary.name) > MAX_DICTIONARY_NAME_BYTES:
        header["name"].fail(
            "dictionary name is longer than {0} bytes, the v1 bound every Gauge "
            "enforces".format(MAX_DICTIONARY_NAME_BYTES)
        )
    dictionary.revision = header["revision"].as_uint(0, MAX_DICTIONARY_REVISION)
    dictionary.topic_id = header["topic_id"].as_uint(0, 0xFF)
    dictionary.topic_name = header["topic_name"].as_ident()
    dictionary.vehicle_profile = header["vehicle_profile"].as_text()
    dictionary.provisional = header["provisional"].as_bool()
    dictionary.provisional_reason = header["provisional_reason"].as_text()
    if not re.match(r"^[a-z0-9][a-z0-9\-]*$", dictionary.vehicle_profile):
        header["vehicle_profile"].fail("vehicle_profile must be a lowercase directory id")
    if dictionary.provisional and not dictionary.provisional_reason.strip():
        header["provisional_reason"].fail("a provisional dictionary must say why")

    seen_groups = set()
    for entry in raw["acquisition_groups"]:
        where = entry["name"].where if isinstance(entry, dict) and "name" in entry else path
        require_keys(entry, required=["name", "rate_hz"], optional=["note"], where=where)
        name = entry["name"].as_ident()
        if len(name) > MAX_GROUP_NAME_BYTES:
            entry["name"].fail(
                "group name is longer than {0} bytes, the v1 bound every Gauge "
                "enforces".format(MAX_GROUP_NAME_BYTES)
            )
        if name in seen_groups:
            entry["name"].fail("duplicate acquisition group '{0}'".format(name))
        seen_groups.add(name)
        group = AcquisitionGroup(
            name,
            entry["rate_hz"].as_decimal(minimum=0.0),
            entry["note"].as_text() if "note" in entry else "",
        )
        if float(group.rate_hz) <= 0.0:
            entry["rate_hz"].fail("acquisition rate must be greater than zero")
        dictionary.groups.append(group)
    if not dictionary.groups:
        raise SchemaError("at least one acquisition group is required", path)
    if len(dictionary.groups) > MAX_ACQUISITION_GROUPS:
        raise SchemaError(
            "{0} acquisition groups declared; more than {1} acquisition groups is beyond "
            "the v1 bound every Gauge enforces (docs/14-wire-format.md)".format(
                len(dictionary.groups), MAX_ACQUISITION_GROUPS
            ),
            path,
        )

    previous_slot = -1
    used_names = {}
    for entry in raw["signals"]:
        signal = _load_signal(entry, dictionary, path)
        if signal.slot <= previous_slot:
            raise SchemaError(
                "slot {0} is out of order; signals must be listed in ascending slot order so a "
                "renumbering is visible in the diff".format(signal.slot),
                path,
            )
        previous_slot = signal.slot
        if signal.name in used_names:
            raise SchemaError(
                "signal name '{0}' is already used by slot {1}. Names are the layout binding key "
                "(invariant 8) and are never reused, not even from a retired slot.".format(
                    signal.name, used_names[signal.name]
                ),
                path,
            )
        used_names[signal.name] = signal.slot
        dictionary.signals.append(signal)

    if not dictionary.signals:
        raise SchemaError("at least one signal is required", path)

    dictionary.warnings.extend(_group_age_warnings(dictionary))
    return dictionary


def _group_age_warnings(dictionary):
    """D-084 rule 2: warn, never fail, when one group's members declare different ages.

    A group is one acquisition event, so it goes stale at its smallest member age and
    every member then shows no data together. Differing ages are legal and leave the
    canonical form and hash alone; the warning only makes the stricter rule visible.
    """
    warnings = []
    for group in dictionary.groups:
        members = [
            signal for signal in dictionary.active_signals if signal.group == group.name
        ]
        ages = sorted({signal.max_age_ms for signal in members})
        if len(ages) < 2:
            continue
        warnings.append(
            "acquisition group '{0}': members declare different max_age_ms ({1}); the "
            "group is stale after {2} ms, its smallest, and then every member shows no "
            "data (D-084)".format(
                group.name,
                ", ".join("{0} {1}".format(s.name, s.max_age_ms) for s in members),
                ages[0],
            )
        )
    return warnings


def _load_signal(entry, dictionary, path):
    if not isinstance(entry, dict) or "slot" not in entry:
        raise SchemaError("each signal needs a slot", path)
    where = entry["slot"].where
    status = entry["status"].as_text() if "status" in entry else "active"
    if status not in SIGNAL_STATUSES:
        entry["status"].fail("status must be one of {0}".format(", ".join(SIGNAL_STATUSES)))

    if status == "active":
        require_keys(
            entry,
            required=["slot", "name", "unit", "type", "group", "max_age_ms", "log_hz", "source"],
            optional=["status", "description"],
            where=where,
        )
    else:
        require_keys(
            entry,
            required=["slot", "status", "name", "unit", "type", "retired_in", "note"],
            optional=["source", "description"],
            where=where,
        )

    slot_index = entry["slot"].as_uint(0, 0xFF)
    if slot_index >= MAX_SLOTS_PER_TOPIC:
        entry["slot"].fail(
            "slot {0} is beyond the {1}-slot topic (D-055, docs/14-wire-format.md); the RT "
            "`present` bitmap is a u16. Split the topic.".format(slot_index, MAX_SLOTS_PER_TOPIC)
        )

    signal = Signal(
        slot=slot_index,
        name=entry["name"].as_ident(),
        unit=entry["unit"].as_text(),
        kind=entry["type"].as_text(),
        status=status,
    )
    if len(signal.name) > MAX_SIGNAL_NAME_BYTES:
        entry["name"].fail(
            "signal name is longer than {0} bytes, the v1 bound every Gauge "
            "enforces".format(MAX_SIGNAL_NAME_BYTES)
        )
    if not UNIT_RE.match(signal.unit) or signal.unit not in UNIT_REGISTRY:
        entry["unit"].fail(
            "unit '{0}' is not in the units registry ({1})".format(
                signal.unit, ", ".join(sorted(UNIT_REGISTRY))
            )
        )
    if len(signal.unit) > MAX_UNIT_BYTES:
        entry["unit"].fail(
            "unit is longer than {0} bytes, the v1 bound every Gauge enforces".format(
                MAX_UNIT_BYTES
            )
        )
    if signal.type not in SIGNAL_TYPES:
        entry["type"].fail("type must be one of {0}".format(", ".join(SIGNAL_TYPES)))
    if signal.type == "bool" and signal.unit != "bool":
        entry["unit"].fail("a bool signal must carry unit 'bool'")

    if "description" in entry:
        signal.description = entry["description"].as_text()

    if "source" in entry:
        signal.source = _load_source(entry["source"], where)

    if status == "active":
        signal.group = entry["group"].as_ident()
        if dictionary.group_named(signal.group) is None:
            entry["group"].fail("unknown acquisition group '{0}'".format(signal.group))
        signal.max_age_ms = entry["max_age_ms"].as_uint(1, MAX_AGE_MS_SENTINEL - 1)
        signal.log_hz = entry["log_hz"].as_decimal(minimum=0.0)
        if float(signal.log_hz) <= 0.0:
            entry["log_hz"].fail("log_hz must be greater than zero")
    else:
        # D-062: registry provenance, compared there and frozen there, so it has one
        # spelling. It is not part of the canonical form.
        signal.retired_in = entry["retired_in"].as_uint(0, MAX_DICTIONARY_REVISION)
        signal.note = entry["note"].as_text()

    return signal


def _load_source(raw_source, where):
    if not isinstance(raw_source, dict) or "kind" not in raw_source:
        raise SchemaError("source needs a kind", where)
    kind = raw_source["kind"].as_text()
    if kind not in SOURCE_KINDS:
        raw_source["kind"].fail("source kind must be one of {0}".format(", ".join(SOURCE_KINDS)))
    if kind == "dbc_signal":
        require_keys(raw_source, ["kind", "message", "signal"], [], where)
        return Source(
            kind,
            message=raw_source["message"].as_text(),
            signal=raw_source["signal"].as_text(),
        )
    require_keys(raw_source, ["kind", "mode", "pid"], ["bit"], where)
    return Source(
        kind,
        mode=raw_source["mode"].as_hex_byte(),
        pid=raw_source["pid"].as_hex_byte(),
        bit=raw_source["bit"].as_uint(0, 7) if "bit" in raw_source else None,
    )
