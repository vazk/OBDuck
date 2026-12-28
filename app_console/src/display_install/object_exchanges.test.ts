// The install session's half of `schema/testvectors/usb_object_exchanges_v1.json` (D-094).
//
// A played Gauge answers the session's real `DeviceLink` traffic with the corpus's response
// bytes, re-headed with the request ID the session used (`how_to_run.console`). Hello and
// GetStatus, which the corpus names but does not record, are built from the scenario's device:
// its kind, stable ID, hardware string, provisioning state and dictionary. Two ways to play:
//
//   - driven, every scenario: the runner calls the session's public call for each request step,
//     with the arguments the corpus sent, and the session's own readers judge the answer. A
//     request the Console refuses to build is refused at the desk and never reaches the device;
//     raw bytes no Console call produces are the device's half alone.
//   - installing, where a Console's own install meets the scenario: `install()` drives itself.
//     Per scenario, steps a correct session never sends are `must_not_send`, steps it may skip
//     are `may_send`, and where the session asks GetObjectStatus at a point the corpus does not,
//     the runner answers from a named step of the same device state. The device checks that
//     chunks are no longer than the advertised max_chunk_bytes, and that a resume names the
//     transaction ID and manifest SHA-256 of the plan; the runner checks the outcome.
//
// The codec's half, every request and answer byte for byte, is `../protocol/object_messages.test.ts`.

import { describe, expect, it } from "vitest";

import { DisplayBundleV2 } from "../protocol/generated/display";
import { DISCARD_REASON, encode_record, make_header, RecordReader } from "../protocol/framing";
import type { UsbHeader } from "../protocol/framing";
import { encode_get_status_response, encode_hello_response } from "../protocol/messages";
import {
    decode_abort_object_transfer_request,
    decode_begin_object_transfer_request,
    decode_begin_object_transfer_response,
    decode_commit_object_transfer_request,
    decode_get_object_status_request,
    decode_identify_gauge_request,
    decode_write_object_chunk_request
} from "../protocol/object_messages";
import {
    corpus_bundle,
    corpus_transaction,
    OBJECT_CORPUS,
    object_field_mismatches,
    object_request_steps,
    object_response_record,
    object_scenario_named,
    object_step_named,
    OBJECT_SCENARIOS
} from "../protocol/object_corpus";
import type { ObjectRequestStep, ObjectScenario, ObjectStep } from "../protocol/object_corpus";
import { DeviceRefusedError } from "../provisioning/provision_session";
import type { DeviceLink, LinkHandlers } from "../provisioning/provision_session";
import { DETAIL_CODE, FLAG_RESPONSE, MESSAGE_TYPE, OBJECT_BOOT_OUTCOME, OBJECT_TYPE, PROVISIONING_STATE, STATUS_CODE } from "../protocol/usb_constants";
import { as_array, as_object, field_of, has_field, hex_from_bytes, string_field } from "../protocol/vector_corpus";
import type { JsonValue } from "../protocol/vector_corpus";
import { sha256_of } from "./install_plan";
import type { InstallPlan } from "./install_plan";
import { DisplayInstallSession, InstallRefusedError, ObjectCommitRefusedError } from "./install_session";
import type { InstallOutcome } from "./install_session";

type Role = "sends" | "may_send" | "must_not_send";

interface PlayConfig {
    mode: "driven" | "installing";
    roles: ReadonlyMap<string, Role>;
    /** Answers, in order, to a GetObjectStatus the scenario has no step for at that point. */
    extras: ObjectRequestStep[];
    /** A step answered with another step's answer. */
    answer_with: ReadonlyMap<string, ObjectRequestStep>;
}

const SLCAN_PROBE = [0x56, 0x0d];
const DEVICE_OPS = new Set(["corrupt_staged_byte", "fail_next_store_write", "replace_slot"]);

const runner_record = (message_type: number, request_id: number, payload: Uint8Array): Uint8Array => {
    const record = encode_record(make_header({ message_type, flags: FLAG_RESPONSE, request_id, payload_length: payload.length }), payload);
    if (record === null) {
        throw new Error("a runner-built answer does not frame");
    }
    return record;
};

class PlayedGauge implements DeviceLink {
    readonly failures: string[] = [];
    /** Steps answered, in order, and the extras answered, by the step they were played from. */
    readonly played: string[] = [];
    readonly chunk_sizes: number[] = [];
    readonly scenario: ObjectScenario;
    readonly config: PlayConfig;
    /** Driven mode: the step the runner is about to call. */
    expecting: ObjectRequestStep | null = null;

    #handlers: LinkHandlers = { data: () => undefined, lost: () => undefined };
    #reader = new RecordReader();
    #cursor = 0;
    #extras: ObjectRequestStep[];
    #connections = 0;
    #open = false;
    #dead = false;
    #max_chunk = 0;

