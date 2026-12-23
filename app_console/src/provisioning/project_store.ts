// The bench project on disk: its public description and its keys, kept apart.
//
// D-060 says step 5 provisions real keys from real random bytes, with nothing derivable from
// the repository. docs/17 says the public project document holds references, not raw keys.
// `MVP.md`'s project model puts the keys in a protected store. So this module writes two files
// into a directory that must not be inside a git work tree:
//
//   project.json          public: identifiers, revision, channel, the device records.
//                         Holds key references only, never a key.
//   project.secrets.json  the keys, base64, mode 0600, in a mode 0700 directory.
//
// `src/secret_store/SecretStore` is not used here even though it is the Console's secret
// store: it needs an EncryptionBackend, and the one that exists is Electron's safeStorage,
// which a command-line process does not have. A bench project is the one thing that isn't
// yet behind the OS store, and a stated, checkable path outside every repository is what it
// gets instead. The in-memory handling is still `SecretValue`, so a stray `console.log` or
// `JSON.stringify` of a key prints a redaction.
//
// The directory is named after what it holds, never `secrets/`: the repository's `.gitignore`
// rule for that name matches at any depth and silently hides any source directory using it.

import { randomBytes } from "node:crypto";
import { existsSync } from "node:fs";
import { chmod, mkdir, readFile, rename, writeFile } from "node:fs/promises";
import { dirname, join, resolve } from "node:path";

import { SecretValue } from "../secret_store/secret_value";

export const PROJECT_FORMAT = "obduck-bench-project";
export const PROJECT_VERSION = 1;
export const SECRETS_FORMAT = "obduck-bench-project-secrets";
export const SECRETS_VERSION = 1;

export const PROJECT_FILE = "project.json";
export const SECRETS_FILE = "project.secrets.json";

export const ID_BYTES = 16;
export const KEY_BYTES = 32;

/** The reference a device record uses for the one key every device shares. */
export const BROADCAST_KEY_REF = "broadcast";

const DIRECTORY_MODE = 0o700;
const SECRETS_MODE = 0o600;

/** A record of what a transaction was doing, so a re-run of the tool can resume it. */
export interface PendingTransaction {
    transaction_id_hex: string;
    manifest_sha256_hex: string;
}

export interface DeviceRecord {
    name: string;
    role: "hub" | "gauge" | "bridge";
    device_id_hex: string;
    /** Observed from the device's Hello, recorded so the Hub's roster can name it. */
    factory_mac_hex: string | null;
    hardware: string | null;
    pair_root_ref: string | null;
    provisioned_revision: number | null;
    pending_transaction: PendingTransaction | null;
}

export interface ProjectDocument {
    format: string;
    version: number;
    project_id_hex: string;
    project_revision: number;
    hub_device_id_hex: string;
    espnow_channel: number;
    devices: DeviceRecord[];
}

interface SecretsDocument {
    format: string;
    version: number;
    keys: Record<string, string>;
}

export const hex_of = (bytes: Uint8Array): string => Buffer.from(bytes).toString("hex");

export const bytes_of_hex = (hex: string): Uint8Array => Uint8Array.from(Buffer.from(hex, "hex"));

const random_hex = (length: number): string => randomBytes(length).toString("hex");

/**
 * Refuses a directory inside any git work tree. Secrets belong outside repositories, this one
 * first of all. The check walks up from the first existing ancestor, because the directory may
 * not exist yet.
 */
export const assert_outside_any_repository = (directory: string): void => {
    let current = resolve(directory);
    while (true) {
        if (existsSync(join(current, ".git"))) {
            throw new Error(
                `refusing to keep a bench project under ${current}, which is a git work tree; ` +
                    `put it somewhere no commit can reach, such as ~/.obduck/bench`
            );
        }
        const parent = dirname(current);
        if (parent === current) {
            return;
        }
        current = parent;
    }
};

/** One project: its public description, its keys, and where they live. */
export class ProjectStore {
    readonly directory: string;
    readonly #document: ProjectDocument;
    readonly #keys: Map<string, SecretValue>;

    private constructor(directory: string, document: ProjectDocument, keys: Map<string, SecretValue>) {
        this.directory = directory;
        this.#document = document;
        this.#keys = keys;
    }

    get document(): Readonly<ProjectDocument> {
        return this.#document;
    }

    static async create(directory: string, espnow_channel: number): Promise<ProjectStore> {
        const root = resolve(directory);
        assert_outside_any_repository(root);
        if (existsSync(join(root, PROJECT_FILE))) {
            throw new Error(`${join(root, PROJECT_FILE)} already exists; refusing to overwrite a project`);
        }
        if (!Number.isInteger(espnow_channel) || espnow_channel < 1 || espnow_channel > 11) {
            throw new RangeError("espnow_channel must be 1 to 11");
        }

        const keys = new Map<string, SecretValue>();
        keys.set(BROADCAST_KEY_REF, SecretValue.from_bytes(randomBytes(KEY_BYTES)));

        const document: ProjectDocument = {
            format: PROJECT_FORMAT,
            version: PROJECT_VERSION,
            project_id_hex: random_hex(ID_BYTES),
            project_revision: 1,
            hub_device_id_hex: random_hex(ID_BYTES),
            espnow_channel,
            devices: []
        };
        const store = new ProjectStore(root, document, keys);
        await mkdir(root, { recursive: true, mode: DIRECTORY_MODE });
        await chmod(root, DIRECTORY_MODE);
        await store.save();
        return store;
    }

