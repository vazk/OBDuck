import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { afterEach, beforeEach, describe, expect, it } from "vitest";
import { default_store_file_path, is_valid_secret_reference, SecretStore } from "./secret_store";
import type { EncryptionBackend } from "./secret_store";
import { SecretValue } from "./secret_value";

const PAIR_ROOT_BYTES = 32;
const SAMPLE_SECRET = SecretValue.from_bytes(Uint8Array.from({ length: PAIR_ROOT_BYTES }, (_, index) => index + 1));

/**
 * A stand-in for Electron's `safeStorage`, so the store's logic is testable outside Electron.
 * The transform is reversible but not the identity, so an assertion that plaintext is absent
 * from the store file actually means something.
 */
const create_fake_backend = (options: { available?: boolean } = {}): EncryptionBackend => {
    const available = options.available ?? true;

    return {
        is_available: () => available,
        describe: () => "fake-backend",
        encrypt_string: (plain_text: string) => Buffer.from(plain_text, "utf8").reverse(),
        decrypt_string: (cipher_text: Buffer) => Buffer.from(cipher_text).reverse().toString("utf8")
    };
};

let scratch_dir = "";
let store_path = "";

beforeEach(async () => {
    scratch_dir = await mkdtemp(join(tmpdir(), "obduck-secret-store-test-"));
    store_path = join(scratch_dir, "project_secrets.json");
});

afterEach(async () => {
    await rm(scratch_dir, { recursive: true, force: true });
});

const open_store = async (backend: EncryptionBackend = create_fake_backend()): Promise<SecretStore> => {
    const store = new SecretStore(store_path, backend);
    await store.load();
    return store;
};

describe("durability", () => {
    it("lets two writers race without losing either key", async () => {
        // The store wrote through one fixed temporary name and renamed it into place. Two
        // concurrent writers collided on that name: the second rename found nothing and
        // rejected, although its data had landed in the first writer's file or nowhere.
        const store = await open_store();
        const second = SecretValue.from_bytes(Uint8Array.from({ length: PAIR_ROOT_BYTES }, () => 9));
        await Promise.all([store.put("first.key", SAMPLE_SECRET), store.put("second.key", second)]);

        const reopened = await open_store();
        expect(await reopened.get("first.key")).not.toBeNull();
        expect(await reopened.get("second.key")).not.toBeNull();
    });
});

describe("is_valid_secret_reference", () => {
    it("accepts the kind of reference a project file would carry", () => {
        expect(is_valid_secret_reference("project.7f3a.gauge_pair_root.c2")).toBe(true);
    });

    it("rejects whitespace, slashes and an empty reference", () => {
        expect(is_valid_secret_reference("")).toBe(false);
        expect(is_valid_secret_reference("has space")).toBe(false);
        expect(is_valid_secret_reference("../escape")).toBe(false);
    });

    it("rejects a reference longer than the bound", () => {
        expect(is_valid_secret_reference("a".repeat(129))).toBe(false);
    });
});

describe("SecretStore", () => {
    it("treats a missing file as an empty store", async () => {
        const store = await open_store();

        expect(store.list_references()).toStrictEqual([]);
        expect(store.has("anything")).toBe(false);
    });

    it("refuses to be used before load()", () => {
        const store = new SecretStore(store_path, create_fake_backend());

        expect(() => store.list_references()).toThrow(/load\(\)/);
    });

    it("returns a stored value after the store is reopened", async () => {
        const store = await open_store();
        await store.put("project.pair_root.c1", SAMPLE_SECRET);

        const reopened = await open_store();
        const recovered = await reopened.get("project.pair_root.c1");

        expect(recovered).not.toBeNull();
        expect(recovered?.equals(SAMPLE_SECRET)).toBe(true);
    });

    it("never writes the plaintext value into the store file", async () => {
        const store = await open_store();
        await store.put("project.pair_root.c1", SAMPLE_SECRET);

        const on_disk = await readFile(store_path, "utf8");

        expect(on_disk).not.toContain(SAMPLE_SECRET.expose_base64());
        expect(on_disk).toContain("project.pair_root.c1");
    });

    it("lists references in sorted order and reports membership", async () => {
        const store = await open_store();
        await store.put("zeta", SAMPLE_SECRET);
        await store.put("alpha", SAMPLE_SECRET);

        expect(store.list_references()).toStrictEqual(["alpha", "zeta"]);
        expect(store.has("alpha")).toBe(true);
    });

    it("returns null for an unknown reference rather than throwing", async () => {
        const store = await open_store();

        expect(await store.get("never.stored")).toBeNull();
    });

    it("deletes a reference and reports whether there was one", async () => {
        const store = await open_store();
        await store.put("project.pair_root.c1", SAMPLE_SECRET);

        expect(await store.delete("project.pair_root.c1")).toBe(true);
        expect(await store.delete("project.pair_root.c1")).toBe(false);
        expect(await (await open_store()).get("project.pair_root.c1")).toBeNull();
    });

    it("rejects a malformed reference instead of writing it", async () => {
        const store = await open_store();

        await expect(store.put("bad reference", SAMPLE_SECRET)).rejects.toThrow(/rejected secret reference/);
    });

    it("refuses to write when the OS reports no protected backend", async () => {
        const store = await open_store(create_fake_backend({ available: false }));

        await expect(store.put("project.pair_root.c1", SAMPLE_SECRET)).rejects.toThrow(/no OS-protected/);
    });

    it("refuses to read a file that is not an OBDuck secret store", async () => {
        await writeFile(store_path, JSON.stringify({ format: "something-else", version: 1, entries: {} }));
        const store = new SecretStore(store_path, create_fake_backend());

        await expect(store.load()).rejects.toThrow(/not an OBDuck secret store/);
    });

    it("refuses an unsupported store version instead of guessing", async () => {
        await writeFile(
            store_path,
            JSON.stringify({ format: "obduck-console-secret-store", version: 99, entries: {} })
        );
        const store = new SecretStore(store_path, create_fake_backend());

        await expect(store.load()).rejects.toThrow(/unsupported store version 99/);
    });

    it("leaves no temporary file behind after a write", async () => {
        const store = await open_store();
        await store.put("project.pair_root.c1", SAMPLE_SECRET);

        await expect(readFile(`${store_path}.tmp`, "utf8")).rejects.toThrow(/ENOENT/);
    });
});

describe("default_store_file_path", () => {
    it("puts the store under the application data directory, not next to a project file", () => {
        expect(default_store_file_path("/Users/example/Library/Application Support/OBDuck Console")).toBe(
            "/Users/example/Library/Application Support/OBDuck Console/secrets/project_secrets.json"
        );
    });
});
