// The bench provisioning tool. One single-line command per device; see fw_hub/README.md.
//
//   node dist/provisioning/provision_cli.js init --project ~/.obduck/bench --channel 6
//   node dist/provisioning/provision_cli.js provision --project ~/.obduck/bench --role gauge --name gauge-1 --port /dev/cu.usbmodem2101
//   node dist/provisioning/provision_cli.js provision --project ~/.obduck/bench --role hub --port /dev/cu.usbmodem101
//   node dist/provisioning/provision_cli.js provision --project ~/.obduck/bench --role bridge --name bridge-1 --port /dev/cu.usbmodem3101
//   node dist/provisioning/provision_cli.js replace --project ~/.obduck/bench --name gauge-1
//   node dist/provisioning/provision_cli.js remove --project ~/.obduck/bench --name gauge-2
//   node dist/provisioning/provision_cli.js status --port /dev/cu.usbmodem101
//   node dist/provisioning/provision_cli.js watch --port /dev/cu.usbmodem3101
//
// Everything printed is non-secret by construction: keys never leave `ProjectStore` except
// into the bundle, and the device's `human_detail` names a rule, never a value. D-060: the
// keys are real and random, generated here, and the repository holds nothing they derive from.
//
// This is the headless path, and plain Node has no OS-protected store, so its projects keep
// their keys in the 0600 file (`../secret_store/headless_file_secrets.ts`). A project the
// Console has migrated into the OS store is refused here with that reason.
//
// D-088: one Console at a time. `provision`, `replace` and `remove` take the project's lock, as
// the Console does, and a project held open elsewhere is refused with exit code 4. A device's
// pending transaction that the project's record does not name is aborted and replaced unasked.

import { readFile } from "node:fs/promises";
import { resolve } from "node:path";

import type {
    GetStatusResponse,
    HelloResponse,
    SubscribeTelemetryResponse
} from "../protocol/messages";
import { DETAIL_CODE, DEVICE_ROLE, PROVISIONING_STATE } from "../protocol/usb_constants";
import { ProjectLock, ProjectLockedError } from "./project_lock";
import { hex_of, ProjectStore } from "./project_store";
import type { DeviceRoleName, SecretBackends } from "./project_store";
import { prepare_provision, run_provision as run_transaction } from "./provision_flow";
import {
    DeviceRefusedError,
    LinkLostError,
    NotProductPortError,
    ProvisionSession
} from "./provision_session";
import type { DeviceLink, SessionOptions } from "./provision_session";
import { SerialLink } from "./serial_link";
import { format_event, read_dictionary_labels } from "./telemetry_view";

export const DEFAULT_DICTIONARY_PATH = resolve(
    __dirname,
    "../../../schema/generated/sigdict_canonical_v1.txt"
);

