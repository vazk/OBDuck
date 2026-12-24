// The write path's durability calls, observed rather than assumed.
//
// A rename is atomic against readers but not durable on its own: the file's bytes and the
// directory entry both have to be flushed, or a power cut after a reported success can lose
// every key in the store. node:fs/promises is wrapped here so the fsync on the temporary file
// and on its directory are both seen to happen.

import type * as fs_promises from "node:fs/promises";
import { mkdtemp, readdir, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";

const observed = vi.hoisted(() => ({ synced: [] as string[], fail: null as "write" | "sync" | "close" | "rename" | null }));

vi.mock("node:fs/promises", async (import_original) => {
    const actual = await import_original<typeof fs_promises>();
    return {
        ...actual,
        open: async (...args: Parameters<typeof actual.open>) => {
            const handle = await actual.open(...args);
            const original_sync = handle.sync.bind(handle);
            const original_write_file = handle.writeFile.bind(handle);
            const original_close = handle.close.bind(handle);
            handle.sync = async () => {
                observed.synced.push(String(args[0]));
                if (observed.fail === "sync" && String(args[0]).endsWith(".tmp")) {
                    throw new Error("injected fsync failure");
                }
                await original_sync();
            };
            handle.writeFile = async (...write_args: Parameters<typeof handle.writeFile>) => {
                if (observed.fail === "write") {
                    throw new Error("injected write failure");
                }
                await original_write_file(...write_args);
            };
            handle.close = async () => {
                await original_close();
                if (observed.fail === "close" && String(args[0]).endsWith(".tmp")) {
                    throw new Error("injected close failure");
                }
            };
            return handle;
        },
        rename: async (...args: Parameters<typeof actual.rename>) => {
            if (observed.fail === "rename") {
                throw new Error("injected rename failure");
            }
            await actual.rename(...args);
        }
    };
});

import { write_file_durably } from "./durable_file";
import { SecretStore } from "./secret_store";
import type { EncryptionBackend } from "./secret_store";
import { SecretValue } from "./secret_value";

const backend: EncryptionBackend = {
    is_available: () => true,
    describe: () => "fake-backend",
    encrypt_string: (plain_text: string) => Buffer.from(plain_text, "utf8").reverse(),
    decrypt_string: (cipher_text: Buffer) => Buffer.from(cipher_text).reverse().toString("utf8")
};

let scratch_dir = "";

beforeEach(async () => {
    scratch_dir = await mkdtemp(join(tmpdir(), "obduck-secret-store-durability-"));
    observed.synced.length = 0;
    observed.fail = null;
});

afterEach(async () => {
    await rm(scratch_dir, { recursive: true, force: true });
});

describe("secret store durability", () => {
    it("fsyncs the temporary file and then the directory on every write", async () => {
        const store_path = join(scratch_dir, "nested", "project_secrets.json");
        const store = new SecretStore(store_path, backend);
        await store.load();
        await store.put("a.key", SecretValue.from_bytes(new Uint8Array(32)));

        const temp_syncs = observed.synced.filter((path) => path.endsWith(".tmp"));
        const directory_syncs = observed.synced.filter((path) => path === join(scratch_dir, "nested"));
        expect(temp_syncs).toHaveLength(1);
        expect(directory_syncs).toHaveLength(1);
        // The file was flushed before its directory entry was.
        expect(observed.synced.indexOf(temp_syncs[0] as string)).toBeLessThan(
            observed.synced.indexOf(directory_syncs[0] as string)
        );
    });

    it("leaves no temporary file behind", async () => {
        const store_path = join(scratch_dir, "project_secrets.json");
        const store = new SecretStore(store_path, backend);
        await store.load();
        await store.put("a.key", SecretValue.from_bytes(new Uint8Array(32)));
        expect(await readdir(scratch_dir)).toStrictEqual(["project_secrets.json"]);
    });
});

describe("a durable write that fails", () => {
    for (const step of ["write", "sync", "close", "rename"] as const) {
        it(`leaves no temporary file behind when the ${step} fails`, async () => {
            const path = join(scratch_dir, "project.secrets.json");
            observed.fail = step;
            await expect(write_file_durably(path, "{}", 0o600)).rejects.toThrow(/injected/u);
            observed.fail = null;
            expect(await readdir(scratch_dir)).toStrictEqual([]);
        });
    }
});
