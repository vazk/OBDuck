// G2 items 4 to 6, the provisioning session's half: `schema/testvectors/usb_exchanges_v1.json`.
//
// A played device answers the session's real `DeviceLink` traffic from the corpus, re-heading
// each answer with the session's own request ID, which the device forces to the corpus's through
// the session's request-id source. Per the corpus's `console_roles`:
//
// - `sends`: the request must be the step's, byte for byte except `unfixed_fields`, and arrive
//   at that point; `may_send` is played if it is the next request and skipped otherwise;
// - `must_not_send`: the request must never arrive;
// - `retry`: the earlier answer is withheld. The session reports a timeout and, not retrying on
//   that connection, ends the Console run there, as the corpus says;
// - `runner_built` and `setup`: the session does not send these, so a provisioning run skips
//   them. A live-view or status run is driven step by step through the session's public calls,
//   runner-built steps included where the session has a call for them.
//
// Every answer in the corpus also goes through the session's own readers, the same functions
// its flow uses, under every status a placeholder allows. The protocol client's half is
// `../protocol/usb_exchanges.test.ts`.

import { readFileSync } from "node:fs";
import { resolve } from "node:path";

import { describe, expect, it } from "vitest";

import {
    answer_rules,
    CONSOLE_SCENARIOS,
    event_record,
    field_mismatches,
    FIXTURE_DICTIONARY_SHA256,
    fixture_bundle,
    fixture_transaction,
    non_ok_statuses,
    request_steps,
    response_record,
    rule_mismatches,
    scenario_named,
    step_named,
    unfixed_paths,
    with_status,
    without_fields
} from "../protocol/exchange_corpus";
import type {
    ConsoleInputs,
    EventStep,
    ExchangeScenario,
    PlayedResponse,
    RequestStep
} from "../protocol/exchange_corpus";
import { DISCARD_REASON, RecordReader } from "../protocol/framing";
import type { UsbHeader } from "../protocol/framing";
import { ProvisioningBundle } from "../protocol/generated/provisioning";
import { decode_response_preamble } from "../protocol/messages";
import type { GetStatusResponse, SubscribeTelemetryResponse } from "../protocol/messages";
import { FLAG_REQUEST, MESSAGE_TYPE, STATUS_CODE } from "../protocol/usb_constants";
import { hex_from_bytes } from "../protocol/vector_corpus";
import { build_manifest } from "./bundle_builder";
import {
    CommitRefusedError,
    DeviceRefusedError,
    LinkLostError,
    ProvisionSession,
    read_abort_answer,
    read_begin_answer,
    read_chunk_answer,
    read_commit_answer,
    read_get_status_answer,
    read_hello_answer,
    read_provision_status_answer,
    read_subscribe_answer,
    read_unsubscribe_answer,
    VersionMismatchError
} from "./provision_session";
import type { DeviceLink, LinkHandlers, ProvisionPlan, ProvisionResult } from "./provision_session";
import { format_event, read_dictionary_labels } from "./telemetry_view";

const hex = hex_from_bytes;

const DICTIONARY = Uint8Array.from(readFileSync(resolve(__dirname, "../../../schema/generated/sigdict_canonical_v1.txt")));
const LABELS = read_dictionary_labels(DICTIONARY);

// --- the played device ---------------------------------------------------------

interface RunSetup {
    scenario: ExchangeScenario;
    /** `session`: the session drives itself and the device decides which step each request
     * is. `driver`: the runner calls the session step by step and names the step first. */
    mode: "session" | "driver";
    /** The step whose `driven_with` this run is. Null: the scenario's own inputs. */
    driven: RequestStep | null;
    /** A placeholder status replaced, by step name. */
    status_override: Map<string, number>;
    /** Play `alternate_response` at the retry step. */
    alternate: boolean;
    /** This step's answer is lost: the connection ends instead (docs/17 step 6). */
    lose_answer_of: string | null;
    /** This step is answered with another step's answer: a step name, or `scenario/step`. */
    answer_with: Map<string, string>;
}

const setup_for = (scenario: ExchangeScenario, mode: RunSetup["mode"], changes: Partial<RunSetup> = {}): RunSetup => ({
    scenario,
    mode,
    driven: null,
    status_override: new Map(),
    alternate: false,
    lose_answer_of: null,
    answer_with: new Map(),
    ...changes
});

/** The step whose answer is played at `step`: itself, or the one `answer_with` names. */
const answering_step = (step: RequestStep, setup: RunSetup): RequestStep => {
    const other = setup.answer_with.get(step.name);
    if (other === undefined) {
        return step;
    }
    const [scenario_name, step_name] = other.includes("/") ? other.split("/") : [setup.scenario.name, other];
    return step_named(scenario_named(scenario_name ?? ""), step_name ?? "");
};

/** What the device plays at `step`, every substitution applied. */
const played_response = (step: RequestStep, setup: RunSetup): PlayedResponse => {
    const source = answering_step(step, setup);
    const base = source === step && setup.alternate && step.alternate_response !== null
        ? step.alternate_response
        : source.response;
    if (base === null) {
        throw new Error(`${step.name} has no answer to play`);
    }
    const status = setup.status_override.get(step.name);
    return status === undefined ? base : { ...base, payload: with_status(base.payload, status) };
};

const SLCAN_PROBE = [0x56, 0x0d];

class PlayedDevice implements DeviceLink {
    readonly setup: RunSetup;
    readonly failures: string[] = [];
    /** Steps answered or withheld, in order. */
    readonly played: string[] = [];
    readonly requests: { connection: number; message_type: number }[] = [];
    ended: string | null = null;
    connection = 0;

