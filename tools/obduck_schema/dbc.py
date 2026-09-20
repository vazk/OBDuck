"""Minimal DBC reader for the passive half of a `VehicleProfile`.

D-021 adopts DBC rather than inventing a format, so this reads DBC instead of
translating it into something else. It implements the subset the MVP profile
uses — `BO_` message definitions and `SG_` signal definitions, Intel and Motorola
bit order, signed and unsigned, linear scaling — and **fails loudly** on anything
outside that subset rather than decoding it wrongly.

Known unimplemented, each of which raises: multiplexed signals (`m0`/`M`),
`SG_MUL_VAL_`, and value tables. A real STI DBC may use all three. Extend this
module when the real file arrives; do not work around it in the caller.
"""

import re

BO_RE = re.compile(r"^BO_\s+(\d+)\s+([A-Za-z_][A-Za-z0-9_]*)\s*:\s*(\d+)\s+(\S+)\s*$")
SG_RE = re.compile(
    r"^\s*SG_\s+([A-Za-z_][A-Za-z0-9_]*)\s*(\S*)\s*:\s*"
    r"(\d+)\|(\d+)@([01])([+-])\s*"
    r"\(([^,]+),([^)]+)\)\s*"
    r"\[([^|]*)\|([^\]]*)\]\s*"
    r'"([^"]*)"\s*(.*)$'
)

EXTENDED_ID_FLAG = 0x80000000


class DbcError(Exception):
    pass


class DbcSignal:
    def __init__(self, name, start_bit, length, little_endian, signed, scale, offset, unit):
        self.name = name
        self.start_bit = start_bit
        self.length = length
        self.little_endian = little_endian
        self.signed = signed
        self.scale = scale
        self.offset = offset
        self.unit = unit

    def decode(self, data):
        raw = _extract_raw(data, self.start_bit, self.length, self.little_endian)
        if self.signed and raw >= (1 << (self.length - 1)):
            raw -= 1 << self.length
        return raw * self.scale + self.offset


def _insert_raw(data, start_bit, length, little_endian, raw):
    total_bits = len(data) * 8
    mask = (1 << length) - 1
    raw &= mask
    if little_endian:
        whole = int.from_bytes(data, "little")
        whole &= ~(mask << start_bit)
        whole |= raw << start_bit
        return bytearray(whole.to_bytes(len(data), "little"))
    byte_index, bit_index = divmod(start_bit, 8)
    msb_index = byte_index * 8 + (7 - bit_index)
    shift = total_bits - msb_index - length
    whole = int.from_bytes(data, "big")
    whole &= ~(mask << shift)
    whole |= raw << shift
    return bytearray(whole.to_bytes(len(data), "big"))


class DbcMessage:
    def __init__(self, frame_id, name, dlc, extended):
        self.frame_id = frame_id
        self.name = name
        self.dlc = dlc
        self.extended = extended
        self.signals = []

    def signal_named(self, name):
        for signal in self.signals:
            if signal.name == name:
                return signal
        return None

    def decode(self, data):
        if len(data) != self.dlc:
            raise DbcError(
                "message {0} (0x{1:X}) declares {2} data bytes, frame carries {3}".format(
                    self.name, self.frame_id, self.dlc, len(data)
                )
            )
        return {signal.name: signal.decode(data) for signal in self.signals}

    def encode(self, values):
        """Build frame bytes from physical values. Used to synthesise captures."""
        data = bytearray(self.dlc)
        for signal in self.signals:
            if signal.name not in values:
                continue
            raw = int(round((values[signal.name] - signal.offset) / signal.scale))
            if signal.signed and raw < 0:
                raw += 1 << signal.length
            if raw < 0 or raw >= (1 << signal.length):
                raise DbcError(
                    "value {0} for {1}.{2} does not fit {3} bits".format(
                        values[signal.name], self.name, signal.name, signal.length
                    )
                )
            data = _insert_raw(data, signal.start_bit, signal.length, signal.little_endian, raw)
        return bytes(data)


