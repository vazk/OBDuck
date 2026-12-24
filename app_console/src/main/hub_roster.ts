// Which Gauges the configuration the Hub was last provisioned with admits, from what the project
// records about that provisioning.
//
// The wizard shows a provisioned Gauge as "Waiting for vehicle unit" until the Hub can admit it.
// Whether the Hub's *next* bundle lists a Gauge (`in_hub_roster`) is the wrong question: a Hub
// that needs provisioning for another Gauge's sake still admits every Gauge it already lists. The
// project does not keep the Hub's last roster, only two facts about it: the revision the Hub was
// provisioned at, and `roster_fingerprint`, a hash of the entries it carried. So:
//
//   - A Gauge whose own bundle changed after the Hub's provisioning is not admitted as it is now.
//     A replace gives it a new ID, an add makes it new, and a remove rotates the broadcast key and
//     moves every device's `required_revision`, so the Hub's old configuration admits none of them
//     until it is provisioned again.
//   - Of the Gauges left, the Hub's roster lists those whose entries hash to its fingerprint. A
//     Gauge whose MAC the project learned after the Hub's provisioning, at the same revision, is
//     among them but was not listed. The fingerprint tells the two apart: the subset of them,
//     in roster order, whose entries hash to it is the roster.
//   - When no subset does, the Hub's roster also lists an entry no record holds any more (a
//     replaced Gauge's outgoing unit), and what else it lists cannot be recovered from the hash.
//     The Gauges left are then taken as listed, which is right unless a Gauge's MAC was also
//     learned after that provisioning.
//
// The fingerprint's formula is the project store's. It is not exported for a subset, so this
// module repeats it and checks the copy against the store's own fingerprint of its whole roster.
// If the two ever disagree, the copy is not used and the Gauges left are taken as listed.

import { createHash } from "node:crypto";

import type { DeviceRecord, ProjectStore } from "../provisioning/project_store";

/** A Hub's roster holds at most eight Gauges, so at most 2^8 subsets are tried. */
const MAX_ROSTER = 8;

/** `ProjectStore.roster_fingerprint()`'s formula, over any list of Gauges. */
export const roster_fingerprint_of = (gauges: readonly DeviceRecord[]): string => {
    const entries = gauges.map((gauge) => [gauge.device_id_hex, gauge.factory_mac_hex, gauge.logical_address]);
    return createHash("sha256").update(JSON.stringify(entries)).digest("hex");
};

/** Every non-empty subset of `items`, in their order, the largest first. */
const subsets_largest_first = <T>(items: readonly T[]): T[][] => {
    const masks: number[] = [];
    for (let mask = (1 << items.length) - 1; mask > 0; mask -= 1) {
        masks.push(mask);
    }
    const size = (mask: number): number => items.filter((_, index) => (mask & (1 << index)) !== 0).length;
    masks.sort((left, right) => size(right) - size(left));
    return masks.map((mask) => items.filter((_, index) => (mask & (1 << index)) !== 0));
};

/** The device IDs of the Gauges the Hub's last-provisioned configuration admits. */
export const provisioned_hub_roster = (store: ProjectStore): Set<string> => {
    const hub = store.document.devices.find((device) => device.role === "hub");
    const hub_revision = hub?.provisioned_revision ?? null;
    if (hub === undefined || hub_revision === null || hub.roster_fingerprint === null) {
        return new Set();
    }
    const unchanged = store.hub_roster().filter((gauge) => gauge.required_revision <= hub_revision);
    const ids = (gauges: readonly DeviceRecord[]): Set<string> => new Set(gauges.map((gauge) => gauge.device_id_hex));
    if (unchanged.length === 0 || unchanged.length > MAX_ROSTER ||
        roster_fingerprint_of(store.hub_roster()) !== store.roster_fingerprint()) {
        return ids(unchanged);
    }
    const listed = subsets_largest_first(unchanged).find((subset) => roster_fingerprint_of(subset) === hub.roster_fingerprint);
    return ids(listed ?? unchanged);
};
