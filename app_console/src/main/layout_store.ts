// The project's layouts: every bundle installed on a Gauge, kept by its hash, and which bundle
// each Gauge was given, by its stable device ID (D-094, docs/17 § "Object transfer and layout
// install" step 7).
//
// It lives in the project directory beside `project.json`, in a folder of its own:
//
//   layouts/bundles/<sha256>.bin    the bundle's exact bytes, which the transfer's SHA-256 covers
//   layouts/bundles/<sha256>.json   what the bundle was compiled from: the bundle model, the
//                                   document's ID, name and revision, the profile and dictionary
//   layouts/assignments.json        per Gauge (stable device ID): the document assigned, the
//                                   bundle installed last, the ones before it, and a transfer the
//                                   Console began and has not seen finish
//
// A bundle holds no secret, so nothing here is protected; keys never come near it. Rollback is a
// reinstall (D-094 Q9): the previous bundle is read back from here and sent again.
//
// Production code encodes and never decodes a bundle (`../display_studio/compiler/encode.ts`).
// A kept bundle is trusted only when its bytes hash to its name and its model encodes to exactly
// those bytes again, so a file changed on disk is refused rather than sent.
//
// Every write goes to a temporary name in the same folder and is renamed into place, so a crash
// leaves the old file or the new one, never half of either. The assignments file is one file for
// every Gauge, so its read-change-write runs one at a time per project: two Gauges installing at
// once never write over each other's record. Only this process writes it (D-088).

import { createHash, randomBytes } from "node:crypto";
import { mkdir, readFile, rename, writeFile } from "node:fs/promises";
import { join, resolve } from "node:path";

import type { DisplayBundleModel } from "../display_studio/compiler/bundle_rules";
import { encode_display_bundle } from "../display_studio/compiler/encode";

export const LAYOUTS_DIRECTORY = "layouts";
export const KEPT_BUNDLE_META_FORMAT = "obduck-console-kept-bundle";
export const ASSIGNMENTS_FORMAT = "obduck-console-layout-assignments";
/** The kept-bundle description's version: 2 holds a format 2 bundle model (D-100). Version 1
 * held format 1's, which this Console no longer encodes, so it cannot prove such a bundle again
 * and refuses it; the layout is recompiled from its document instead. */
export const KEPT_BUNDLE_META_VERSION = 2;
/** How many earlier bundles an assignment remembers, newest first. */
export const MAX_ASSIGNMENT_HISTORY = 8;

const SHA256_HEX_PATTERN = /^[0-9a-f]{64}$/u;
const DEVICE_ID_HEX_PATTERN = /^[0-9a-f]{32}$/u;

/** The layout folder could not be read or written, or holds a file this Console refuses. */
export class LayoutStorageError extends Error {}

export interface LayoutDocumentRef {
    id: string;
    name: string;
    revision: number;
}

/** A bundle and what it was compiled from. */
export interface KeptBundle {
    sha256_hex: string;
    bytes: Uint8Array;
    model: DisplayBundleModel;
    document: LayoutDocumentRef;
    display_profile_id: string;
    dictionary_sha256_hex: string;
}

export interface InstalledLayout {
    sha256_hex: string;
    document: LayoutDocumentRef | null;
    installed_utc: string;
}

export interface LayoutAssignment {
    /** The document last installed or assigned to this Gauge. */
    document: LayoutDocumentRef | null;
    /** Newest first: the first is what the Console last saw active after an install. */
    installed: InstalledLayout[];
    /** A transfer the Console began on this Gauge and has not seen finish, so the next install of
     * the same bundle resumes it. */
    pending: { transaction_id_hex: string; sha256_hex: string } | null;
}

const hex_of = (bytes: Uint8Array): string => Buffer.from(bytes).toString("hex");

const bytes_of = (hex: string): Uint8Array => Uint8Array.from(Buffer.from(hex, "hex"));

const same = (left: Uint8Array, right: Uint8Array): boolean =>
    left.length === right.length && left.every((byte, index) => byte === right[index]);

export const sha256_hex_of = (bytes: Uint8Array): string => createHash("sha256").update(bytes).digest("hex");

export const is_sha256_hex = (value: string): boolean => SHA256_HEX_PATTERN.test(value);

/** The model as JSON: byte fields as hex, everything else as it is. */
const model_to_json = (model: DisplayBundleModel): Record<string, unknown> => ({
    ...model,
    target_device_id: hex_of(model.target_device_id),
    dictionary_sha256: hex_of(model.dictionary_sha256)
});

const model_from_json = (value: unknown): DisplayBundleModel => {
    const fields = value as Record<string, unknown> | null;
    if (fields === null || typeof fields !== "object" || typeof fields["target_device_id"] !== "string" ||
        typeof fields["dictionary_sha256"] !== "string" || !Array.isArray(fields["views"]) || !Array.isArray(fields["styles"])) {
        throw new LayoutStorageError("a kept bundle's model is not one this Console wrote");
    }
    return {
        ...(fields as unknown as DisplayBundleModel),
        target_device_id: bytes_of(fields["target_device_id"]),
        dictionary_sha256: bytes_of(fields["dictionary_sha256"])
    };
};

