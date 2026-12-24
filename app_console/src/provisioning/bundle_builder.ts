// Builds the per-device provisioning bundle the firmware will accept (D-068).
//
// The firmware is the authority on what a bundle may contain: lib_firmware/components/
// provisioning validates every commit, and it will refuse anything this module gets wrong.
// This module's job is to never hand it something to refuse. So it refuses first, on the same
// rules, before a byte is sent - a bad key is a Console defect to report at the desk, not a
// failed commit to diagnose over USB.
//
// The proof that the two agree is schema/testvectors/provisioning_bundle_v1.json. Its bytes
// come from protoc, not from either endpoint. The firmware validates every case; this module
// must rebuild every accepted case's bytes exactly from its fields. So whatever this builds,
// the device accepts.
//
// Least privilege is by construction here too. A Gauge's bundle is built from one Gauge's
// record and the Hub's identity; there is no argument through which a roster could reach it.
// A receive-only Bridge's bundle (D-069) is built from its stable ID alone: no Hub ID, no pair
// root and no roster can reach it, because it has no pairwise relationship with anything.
//
// D-084's address rules, the same at the desk as at commit: a Gauge's bundle carries its own
// `logical_address`, 0x20 to 0x3F; a Hub's bundle carries 0 and every roster entry carries one
// in 0x20 to 0x3F, unique within the roster; a Bridge's bundle carries 0. No two roster entries
// share a factory MAC (D-086 (7), `MAC_CONFLICT`).

import { createHash } from "node:crypto";

import { DeviceRole } from "../protocol/generated/control";
import { ProvisioningBundle } from "../protocol/generated/provisioning";
import type { RosterEntry } from "../protocol/generated/provisioning";
import type { BundleManifest } from "../protocol/messages";

export const BUNDLE_FORMAT_VERSION = 1;
export const STABLE_ID_BYTES = 16;
export const KEY_BYTES = 32;
export const MAC_BYTES = 6;
export const ESPNOW_CHANNEL_MIN = 1;
export const ESPNOW_CHANNEL_MAX = 11;
export const MAX_ROSTER_ENTRIES = 8;
export const MAX_HARDWARE_CHARS = 32;
export const MAX_DICTIONARY_BYTES = 8192;
/** D-084: a Gauge's logical address, assigned by the Console. The Hub keeps 0x01 and carries none. */
export const GAUGE_ADDRESS_MIN = 0x20;
export const GAUGE_ADDRESS_MAX = 0x3f;

/** What every device in one project shares. */
export interface ProjectMaterial {
    project_id: Uint8Array;
    project_revision: number;
    espnow_channel: number;
    broadcast_key: Uint8Array;
    /** The canonical obduck/sigdict-canonical/v1 text, byte for byte. */
    signal_dictionary: Uint8Array;
    hub_device_id: Uint8Array;
}

/** One Gauge as the project records it. */
export interface GaugeRecord {
    device_id: Uint8Array;
    factory_mac: Uint8Array;
    /** Shared with the Hub only. */
    pair_root: Uint8Array;
    /** 0x20 to 0x3F, unique among the project's Gauges (D-084). */
    logical_address: number;
}

/** A receive-only Bridge as the project records it (D-069). It holds no pair root. */
export interface BridgeRecord {
    device_id: Uint8Array;
}

const all_zero = (bytes: Uint8Array): boolean => bytes.every((byte) => byte === 0);

const require_id = (bytes: Uint8Array, what: string): void => {
    if (bytes.length !== STABLE_ID_BYTES || all_zero(bytes)) {
        throw new RangeError(`${what} must be ${String(STABLE_ID_BYTES)} bytes and not all zero`);
    }
};

const require_key = (bytes: Uint8Array, what: string): void => {
    if (bytes.length !== KEY_BYTES || all_zero(bytes)) {
        throw new RangeError(`${what} must be ${String(KEY_BYTES)} bytes and not all zero`);
    }
};

