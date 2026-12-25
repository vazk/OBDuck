"""What a diagnostic tester on the bus is saying, read from a capture.

OBD-II mode 01, Subaru SSM over CAN and UDS all ride ISO-TP on the same CAN IDs,
0x7DF/0x7E0 to 0x7E8, so the CAN ID says nothing about which one a tester speaks.
The first payload byte after the ISO-TP PCI does. This module reassembles the
diagnostic IDs with `isotp`, names every request and response it recognises, pairs
them into exchanges, and reports a verdict per capture: SSM over CAN, OBD-II, UDS,
mixed, unrecognised, or no tester traffic at all.

It decodes identities the project may keep (the SSM ECU ID, the OBD CAL ID) and
redacts the one it must not (the VIN from mode 09 PID 02; CLAUDE.md). The service
tables come from the open implementations: RomRaider's SSM-over-CAN command set,
SAE J1979 for OBD, ISO 14229 for UDS.
"""

from . import isotp

FUNCTIONAL_REQUEST_ID = 0x7DF
PHYSICAL_REQUEST_FIRST = 0x7E0
PHYSICAL_REQUEST_LAST = 0x7E7
RESPONSE_FIRST = 0x7E8
RESPONSE_LAST = 0x7EF
RESPONSE_OFFSET = 8

DIAGNOSTIC_IDS = frozenset(
    [FUNCTIONAL_REQUEST_ID] + list(range(PHYSICAL_REQUEST_FIRST, RESPONSE_LAST + 1))
)

SSM = "SSM"
OBD = "OBD"
UDS = "UDS"
UNKNOWN = "UNKNOWN"
NEGATIVE = "NRC"

SSM_SERVICES = {
    0xAA: "ECU init",
    0xA8: "read addresses",
    0xA0: "read block",
    0xB8: "write address",
    0xB0: "write block",
}
SSM_WRITES = frozenset([0xB8, 0xB0])

OBD_SERVICES = {
    0x01: "current data",
    0x02: "freeze frame",
    0x03: "stored DTCs",
    0x04: "clear DTCs",
    0x06: "test results",
    0x07: "pending DTCs",
    0x09: "vehicle information",
    0x0A: "permanent DTCs",
}
OBD_WRITES = frozenset([0x04])

UDS_SERVICES = {
    0x10: "DiagnosticSessionControl",
    0x11: "ECUReset",
    0x14: "ClearDiagnosticInformation",
    0x19: "ReadDTCInformation",
    0x22: "ReadDataByIdentifier",
    0x23: "ReadMemoryByAddress",
    0x27: "SecurityAccess",
    0x28: "CommunicationControl",
    0x2C: "DynamicallyDefineDataIdentifier",
    0x2E: "WriteDataByIdentifier",
    0x31: "RoutineControl",
    0x34: "RequestDownload",
    0x36: "TransferData",
    0x37: "RequestTransferExit",
    0x3D: "WriteMemoryByAddress",
    0x3E: "TesterPresent",
    0x85: "ControlDTCSetting",
}
UDS_WRITES = frozenset([0x11, 0x14, 0x27, 0x28, 0x2E, 0x31, 0x34, 0x36, 0x37, 0x3D, 0x85])

NEGATIVE_RESPONSE = 0x7F
NRC_NAMES = {
    0x10: "generalReject",
    0x11: "serviceNotSupported",
    0x12: "subFunctionNotSupported",
    0x13: "incorrectMessageLengthOrInvalidFormat",
    0x21: "busyRepeatRequest",
    0x22: "conditionsNotCorrect",
    0x24: "requestSequenceError",
    0x31: "requestOutOfRange",
    0x33: "securityAccessDenied",
    0x35: "invalidKey",
    0x36: "exceededNumberOfAttempts",
    0x78: "requestCorrectlyReceivedResponsePending",
    0x7E: "subFunctionNotSupportedInActiveSession",
    0x7F: "serviceNotSupportedInActiveSession",
}

SSM_ADDRESS_SIZE = 3
# FreeSSM accepts an init response of 1 + 3 + 5 + {32, 48, 96} bytes.
SSM_INIT_LENGTHS = (41, 57, 105)

