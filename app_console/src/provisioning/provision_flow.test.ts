// One device's provisioning from a project, as the bench tool and the main process run it:
// what a factory MAC does to the revision and the roster (D-086 (6), (7)), and what the Hub's
// record says it holds when another port is provisioned while its transaction is in flight.

import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";

import { afterEach, describe, expect, it } from "vitest";

import { RecordReader } from "../protocol/framing";
import { ProvisioningBundle } from "../protocol/generated/provisioning";
import { FLAG_REQUEST, MESSAGE_TYPE } from "../protocol/usb_constants";
import { provisioned_hub_roster, roster_fingerprint_of } from "../main/hub_roster";
import { hex_of, ProjectStore } from "./project_store";
import type { DeviceRoleName, SecretBackends } from "./project_store";
import { DeviceIdentityError, prepare_provision, run_provision } from "./provision_flow";
import { ProvisionSession } from "./provision_session";
import type { DeviceLink, LinkHandlers } from "./provision_session";
import { SimulatedDevice } from "./simulated_device";

const DICTIONARY_PATH = resolve(__dirname, "../../../schema/generated/sigdict_canonical_v1.txt");
const HEADLESS: SecretBackends = { os_protected: null, allow_headless_file: true };
const OPTIONS = { request_timeout_ms: 2000, reconnect_attempts: 5, reconnect_delay_ms: 2, slcan_probe_ms: 2 };

const scratch: string[] = [];

afterEach(async () => {
    for (const directory of scratch.splice(0)) {
        await rm(directory, { recursive: true, force: true });
    }
});

const new_project = async (): Promise<ProjectStore> => {
    const directory = await mkdtemp(join(tmpdir(), "obduck-flow-"));
    scratch.push(directory);
    return ProjectStore.create(join(directory, "bench"), { espnow_channel: 6, name: "bench", secret_store: "headless-file" }, HEADLESS);
};

const dictionary = async (): Promise<Uint8Array> => Uint8Array.from(await readFile(DICTIONARY_PATH));

const mac = (last: number): Uint8Array => Uint8Array.of(0x02, 0x10, 0x20, 0x30, 0x40, last);

const provision = async (store: ProjectStore, link: DeviceLink, role: DeviceRoleName, name: string): Promise<void> => {
    const session = new ProvisionSession(link, OPTIONS);
    try {
        const hello = await session.connect();
        const prepared = await prepare_provision(store, hello, { role, name, replace_pending: false }, await dictionary());
        await run_provision(store, session, prepared);
    } finally {
        await session.close();
    }
};

/** A device whose CommitProvision request is held back until the test lets it go. */
class HeldCommitLink implements DeviceLink {
    readonly #device: SimulatedDevice;
    readonly #outbound = new RecordReader();
    #release: (() => void) | null = null;
    readonly #released: Promise<void>;
    #reached: (() => void) | null = null;
    /** Settles when the commit's bytes reach the link. */
    readonly commit_reached: Promise<void>;

    constructor(device: SimulatedDevice) {
        this.#device = device;
        this.#released = new Promise((done) => {
            this.#release = done;
        });
        this.commit_reached = new Promise((done) => {
            this.#reached = done;
        });
    }

    release(): void {
        this.#release?.();
    }

    set_handlers(handlers: LinkHandlers): void {
        this.#device.set_handlers(handlers);
    }

    open(): Promise<void> {
        return this.#device.open();
    }

    close(): Promise<void> {
        return this.#device.close();
    }

    async write(bytes: Uint8Array): Promise<void> {
        const commit = this.#outbound.push_chunk(bytes).some((outcome) => {
            const header = outcome.validation.header;
            return outcome.status === "record" && header !== null &&
                header.message_type === MESSAGE_TYPE.COMMIT_PROVISION && (header.flags & FLAG_REQUEST) !== 0;
        });
        if (commit) {
            this.#reached?.();
            await this.#released;
        }
        await this.#device.write(bytes);
    }
}

