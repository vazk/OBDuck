// A project on disk: its public description in `project.json`, its keys behind a reference.
//
// docs/17 § Provisioning bundle and transaction: the public project document holds identifiers,
// the revision, the channel and the device records, and names each key by an opaque reference;
// the protected Console store holds the values. Step 6's exit: "Public project files contain
// only secret references; project keys are stored through the selected OS-protected-store
// adapter and never appear in logs."
//
// So this module writes exactly one file, `project.json`, and hands every key to a
// `ProjectSecrets` adapter (`../secret_store/project_secrets.ts`). The document records which
// adapter that is:
//
//   os-protected    the Electron Console's: `SecretStore` over `safeStorage`.
//   headless-file   the bench tool's and the tests': a 0600 file beside project.json. Not OS
//                   protection; `migrate_to_os_protected` moves a project out of it.
//
// In memory every key is a `SecretValue`, so a stray `console.log` or `JSON.stringify` of one
// prints a redaction.
//
// What else the document carries, and why:
//
//   console_id_hex      D-084 (4): the Console's 16-byte `sender_id`, made with the project.
//   logical_address     D-084 (1): a Gauge's one-byte radio address, 0x20 upward, assigned
//                       here, never shared by two Gauges in the project.
//   project_revision    bumped by every add, replace and remove that changes what another
//                       device holds (MVP step 6), and by recording a Gauge's factory MAC,
//                       which changes the Hub's roster (D-086 (6)). Adding a Bridge changes
//                       nothing any other device holds and does not bump it (D-069).
//   required_revision   per device: the revision at which its own bundle last changed. A
//                       device whose provisioned revision is below it needs provisioning.
//   roster_fingerprint  the Hub's: which roster its bundle carried, computed from the entries
//                       that bundle was built from, so a Gauge whose MAC entered the roster
//                       while the Hub's transaction ran still shows the Hub as needing it.
//   display_brightness_percent
//                       D-101: the one level every Gauge of the project shows, 20 to 100, or
//                       null for unset, when each Gauge keeps its built-in level. The Console
//                       writes it into every display bundle it compiles for the project's
//                       Gauges. It is in no provisioning bundle, so changing it moves no
//                       revision; a Gauge takes it at its next layout install.
//
// Removing or replacing a unit rotates the broadcast key (D-084 (3), D-086 (1)): the outgoing
// unit still holds the old one, and the rotation is what keeps it from joining a later revision.
//
// Format 1, the step-5 bench project, is read and upgraded in memory; the first save writes
// format 2 and keeps the original as `project.v1.json`. Upgrading assigns addresses to the
// Gauges it already holds, and since their bundles carried none, bumps the revision and marks
// them and the Hub as needing provisioning.
//
// `display_brightness_percent` came later, within format 2: a format 2 file without it reads as
// unset, and every save writes it. It is additive, and its absence has one meaning, so it takes
// no new format: a Console that predates it still opens the file, keeps the field when it saves
// (it copies fields it does not know), and compiles bundles with the level unset. A value present
// and out of range is refused, as every other malformed field is.
//
// The directory must not be inside a git work tree. A project directory is named after what it
// holds, never `secrets/`: the repository's `.gitignore` rule for that name matches at any depth.

import { createHash, randomBytes } from "node:crypto";
import { existsSync } from "node:fs";
import { chmod, mkdir, readFile } from "node:fs/promises";
import { basename, dirname, join, resolve } from "node:path";

import { BRIGHTNESS_PERCENT, brightness_percent_valid } from "../display_studio/compiler/bundle_rules";
import { write_file_durably } from "../secret_store/durable_file";
import { HeadlessFileSecrets } from "../secret_store/headless_file_secrets";
import { OsProtectedProjectSecrets } from "../secret_store/project_secrets";
import type { ProjectSecrets, SecretStoreKind } from "../secret_store/project_secrets";
import type { SecretStore } from "../secret_store/secret_store";
import { SecretValue } from "../secret_store/secret_value";

export const PROJECT_FORMAT = "obduck-project";
export const PROJECT_VERSION = 2;
/** The step-5 bench format, read and upgraded. */
export const PROJECT_FORMAT_V1 = "obduck-bench-project";

export const PROJECT_FILE = "project.json";
export const PROJECT_V1_BACKUP_FILE = "project.v1.json";

export const ID_BYTES = 16;
export const KEY_BYTES = 32;

/** D-084: the Console assigns a Gauge's logical address from 0x20; the C class ends at 0x3F. */
export const GAUGE_ADDRESS_FIRST = 0x20;
export const GAUGE_ADDRESS_LAST = 0x3f;
/** A Hub's roster holds at most eight Gauges (`provisioning.options`). */
export const MAX_GAUGES = 8;