    static async open(directory: string): Promise<ProjectStore> {
        const root = resolve(directory);
        assert_outside_any_repository(root);

        const project = JSON.parse(await readFile(join(root, PROJECT_FILE), "utf8")) as ProjectDocument;
        if (project.format !== PROJECT_FORMAT || project.version !== PROJECT_VERSION) {
            throw new Error(`${join(root, PROJECT_FILE)} is not a project this tool understands`);
        }

        const secrets = JSON.parse(await readFile(join(root, SECRETS_FILE), "utf8")) as SecretsDocument;
        if (secrets.format !== SECRETS_FORMAT || secrets.version !== SECRETS_VERSION) {
            throw new Error(`${join(root, SECRETS_FILE)} is not a secrets file this tool understands`);
        }

        const keys = new Map<string, SecretValue>();
        for (const [reference, encoded] of Object.entries(secrets.keys)) {
            keys.set(reference, SecretValue.from_base64(encoded));
        }
        return new ProjectStore(root, project, keys);
    }

    /** Hub device ID, reserved at creation so Gauges can be provisioned first (docs/17). */
    get hub_device_id(): Uint8Array {
        return bytes_of_hex(this.#document.hub_device_id_hex);
    }

    get project_id(): Uint8Array {
        return bytes_of_hex(this.#document.project_id_hex);
    }

    get revision(): number {
        return this.#document.project_revision;
    }

    get broadcast_key(): SecretValue {
        return this.#require_key(BROADCAST_KEY_REF);
    }

    /** The device's record, or null when this name has never been provisioned. */
    device(name: string): DeviceRecord | null {
        return this.#document.devices.find((device) => device.name === name) ?? null;
    }

    gauges(): DeviceRecord[] {
        return this.#document.devices.filter((device) => device.role === "gauge");
    }

    pair_root_of(record: DeviceRecord): SecretValue {
        if (record.pair_root_ref === null) {
            throw new Error(`${record.name} has no pair root`);
        }
        return this.#require_key(record.pair_root_ref);
    }

    /**
     * The Gauge's record, created with a random stable ID and pair root on first use. A new
     * Gauge changes the project, so it bumps the revision (the Hub's roster gains an entry and
     * the Hub needs re-provisioning at that revision).
     */
    gauge(name: string): DeviceRecord {
        const existing = this.device(name);
        if (existing !== null) {
            if (existing.role !== "gauge") {
                throw new Error(`${name} is a ${existing.role}, not a Gauge`);
            }
            return existing;
        }
        const reference = `pair_root:${name}`;
        this.#keys.set(reference, SecretValue.from_bytes(randomBytes(KEY_BYTES)));
        const record: DeviceRecord = {
            name,
            role: "gauge",
            device_id_hex: random_hex(ID_BYTES),
            factory_mac_hex: null,
            hardware: null,
            pair_root_ref: reference,
            provisioned_revision: null,
            pending_transaction: null
        };
        this.#document.devices.push(record);
        this.#document.project_revision += 1;
        return record;
    }

    /**
     * A receive-only Bridge's record (D-069), created with a random stable ID on first use. It
     * gets no pair root, and it does not bump the revision: the Hub's roster does not list a
     * Bridge, so adding one changes nothing another device holds. It is provisioned at the
     * project's current revision.
     */
    bridge(name: string): DeviceRecord {
        const existing = this.device(name);
        if (existing !== null) {
            if (existing.role !== "bridge") {
                throw new Error(`${name} is a ${existing.role}, not a Bridge`);
            }
            return existing;
        }
        let device_id_hex = random_hex(ID_BYTES);
        while (device_id_hex === this.#document.hub_device_id_hex) {
            device_id_hex = random_hex(ID_BYTES);
        }
        const record: DeviceRecord = {
            name,
            role: "bridge",
            device_id_hex,
            factory_mac_hex: null,
            hardware: null,
            pair_root_ref: null,
            provisioned_revision: null,
            pending_transaction: null
        };
        this.#document.devices.push(record);
        return record;
    }

    hub_record(): DeviceRecord {
        const existing = this.device("hub");
        if (existing !== null) {
            return existing;
        }
        const record: DeviceRecord = {
            name: "hub",
            role: "hub",
            device_id_hex: this.#document.hub_device_id_hex,
            factory_mac_hex: null,
            hardware: null,
            pair_root_ref: null,
            provisioned_revision: null,
            pending_transaction: null
        };
        this.#document.devices.push(record);
        return record;
    }

    /** Writes both files. Keys only ever go to the 0600 file. */
    async save(): Promise<void> {
        const secrets: SecretsDocument = {
            format: SECRETS_FORMAT,
            version: SECRETS_VERSION,
            keys: Object.fromEntries(
                Array.from(this.#keys.entries()).map(([reference, value]) => [reference, value.expose_base64()])
            )
        };
        const project_path = join(this.directory, PROJECT_FILE);
        const secrets_path = join(this.directory, SECRETS_FILE);

        const project_temp = `${project_path}.tmp`;
        await writeFile(project_temp, JSON.stringify(this.#document, null, 2), { mode: 0o644 });
        await rename(project_temp, project_path);

        const secrets_temp = `${secrets_path}.tmp`;
        await writeFile(secrets_temp, JSON.stringify(secrets, null, 2), { mode: SECRETS_MODE });
        await chmod(secrets_temp, SECRETS_MODE);
        await rename(secrets_temp, secrets_path);
        await chmod(secrets_path, SECRETS_MODE);
    }

    #require_key(reference: string): SecretValue {
        const value = this.#keys.get(reference);
        if (value === undefined) {
            throw new Error(`the secrets file has no key for ${reference}`);
        }
        return value;
    }
}