    constructor(scenario: ObjectScenario, config: PlayConfig) {
        this.scenario = scenario;
        this.config = config;
        this.#extras = [...config.extras];
    }

    get finished(): boolean {
        this.#skip_device_ops();
        return this.#cursor >= this.scenario.steps.length;
    }

    /** The `sends` steps not yet played: an installing run that ends early leaves some. */
    unplayed_sends(): string[] {
        return this.scenario.steps.slice(this.#cursor)
            .filter((step): step is ObjectRequestStep => step.op === "request" && this.#role(step) === "sends")
            .map((step) => step.name);
    }

    // DeviceLink

    set_handlers(handlers: LinkHandlers): void {
        this.#handlers = handlers;
    }

    open(): Promise<void> {
        if (this.config.mode === "installing" && this.#connections > 0) {
            this.#skip_device_ops();
            const step = this.scenario.steps[this.#cursor];
            if (step === undefined) {
                return Promise.reject(new Error("the played run is over"));
            }
            if (step.op !== "reconnect" && step.op !== "reboot") {
                if (this.#dead || !this.#open) {
                    this.failures.push(`a reconnect the scenario does not have, before step ${String(this.#cursor)}`);
                }
                return Promise.reject(new Error("no reconnect here"));
            }
            this.#cursor += 1;
        }
        this.#connections += 1;
        this.#open = true;
        this.#dead = false;
        this.#reader = new RecordReader();
        return Promise.resolve();
    }

    close(): Promise<void> {
        this.#open = false;
        return Promise.resolve();
    }

    write(bytes: Uint8Array): Promise<void> {
        if (!this.#open || this.#dead) {
            return Promise.reject(new Error("the port is gone"));
        }
        if (bytes.length === SLCAN_PROBE.length && bytes.every((byte, index) => byte === SLCAN_PROBE[index])) {
            return Promise.resolve();
        }
        for (const outcome of this.#reader.push_chunk(bytes)) {
            const header = outcome.validation.header;
            if (outcome.status === "record" && header !== null) {
                this.#on_request(header, outcome.validation.payload);
            } else if (outcome.reason !== DISCARD_REASON.EMPTY_DELIMITER) {
                this.failures.push(`the Console sent a record that does not frame: ${outcome.reason}`);
            }
        }
        return Promise.resolve();
    }

    /** Driven mode: the device restarts or the cable is pulled. */
    drop(): void {
        this.#dead = true;
        this.#handlers.lost();
    }

    // the played Gauge

    #role(step: ObjectRequestStep): Role {
        return this.config.roles.get(step.name) ?? "sends";
    }

    #skip_device_ops(): void {
        while (DEVICE_OPS.has(this.scenario.steps[this.#cursor]?.op ?? "")) {
            this.#cursor += 1;
        }
    }

    #reply(record: Uint8Array): void {
        this.#handlers.data(record);
    }

    #on_request(header: UsbHeader, payload: Uint8Array): void {
        const device = this.scenario.device;
        if (header.message_type === MESSAGE_TYPE.HELLO) {
            this.#skip_device_ops();
            if (this.config.mode === "installing" && this.scenario.steps[this.#cursor]?.op === "hello") {
                this.#cursor += 1;
            }
            const provisioned = device.provisioning_state !== PROVISIONING_STATE.FACTORY;
            this.#reply(runner_record(MESSAGE_TYPE.HELLO, header.request_id, encode_hello_response({
                status: { status: STATUS_CODE.OK, detail_code: 0, human_detail: "" },
                device_kind: device.kind,
                hardware_revision: device.hardware,
                firmware_version: "played",
                supported: { min_major: 1, max_major: 1, max_minor: 0 },
                provisioning_state: device.provisioning_state,
                factory_wifi_mac: Uint8Array.of(0x02, 0, 0, 0, 0, 0x01),
                device_id: provisioned ? device.device_id : new Uint8Array(0),
                project_id: provisioned ? new Uint8Array(16).fill(0x77) : new Uint8Array(0),
                project_revision: provisioned ? 1 : 0,
                limits: null,
                pending_transaction_id: new Uint8Array(0)
            })));
            return;
        }
        if (header.message_type === MESSAGE_TYPE.GET_STATUS) {
            this.#reply(runner_record(MESSAGE_TYPE.GET_STATUS, header.request_id, encode_get_status_response({
                status: { status: STATUS_CODE.OK, detail_code: 0, human_detail: "" },
                report: {
                    project_id: new Uint8Array(16).fill(0x77),
                    hub_device_id: new Uint8Array(16).fill(0x01),
                    project_revision: 1,
                    state_revision: 1,
                    boot_nonce: new Uint8Array(16).fill(0x42),
                    can_mode: 0,
                    streaming: false,
                    logging: false,
                    storage_fault: false,
                    configuration_fault: false,
                    dictionary_sha256: device.dictionary_sha256,
                    last_error: 0,
                    fw_version: "played",
                    uptime_us: 1
                },
                telemetry_subscription_active: false,
                log_read_session_active: false,
                provisioning_state: device.provisioning_state,
                pending_transaction_id: new Uint8Array(0)
            })));
            return;
        }
        this.#check_what_was_sent(header.message_type, payload);
        const step = this.config.mode === "driven" ? this.#driven_step(header.message_type, payload) : this.#installing_step(header.message_type, payload);
        if (step === null) {
            return;
        }
        const answer = this.config.answer_with.get(step.name) ?? step;
        this.#reply(object_response_record({ ...step, response: answer.response }, header.request_id));
        if (answer.message_type === MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER) {
            // What the answer advertised binds the chunks that follow it.
            const began = decode_begin_object_transfer_response(answer.response);
            if (began !== null && began.max_chunk_bytes > 0) {
                this.#max_chunk = began.max_chunk_bytes;
            }
        }
        if (this.config.mode === "installing") {
            this.#skip_device_ops();
            const next = this.scenario.steps[this.#cursor];
            if (next !== undefined && (next.op === "reconnect" || next.op === "reboot")) {
                this.drop();
            }
        }
    }

    /** What a Console must never send, whatever the scenario plays. */
    #check_what_was_sent(message_type: number, payload: Uint8Array): void {
        if (message_type === MESSAGE_TYPE.WRITE_OBJECT_CHUNK) {
            const chunk = decode_write_object_chunk_request(payload);
            if (chunk !== null) {
                this.chunk_sizes.push(chunk.data.length);
                const limit = this.#max_chunk === 0 ? this.scenario.device.max_chunk_bytes : this.#max_chunk;
                if (this.config.mode === "installing" && chunk.data.length > limit) {
                    this.failures.push(`a chunk of ${String(chunk.data.length)} bytes; the Gauge advertised ${String(limit)}`);
                }
            }
        }
    }

    #driven_step(message_type: number, payload: Uint8Array): ObjectRequestStep | null {
        const step = this.expecting;
        this.expecting = null;
        if (step === null) {
            this.failures.push(`an unexpected request of type ${String(message_type)}`);
            return null;
        }
        if (step.message_type !== message_type || hex_from_bytes(step.payload) !== hex_from_bytes(payload)) {
            this.failures.push(`${step.name}: the session sent ${String(message_type)} ${hex_from_bytes(payload)}`);
            return null;
        }
        this.played.push(step.name);
        return step;
    }

    #installing_step(message_type: number, payload: Uint8Array): ObjectRequestStep | null {
        const steps: readonly ObjectStep[] = this.scenario.steps;
        for (let index = this.#cursor; index < steps.length; index += 1) {
            const step = steps[index] as ObjectStep;
            if (DEVICE_OPS.has(step.op) || step.op === "hello") {
                continue;
            }
            if (step.op !== "request") {
                break;
            }
            const matches = step.message_type === message_type && hex_from_bytes(step.payload) === hex_from_bytes(payload);
            const role = this.#role(step);
            if (matches) {
                if (role === "must_not_send") {
                    this.failures.push(`${step.name}: the session sent a request it must not send`);
                }
                this.#cursor = index + 1;
                this.played.push(step.name);
                return step;
            }
            if (role === "sends") {
                break;
            }
        }
        const extra = this.#extras[0];
        if (extra !== undefined && extra.message_type === message_type && hex_from_bytes(extra.payload) === hex_from_bytes(payload)) {
            this.#extras.shift();
            this.played.push(`(${extra.scenario}/${extra.name})`);
            return extra;
        }
        const next = steps[this.#cursor];
        this.failures.push(
            `a request of type ${String(message_type)} (${hex_from_bytes(payload).slice(0, 40)}) where the scenario has ` +
                (next === undefined ? "nothing" : next.op === "request" ? next.name : next.op)
        );
        this.drop();
        return null;
    }

    remaining_extras(): number {
        return this.#extras.length;
    }
}