    #handlers: LinkHandlers = { data: () => undefined, lost: () => undefined };
    #reader = new RecordReader();
    #open = false;
    #cursor = 0;
    #pending_end: number | null = null;
    #first_on_connection = true;
    #withheld: { step: RequestStep; request_id: number; payload: Uint8Array } | null = null;
    #forced_for: string | null = null;
    #fresh = 0x5e550000;
    #expecting: RequestStep | null = null;
    #expecting_drawn = false;
    readonly #retried: Set<string>;

    constructor(setup: RunSetup) {
        this.setup = setup;
        this.#retried = new Set(request_steps(setup.scenario).flatMap((step) => (step.retry_of === null ? [] : [step.retry_of])));
        // Another party's setup, and the connection it ended, come before this Console's.
        const steps = setup.scenario.steps;
        let first = 0;
        while (steps[first]?.op === "request" && (steps[first] as RequestStep).role === "setup") {
            first += 1;
        }
        const after = steps[first];
        if (first > 0 && after !== undefined && after.op !== "request" && after.op !== "event") {
            first += 1;
        }
        this.#cursor = first;
    }

    // DeviceLink

    set_handlers(handlers: LinkHandlers): void {
        this.#handlers = handlers;
    }

    open(): Promise<void> {
        if (this.ended !== null) {
            return Promise.reject(new Error(`the played run is over: ${this.ended}`));
        }
        if (this.#pending_end !== null) {
            this.#cursor = this.#pending_end + 1;
            this.#pending_end = null;
        } else if (this.connection > 0) {
            if (this.#withheld !== null) {
                this.ended = `the Console did not retry ${this.#withheld.step.name}: it reconnected`;
            } else {
                this.#fail_and_end(`a reconnect the scenario does not have, before step ${String(this.#cursor)}`);
            }
            return Promise.reject(new Error(`the played run is over: ${String(this.ended)}`));
        }
        this.connection += 1;
        this.#open = true;
        this.#reader = new RecordReader();
        this.#first_on_connection = true;
        return Promise.resolve();
    }

    close(): Promise<void> {
        this.#open = false;
        return Promise.resolve();
    }

    write(bytes: Uint8Array): Promise<void> {
        if (!this.#open) {
            return Promise.reject(new Error("the port is not open"));
        }
        if (bytes.length === SLCAN_PROBE.length && bytes.every((byte, index) => byte === SLCAN_PROBE[index])) {
            // The product interface ignores the SLCAN version query.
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

    // The session's request-id source: the corpus's ID for the step it is expected to send next.

    readonly draw = (): number => {
        if (this.setup.mode === "driver") {
            if (this.#expecting !== null && !this.#expecting_drawn) {
                this.#expecting_drawn = true;
                this.#forced_for = this.#expecting.name;
                return this.#expecting.request_id;
            }
        } else {
            for (let index = this.#cursor; index < this.setup.scenario.steps.length; index += 1) {
                const step = this.setup.scenario.steps[index];
                if (step === undefined || step.op !== "request") {
                    break;
                }
                if (!this.#in_run(step) || step.role === "must_not_send") {
                    continue;
                }
                if (step.role === "retry") {
                    break;
                }
                this.#forced_for = step.name;
                return step.request_id;
            }
        }
        this.#forced_for = null;
        this.#fresh += 1;
        return this.#fresh;
    };

    // The runner's controls in driver mode.

    expect_step(step: RequestStep): void {
        this.#expecting = step;
        this.#expecting_drawn = false;
    }

    end_connection_at(index: number): void {
        this.#pending_end = index;
        this.#open = false;
        this.#handlers.lost();
    }

    end_at_retry(step: RequestStep): void {
        this.ended = `the Console did not retry ${String(step.retry_of)}`;
    }

    push_event(step: EventStep): void {
        this.#handlers.data(event_record(step.payload));
    }

    is_withheld(step: RequestStep): boolean {
        return this.#retried.has(step.name);
    }

    // Matching.

    #in_run(step: RequestStep): boolean {
        if (step.role === "setup") {
            return false;
        }
        if (step.driven_with !== null) {
            return this.setup.driven === step;
        }
        return this.setup.mode === "driver" || step.role !== "runner_built";
    }

    #mismatch(step: RequestStep, header: UsbHeader, payload: Uint8Array): string | null {
        const out: string[] = [];
        if (header.flags !== FLAG_REQUEST) {
            out.push(`flags ${String(header.flags)}`);
        }
        if (header.major !== step.header.major || header.minor !== step.header.minor) {
            out.push(`header ${String(header.major)}.${String(header.minor)}`);
        }
        if (header.message_type !== step.message_type) {
            out.push(`type ${String(header.message_type)} where ${String(step.message_type)} is due`);
        }
        if (this.#forced_for === step.name && header.request_id !== step.request_id) {
            out.push(`request id ${String(header.request_id)} where ${String(step.request_id)} was drawn`);
        }
        const paths = [...unfixed_paths(step)];
        if (step.role === "runner_built" && step.message_type === MESSAGE_TYPE.HELLO) {
            // A runner-built Hello driven through connect() carries the session's own
            // console_version, which every `sends` Hello leaves unfixed.
            paths.push([3]);
        }
        const sent = hex(without_fields(payload, paths));
        const due = hex(without_fields(step.payload, paths));
        if (sent !== due) {
            out.push(`payload ${sent.slice(0, 96)} where ${due.slice(0, 96)} is due`);
        }
        return out.length === 0 ? null : out.join("; ");
    }

    #on_request(header: UsbHeader, payload: Uint8Array): void {
        if (this.ended !== null) {
            return;
        }
        this.requests.push({ connection: this.connection, message_type: header.message_type });
        if (this.#first_on_connection) {
            this.#first_on_connection = false;
            if (header.message_type !== MESSAGE_TYPE.HELLO) {
                this.failures.push(`connection ${String(this.connection)} began with type ${String(header.message_type)}, not Hello`);
            }
        }
        if (this.setup.mode === "driver") {
            const step = this.#expecting;
            this.#expecting = null;
            if (step === null) {
                this.#fail_and_end(`an unexpected request of type ${String(header.message_type)}`);
                return;
            }
            const mismatch = this.#mismatch(step, header, payload);
            if (mismatch !== null) {
                this.#fail_and_end(`${step.name}: ${mismatch}`);
                return;
            }
            this.#answer(step, header.request_id, payload);
            return;
        }