/** The bench tool's only adapter: the 0600 file. It has no OS-protected store to reach. */
const HEADLESS: SecretBackends = { os_protected: null, allow_headless_file: true };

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
    if (kind === DEVICE_ROLE.BRIDGE) {
        return "bridge";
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
                : hello.provisioning_state === PROVISIONING_STATE.FAULTED
                  ? "faulted"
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

const load_dictionary = async (args: Arguments): Promise<Uint8Array> => {
    const path = string_flag(args, "dictionary", DEFAULT_DICTIONARY_PATH);
    return Uint8Array.from(await readFile(path));
};

/** `--request-timeout-ms` exists for the end-to-end test, whose simulated commit is instant. */
const session_options = (args: Arguments, sender_id: Uint8Array | null = null): Partial<SessionOptions> => {
    const timeout = args.flags.get("request-timeout-ms");
    return typeof timeout === "string"
        ? { report: write_line, request_timeout_ms: Number(timeout), sender_id }
        : { report: write_line, sender_id };
};

const run_init = async (args: Arguments): Promise<void> => {
    const directory = string_flag(args, "project");
    const channel = Number(string_flag(args, "channel", "6"));
    const store = await ProjectStore.create(
        directory,
        { espnow_channel: channel, name: string_flag(args, "name", "bench"), secret_store: "headless-file" },
        HEADLESS
    );
    write_line(`created project ${store.document.project_id_hex}`);
    write_line(`hub reserved as ${store.document.hub_device_id_hex}`);
    write_line(`keys and public description under ${directory}; keys are in the 0600 file there, not OS-protected`);
};

const run_status = async (args: Arguments, link: DeviceLink): Promise<void> => {
    const session = new ProvisionSession(link, session_options(args));
    try {
        write_line(describe_hello(await session.connect()));
    } finally {
        await session.close();
    }
};

const describe_status = (status: GetStatusResponse): string => {
    const report = status.report;
    if (report === null) {
        return "status: no report";
    }
    return [
        `streaming=${report.streaming ? "yes" : "no"}`,
        `configuration_fault=${report.configuration_fault ? "yes" : "no"}`,
        `storage_fault=${report.storage_fault ? "yes" : "no"}`,
        `dictionary=${hex_of(report.dictionary_sha256) || "none"}`,
        `uptime=${(report.uptime_us / 1e6).toFixed(1)}s`
    ].join(" ");
};

const sleep = (ms: number): Promise<void> => new Promise((done) => setTimeout(done, ms));

/**
 * `watch`: subscribes and prints live values with their ages and the dictionary identity
 * (MVP step 4b). The values are the device's: a Bridge carries the Hub's times and ages
 * unchanged and marks a group stale itself (D-069). Values are named from the local canonical
 * dictionary, and the subscription names its SHA-256, so a device holding another dictionary
 * refuses instead of sending values this tool would mislabel (invariant 1).
 */
const run_watch = async (args: Arguments, link: DeviceLink): Promise<number> => {
    const labels = read_dictionary_labels(await load_dictionary(args));
    const hz = Number(string_flag(args, "hz", "5"));
    const seconds = Number(string_flag(args, "seconds", "0"));
    if (!Number.isInteger(hz) || hz < 1 || hz > 50) {
        throw new Error("--hz must be 1 to 50");
    }

    const session = new ProvisionSession(link, session_options(args));
    let stopping = false;
    const stop = (): void => {
        stopping = true;
    };
    process.once("SIGINT", stop);
    try {
        const hello = await session.connect();
        write_line(`device: ${describe_hello(hello)}`);
        if (hello.provisioning_state === PROVISIONING_STATE.FACTORY) {
            write_line("the device is not provisioned, so it has no dictionary and no telemetry");
            return 6;
        }
        if (hello.provisioning_state === PROVISIONING_STATE.FAULTED) {
            write_line("configuration fault: provision again. Its stored configuration failed validation at boot, so it runs nothing");
            return 6;
        }
        write_line(`status: ${describe_status(await session.get_status())}`);

        let events = 0;
        session.on_telemetry((event) => {
            events += 1;
            write_line(format_event(event, labels));
        });
        let granted: SubscribeTelemetryResponse;
        try {
            granted = await session.subscribe_telemetry(hz, labels.identity);
        } catch (error: unknown) {
            if (error instanceof DeviceRefusedError && error.detail_code === DETAIL_CODE.DICTIONARY_MISMATCH) {
                write_line(
                    `the device holds a different dictionary from ${labels.name} ` +
                        `(${hex_of(labels.identity)}); pass the project's with --dictionary, or re-provision`
                );
                return 7;
            }
            throw error;
        }
        write_line(
            `dictionary ${labels.name} ${hex_of(granted.dictionary_sha256)}, ` +
                `${String(granted.granted_hz)} Hz granted; times and ages are the Hub's`
        );

        const deadline = seconds > 0 ? Date.now() + seconds * 1000 : Number.POSITIVE_INFINITY;
        while (!stopping && Date.now() < deadline) {
            await sleep(50);
        }
        session.on_telemetry(null);
        await session.unsubscribe_telemetry().catch(() => undefined);
        write_line(`watched ${String(events)} event(s)`);
        return 0;
    } finally {
        process.removeListener("SIGINT", stop);
        await session.close();
    }
};

/** D-088: a command that opens the project holds its lock for as long as it runs, so it never
 * writes a project the Console or another run has open. */
const with_project = async (args: Arguments, work: (store: ProjectStore) => Promise<void>): Promise<void> => {
    const directory = string_flag(args, "project");
    const lock = await ProjectLock.acquire(directory, { tool: "provision_cli" });
    try {
        await work(await ProjectStore.open(directory, HEADLESS));
    } finally {
        await lock.release();
    }
};

const run_provision = (args: Arguments, make_link: (path: string) => DeviceLink): Promise<void> => with_project(args, async (store) => {
    const role = string_flag(args, "role");
    if (role !== "hub" && role !== "gauge" && role !== "bridge") {
        throw new Error(`--role must be hub, gauge or bridge, not ${role}`);
    }
    const name = role === "hub" ? "hub" : string_flag(args, "name");
    const port = string_flag(args, "port");
    const dictionary = await load_dictionary(args);

    // D-084: the project's Console ID is this run's sender_id.
    const session = new ProvisionSession(make_link(port), session_options(args, store.console_id));
    try {
        const hello = await session.connect();
        write_line(`found: ${describe_hello(hello)}`);
        // Adding a Bridge bumps no revision (D-069): it is not in the Hub's roster.
        const prepared = await prepare_provision(
            store,
            hello,
            { role: role as DeviceRoleName, name },
            dictionary
        );
        const address = prepared.record.logical_address;
        if (address !== null) {
            write_line(`${prepared.record.name} has logical address 0x${address.toString(16)}`);
        }
        const result = await run_transaction(store, session, prepared);
        write_line(
            `provisioned ${prepared.record.name}: revision ${String(result.revision)}, ` +
                `${result.resumed ? "resumed, " : ""}${String(result.reconnects)} reconnect(s)`
        );
        report_needs(store);
    } finally {
        await session.close();
    }
});

/** Which devices the project now says need provisioning, after an add, replace or remove. */
const report_needs = (store: ProjectStore): void => {
    const waiting = store.document.devices.filter((record) => store.needs_provisioning(record)).map((record) => record.name);
    if (waiting.length > 0) {
        write_line(`at revision ${String(store.revision)}, still to provision: ${waiting.join(", ")}`);
    }
};

const run_replace = (args: Arguments): Promise<void> => with_project(args, async (store) => {
    const record = store.replace_gauge(string_flag(args, "name"));
    await store.save();
    write_line(
        `replaced ${record.name}: new device ${record.device_id_hex}, logical address 0x${(record.logical_address ?? 0).toString(16)}; ` +
            "the broadcast key is rotated"
    );
    report_needs(store);
});

const run_remove = (args: Arguments): Promise<void> => with_project(args, async (store) => {
    const name = string_flag(args, "name");
    store.remove_device(name);
    await store.save();
    write_line(`removed ${name}; the broadcast key is rotated`);
    report_needs(store);
});

const usage = (): void => {
    write_line("usage:");
    write_line("  provision_cli init --project <dir> [--channel 6] [--name <project-name>]");
    write_line("  provision_cli provision --project <dir> --role hub|gauge|bridge [--name <device-name>] --port <path> [--dictionary <path>]");
    write_line("  provision_cli replace --project <dir> --name <gauge-name>");
    write_line("  provision_cli remove --project <dir> --name <device-name>");
    write_line("  provision_cli status --port <path>");
    write_line("  provision_cli watch --port <path> [--hz 5] [--seconds N] [--dictionary <path>]");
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
            case "replace":
                await run_replace(args);
                return 0;
            case "remove":
                await run_remove(args);
                return 0;
            case "watch":
                return await run_watch(args, make_link(string_flag(args, "port")));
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
        if (error instanceof ProjectLockedError) {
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