const session_on = (device: PlayedGauge): DisplayInstallSession =>
    new DisplayInstallSession(device, {
        request_timeout_ms: 1000,
        reconnect_attempts: 2,
        reconnect_delay_ms: 0,
        slcan_probe_ms: 0
    });

// --- plans from the corpus's bundles ---------------------------------------------
//
// The corpus's bundles are display bundle format 2 (D-100). A plan is built here as
// build_install_plan builds one, from the bundle's own envelope: the corpus's BAD bundle is
// refused where a bundle is compiled (compile_display_bundle), so it never reaches a plan.
/** DisplayObjectStatus.supported, the display values a Gauge's image draws (D-100). The
 * Console does not read it yet (gauge_image_of() in install_plan.ts is the hook), so it is not
 * compared. */
const without_display_support = (fields: JsonValue): JsonValue => {
    const copy: { [key: string]: JsonValue } = { ...as_object(fields) };
    const display = copy.display;
    if (display !== undefined && display !== null && typeof display === "object" && !Array.isArray(display)) {
        const rest: { [key: string]: JsonValue } = { ...display };
        delete rest.supported;
        copy.display = rest;
    }
    return copy;
};

const plan_for = (bundle: string, transaction: string): InstallPlan => {
    const found = corpus_bundle(bundle);
    const message = DisplayBundleV2.decode(found.bytes);
    const plan: InstallPlan = {
        bundle: found.bytes,
        needs: null,
        manifest: {
            object_id: found.sha256,
            object_type: OBJECT_TYPE.DISPLAY_BUNDLE,
            target_device_id: Uint8Array.from(message.target_device_id),
            target_hw: message.target_hardware,
            format_version: message.format_version,
            encoded_size: found.bytes.length,
            decoded_size_limit: found.bytes.length,
            sha256: found.sha256
        },
        transaction_id: corpus_transaction(transaction),
        display_profile: message.display_profile,
        dictionary_sha256: Uint8Array.from(message.dictionary_sha256)
    };
    expect(hex_from_bytes(sha256_of(plan.bundle))).toBe(hex_from_bytes(found.sha256));
    return plan;
};

