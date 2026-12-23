// The bench provisioning tool. One single-line command per device; see fw_hub/README.md.
//
//   node dist/provisioning/provision_cli.js init --project ~/.obduck/bench --channel 6
//   node dist/provisioning/provision_cli.js provision --project ~/.obduck/bench --role gauge --name gauge-1 --port /dev/cu.usbmodem2101
//   node dist/provisioning/provision_cli.js provision --project ~/.obduck/bench --role hub --port /dev/cu.usbmodem101
//   node dist/provisioning/provision_cli.js status --port /dev/cu.usbmodem101
//
// Everything printed is non-secret by construction: keys never leave `ProjectStore` except
// into the bundle, and the device's `human_detail` names a rule, never a value. D-060: the
// keys are real and random, generated here, and the repository holds nothing they derive from.

import { createHash, randomBytes } from "node:crypto";
import { readFile } from "node:fs/promises";
import { resolve } from "node:path";

import type { BundleManifest, HelloResponse } from "../protocol/messages";
import { DEVICE_ROLE, PROVISIONING_STATE } from "../protocol/usb_constants";
import {
    BUNDLE_FORMAT_VERSION,
    build_gauge_bundle,
    build_hub_bundle
} from "./bundle_builder";
import type { GaugeRecord, ProjectMaterial } from "./bundle_builder";
import { bytes_of_hex, hex_of, ProjectStore } from "./project_store";
import type { DeviceRecord } from "./project_store";
import {
    LinkLostError,
    NotProductPortError,
    PendingTransactionError,
    ProvisionSession
} from "./provision_session";
import type { DeviceLink, ProvisionPlan, SessionOptions } from "./provision_session";
import { SerialLink } from "./serial_link";

export const DEFAULT_DICTIONARY_PATH = resolve(
    __dirname,
    "../../../schema/generated/sigdict_canonical_v1.txt"
);

const write_line = (line: string): void => {
    process.stdout.write(`${line}\n`);
};

interface Arguments {
    command: string;
    flags: Map<string, string | true>;
}

const parse_arguments = (argv: readonly string[]): Arguments => {
    const [command = "help", ...rest] = argv;
    const flags = new Map<string, string | true>();
    for (let index = 0; index < rest.length; index += 1) {
        const argument = rest[index];
        if (argument === undefined || !argument.startsWith("--")) {
            throw new Error(`unexpected argument ${String(argument)}`);
        }
        const name = argument.slice(2);
        const next = rest[index + 1];
        if (next === undefined || next.startsWith("--")) {
            flags.set(name, true);
        } else {
            flags.set(name, next);
            index += 1;
        }
    }
    return { command, flags };
};

const string_flag = (args: Arguments, name: string, fallback: string | null = null): string => {
    const value = args.flags.get(name);
    if (typeof value === "string") {
        return value;
    }
    if (fallback !== null) {
        return fallback;
    }
    throw new Error(`missing --${name}`);
};

const role_name = (kind: number): string => {
    if (kind === DEVICE_ROLE.HUB) {
        return "hub";
    }
    if (kind === DEVICE_ROLE.GAUGE) {
        return "gauge";
    }
    return `kind-${String(kind)}`;
};

const describe_hello = (hello: HelloResponse): string => {
    const state =
        hello.provisioning_state === PROVISIONING_STATE.FACTORY
            ? "factory"
            : hello.provisioning_state === PROVISIONING_STATE.PROVISIONED
              ? "provisioned"
              : hello.provisioning_state === PROVISIONING_STATE.PENDING_TRANSACTION
                ? "pending-transaction"
                : "unknown";
    return [
        `kind=${role_name(hello.device_kind)}`,
        `hardware=${hello.hardware_revision}`,
        `firmware=${hello.firmware_version}`,
        `state=${state}`,
        `mac=${hex_of(hello.factory_wifi_mac)}`,
        `device=${hex_of(hello.device_id) || "none"}`,
        `project=${hex_of(hello.project_id) || "none"}`,
        `revision=${String(hello.project_revision)}`
    ].join(" ");
};

