// The project's layout assignments: two Gauges' installs writing at once never lose each other's
// record, whichever `LayoutStore` each holds.

import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";

import { afterEach, beforeEach, describe, expect, it } from "vitest";

import { LayoutStore } from "./layout_store";

let scratch = "";

beforeEach(async () => {
    scratch = await mkdtemp(join(tmpdir(), "obduck-layouts-"));
});

afterEach(async () => {
    await rm(scratch, { recursive: true, force: true });
});

const pending = (byte: string): { transaction_id_hex: string; sha256_hex: string } =>
    ({ transaction_id_hex: byte.repeat(16), sha256_hex: byte.repeat(32) });

describe("LayoutStore.update", () => {
    it("serialises read-change-write, so two Gauges' updates at once both land", async () => {
        const ids = ["11", "22", "33", "44", "55", "66"].map((byte) => byte.repeat(16));
        // One store per install, as the main process makes them.
        await Promise.all(ids.map((id, index) => new LayoutStore(scratch).update(id, (current) => ({
            ...current,
            pending: pending(String(index + 1).repeat(2))
        }))));
        const store = new LayoutStore(scratch);
        for (const [index, id] of ids.entries()) {
            expect((await store.assignment(id)).pending).toStrictEqual(pending(String(index + 1).repeat(2)));
        }
    });

    it("lets a failed change leave the next one free to run", async () => {
        const store = new LayoutStore(scratch);
        const failed = store.update("11".repeat(16), () => {
            throw new Error("the change failed");
        });
        const next = store.update("22".repeat(16), (current) => ({ ...current, pending: pending("aa") }));
        await expect(failed).rejects.toThrow("the change failed");
        expect((await next).pending).toStrictEqual(pending("aa"));
    });
});