const at = (scenario: string, step: string): ObjectRequestStep => object_step_named(object_scenario_named(scenario), step);

// --- driven: every step through the session's public calls -----------------------

const REFUSED_AT_THE_DESK: Readonly<Record<string, RegExp>> = {
    "begin_refusals/before_hello": /Hello negotiation must finish/u,
    "begin_refusals/transaction_id_15_bytes": /transaction_id must be 16 bytes/u,
    "begin_refusals/no_manifest": /manifest is required/u,
    "begin_refusals/sha256_31_bytes": /sha256 must be 32 bytes/u,
    "begin_refusals/target_id_15_bytes": /target_device_id must be 16 bytes/u
};

const call_for = (session: DisplayInstallSession, step: ObjectRequestStep): Promise<object> => {
    const payload = step.payload;
    const decoded = <T>(value: T | null): T => {
        if (value === null) {
            throw new Error(`${step.name}: the corpus's request does not decode`);
        }
        return value;
    };
    switch (step.message_type) {
        case MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER: {
            const request = decoded(decode_begin_object_transfer_request(payload));
            return session.begin_transfer(request.transaction_id, request.manifest);
        }
        case MESSAGE_TYPE.WRITE_OBJECT_CHUNK: {
            const request = decoded(decode_write_object_chunk_request(payload));
            return session.write_chunk(request.transaction_id, request.offset, request.data);
        }
        case MESSAGE_TYPE.GET_OBJECT_TRANSFER_STATUS:
            return session.get_transfer_status();
        case MESSAGE_TYPE.COMMIT_OBJECT_TRANSFER: {
            const request = decoded(decode_commit_object_transfer_request(payload));
            return session.commit_transfer(request.transaction_id, request.sha256, request.encoded_size);
        }
        case MESSAGE_TYPE.ABORT_OBJECT_TRANSFER:
            return session.abort_transfer(decoded(decode_abort_object_transfer_request(payload)).transaction_id);
        case MESSAGE_TYPE.GET_OBJECT_STATUS:
            return session.get_object_status(decoded(decode_get_object_status_request(payload)).object_type);
        case MESSAGE_TYPE.IDENTIFY_GAUGE:
            return session.identify(decoded(decode_identify_gauge_request(payload)).duration_ms);
        default:
            throw new Error(`${step.name}: no session call for type ${String(step.message_type)}`);
    }
};

