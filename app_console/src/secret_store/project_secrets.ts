// Where one project's keys live: the seam between a project document and a secret store.
//
// A project document names its keys by reference and never holds one (docs/17). This module
// is what turns those references into `SecretValue`s and back, and it has two adapters:
//
//   OsProtectedProjectSecrets   the Console's. The values go through `SecretStore`, whose
//                               ciphertext is made by the OS-protected key (Electron's
//                               `safeStorage`). Step 6's "selected OS-protected-store adapter".
//   HeadlessFileSecrets         the headless CLI's and the tests'. A 0600 JSON file of base64
//                               keys beside the project file, in `headless_file_secrets.ts`.
//                               It is not OS protection and is named so it cannot pass for it.
//
// The project document records which adapter holds its keys, so a project opened in a process
// that lacks that adapter fails with a reason instead of quietly reading nothing.

import { createHash } from "node:crypto";

import type { SecretStore } from "./secret_store";
import type { SecretValue } from "./secret_value";

/** Which adapter a project's keys are in. Written into the public project file. */
export type SecretStoreKind = "os-protected" | "headless-file";

/** One project's keys. Every value crosses this boundary as a `SecretValue`. */
export interface ProjectSecrets {
    readonly kind: SecretStoreKind;
    /** Diagnostics only: which store answered. Never a value. */
    describe(): string;
    /** Every named reference's value. Throws, naming the reference, when one is missing. */
    read_all(references: readonly string[]): Promise<Map<string, SecretValue>>;
    /** Stores every value, overwriting a reference that already exists. */
    write_all(values: ReadonlyMap<string, SecretValue>): Promise<void>;
    /** Removes every reference of this project that is not in `keep`. */
    remove_all_except(keep: ReadonlySet<string>): Promise<void>;
}

/** Thrown when a reference the project file names has no value in its store. */
export class MissingSecretError extends Error {
    readonly reference: string;

    constructor(reference: string, store: string) {
        super(`${store} holds no key for ${reference}`);
        this.reference = reference;
    }
}

const NAMESPACE_PREFIX = "obduck.project.";

/**
 * The store's reference for one project reference. `SecretStore` is one file for every project
 * the Console has, so each project gets a namespace, its project ID. Inside it the project's
 * own reference is hashed: references written by the bench tool carry device names, which the
 * store's reference pattern need not accept, and the store needs only to find them again.
 */
export const os_store_reference = (project_id_hex: string, reference: string): string => {
    const digest = createHash("sha256").update(reference, "utf8").digest("hex").slice(0, 32);
    return `${NAMESPACE_PREFIX}${project_id_hex}.${digest}`;
};

/** The Console's adapter: one project's slice of the OS-protected `SecretStore`. */
export class OsProtectedProjectSecrets implements ProjectSecrets {
    readonly kind: SecretStoreKind = "os-protected";
    readonly #store: SecretStore;
    readonly #project_id_hex: string;

    /** `store` must already be loaded. */
    constructor(store: SecretStore, project_id_hex: string) {
        if (!/^[0-9a-f]{32}$/u.test(project_id_hex)) {
            throw new RangeError("project_id_hex must be 32 lowercase hex characters");
        }
        this.#store = store;
        this.#project_id_hex = project_id_hex;
    }

    describe(): string {
        return this.#store.backend_description;
    }

    async read_all(references: readonly string[]): Promise<Map<string, SecretValue>> {
        const values = new Map<string, SecretValue>();
        for (const reference of references) {
            const value = await this.#store.get(os_store_reference(this.#project_id_hex, reference));
            if (value === null) {
                throw new MissingSecretError(reference, this.describe());
            }
            values.set(reference, value);
        }
        return values;
    }

    async write_all(values: ReadonlyMap<string, SecretValue>): Promise<void> {
        for (const [reference, value] of values) {
            await this.#store.put(os_store_reference(this.#project_id_hex, reference), value);
        }
    }

    async remove_all_except(keep: ReadonlySet<string>): Promise<void> {
        const kept = new Set(Array.from(keep, (reference) => os_store_reference(this.#project_id_hex, reference)));
        const namespace = `${NAMESPACE_PREFIX}${this.#project_id_hex}.`;
        for (const stored of this.#store.list_references()) {
            if (stored.startsWith(namespace) && !kept.has(stored)) {
                await this.#store.delete(stored);
            }
        }
    }
}