export const ESPNOW_CHANNEL_MIN = 1;
export const ESPNOW_CHANNEL_MAX = 11;

const MAX_NAME_CHARS = 64;
const DIRECTORY_MODE = 0o700;
const PROJECT_FILE_MODE = 0o644;
const HUB_RECORD_NAME = "hub";

export type DeviceRoleName = "hub" | "gauge" | "bridge";

/** What a transaction was doing, so the next run can resume it. */
export interface PendingTransaction {
    transaction_id_hex: string;
    manifest_sha256_hex: string;
}

export interface DeviceRecord {
    name: string;
    role: DeviceRoleName;
    device_id_hex: string;
    /** Observed from the device's Hello, recorded so the Hub's roster can name it. */
    factory_mac_hex: string | null;
    hardware: string | null;
    /** A Gauge's, 0x20 to 0x3F (D-084). Null for the Hub and a Bridge. */
    logical_address: number | null;
    pair_root_ref: string | null;
    provisioned_revision: number | null;
    /** The revision at which this device's bundle last changed. */
    required_revision: number;
    /** The Hub's only: the roster it was last provisioned with. */
    roster_fingerprint: string | null;
    pending_transaction: PendingTransaction | null;
}

export interface ProjectDocument {
    format: string;
    version: number;
    name: string;
    project_id_hex: string;
    /** D-084: this project's Console ID, the `sender_id` of everything the Console sends. */
    console_id_hex: string;
    project_revision: number;
    hub_device_id_hex: string;
    espnow_channel: number;
    secret_store: SecretStoreKind;
    broadcast_key_ref: string;
    devices: DeviceRecord[];
    /** D-101: 20 to 100 %, or null for unset, when every Gauge keeps its built-in level. A
     * format 2 file written before the field existed reads as null. */
    display_brightness_percent: number | null;
}

// --- errors a caller can tell apart ---------------------------------------------------------

export class ProjectExistsError extends Error {}
export class ProjectNotFoundError extends Error {}
export class ProjectFormatError extends Error {}
export class InsideRepositoryError extends Error {}
/** The record operation conflicts with what the project holds: a name taken, a wrong role, a full roster. */
export class RecordConflictError extends Error {}
/** The project's keys are in an adapter this process does not have. */
export class SecretBackendUnavailableError extends Error {
    readonly kind: SecretStoreKind;

    constructor(kind: SecretStoreKind, message: string) {
        super(message);
        this.kind = kind;
    }
}

/** Which adapters this process can reach. */
export interface SecretBackends {
    /** The OS-protected `SecretStore`, already loaded. Null in a process without one. */
    os_protected: SecretStore | null;
    /** True only for the headless CLI and the tests: permits the unprotected 0600 file. */
    allow_headless_file: boolean;
}

export const hex_of = (bytes: Uint8Array): string => Buffer.from(bytes).toString("hex");

export const bytes_of_hex = (hex: string): Uint8Array => Uint8Array.from(Buffer.from(hex, "hex"));

const random_hex = (length: number): string => randomBytes(length).toString("hex");

const pair_root_ref_for = (device_id_hex: string): string => `pair_root:${device_id_hex}`;

const broadcast_ref_for = (revision: number): string => `broadcast:${String(revision)}`;

/** What a roster fingerprint covers of one entry: public data only, never a pair root. */
export type RosterIdentity = Pick<DeviceRecord, "device_id_hex" | "factory_mac_hex" | "logical_address">;

/** Identifies a roster, in its order, as a Hub's bundle carries it. */
export const roster_fingerprint_of = (entries: readonly RosterIdentity[]): string => {
    const fields = entries.map((entry) => [entry.device_id_hex, entry.factory_mac_hex, entry.logical_address]);
    return createHash("sha256").update(JSON.stringify(fields)).digest("hex");
};

/**
 * Refuses a directory inside any git work tree. Project files belong outside repositories,
 * this one first of all. The check walks up from the given path, which need not exist yet.
 */