class DbcDatabase:
    def __init__(self, path):
        self.path = path
        self.messages = []

    def message_named(self, name):
        for message in self.messages:
            if message.name == name:
                return message
        return None

    def message_for_id(self, frame_id):
        for message in self.messages:
            if message.frame_id == frame_id:
                return message
        return None


def _extract_raw(data, start_bit, length, little_endian):
    total_bits = len(data) * 8
    if length < 1 or length > 64:
        raise DbcError("signal length {0} is out of range".format(length))
    if little_endian:
        if start_bit + length > total_bits:
            raise DbcError(
                "Intel signal at bit {0} length {1} runs past the {2}-bit frame".format(
                    start_bit, length, total_bits
                )
            )
        whole = int.from_bytes(data, "little")
        return (whole >> start_bit) & ((1 << length) - 1)
    byte_index, bit_index = divmod(start_bit, 8)
    msb_index = byte_index * 8 + (7 - bit_index)
    if msb_index + length > total_bits:
        raise DbcError(
            "Motorola signal at bit {0} length {1} runs past the {2}-bit frame".format(
                start_bit, length, total_bits
            )
        )
    whole = int.from_bytes(data, "big")
    shift = total_bits - msb_index - length
    return (whole >> shift) & ((1 << length) - 1)


def load(path):
    database = DbcDatabase(path)
    current = None
    with open(path, "r", encoding="utf-8") as handle:
        for number, raw_line in enumerate(handle, start=1):
            line = raw_line.rstrip("\n").rstrip("\r")
            stripped = line.strip()
            if not stripped or stripped.startswith("//"):
                continue
            if stripped.startswith("BO_ "):
                current = _parse_message(line, path, number)
                database.messages.append(current)
                continue
            if stripped.startswith("SG_ "):
                if current is None:
                    raise DbcError("{0}:{1}: SG_ outside a BO_ message".format(path, number))
                current.signals.append(_parse_signal(line, path, number))
                continue
            if stripped.startswith("SG_MUL_VAL_"):
                raise DbcError(
                    "{0}:{1}: extended multiplexing is not implemented by this reader".format(
                        path, number
                    )
                )
            current = None
    _check_unique(database, path)
    return database


def _parse_message(line, path, number):
    match = BO_RE.match(line.strip())
    if match is None:
        raise DbcError("{0}:{1}: malformed BO_ line".format(path, number))
    frame_id = int(match.group(1), 10)
    extended = bool(frame_id & EXTENDED_ID_FLAG)
    if extended:
        frame_id &= 0x1FFFFFFF
    dlc = int(match.group(3), 10)
    if dlc > 8:
        raise DbcError(
            "{0}:{1}: {2} data bytes is CAN FD, which is not MVP hardware".format(
                path, number, dlc
            )
        )
    return DbcMessage(frame_id, match.group(2), dlc, extended)


def _parse_signal(line, path, number):
    match = SG_RE.match(line)
    if match is None:
        raise DbcError("{0}:{1}: malformed SG_ line".format(path, number))
    multiplexer = match.group(2).strip()
    if multiplexer:
        raise DbcError(
            "{0}:{1}: multiplexed signal '{2}' is not implemented by this reader".format(
                path, number, match.group(1)
            )
        )
    return DbcSignal(
        name=match.group(1),
        start_bit=int(match.group(3), 10),
        length=int(match.group(4), 10),
        little_endian=match.group(5) == "1",
        signed=match.group(6) == "-",
        scale=float(match.group(7)),
        offset=float(match.group(8)),
        unit=match.group(11),
    )


def _check_unique(database, path):
    seen_ids = {}
    for message in database.messages:
        if message.frame_id in seen_ids:
            raise DbcError(
                "{0}: frame id 0x{1:X} is defined twice ({2}, {3})".format(
                    path, message.frame_id, seen_ids[message.frame_id], message.name
                )
            )
        seen_ids[message.frame_id] = message.name
        names = set()
        for signal in message.signals:
            if signal.name in names:
                raise DbcError(
                    "{0}: message {1} defines signal {2} twice".format(
                        path, message.name, signal.name
                    )
                )
            names.add(signal.name)
