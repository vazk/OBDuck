// OS protected-secret store adapter.
//
// This directory is `secret_store/`, not `secrets/`, on purpose: the repository `.gitignore`
// excludes any path named `secrets/` so provisioning material can never be committed. That
// rule would silently swallow this source directory too. Do not rename it back.
//
// Step 6 requires that "project keys are stored through the selected OS-protected-store
// adapter" and that public project files hold references only. This module owns that
// boundary: it maps an opaque reference string to encrypted bytes and knows nothing about
// projects, devices, or roster structure. Choosing what a reference means is step 6's job.
//
// The ciphertext lives in a file under the Console's own application data directory, not in
// the project file, so a project file can be copied or shared without carrying key material.
// Encryption and decryption go through an injected backend; the shipped backend is Electron's
// `safeStorage` (see `safe_storage_backend.ts`), and injection is what lets this logic be
// unit-tested without an Electron runtime.

import { mkdir, readFile, rename, unlink, writeFile } from "node:fs/promises";
import { dirname, join } from "node:path";
import { SecretValue } from "./secret_value";

/** On-disk format marker. Bump `STORE_FORMAT_VERSION` if the envelope ever changes. */
export const STORE_FORMAT_ID = "obduck-console-secret-store";
export const STORE_FORMAT_VERSION = 1;

/** Owner-only file and directory modes. The contents are encrypted; this is belt and braces. */
const STORE_FILE_MODE = 0o600;
const STORE_DIR_MODE = 0o700;

/** References are written into public project files, so keep them boring and bounded. */
const REFERENCE_PATTERN = /^[A-Za-z0-9][A-Za-z0-9._:-]{0,127}$/;

/** The encryption primitive the store needs. Implemented by `safe_storage_backend.ts`. */
export interface EncryptionBackend {
    /** False when the OS refuses to provide a protected key — never fall back to plaintext. */
    is_available(): boolean;
    /** Human-readable identification of the backing store, for diagnostics only. */
    describe(): string;
    encrypt_string(plain_text: string): Buffer;
    decrypt_string(cipher_text: Buffer): string;
}

interface StoredEntry {
    ciphertext_base64: string;
    updated_at: string;
}

interface StoreDocument {
    format: string;
    version: number;
    entries: Record<string, StoredEntry>;
}

const empty_document = (): StoreDocument => {
    return { format: STORE_FORMAT_ID, version: STORE_FORMAT_VERSION, entries: {} };
};

/** Validate a reference before it can reach either a project file or the store index. */
export const is_valid_secret_reference = (reference: string): boolean => {
    return REFERENCE_PATTERN.test(reference);
};

export class SecretStore {
    readonly #store_file_path: string;
    readonly #backend: EncryptionBackend;
    #document: StoreDocument;
    #loaded: boolean;

    constructor(store_file_path: string, backend: EncryptionBackend) {
        this.#store_file_path = store_file_path;
        this.#backend = backend;
        this.#document = empty_document();
        this.#loaded = false;
    }

    get store_file_path(): string {
        return this.#store_file_path;
    }

    get backend_description(): string {
        return this.#backend.describe();
    }

    /** Read the store from disk. A missing file is an empty store, not an error. */
    async load(): Promise<void> {
        let raw_text: string;

        try {
            raw_text = await readFile(this.#store_file_path, "utf8");
        } catch (error: unknown) {
            if (is_missing_file_error(error)) {
                this.#document = empty_document();
                this.#loaded = true;
                return;
            }

            throw error;
        }

        const parsed = JSON.parse(raw_text) as StoreDocument;

        if (parsed.format !== STORE_FORMAT_ID) {
            throw new Error(`SecretStore: ${this.#store_file_path} is not an OBDuck secret store`);
        }

        if (parsed.version !== STORE_FORMAT_VERSION) {
            throw new Error(`SecretStore: unsupported store version ${String(parsed.version)}`);
        }

        this.#document = { format: parsed.format, version: parsed.version, entries: parsed.entries ?? {} };
        this.#loaded = true;
    }

    has(reference: string): boolean {
        this.#require_loaded();
        return Object.hasOwn(this.#document.entries, reference);
    }

    /** Every reference currently held, sorted. References are not secret; the values are. */
    list_references(): string[] {
        this.#require_loaded();
        return Object.keys(this.#document.entries).sort();
    }

    async put(reference: string, secret: SecretValue): Promise<void> {
        this.#require_loaded();
        this.#require_valid_reference(reference);
        this.#require_backend();

        const ciphertext = this.#backend.encrypt_string(secret.expose_base64());

        this.#document.entries[reference] = {
            ciphertext_base64: ciphertext.toString("base64"),
            updated_at: new Date().toISOString()
        };

        await this.#persist();
    }

    /** Returns null when the reference is unknown. A decryption failure throws. */
    async get(reference: string): Promise<SecretValue | null> {
        this.#require_loaded();

        const entry = this.#document.entries[reference];
        if (entry === undefined) {
            return null;
        }

        this.#require_backend();

        const ciphertext = Buffer.from(entry.ciphertext_base64, "base64");
        return SecretValue.from_base64(this.#backend.decrypt_string(ciphertext));
    }

    /** Returns false when there was nothing to remove. */
    async delete(reference: string): Promise<boolean> {
        this.#require_loaded();

        if (!Object.hasOwn(this.#document.entries, reference)) {
            return false;
        }

        delete this.#document.entries[reference];
        await this.#persist();
        return true;
    }

    /**
     * Write through a temporary file and rename, so an interrupted write cannot leave a
     * half-written store behind and lose every other key in it.
     */
    async #persist(): Promise<void> {
        const temp_path = `${this.#store_file_path}.tmp`;

        await mkdir(dirname(this.#store_file_path), { recursive: true, mode: STORE_DIR_MODE });
        await writeFile(temp_path, JSON.stringify(this.#document, null, 4), { mode: STORE_FILE_MODE });

        try {
            await rename(temp_path, this.#store_file_path);
        } catch (error: unknown) {
            await unlink(temp_path).catch(() => undefined);
            throw error;
        }
    }

    #require_loaded(): void {
        if (!this.#loaded) {
            throw new Error("SecretStore: call load() before using the store");
        }
    }

    #require_valid_reference(reference: string): void {
        if (!is_valid_secret_reference(reference)) {
            throw new Error(`SecretStore: rejected secret reference ${JSON.stringify(reference)}`);
        }
    }

    #require_backend(): void {
        if (!this.#backend.is_available()) {
            throw new Error(
                `SecretStore: ${this.#backend.describe()} reports no OS-protected encryption; refusing to continue`
            );
        }
    }
}

const is_missing_file_error = (error: unknown): boolean => {
    return typeof error === "object" && error !== null && (error as NodeJS.ErrnoException).code === "ENOENT";
};

/** Conventional store location inside a caller-supplied application data directory. */
export const default_store_file_path = (user_data_dir: string): string => {
    return join(user_data_dir, "secrets", "project_secrets.json");
};