const require_unicast_mac = (bytes: Uint8Array, what: string): void => {
    // The low bit of the first octet marks a group address, broadcast included.
    const first = bytes[0] ?? 0;
    if (bytes.length !== MAC_BYTES || all_zero(bytes) || (first & 0x01) !== 0) {
        throw new RangeError(`${what} must be a six-byte unicast MAC`);
    }
};

const require_gauge_address = (address: number, what: string): void => {
    if (!Number.isInteger(address) || address < GAUGE_ADDRESS_MIN || address > GAUGE_ADDRESS_MAX) {
        throw new RangeError(
            `${what} must be 0x${GAUGE_ADDRESS_MIN.toString(16)} to 0x${GAUGE_ADDRESS_MAX.toString(16)}: ADDRESS_INVALID`
        );
    }
};

const same = (left: Uint8Array, right: Uint8Array): boolean =>
    left.length === right.length && left.every((byte, index) => byte === right[index]);

const require_project = (project: ProjectMaterial, hardware: string): void => {
    require_id(project.project_id, "project_id");
    require_id(project.hub_device_id, "hub_device_id");
    require_key(project.broadcast_key, "broadcast_key");
    if (
        !Number.isInteger(project.espnow_channel) ||
        project.espnow_channel < ESPNOW_CHANNEL_MIN ||
        project.espnow_channel > ESPNOW_CHANNEL_MAX
    ) {
        throw new RangeError(
            `espnow_channel must be ${String(ESPNOW_CHANNEL_MIN)} to ${String(ESPNOW_CHANNEL_MAX)}`
        );
    }
    if (!Number.isInteger(project.project_revision) || project.project_revision < 0 ||
        project.project_revision > 0xffffffff) {
        throw new RangeError("project_revision must be a uint32");
    }
    if (project.signal_dictionary.length === 0 ||
        project.signal_dictionary.length > MAX_DICTIONARY_BYTES) {
        throw new RangeError(
            `signal_dictionary must be 1 to ${String(MAX_DICTIONARY_BYTES)} bytes`
        );
    }
    // The firmware compares this against its own string, and nanopb's field holds 32
    // characters. Plain ASCII keeps "characters" and "bytes" the same number.
    if (hardware.length === 0 || hardware.length > MAX_HARDWARE_CHARS || !/^[\x20-\x7e]+$/u.test(hardware)) {
        throw new RangeError(`hardware must be 1 to ${String(MAX_HARDWARE_CHARS)} printable ASCII characters`);
    }
};

// The own-address field is a Gauge's alone: a Hub's and a Bridge's bundle carry 0, which
// protobuf does not encode, and neither builder takes an address through which another could
// reach it.
const common = (
    project: ProjectMaterial,
    device_id: Uint8Array,
    role: DeviceRole,
    hardware: string,
    logical_address: number
) => ({
    format_version: BUNDLE_FORMAT_VERSION,
    project_id: project.project_id,
    project_revision: project.project_revision,
    device_id,
    role,
    hardware,
    espnow_channel: project.espnow_channel,
    broadcast_key: project.broadcast_key,
    signal_dictionary: project.signal_dictionary,
    logical_address
});

/** A Gauge's bundle: its identity, the Hub's stable ID, and the one pair root it shares with the Hub. */
export const build_gauge_bundle = (
    project: ProjectMaterial,
    gauge: GaugeRecord,
    hardware: string
): Uint8Array => {
    require_project(project, hardware);
    require_id(gauge.device_id, "gauge device_id");
    require_key(gauge.pair_root, "gauge pair_root");
    // The MAC is not written into a Gauge's own bundle, but a record with a bad one is a
    // record the Hub's bundle would refuse, so it is refused here as well.
    require_unicast_mac(gauge.factory_mac, "gauge factory_mac");
    require_gauge_address(gauge.logical_address, "gauge logical_address");
    if (same(gauge.device_id, project.hub_device_id)) {
        throw new RangeError("a Gauge cannot be its own Hub");
    }
    return ProvisioningBundle.encode({
        ...common(project, gauge.device_id, DeviceRole.DEVICE_ROLE_GAUGE, hardware, gauge.logical_address),
        hub_device_id: project.hub_device_id,
        hub_pair_root: gauge.pair_root,
        roster: []
    }).finish();
};

