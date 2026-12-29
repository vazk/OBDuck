// A project on disk: keys stay out of the public file and out of git, behind whichever adapter
// the project names; add, replace and remove move the revision and the addresses as D-084 says.

import { existsSync } from "node:fs";
import { mkdir, mkdtemp, readFile, rm, stat, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";

import { afterEach, describe, expect, it } from "vitest";

import { HEADLESS_SECRETS_FILE } from "../secret_store/headless_file_secrets";
import { SecretStore } from "../secret_store/secret_store";
import type { EncryptionBackend } from "../secret_store/secret_store";
import type { SecretValue } from "../secret_store/secret_value";
import {
    assert_outside_any_repository,
    GAUGE_ADDRESS_FIRST,
    InsideRepositoryError,
    KEY_BYTES,
    MAX_GAUGES,
    PROJECT_FILE,
    PROJECT_V1_BACKUP_FILE,
    ProjectExistsError,
    ProjectFormatError,
    ProjectStore,
    RecordConflictError,
    SecretBackendUnavailableError
} from "./project_store";
import type { SecretBackends } from "./project_store";

const scratch: string[] = [];

const scratch_directory = async (): Promise<string> => {
    const directory = await mkdtemp(join(tmpdir(), "obduck-project-"));
    scratch.push(directory);
    return directory;
};

afterEach(async () => {
    for (const directory of scratch.splice(0)) {
        await rm(directory, { recursive: true, force: true });
    }
});

const HEADLESS: SecretBackends = { os_protected: null, allow_headless_file: true };

/** A reversible, non-identity stand-in for `safeStorage`, as `secret_store.test.ts` uses. */
const fake_backend = (): EncryptionBackend => ({
    is_available: () => true,
    describe: () => "fake-os-backend",
    encrypt_string: (plain_text: string) => Buffer.from(plain_text, "utf8").reverse(),
    decrypt_string: (cipher_text: Buffer) => Buffer.from(cipher_text).reverse().toString("utf8")
});

const os_store = async (directory: string): Promise<SecretStore> => {
    const store = new SecretStore(join(directory, "console-user-data", "project_secrets.json"), fake_backend());
    await store.load();
    return store;
};

const headless_project = async (): Promise<ProjectStore> =>
    ProjectStore.create(
        join(await scratch_directory(), "bench"),
        { espnow_channel: 6, name: "bench", secret_store: "headless-file" },
        HEADLESS
    );

/** Every key the store holds, in the forms a careless writer might print it. */
const key_forms = (store: ProjectStore): string[] => {
    const values: SecretValue[] = [store.broadcast_key, ...store.gauges().map((gauge) => store.pair_root_of(gauge))];
    return values.flatMap((value) => [value.expose_base64(), value.expose().toString("hex")]);
};

describe("ProjectStore.create", () => {
    it("generates a random project with reserved Hub and Console IDs and a real broadcast key", async () => {
        const store = await headless_project();
        expect(store.document.project_id_hex).toMatch(/^[0-9a-f]{32}$/u);
        expect(store.document.hub_device_id_hex).toMatch(/^[0-9a-f]{32}$/u);
        // D-084 (4): the Console ID is 16 random bytes, made here and kept in the project file.
        expect(store.console_id.length).toBe(16);
        expect(store.document.console_id_hex).not.toBe(store.document.project_id_hex);
        expect(store.broadcast_key.byte_length).toBe(KEY_BYTES);
        expect(store.revision).toBe(1);

        const other = await headless_project();
        expect(other.document.project_id_hex).not.toBe(store.document.project_id_hex);
        expect(other.document.console_id_hex).not.toBe(store.document.console_id_hex);
        expect(other.broadcast_key.equals(store.broadcast_key)).toBe(false);
    });

    it("headless: writes the keys only to a 0600 file in a 0700 directory", async () => {
        const store = await headless_project();
        store.add_gauge("gauge-1");
        await store.save();

        expect((await stat(store.directory)).mode & 0o777).toBe(0o700);
        expect((await stat(join(store.directory, HEADLESS_SECRETS_FILE))).mode & 0o777).toBe(0o600);
        const project_text = await readFile(join(store.directory, PROJECT_FILE), "utf8");
        for (const form of key_forms(store)) {
            expect(project_text).not.toContain(form);
        }
        expect(JSON.parse(project_text)).toMatchObject({ secret_store: "headless-file" });
    });

    it("os-protected: no key file beside the project, and no key in either file in the clear", async () => {
        const root = await scratch_directory();
        const secrets = await os_store(root);
        const backends: SecretBackends = { os_protected: secrets, allow_headless_file: false };
        const store = await ProjectStore.create(
            join(root, "sti"),
            { espnow_channel: 6, name: "2014 Subaru WRX STI", secret_store: "os-protected" },
            backends
        );
        store.add_gauge("gauge-1");
        await store.save();

        expect(existsSync(join(store.directory, HEADLESS_SECRETS_FILE))).toBe(false);
        const project_text = await readFile(join(store.directory, PROJECT_FILE), "utf8");
        const store_text = await readFile(secrets.store_file_path, "utf8");
        for (const form of key_forms(store)) {
            expect(project_text).not.toContain(form);
            expect(store_text).not.toContain(form);
        }

        const reopened = await ProjectStore.open(store.directory, backends);
        expect(reopened.document).toEqual(store.document);
        expect(reopened.broadcast_key.equals(store.broadcast_key)).toBe(true);
        const gauge = reopened.device("gauge-1");
        expect(gauge).not.toBeNull();
        expect(reopened.pair_root_of(gauge ?? store.gauges()[0]!).equals(store.pair_root_of(store.gauges()[0]!))).toBe(true);
    });

    it("refuses to open a project through an adapter this process does not have", async () => {
        const root = await scratch_directory();
        const secrets = await os_store(root);
        const os_project = await ProjectStore.create(
            join(root, "os"),
            { espnow_channel: 6, name: "os", secret_store: "os-protected" },
            { os_protected: secrets, allow_headless_file: false }
        );
        await expect(ProjectStore.open(os_project.directory, HEADLESS)).rejects.toThrow(SecretBackendUnavailableError);

        const file_project = await headless_project();
        await expect(
            ProjectStore.open(file_project.directory, { os_protected: secrets, allow_headless_file: false })
        ).rejects.toThrow(/migrate it first/u);
    });

    it("refuses to overwrite an existing project, a bad channel, and any git work tree", async () => {
        const store = await headless_project();
        await expect(
            ProjectStore.create(store.directory, { espnow_channel: 6, name: "x", secret_store: "headless-file" }, HEADLESS)
        ).rejects.toThrow(ProjectExistsError);
        await expect(
            ProjectStore.create(
                join(await scratch_directory(), "x"),
                { espnow_channel: 12, name: "x", secret_store: "headless-file" },
                HEADLESS
            )
        ).rejects.toThrow(RangeError);

        const outer = await scratch_directory();
        await mkdir(join(outer, ".git"));
        expect(() => {
            assert_outside_any_repository(join(outer, "project", "bench"));
        }).toThrow(InsideRepositoryError);
    });
});

describe("add, replace and remove", () => {
    it("adds Gauges at 0x20 upward, each with its own ID and root, each bumping the revision", async () => {
        const store = await headless_project();
        const first = store.add_gauge("gauge-1");
        const second = store.add_gauge("gauge-2");
        expect([first.logical_address, second.logical_address]).toEqual([GAUGE_ADDRESS_FIRST, GAUGE_ADDRESS_FIRST + 1]);
        expect(store.revision).toBe(3);
        expect(second.required_revision).toBe(3);
        expect(second.device_id_hex).not.toBe(first.device_id_hex);
        expect(store.pair_root_of(second).equals(store.pair_root_of(first))).toBe(false);
        expect(() => store.add_gauge("gauge-1")).toThrow(RecordConflictError);
        expect(store.gauge("gauge-1")).toBe(first);
        expect(store.revision).toBe(3);
    });

    it("never gives two Gauges in the project one address, and a replacement never its predecessor's", async () => {
        const store = await headless_project();
        for (let index = 0; index < 4; index += 1) {
            store.add_gauge(`gauge-${String(index)}`);
        }
        const before = store.device("gauge-1");
        const outgoing = before?.logical_address;
        const outgoing_id = before?.device_id_hex;
        const outgoing_root = store.pair_root_of(before ?? store.gauges()[0]!);
        const revision = store.revision;

        const replaced = store.replace_gauge("gauge-1");
        expect(replaced.logical_address).not.toBe(outgoing);
        expect(replaced.device_id_hex).not.toBe(outgoing_id);
        expect(store.pair_root_of(replaced).equals(outgoing_root)).toBe(false);
        expect(replaced.provisioned_revision).toBeNull();
        expect(store.revision).toBe(revision + 1);

        store.remove_device("gauge-2");
        store.add_gauge("gauge-5");
        store.replace_gauge("gauge-0");
        const addresses = store.gauges().map((gauge) => gauge.logical_address);
        expect(new Set(addresses).size).toBe(addresses.length);
        for (const address of addresses) {
            expect(address).toBeGreaterThanOrEqual(0x20);
            expect(address).toBeLessThanOrEqual(0x3f);
        }
    });

    it("drops a replaced unit's root from the key file at the next save", async () => {
        const store = await headless_project();
        const record = store.add_gauge("gauge-1");
        await store.save();
        const old_root = store.pair_root_of(record).expose_base64();
        store.replace_gauge("gauge-1");
        await store.save();
        const file_text = await readFile(join(store.directory, HEADLESS_SECRETS_FILE), "utf8");
        expect(file_text).not.toContain(old_root);
        expect(file_text).toContain(store.pair_root_of(record).expose_base64());
    });

    it("removing a member rotates the broadcast key and leaves every other device needing provisioning", async () => {
        const store = await headless_project();
        const kept = store.add_gauge("gauge-1");
        store.add_gauge("gauge-2");
        const bridge = store.add_bridge("bridge-1");
        const hub = store.hub_record();
        kept.factory_mac_hex = "020000000001";
        for (const record of [kept, bridge]) {
            store.record_provisioned(record, store.revision);
        }
        store.record_provisioned(hub, store.revision, store.roster_fingerprint());
        expect([kept, bridge, hub].map((record) => store.needs_provisioning(record))).toEqual([false, false, false]);
        await store.save();
        const old_key = store.broadcast_key.expose_base64();
        const revision = store.revision;

        store.remove_device("gauge-2");
        await store.save();
        expect(store.revision).toBe(revision + 1);
        expect(store.device("gauge-2")).toBeNull();
        expect(store.broadcast_key.expose_base64()).not.toBe(old_key);
        expect([kept, bridge, hub].map((record) => store.needs_provisioning(record))).toEqual([true, true, true]);
        expect(await readFile(join(store.directory, HEADLESS_SECRETS_FILE), "utf8")).not.toContain(old_key);
        expect(() => store.remove_device("hub")).toThrow(RecordConflictError);
    });

    it("replacing a Gauge rotates the broadcast key too, and leaves every other device needing provisioning (D-086)", async () => {
        // The outgoing unit keeps the old key; without a rotation it could join the new revision.
        const store = await headless_project();
        const replaced = store.add_gauge("gauge-1");
        const kept = store.add_gauge("gauge-2");
        const bridge = store.add_bridge("bridge-1");
        const hub = store.hub_record();
        replaced.factory_mac_hex = "020000000001";
        kept.factory_mac_hex = "020000000002";
        for (const record of [replaced, kept, bridge]) {
            store.record_provisioned(record, store.revision);
        }
        store.record_provisioned(hub, store.revision, store.roster_fingerprint());
        await store.save();
        const old_key = store.broadcast_key.expose_base64();
        const revision = store.revision;

        store.replace_gauge("gauge-1");
        await store.save();
        expect(store.revision).toBe(revision + 1);
        expect(store.broadcast_key.expose_base64()).not.toBe(old_key);
        expect([replaced, kept, bridge, hub].map((record) => store.needs_provisioning(record))).toEqual([true, true, true, true]);
        expect(await readFile(join(store.directory, HEADLESS_SECRETS_FILE), "utf8")).not.toContain(old_key);
    });

    it("adds a Bridge without moving the revision (D-069)", async () => {
        const store = await headless_project();
        store.add_gauge("gauge-1");
        const revision = store.revision;
        const bridge = store.add_bridge("bridge-1");
        expect(store.revision).toBe(revision);
        expect(bridge.pair_root_ref).toBeNull();
        expect(bridge.logical_address).toBeNull();
        expect(() => store.pair_root_of(bridge)).toThrow(/no pair root/u);
        expect(() => store.gauge("bridge-1")).toThrow(/not a Gauge/u);
    });

    it("shows the Hub needing provisioning when a Gauge joins its roster after it was provisioned", async () => {
        const store = await headless_project();
        const gauge = store.add_gauge("gauge-1");
        const hub = store.hub_record();
        expect(hub.device_id_hex).toBe(store.document.hub_device_id_hex);
        store.record_provisioned(hub, store.revision, store.roster_fingerprint());
        expect(store.needs_provisioning(hub)).toBe(false);
        gauge.factory_mac_hex = "020000000001";
        expect(store.needs_provisioning(hub)).toBe(true);
    });

    it("holds at most eight Gauges, the roster's bound", async () => {
        const store = await headless_project();
        for (let index = 0; index < MAX_GAUGES; index += 1) {
            store.add_gauge(`gauge-${String(index)}`);
        }
        expect(() => store.add_gauge("one-too-many")).toThrow(/at most 8/u);
    });

    it("redacts keys when something tries to print them", async () => {
        const store = await headless_project();
        expect(JSON.stringify(store.broadcast_key)).toBe('"[redacted secret]"');
        expect(String(store.broadcast_key)).toBe("[redacted secret]");
    });
});

describe("the project's display brightness (D-101)", () => {
    it("starts unset, is saved and read back, and moves no revision", async () => {
        const store = await headless_project();
        expect(store.display_brightness_percent).toBeNull();
        const revision = store.revision;
        store.set_display_brightness(70);
        await store.save();
        expect(store.revision).toBe(revision);
        const text = JSON.parse(await readFile(join(store.directory, PROJECT_FILE), "utf8")) as Record<string, unknown>;
        expect(text["display_brightness_percent"]).toBe(70);
        expect(text["version"]).toBe(2);
        expect((await ProjectStore.open(store.directory, HEADLESS)).display_brightness_percent).toBe(70);

        store.set_display_brightness(null);
        await store.save();
        const unset = JSON.parse(await readFile(join(store.directory, PROJECT_FILE), "utf8")) as Record<string, unknown>;
        expect(unset["display_brightness_percent"]).toBeNull();
        expect((await ProjectStore.open(store.directory, HEADLESS)).display_brightness_percent).toBeNull();
    });

    it("refuses a level that is neither unset nor 20 to 100, and keeps the one it had", async () => {
        const store = await headless_project();
        store.set_display_brightness(20);
        for (const level of [0, 19, 101, 55.5, Number.NaN]) {
            expect(() => store.set_display_brightness(level)).toThrow(RangeError);
        }
        expect(store.display_brightness_percent).toBe(20);
        store.set_display_brightness(100);
        expect(store.display_brightness_percent).toBe(100);
    });

    it("reads a format 2 file written before the field as unset, and writes the field at its next save", async () => {
        const store = await headless_project();
        store.add_gauge("gauge-1");
        await store.save();
        const path = join(store.directory, PROJECT_FILE);
        const older = JSON.parse(await readFile(path, "utf8")) as Record<string, unknown>;
        delete older["display_brightness_percent"];
        await writeFile(path, JSON.stringify(older, null, 2));

        const reopened = await ProjectStore.open(store.directory, HEADLESS);
        expect(reopened.display_brightness_percent).toBeNull();
        expect(reopened.document).toEqual(store.document);
        await reopened.save();
        expect(JSON.parse(await readFile(path, "utf8"))).toHaveProperty("display_brightness_percent", null);
    });

    it("refuses a project file whose level is out of range", async () => {
        const store = await headless_project();
        const path = join(store.directory, PROJECT_FILE);
        const document = JSON.parse(await readFile(path, "utf8")) as Record<string, unknown>;
        for (const level of [0, 19, 101, "70"]) {
            await writeFile(path, JSON.stringify({ ...document, display_brightness_percent: level }));
            await expect(ProjectStore.open(store.directory, HEADLESS)).rejects.toThrow(ProjectFormatError);
        }
    });
});

// A step-5 bench project exactly as the format-1 tool wrote it.
const write_v1_project = async (directory: string): Promise<{ broadcast: string; root: string }> => {
    const broadcast = Buffer.alloc(32, 0x11).toString("base64");
    const root = Buffer.alloc(32, 0x22).toString("base64");
    await mkdir(directory, { recursive: true, mode: 0o700 });
    const record = (name: string, role: string, id: string, pair_root_ref: string | null) => ({
        name,
        role,
        device_id_hex: id.repeat(16),
        factory_mac_hex: "02a1b2c3d4e5",
        hardware: "bench-hw",
        pair_root_ref,
        provisioned_revision: 2,
        pending_transaction: null
    });
    await writeFile(
        join(directory, PROJECT_FILE),
        JSON.stringify({
            format: "obduck-bench-project",
            version: 1,
            project_id_hex: "10".repeat(16),
            project_revision: 2,
            hub_device_id_hex: "40".repeat(16),
            espnow_channel: 6,
            devices: [
                record("gauge-1", "gauge", "70", "pair_root:gauge-1"),
                record("hub", "hub", "40", null),
                record("bridge-1", "bridge", "c0", null)
            ]
        })
    );
    await writeFile(
        join(directory, HEADLESS_SECRETS_FILE),
        JSON.stringify({
            format: "obduck-bench-project-secrets",
            version: 1,
            keys: { broadcast, "pair_root:gauge-1": root }
        }),
        { mode: 0o600 }
    );
    return { broadcast, root };
};

describe("an existing format-1 bench project", () => {
    it("upgrades on open: a Console ID, addresses for its Gauges, a revision bump, and a backup", async () => {
        const directory = join(await scratch_directory(), "bench");
        const { broadcast, root } = await write_v1_project(directory);
        const store = await ProjectStore.open(directory, HEADLESS);

        expect(store.console_id.length).toBe(16);
        expect(store.revision).toBe(3);
        const gauge = store.device("gauge-1");
        expect(gauge?.logical_address).toBe(0x20);
        expect(store.broadcast_key.expose_base64()).toBe(broadcast);
        expect(store.pair_root_of(gauge ?? store.gauges()[0]!).expose_base64()).toBe(root);
        // Its bundles carried no address, so the Gauge and the Hub need provisioning again;
        // the Bridge's bundle did not change.
        expect(store.document.devices.map((record) => store.needs_provisioning(record))).toEqual([true, true, false]);
        // D-101's level came later; a bench project has none.
        expect(store.display_brightness_percent).toBeNull();

        await store.save();
        expect(JSON.parse(await readFile(join(directory, PROJECT_V1_BACKUP_FILE), "utf8"))).toMatchObject({ version: 1 });
        const reopened = await ProjectStore.open(directory, HEADLESS);
        expect(reopened.document).toEqual(store.document);
    });

    it("migrates into the OS-protected store: same keys, no 0600 file, and the CLI is then refused", async () => {
        const root_directory = await scratch_directory();
        const directory = join(root_directory, "bench-copy");
        const { broadcast, root } = await write_v1_project(directory);
        const secrets = await os_store(root_directory);

        const report = await ProjectStore.migrate_to_os_protected(directory, secrets);
        expect(report).toEqual({ keys_moved: 2, from_version: 1, plaintext_file_removed: true });
        expect(existsSync(join(directory, HEADLESS_SECRETS_FILE))).toBe(false);

        const backends: SecretBackends = { os_protected: secrets, allow_headless_file: false };
        const store = await ProjectStore.open(directory, backends);
        expect(store.secret_store_kind).toBe("os-protected");
        expect(store.broadcast_key.expose_base64()).toBe(broadcast);
        expect(store.pair_root_of(store.device("gauge-1") ?? store.gauges()[0]!).expose_base64()).toBe(root);
        const store_text = await readFile(secrets.store_file_path, "utf8");
        expect(store_text).not.toContain(broadcast);
        expect(store_text).not.toContain(root);
        await expect(ProjectStore.open(directory, HEADLESS)).rejects.toThrow(SecretBackendUnavailableError);

        // Re-running is harmless.
        expect(await ProjectStore.migrate_to_os_protected(directory, secrets)).toMatchObject({ keys_moved: 0 });
    });

    it("finishes a migration interrupted after project.json was rewritten", async () => {
        const root_directory = await scratch_directory();
        const directory = join(root_directory, "bench-copy");
        await write_v1_project(directory);
        const leftover = await readFile(join(directory, HEADLESS_SECRETS_FILE), "utf8");
        const secrets = await os_store(root_directory);
        await ProjectStore.migrate_to_os_protected(directory, secrets);
        // As if the process died before the delete.
        await writeFile(join(directory, HEADLESS_SECRETS_FILE), leftover, { mode: 0o600 });

        expect(await ProjectStore.migrate_to_os_protected(directory, secrets)).toMatchObject({ plaintext_file_removed: true });
        expect(existsSync(join(directory, HEADLESS_SECRETS_FILE))).toBe(false);
    });
});