describe("the object corpus, driven through the session's calls", () => {
    it.each(OBJECT_SCENARIOS.map((scenario) => [scenario.name, scenario] as const))("%s", async (_name, scenario) => {
        const device = new PlayedGauge(scenario, { mode: "driven", roles: new Map(), extras: [], answer_with: new Map() });
        const session = session_on(device);
        const desk: string[] = [];
        for (const step of scenario.steps) {
            if (step.op === "hello") {
                const hello = await session.connect();
                expect(hello.device_kind).toBe(scenario.device.kind);
                continue;
            }
            if (step.op === "reconnect" || step.op === "reboot") {
                device.drop();
                continue;
            }
            if (step.op !== "request") {
                continue;
            }
            const name = `${scenario.name}/${step.name}`;
            if (step.raw_payload) {
                // No Console call produces these bytes; they are the device's half alone.
                continue;
            }
            device.expecting = step;
            const refused_here = REFUSED_AT_THE_DESK[name];
            let result: object | null = null;
            let error: unknown = null;
            try {
                result = await call_for(session, step);
            } catch (caught: unknown) {
                error = caught;
            }
            if (refused_here !== undefined) {
                expect(String(error), name).toMatch(refused_here);
                expect(device.played).not.toContain(step.name);
                desk.push(step.name);
                device.expecting = null;
                continue;
            }
            if (step.expect.status === STATUS_CODE.OK) {
                expect(error, name).toBeNull();
                expect(object_field_mismatches(result, without_display_support(step.expect.fields)), name).toStrictEqual([]);
            } else {
                expect(error, name).toBeInstanceOf(DeviceRefusedError);
                const refusal = error as DeviceRefusedError;
                expect([refusal.status, refusal.detail_code], name).toStrictEqual([step.expect.status, step.expect.detail_code]);
                if (step.expect.human_detail_starts_with !== null) {
                    expect(refusal.human_detail.startsWith(step.expect.human_detail_starts_with), name).toBe(true);
                }
            }
        }
        expect(device.failures).toStrictEqual([]);
        const expected_played = object_request_steps(scenario)
            .filter((step) => !step.raw_payload && !desk.includes(step.name))
            .map((step) => step.name);
        expect(device.played).toStrictEqual(expected_played);
    });
});

// --- installing: the session's own install meets the scenario ---------------------

interface InstallRun {
    scenario: string;
    roles?: Record<string, Role>;
    extras?: [string, string][];
    /** What the run does, and checks of what it got. */
    play(session: DisplayInstallSession, device: PlayedGauge): Promise<void>;
    /** Steps the run plays to the end of: none left unplayed, no extra left over. */
    complete?: boolean;
}

const FRESH_STATUS: [string, string] = ["fresh_install", "status_before"];
const X_ACTIVE: [string, string] = ["content_refusals", "status"];
const Y_OVER_X: [string, string] = ["rollback_by_reinstall", "status_y"];

const expect_installed = (outcome: InstallOutcome, bundle: string): void => {
    expect(outcome.kind).toBe("installed");
    if (outcome.kind === "installed") {
        expect(hex_from_bytes(outcome.status.active?.sha256 ?? new Uint8Array(0))).toBe(hex_from_bytes(corpus_bundle(bundle).sha256));
    }
};

const expect_refused = async (work: Promise<unknown>, refusal: string): Promise<void> => {
    let caught: unknown = null;
    try {
        await work;
    } catch (error: unknown) {
        caught = error;
    }
    expect(caught).toBeInstanceOf(InstallRefusedError);
    expect((caught as InstallRefusedError).refusal).toBe(refusal);
};