        const type = String(header.message_type);
        for (;;) {
            const step = this.setup.scenario.steps[this.#cursor];
            if (step === undefined) {
                this.#fail_and_end(`a request of type ${type} after the scenario's last step`);
                return;
            }
            if (step.op === "event") {
                this.#cursor += 1;
                continue;
            }
            if (step.op !== "request") {
                this.#fail_and_end(`a request of type ${type} on a connection the scenario ended at ${step.name}`);
                return;
            }
            if (!this.#in_run(step)) {
                this.#cursor += 1;
                continue;
            }
            if (step.role === "must_not_send") {
                if (header.message_type === step.message_type) {
                    this.#fail_and_end(`sent ${step.name}, which it must not: ${String(step.must)}`);
                    return;
                }
                this.#cursor += 1;
                continue;
            }
            if (step.role === "may_send" && header.message_type !== step.message_type) {
                this.#cursor += 1;
                continue;
            }
            if (step.role === "retry") {
                const withheld = this.#withheld;
                if (withheld !== null && header.request_id === withheld.request_id && hex(payload) === hex(withheld.payload)) {
                    this.#withheld = null;
                    this.#answer(step, header.request_id, payload);
                } else {
                    this.ended = `the Console did not retry ${String(step.retry_of)}: it sent type ${type}`;
                }
                return;
            }
            const mismatch = this.#mismatch(step, header, payload);
            if (mismatch !== null) {
                this.#fail_and_end(`${step.name}: ${mismatch}`);
                return;
            }
            this.#answer(step, header.request_id, payload);
            return;
        }
    }

    #response_for(step: RequestStep): PlayedResponse {
        return played_response(step, this.setup);
    }

    #answer(step: RequestStep, request_id: number, payload: Uint8Array): void {
        this.played.push(step.name);
        this.#cursor = step.index + 1;
        if (this.#retried.has(step.name)) {
            this.#withheld = { step, request_id, payload };
            return;
        }
        if (this.setup.lose_answer_of === step.name) {
            const next = this.setup.scenario.steps.slice(this.#cursor).find((entry) => entry.op !== "request" && entry.op !== "event");
            if (next === undefined) {
                this.#fail_and_end(`no connection end after ${step.name} to lose its answer in`);
                return;
            }
            this.#cursor = next.index;
            this.#end_connection(next.index);
            return;
        }
        const response = this.#response_for(step);
        const record = response_record(step, request_id, response.payload, response.header);
        queueMicrotask(() => {
            this.#handlers.data(record);
        });
        if (this.setup.mode === "session") {
            this.#end_connection_if_due();
        }
    }

    /** Ends the connection now when the next step the session could send lies beyond a
     * connection end in the scenario. */
    #end_connection_if_due(): void {
        for (let index = this.#cursor; index < this.setup.scenario.steps.length; index += 1) {
            const step = this.setup.scenario.steps[index];
            if (step === undefined || step.op === "event") {
                continue;
            }
            if (step.op !== "request") {
                this.#end_connection(index);
                return;
            }
            if (this.#in_run(step)) {
                return;
            }
        }
    }

    #end_connection(index: number): void {
        this.#pending_end = index;
        this.#open = false;
        queueMicrotask(() => {
            this.#handlers.lost();
        });
    }

    #fail_and_end(message: string): void {
        this.failures.push(message);
        this.ended = message;
    }
}

const session_for = (device: PlayedDevice, reports: string[]): ProvisionSession =>
    new ProvisionSession(device, {
        report: (line) => reports.push(line),
        request_timeout_ms: 40,
        reconnect_attempts: 3,
        reconnect_delay_ms: 0,
        slcan_probe_ms: 0,
        random_request_id: device.draw
    });

/** The in-run steps a session must send, in order: every `sends` step. */
const sends_steps = (setup: RunSetup): string[] =>
    request_steps(setup.scenario)
        .filter((step) => step.role === "sends" &&
            (step.driven_with === null || setup.driven === step))
        .map((step) => step.name);

// --- provisioning runs ---------------------------------------------------------

const plan_for = (bundle_name: string, transaction: string): ProvisionPlan => {
    const bundle = fixture_bundle(bundle_name);
    // The manifest as provision_cli builds it, from the bundle the Console holds.
    const contents = ProvisioningBundle.decode(bundle.bytes);
    const manifest = build_manifest(bundle.bytes, contents.device_id, contents.hardware, contents.project_id, contents.project_revision);
    expect(hex(manifest.sha256)).toBe(hex(bundle.sha256));
    return { bundle: bundle.bytes, manifest, transaction_id: fixture_transaction(transaction) };
};

interface ProvisionOutcome {
    device: PlayedDevice;
    reports: string[];
    result: ProvisionResult | null;
    error: unknown;
    /** What had been played when provision() resolved. */
    played_at_result: string[];
}

const run_provision = async (setup: RunSetup, bundle: string, transaction: string): Promise<ProvisionOutcome> => {
    const device = new PlayedDevice(setup);
    const reports: string[] = [];
    const session = session_for(device, reports);
    let result: ProvisionResult | null = null;
    let error: unknown = null;
    let played_at_result: string[] = [];
    try {
        result = await session.provision(plan_for(bundle, transaction));
        played_at_result = [...device.played];
    } catch (failure: unknown) {
        error = failure;
    }
    await session.close();
    return { device, reports, result, error, played_at_result };
};