export const assert_outside_any_repository = (directory: string): void => {
    let current = resolve(directory);
    while (true) {
        if (existsSync(join(current, ".git"))) {
            throw new InsideRepositoryError(
                `refusing to keep a project under ${current}, which is a git work tree; ` +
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

const secrets_for = (
    kind: SecretStoreKind,
    directory: string,
    project_id_hex: string,
    backends: SecretBackends
): ProjectSecrets => {
    if (kind === "os-protected") {
        if (backends.os_protected === null) {
            throw new SecretBackendUnavailableError(
                kind,
                "this project's keys are in the Console's OS-protected store, which this process " +
                    "cannot reach; open it in the Console"
            );
        }
        return new OsProtectedProjectSecrets(backends.os_protected, project_id_hex);
    }
    if (!backends.allow_headless_file) {
        throw new SecretBackendUnavailableError(
            kind,
            "this project's keys are in a 0600 file, not the OS-protected store; migrate it first"
        );
    }
    return new HeadlessFileSecrets(directory);
};

const require_name = (name: string): void => {
    if (name.length === 0 || name.length > MAX_NAME_CHARS || !/^[\x20-\x7e]+$/u.test(name) || name.trim() !== name) {
        throw new RecordConflictError(
            `a device name is 1 to ${String(MAX_NAME_CHARS)} printable ASCII characters with no outer spaces`
        );
    }
};

/** Whether `value` is a project's display brightness: null for unset, or 20 to 100 (D-101). The
 * wire's 0 for unset is not a project value: the project says unset with null. */
export const project_brightness_valid = (value: unknown): value is number | null =>
    value === null || (typeof value === "number" && value !== BRIGHTNESS_PERCENT.unset && brightness_percent_valid(value));

/** The project's level as a display bundle carries it: 0 for unset (docs/14 § format 2). */
export const bundle_brightness_of = (level: number | null): number => level ?? BRIGHTNESS_PERCENT.unset;

const require_channel = (channel: number): void => {
    if (!Number.isInteger(channel) || channel < ESPNOW_CHANNEL_MIN || channel > ESPNOW_CHANNEL_MAX) {
        throw new RangeError(`espnow_channel must be ${String(ESPNOW_CHANNEL_MIN)} to ${String(ESPNOW_CHANNEL_MAX)}`);
    }
};

// --- reading a document ----------------------------------------------------------------------

const is_hex = (value: unknown, bytes: number): boolean =>
    typeof value === "string" && value.length === bytes * 2 && /^[0-9a-f]*$/u.test(value);

const is_nullable_number = (value: unknown): boolean => value === null || typeof value === "number";

const check_record = (value: unknown, path: string): DeviceRecord => {
    const record = value as Partial<DeviceRecord> | null;
    const ok =
        record !== null &&
        typeof record === "object" &&
        typeof record.name === "string" &&
        (record.role === "hub" || record.role === "gauge" || record.role === "bridge") &&
        is_hex(record.device_id_hex, ID_BYTES) &&
        (record.factory_mac_hex === null || is_hex(record.factory_mac_hex, 6)) &&
        (record.hardware === null || typeof record.hardware === "string") &&
        is_nullable_number(record.logical_address) &&
        (record.pair_root_ref === null || typeof record.pair_root_ref === "string") &&
        is_nullable_number(record.provisioned_revision) &&
        typeof record.required_revision === "number" &&
        (record.roster_fingerprint === null || typeof record.roster_fingerprint === "string") &&
        (record.pending_transaction === null || typeof record.pending_transaction === "object");
    if (!ok) {
        throw new ProjectFormatError(`${path}: a device record is malformed`);
    }
    return record as DeviceRecord;
};

const check_document = (value: unknown, path: string): ProjectDocument => {
    const document = value as Partial<ProjectDocument> | null;
    const ok =
        document !== null &&
        typeof document === "object" &&
        document.format === PROJECT_FORMAT &&
        document.version === PROJECT_VERSION &&
        typeof document.name === "string" &&
        is_hex(document.project_id_hex, ID_BYTES) &&
        is_hex(document.console_id_hex, ID_BYTES) &&
        is_hex(document.hub_device_id_hex, ID_BYTES) &&
        typeof document.project_revision === "number" &&
        typeof document.espnow_channel === "number" &&
        (document.secret_store === "os-protected" || document.secret_store === "headless-file") &&
        typeof document.broadcast_key_ref === "string" &&
        Array.isArray(document.devices);
    if (!ok) {
        throw new ProjectFormatError(`${path} is not a project this Console understands`);
    }
    // Absent in a file written before D-101: unset.
    const display_brightness_percent = document.display_brightness_percent ?? null;
    if (!project_brightness_valid(display_brightness_percent)) {
        throw new ProjectFormatError(
            `${path}: display_brightness_percent is neither null nor ${String(BRIGHTNESS_PERCENT.minimum)} to ${String(BRIGHTNESS_PERCENT.maximum)}`
        );
    }
    const devices = (document.devices as unknown[]).map((record) => check_record(record, path));
    return { ...(document as ProjectDocument), devices, display_brightness_percent };
};

interface V1Record {
    name: string;
    role: DeviceRoleName;
    device_id_hex: string;
    factory_mac_hex: string | null;
    hardware: string | null;
    pair_root_ref: string | null;
    provisioned_revision: number | null;
    pending_transaction: PendingTransaction | null;
}

interface V1Document {
    format: string;
    version: number;
    project_id_hex: string;
    project_revision: number;
    hub_device_id_hex: string;
    espnow_channel: number;
    devices: V1Record[];
}

/** The v1 bench project's one broadcast reference. */
const V1_BROADCAST_REF = "broadcast";

/**
 * Format 1 to format 2, in memory. The keys and their references are untouched, so the
 * headless key file needs no rewrite and a crash mid-upgrade loses nothing.
 */
const upgrade_v1 = (v1: V1Document, directory: string): ProjectDocument => {
    const gauges = v1.devices.filter((record) => record.role === "gauge");
    if (gauges.length > MAX_GAUGES) {
        throw new ProjectFormatError(`the project holds ${String(gauges.length)} Gauges; a roster holds ${String(MAX_GAUGES)}`);
    }
    // Every Gauge's bundle carried no address. Assigning one changes the roster and every
    // Gauge's bundle, so the revision moves and they all, and the Hub, need provisioning.
    const revision = gauges.length > 0 ? v1.project_revision + 1 : v1.project_revision;
    let next_address = GAUGE_ADDRESS_FIRST;
    const devices = v1.devices.map((record): DeviceRecord => {
        const is_gauge = record.role === "gauge";
        const logical_address = is_gauge ? next_address : null;
        if (is_gauge) {
            next_address += 1;
        }
        return {
            name: record.name,
            role: record.role,
            device_id_hex: record.device_id_hex,
            factory_mac_hex: record.factory_mac_hex,
            hardware: record.hardware,
            logical_address,
            pair_root_ref: record.pair_root_ref,
            provisioned_revision: record.provisioned_revision,
            required_revision: record.role === "bridge" ? (record.provisioned_revision ?? revision) : revision,
            roster_fingerprint: null,
            pending_transaction: record.pending_transaction
        };
    });
    return {
        format: PROJECT_FORMAT,
        version: PROJECT_VERSION,
        name: basename(directory),
        project_id_hex: v1.project_id_hex,
        console_id_hex: random_hex(ID_BYTES),
        project_revision: revision,
        hub_device_id_hex: v1.hub_device_id_hex,
        espnow_channel: v1.espnow_channel,
        secret_store: "headless-file",
        broadcast_key_ref: V1_BROADCAST_REF,
        devices,
        display_brightness_percent: null
    };
};

const read_document = async (
    directory: string
): Promise<{ document: ProjectDocument; v1_text: string | null }> => {
    const path = join(directory, PROJECT_FILE);
    let text: string;
    try {
        text = await readFile(path, "utf8");
    } catch (error: unknown) {
        if ((error as NodeJS.ErrnoException).code === "ENOENT") {
            throw new ProjectNotFoundError(`${path} does not exist`);
        }
        throw error;
    }
    let parsed: unknown;
    try {
        parsed = JSON.parse(text);
    } catch {
        throw new ProjectFormatError(`${path} is not JSON`);
    }
    const header = parsed as { format?: unknown; version?: unknown } | null;
    if (header !== null && header.format === PROJECT_FORMAT_V1 && header.version === 1) {
        return { document: upgrade_v1(parsed as V1Document, directory), v1_text: text };
    }
    return { document: check_document(parsed, path), v1_text: null };
};

/** What `migrate_to_os_protected` did. */
export interface MigrationReport {
    /** How many keys moved into the OS-protected store. */
    keys_moved: number;
    /** The format the project was in before, 1 or 2. */
    from_version: number;
    /** True once no 0600 key file is left beside the project. */
    plaintext_file_removed: boolean;
}

/** One project: its public document, its keys, and where they live. */
export class ProjectStore {
    readonly directory: string;
    readonly #document: ProjectDocument;
    #secrets: ProjectSecrets;
    readonly #keys: Map<string, SecretValue>;
    /** References whose values are not yet in the adapter. */
    readonly #unsaved: Set<string>;
    /** The format-1 text, kept until the first save writes `project.v1.json` from it. */
    #v1_text: string | null;

    private constructor(
        directory: string,
        document: ProjectDocument,
        secrets: ProjectSecrets,
        keys: Map<string, SecretValue>,
        unsaved: Set<string>,
        v1_text: string | null
    ) {
        this.directory = directory;
        this.#document = document;
        this.#secrets = secrets;
        this.#keys = keys;
        this.#unsaved = unsaved;
        this.#v1_text = v1_text;
    }

    /** A new project: random project, Hub and Console IDs, and a fresh broadcast key. */
    static async create(
        directory: string,
        options: { espnow_channel: number; name: string; secret_store: SecretStoreKind },
        backends: SecretBackends
    ): Promise<ProjectStore> {
        const root = resolve(directory);
        assert_outside_any_repository(root);
        if (existsSync(join(root, PROJECT_FILE))) {
            throw new ProjectExistsError(`${join(root, PROJECT_FILE)} already exists; refusing to overwrite a project`);
        }
        require_channel(options.espnow_channel);
        if (options.name.length === 0 || options.name.length > MAX_NAME_CHARS) {
            throw new RangeError(`a project name is 1 to ${String(MAX_NAME_CHARS)} characters`);
        }

        const project_id_hex = random_hex(ID_BYTES);
        const secrets = secrets_for(options.secret_store, root, project_id_hex, backends);
        const broadcast_key_ref = broadcast_ref_for(1);
        const keys = new Map<string, SecretValue>([[broadcast_key_ref, SecretValue.from_bytes(randomBytes(KEY_BYTES))]]);

        let console_id_hex = random_hex(ID_BYTES);
        while (console_id_hex === project_id_hex) {
            console_id_hex = random_hex(ID_BYTES);
        }
        const document: ProjectDocument = {
            format: PROJECT_FORMAT,
            version: PROJECT_VERSION,
            name: options.name,
            project_id_hex,
            console_id_hex,
            project_revision: 1,
            hub_device_id_hex: random_hex(ID_BYTES),
            espnow_channel: options.espnow_channel,
            secret_store: options.secret_store,
            broadcast_key_ref,
            devices: [],
            display_brightness_percent: null
        };
        const store = new ProjectStore(root, document, secrets, keys, new Set(keys.keys()), null);
        await mkdir(root, { recursive: true, mode: DIRECTORY_MODE });
        await chmod(root, DIRECTORY_MODE);
        await store.save();
        return store;
    }

    static async open(directory: string, backends: SecretBackends): Promise<ProjectStore> {
        const root = resolve(directory);
        assert_outside_any_repository(root);
        const { document, v1_text } = await read_document(root);
        const secrets = secrets_for(document.secret_store, root, document.project_id_hex, backends);
        const keys = await secrets.read_all(ProjectStore.#references_of(document));
        return new ProjectStore(root, document, secrets, keys, new Set(), v1_text);
    }

    /**
     * Moves a project's keys out of the 0600 file into the OS-protected store, the one way a
     * bench project becomes a Console project. Crash-safe in this order: copy every key into
     * the OS store and read each back; rewrite project.json to name the OS store; delete the
     * file. Re-running finishes a migration that stopped between the last two steps.
     */
    static async migrate_to_os_protected(directory: string, os_store: SecretStore): Promise<MigrationReport> {
        const root = resolve(directory);
        assert_outside_any_repository(root);
        const { document, v1_text } = await read_document(root);
        const from_version = v1_text === null ? PROJECT_VERSION : 1;
        const headless = new HeadlessFileSecrets(root);
        const os_secrets = new OsProtectedProjectSecrets(os_store, document.project_id_hex);
        const references = ProjectStore.#references_of(document);

        if (document.secret_store === "os-protected") {
            // Finishing an interrupted migration: delete the file only if the OS store holds
            // every key it holds, equal byte for byte.
            if (await headless.exists()) {
                const in_os = await os_secrets.read_all(references);
                const in_file = await headless.read_all(references);
                for (const [reference, value] of in_file) {
                    if (in_os.get(reference)?.equals(value) !== true) {
                        throw new Error(`the OS store's key for ${reference} differs from the file's; nothing deleted`);
                    }
                }
                await headless.delete_file();
            }
            return { keys_moved: 0, from_version, plaintext_file_removed: true };
        }

        const keys = await headless.read_all(references);
        await os_secrets.write_all(keys);
        const read_back = await os_secrets.read_all(references);
        for (const [reference, value] of keys) {
            if (read_back.get(reference)?.equals(value) !== true) {
                throw new Error(`the OS store did not return the key written for ${reference}; nothing deleted`);
            }
        }

        document.secret_store = "os-protected";
        const store = new ProjectStore(root, document, os_secrets, keys, new Set(), v1_text);
        await store.save();
        await headless.delete_file();
        return { keys_moved: keys.size, from_version, plaintext_file_removed: true };
    }

    static #references_of(document: ProjectDocument): string[] {
        const references = [document.broadcast_key_ref];
        for (const record of document.devices) {
            if (record.pair_root_ref !== null) {
                references.push(record.pair_root_ref);
            }
        }
        return references;
    }

    get document(): Readonly<ProjectDocument> {
        return this.#document;
    }

    get secret_store_kind(): SecretStoreKind {
        return this.#secrets.kind;
    }

    /** Which store holds the keys, for diagnostics. Never a value. */
    get secrets_description(): string {
        return this.#secrets.describe();
    }

    /** Hub device ID, reserved at creation so Gauges can be provisioned first (docs/17). */
    get hub_device_id(): Uint8Array {
        return bytes_of_hex(this.#document.hub_device_id_hex);
    }

    get project_id(): Uint8Array {
        return bytes_of_hex(this.#document.project_id_hex);
    }

    /** D-084: the `sender_id` the Console passes to `UsbClient`. */
    get console_id(): Uint8Array {
        return bytes_of_hex(this.#document.console_id_hex);
    }

    get revision(): number {
        return this.#document.project_revision;
    }

    get broadcast_key(): SecretValue {
        return this.#require_key(this.#document.broadcast_key_ref);
    }

    /** D-101: the level every Gauge of the project shows, 20 to 100, or null for unset. */
    get display_brightness_percent(): number | null {
        return this.#document.display_brightness_percent;
    }

    /**
     * Sets the project's display brightness, or unsets it with null. No device's provisioning
     * bundle holds it, so the revision stays; each Gauge takes it at its next layout install.
     */
    set_display_brightness(percent: number | null): void {
        if (!project_brightness_valid(percent)) {
            throw new RangeError(
                `the display brightness is ${String(BRIGHTNESS_PERCENT.minimum)} to ${String(BRIGHTNESS_PERCENT.maximum)} %, or unset`
            );
        }
        this.#document.display_brightness_percent = percent;
    }

    /** The device's record, or null when the project has no device of that name. */
    device(name: string): DeviceRecord | null {
        return this.#document.devices.find((device) => device.name === name) ?? null;
    }

    device_by_id(device_id_hex: string): DeviceRecord | null {
        return this.#document.devices.find((device) => device.device_id_hex === device_id_hex) ?? null;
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

    /** The Gauges the Hub's roster lists: those whose factory MAC a provisioning has observed. */
    hub_roster(): DeviceRecord[] {
        return this.gauges().filter((gauge) => gauge.factory_mac_hex !== null);
    }

    /** Identifies the roster as the Hub's next bundle would carry it. Public data only, no key. */
    roster_fingerprint(): string {
        return roster_fingerprint_of(this.hub_roster());
    }

    /** True while the device does not hold what the project now says it should. */
    needs_provisioning(record: DeviceRecord): boolean {
        if (record.provisioned_revision === null) {
            return true;
        }
        if (record.role === "hub") {
            return record.provisioned_revision !== this.revision || record.roster_fingerprint !== this.roster_fingerprint();
        }
        return record.provisioned_revision < record.required_revision;
    }

    /**
     * Records a confirmed provisioning at `revision`, and clears the transaction it ran. A Hub's
     * `roster_fingerprint` is the roster its bundle carried, which the caller computed when it
     * built that bundle: the project's roster may have moved on since.
     */
    record_provisioned(record: DeviceRecord, revision: number, roster_fingerprint: string | null = null): void {
        if (record.role === "hub" && roster_fingerprint === null) {
            throw new Error("a Hub's provisioning is recorded with the fingerprint of the roster its bundle carried");
        }
        record.provisioned_revision = revision;
        record.pending_transaction = null;
        if (record.role === "hub") {
            record.roster_fingerprint = roster_fingerprint;
        }
    }

    /**
     * Records the factory MAC a device's Hello reported. A Gauge's MAC is in the Hub's roster, so
     * a new one changes what the Hub's bundle holds and bumps the revision (D-086 (6)); the
     * Gauge's own bundle is then built at that revision. A Hub's or a Bridge's MAC is in no
     * bundle and moves nothing.
     */
    record_factory_mac(record: DeviceRecord, factory_mac_hex: string): void {
        if (record.factory_mac_hex === factory_mac_hex) {
            return;
        }
        record.factory_mac_hex = factory_mac_hex;
        if (record.role === "gauge") {
            record.required_revision = this.#bump_revision();
        }
    }

    // --- add, replace, remove ------------------------------------------------------------------

    /**
     * Adds a Gauge with a random stable ID, its own pair root and the lowest free address. The
     * Hub's roster gains an entry, so the revision moves.
     */
    add_gauge(name: string): DeviceRecord {
        require_name(name);
        this.#require_name_free(name);
        if (this.gauges().length >= MAX_GAUGES) {
            throw new RecordConflictError(`a project holds at most ${String(MAX_GAUGES)} Gauges`);
        }
        const device_id_hex = this.#fresh_device_id();
        const reference = pair_root_ref_for(device_id_hex);
        this.#set_key(reference, SecretValue.from_bytes(randomBytes(KEY_BYTES)));
        const revision = this.#bump_revision();
        const record: DeviceRecord = {
            name,
            role: "gauge",
            device_id_hex,
            factory_mac_hex: null,
            hardware: null,
            logical_address: this.#free_gauge_address(null),
            pair_root_ref: reference,
            provisioned_revision: null,
            required_revision: revision,
            roster_fingerprint: null,
            pending_transaction: null
        };
        this.#document.devices.push(record);
        return record;
    }

    /**
     * Replaces a Gauge with a new unit under the same name: a new stable ID, a new pair root (no
     * root is reused across edges) and a new address, never the outgoing unit's. The outgoing
     * unit's root leaves the store at the next save. The outgoing unit still holds the broadcast
     * key, so, as for a removal, a new one is drawn and every device needs provisioning (D-086
     * (1)). The revision moves.
     */
    replace_gauge(name: string): DeviceRecord {
        const record = this.#require_role(name, "gauge");
        const outgoing_address = record.logical_address;
        if (record.pair_root_ref !== null) {
            this.#keys.delete(record.pair_root_ref);
            this.#unsaved.delete(record.pair_root_ref);
        }
        record.device_id_hex = this.#fresh_device_id();
        record.pair_root_ref = pair_root_ref_for(record.device_id_hex);
        this.#set_key(record.pair_root_ref, SecretValue.from_bytes(randomBytes(KEY_BYTES)));
        record.logical_address = this.#free_gauge_address(outgoing_address, record);
        record.factory_mac_hex = null;
        record.hardware = null;
        record.provisioned_revision = null;
        record.pending_transaction = null;
        this.#rotate_broadcast_key(this.#bump_revision());
        return record;
    }

    /**
     * Removes a Gauge or a Bridge. A removed unit still holds the broadcast key, and D-084's
     * reason that a higher revision is safe to join is that removing a member rotates it, so a
     * removal draws a new broadcast key and every remaining device needs provisioning.
     */
    remove_device(name: string): void {
        const record = this.device(name);
        if (record === null) {
            throw new RecordConflictError(`the project has no device named ${name}`);
        }
        if (record.role === "hub") {
            throw new RecordConflictError("the Hub cannot be removed from its own project");
        }
        this.#document.devices = this.#document.devices.filter((device) => device !== record);
        if (record.pair_root_ref !== null) {
            this.#keys.delete(record.pair_root_ref);
            this.#unsaved.delete(record.pair_root_ref);
        }
        this.#rotate_broadcast_key(this.#bump_revision());
    }

    /**
     * Adds a receive-only Bridge (D-069) with a random stable ID and no pair root. The Hub's
     * roster does not list a Bridge, so nothing another device holds changes and the revision
     * stays; the Bridge is provisioned at the current one.
     */
    add_bridge(name: string): DeviceRecord {
        require_name(name);
        this.#require_name_free(name);
        const record: DeviceRecord = {
            name,
            role: "bridge",
            device_id_hex: this.#fresh_device_id(),
            factory_mac_hex: null,
            hardware: null,
            logical_address: null,
            pair_root_ref: null,
            provisioned_revision: null,
            required_revision: this.revision,
            roster_fingerprint: null,
            pending_transaction: null
        };
        this.#document.devices.push(record);
        return record;
    }

    /** The bench tool's form: the named Gauge, added on first use. */
    gauge(name: string): DeviceRecord {
        const existing = this.device(name);
        if (existing === null) {
            return this.add_gauge(name);
        }
        if (existing.role !== "gauge") {
            throw new RecordConflictError(`${name} is a ${existing.role}, not a Gauge`);
        }
        return existing;
    }

    /** The bench tool's form: the named Bridge, added on first use. */
    bridge(name: string): DeviceRecord {
        const existing = this.device(name);
        if (existing === null) {
            return this.add_bridge(name);
        }
        if (existing.role !== "bridge") {
            throw new RecordConflictError(`${name} is a ${existing.role}, not a Bridge`);
        }
        return existing;
    }

    /** The Hub's record, bound to the ID reserved at creation. */
    hub_record(): DeviceRecord {
        const existing = this.#document.devices.find((device) => device.role === "hub");
        if (existing !== undefined) {
            return existing;
        }
        if (this.device(HUB_RECORD_NAME) !== null) {
            throw new RecordConflictError(`a ${String(this.device(HUB_RECORD_NAME)?.role)} already holds the name ${HUB_RECORD_NAME}`);
        }
        const record: DeviceRecord = {
            name: HUB_RECORD_NAME,
            role: "hub",
            device_id_hex: this.#document.hub_device_id_hex,
            factory_mac_hex: null,
            hardware: null,
            logical_address: null,
            pair_root_ref: null,
            provisioned_revision: null,
            required_revision: this.revision,
            roster_fingerprint: null,
            pending_transaction: null
        };
        this.#document.devices.push(record);
        return record;
    }

    /**
     * Writes the keys first, then project.json, then drops keys no record names any more. A
     * crash between the steps leaves a key with no reference, never a reference with no key.
     */
    async save(): Promise<void> {
        if (this.#unsaved.size > 0) {
            const values = new Map<string, SecretValue>();
            for (const reference of this.#unsaved) {
                values.set(reference, this.#require_key(reference));
            }
            await this.#secrets.write_all(values);
            this.#unsaved.clear();
        }
        if (this.#v1_text !== null) {
            const backup = join(this.directory, PROJECT_V1_BACKUP_FILE);
            if (!existsSync(backup)) {
                await write_file_durably(backup, this.#v1_text, PROJECT_FILE_MODE);
            }
            this.#v1_text = null;
        }
        await write_file_durably(
            join(this.directory, PROJECT_FILE),
            JSON.stringify(this.#document, null, 2),
            PROJECT_FILE_MODE
        );
        await this.#secrets.remove_all_except(new Set(ProjectStore.#references_of(this.#document)));
    }

    /** A new broadcast key at `revision`, the old one gone at the next save; every device needs it. */
    #rotate_broadcast_key(revision: number): void {
        const old_reference = this.#document.broadcast_key_ref;
        this.#keys.delete(old_reference);
        this.#unsaved.delete(old_reference);
        this.#document.broadcast_key_ref = broadcast_ref_for(revision);
        this.#set_key(this.#document.broadcast_key_ref, SecretValue.from_bytes(randomBytes(KEY_BYTES)));
        for (const device of this.#document.devices) {
            device.required_revision = revision;
        }
    }

    #bump_revision(): number {
        this.#document.project_revision += 1;
        return this.#document.project_revision;
    }

    #set_key(reference: string, value: SecretValue): void {
        this.#keys.set(reference, value);
        this.#unsaved.add(reference);
    }

    #require_key(reference: string): SecretValue {
        const value = this.#keys.get(reference);
        if (value === undefined) {
            throw new Error(`the project's secret store has no key for ${reference}`);
        }
        return value;
    }

    #require_name_free(name: string): void {
        if (this.device(name) !== null) {
            throw new RecordConflictError(`the project already has a device named ${name}`);
        }
    }

    #require_role(name: string, role: DeviceRoleName): DeviceRecord {
        const record = this.device(name);
        if (record === null) {
            throw new RecordConflictError(`the project has no device named ${name}`);
        }
        if (record.role !== role) {
            throw new RecordConflictError(`${name} is a ${record.role}, not a ${role}`);
        }
        return record;
    }

    #fresh_device_id(): string {
        const taken = new Set([
            this.#document.hub_device_id_hex,
            this.#document.project_id_hex,
            this.#document.console_id_hex,
            ...this.#document.devices.map((device) => device.device_id_hex)
        ]);
        let candidate = random_hex(ID_BYTES);
        while (taken.has(candidate)) {
            candidate = random_hex(ID_BYTES);
        }
        return candidate;
    }

    /** The lowest Gauge address no other Gauge in the project holds, never `excluded`. */
    #free_gauge_address(excluded: number | null, self: DeviceRecord | null = null): number {
        const taken = new Set(
            this.gauges()
                .filter((gauge) => gauge !== self)
                .map((gauge) => gauge.logical_address)
        );
        for (let address = GAUGE_ADDRESS_FIRST; address <= GAUGE_ADDRESS_LAST; address += 1) {
            if (!taken.has(address) && address !== excluded) {
                return address;
            }
        }
        throw new RecordConflictError("no Gauge address is free");
    }
}
