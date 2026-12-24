// One device's provisioning from a project, shared by the bench tool and the Console's main
// process: choose the record, build the bundle and its manifest, pick or resume the transaction,
// run the session, and record the outcome.
//
// What it decides that the session does not:
//
//   - Which record the attached device is. A device that already holds a stable ID must be
//     that record; anything else would need its provisioning partitions erased, so it is
//     refused before the project changes. A factory device under a new name becomes a new record.
//   - Which transaction ID to use. A pending one the project wrote down for this exact bundle
//     is resumed; otherwise a fresh random one. It is written down before Begin, so a crash
//     right after Begin is resumable.
//   - What a refused commit means for that ID. D-085: a commit whose staged bytes fail
//     verification drops staging, so the ID is worth nothing; the record forgets it and the
//     next run draws a new one. (A commit refused before the bytes are examined keeps staging,
//     but this flow only commits after the last chunk with the manifest's own size and digest,
//     so every commit refusal it can see is of the first kind.)

import { randomBytes } from "node:crypto";

import type { HelloResponse } from "../protocol/messages";
import { DEVICE_ROLE } from "../protocol/usb_constants";
import { build_bridge_bundle, build_gauge_bundle, build_hub_bundle, build_manifest } from "./bundle_builder";
import type { GaugeRecord, ProjectMaterial } from "./bundle_builder";
import { bytes_of_hex, hex_of, RecordConflictError, roster_fingerprint_of } from "./project_store";
import type { DeviceRecord, DeviceRoleName, ProjectStore } from "./project_store";
import { DeviceRefusedError } from "./provision_session";
import type { ProvisionPlan, ProvisionResult, ProvisionSession } from "./provision_session";

export const TRANSACTION_ID_BYTES = 16;

export const role_of_kind = (kind: number): DeviceRoleName | null => {
    if (kind === DEVICE_ROLE.HUB) {
        return "hub";
    }
    if (kind === DEVICE_ROLE.GAUGE) {
        return "gauge";
    }
    if (kind === DEVICE_ROLE.BRIDGE) {
        return "bridge";
    }
    return null;
};

/** The attached device is not the kind the operator asked to provision. */
export class WrongDeviceKindError extends Error {}

/** The attached device holds an identity this project cannot provision over. */
export class DeviceIdentityError extends Error {}

/** Everything a device's bundle is built from; keys leave the store here and only here. */
export const project_material = (store: ProjectStore, dictionary: Uint8Array): ProjectMaterial => ({
    project_id: store.project_id,
    project_revision: store.revision,
    espnow_channel: store.document.espnow_channel,
    broadcast_key: Uint8Array.from(store.broadcast_key.expose()),
    signal_dictionary: dictionary,
    hub_device_id: store.hub_device_id
});

const gauge_record_for = (store: ProjectStore, record: DeviceRecord, mac: Uint8Array): GaugeRecord => {
    if (record.logical_address === null) {
        throw new RecordConflictError(`${record.name} has no logical address`);
    }
    return {
        device_id: bytes_of_hex(record.device_id_hex),
        factory_mac: mac,
        pair_root: Uint8Array.from(store.pair_root_of(record).expose()),
        logical_address: record.logical_address
    };
};

const hub_roster = (store: ProjectStore): GaugeRecord[] => {
    const entries = store
        .hub_roster()
        .map((gauge) => gauge_record_for(store, gauge, bytes_of_hex(gauge.factory_mac_hex ?? "")));
    if (entries.length === 0) {
        throw new RecordConflictError("provision the Gauges first: a Hub's roster must hold at least one Gauge (docs/17)");
    }
    return entries;
};

/**
 * The record this device is, refusing before the project changes when it cannot be. `name` is
 * ignored for the Hub, whose record is bound to the ID reserved at creation.
 */