type ProvisionExpectation =
    | { kind: "resolves"; revision: number; resumed: boolean; reconnects: number }
    | { kind: "ends_at_retry"; step: string }
    | { kind: "refused_here"; reason: RegExp }
    | { kind: "device_refused"; step: string }
    | { kind: "commit_refused"; step: string; staging_kept: boolean }
    | { kind: "fails"; reason: RegExp };

interface ProvisionCase {
    title: string;
    scenario: string;
    bundle: string;
    transaction: string;
    driven: string | null;
    changes: Partial<RunSetup>;
    expect: ProvisionExpectation;
}

const PROVISION_CASES: ProvisionCase[] = [
    {
        title: "provision_begin_chunk_status_commit",
        scenario: "provision_begin_chunk_status_commit", bundle: "B8", transaction: "T1",
        driven: null, changes: {},
        expect: { kind: "resolves", revision: 8, resumed: false, reconnects: 0 }
    },
    {
        title: "provision_begin_chunk_status_commit, the commit's answer lost in the restart",
        scenario: "provision_begin_chunk_status_commit", bundle: "B8", transaction: "T1",
        driven: null, changes: { lose_answer_of: "commit" },
        expect: { kind: "resolves", revision: 8, resumed: false, reconnects: 1 }
    },
    {
        title: "provision_begin_chunk_status_commit, the reconnecting Hello still at revision 7",
        scenario: "provision_begin_chunk_status_commit", bundle: "B8", transaction: "T1",
        driven: null, changes: { answer_with: new Map([["hello_after_commit", "hello"]]) },
        expect: { kind: "fails", reason: /after the commit the device reports revision 7/u }
    },
    {
        // D-090 part 2: after a refused commit the session reads GetProvisionStatus, which
        // says the transaction is gone (D-085), and stops there: no resume, abort or retry.
        title: "refused_commit_then_provision_status",
        scenario: "refused_commit_then_provision_status", bundle: "B8_ADDRESS_TWICE", transaction: "T39",
        driven: null, changes: {},
        expect: { kind: "commit_refused", step: "commit", staging_kept: false }
    },
    {
        // The same under another refusal's code, bad_sha256's: the status read decides.
        title: "refused_commit_then_provision_status, under bad_sha256's refusal",
        scenario: "refused_commit_then_provision_status", bundle: "B8_ADDRESS_TWICE", transaction: "T39",
        driven: null, changes: { answer_with: new Map([["commit", "bad_sha256/commit_manifest_digest"]]) },
        expect: { kind: "commit_refused", step: "commit", staging_kept: false }
    },

    {
        title: "duplicate_chunk_and_conflicting_overlap",
        scenario: "duplicate_chunk_and_conflicting_overlap", bundle: "B8", transaction: "T2",
        driven: null, changes: {},
        expect: { kind: "ends_at_retry", step: "chunk_0_retry" }
    },
    {
        title: "resume_after_cable_removal",
        scenario: "resume_after_cable_removal", bundle: "B8", transaction: "T3",
        driven: null, changes: {},
        expect: { kind: "resolves", revision: 8, resumed: true, reconnects: 1 }
    },
    {
        title: "power_loss_before_commit",
        scenario: "power_loss_before_commit", bundle: "B8", transaction: "T4",
        driven: null, changes: {},
        expect: { kind: "resolves", revision: 8, resumed: true, reconnects: 1 }
    },
    {
        // D-088: a pending transaction this Console's record does not name is aborted and
        // replaced without asking.
        title: "console_finds_another_transaction_pending",
        scenario: "console_finds_another_transaction_pending", bundle: "B8", transaction: "T17",
        driven: null, changes: {},
        expect: { kind: "resolves", revision: 8, resumed: false, reconnects: 0 }
    },
    {
        title: "console_respects_the_advertised_bundle_limit",
        scenario: "console_respects_the_advertised_bundle_limit", bundle: "B8", transaction: "T18",
        driven: null, changes: {},
        expect: {
            kind: "refused_here",
            // The scenario advertises one byte less than B8 holds.
            reason: new RegExp(`advertises max_bundle_bytes ${String(fixture_bundle("B8").bytes.length - 1)}`, "u")
        }
    },
    {
        title: "refusals_before_any_byte, driven with B8_WRONG_TARGET",
        scenario: "refusals_before_any_byte", bundle: "B8_WRONG_TARGET", transaction: "T5",
        driven: "begin_wrong_target", changes: {},
        expect: { kind: "refused_here", reason: /targets device f3f95835d70cce7ad508d316a43a11ea/u }
    },
    {
        // D-090 part 8: Hello shows revision 7 of this project, above B6's 6.
        title: "refusals_before_any_byte, driven with B6",
        scenario: "refusals_before_any_byte", bundle: "B6", transaction: "T6",
        driven: "begin_rollback", changes: {},
        expect: { kind: "refused_here", reason: /runs revision 7 of this project and the bundle is revision 6/u }
    },
    {
        title: "console_does_not_begin_a_rollback",
        scenario: "console_does_not_begin_a_rollback", bundle: "B8", transaction: "T44",
        driven: null, changes: {},
        expect: { kind: "refused_here", reason: /runs revision 9 of this project and the bundle is revision 8/u }
    },
    {
        title: "console_does_not_begin_into_another_project",
        scenario: "console_does_not_begin_into_another_project", bundle: "B8", transaction: "T45",
        driven: null, changes: {},
        expect: { kind: "refused_here", reason: /belongs to project 5ce1a2b3c4d5e6f708192a3b4c5d6e7f/u }
    },
    {
        // D-091: a state with no name is never healthy.
        title: "console_meets_an_unknown_provisioning_state",
        scenario: "console_meets_an_unknown_provisioning_state", bundle: "B8", transaction: "T43",
        driven: null, changes: {},
        expect: { kind: "refused_here", reason: /provisioning state 2147483647/u }
    },
    {
        title: "console_honours_a_smaller_advertised_chunk",
        scenario: "console_honours_a_smaller_advertised_chunk", bundle: "B8", transaction: "T46",
        driven: null, changes: {},
        expect: { kind: "resolves", revision: 8, resumed: false, reconnects: 0 }
    }
];

