// The bench project on disk: keys stay out of the public file, and out of git.

import { mkdtemp, mkdir, readFile, rm, stat } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";

import { afterEach, describe, expect, it } from "vitest";

import { assert_outside_any_repository, BROADCAST_KEY_REF, KEY_BYTES, ProjectStore, SECRETS_FILE } from "./project_store";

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

describe("ProjectStore.create", () => {
    it("generates a random project with reserved IDs and a real broadcast key", async () => {
        const directory = join(await scratch_directory(), "bench");
        const store = await ProjectStore.create(directory, 6);

        expect(store.document.project_id_hex).toMatch(/^[0-9a-f]{32}$/u);
        expect(store.document.hub_device_id_hex).toMatch(/^[0-9a-f]{32}$/u);
        expect(store.broadcast_key.byte_length).toBe(KEY_BYTES);
        expect(store.revision).toBe(1);

        const other = await ProjectStore.create(join(await scratch_directory(), "bench"), 6);
        expect(other.document.project_id_hex).not.toBe(store.document.project_id_hex);
        expect(other.broadcast_key.equals(store.broadcast_key)).toBe(false);
    });

    it("writes the keys only to a 0600 file in a 0700 directory", async () => {
        const directory = join(await scratch_directory(), "bench");
        await ProjectStore.create(directory, 6);

        expect((await stat(directory)).mode & 0o777).toBe(0o700);
        expect((await stat(join(directory, SECRETS_FILE))).mode & 0o777).toBe(0o600);

        const project_text = await readFile(join(directory, "project.json"), "utf8");
        const secrets = JSON.parse(await readFile(join(directory, SECRETS_FILE), "utf8")) as {
            keys: Record<string, string>;
        };
        const key_base64 = secrets.keys[BROADCAST_KEY_REF];
        expect(key_base64).toBeTypeOf("string");
        const key_bytes = Buffer.from(key_base64 ?? "", "base64");
        expect(key_bytes.length).toBe(KEY_BYTES);
        expect(project_text).not.toContain(key_base64);
        expect(project_text).not.toContain(key_bytes.toString("hex"));
    });

    it("refuses to overwrite an existing project and refuses a bad channel", async () => {
        const directory = join(await scratch_directory(), "bench");
        await ProjectStore.create(directory, 6);
        await expect(ProjectStore.create(directory, 6)).rejects.toThrow(/refusing to overwrite/u);
        await expect(ProjectStore.create(join(await scratch_directory(), "x"), 14)).rejects.toThrow(RangeError);
    });

    it("refuses any directory inside a git work tree", async () => {
        const outer = await scratch_directory();
        await mkdir(join(outer, ".git"));
        expect(() => {
            assert_outside_any_repository(join(outer, "project", "bench"));
        }).toThrow(/git work tree/u);
        await expect(ProjectStore.create(join(outer, "bench"), 6)).rejects.toThrow(/git work tree/u);
    });
});

describe("ProjectStore records", () => {
    it("round-trips the project and its keys through disk", async () => {
        const directory = join(await scratch_directory(), "bench");
        const store = await ProjectStore.create(directory, 6);
        const gauge = store.gauge("gauge-1");
        await store.save();

        const reopened = await ProjectStore.open(directory);
        expect(reopened.document).toEqual(store.document);
        expect(reopened.broadcast_key.equals(store.broadcast_key)).toBe(true);
        expect(reopened.pair_root_of(reopened.device("gauge-1") ?? gauge).equals(store.pair_root_of(gauge))).toBe(true);
    });

    it("gives a new Gauge a fresh ID and pair root and bumps the revision", async () => {
        const store = await ProjectStore.create(join(await scratch_directory(), "bench"), 6);
        const first = store.gauge("gauge-1");
        const revision = store.revision;
        expect(revision).toBe(2);
        expect(first.device_id_hex).toMatch(/^[0-9a-f]{32}$/u);

        const again = store.gauge("gauge-1");
        expect(store.revision).toBe(revision);
        expect(again).toBe(first);

        const second = store.gauge("gauge-2");
        expect(store.revision).toBe(revision + 1);
        expect(second.device_id_hex).not.toBe(first.device_id_hex);
        expect(store.pair_root_of(second).equals(store.pair_root_of(first))).toBe(false);
    });

    it("gives a new Bridge a fresh ID and no pair root, and leaves the revision alone", async () => {
        // D-069: the Hub's roster does not list a Bridge, so adding one changes nothing any
        // other device holds. The Bridge is provisioned at the project's current revision.
        const store = await ProjectStore.create(join(await scratch_directory(), "bench"), 6);
        store.gauge("gauge-1");
        const revision = store.revision;

        const bridge = store.bridge("bridge-1");
        expect(store.revision).toBe(revision);
        expect(bridge.role).toBe("bridge");
        expect(bridge.pair_root_ref).toBeNull();
        expect(bridge.device_id_hex).toMatch(/^[0-9a-f]{32}$/u);
        expect(bridge.device_id_hex).not.toBe(store.document.hub_device_id_hex);
        expect(() => store.pair_root_of(bridge)).toThrow(/no pair root/u);
        expect(store.bridge("bridge-1")).toBe(bridge);
        expect(store.gauges().map((record) => record.name)).toEqual(["gauge-1"]);
        expect(() => store.gauge("bridge-1")).toThrow(/not a Gauge/u);
        expect(() => store.bridge("gauge-1")).toThrow(/not a Bridge/u);
    });

    it("binds the Hub to the ID reserved when the project was created", async () => {
        const store = await ProjectStore.create(join(await scratch_directory(), "bench"), 6);
        const hub = store.hub_record();
        expect(hub.device_id_hex).toBe(store.document.hub_device_id_hex);
        expect(store.hub_record()).toBe(hub);
    });

    it("redacts keys when something tries to print them", async () => {
        const store = await ProjectStore.create(join(await scratch_directory(), "bench"), 6);
        expect(JSON.stringify(store.broadcast_key)).toBe('"[redacted secret]"');
        expect(String(store.broadcast_key)).toBe("[redacted secret]");
    });
});