/** A Hub's bundle: its roster of Gauges, each with its own MAC and pair root. */
export const build_hub_bundle = (
    project: ProjectMaterial,
    roster: readonly GaugeRecord[],
    hardware: string
): Uint8Array => {
    require_project(project, hardware);
    if (roster.length === 0 || roster.length > MAX_ROSTER_ENTRIES) {
        throw new RangeError(`a Hub's roster must hold 1 to ${String(MAX_ROSTER_ENTRIES)} Gauges`);
    }
    const entries: RosterEntry[] = roster.map((gauge, index) => {
        require_id(gauge.device_id, `roster[${String(index)}].device_id`);
        require_unicast_mac(gauge.factory_mac, `roster[${String(index)}].factory_mac`);
        require_key(gauge.pair_root, `roster[${String(index)}].pair_root`);
        require_gauge_address(gauge.logical_address, `roster[${String(index)}].logical_address`);
        if (same(gauge.device_id, project.hub_device_id)) {
            throw new RangeError(`roster[${String(index)}] names the Hub itself`);
        }
        for (let earlier = 0; earlier < index; earlier += 1) {
            const previous = roster[earlier];
            if (previous !== undefined && same(previous.device_id, gauge.device_id)) {
                throw new RangeError(`roster[${String(index)}] repeats roster[${String(earlier)}]`);
            }
            if (previous !== undefined && previous.logical_address === gauge.logical_address) {
                throw new RangeError(
                    `roster[${String(index)}] repeats roster[${String(earlier)}]'s logical address: ADDRESS_CONFLICT`
                );
            }
            // D-086 (7): the Hub's peer table is keyed by MAC, so a second entry would replace
            // the first Gauge's LMK with its own.
            if (previous !== undefined && same(previous.factory_mac, gauge.factory_mac)) {
                throw new RangeError(
                    `roster[${String(index)}] repeats roster[${String(earlier)}]'s factory MAC: MAC_CONFLICT`
                );
            }
        }
        return {
            device_id: gauge.device_id,
            factory_mac: gauge.factory_mac,
            role: DeviceRole.DEVICE_ROLE_GAUGE,
            pair_root: gauge.pair_root,
            logical_address: gauge.logical_address
        };
    });
    return ProvisioningBundle.encode({
        ...common(project, project.hub_device_id, DeviceRole.DEVICE_ROLE_HUB, hardware, 0),
        hub_device_id: new Uint8Array(0),
        hub_pair_root: new Uint8Array(0),
        roster: entries
    }).finish();
};

/**
 * A receive-only Bridge's bundle (D-069): the common fields and nothing else. It is not in the
 * Hub's roster, holds no pair root and does not learn the Hub's stable ID.
 */
export const build_bridge_bundle = (
    project: ProjectMaterial,
    bridge: BridgeRecord,
    hardware: string
): Uint8Array => {
    require_project(project, hardware);
    require_id(bridge.device_id, "bridge device_id");
    if (same(bridge.device_id, project.hub_device_id)) {
        throw new RangeError("a Bridge cannot hold the Hub's ID");
    }
    return ProvisioningBundle.encode({
        ...common(project, bridge.device_id, DeviceRole.DEVICE_ROLE_BRIDGE, hardware, 0),
        hub_device_id: new Uint8Array(0),
        hub_pair_root: new Uint8Array(0),
        roster: []
    }).finish();
};

/**
 * The manifest `BeginProvision` carries for one built bundle: its target, its project, and the
 * length and SHA-256 of the exact bytes that will be transferred (docs/17).
 */
export const build_manifest = (
    bundle: Uint8Array,
    target_device_id: Uint8Array,
    hardware: string,
    project_id: Uint8Array,
    revision: number
): BundleManifest => ({
    bundle_format_version: BUNDLE_FORMAT_VERSION,
    target_device_id,
    target_hardware: hardware,
    project_id,
    project_revision: revision,
    encoded_size: bundle.length,
    decoded_size_limit: bundle.length,
    sha256: Uint8Array.from(createHash("sha256").update(bundle).digest())
});
