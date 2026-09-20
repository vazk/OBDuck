"""The diagnostic half of a `VehicleProfile`: request/response PID decoding.

This reads the diagnostic companion file that sits beside the DBC, and decodes
ISO-TP **single-frame** mode-01 responses. Multi-frame ISO-TP is deliberately not
implemented here: none of the MVP signal set needs it, and a half-implemented
reassembler would be worse than an explicit failure. A response whose PCI says
first-frame raises.

Transforms are declared as exact rationals (`scale_num` / `scale_den`) rather
than decimal scale factors, so a PID such as throttle position (100/255) has no
rounding written into the profile.
"""

from . import model

SINGLE_FRAME_MASK = 0xF0
SINGLE_FRAME = 0x00
FIRST_FRAME = 0x10
RESPONSE_MODE_OFFSET = 0x40


class ObdError(Exception):
    pass


class PidDefinition:
    def __init__(self, mode, pid, name, transform, fields):
        self.mode = mode
        self.pid = pid
        self.name = name
        self.transform = transform
        self.fields = fields

    @property
    def key(self):
        return (self.mode, self.pid)

    def decode(self, payload):
        if self.transform == "linear":
            width = self.fields["width"]
            if len(payload) < width:
                raise ObdError(
                    "PID 0x{0:02X} needs {1} data byte(s), response carries {2}".format(
                        self.pid, width, len(payload)
                    )
                )
            raw = int.from_bytes(payload[:width], "big", signed=self.fields["signed"])
            return (
                raw * self.fields["scale_num"] / self.fields["scale_den"] + self.fields["offset"]
            )
        index = self.fields["byte_index"]
        if len(payload) <= index:
            raise ObdError(
                "PID 0x{0:02X} reads byte {1}, response carries {2}".format(
                    self.pid, index, len(payload)
                )
            )
        return 1.0 if payload[index] & (1 << self.fields["bit_index"]) else 0.0


class DiagnosticProfile:
    def __init__(self, path):
        self.path = path
        self.bus_bitrate = 0
        self.request_id = 0
        self.response_id = 0
        self.poll_cycle_ms = 0
        self.provisional = True
        self.pids = {}

    def pid_for(self, mode, pid):
        return self.pids.get((mode, pid))


def load(path):
    raw = model.load_raw(path)
    model.require_keys(
        raw,
        required=[
            "format",
            "provisional",
            "bus_bitrate",
            "request_id",
            "response_id",
            "poll_cycle_ms",
            "pids",
        ],
        optional=["note"],
        where=path,
    )
    if raw["format"].as_text() != "obduck/diagnostic-companion/v1":
        raw["format"].fail("unexpected diagnostic companion format")

    profile = DiagnosticProfile(path)
    profile.provisional = raw["provisional"].as_bool()
    profile.bus_bitrate = raw["bus_bitrate"].as_uint(1, 1000000)
    profile.request_id = int(raw["request_id"].as_text(), 16)
    profile.response_id = int(raw["response_id"].as_text(), 16)
    profile.poll_cycle_ms = raw["poll_cycle_ms"].as_uint(1, 60000)

    for entry in raw["pids"]:
        model.require_keys(
            entry,
            required=["mode", "pid", "name", "transform"],
            optional=[
                "width",
                "signed",
                "scale_num",
                "scale_den",
                "offset",
                "byte_index",
                "bit_index",
                "unit",
                "note",
            ],
            where=path,
        )
        mode = entry["mode"].as_hex_byte()
        pid = entry["pid"].as_hex_byte()
        transform = entry["transform"].as_text()
        if transform == "linear":
            fields = {
                "width": entry["width"].as_uint(1, 4),
                "signed": entry["signed"].as_bool() if "signed" in entry else False,
                "scale_num": float(entry["scale_num"].as_decimal()),
                "scale_den": float(entry["scale_den"].as_decimal()),
                "offset": float(entry["offset"].as_decimal()),
            }
            if fields["scale_den"] == 0.0:
                entry["scale_den"].fail("scale_den must not be zero")
        elif transform == "bit":
            fields = {
                "byte_index": entry["byte_index"].as_uint(0, 7),
                "bit_index": entry["bit_index"].as_uint(0, 7),
            }
        else:
            entry["transform"].fail("transform must be 'linear' or 'bit'")
        definition = PidDefinition(mode, pid, entry["name"].as_text(), transform, fields)
        if definition.key in profile.pids:
            entry["pid"].fail("PID 0x{0:02X} is declared twice".format(pid))
        profile.pids[definition.key] = definition
    if not profile.pids:
        raise model.SchemaError("no PIDs declared", path)
    return profile


def decode_response(profile, data):
    """Decode one ISO-TP single-frame mode-01 response.

    Returns `(mode, pid, value)`, or `None` when the frame is a negative
    response or carries a service this profile does not declare.
    """
    if len(data) < 3:
        raise ObdError("diagnostic response is only {0} byte(s)".format(len(data)))
    pci = data[0]
    if pci & SINGLE_FRAME_MASK == FIRST_FRAME:
        raise ObdError(
            "multi-frame ISO-TP response: reassembly is not implemented by the host fixture"
        )
    if pci & SINGLE_FRAME_MASK != SINGLE_FRAME:
        raise ObdError("unsupported ISO-TP PCI 0x{0:02X}".format(pci))
    length = pci & 0x0F
    if length < 2 or length > len(data) - 1:
        raise ObdError("declared ISO-TP length {0} does not fit the frame".format(length))
    body = data[1 : 1 + length]
    service = body[0]
    if service == 0x7F:
        return None
    if service < RESPONSE_MODE_OFFSET:
        raise ObdError("0x{0:02X} is a request service, not a response".format(service))
    mode = service - RESPONSE_MODE_OFFSET
    pid = body[1]
    definition = profile.pid_for(mode, pid)
    if definition is None:
        return None
    return (mode, pid, definition.decode(body[2:]))


def build_response(mode, pid, payload):
    """Build an ISO-TP single-frame response. Used to synthesise captures."""
    body = bytes([mode + RESPONSE_MODE_OFFSET, pid]) + bytes(payload)
    if len(body) > 7:
        raise ObdError("response body does not fit one ISO-TP single frame")
    frame = bytes([len(body)]) + body
    return frame + b"\x55" * (8 - len(frame))