VERDICT_SILENT = "no tester traffic on the diagnostic IDs"
VERDICT_UNRECOGNISED = "unrecognised services on the diagnostic IDs"


def is_request_id(frame_id):
    return frame_id == FUNCTIONAL_REQUEST_ID or PHYSICAL_REQUEST_FIRST <= frame_id <= PHYSICAL_REQUEST_LAST


def is_response_id(frame_id):
    return RESPONSE_FIRST <= frame_id <= RESPONSE_LAST


class Classification:
    """What one ISO-TP payload is."""

    def __init__(self, protocol, service, name, detail="", fields=None, write=False, sensitive=False):
        self.protocol = protocol
        self.service = service
        self.name = name
        self.detail = detail
        self.fields = fields or {}
        self.write = write
        self.sensitive = sensitive

    def to_dict(self):
        return {
            "protocol": self.protocol,
            "service": self.service,
            "name": self.name,
            "detail": self.detail,
            "fields": self.fields,
            "write": self.write,
            "sensitive": self.sensitive,
        }

    def __str__(self):
        text = "{0} {1:02X} {2}".format(self.protocol, self.service, self.name)
        if self.detail:
            text += ": " + self.detail
        return text


def _hex(data):
    return data.hex().upper()


def _addresses(data):
    addresses = []
    for offset in range(0, len(data) - len(data) % SSM_ADDRESS_SIZE, SSM_ADDRESS_SIZE):
        addresses.append(int.from_bytes(data[offset : offset + SSM_ADDRESS_SIZE], "big"))
    return addresses


def _printable(data):
    return "".join(chr(byte) if 0x20 <= byte < 0x7F else "." for byte in data)


def classify_request(payload):
    if not payload:
        return Classification(UNKNOWN, 0, "empty payload")
    service = payload[0]
    body = payload[1:]
    if service in SSM_SERVICES:
        return _classify_ssm_request(service, body)
    if service in OBD_SERVICES:
        return _classify_obd_request(service, body)
    if service in UDS_SERVICES:
        return _classify_uds_request(service, body)
    return Classification(UNKNOWN, service, "unrecognised request", _hex(body))


def classify_response(payload):
    if not payload:
        return Classification(UNKNOWN, 0, "empty payload")
    service = payload[0]
    body = payload[1:]
    if service == NEGATIVE_RESPONSE:
        rejected = body[0] if body else 0
        code = body[1] if len(body) > 1 else 0
        return Classification(
            NEGATIVE,
            rejected,
            "negative response",
            "to {0:02X}, {1:02X} {2}".format(rejected, code, NRC_NAMES.get(code, "unknown")),
            {"rejected_service": rejected, "code": code},
        )
    request = service - 0x40
    if request in SSM_SERVICES:
        return _classify_ssm_response(request, body)
    if request in OBD_SERVICES:
        return _classify_obd_response(request, body)
    if request in UDS_SERVICES:
        return Classification(UDS, request, UDS_SERVICES[request] + " response", _hex(body))
    return Classification(UNKNOWN, service, "unrecognised response", _hex(body))


def _classify_ssm_request(service, body):
    name = SSM_SERVICES[service]
    if service == 0xA8:
        mode = body[0] if body else None
        addresses = _addresses(body[1:])
        detail = "mode {0}, {1} address(es): {2}".format(
            "none" if mode is None else "{0:02X}".format(mode),
            len(addresses),
            " ".join("{0:06X}".format(address) for address in addresses),
        )
        return Classification(SSM, service, name, detail, {"mode": mode, "addresses": addresses})
    if service == 0xA0 and len(body) >= 5:
        address = int.from_bytes(body[1:4], "big")
        count = body[4] + 1
        return Classification(
            SSM, service, name, "{0:06X} x{1}".format(address, count), {"address": address, "count": count}
        )
    if service == 0xB8 and len(body) >= 4:
        address = int.from_bytes(body[0:3], "big")
        return Classification(
            SSM,
            service,
            name,
            "{0:06X} <- {1}".format(address, _hex(body[3:])),
            {"address": address, "value": _hex(body[3:])},
            write=True,
        )
    if service == 0xB0 and len(body) >= 3:
        address = int.from_bytes(body[0:3], "big")
        return Classification(
            SSM,
            service,
            name,
            "{0:06X} <- {1} byte(s)".format(address, len(body) - 3),
            {"address": address, "count": len(body) - 3},
            write=True,
        )
    return Classification(SSM, service, name, _hex(body), write=service in SSM_WRITES)