const build_manifest = (
    bundle: Uint8Array,
    target_device_id: Uint8Array,
    hardware: string,
    project_id: Uint8Array,
    revision: number
): BundleManifest => ({
    bundle_format_version: BUNDLE_FORMAT_VERSION,
    target_device_id,
    target_hardware: hardware,
    project_id,
    project_revision: revision,
    encoded_size: bundle.length,
    decoded_size_limit: bundle.length,
    sha256: Uint8Array.from(createHash("sha256").update(bundle).digest())
});

/** Everything a device's bundle is built from; the keys are read out of `store` here only. */
const project_material = (store: ProjectStore, dictionary: Uint8Array): ProjectMaterial => ({
    project_id: store.project_id,
    project_revision: store.revision,
    espnow_channel: store.document.espnow_channel,
    broadcast_key: Uint8Array.from(store.broadcast_key.expose()),
    signal_dictionary: dictionary,
    hub_device_id: store.hub_device_id
});

const gauge_record_for = (store: ProjectStore, record: DeviceRecord, mac: Uint8Array): GaugeRecord => ({
    device_id: bytes_of_hex(record.device_id_hex),
    factory_mac: mac,
    pair_root: Uint8Array.from(store.pair_root_of(record).expose())
});

const hub_roster = (store: ProjectStore): GaugeRecord[] => {
    const entries: GaugeRecord[] = [];
    for (const gauge of store.gauges()) {
        if (gauge.factory_mac_hex !== null) {
            entries.push(gauge_record_for(store, gauge, bytes_of_hex(gauge.factory_mac_hex)));
        }
    }
    if (entries.length === 0) {
        throw new Error("provision the Gauges first: a Hub's roster must hold at least one Gauge (docs/17)");
    }
    return entries;
};

const load_dictionary = async (args: Arguments): Promise<Uint8Array> => {
    const path = string_flag(args, "dictionary", DEFAULT_DICTIONARY_PATH);
    return Uint8Array.from(await readFile(path));
};

/** `--request-timeout-ms` exists for the end-to-end test, whose simulated commit is instant. */
const session_options = (args: Arguments): Partial<SessionOptions> => {
    const timeout = args.flags.get("request-timeout-ms");
    return typeof timeout === "string"
        ? { report: write_line, request_timeout_ms: Number(timeout) }
        : { report: write_line };
};

const run_init = async (args: Arguments): Promise<void> => {
    const directory = string_flag(args, "project");
    const channel = Number(string_flag(args, "channel", "6"));
    const store = await ProjectStore.create(directory, channel);
    write_line(`created project ${store.document.project_id_hex}`);
    write_line(`hub reserved as ${store.document.hub_device_id_hex}`);
    write_line(`keys and public description under ${directory}; keys are in the 0600 file there`);
};

const run_status = async (args: Arguments, link: DeviceLink): Promise<void> => {
    const session = new ProvisionSession(link, session_options(args));
    try {
        write_line(describe_hello(await session.connect()));
    } finally {
        await session.close();
    }
};