const played_status = (step: RequestStep, setup: RunSetup): number =>
    decode_response_preamble(played_response(step, setup).payload)?.status ?? -1;

const check_provision = (entry: ProvisionCase, setup: RunSetup, outcome: ProvisionOutcome): void => {
    const { device, error, result } = outcome;
    expect(device.failures, entry.title).toStrictEqual([]);
    const due = sends_steps(setup);
    const expectation = entry.expect;
    switch (expectation.kind) {
        case "resolves": {
            expect(error, `${entry.title}: ${String(error)}`).toBeNull();
            expect(device.played.filter((name) => due.includes(name)), entry.title).toStrictEqual(due);
            if (result === null) {
                return;
            }
            // docs/17 step 6: the revision is the reconnecting Hello's, and success is declared
            // only once that Hello has been answered.
            const final_hello = step_named(setup.scenario, due[due.length - 1] ?? "");
            expect(final_hello.message_type).toBe(MESSAGE_TYPE.HELLO);
            expect(outcome.played_at_result.at(-1), entry.title).toBe(final_hello.name);
            const wanted = answer_rules(setup.scenario, final_hello)[0]?.expectation?.fields ?? null;
            expect(wanted).not.toBeNull();
            if (wanted !== null) {
                expect(field_mismatches(result.device, wanted), entry.title).toStrictEqual([]);
            }
            expect(result.revision, entry.title).toBe(expectation.revision);
            expect(result.resumed, entry.title).toBe(expectation.resumed);
            expect(result.reconnects, entry.title).toBe(expectation.reconnects);
            return;
        }
        case "ends_at_retry": {
            // Timeout is a Console-side outcome: reported, never a device answer, and never a
            // success. The session does not retry on that connection, so the run ends here.
            const retry = step_named(setup.scenario, expectation.step);
            expect(device.ended, entry.title).toMatch(new RegExp(`did not retry ${String(retry.retry_of)}`, "u"));
            expect(error, entry.title).toBeInstanceOf(LinkLostError);
            expect(outcome.reports.some((line) => /timed out/u.test(line)), entry.title).toBe(true);
            const before = due.filter((name) => step_named(setup.scenario, name).index < retry.index);
            expect(device.played, entry.title).toStrictEqual(before);
            return;
        }
        case "refused_here": {
            expect(error, entry.title).toBeInstanceOf(Error);
            expect(error, entry.title).not.toBeInstanceOf(DeviceRefusedError);
            expect(error, entry.title).not.toBeInstanceOf(LinkLostError);
            expect(String(error), entry.title).toMatch(expectation.reason);
            expect(device.requests.map((request) => request.message_type), entry.title).toStrictEqual([MESSAGE_TYPE.HELLO]);
            return;
        }
        case "device_refused": {
            const step = step_named(setup.scenario, expectation.step);
            expect(error, entry.title).toBeInstanceOf(DeviceRefusedError);
            if (!(error instanceof DeviceRefusedError)) {
                return;
            }
            expect(error.status, entry.title).toBe(played_status(step, setup));
            const source = answering_step(step, setup);
            const detail = answer_rules(scenario_named(source.scenario), source)[0]?.expectation?.detail_code ?? null;
            if (detail !== null) {
                expect(error.detail_code, entry.title).toBe(detail);
            }
            // Nothing follows the refusal on that transaction: no chunk, no commit, no status
            // query, no abort and no resume. A refused commit drops staging (D-085), and the
            // session treats the transaction as gone.
            const before = due.filter((name) => step_named(setup.scenario, name).index < step.index);
            expect(device.played, entry.title).toStrictEqual([...before, step.name]);
            expect(device.requests, entry.title).toHaveLength(device.played.length);
            return;
        }
        case "commit_refused": {
            // D-090 part 2: the refusal is reported, and the only request after it is the
            // GetProvisionStatus the corpus's sends step names. Whether staging survived is what
            // that answer said, never inferred from the code.
            const step = step_named(setup.scenario, expectation.step);
            expect(error, entry.title).toBeInstanceOf(CommitRefusedError);
            if (!(error instanceof CommitRefusedError)) {
                return;
            }
            expect(error.status, entry.title).toBe(played_status(step, setup));
            expect(error.staging_kept, entry.title).toBe(expectation.staging_kept);
            expect(device.played, entry.title).toStrictEqual(due);
            expect(device.requests.map((request) => request.message_type).at(-1), entry.title).toBe(MESSAGE_TYPE.GET_PROVISION_STATUS);
            expect(device.requests, entry.title).toHaveLength(device.played.length);
            return;
        }
        case "fails": {
            expect(result, entry.title).toBeNull();
            expect(String(error), entry.title).toMatch(expectation.reason);
            expect(device.played.filter((name) => due.includes(name)), entry.title).toStrictEqual(due);
            return;
        }
    }
};

/**
 * The played steps whose answer, as played, is a refusal. The session must handle each the same
 * under every other non-OK status, the unknown ones included (D-091): a placeholder's status is
 * not fixed, and a fixed one is still not something the session branches on (D-090 part 1).
 */
const refusal_steps = (setup: RunSetup, names: readonly string[]): RequestStep[] =>
    names.map((name) => step_named(setup.scenario, name)).filter((step) => {
        const source = answering_step(step, setup);
        return played_status(step, setup) !== STATUS_CODE.OK &&
            answer_rules(scenario_named(source.scenario), source).every((rule) => rule.expectation?.outcome === "refused");
    });

