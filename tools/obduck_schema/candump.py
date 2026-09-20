"""`candump -l` capture files: the format a real STI capture will arrive in.

    (1758300000.012345) can0 0C0#1A2B3C4D5E6F7080

Step 1 records the STI with `candump -l` through the Hub's SLCAN interface, so
the replay fixture reads that format directly. A real capture drops into
`schema/vehicle/<profile>/captures/` and is replayed with no code change; that is
the whole seam.
"""

import re

LINE_RE = re.compile(
    r"^\((?P<seconds>\d+)\.(?P<micros>\d{6})\)\s+(?P<interface>\S+)\s+"
    r"(?P<frame_id>[0-9A-Fa-f]+)(?P<kind>#)(?P<body>.*)$"
)


class CaptureError(Exception):
    pass


class Frame:
    def __init__(self, t_us, interface, frame_id, extended, data):
        self.t_us = t_us
        self.interface = interface
        self.frame_id = frame_id
        self.extended = extended
        self.data = data

    def format_line(self):
        width = 8 if self.extended else 3
        return "({0}.{1:06d}) {2} {3:0{4}X}#{5}".format(
            self.t_us // 1000000,
            self.t_us % 1000000,
            self.interface,
            self.frame_id,
            width,
            self.data.hex().upper(),
        )


def parse_line(line, number=0, path="<capture>"):
    match = LINE_RE.match(line.strip())
    if match is None:
        raise CaptureError("{0}:{1}: not a candump log line: {2!r}".format(path, number, line))
    body = match.group("body")
    if body.startswith("R"):
        return None
    if len(body) % 2 != 0:
        raise CaptureError("{0}:{1}: odd number of hex digits".format(path, number))
    if len(body) > 16:
        raise CaptureError(
            "{0}:{1}: {2} data bytes is CAN FD, which is not MVP hardware".format(
                path, number, len(body) // 2
            )
        )
    identifier = match.group("frame_id")
    extended = len(identifier) > 3
    t_us = int(match.group("seconds"), 10) * 1000000 + int(match.group("micros"), 10)
    return Frame(
        t_us=t_us,
        interface=match.group("interface"),
        frame_id=int(identifier, 16),
        extended=extended,
        data=bytes.fromhex(body),
    )


def load(path):
    frames = []
    with open(path, "r", encoding="ascii") as handle:
        for number, line in enumerate(handle, start=1):
            if not line.strip() or line.lstrip().startswith("#"):
                continue
            frame = parse_line(line, number, path)
            if frame is not None:
                frames.append(frame)
    if not frames:
        raise CaptureError("{0}: capture contains no CAN frames".format(path))
    for earlier, later in zip(frames, frames[1:]):
        if later.t_us < earlier.t_us:
            raise CaptureError("{0}: timestamps go backwards".format(path))
    return frames


def dump(frames, path):
    with open(path, "w", encoding="ascii") as handle:
        for frame in frames:
            handle.write(frame.format_line() + "\n")
