// What the bench tool prints when a project's key file is damaged: the failure, never a key.
//
// V8's JSON.parse quotes the text around the character it stopped at, so a parse error from the
// 0600 file carries key characters. The tool prints every error's message on its `failed:` line.

import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";

import { afterEach, describe, expect, it, vi } from "vitest";

import { HEADLESS_SECRETS_FILE } from "../secret_store/headless_file_secrets";
import { ProjectStore } from "./project_store";
import { run_cli } from "./provision_cli";

const scratch: string[] = [];

afterEach(async () => {
    vi.restoreAllMocks();
    for (const directory of scratch.splice(0)) {
        await rm(directory, { recursive: true, force: true });
    }
});

/** Every run of `length` characters in `text`. */
const windows = (text: string, length: number): string[] =>
    Array.from({ length: Math.max(0, text.length - length + 1) }, (_, index) => text.slice(index, index + length));

describe("a damaged key file", () => {
    it("fails with the file's name and no key character on the failed: line", async () => {
        const directory = join(await mkdtemp(join(tmpdir(), "obduck-cli-")), "bench");
        scratch.push(directory);
        const store = await ProjectStore.create(directory, { espnow_channel: 6, name: "bench", secret_store: "headless-file" },
            { os_protected: null, allow_headless_file: true });
        store.add_gauge("gauge-1");
        await store.save();
        const key_text = store.broadcast_key.expose_base64();

        // The opening quote of the broadcast key's value is gone: JSON.parse stops on the key.
        const path = join(directory, HEADLESS_SECRETS_FILE);
        const original = await readFile(path, "utf8");
        const damaged = original.replace(`"${key_text}"`, `${key_text}"`);
        expect(damaged).not.toBe(original);
        await writeFile(path, damaged, { mode: 0o600 });

        const printed: string[] = [];
        vi.spyOn(process.stdout, "write").mockImplementation((chunk: string | Uint8Array) => {
            printed.push(String(chunk));
            return true;
        });
        const code = await run_cli(["replace", "--project", directory, "--name", "gauge-1"], () => {
            throw new Error("no port is opened");
        });
        const output = printed.join("");

        expect(code).toBe(1);
        expect(output).toContain(`failed: ${path} is not a secrets file this tool can read`);
        for (const window of windows(key_text, 6)) {
            expect(output).not.toContain(window);
        }
    });
});
