"""Host-side CAN replay: a recorded capture through the decode pipeline.

    capture (candump -l)
        -> VehicleProfile  (DBC passive frames + diagnostic companion PIDs)
        -> SignalDictionary (slots, units, acquisition groups, max_age_ms)
        -> engineering units, grouped by acquisition group, each with its own age

The shape mirrors the RT frame in `docs/14-wire-format.md` — a topic timestamp
plus one acquisition group per sampling event, each carrying its own `age_ms` —
without committing to an encoding. The RT encoding is step 4's decision, and this
fixture must not pre-empt it.

Freshness is per group, never per frame (invariant 2). A group's age is taken
from its **oldest** member, so a group is never reported fresher than its worst
signal.
"""

import os

from . import candump, dbc, model, obd

AGE_UNKNOWN = model.MAX_AGE_MS_SENTINEL


class ProfileError(Exception):
    pass


class VehicleProfile:
    """A DBC plus its diagnostic companion, loaded from one directory."""

    def __init__(self, directory):
        self.directory = directory
        self.profile_id = os.path.basename(os.path.normpath(directory))
        self.dbc = None
        self.diagnostics = None
        self.provenance = {}
        self.provisional = True

    @property
    def captures_directory(self):
        return os.path.join(self.directory, "captures")


def load_profile(directory):
    if not os.path.isdir(directory):
        raise ProfileError("vehicle profile directory {0} does not exist".format(directory))
    profile = VehicleProfile(directory)

    dbc_files = sorted(name for name in os.listdir(directory) if name.endswith(".dbc"))
    if len(dbc_files) != 1:
        raise ProfileError(
            "{0}: expected exactly one .dbc, found {1}".format(directory, len(dbc_files))
        )
    profile.dbc = dbc.load(os.path.join(directory, dbc_files[0]))

    diagnostics_path = os.path.join(directory, "diagnostics.yaml")
    if not os.path.exists(diagnostics_path):
        raise ProfileError("{0}: diagnostics.yaml is missing".format(directory))
    profile.diagnostics = obd.load(diagnostics_path)

    provenance_path = os.path.join(directory, "provenance.yaml")
    if not os.path.exists(provenance_path):
        raise ProfileError("{0}: provenance.yaml is missing".format(directory))
    raw = model.load_raw(provenance_path)
    model.require_keys(
        raw,
        required=["format", "profile_id", "provisional", "measured", "unmeasured"],
        optional=["vehicle", "captures", "replaced_by", "note"],
        where=provenance_path,
    )
    profile.provisional = raw["provisional"].as_bool()
    profile.provenance = raw
    if raw["profile_id"].as_text() != profile.profile_id:
        raw["profile_id"].fail(
            "profile_id does not match the directory name '{0}'".format(profile.profile_id)
        )
    if profile.diagnostics.provisional != profile.provisional:
        raise ProfileError(
            "{0}: diagnostics.yaml and provenance.yaml disagree about whether this profile "
            "is provisional".format(directory)
        )
    return profile


class Acquisition:
    """The most recent decoded value for one dictionary source."""

    def __init__(self):
        self.value = None
        self.t_us = None


class GroupSample:
    def __init__(self, name, age_ms, values, stale_slots):
        self.name = name
        self.age_ms = age_ms
        self.values = values
        self.stale_slots = stale_slots


class TopicSample:
    def __init__(self, t_us, groups):
        self.t_us = t_us
        self.groups = groups


class DecodeStats:
    def __init__(self):
        self.frames_total = 0
        self.frames_decoded = 0
        self.frames_ignored = 0
        self.errors = []