const document_ref_of = (value: unknown): LayoutDocumentRef | null => {
    const fields = value as Record<string, unknown> | null;
    if (fields === null || typeof fields !== "object" || typeof fields["id"] !== "string" ||
        typeof fields["name"] !== "string" || typeof fields["revision"] !== "number") {
        return null;
    }
    return { id: fields["id"], name: fields["name"], revision: fields["revision"] };
};

const empty_assignment = (): LayoutAssignment => ({ document: null, installed: [], pending: null });

const assignment_of = (value: unknown): LayoutAssignment => {
    const fields = value as Record<string, unknown> | null;
    if (fields === null || typeof fields !== "object") {
        return empty_assignment();
    }
    const installed = Array.isArray(fields["installed"]) ? fields["installed"] : [];
    const pending = fields["pending"] as Record<string, unknown> | null | undefined;
    return {
        document: document_ref_of(fields["document"]),
        installed: installed.flatMap((entry: unknown) => {
            const item = entry as Record<string, unknown> | null;
            if (item === null || typeof item !== "object" || typeof item["sha256_hex"] !== "string" || !is_sha256_hex(item["sha256_hex"])) {
                return [];
            }
            return [{
                sha256_hex: item["sha256_hex"],
                document: document_ref_of(item["document"]),
                installed_utc: typeof item["installed_utc"] === "string" ? item["installed_utc"] : ""
            }];
        }),
        pending: pending !== null && typeof pending === "object" && typeof pending["transaction_id_hex"] === "string" &&
            typeof pending["sha256_hex"] === "string" && /^[0-9a-f]{32}$/u.test(pending["transaction_id_hex"]) &&
            is_sha256_hex(pending["sha256_hex"])
            ? { transaction_id_hex: pending["transaction_id_hex"], sha256_hex: pending["sha256_hex"] }
            : null
    };
};

const write_whole = async (path: string, data: Uint8Array | string): Promise<void> => {
    const temporary = `${path}.${randomBytes(4).toString("hex")}.tmp`;
    await writeFile(temporary, data);
    await rename(temporary, path);
};

/** The last queued update of each project's assignments file, by its layouts directory. A
 * `LayoutStore` is made per call, so the queue is the module's, not the store's. */
const assignment_writes = new Map<string, Promise<void>>();

const storage_error = (what: string, error: unknown): LayoutStorageError =>
    error instanceof LayoutStorageError ? error : new LayoutStorageError(`${what}: ${error instanceof Error ? error.message : String(error)}`);

export class LayoutStore {
    readonly #directory: string;

    constructor(project_directory: string) {
        this.#directory = join(project_directory, LAYOUTS_DIRECTORY);
    }

    get directory(): string {
        return this.#directory;
    }

    #bundle_path(sha256_hex: string, extension: "bin" | "json"): string {
        if (!is_sha256_hex(sha256_hex)) {
            throw new LayoutStorageError("a bundle is named by its SHA-256, 64 lowercase hex digits");
        }
        return join(this.#directory, "bundles", `${sha256_hex}.${extension}`);
    }