const run_provision = async (args: Arguments, make_link: (path: string) => DeviceLink): Promise<void> => {
    const store = await ProjectStore.open(string_flag(args, "project"));
    const role = string_flag(args, "role");
    const port = string_flag(args, "port");
    const replace_pending = args.flags.has("replace-pending");

    const link = make_link(port);
    const session = new ProvisionSession(link, session_options(args));
    const hello = await session.connect();
    write_line(`found: ${describe_hello(hello)}`);

    let record: DeviceRecord;
    let bundle: Uint8Array;
    const dictionary = await load_dictionary(args);
    if (role === "gauge") {
        if (hello.device_kind !== DEVICE_ROLE.GAUGE) {
            throw new Error(`the device on ${port} is a ${role_name(hello.device_kind)}, not a Gauge`);
        }
        record = store.gauge(string_flag(args, "name"));
        record.hardware = hello.hardware_revision;
        record.factory_mac_hex = hex_of(hello.factory_wifi_mac);
        bundle = build_gauge_bundle(
            project_material(store, dictionary),
            gauge_record_for(store, record, hello.factory_wifi_mac),
            hello.hardware_revision
        );
    } else if (role === "hub") {
        if (hello.device_kind !== DEVICE_ROLE.HUB) {
            throw new Error(`the device on ${port} is a ${role_name(hello.device_kind)}, not a Hub`);
        }
        record = store.hub_record();
        record.hardware = hello.hardware_revision;
        record.factory_mac_hex = hex_of(hello.factory_wifi_mac);
        bundle = build_hub_bundle(project_material(store, dictionary), hub_roster(store), hello.hardware_revision);
    } else {
        throw new Error(`--role must be hub or gauge, not ${role}`);
    }
    await store.save();

    const manifest = build_manifest(
        bundle,
        bytes_of_hex(record.device_id_hex),
        hello.hardware_revision,
        store.project_id,
        store.revision
    );
    const manifest_hex = hex_of(manifest.sha256);

    // Resume the transaction a previous run left pending, if it is this bundle's; otherwise
    // a fresh random id. Written down before Begin, so a crash right after it is resumable.
    const earlier = record.pending_transaction;
    const transaction_id =
        earlier !== null && earlier.manifest_sha256_hex === manifest_hex
            ? bytes_of_hex(earlier.transaction_id_hex)
            : Uint8Array.from(randomBytes(16));
    record.pending_transaction = {
        transaction_id_hex: hex_of(transaction_id),
        manifest_sha256_hex: manifest_hex
    };
    await store.save();

    const plan: ProvisionPlan = { bundle, manifest, transaction_id, replace_pending };
    try {
        const result = await session.provision(plan);
        write_line(`provisioned ${record.name}: revision ${String(result.revision)}, ${result.resumed ? "resumed, " : ""}${String(result.reconnects)} reconnect(s)`);
        record.provisioned_revision = result.revision;
        record.pending_transaction = null;
        await store.save();
    } finally {
        await session.close();
    }
};

const usage = (): void => {
    write_line("usage:");
    write_line("  provision_cli init --project <dir> [--channel 6]");
    write_line("  provision_cli provision --project <dir> --role hub|gauge [--name <gauge-name>] --port <path> [--replace-pending] [--dictionary <path>]");
    write_line("  provision_cli status --port <path>");
};

export const run_cli = async (argv: readonly string[], make_link: (path: string) => DeviceLink): Promise<number> => {
    let args: Arguments;
    try {
        args = parse_arguments(argv);
    } catch (error: unknown) {
        write_line(String(error));
        usage();
        return 2;
    }
    try {
        switch (args.command) {
            case "init":
                await run_init(args);
                return 0;
            case "status":
                await run_status(args, make_link(string_flag(args, "port")));
                return 0;
            case "provision":
                await run_provision(args, make_link);
                return 0;
            default:
                usage();
                return args.command === "help" ? 0 : 2;
        }
    } catch (error: unknown) {
        const message = error instanceof Error ? error.message : String(error);
        write_line(`failed: ${message}`);
        if (error instanceof NotProductPortError) {
            return 3;
        }
        if (error instanceof PendingTransactionError) {
            return 4;
        }
        if (error instanceof LinkLostError) {
            write_line(
                "check that this is the product port (Hub: not the SLCAN one; Gauge: not the log one) and that the device is running"
            );
            return 5;
        }
        return 1;
    }
};

// Guards the import used by the test build: running this file directly is the tool.
if (require.main === module) {
    void run_cli(process.argv.slice(2), (path) => new SerialLink(path)).then((code) => {
        process.exitCode = code;
    });
}