// --- driven runs: status and the live view ------------------------------------

interface DrivenOutcome {
    value: unknown;
    error: unknown;
    lines: string[];
}

const drivable = (step: RequestStep): boolean =>
    step.role !== "setup" && step.role !== "must_not_send" && step.driven_with === null &&
    step.header.major === 1 && step.header.minor === 0 &&
    (step.role === "retry" || [
        MESSAGE_TYPE.HELLO,
        MESSAGE_TYPE.GET_STATUS,
        MESSAGE_TYPE.SUBSCRIBE_TELEMETRY,
        MESSAGE_TYPE.UNSUBSCRIBE_TELEMETRY,
        MESSAGE_TYPE.ABORT_PROVISION
    ].some((type) => type === step.message_type));

const bytes_field = (step: RequestStep, key: string): Uint8Array => {
    const fields = step.fields as Record<string, unknown>;
    const value = fields[key];
    if (typeof value !== "string") {
        throw new Error(`${step.name}: no ${key}`);
    }
    return Uint8Array.from(Buffer.from(value, "hex"));
};

const number_of = (step: RequestStep, key: string): number => {
    const value = (step.fields as Record<string, unknown>)[key];
    if (typeof value !== "number") {
        throw new Error(`${step.name}: no ${key}`);
    }
    return value;
};

/** One step through the session's public call for it. A `sends` subscription uses the
 * Console's own inputs; a runner-built one the step's fields. */
const call_for = (session: ProvisionSession, step: RequestStep, inputs: ConsoleInputs | null): Promise<unknown> => {
    switch (step.message_type) {
        case MESSAGE_TYPE.HELLO:
            return session.connect();
        case MESSAGE_TYPE.GET_STATUS:
            return session.get_status();
        case MESSAGE_TYPE.SUBSCRIBE_TELEMETRY:
            if (step.role === "sends") {
                if (inputs?.requested_hz === null || inputs?.requested_hz === undefined || inputs.dictionary_sha256 === null) {
                    throw new Error(`${step.name}: the scenario gives no live-view inputs`);
                }
                return session.subscribe_telemetry(inputs.requested_hz, inputs.dictionary_sha256);
            }
            return session.subscribe_telemetry(number_of(step, "requested_hz"), bytes_field(step, "expected_dictionary_sha256_hex"));
        case MESSAGE_TYPE.UNSUBSCRIBE_TELEMETRY:
            return session.unsubscribe_telemetry();
        case MESSAGE_TYPE.ABORT_PROVISION:
            return session.abort(bytes_field(step, "transaction_id_hex"));
        default:
            throw new Error(`${step.name}: the session has no call for type ${String(step.message_type)}`);
    }
};

interface DriverRun {
    device: PlayedDevice;
    outcomes: Map<string, DrivenOutcome>;
}

const run_driver = async (setup: RunSetup): Promise<DriverRun> => {
    const device = new PlayedDevice(setup);
    const session = session_for(device, []);
    const outcomes = new Map<string, DrivenOutcome>();
    let lines: string[] = [];
    session.on_telemetry((event) => {
        lines.push(format_event(event, LABELS));
    });
    for (const step of setup.scenario.steps) {
        if (device.ended !== null) {
            break;
        }
        if (step.op === "event") {
            lines = [];
            device.push_event(step);
            outcomes.set(step.name, { value: null, error: null, lines });
            continue;
        }
        if (step.op !== "request") {
            device.end_connection_at(step.index);
            continue;
        }
        if (!drivable(step)) {
            continue;
        }
        if (step.role === "retry") {
            // The session has no call that retries a request, so the Console run ends here.
            device.end_at_retry(step);
            break;
        }
        device.expect_step(step);
        try {
            outcomes.set(step.name, { value: await call_for(session, step, setup.scenario.inputs), error: null, lines: [] });
        } catch (failure: unknown) {
            outcomes.set(step.name, { value: null, error: failure, lines: [] });
        }
    }
    session.on_telemetry(null);
    await session.close();
    return { device, outcomes };
};

/** What the session's call must have done with the step's answer. */
const check_driven_step = (setup: RunSetup, run: DriverRun, step: RequestStep): void => {
    const label = `${setup.scenario.name}/${step.name}`;
    const outcome = run.outcomes.get(step.name);
    expect(outcome, `${label} was not driven`).toBeDefined();
    if (outcome === undefined || step.response === null) {
        return;
    }
    if (run.device.is_withheld(step)) {
        expect(outcome.error, label).toBeInstanceOf(LinkLostError);
        expect(String(outcome.error), label).toMatch(/timed out/u);
        return;
    }
    if (step.response.header !== null && step.response.header.major !== 1) {
        // An answer under another major never reaches the session as an answer. The session
        // reports the device's major instead of waiting for a timeout, so discovery can show it.
        expect(outcome.error, label).toBeInstanceOf(VersionMismatchError);
        expect((outcome.error as VersionMismatchError).device_major, label).toBe(step.response.header.major);
        return;
    }
    const status = played_status(step, setup);
    if (status === STATUS_CODE.OK) {
        expect(outcome.error, `${label}: ${String(outcome.error)}`).toBeNull();
        const wanted = answer_rules(setup.scenario, step).find((rule) => rule.expectation !== null)?.expectation?.fields ?? null;
        if (wanted !== null && outcome.value !== undefined) {
            expect(field_mismatches(outcome.value, wanted), label).toStrictEqual([]);
        }
        return;
    }
    expect(outcome.error, label).toBeInstanceOf(DeviceRefusedError);
    if (outcome.error instanceof DeviceRefusedError) {
        expect(outcome.error.status, label).toBe(status);
        const detail = answer_rules(setup.scenario, step)[0]?.expectation?.detail_code ?? null;
        if (detail !== null) {
            expect(outcome.error.detail_code, label).toBe(detail);
        }
    }
};