const record_for_device = (store: ProjectStore, hello: HelloResponse, role: DeviceRoleName, name: string): DeviceRecord => {
    const kind = role_of_kind(hello.device_kind);
    if (kind !== role) {
        throw new WrongDeviceKindError(`the device is a ${kind ?? `kind-${String(hello.device_kind)}`}, not a ${role}`);
    }
    const held_id = hex_of(hello.device_id);
    const target = role === "hub" ? store.document.devices.find((device) => device.role === "hub") ?? null : store.device(name);
    const target_id = role === "hub" ? store.document.hub_device_id_hex : target?.device_id_hex ?? null;

    if (held_id !== "") {
        if (hex_of(hello.project_id) !== store.document.project_id_hex) {
            throw new DeviceIdentityError(
                `the device belongs to project ${hex_of(hello.project_id) || "none"}, not this one; ` +
                    "to recover it, erase its provisioning partitions (prov_a, prov_b, prov_stage) with esptool, never all of flash: NVS holds the radio epoch"
            );
        }
        if (held_id !== target_id) {
            const holder = store.device_by_id(held_id);
            throw new DeviceIdentityError(
                holder === null
                    ? `the device is ${held_id}, which this project no longer holds; to recover it, erase its provisioning partitions (prov_a, prov_b, prov_stage) with esptool, never all of flash: NVS holds the radio epoch`
                    : `the device is ${holder.name} in this project, not ${role === "hub" ? "the Hub" : name}`
            );
        }
    }

    // A factory unit under a name another unit already holds would become a second device with
    // that ID and pair root. That is a replacement, and replacement draws new ones. The Hub is
    // the exception: its ID is reserved, and a new Hub unit binding it is how a Hub is replaced.
    const observed_mac = hex_of(hello.factory_wifi_mac);
    if (role !== "hub" && held_id === "" && target !== null && target.factory_mac_hex !== null &&
        target.factory_mac_hex !== observed_mac) {
        throw new DeviceIdentityError(
            `${name} is already provisioned on the unit with MAC ${target.factory_mac_hex}; replace it to put this unit in its place`
        );
    }

    // D-086 (7): one MAC, one Gauge. A second Gauge under it would put two entries with one MAC
    // in the Hub's roster, and the Hub's peer table would keep only the second's LMK. The rule is
    // the roster's: a Hub's or a Bridge's MAC is in no bundle (and the host simulator gives every
    // role the same one).
    const mac_holder = role !== "gauge"
        ? undefined
        : store.gauges().find((gauge) => gauge !== target && gauge.factory_mac_hex === observed_mac);
    if (mac_holder !== undefined) {
        throw new DeviceIdentityError(
            `the unit with MAC ${observed_mac} is already ${mac_holder.name} in this project (MAC_CONFLICT); ` +
                `replace or remove ${mac_holder.name} to use it as ${name}`
        );
    }

    if (role === "hub") {
        return store.hub_record();
    }
    return role === "gauge" ? store.gauge(name) : store.bridge(name);
};

export interface PreparedProvision {
    record: DeviceRecord;
    plan: ProvisionPlan;
    /** The Hub's only: the fingerprint of the roster this bundle carries, null for any other. */
    roster_fingerprint: string | null;
}

/**
 * Chooses the record, builds the bundle, and writes down the transaction before Begin. A Gauge's
 * MAC seen for the first time bumps the revision before the bundle is built (D-086 (6)).
 */
export const prepare_provision = async (
    store: ProjectStore,
    hello: HelloResponse,
    request: { role: DeviceRoleName; name: string; replace_pending: boolean },
    dictionary: Uint8Array
): Promise<PreparedProvision> => {
    const record = record_for_device(store, hello, request.role, request.name);
    record.hardware = hello.hardware_revision;
    store.record_factory_mac(record, hex_of(hello.factory_wifi_mac));

    const material = project_material(store, dictionary);
    let bundle: Uint8Array;
    let roster_fingerprint: string | null = null;
    if (request.role === "gauge") {
        bundle = build_gauge_bundle(material, gauge_record_for(store, record, hello.factory_wifi_mac), hello.hardware_revision);
    } else if (request.role === "hub") {
        // The fingerprint is of these entries, the ones this bundle carries. Another port's
        // provisioning can change the project's roster before this transaction finishes.
        const roster = hub_roster(store);
        bundle = build_hub_bundle(material, roster, hello.hardware_revision);
        roster_fingerprint = roster_fingerprint_of(roster.map((entry) => ({
            device_id_hex: hex_of(entry.device_id),
            factory_mac_hex: hex_of(entry.factory_mac),
            logical_address: entry.logical_address
        })));
    } else {
        bundle = build_bridge_bundle(material, { device_id: bytes_of_hex(record.device_id_hex) }, hello.hardware_revision);
    }

    const manifest = build_manifest(bundle, bytes_of_hex(record.device_id_hex), hello.hardware_revision, store.project_id, store.revision);
    const manifest_hex = hex_of(manifest.sha256);
    const earlier = record.pending_transaction;
    const transaction_id =
        earlier !== null && earlier.manifest_sha256_hex === manifest_hex
            ? bytes_of_hex(earlier.transaction_id_hex)
            : Uint8Array.from(randomBytes(TRANSACTION_ID_BYTES));
    record.pending_transaction = { transaction_id_hex: hex_of(transaction_id), manifest_sha256_hex: manifest_hex };
    await store.save();

    return { record, plan: { bundle, manifest, transaction_id, replace_pending: request.replace_pending }, roster_fingerprint };
};

/** Runs the transaction and records what the device's reconnecting Hello confirmed. */
export const run_provision = async (
    store: ProjectStore,
    session: ProvisionSession,
    prepared: PreparedProvision
): Promise<ProvisionResult> => {
    let result: ProvisionResult;
    try {
        result = await session.provision(prepared.plan);
    } catch (error: unknown) {
        if (error instanceof DeviceRefusedError && error.what === "CommitProvision") {
            // D-085: the device dropped the staged bytes; this transaction ID is spent.
            prepared.record.pending_transaction = null;
            await store.save();
        }
        throw error;
    }
    store.record_provisioned(prepared.record, result.revision, prepared.roster_fingerprint);
    await store.save();
    return result;
};
