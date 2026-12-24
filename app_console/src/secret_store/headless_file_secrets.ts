// The headless adapter: a project's keys in a 0600 file beside its project file.
//
// NOT OS-protected. It exists for the one process that has no OS-protected store to call,
// the bench tool `provision_cli` running under plain Node (D-060), and for tests. The Electron
// Console never constructs it except to migrate a project out of it
// (`../provisioning/project_store.ts`, `migrate_to_os_protected`).
//
// The format is the one the step-5 bench project already uses, so a bench project keeps
// working with the tool unchanged: `project.secrets.json`, base64 values keyed by the project
// file's own references, mode 0600 in a 0700 directory, outside every git work tree.

import { readFile, unlink } from "node:fs/promises";
import { join } from "node:path";

import { write_file_durably } from "./durable_file";
import { MissingSecretError } from "./project_secrets";
import type { ProjectSecrets, SecretStoreKind } from "./project_secrets";
import { SecretValue } from "./secret_value";

export const HEADLESS_SECRETS_FILE = "project.secrets.json";
export const HEADLESS_SECRETS_FORMAT = "obduck-bench-project-secrets";
export const HEADLESS_SECRETS_VERSION = 1;

const HEADLESS_SECRETS_MODE = 0o600;

interface HeadlessSecretsDocument {
    format: string;
    version: number;
    keys: Record<string, string>;
}

/** The 0600 file is not one this tool reads. Its message names the file, never what it holds. */
export class SecretsFileFormatError extends Error {}

const is_missing_file_error = (error: unknown): boolean =>
    typeof error === "object" && error !== null && (error as NodeJS.ErrnoException).code === "ENOENT";

export class HeadlessFileSecrets implements ProjectSecrets {
    readonly kind: SecretStoreKind = "headless-file";
    readonly path: string;

    constructor(project_directory: string) {
        this.path = join(project_directory, HEADLESS_SECRETS_FILE);
    }

    describe(): string {
        return `headless-file(${this.path}, 0600, not OS-protected)`;
    }

    async read_all(references: readonly string[]): Promise<Map<string, SecretValue>> {
        const document = await this.#read();
        const values = new Map<string, SecretValue>();
        for (const reference of references) {
            const encoded = document.keys[reference];
            if (encoded === undefined) {
                throw new MissingSecretError(reference, this.describe());
            }
            values.set(reference, SecretValue.from_base64(encoded));
        }
        return values;
    }

    async write_all(values: ReadonlyMap<string, SecretValue>): Promise<void> {
        const document = await this.#read();
        for (const [reference, value] of values) {
            document.keys[reference] = value.expose_base64();
        }
        await this.#write(document);
    }

    async remove_all_except(keep: ReadonlySet<string>): Promise<void> {
        const document = await this.#read();
        const kept = Object.fromEntries(Object.entries(document.keys).filter(([reference]) => keep.has(reference)));
        if (Object.keys(kept).length !== Object.keys(document.keys).length) {
            await this.#write({ ...document, keys: kept });
        }
    }

    /** Deletes the file. Used once its keys are safely in the OS-protected store. */
    async delete_file(): Promise<void> {
        await unlink(this.path).catch((error: unknown) => {
            if (!is_missing_file_error(error)) {
                throw error;
            }
        });
    }

    async exists(): Promise<boolean> {
        try {
            await readFile(this.path);
            return true;
        } catch (error: unknown) {
            if (is_missing_file_error(error)) {
                return false;
            }
            throw error;
        }
    }

    async #read(): Promise<HeadlessSecretsDocument> {
        let text: string;
        try {
            text = await readFile(this.path, "utf8");
        } catch (error: unknown) {
            if (is_missing_file_error(error)) {
                return { format: HEADLESS_SECRETS_FORMAT, version: HEADLESS_SECRETS_VERSION, keys: {} };
            }
            throw error;
        }
        // V8's parse error quotes the text around where it stopped, which here is key material,
        // and every caller's message reaches a log line. So it is replaced, never wrapped.
        let parsed: unknown;
        try {
            parsed = JSON.parse(text);
        } catch {
            throw new SecretsFileFormatError(`${this.path} is not a secrets file this tool can read: it is not JSON`);
        }
        const document = parsed as Partial<HeadlessSecretsDocument> | null;
        if (document === null || typeof document !== "object" ||
            document.format !== HEADLESS_SECRETS_FORMAT || document.version !== HEADLESS_SECRETS_VERSION) {
            throw new SecretsFileFormatError(`${this.path} is not a secrets file this tool understands`);
        }
        const keys = document.keys;
        if (keys === null || typeof keys !== "object" || Array.isArray(keys)) {
            throw new SecretsFileFormatError(`${this.path} is not a secrets file this tool can read: it holds no key table`);
        }
        for (const [reference, value] of Object.entries(keys)) {
            if (typeof value !== "string") {
                // Names the reference, never the value.
                throw new SecretsFileFormatError(`${this.path} is not a secrets file this tool can read: ${reference} is not text`);
            }
        }
        return { format: document.format, version: document.version, keys: { ...(keys as Record<string, string>) } };
    }

    async #write(document: HeadlessSecretsDocument): Promise<void> {
        await write_file_durably(this.path, JSON.stringify(document, null, 2), HEADLESS_SECRETS_MODE);
    }
}