def _classify_ssm_response(request, body):
    name = SSM_SERVICES[request] + " response"
    if request == 0xAA:
        fields = {"length": len(body) + 1}
        if len(body) >= 8:
            fields["sysid"] = _hex(body[0:3])
            fields["ecu_id"] = _hex(body[3:8])
            fields["flag_bytes"] = len(body) - 8
            detail = "SYSID {0}, ECU ID {1}, {2} flag bytes".format(
                fields["sysid"], fields["ecu_id"], fields["flag_bytes"]
            )
            if len(body) + 1 not in SSM_INIT_LENGTHS:
                detail += " (length {0} is not 41, 57 or 105)".format(len(body) + 1)
        else:
            detail = "short init, {0} bytes".format(len(body) + 1)
        return Classification(SSM, request, name, detail, fields)
    if request == 0xA8:
        return Classification(SSM, request, name, "{0} byte(s): {1}".format(len(body), _hex(body)), {"values": _hex(body)})
    return Classification(SSM, request, name, _hex(body), write=request in SSM_WRITES)


def _classify_obd_request(service, body):
    name = OBD_SERVICES[service]
    if service in (0x01, 0x02, 0x09):
        pids = list(body)
        kind = "PID" if service != 0x09 else "info type"
        detail = "{0}(s) {1}".format(kind, " ".join("{0:02X}".format(pid) for pid in pids))
        return Classification(OBD, service, name, detail, {"pids": pids})
    return Classification(OBD, service, name, _hex(body), write=service in OBD_WRITES)


def _classify_obd_response(request, body):
    name = OBD_SERVICES[request] + " response"
    if request == 0x01 and body:
        return Classification(
            OBD, request, name, "PID {0:02X} = {1}".format(body[0], _hex(body[1:])), {"pid": body[0], "data": _hex(body[1:])}
        )
    if request == 0x09 and body:
        info = body[0]
        if info == 0x02:
            return Classification(OBD, request, name, "VIN (redacted)", {"info": info}, sensitive=True)
        text = _printable(body[2:]) if len(body) > 2 else ""
        label = {0x04: "CAL ID", 0x06: "CVN", 0x0A: "ECU name"}.get(info, "info {0:02X}".format(info))
        return Classification(OBD, request, name, "{0} {1}".format(label, text or _hex(body[1:])), {"info": info, "text": text})
    if request in (0x03, 0x07, 0x0A) and body:
        return Classification(OBD, request, name, "{0} DTC(s)".format(body[0]), {"count": body[0]})
    return Classification(OBD, request, name, _hex(body), write=request in OBD_WRITES)


def _classify_uds_request(service, body):
    name = UDS_SERVICES[service]
    if service == 0x10 and body:
        return Classification(UDS, service, name, "session {0:02X}".format(body[0]), {"session": body[0]})
    if service == 0x22:
        identifiers = [int.from_bytes(body[offset : offset + 2], "big") for offset in range(0, len(body) - 1, 2)]
        return Classification(
            UDS, service, name, " ".join("{0:04X}".format(did) for did in identifiers), {"identifiers": identifiers}
        )
    if service == 0x23 and body:
        return Classification(
            UDS, service, name, "format {0:02X}, {1}".format(body[0], _hex(body[1:])), {"format": body[0]}
        )
    return Classification(UDS, service, name, _hex(body), write=service in UDS_WRITES)


class Exchange:
    """One request and the responses it drew."""

    def __init__(self, request, classification):
        self.request = request
        self.classification = classification
        self.responses = []

    def add_response(self, message, classification):
        self.responses.append((message, classification))

    @property
    def t_us(self):
        return self.request.t_first_us

    @property
    def first_response_latency_us(self):
        if not self.responses:
            return None
        return self.responses[0][0].t_first_us - self.request.t_last_us

    @property
    def answered(self):
        return bool(self.responses)