const unit_text = (slot: number, value: number): string => {
    const label = LABELS.slots.get(slot);
    const name = label?.name ?? `slot ${String(slot)}`;
    return label?.unit === "bool" ? `${name} ${String(Math.round(value))}` : `${name} ${value.toFixed(2)}`;
};

/** An event's `decode` and `renders`, read off what the session handed the view. */
const check_event = (scenario: ExchangeScenario, step: EventStep, outcome: DrivenOutcome | undefined): void => {
    const label = `${scenario.name}/${step.name}`;
    expect(outcome, label).toBeDefined();
    const lines = outcome?.lines ?? [];
    if (step.decode === "fails") {
        // Refused whole: nothing reaches the view, and nothing is truncated into it.
        expect(lines, label).toStrictEqual([]);
        return;
    }
    expect(lines, label).toHaveLength(1);
    const line = lines[0] ?? "";
    if (!step.renders) {
        expect(line, label).toContain("REFUSED");
        for (const signal of step.signals) {
            expect(line, label).not.toContain(unit_text(signal.slot, signal.value));
        }
        return;
    }
    expect(line, label).not.toContain("REFUSED");
    const stale = new Set(step.ages.filter((age) => age.stale).map((age) => age.acquisition_group));
    for (const signal of step.signals) {
        const name = LABELS.slots.get(signal.slot)?.name ?? `slot ${String(signal.slot)}`;
        if (signal.valid && !stale.has(signal.acquisition_group)) {
            expect(line, label).toContain(unit_text(signal.slot, signal.value));
        } else {
            // Invalid, or in a stale group: no-data, never a number (invariant 2).
            expect(line, label).toContain(`${name} --`);
        }
    }
};

interface DriverCase {
    scenario: string;
    /** The step the run ends at, where the session has no retry. */
    ends_at: string | null;
}

const DRIVER_CASES: DriverCase[] = [
    { scenario: "hello_then_get_status", ends_at: null },
    { scenario: "hello_under_an_unsupported_major", ends_at: null },
    { scenario: "console_meets_a_newer_minor_device", ends_at: null },
    { scenario: "console_meets_a_device_without_major_1", ends_at: null },
    { scenario: "duplicate_ordinary_requests_and_the_connection_cache", ends_at: "unsubscribe_retry" },
    { scenario: "refusals_before_any_byte", ends_at: null },
    { scenario: "bad_sha256", ends_at: null },
    { scenario: "commit_refused_until_length_and_digest_match", ends_at: null },
    { scenario: "abort_and_replace", ends_at: null },
    // Runner-built after Hello: bytes, requests or chunk sizes a session never sends. What is
    // driven is their Hellos, status reads and aborts; every answer still goes through the
    // session's readers below.
    { scenario: "commit_refused_for_its_content", ends_at: null },
    { scenario: "commit_refusals_that_leave_staging", ends_at: null },
    { scenario: "chunk_refusals_that_leave_staging", ends_at: null },
    { scenario: "a_chunk_past_the_declared_size", ends_at: null },
    { scenario: "a_resume_under_another_digest_is_not_a_resume", ends_at: null },
    { scenario: "chunks_naming_no_transaction", ends_at: null },
    { scenario: "subscribe_and_unsubscribe", ends_at: null },
    { scenario: "telemetry_events", ends_at: null }
];

const check_driver = (entry: DriverCase, setup: RunSetup, run: DriverRun): void => {
    expect(run.device.failures, entry.scenario).toStrictEqual([]);
    const scenario = setup.scenario;
    let reached_end = false;
    for (const step of scenario.steps) {
        if (step.op === "event") {
            check_event(scenario, step, run.outcomes.get(step.name));
            continue;
        }
        if (step.op !== "request" || !drivable(step)) {
            continue;
        }
        if (step.name === entry.ends_at) {
            expect(run.device.ended, entry.scenario).toMatch(/did not retry/u);
            reached_end = true;
            break;
        }
        check_driven_step(setup, run, step);
    }
    expect(reached_end, entry.scenario).toBe(entry.ends_at !== null);
};

// --- the suite -----------------------------------------------------------------

