// The project's layout assignments: two Gauges' installs writing at once never lose each other's
// record, whichever `LayoutStore` each holds.

import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";

import { afterEach, beforeEach, describe, expect, it } from "vitest";

import { compile_display_bundle } from "../display_studio/compiler/encode";
import { create_display_document, single_channel_widget } from "../display_studio/domain/defaults";
import { DISPLAY_PROFILE_IDS } from "../display_studio/domain/profiles";
import { LAYOUTS_DIRECTORY, LayoutStore, sha256_hex_of } from "./layout_store";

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

describe("LayoutStore.keep and read", () => {
    const compiled = () => {
        const base = create_display_document({ id: "road", name: "Road", display_profile_id: DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300 });
        const widget = single_channel_widget({
            id: "rpm", kind: "dial", label: "RPM", signal_name: "engine_rpm", source_unit: "rpm",
            scale: { minimum: 0, maximum: 8000, decimals: 0, dirty_epsilon: 25 }, bounds: { x: 0, y: 0, width: 466, height: 466 }
        });
        const result = compile_display_bundle(
            { ...base, views: [{ ...base.views[0]!, widgets: [{ ...widget, channels: [{ ...widget.channels[0]!, warn_hi: 7000 }] }] }] },
            {
                signals: [{ name: "engine_rpm", unit: "rpm", type: "f32" }],
                target: { device_id: new Uint8Array(16).fill(0xc0), hardware: "waveshare-amoled-143", dictionary_sha256: new Uint8Array(32).fill(0xd7) }
            }
        );
        if (!result.ok) {
            throw new Error("the document must compile");
        }
        return result;
    };
    const document = { id: "road", name: "Road", revision: 1 };

    it("keeps a format 2 bundle and proves it again: its model encodes to its bytes", async () => {
        const { bytes, model } = compiled();
        const sha256_hex = sha256_hex_of(bytes);
        const store = new LayoutStore(scratch);
        await store.keep({ sha256_hex, bytes, model, document, display_profile_id: "p", dictionary_sha256_hex: "d" });
        const kept = await store.read(sha256_hex);
        expect(kept?.model).toStrictEqual(model);
        expect(kept?.bytes).toStrictEqual(bytes);
    });

    it("refuses a bundle kept in format 1, which this Console no longer sends", async () => {
        const { bytes, model } = compiled();
        const sha256_hex = sha256_hex_of(bytes);
        const store = new LayoutStore(scratch);
        await store.keep({ sha256_hex, bytes, model, document, display_profile_id: "p", dictionary_sha256_hex: "d" });
        const path = join(scratch, LAYOUTS_DIRECTORY, "bundles", `${sha256_hex}.json`);
        const meta = JSON.parse(await readFile(path, "utf8")) as Record<string, unknown>;
        await writeFile(path, JSON.stringify({ ...meta, version: 1 }));
        await expect(store.read(sha256_hex)).rejects.toThrow(/format 1, which this Console no longer sends/u);
        expect(await store.describe(sha256_hex)).toStrictEqual(document);
    });
});
