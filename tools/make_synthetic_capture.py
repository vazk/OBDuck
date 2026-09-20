#!/usr/bin/env python3
"""Generate the synthetic CAN capture the replay fixture runs against.

Real STI captures do not exist yet, and `CLAUDE.md` forbids committing vehicle
logs, so the committed capture is generated here: deterministic, no randomness,
no recorded traffic, no identifiers of any kind. It exists so the decode pipeline
is exercised repeatably on the host before the car is ever touched.

    python3 tools/make_synthetic_capture.py

The seam for a real capture: the output is an ordinary `candump -l` file. Drop a
recorded one into the same `captures/` directory and replay it with
`tools/replay_capture.py`. No code changes.
"""

import argparse
import math
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from obduck_schema import candump, obd, replay

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_PROFILE = os.path.join(REPO_ROOT, "schema", "vehicle", "subaru-wrx-sti-2014")
DEFAULT_OUTPUT = os.path.join(DEFAULT_PROFILE, "captures", "synthetic_idle_v1.log")

# A fabricated epoch, so nothing in the file implies a date, a place or a drive.
START_US = 1700000000 * 1000000
INTERFACE = "can0"

# A frame the profile does not describe, so the fixture's "ignored" path is real.
UNKNOWN_FRAME_ID = 0x300


def engine_state(seconds):
    """A deterministic idle, one throttle blip, and a settle back to idle."""
    blip = math.exp(-((seconds - 4.0) ** 2) / 0.6)
    rpm = 820.0 + 4200.0 * blip
    throttle = 0.5 + 82.0 * blip
    speed = 0.0 + 26.0 * max(0.0, min(1.0, (seconds - 3.5) / 5.0))
    coolant = 62.0 + 1.6 * seconds
    intake = 28.0 + 0.4 * seconds
    manifold = 32.0 + 118.0 * blip
    volts = 14.1 - 0.35 * blip
    return {
        "rpm": round(rpm / 0.25) * 0.25,
        "throttle": round(throttle / 0.5) * 0.5,
        "speed": round(speed / 0.0625) * 0.0625,
        "coolant": float(int(coolant)),
        "intake": float(int(intake)),
        "manifold": float(int(manifold)),
        "volts": round(volts, 3),
        "mil": seconds >= 5.0,
    }


def build(profile, duration_s=8.0):
    engine = profile.dbc.message_named("ENGINE_DATA")
    vehicle = profile.dbc.message_named("VEHICLE_DATA")
    diagnostics = profile.diagnostics

    frames = []

    engine_period_us = 20000
    vehicle_period_us = 50000
    unknown_period_us = 500000
    total_us = int(duration_s * 1000000)

    for offset in range(0, total_us, engine_period_us):
        state = engine_state(offset / 1000000.0)
        data = engine.encode(
            {"EngineSpeed": state["rpm"], "ThrottlePosition": state["throttle"]}
        )
        frames.append(candump.Frame(START_US + offset, INTERFACE, engine.frame_id, False, data))

    for offset in range(0, total_us, vehicle_period_us):
        state = engine_state(offset / 1000000.0)
        data = vehicle.encode({"VehicleSpeed": state["speed"]})
        frames.append(candump.Frame(START_US + offset, INTERFACE, vehicle.frame_id, False, data))

    # The polled group: one PID per slot in the poll cycle, round robin, which is
    # what makes a polled signal up to a whole cycle older than the frame that
    # carried it.
    poll_order = [0x05, 0x0F, 0x0B, 0x42, 0x01]
    slot_us = diagnostics.poll_cycle_ms * 1000
    index = 0
    for offset in range(0, total_us, slot_us):
        pid = poll_order[index % len(poll_order)]
        index += 1
        state = engine_state(offset / 1000000.0)
        payload = _pid_payload(pid, state)
        data = obd.build_response(0x01, pid, payload)
        frames.append(
            candump.Frame(
                START_US + offset + 2000, INTERFACE, diagnostics.response_id, False, data
            )
        )

    for offset in range(0, total_us, unknown_period_us):
        frames.append(
            candump.Frame(
                START_US + offset, INTERFACE, UNKNOWN_FRAME_ID, False, bytes(range(8))
            )
        )

    frames.sort(key=lambda frame: (frame.t_us, frame.frame_id))
    return frames


def _pid_payload(pid, state):
    if pid == 0x05:
        return bytes([int(state["coolant"]) + 40])
    if pid == 0x0F:
        return bytes([int(state["intake"]) + 40])
    if pid == 0x0B:
        return bytes([int(state["manifold"])])
    if pid == 0x42:
        return int(round(state["volts"] * 1000)).to_bytes(2, "big")
    if pid == 0x01:
        # Monitor status. The MIL sets after the blip, so the one status bit in
        # the dictionary actually changes state during the capture.
        return bytes([0x81 if state["mil"] else 0x00, 0x07, 0xE5, 0x00])
    raise ValueError("no synthetic payload for PID 0x{0:02X}".format(pid))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--profile", default=DEFAULT_PROFILE)
    parser.add_argument("--output", default=DEFAULT_OUTPUT)
    parser.add_argument("--duration", type=float, default=8.0)
    arguments = parser.parse_args(argv)

    profile = replay.load_profile(arguments.profile)
    frames = build(profile, arguments.duration)
    os.makedirs(os.path.dirname(arguments.output), exist_ok=True)
    candump.dump(frames, arguments.output)
    print(
        "wrote {0}: {1} frames over {2:.1f} s (synthetic, no vehicle data)".format(
            os.path.relpath(arguments.output, REPO_ROOT), len(frames), arguments.duration
        )
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