def resolve_sources(profile, dictionary):
    """Bind every active slot to something the profile can actually produce.

    Fails closed: a dictionary naming a signal the profile cannot deliver is a
    contract the Hub cannot honour, and finding that out on the host is the point
    of the fixture.
    """
    bindings = {}
    problems = []
    for signal in dictionary.active_signals:
        source = signal.source
        if source.kind == "dbc_signal":
            message = profile.dbc.message_named(source.message)
            if message is None:
                problems.append(
                    "slot {0} ({1}): DBC has no message '{2}'".format(
                        signal.slot, signal.name, source.message
                    )
                )
                continue
            if message.signal_named(source.signal) is None:
                problems.append(
                    "slot {0} ({1}): DBC message '{2}' has no signal '{3}'".format(
                        signal.slot, signal.name, source.message, source.signal
                    )
                )
                continue
        else:
            definition = profile.diagnostics.pid_for(source.mode, source.pid)
            if definition is None:
                problems.append(
                    "slot {0} ({1}): diagnostic companion does not declare mode 0x{2:02X} "
                    "PID 0x{3:02X}".format(signal.slot, signal.name, source.mode, source.pid)
                )
                continue
            if source.bit is not None:
                if definition.transform != "bit":
                    problems.append(
                        "slot {0} ({1}): source names bit {2} but PID 0x{3:02X} is a "
                        "{4} transform".format(
                            signal.slot, signal.name, source.bit, source.pid, definition.transform
                        )
                    )
                    continue
                if definition.fields["bit_index"] != source.bit:
                    problems.append(
                        "slot {0} ({1}): source names bit {2}, PID 0x{3:02X} decodes bit "
                        "{4}".format(
                            signal.slot,
                            signal.name,
                            source.bit,
                            source.pid,
                            definition.fields["bit_index"],
                        )
                    )
                    continue
            elif definition.transform == "bit":
                problems.append(
                    "slot {0} ({1}): PID 0x{2:02X} is a bit transform, so the source must name "
                    "its bit".format(signal.slot, signal.name, source.pid)
                )
                continue
        bindings[signal.slot] = source.canonical()
    if problems:
        raise ProfileError(
            "the dictionary references signals the vehicle profile cannot supply:\n  "
            + "\n  ".join(problems)
        )
    return bindings


MAX_SAMPLES = 200000


def decode_capture(profile, dictionary, frames, publish_hz=20.0, stats=None):
    """Replay `frames`, yielding one `TopicSample` per publish interval."""
    stats = stats if stats is not None else DecodeStats()
    resolve_sources(profile, dictionary)

    latest = {}
    for signal in dictionary.active_signals:
        latest[signal.source.canonical()] = Acquisition()

    interval_us = int(round(1000000.0 / float(publish_hz)))
    if interval_us <= 0:
        raise ProfileError("publish_hz must be greater than zero")

    start_us = frames[0].t_us
    next_publish_us = start_us + interval_us
    samples = []

    for frame in frames:
        while frame.t_us >= next_publish_us:
            samples.append(_sample(dictionary, latest, next_publish_us))
            next_publish_us += interval_us
            if len(samples) > MAX_SAMPLES:
                raise ProfileError(
                    "capture would produce more than {0} publish samples at {1} Hz".format(
                        MAX_SAMPLES, publish_hz
                    )
                )
        _ingest(profile, dictionary, latest, frame, stats)

    samples.append(_sample(dictionary, latest, frames[-1].t_us))
    return samples, stats


def _ingest(profile, dictionary, latest, frame, stats):
    stats.frames_total += 1
    message = profile.dbc.message_for_id(frame.frame_id)
    if message is not None:
        try:
            decoded = message.decode(frame.data)
        except dbc.DbcError as error:
            stats.errors.append(str(error))
            return
        touched = False
        for signal_name, value in decoded.items():
            key = "dbc_signal:{0}.{1}".format(message.name, signal_name)
            record = latest.get(key)
            if record is None:
                continue
            record.value = value
            record.t_us = frame.t_us
            touched = True
        stats.frames_decoded += 1 if touched else 0
        stats.frames_ignored += 0 if touched else 1
        return

    if frame.frame_id == profile.diagnostics.response_id:
        try:
            result = obd.decode_response(profile.diagnostics, frame.data)
        except obd.ObdError as error:
            stats.errors.append(str(error))
            return
        if result is None:
            stats.frames_ignored += 1
            return
        mode, pid, value = result
        touched = False
        for signal in dictionary.active_signals:
            source = signal.source
            if source.kind != "obd_pid" or source.mode != mode or source.pid != pid:
                continue
            record = latest[source.canonical()]
            record.value = value
            record.t_us = frame.t_us
            touched = True
        stats.frames_decoded += 1 if touched else 0
        stats.frames_ignored += 0 if touched else 1
        return

    stats.frames_ignored += 1


def _sample(dictionary, latest, now_us):
    groups = []
    for group in dictionary.groups:
        members = [
            signal for signal in dictionary.active_signals if signal.group == group.name
        ]
        if not members:
            continue
        values = {}
        oldest_us = None
        for signal in members:
            record = latest[signal.source.canonical()]
            if record.t_us is None:
                continue
            values[signal.slot] = record.value
            if oldest_us is None or record.t_us < oldest_us:
                oldest_us = record.t_us
        if oldest_us is None or len(values) != len(members):
            age_ms = AGE_UNKNOWN
        else:
            age_ms = min(AGE_UNKNOWN, max(0, (now_us - oldest_us + 500) // 1000))
        stale = [
            signal.slot
            for signal in members
            if age_ms == AGE_UNKNOWN or age_ms > signal.max_age_ms
        ]
        groups.append(GroupSample(group.name, age_ms, values, stale))
    return TopicSample(now_us, groups)


def load_capture(path):
    return candump.load(path)
