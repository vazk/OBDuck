#!/usr/bin/env python3
"""Play a recorded CAN capture through the decode pipeline to engineering units.

    python3 tools/replay_capture.py
    python3 tools/replay_capture.py --capture path/to/real_capture.log --json

This is the host-side replay fixture MVP-PLAN.md step 2 asks for. The car is not
a test harness: a capture replayed on the laptop is what makes the decode
pipeline repeatable.

The seam for a real capture is the `--capture` argument and nothing else. The
committed capture is synthetic and contains no vehicle data; a real `candump -l`
file from the STI replaces it with no code change, and the same command prints
the same shape of output.

Output mirrors the RT frame's structure - a topic timestamp plus one acquisition
group per sampling event, each with its own age - without choosing an encoding.
The RT encoding is step 4's decision and this fixture must not pre-empt it.
"""

import argparse
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from obduck_schema import canonical, model, replay

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_SIGNALS = os.path.join(REPO_ROOT, "schema", "signals.yaml")
DEFAULT_PROFILE_ROOT = os.path.join(REPO_ROOT, "schema", "vehicle")
DEFAULT_CAPTURE = os.path.join(
    DEFAULT_PROFILE_ROOT, "subaru-wrx-sti-2014", "captures", "synthetic_idle_v1.log"
)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--signals", default=DEFAULT_SIGNALS)
    parser.add_argument("--profile", default=None)
    parser.add_argument("--capture", default=DEFAULT_CAPTURE)
    parser.add_argument("--publish-hz", type=float, default=20.0)
    parser.add_argument("--limit", type=int, default=6, help="samples to print")
    parser.add_argument("--json", action="store_true")
    arguments = parser.parse_args(argv)

    try:
        dictionary = model.load_dictionary(arguments.signals)
        profile_directory = arguments.profile or os.path.join(
            DEFAULT_PROFILE_ROOT, dictionary.vehicle_profile
        )
        profile = replay.load_profile(profile_directory)
        frames = replay.load_capture(arguments.capture)
        samples, stats = replay.decode_capture(
            profile, dictionary, frames, publish_hz=arguments.publish_hz
        )
    except Exception as error:  # noqa: BLE001 - the CLI reports, it does not guess
        print("replay_capture: {0}".format(error), file=sys.stderr)
        return 2

    _canonical_bytes, sha256_hex = canonical.identity(dictionary)

    if arguments.json:
        json.dump(_as_document(dictionary, profile, sha256_hex, samples, stats), sys.stdout, indent=2)
        sys.stdout.write("\n")
        return 0

    _print_report(arguments, dictionary, profile, sha256_hex, frames, samples, stats)
    return 0


def _as_document(dictionary, profile, sha256_hex, samples, stats):
    slot_names = {signal.slot: signal.name for signal in dictionary.active_signals}
    return {
        "dictionary_sha256_hex": sha256_hex,
        "provisional": dictionary.provisional or profile.provisional,
        "vehicle_profile": profile.profile_id,
        "frames": {
            "total": stats.frames_total,
            "decoded": stats.frames_decoded,
            "ignored": stats.frames_ignored,
            "errors": stats.errors,
        },
        "samples": [
            {
                "t_us": sample.t_us,
                "groups": [
                    {
                        "name": group.name,
                        "age_ms": group.age_ms,
                        "stale_slots": group.stale_slots,
                        "values": {
                            slot_names[slot]: value for slot, value in sorted(group.values.items())
                        },
                    }
                    for group in sample.groups
                ],
            }
            for sample in samples
        ],
    }


def _print_report(arguments, dictionary, profile, sha256_hex, frames, samples, stats):
    slot_names = {signal.slot: signal for signal in dictionary.active_signals}
    if dictionary.provisional or profile.provisional:
        print("=" * 72)
        print("PROVISIONAL PROFILE AND DICTIONARY. These are placeholder values.")
        print("No 2014 STI has been captured. Nothing below describes a real car.")
        print("=" * 72)
    print("capture      {0}".format(os.path.relpath(arguments.capture, REPO_ROOT)))
    print("profile      {0}".format(profile.profile_id))
    print("dictionary   {0} revision {1}".format(dictionary.name, dictionary.revision))
    print("sha256       {0}".format(sha256_hex))
    print(
        "frames       {0} total, {1} decoded, {2} ignored, {3} error(s)".format(
            stats.frames_total, stats.frames_decoded, stats.frames_ignored, len(stats.errors)
        )
    )
    print("samples      {0} at {1} Hz".format(len(samples), arguments.publish_hz))
    print("")

    shown = samples[:: max(1, len(samples) // max(1, arguments.limit))][: arguments.limit]
    for sample in shown:
        print("t = {0:.3f} s".format((sample.t_us - samples[0].t_us) / 1000000.0))
        for group in sample.groups:
            age = "stale" if group.age_ms == replay.AGE_UNKNOWN else "{0} ms".format(group.age_ms)
            print("    {0:<20} age {1}".format(group.name, age))
            for slot, value in sorted(group.values.items()):
                signal = slot_names[slot]
                flag = "  STALE" if slot in group.stale_slots else ""
                print(
                    "        slot {0:<2} {1:<16} {2:>10.3f} {3}{4}".format(
                        slot, signal.name, value, signal.unit, flag
                    )
                )
        print("")
    for error in stats.errors[:10]:
        print("decode error: {0}".format(error))


if __name__ == "__main__":
    sys.exit(main())