describe("a Gauge's factory MAC (D-086)", () => {
    it("bumps the revision when it first enters the Hub's roster, and not when it is already recorded", async () => {
        const store = await new_project();
        store.add_gauge("gauge-1");
        await store.save();
        const added_at = store.revision;

        const unit = new SimulatedDevice({ role: "gauge", factory_mac: mac(1) });
        await provision(store, unit, "gauge", "gauge-1");
        const record = store.device("gauge-1");
        expect(store.revision).toBe(added_at + 1);
        expect(record).toMatchObject({ factory_mac_hex: hex_of(mac(1)), required_revision: added_at + 1, provisioned_revision: added_at + 1 });
        expect(ProvisioningBundle.decode(unit.active_bundle ?? new Uint8Array(0)).project_revision).toBe(added_at + 1);

        // The same unit again: its MAC is already the record's, so nothing the Hub holds changes.
        await provision(store, unit, "gauge", "gauge-1");
        expect(store.revision).toBe(added_at + 1);
    });

    it("refuses a unit under a MAC another record holds, before the project changes (MAC_CONFLICT)", async () => {
        const store = await new_project();
        await provision(store, new SimulatedDevice({ role: "gauge", factory_mac: mac(1) }), "gauge", "gauge-1");
        const before = JSON.stringify(store.document);

        // A second factory unit reporting the first one's MAC, offered as another Gauge.
        const twin = new SimulatedDevice({ role: "gauge", factory_mac: mac(1) });
        const session = new ProvisionSession(twin, OPTIONS);
        const hello = await session.connect();
        const refused = await prepare_provision(store, hello, { role: "gauge", name: "gauge-2", replace_pending: false }, await dictionary())
            .catch((error: unknown) => error);
        await session.close();
        expect(refused).toBeInstanceOf(DeviceIdentityError);
        expect(String((refused as Error).message)).toMatch(/gauge-1.*MAC_CONFLICT/u);
        expect(JSON.stringify(store.document)).toBe(before);
        expect(twin.begins).toEqual([]);
    });

    it("refuses a Hub's roster in which two records hold one MAC (MAC_CONFLICT)", async () => {
        const store = await new_project();
        await provision(store, new SimulatedDevice({ role: "gauge", factory_mac: mac(1) }), "gauge", "gauge-1");
        await provision(store, new SimulatedDevice({ role: "gauge", factory_mac: mac(2) }), "gauge", "gauge-2");
        // As a project file written before the rule would hold it.
        const second = store.device("gauge-2");
        if (second === null) {
            throw new Error("no gauge-2");
        }
        second.factory_mac_hex = hex_of(mac(1));

        const hub = new SimulatedDevice({ role: "hub", factory_mac: mac(9) });
        const session = new ProvisionSession(hub, OPTIONS);
        const hello = await session.connect();
        await expect(prepare_provision(store, hello, { role: "hub", name: "hub", replace_pending: false }, await dictionary()))
            .rejects.toThrow(/MAC_CONFLICT/u);
        await session.close();
        expect(hub.begins).toEqual([]);
    });
});

describe("two ports provisioned at once", () => {
    it("records the roster the Hub's bundle carried, not the one the project held when it finished", async () => {
        const store = await new_project();
        await provision(store, new SimulatedDevice({ role: "gauge", factory_mac: mac(1) }), "gauge", "gauge-1");
        store.add_gauge("gauge-2");
        await store.save();

        const hub = new SimulatedDevice({ role: "hub", factory_mac: mac(9) });
        const held = new HeldCommitLink(hub);
        const hub_session = new ProvisionSession(held, OPTIONS);
        const hub_hello = await hub_session.connect();
        const hub_prepared = await prepare_provision(store, hub_hello, { role: "hub", name: "hub", replace_pending: false }, await dictionary());
        const hub_run = run_provision(store, hub_session, hub_prepared);
        await held.commit_reached;

        // While the Hub's commit is on its way, the second Gauge's MAC enters the roster.
        await provision(store, new SimulatedDevice({ role: "gauge", factory_mac: mac(2) }), "gauge", "gauge-2");
        held.release();
        await hub_run;
        await hub_session.close();

        const carried = ProvisioningBundle.decode(hub.active_bundle ?? new Uint8Array(0)).roster.map((entry) => ({
            device_id_hex: hex_of(entry.device_id),
            factory_mac_hex: hex_of(entry.factory_mac),
            logical_address: entry.logical_address
        }));
        const first = store.device("gauge-1");
        const second = store.device("gauge-2");
        expect(carried.map((entry) => entry.device_id_hex)).toEqual([first?.device_id_hex]);
        const hub_record = store.hub_record();
        expect(hub_record.roster_fingerprint).toBe(roster_fingerprint_of(carried));
        expect(store.needs_provisioning(hub_record)).toBe(true);
        expect(second?.required_revision).toBeGreaterThan(hub_record.provisioned_revision ?? Number.MAX_SAFE_INTEGER);
        expect(Array.from(provisioned_hub_roster(store))).toEqual([first?.device_id_hex]);

        // The file says the same once reopened.
        const reopened = await ProjectStore.open(store.directory, HEADLESS);
        expect(reopened.needs_provisioning(reopened.hub_record())).toBe(true);
    });
});