const INSTALL_RUNS: InstallRun[] = [
    {
        scenario: "fresh_install",
        roles: { transfer_status: "may_send" },
        complete: true,
        play: async (session, device) => {
            const outcome = await session.install(plan_for("Y", "T1"));
            expect_installed(outcome, "Y");
            expect(device.chunk_sizes).toStrictEqual([1024, 1024, 667]);
        }
    },
    {
        scenario: "resume_after_disconnect",
        extras: [FRESH_STATUS],
        complete: true,
        play: async (session) => {
            // The scenario ends at the commit, before the restart's Hello: unconfirmed, as it
            // must be, since only a reconnecting GetObjectStatus confirms.
            const outcome = await session.install(plan_for("Y", "T1"));
            expect(outcome.kind).toBe("committed_unconfirmed");
        }
    },
    {
        scenario: "resume_after_reboot",
        roles: { status: "may_send" },
        extras: [FRESH_STATUS],
        complete: true,
        play: async (session) => {
            expect((await session.install(plan_for("Y", "T1"))).kind).toBe("committed_unconfirmed");
        }
    },
    {
        scenario: "chunk_rules",
        roles: Object.fromEntries(
            ["no_transaction", "duplicate", "overlap_conflict", "gap", "over_advertised", "other_transaction", "past_declared_size"]
                .map((name) => [name, "must_not_send"])
        ),
        extras: [FRESH_STATUS],
        complete: true,
        play: async (session, device) => {
            expect((await session.install(plan_for("Y", "T1"))).kind).toBe("committed_unconfirmed");
            expect(device.chunk_sizes).toStrictEqual([512, 512, 512, 512, 512, 155]);
        }
    },
    {
        scenario: "content_refusals",
        roles: Object.fromEntries(
            ["bad_begin", "bad_chunk_0", "bad_commit", "other_dictionary_begin", "other_dictionary_chunk_0", "other_dictionary_commit",
                "other_panel_begin", "other_panel_chunk_0", "other_panel_commit"].map((name) => [name, "must_not_send"])
        ),
        // X's preflight and confirmation, OTHER_PANEL's preflight and Y's. OTHER_DICTIONARY is
        // refused from GetStatus, before it asks.
        extras: [FRESH_STATUS, X_ACTIVE, X_ACTIVE, X_ACTIVE],
        complete: true,
        play: async (session) => {
            expect_installed(await session.install(plan_for("X", "T1")), "X");
            // The desk refuses what each of these would be refused for, and sends none of them.
            // BAD's content is refused where a bundle is compiled (compile_display_bundle), so
            // it never reaches a plan here.
            await expect_refused(session.install(plan_for("OTHER_DICTIONARY", "T3")), "DICTIONARY_MISMATCH");
            await expect_refused(session.install(plan_for("OTHER_PANEL", "T4")), "PANEL_MISMATCH");
            await expect_refused(session.install(plan_for("Y", "T5")), "STORE_FAILED");
        }
    },
    {
        scenario: "idempotent_commits",
        roles: Object.fromEntries(
            ["repeat_after_restart", "again_begin", "again_chunk_0", "again_commit"].map((name) => [name, "must_not_send"])
        ),
        extras: [FRESH_STATUS, X_ACTIVE],
        complete: true,
        play: async (session) => {
            expect_installed(await session.install(plan_for("X", "T1")), "X");
            // Installing it again stops at GetObjectStatus: the bundle is already active.
            expect((await session.install(plan_for("X", "T2"))).kind).toBe("already_installed");
        }
    },
    {
        scenario: "rollback_by_reinstall",
        extras: [FRESH_STATUS, X_ACTIVE, X_ACTIVE, Y_OVER_X],
        complete: true,
        play: async (session) => {
            expect_installed(await session.install(plan_for("X", "T1")), "X");
            expect_installed(await session.install(plan_for("Y", "T2")), "Y");
            const back = await session.install(plan_for("X", "T3"));
            expect_installed(back, "X");
            expect(back.kind === "installed" && hex_from_bytes(back.status.previous?.sha256 ?? new Uint8Array(0)))
                .toBe(hex_from_bytes(corpus_bundle("Y").sha256));
        }
    },
    {
        scenario: "boot_fallback",
        extras: [FRESH_STATUS, X_ACTIVE, X_ACTIVE, Y_OVER_X],
        complete: true,
        play: async (session) => {
            expect_installed(await session.install(plan_for("X", "T1")), "X");
            expect_installed(await session.install(plan_for("Y", "T2")), "Y");
            // The newest slot is refused for its content and the Gauge restarts on X: installing
            // Y again sends it.
            expect_installed(await session.install(plan_for("Y", "T3")), "Y");
        }
    },
    {
        scenario: "boot_refused",
        extras: [FRESH_STATUS, X_ACTIVE],
        complete: true,
        play: async (session) => {
            expect_installed(await session.install(plan_for("X", "T1")), "X");
            const { status } = await session.layout_status();
            expect(status.active).toBeNull();
            expect(status.boot_outcome).toBe(OBJECT_BOOT_OUTCOME.REFUSED);
            expect(status.display?.built_in_layout).toBe(true);
            expect(status.boot_detail.startsWith("THRESHOLD_INVALID")).toBe(true);
        }
    },
    {
        scenario: "boot_foreign_newest",
        extras: [FRESH_STATUS, X_ACTIVE, X_ACTIVE, Y_OVER_X],
        complete: true,
        play: async (session) => {
            expect_installed(await session.install(plan_for("X", "T1")), "X");
            expect_installed(await session.install(plan_for("Y", "T2")), "Y");
            // The newest slot holds another Gauge's bundle, which the Gauge ignores: X is simply
            // active, and installing Y again sends it.
            expect_installed(await session.install(plan_for("Y", "T3")), "Y");
        }
    },
    {
        scenario: "boot_foreign_only",
        extras: [FRESH_STATUS, X_ACTIVE],
        complete: true,
        play: async (session) => {
            expect_installed(await session.install(plan_for("X", "T1")), "X");
            // Another Gauge's bundle alone is nothing stored for this one: NONE, never REFUSED.
            const { status } = await session.layout_status();
            expect(status.active).toBeNull();
            expect(status.boot_outcome).toBe(OBJECT_BOOT_OUTCOME.NONE);
            expect(status.display?.built_in_layout).toBe(true);
            expect(status.boot_detail.startsWith("DEVICE_MISMATCH")).toBe(true);
        }
    },
    {
        scenario: "factory_gauge",
        // The session refuses from Hello's provisioning state and need not ask the status.
        roles: { status: "may_send", begin: "must_not_send" },
        complete: true,
        play: async (session) => {
            await expect_refused(session.install(plan_for("X", "T1")), "NOT_PROVISIONED");
            expect((await session.identify(1000)).duration_ms).toBe(1000);
        }
    },
    {
        scenario: "faulted_gauge",
        roles: { status: "may_send", begin: "must_not_send" },
        complete: true,
        play: async (session) => {
            await expect_refused(session.install(plan_for("X", "T1")), "NOT_PROVISIONED");
        }
    },
    {
        scenario: "display_unavailable",
        roles: { begin: "must_not_send" },
        complete: true,
        play: async (session) => {
            await expect_refused(session.install(plan_for("X", "T1")), "DISPLAY_UNAVAILABLE");
            const refused = await session.identify(5000).catch((error: unknown) => error);
            expect(refused).toBeInstanceOf(DeviceRefusedError);
            expect((refused as DeviceRefusedError).detail_code).toBe(DETAIL_CODE.DISPLAY_UNAVAILABLE);
        }
    },
    ...["hub_does_not_implement", "bridge_does_not_implement"].map((scenario): InstallRun => ({
        scenario,
        roles: Object.fromEntries(object_request_steps(object_scenario_named(scenario)).map((step) => [step.name, "must_not_send"])),
        complete: true,
        play: async (session) => {
            await expect_refused(session.install(plan_for("X", "T1")), "NOT_A_GAUGE");
        }
    })),
    {
        scenario: "identify",
        complete: true,
        play: async (session) => {
            await session.connect();
            expect((await session.identify(5000)).duration_ms).toBe(5000);
            expect((await session.identify(60000)).duration_ms).toBe(30000);
            expect((await session.identify(0)).duration_ms).toBe(0);
        }
    }
];