    /** Keeps a bundle by its hash. Writing one already kept is a no-op. */
    async keep(bundle: KeptBundle): Promise<void> {
        if (sha256_hex_of(bundle.bytes) !== bundle.sha256_hex) {
            throw new LayoutStorageError("the bundle's bytes do not hash to the name it would be kept under");
        }
        try {
            await mkdir(join(this.#directory, "bundles"), { recursive: true });
            await write_whole(this.#bundle_path(bundle.sha256_hex, "bin"), bundle.bytes);
            await write_whole(this.#bundle_path(bundle.sha256_hex, "json"), `${JSON.stringify({
                format: KEPT_BUNDLE_META_FORMAT,
                version: KEPT_BUNDLE_META_VERSION,
                sha256_hex: bundle.sha256_hex,
                encoded_size: bundle.bytes.length,
                document: bundle.document,
                display_profile_id: bundle.display_profile_id,
                dictionary_sha256_hex: bundle.dictionary_sha256_hex,
                model: model_to_json(bundle.model)
            }, null, 2)}\n`);
        } catch (error: unknown) {
            throw storage_error(`the bundle could not be kept in ${this.#directory}`, error);
        }
    }

    /** A kept bundle, proven: its bytes hash to its name and its model encodes to those bytes. Null
     * when the project keeps no bundle by that hash. */
    async read(sha256_hex: string): Promise<KeptBundle | null> {
        let bytes: Uint8Array;
        let meta: Record<string, unknown>;
        try {
            bytes = Uint8Array.from(await readFile(this.#bundle_path(sha256_hex, "bin")));
            meta = JSON.parse(await readFile(this.#bundle_path(sha256_hex, "json"), "utf8")) as Record<string, unknown>;
        } catch (error: unknown) {
            if ((error as NodeJS.ErrnoException).code === "ENOENT") {
                return null;
            }
            throw storage_error(`the kept bundle ${sha256_hex} could not be read`, error);
        }
        if (meta["format"] === KEPT_BUNDLE_META_FORMAT && meta["version"] === 1) {
            throw new LayoutStorageError(
                `the kept bundle ${sha256_hex} is display bundle format 1, which this Console no longer sends: install its layout again from the document`
            );
        }
        if (meta["format"] !== KEPT_BUNDLE_META_FORMAT || meta["version"] !== KEPT_BUNDLE_META_VERSION) {
            throw new LayoutStorageError(`the kept bundle ${sha256_hex} is described in a format this Console does not read`);
        }
        if (sha256_hex_of(bytes) !== sha256_hex) {
            throw new LayoutStorageError(`the kept bundle ${sha256_hex} was changed on disk: its bytes hash to something else`);
        }
        const model = model_from_json(meta["model"]);
        const encoded = encode_display_bundle(model);
        if (!encoded.ok || !same(encoded.bytes, bytes)) {
            throw new LayoutStorageError(`the kept bundle ${sha256_hex} does not match the model kept beside it`);
        }
        return {
            sha256_hex,
            bytes,
            model,
            document: document_ref_of(meta["document"]) ?? { id: "", name: "", revision: 0 },
            display_profile_id: typeof meta["display_profile_id"] === "string" ? meta["display_profile_id"] : "",
            dictionary_sha256_hex: typeof meta["dictionary_sha256_hex"] === "string" ? meta["dictionary_sha256_hex"] : ""
        };
    }

    /** The document a kept bundle was compiled from, without proving the bundle; null when none. */
    async describe(sha256_hex: string): Promise<LayoutDocumentRef | null> {
        try {
            const meta = JSON.parse(await readFile(this.#bundle_path(sha256_hex, "json"), "utf8")) as Record<string, unknown>;
            return document_ref_of(meta["document"]);
        } catch {
            return null;
        }
    }

    async #read_assignments(): Promise<Record<string, LayoutAssignment>> {
        let text: string;
        try {
            text = await readFile(join(this.#directory, "assignments.json"), "utf8");
        } catch (error: unknown) {
            if ((error as NodeJS.ErrnoException).code === "ENOENT") {
                return {};
            }
            throw storage_error("the layout assignments could not be read", error);
        }
        let parsed: Record<string, unknown>;
        try {
            parsed = JSON.parse(text) as Record<string, unknown>;
        } catch (error: unknown) {
            throw storage_error("the layout assignments are not JSON", error);
        }
        if (parsed["format"] !== ASSIGNMENTS_FORMAT || parsed["version"] !== 1) {
            throw new LayoutStorageError("the layout assignments are in a format this Console does not read");
        }
        const gauges = (parsed["gauges"] ?? {}) as Record<string, unknown>;
        const result: Record<string, LayoutAssignment> = {};
        for (const [device_id_hex, value] of Object.entries(gauges)) {
            if (DEVICE_ID_HEX_PATTERN.test(device_id_hex)) {
                result[device_id_hex] = assignment_of(value);
            }
        }
        return result;
    }

    async assignment(device_id_hex: string): Promise<LayoutAssignment> {
        return (await this.#read_assignments())[device_id_hex] ?? empty_assignment();
    }

    /** Reads, changes and writes back one Gauge's assignment. Updates to one project's file run
     * one at a time, whichever store asks, so two Gauges installing at once never lose a record. */
    async update(device_id_hex: string, change: (assignment: LayoutAssignment) => LayoutAssignment): Promise<LayoutAssignment> {
        if (!DEVICE_ID_HEX_PATTERN.test(device_id_hex)) {
            throw new LayoutStorageError("a Gauge is named by its 16-byte stable device ID");
        }
        const key = resolve(this.#directory);
        const before = assignment_writes.get(key) ?? Promise.resolve();
        const run = before.then(() => this.#update(device_id_hex, change));
        const settled = run.then(() => undefined, () => undefined);
        assignment_writes.set(key, settled);
        void settled.then(() => {
            if (assignment_writes.get(key) === settled) {
                assignment_writes.delete(key);
            }
        });
        return run;
    }

    async #update(device_id_hex: string, change: (assignment: LayoutAssignment) => LayoutAssignment): Promise<LayoutAssignment> {
        const all = await this.#read_assignments();
        const next = change(all[device_id_hex] ?? empty_assignment());
        all[device_id_hex] = { ...next, installed: next.installed.slice(0, MAX_ASSIGNMENT_HISTORY) };
        try {
            await mkdir(this.#directory, { recursive: true });
            await write_whole(join(this.#directory, "assignments.json"),
                `${JSON.stringify({ format: ASSIGNMENTS_FORMAT, version: 1, gauges: all }, null, 2)}\n`);
        } catch (error: unknown) {
            throw storage_error("the layout assignments could not be written", error);
        }
        return all[device_id_hex];
    }
}

/** The assignment after the Gauge confirmed `installed` active: it heads the history, once. */
export const record_installed = (
    assignment: LayoutAssignment,
    installed: InstalledLayout
): LayoutAssignment => ({
    document: installed.document ?? assignment.document,
    installed: [installed, ...assignment.installed.filter((entry) => entry.sha256_hex !== installed.sha256_hex)],
    pending: null
});
