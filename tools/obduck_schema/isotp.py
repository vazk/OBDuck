"""ISO 15765-2 (ISO-TP) reassembly over classic CAN, for captures.

Diagnostic traffic on the STI's bus, whether OBD-II, SSM over CAN or UDS, is carried
as ISO-TP payloads on the 0x7E0/0x7E8 pair. A capture holds the CAN frames; this
module turns them back into the messages a tester and the ECU exchanged, one state
machine per CAN ID, and records what did not reassemble instead of guessing.

Classic CAN only: a payload is at most 4095 bytes and a frame at most 8. This is a
reader of recorded traffic. It never sends flow control and it never times out,
because a capture has no clock to wait on; an unfinished message at the end of the
capture is reported as such.
"""

SINGLE_FRAME = 0x0
FIRST_FRAME = 0x1
CONSECUTIVE_FRAME = 0x2
FLOW_CONTROL = 0x3

FLOW_STATUS_NAMES = {0: "CTS", 1: "WAIT", 2: "OVERFLOW"}


class Message:
    """One reassembled ISO-TP payload on one CAN ID."""

    def __init__(self, frame_id, extended, t_first_us, t_last_us, payload, frame_count):
        self.frame_id = frame_id
        self.extended = extended
        self.t_first_us = t_first_us
        self.t_last_us = t_last_us
        self.payload = payload
        self.frame_count = frame_count

    @property
    def multi_frame(self):
        return self.frame_count > 1


class FlowControl:
    def __init__(self, frame_id, t_us, status, block_size, st_min):
        self.frame_id = frame_id
        self.t_us = t_us
        self.status = status
        self.block_size = block_size
        self.st_min = st_min

    @property
    def status_name(self):
        return FLOW_STATUS_NAMES.get(self.status, "RESERVED_{0}".format(self.status))


class Anomaly:
    def __init__(self, frame_id, t_us, reason):
        self.frame_id = frame_id
        self.t_us = t_us
        self.reason = reason


class _Pending:
    def __init__(self, t_first_us, length, data):
        self.t_first_us = t_first_us
        self.length = length
        self.data = bytearray(data)
        self.next_sequence = 1
        self.frame_count = 1


class Reassembler:
    """Feed frames in capture order; read `messages`, `flow_controls` and `anomalies`."""

    def __init__(self):
        self.messages = []
        self.flow_controls = []
        self.anomalies = []
        self._pending = {}

    def feed(self, frame_id, extended, t_us, data):
        if not data:
            self.anomalies.append(Anomaly(frame_id, t_us, "empty frame"))
            return
        pci_type = data[0] >> 4
        if pci_type == SINGLE_FRAME:
            self._single(frame_id, extended, t_us, data)
        elif pci_type == FIRST_FRAME:
            self._first(frame_id, extended, t_us, data)
        elif pci_type == CONSECUTIVE_FRAME:
            self._consecutive(frame_id, extended, t_us, data)
        elif pci_type == FLOW_CONTROL:
            self._flow_control(frame_id, t_us, data)
        else:
            self.anomalies.append(
                Anomaly(frame_id, t_us, "PCI type {0:X} is not ISO-TP".format(pci_type))
            )

    def finish(self):
        """Report every message still open at the end of the capture."""
        for frame_id, pending in sorted(self._pending.items()):
            self.anomalies.append(
                Anomaly(
                    frame_id,
                    pending.t_first_us,
                    "capture ended with {0} of {1} bytes received".format(
                        len(pending.data), pending.length
                    ),
                )
            )
        self._pending.clear()

    def _abandon(self, frame_id, t_us, reason):
        pending = self._pending.pop(frame_id, None)
        if pending is not None:
            self.anomalies.append(
                Anomaly(
                    frame_id,
                    t_us,
                    "{0}; abandoned {1} of {2} bytes".format(
                        reason, len(pending.data), pending.length
                    ),
                )
            )

    def _single(self, frame_id, extended, t_us, data):
        length = data[0] & 0x0F
        if length == 0 or length > 7 or length > len(data) - 1:
            self.anomalies.append(
                Anomaly(frame_id, t_us, "single frame with length {0}".format(length))
            )
            return
        if frame_id in self._pending:
            self._abandon(frame_id, t_us, "single frame interrupted a multi-frame message")
        self.messages.append(
            Message(frame_id, extended, t_us, t_us, bytes(data[1 : 1 + length]), 1)
        )

    def _first(self, frame_id, extended, t_us, data):
        if len(data) < 3:
            self.anomalies.append(Anomaly(frame_id, t_us, "first frame shorter than 3 bytes"))
            return
        length = ((data[0] & 0x0F) << 8) | data[1]
        if length < 8:
            self.anomalies.append(
                Anomaly(frame_id, t_us, "first frame announcing {0} bytes".format(length))
            )
            return
        if frame_id in self._pending:
            self._abandon(frame_id, t_us, "first frame interrupted a multi-frame message")
        self._pending[frame_id] = _Pending(t_us, length, data[2:])
        self._pending[frame_id].extended = extended

    def _consecutive(self, frame_id, extended, t_us, data):
        pending = self._pending.get(frame_id)
        if pending is None:
            self.anomalies.append(Anomaly(frame_id, t_us, "consecutive frame with no first frame"))
            return
        sequence = data[0] & 0x0F
        if sequence != pending.next_sequence:
            self._abandon(
                frame_id,
                t_us,
                "sequence {0} where {1} was expected".format(sequence, pending.next_sequence),
            )
            return
        pending.next_sequence = (pending.next_sequence + 1) & 0x0F
        pending.frame_count += 1
        remaining = pending.length - len(pending.data)
        pending.data.extend(data[1 : 1 + min(remaining, len(data) - 1)])
        if len(pending.data) >= pending.length:
            del self._pending[frame_id]
            self.messages.append(
                Message(
                    frame_id,
                    extended,
                    pending.t_first_us,
                    t_us,
                    bytes(pending.data[: pending.length]),
                    pending.frame_count,
                )
            )

    def _flow_control(self, frame_id, t_us, data):
        status = data[0] & 0x0F
        block_size = data[1] if len(data) > 1 else 0
        st_min = data[2] if len(data) > 2 else 0
        self.flow_controls.append(FlowControl(frame_id, t_us, status, block_size, st_min))


def reassemble(frames, frame_ids=None):
    """Reassemble the frames whose IDs are in `frame_ids` (all of them when None).

    `frames` are `candump.Frame` objects, or anything with `frame_id`, `extended`,
    `t_us` and `data`. Returns the Reassembler after `finish()`.
    """
    reassembler = Reassembler()
    for frame in frames:
        if frame_ids is not None and frame.frame_id not in frame_ids:
            continue
        reassembler.feed(frame.frame_id, frame.extended, frame.t_us, frame.data)
    reassembler.finish()
    return reassembler