const play_install = async (run: InstallRun, answer_with: ReadonlyMap<string, ObjectRequestStep> = new Map()): Promise<PlayedGauge> => {
    const scenario = object_scenario_named(run.scenario);
    const device = new PlayedGauge(scenario, {
        mode: "installing",
        roles: new Map(Object.entries(run.roles ?? {})),
        extras: (run.extras ?? []).map(([name, step]) => at(name, step)),
        answer_with
    });
    await run.play(session_on(device), device);
    return device;
};

describe("the object corpus, met by the session's own install", () => {
    it.each(INSTALL_RUNS.map((run) => [run.scenario, run] as const))("%s", async (_name, run) => {
        const device = await play_install(run);
        expect(device.failures).toStrictEqual([]);
        if (run.complete === true) {
            expect(device.unplayed_sends()).toStrictEqual([]);
            expect(device.remaining_extras()).toBe(0);
        }
    });

    it("plays every scenario one way or the other, and installs in most", () => {
        const installed = new Set(INSTALL_RUNS.map((run) => run.scenario));
        const driven_only = OBJECT_SCENARIOS.map((scenario) => scenario.name).filter((name) => !installed.has(name));
        // A correct install never produces these: each Begin refusal, D-085's early and
        // wrong-digest commits, a commit sent to a Gauge whose panel went down after the
        // transfer, a commit retried under its request ID, and an abort by another ID. They are
        // driven, above.
        expect(driven_only).toStrictEqual([
            "begin_refusals",
            "commit_staging_rules",
            "commit_kept_without_panel",
            "commit_retried_after_drop",
            "abort"
        ]);
    });
});