def pair_exchanges(messages):
    """Pair requests with responses by address and time order.

    A response on 0x7E8 answers the latest open request on 0x7E0 or on 0x7DF. A request
    stays open until the next request on its ID; one request may draw several responses
    (a functional request, or a 7F 78 "response pending" before the real answer).
    """
    exchanges = []
    unmatched_responses = []
    open_by_request_id = {}
    for message in sorted(messages, key=lambda item: item.t_first_us):
        if is_request_id(message.frame_id):
            exchange = Exchange(message, classify_request(message.payload))
            exchanges.append(exchange)
            open_by_request_id[message.frame_id] = exchange
        elif is_response_id(message.frame_id):
            classification = classify_response(message.payload)
            physical = open_by_request_id.get(message.frame_id - RESPONSE_OFFSET)
            functional = open_by_request_id.get(FUNCTIONAL_REQUEST_ID)
            candidates = [item for item in (physical, functional) if item is not None]
            if not candidates:
                unmatched_responses.append((message, classification))
                continue
            latest = max(candidates, key=lambda item: item.t_us)
            latest.add_response(message, classification)
    return exchanges, unmatched_responses


class IdStats:
    def __init__(self, frame_id, extended):
        self.frame_id = frame_id
        self.extended = extended
        self.count = 0
        self.t_first_us = None
        self.t_last_us = None
        self.lengths = set()

    def add(self, frame):
        self.count += 1
        if self.t_first_us is None:
            self.t_first_us = frame.t_us
        self.t_last_us = frame.t_us
        self.lengths.add(len(frame.data))

    def rate_hz(self):
        if self.count < 2 or self.t_last_us == self.t_first_us:
            return None
        return (self.count - 1) / ((self.t_last_us - self.t_first_us) / 1e6)