describe("usb_exchanges_v1.json through ProvisionSession", () => {
    it("runs every scenario the Console runs, or names why not", () => {
        const run = new Set([...PROVISION_CASES.map((entry) => entry.scenario), ...DRIVER_CASES.map((entry) => entry.scenario)]);
        // Every step is runner-built under header 1.1, which the Console never sends: the
        // protocol client's suite decodes its answers.
        const not_run = ["hello_with_a_newer_console_minor"];
        expect([...run, ...not_run].sort()).toStrictEqual(CONSOLE_SCENARIOS.map((scenario) => scenario.name).sort());
        expect(FIXTURE_DICTIONARY_SHA256).toStrictEqual(LABELS.identity);
    });

    for (const entry of PROVISION_CASES) {
        it(entry.title, async () => {
            const scenario = scenario_named(entry.scenario);
            const driven = entry.driven === null ? null : step_named(scenario, entry.driven);
            const setup = setup_for(scenario, "session", { driven, ...entry.changes });
            const outcome = await run_provision(setup, entry.bundle, entry.transaction);
            check_provision(entry, setup, outcome);
            if (entry.changes.lose_answer_of === "commit") {
                expect(outcome.reports).toContain("commit confirmed by the reconnecting Hello");
            }

            // The same handling under every other non-OK status.
            for (const step of refusal_steps(setup, outcome.device.played)) {
                for (const status of non_ok_statuses().filter((code) => code !== played_status(step, setup))) {
                    const variant = setup_for(scenario, "session", {
                        driven,
                        ...entry.changes,
                        status_override: new Map([[step.name, status]])
                    });
                    check_provision(entry, variant, await run_provision(variant, entry.bundle, entry.transaction));
                }
            }
        });
    }

    for (const entry of DRIVER_CASES) {
        it(`${entry.scenario}, driven through the session's calls`, async () => {
            const scenario = scenario_named(entry.scenario);
            const setup = setup_for(scenario, "driver");
            const run = await run_driver(setup);
            check_driver(entry, setup, run);

            const driven = [...run.outcomes.keys()];
            for (const step of refusal_steps(setup, driven.filter((name) => request_steps(scenario).some((candidate) => candidate.name === name)))) {
                for (const status of non_ok_statuses().filter((code) => code !== played_status(step, setup))) {
                    const variant = setup_for(scenario, "driver", { status_override: new Map([[step.name, status]]) });
                    check_driver(entry, variant, await run_driver(variant));
                }
            }
        });
    }

    it("decodes values only under the dictionary the subscription names", async () => {
        // subscribe_and_unsubscribe/subscribe_whatever_is_active: an empty expectation takes
        // whatever is active, and the answer must name the dictionary GetStatus just reported,
        // which is the one this Console labels values with.
        const scenario = scenario_named("subscribe_and_unsubscribe");
        const run = await run_driver(setup_for(scenario, "driver"));
        const status = run.outcomes.get("get_status_before_empty_expectation")?.value as GetStatusResponse | undefined;
        const granted = run.outcomes.get("subscribe_whatever_is_active")?.value as SubscribeTelemetryResponse | undefined;
        expect(status?.report).toBeDefined();
        expect(granted).toBeDefined();
        expect(hex(granted?.dictionary_sha256 ?? new Uint8Array(0))).toBe(hex(status?.report?.dictionary_sha256 ?? new Uint8Array(1)));
        expect(hex(granted?.dictionary_sha256 ?? new Uint8Array(0))).toBe(hex(LABELS.identity));
    });
});

// --- every answer through the session's own readers ------------------------------

const READERS: Partial<Record<number, (payload: Uint8Array) => unknown>> = {
    [MESSAGE_TYPE.HELLO]: read_hello_answer,
    [MESSAGE_TYPE.GET_STATUS]: read_get_status_answer,
    [MESSAGE_TYPE.BEGIN_PROVISION]: read_begin_answer,
    [MESSAGE_TYPE.WRITE_PROVISION_CHUNK]: (payload) => read_chunk_answer(payload, 0),
    [MESSAGE_TYPE.GET_PROVISION_STATUS]: read_provision_status_answer,
    [MESSAGE_TYPE.COMMIT_PROVISION]: read_commit_answer,
    [MESSAGE_TYPE.ABORT_PROVISION]: read_abort_answer,
    [MESSAGE_TYPE.SUBSCRIBE_TELEMETRY]: read_subscribe_answer,
    [MESSAGE_TYPE.UNSUBSCRIBE_TELEMETRY]: read_unsubscribe_answer
};

/**
 * The session's judgement of one answer: OK gives back the decoded answer, which meets the step's
 * fields; any other status is a DeviceRefusedError carrying that status and the detail, never a
 * success. `duplicate_accepted` and `already_active` are acceptances.
 */
const judge = (scenario: ExchangeScenario, step: RequestStep, payload: Uint8Array): void => {
    const reader = READERS[step.message_type];
    if (reader === undefined) {
        throw new Error(`no reader for type ${String(step.message_type)}`);
    }
    const label = `${scenario.name}/${step.name}`;
    const preamble = decode_response_preamble(payload);
    expect(preamble, label).not.toBeNull();
    if (preamble === null) {
        return;
    }
    let value: unknown = null;
    let error: unknown = null;
    try {
        value = reader(payload);
    } catch (failure: unknown) {
        error = failure;
    }
    // A refusal reaches the caller as an error, without the answer's other fields; the protocol
    // client's suite compares those.
    const results = answer_rules(scenario, step).map((rule) =>
        rule_mismatches(
            rule.expectation === null || preamble.status === STATUS_CODE.OK
                ? rule
                : { ...rule, expectation: { ...rule.expectation, fields: null } },
            payload,
            value,
            preamble.status,
            preamble.detail_code
        ));
    expect(results.some((mismatches) => mismatches.length === 0), `${label}: ${JSON.stringify(results)}`).toBe(true);
    if (preamble.status === STATUS_CODE.OK) {
        expect(error, `${label}: ${String(error)}`).toBeNull();
        return;
    }
    expect(value, label).toBeNull();
    expect(error, label).toBeInstanceOf(DeviceRefusedError);
    if (error instanceof DeviceRefusedError) {
        expect(error.status, label).toBe(preamble.status);
        expect(error.detail_code, label).toBe(preamble.detail_code);
    }
};

describe("every corpus answer through the session's readers", () => {
    for (const scenario of CONSOLE_SCENARIOS) {
        it(scenario.name, () => {
            let judged = 0;
            for (const step of request_steps(scenario)) {
                const responses = [step.response, step.alternate_response].filter((entry): entry is PlayedResponse => entry !== null);
                for (const response of responses) {
                    if (READERS[step.message_type] === undefined) {
                        continue;
                    }
                    judge(scenario, step, response.payload);
                    judged += 1;
                    if (!response.placeholder.includes("status")) {
                        continue;
                    }
                    const played = decode_response_preamble(response.payload)?.status ?? -1;
                    const not_fixed = answer_rules(scenario, step).some((rule) => rule.expectation?.outcome === "not_fixed");
                    const others = non_ok_statuses().filter((code) => code !== played);
                    for (const status of not_fixed && played !== STATUS_CODE.OK ? [STATUS_CODE.OK, ...others] : others) {
                        judge(scenario, step, with_status(response.payload, status));
                        judged += 1;
                    }
                }
            }
            expect(judged, scenario.name).toBeGreaterThan(0);
        });
    }
});