describe("the session's install, answered with each refusal the corpus records", () => {
    const fresh = INSTALL_RUNS.find((run) => run.scenario === "fresh_install") as InstallRun;
    const begin_refusals = OBJECT_SCENARIOS.flatMap(object_request_steps)
        .filter((step) => step.message_type === MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER && step.expect.status !== STATUS_CODE.OK);
    const commit_refusals = OBJECT_SCENARIOS.flatMap(object_request_steps)
        .filter((step) => step.message_type === MESSAGE_TYPE.COMMIT_OBJECT_TRANSFER && step.expect.status !== STATUS_CODE.OK &&
            step.expect.detail_code !== DETAIL_CODE.CONFIGURATION_STORE_FAILED);

    const refused_run = (refusal: ObjectRequestStep, at_step: string): InstallRun => ({
        ...fresh,
        play: async (session) => {
            const caught = await session.install(plan_for("Y", "T1")).catch((error: unknown) => error);
            expect(caught).toBeInstanceOf(DeviceRefusedError);
            const error = caught as DeviceRefusedError;
            expect([error.status, error.detail_code]).toStrictEqual([refusal.expect.status, refusal.expect.detail_code]);
            expect(error.what).toBe(at_step === "begin" ? "BeginObjectTransfer" : "CommitObjectTransfer");
        }
    });

    it.each(begin_refusals.map((step) => [`${step.scenario}/${step.name}`, step] as const))(
        "a Begin answered as %s stops the install there",
        async (_name, refusal) => {
            const device = await play_install(refused_run(refusal, "begin"), new Map([["begin", refusal]]));
            expect(device.failures).toStrictEqual([]);
            expect(device.played).toStrictEqual(["status_before", "begin"]);
        }
    );

    /** Whether the corpus's Gauge still stages a transaction after this refusal (`state_after`). */
    const staged_after = (step: ObjectRequestStep): boolean => {
        const scenario = as_array(field_of(OBJECT_CORPUS, "scenarios")).find((entry) => string_field(entry, "name") === step.scenario);
        const entry = as_array(field_of(scenario ?? {}, "steps"))[step.index] ?? {};
        const state_after = field_of(field_of(entry, "expect"), "state_after");
        return has_field(state_after, "staged") && field_of(state_after, "staged") !== null;
    };

    it.each(commit_refusals.map((step) => [`${step.scenario}/${step.name}`, step] as const))(
        "a commit answered as %s is reported after reading what is staged (D-090), and nothing else follows it",
        async (_name, refusal) => {
            const kept = staged_after(refusal);
            // Answered as the corpus's Gauge answers GetObjectTransferStatus with this plan's
            // transaction staged (fresh_install), or with nothing staged (abort).
            const status_answer = kept ? at("fresh_install", "transfer_status") : at("abort", "transfer_status");
            const run: InstallRun = {
                ...refused_run(refusal, "commit"),
                play: async (session) => {
                    const caught = await session.install(plan_for("Y", "T1")).catch((error: unknown) => error);
                    expect(caught).toBeInstanceOf(ObjectCommitRefusedError);
                    const error = caught as ObjectCommitRefusedError;
                    expect([error.status, error.detail_code]).toStrictEqual([refusal.expect.status, refusal.expect.detail_code]);
                    expect(error.what).toBe("CommitObjectTransfer");
                    expect(error.staging_kept).toBe(kept);
                }
            };
            // A refused commit restarts nothing: the played run ends at the commit, so the Gauge
            // stays connected for the status read.
            const fresh_scenario = object_scenario_named(run.scenario);
            const scenario = { ...fresh_scenario, steps: fresh_scenario.steps.slice(0, at("fresh_install", "commit").index + 1) };
            const device = new PlayedGauge(scenario, {
                mode: "installing",
                roles: new Map(Object.entries(run.roles ?? {})),
                extras: [status_answer],
                answer_with: new Map([["commit", refusal]])
            });
            await run.play(session_on(device), device);
            expect(device.failures).toStrictEqual([]);
            expect(device.played.slice(-2)).toStrictEqual(["commit", `(${status_answer.scenario}/transfer_status)`]);
            expect(device.remaining_extras()).toBe(0);
        }
    );

    it("finds refusals that keep staging and refusals that drop it", () => {
        const kept = commit_refusals.filter(staged_after).map((step) => step.name);
        expect(kept.length).toBeGreaterThan(0);
        expect(kept.length).toBeLessThan(commit_refusals.length);
    });

    it("reports staging as unknown when GetObjectTransferStatus does not answer after the refusal", async () => {
        // fresh_install restarts after its commit, so the played Gauge drops the link there and
        // the status read never gets an answer.
        const refusal = commit_refusals.find((step) => step.name === "staged_bytes_corrupt") as ObjectRequestStep;
        const device = new PlayedGauge(object_scenario_named("fresh_install"), {
            mode: "installing",
            roles: new Map([["transfer_status", "may_send"]]),
            extras: [],
            answer_with: new Map([["commit", refusal]])
        });
        const caught = await session_on(device).install(plan_for("Y", "T1")).catch((error: unknown) => error);
        expect(caught).toBeInstanceOf(ObjectCommitRefusedError);
        expect((caught as ObjectCommitRefusedError).staging_kept).toBeNull();
    });

    it("found refusals to play", () => {
        expect(begin_refusals.length).toBeGreaterThan(12);
        expect(commit_refusals.length).toBeGreaterThan(6);
    });
});

describe("a resume names this plan's transaction and manifest, or it begins afresh", () => {
    it("aborts a pending transaction that is not this plan's, then begins its own", async () => {
        // resume_after_reboot's Gauge holds T1 for Y. A plan for Y under T2 must not resume it.
        const scenario = object_scenario_named("resume_after_reboot");
        const device = new PlayedGauge(
            { ...scenario, steps: scenario.steps.slice(scenario.steps.findIndex((step) => step.op === "reboot") + 1) },
            { mode: "installing", roles: new Map([["resume", "must_not_send"], ["chunk_0", "must_not_send"], ["commit", "must_not_send"]]), extras: [], answer_with: new Map() }
        );
        const session = session_on(device);
        const outcome = await session.install(plan_for("Y", "T2")).catch((error: unknown) => error);
        // The scenario holds no abort, so the played run ends there: what matters is that the
        // session asked for the staged transaction and then tried to abort it, never resumed it.
        expect(device.played).toStrictEqual(["status", "transfer_status"]);
        // An AbortObjectTransfer naming the staged T1, which the scenario does not hold.
        expect(device.failures[0]).toMatch(/^a request of type 100 \(0a10101112/u);
        expect(outcome).toBeInstanceOf(Error);
    });
});