class PhaseReport:
    def __init__(self, name):
        self.name = name
        self.frame_count = 0
        self.t_first_us = None
        self.t_last_us = None
        self.ids = {}
        self.baseline_ids = None
        self.exchanges = []
        self.unmatched_responses = []
        self.anomalies = []
        self.flow_controls = []

    # -- derived -------------------------------------------------------------

    @property
    def duration_s(self):
        if self.t_first_us is None or self.t_last_us is None:
            return 0.0
        return (self.t_last_us - self.t_first_us) / 1e6

    @property
    def new_ids(self):
        if self.baseline_ids is None:
            return []
        return sorted(set(self.ids) - self.baseline_ids)

    @property
    def missing_ids(self):
        if self.baseline_ids is None:
            return []
        return sorted(self.baseline_ids - set(self.ids))

    @property
    def extended_ids(self):
        return sorted(frame_id for frame_id, stats in self.ids.items() if stats.extended)

    @property
    def protocols(self):
        return sorted(set(exchange.classification.protocol for exchange in self.exchanges))

    @property
    def writes(self):
        return [exchange for exchange in self.exchanges if exchange.classification.write]

    @property
    def unanswered(self):
        return [exchange for exchange in self.exchanges if not exchange.answered]

    @property
    def ecu_ids(self):
        found = []
        for exchange in self.exchanges:
            for _, classification in exchange.responses:
                ecu_id = classification.fields.get("ecu_id")
                if ecu_id and ecu_id not in found:
                    found.append(ecu_id)
        return found

    @property
    def address_sets(self):
        """Distinct SSM A8 address lists, in first-seen order."""
        found = []
        for exchange in self.exchanges:
            addresses = exchange.classification.fields.get("addresses")
            if addresses and addresses not in found:
                found.append(addresses)
        return found

    @property
    def sensitive(self):
        for exchange in self.exchanges:
            for _, classification in exchange.responses:
                if classification.sensitive:
                    return True
        return False

    def request_rate_hz(self):
        times = sorted(exchange.t_us for exchange in self.exchanges)
        if len(times) < 2 or times[-1] == times[0]:
            return None
        return (len(times) - 1) / ((times[-1] - times[0]) / 1e6)

    def longest_request_gap_s(self):
        times = sorted(exchange.t_us for exchange in self.exchanges)
        if len(times) < 2:
            return None
        return max(later - earlier for earlier, later in zip(times, times[1:])) / 1e6

    def latency_us(self):
        """(min, median, max) first-response latency over answered exchanges."""
        values = sorted(
            exchange.first_response_latency_us for exchange in self.exchanges if exchange.answered
        )
        if not values:
            return None
        return values[0], values[len(values) // 2], values[-1]

    def verdict(self):
        if not self.exchanges:
            return VERDICT_SILENT
        protocols = [protocol for protocol in self.protocols if protocol != NEGATIVE]
        if protocols == [UNKNOWN]:
            return VERDICT_UNRECOGNISED
        protocols = [protocol for protocol in protocols if protocol != UNKNOWN]
        names = {SSM: "SSM over CAN", OBD: "OBD-II", UDS: "UDS"}
        if len(protocols) == 1:
            return names[protocols[0]]
        return "mixed: " + ", ".join(names[protocol] for protocol in protocols)

    def service_counts(self):
        counts = {}
        for exchange in self.exchanges:
            key = str(exchange.classification).split(":")[0]
            counts[key] = counts.get(key, 0) + 1
        return counts

    def to_dict(self):
        return {
            "name": self.name,
            "frames": self.frame_count,
            "duration_s": round(self.duration_s, 3),
            "verdict": self.verdict(),
            "ids": {
                "{0:03X}".format(frame_id): {
                    "count": stats.count,
                    "rate_hz": None if stats.rate_hz() is None else round(stats.rate_hz(), 1),
                    "lengths": sorted(stats.lengths),
                    "extended": stats.extended,
                }
                for frame_id, stats in sorted(self.ids.items())
            },
            "new_ids": ["{0:03X}".format(frame_id) for frame_id in self.new_ids],
            "missing_ids": ["{0:03X}".format(frame_id) for frame_id in self.missing_ids],
            "requests": len(self.exchanges),
            "unanswered": len(self.unanswered),
            "writes": len(self.writes),
            "request_rate_hz": None if self.request_rate_hz() is None else round(self.request_rate_hz(), 2),
            "longest_request_gap_s": None if self.longest_request_gap_s() is None else round(self.longest_request_gap_s(), 3),
            "latency_us": self.latency_us(),
            "service_counts": self.service_counts(),
            "ecu_ids": self.ecu_ids,
            "address_sets": [["{0:06X}".format(address) for address in addresses] for addresses in self.address_sets],
            "flow_controls": [
                {"id": "{0:03X}".format(item.frame_id), "status": item.status_name, "bs": item.block_size, "st_min": item.st_min}
                for item in self.flow_controls
            ],
            "anomalies": [
                {"id": "{0:03X}".format(item.frame_id), "t_us": item.t_us, "reason": item.reason} for item in self.anomalies
            ],
            "sensitive": self.sensitive,
            "exchanges": [
                {
                    "t_us": exchange.t_us,
                    "id": "{0:03X}".format(exchange.request.frame_id),
                    "request": exchange.classification.to_dict(),
                    "responses": [
                        {"id": "{0:03X}".format(message.frame_id), "t_us": message.t_first_us, **classification.to_dict()}
                        for message, classification in exchange.responses
                    ],
                }
                for exchange in self.exchanges
            ],
        }


def analyze(frames, name="capture", baseline_ids=None):
    """Build a PhaseReport from `candump.Frame`s."""
    report = PhaseReport(name)
    report.baseline_ids = None if baseline_ids is None else frozenset(baseline_ids)
    for frame in frames:
        report.frame_count += 1
        if report.t_first_us is None:
            report.t_first_us = frame.t_us
        report.t_last_us = frame.t_us
        stats = report.ids.get(frame.frame_id)
        if stats is None:
            stats = report.ids[frame.frame_id] = IdStats(frame.frame_id, frame.extended)
        stats.add(frame)
    reassembler = isotp.reassemble(frames, DIAGNOSTIC_IDS)
    report.exchanges, report.unmatched_responses = pair_exchanges(reassembler.messages)
    report.anomalies = reassembler.anomalies
    report.flow_controls = reassembler.flow_controls
    return report


def format_report(report, show_exchanges=True, max_exchanges=40):
    lines = []
    lines.append("== {0}: {1} frames in {2:.1f} s ==".format(report.name, report.frame_count, report.duration_s))
    lines.append("verdict: {0}".format(report.verdict()))
    if report.extended_ids:
        lines.append(
            "29-bit IDs present: " + " ".join("{0:08X}".format(frame_id) for frame_id in report.extended_ids)
        )
    if report.baseline_ids is not None:
        lines.append(
            "new IDs vs baseline: {0}".format(
                " ".join("{0:03X}".format(frame_id) for frame_id in report.new_ids) or "none"
            )
        )
        if report.missing_ids:
            lines.append(
                "IDs in baseline but absent here: "
                + " ".join("{0:03X}".format(frame_id) for frame_id in report.missing_ids)
            )
    diagnostic = [frame_id for frame_id in sorted(report.ids) if frame_id in DIAGNOSTIC_IDS]
    for frame_id in diagnostic:
        stats = report.ids[frame_id]
        rate = stats.rate_hz()
        lines.append(
            "  {0:03X}: {1} frames{2}".format(
                frame_id, stats.count, "" if rate is None else ", {0:.1f}/s".format(rate)
            )
        )
    if report.exchanges:
        lines.append("requests: {0}, unanswered: {1}, writes: {2}".format(
            len(report.exchanges), len(report.unanswered), len(report.writes)
        ))
        rate = report.request_rate_hz()
        gap = report.longest_request_gap_s()
        if rate is not None:
            lines.append("request rate: {0:.2f}/s, longest gap {1:.3f} s".format(rate, gap))
        latency = report.latency_us()
        if latency is not None:
            lines.append(
                "first-response latency: min {0} us, median {1} us, max {2} us".format(*latency)
            )
        for key, count in sorted(report.service_counts().items()):
            lines.append("  {0} x{1}".format(key, count))
        if report.ecu_ids:
            lines.append("SSM ECU ID(s): " + " ".join(report.ecu_ids))
        for index, addresses in enumerate(report.address_sets):
            lines.append(
                "A8 address set {0}: {1} address(es): {2}".format(
                    index + 1, len(addresses), " ".join("{0:06X}".format(address) for address in addresses)
                )
            )
        if report.flow_controls:
            summary = {}
            for item in report.flow_controls:
                key = (item.frame_id, item.status_name, item.block_size, item.st_min)
                summary[key] = summary.get(key, 0) + 1
            for (frame_id, status, block_size, st_min), count in sorted(summary.items()):
                lines.append(
                    "flow control from {0:03X}: {1} BS={2} STmin={3} x{4}".format(
                        frame_id, status, block_size, st_min, count
                    )
                )
        if report.sensitive:
            lines.append("contains a VIN response: keep this file out of the repository")
    if report.unmatched_responses:
        lines.append("responses with no open request: {0}".format(len(report.unmatched_responses)))
    if report.anomalies:
        lines.append("ISO-TP anomalies: {0}".format(len(report.anomalies)))
        for item in report.anomalies[:10]:
            lines.append("  {0:03X} at {1} us: {2}".format(item.frame_id, item.t_us, item.reason))
    if show_exchanges and report.exchanges:
        lines.append("exchanges:")
        shown = report.exchanges[:max_exchanges]
        for exchange in shown:
            lines.append(
                "  {0:>12} us {1:03X} -> {2}".format(
                    exchange.t_us - (report.t_first_us or 0), exchange.request.frame_id, exchange.classification
                )
            )
            for message, classification in exchange.responses:
                lines.append(
                    "  {0:>12} us {1:03X} <- {2}".format(
                        message.t_first_us - (report.t_first_us or 0), message.frame_id, classification
                    )
                )
        if len(report.exchanges) > len(shown):
            lines.append("  ... {0} more".format(len(report.exchanges) - len(shown)))
    return "\n".join(lines)
