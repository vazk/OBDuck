// Wire-format class 10, the Console's half: `schema/testvectors/admin_envelope_v1.json`.
//
// The file's `how_to_run` is the contract. The Console derives the four keys; encodes every
// Console → Hub body from `fields` byte for byte and seals it to `envelope_hex`; opens and
// decodes every Hub → Console envelope; re-seals every scenario step that records a body under
// one of its own keys, tampering and header changes included, to the step's exact bytes; and
// reads every step's answer as D-098 says: a sealed answer that names this request is the
// outcome its status names, and a plain refusal or no answer is unknown until a sealed answer
// settles it. The Hub firmware runs the same file as the target, its check orders and its state.
//
// The Console's own builders are checked against the same steps: each step a Console could
// send is built to its exact bytes, and each it must not send is refused for its reason.

import { describe, expect, it } from "vitest";

import {
    as_array,
    as_object,
    field_of,
    has_field,
    hex_field,
    hex_from_bytes,
    load_vector,
    number_field,
    string_field
} from "./vector_corpus";
import type { JsonValue } from "./vector_corpus";
import {
    challenges_answered,
    code_of,
    command_result_from,
    encode_answer_from,
    encode_body_from,
    field_mismatches,
    request_steps,
    reseal_step,
    roster_request_from,
    runtime_command_from,
    status_report_from
} from "./e2e_corpus";
import type { RequestStep } from "./e2e_corpus";
import { decode_challenge, decode_roster_result, decode_runtime_result } from "./admin_messages";
import { encode_command_result } from "./commands";
import type { CommandRefusalValue } from "./commands";
import { aead_open } from "./aead";
import {
    ANSWER_FAULT,
    build_challenge_request,
    build_roster_request,
    build_runtime_command,
    derive_admin_keys,
    desired_state_holds,
    DIRECTION,
    E2E_MAGIC,
    E2E_MAJOR,
    E2E_MINOR,
    E2E_REFUSAL,
    HubRuntimeView,
    LABEL_ADMIN_SALT,
    LABEL_ROSTER_C2H,
    LABEL_ROSTER_H2C,
    LABEL_RUNTIME_C2H,
    LABEL_RUNTIME_H2C,
    open_target_answer,
    PURPOSE,
    read_challenge_answer,
    read_roster_answer,
    read_runtime_answer,
    ROSTER_KIND,
    roster_route,
    RUNTIME_KIND,
    runtime_route,
    seal_console_request,
    seal_envelope,
    timeout_reportable,
    UNSETTLED
} from "./e2e_envelope";
import type { E2eAnswer, E2eOutcome, E2eRefusalValue, E2eRoute, PendingRuntime, PendingTransaction } from "./e2e_envelope";
import { DETAIL_CODE, STATUS_CODE } from "./usb_constants";

// --- the corpus -----------------------------------------------------------------------

const file = load_vector("admin_envelope_v1.json");
const constants = field_of(file, "constants");
const kdf = field_of(file, "kdf");
const fixture = field_of(file, "fixture");
const STATUS_CODES = field_of(constants, "status_codes");
const DETAIL_CODES = field_of(constants, "detail_codes");

const PROJECT_ID = hex_field(fixture, "project_id_hex");
const HUB_ID = hex_field(fixture, "hub_id_hex");
const CONSOLE_ID = hex_field(fixture, "console_id_hex");
const BRIDGE_KEY = hex_field(fixture, "bridge_key_hex");
const ADMIN_KEY = hex_field(field_of(kdf, "inputs"), "project_admin_key_hex");

const keys = derive_admin_keys(ADMIN_KEY, PROJECT_ID, HUB_ID);
const ROSTER = roster_route(keys, PROJECT_ID, HUB_ID);
const RUNTIME = runtime_route(keys, PROJECT_ID, HUB_ID);

const route_of = (purpose: number): E2eRoute => (purpose === PURPOSE.RUNTIME ? RUNTIME : ROSTER);

/** The keys the Console holds, by the names the corpus gives them. */
const CONSOLE_KEYS: ReadonlyMap<string, Uint8Array> = new Map([
    ["roster_c2h", keys.roster_c2h],
    ["runtime_c2h", keys.runtime_c2h]
]);

const roster_scenarios = as_array(field_of(file, "roster_scenarios"));
const runtime_scenarios = as_array(field_of(file, "runtime_scenarios"));
const all_scenarios = [...roster_scenarios, ...runtime_scenarios];
const steps = request_steps(all_scenarios);
const challenges = challenges_answered(roster_scenarios);

const fixed_nonce = (nonce: Uint8Array) => (count: number): Uint8Array => {
    expect(count).toBe(nonce.length);
    return Uint8Array.from(nonce);
};

const status_of = (name: string): number => code_of(STATUS_CODES, name);
const detail_of = (name: string): number => code_of(DETAIL_CODES, name);

/** The step that built an envelope: the step itself, or the one a replay repeats. */
const source_of = (entry: RequestStep): JsonValue => {
    const source = entry.built ? entry.step : entry.original;
    if (source === null) {
        throw new Error(`${entry.label} repeats no earlier envelope`);
    }
    return source;
};

// --- keys ---------------------------------------------------------------------------------

describe("class 10 keys", () => {
    const labels = field_of(kdf, "labels_ascii");
    const want = field_of(kdf, "expected");

    it("states the labels this module uses", () => {
        expect(string_field(labels, "salt")).toBe(LABEL_ADMIN_SALT);
        expect(string_field(labels, "roster_c2h")).toBe(LABEL_ROSTER_C2H);
        expect(string_field(labels, "roster_h2c")).toBe(LABEL_ROSTER_H2C);
        expect(string_field(labels, "runtime_c2h")).toBe(LABEL_RUNTIME_C2H);
        expect(string_field(labels, "runtime_h2c")).toBe(LABEL_RUNTIME_H2C);
    });

    it("derives the salt, the PRK and every purpose and direction key exactly", () => {
        const inputs = field_of(kdf, "inputs");
        expect(hex_from_bytes(hex_field(inputs, "project_id_hex"))).toBe(hex_from_bytes(PROJECT_ID));
        expect(hex_from_bytes(hex_field(inputs, "hub_id_hex"))).toBe(hex_from_bytes(HUB_ID));
        for (const name of ["salt", "prk", "roster_c2h", "roster_h2c", "runtime_c2h", "runtime_h2c"] as const) {
            expect(hex_from_bytes(keys[name]), name).toBe(string_field(want, `${name}_hex`));
        }
    });

    it("gives each purpose and direction its own key, and the routes use them that way round", () => {
        const all = [keys.roster_c2h, keys.roster_h2c, keys.runtime_c2h, keys.runtime_h2c].map(hex_from_bytes);
        expect(new Set(all).size).toBe(4);
        expect(hex_from_bytes(ROSTER.console_to_target)).toBe(string_field(want, "roster_c2h_hex"));
        expect(hex_from_bytes(ROSTER.target_to_console)).toBe(string_field(want, "roster_h2c_hex"));
        expect(hex_from_bytes(RUNTIME.console_to_target)).toBe(string_field(want, "runtime_c2h_hex"));
        expect(hex_from_bytes(RUNTIME.target_to_console)).toBe(string_field(want, "runtime_h2c_hex"));
    });

    it("refuses a key or an ID of the wrong length", () => {
        expect(() => derive_admin_keys(ADMIN_KEY.slice(1), PROJECT_ID, HUB_ID)).toThrow(RangeError);
        expect(() => derive_admin_keys(ADMIN_KEY, PROJECT_ID.slice(1), HUB_ID)).toThrow(RangeError);
        expect(() => derive_admin_keys(ADMIN_KEY, PROJECT_ID, new Uint8Array(17))).toThrow(RangeError);
    });
});

// --- byte-exact envelopes ---------------------------------------------------------------------

const envelopes = as_array(field_of(file, "envelopes"));

/** The request kind an exact answer envelope answers. */
const REQUEST_FOR_ANSWER: Readonly<Record<string, number>> = {
    [`${PURPOSE.ROSTER}/${ROSTER_KIND.ADMIN_CHALLENGE}`]: ROSTER_KIND.ADMIN_CHALLENGE_REQUEST,
    [`${PURPOSE.ROSTER}/${ROSTER_KIND.ROSTER_RESULT}`]: ROSTER_KIND.ROSTER_REQUEST,
    [`${PURPOSE.RUNTIME}/${RUNTIME_KIND.RUNTIME_RESULT}`]: RUNTIME_KIND.RUNTIME_COMMAND
};

describe("class 10 envelopes, byte for byte", () => {
    for (const entry of envelopes) {
        const name = string_field(entry, "name");
        const purpose = number_field(entry, "purpose");
        const direction = number_field(entry, "direction");
        const kind = number_field(entry, "kind");
        const route = route_of(purpose);
        const body = field_of(entry, "body");
        const nonce = hex_field(entry, "nonce_hex");
        const envelope = hex_field(entry, "envelope_hex");

        it(`${name}: the body encodes to body_hex and seals to envelope_hex`, () => {
            const encoded = encode_body_from(body);
            expect(hex_from_bytes(encoded)).toBe(string_field(body, "body_hex"));
            const key = direction === DIRECTION.CONSOLE_TO_TARGET ? route.console_to_target : route.target_to_console;
            expect(string_field(entry, "key")).toBe(
                `${purpose === PURPOSE.ROSTER ? "roster" : "runtime"}_${direction === DIRECTION.CONSOLE_TO_TARGET ? "c2h" : "h2c"}`
            );
            const sealed = seal_envelope(
                { magic: E2E_MAGIC, major: E2E_MAJOR, minor: E2E_MINOR, purpose, direction, kind, project_id: PROJECT_ID, target_id: HUB_ID, nonce },
                key,
                encoded
            );
            expect(hex_from_bytes(sealed.slice(0, 52))).toBe(string_field(entry, "header_hex"));
            expect(hex_from_bytes(sealed.slice(52, sealed.length - 16))).toBe(string_field(entry, "ciphertext_hex"));
            expect(hex_from_bytes(sealed.slice(sealed.length - 16))).toBe(string_field(entry, "tag_hex"));
            expect(hex_from_bytes(sealed)).toBe(string_field(entry, "envelope_hex"));
            expect(sealed.length).toBe(number_field(entry, "envelope_length"));
        });

        if (direction === DIRECTION.CONSOLE_TO_TARGET) {
            it(`${name}: the Console's sealer gives the same bytes under the same nonce`, () => {
                const built = seal_console_request(route, kind, encode_body_from(body), null, fixed_nonce(nonce));
                expect(built.ok).toBe(true);
                expect(built.ok && hex_from_bytes(built.envelope)).toBe(hex_from_bytes(envelope));
            });

            it(`${name}: reflected back as an answer, it does not open`, () => {
                const opened = open_target_answer(route, kind, envelope);
                expect(opened).toStrictEqual({ ok: false, fault: ANSWER_FAULT.NOT_AN_ANSWER });
            });
        } else {
            const request_kind = REQUEST_FOR_ANSWER[`${purpose}/${kind}`] as number;

            it(`${name}: the Console opens it and decodes every field`, () => {
                const opened = open_target_answer(route, request_kind, envelope);
                expect(opened.ok).toBe(true);
                if (!opened.ok) {
                    return;
                }
                expect(hex_from_bytes(opened.body)).toBe(string_field(body, "body_hex"));
                const decoded =
                    kind === ROSTER_KIND.ADMIN_CHALLENGE && purpose === PURPOSE.ROSTER
                        ? decode_challenge(opened.body)
                        : purpose === PURPOSE.RUNTIME
                          ? decode_runtime_result(opened.body)
                          : decode_roster_result(opened.body);
                expect(field_mismatches(decoded, field_of(body, "fields"))).toStrictEqual([]);
            });

            it(`${name}: no other purpose's key opens it, and its own route refuses it as a request`, () => {
                const other = purpose === PURPOSE.ROSTER ? RUNTIME : ROSTER;
                const moved = Uint8Array.from(envelope);
                moved[3] = other.purpose;
                moved[5] = other.purpose === PURPOSE.RUNTIME ? RUNTIME_KIND.RUNTIME_RESULT : ROSTER_KIND.ROSTER_RESULT;
                const other_request = other.purpose === PURPOSE.RUNTIME ? RUNTIME_KIND.RUNTIME_COMMAND : ROSTER_KIND.ROSTER_REQUEST;
                expect(open_target_answer(other, other_request, envelope).ok).toBe(false);
                expect(open_target_answer(other, other_request, moved)).toStrictEqual({ ok: false, fault: ANSWER_FAULT.AUTH_FAILED });
                expect(aead_open(route.console_to_target, nonce, envelope.slice(0, 52), envelope.slice(52))).toBeNull();
            });
        }
    }

    it("reads the two roster results D-098 distinguishes: a fresh OK, and an OK already applied", () => {
        const fresh = as_object(envelopes.find((entry) => string_field(entry, "name") === "roster_result_ok") ?? null);
        const again = as_object(envelopes.find((entry) => string_field(entry, "name") === "roster_result_already_applied") ?? null);
        for (const [entry, applied] of [[fresh, false], [again, true]] as const) {
            const fields = field_of(field_of(entry, "body"), "fields");
            const pending: PendingTransaction = {
                challenge_id: hex_field(fields, "challenge_id"),
                transaction_id: hex_field(fields, "transaction_id")
            };
            const outcome = read_roster_answer(ROSTER, pending, { kind: "sealed", envelope: hex_field(entry, "envelope_hex") });
            expect(outcome).toMatchObject({ settled: true, status: STATUS_CODE.OK, detail_code: DETAIL_CODE.NONE, already_applied: applied });
        }
    });
});

// --- every Console-sealed scenario step, re-sealed -------------------------------------------

/**
 * Header fields a step changed that the step does not record, by step. The runner takes each
 * from the step's bytes, checks that it differs from the canonical header, and re-seals: the
 * tag covers the header, so the rest still has to come out exactly.
 */
const HEADER_CHANGES: Readonly<Record<string, readonly ("project_id" | "target_id" | "major")[]>> = {
    "refusals_before_the_envelope_opens_consume_nothing/another_project": ["project_id"],
    "refusals_before_the_envelope_opens_consume_nothing/another_target": ["target_id"],
    "refusals_before_the_envelope_opens_consume_nothing/major_2": ["major"]
};

describe("class 10 scenarios: every step sealed with a Console key, re-sealed", () => {
    const built = steps.filter((entry) => entry.built);

    it("the corpus has steps of every kind this runner reads", () => {
        expect(built.length).toBeGreaterThan(80);
        expect(steps.filter((entry) => !entry.built).length).toBeGreaterThan(8);
        expect(steps.every((entry) => entry.built || entry.original !== null)).toBe(true);
    });

    it.each(built.map((entry) => [entry.label, entry] as const))("%s", (_label, entry) => {
        const step = entry.step;
        const body = field_of(step, "body");
        expect(hex_from_bytes(encode_body_from(body))).toBe(string_field(body, "body_hex"));
        const sealed_with = string_field(step, "sealed_with");
        const console_key = CONSOLE_KEYS.get(sealed_with);
        const key = console_key ?? (sealed_with === "bridge_key" ? BRIDGE_KEY : null);
        expect(key, `${sealed_with} is a key this runner holds`).not.toBeNull();
        const resealed = reseal_step(entry, key as Uint8Array, PROJECT_ID, HUB_ID, HEADER_CHANGES[entry.label] ?? []);
        expect(hex_from_bytes(resealed)).toBe(string_field(step, "envelope_hex"));
        if (console_key === undefined) {
            // A key the Bridge holds is none of the Console's.
            for (const own of CONSOLE_KEYS.values()) {
                expect(hex_from_bytes(own)).not.toBe(hex_from_bytes(key as Uint8Array));
            }
        }
    });
});

// --- the Console's builders against the same steps ---------------------------------------------

type BuilderExpectation =
    | "builds"
    | "not_producible"
    | { refusal: E2eRefusalValue; command_refusal?: CommandRefusalValue };

/**
 * Every roster and runtime step that records a body, and what the Console's builder does with
 * it. "not_producible" is a step no builder can make: sealed under another key, tampered, with a
 * header changed, or bound to a boot nonce the challenge did not give. Challenge requests are
 * left out: the Console builds each one, and the runner checks that it does.
 */
const BUILDER: Readonly<Record<string, BuilderExpectation>> = {
    "stage_member_and_its_replays/stage_member": "builds",
    "stage_member_and_its_replays/restage_identical": "builds",
    "stage_member_and_its_replays/same_transaction_other_content": "builds",
    "each_check_after_the_tag_consumes_the_challenge/challenge_expired": "builds",
    "each_check_after_the_tag_consumes_the_challenge/boot_nonce_of_another_boot": "not_producible",
    "each_check_after_the_tag_consumes_the_challenge/current_revision_conflict": "builds",
    "each_check_after_the_tag_consumes_the_challenge/next_revision_not_above_current": { refusal: E2E_REFUSAL.REVISION_NOT_ABOVE },
    "each_check_after_the_tag_consumes_the_challenge/expiry_more_than_600_s_ahead": { refusal: E2E_REFUSAL.EXPIRY_TOO_FAR },
    "refusals_before_the_envelope_opens_consume_nothing/sealed_with_the_runtime_key": "not_producible",
    "refusals_before_the_envelope_opens_consume_nothing/sealed_with_a_key_the_bridge_holds": "not_producible",
    "refusals_before_the_envelope_opens_consume_nothing/tampered_header_byte": "not_producible",
    "refusals_before_the_envelope_opens_consume_nothing/tampered_ciphertext_byte": "not_producible",
    "refusals_before_the_envelope_opens_consume_nothing/tampered_tag_byte": "not_producible",
    "refusals_before_the_envelope_opens_consume_nothing/another_project": "not_producible",
    "refusals_before_the_envelope_opens_consume_nothing/another_target": "not_producible",
    "refusals_before_the_envelope_opens_consume_nothing/direction_target_to_console": "not_producible",
    "refusals_before_the_envelope_opens_consume_nothing/answer_kind_as_a_request": "not_producible",
    "refusals_before_the_envelope_opens_consume_nothing/management_purpose_at_the_hub": "not_producible",
    "refusals_before_the_envelope_opens_consume_nothing/major_2": "not_producible",
    "refusals_before_the_envelope_opens_consume_nothing/valid_request_with_the_same_challenge": "builds",
    "transactions_and_content/stage_transaction_1": "builds",
    "transactions_and_content/stage_transaction_2_replaces_it": "builds",
    "transactions_and_content/mac_of_an_existing_member": "builds",
    "transactions_and_content/address_of_an_existing_member": "builds",
    "transactions_and_content/zero_pair_root": { refusal: E2E_REFUSAL.MEMBER_INVALID },
    "transactions_and_content/multicast_mac": { refusal: E2E_REFUSAL.MEMBER_INVALID },
    "transactions_and_content/address_outside_0x20_to_0x3f": { refusal: E2E_REFUSAL.MEMBER_INVALID },
    "transactions_and_content/malformed_body": "not_producible",
    "transactions_and_content/abort_transaction_2": "builds",
    "transactions_and_content/abort_transaction_2_again": "builds",
    "challenges_are_bounded/oldest_challenge_was_evicted": "builds",
    "challenges_are_bounded/newest_challenge_works": "builds",
    "runtime_commands/get_status_zero_nonce": "builds",
    "runtime_commands/stop_streaming": "builds",
    "runtime_commands/stop_streaming_retried_with_a_fresh_nonce": "builds",
    "runtime_commands/deadline_30_s_and_1_us_ahead": { refusal: E2E_REFUSAL.DEADLINE_TOO_FAR },
    "runtime_commands/deadline_exactly_30_s_ahead": { refusal: E2E_REFUSAL.DEADLINE_TOO_FAR },
    "the_state_revision_closes_the_replay_undo_window/stop_streaming": "builds",
    "the_state_revision_closes_the_replay_undo_window/start_streaming": "builds",
    ...Object.fromEntries(
        Array.from({ length: 16 }, (_, index) => [
            `the_state_revision_closes_the_replay_undo_window/filler_${String(index + 1).padStart(2, "0")}`,
            "builds" as const
        ])
    ),
    "runtime_refusals/sealed_with_the_roster_key": "not_producible",
    "runtime_refusals/sealed_with_a_key_the_bridge_holds": "not_producible",
    "runtime_refusals/zero_sender_id": { refusal: E2E_REFUSAL.COMMAND_REFUSED, command_refusal: "sender_not_this_console" },
    "runtime_refusals/no_command": { refusal: E2E_REFUSAL.COMMAND_REFUSED, command_refusal: "no_command" },
    "runtime_refusals/zero_request_id": { refusal: E2E_REFUSAL.COMMAND_REFUSED, command_refusal: "request_id_invalid" },
    "runtime_refusals/zero_nonce_mutation": { refusal: E2E_REFUSAL.COMMAND_REFUSED, command_refusal: "wildcard_nonce" },
    "runtime_refusals/stale_project_revision": "builds",
    "runtime_refusals/accepted": "builds",
    "get_log_status_is_a_read/deadline_zero": "builds",
    "get_log_status_is_a_read/another_state_revision": "builds",
    "get_log_status_is_a_read/another_project_revision": "builds",
    "get_log_status_is_a_read/zero_nonce": { refusal: E2E_REFUSAL.COMMAND_REFUSED, command_refusal: "wildcard_nonce" }
};

/** Runs the Console's own builder for a step, with the step's nonce as its random draw. */
const build_like_the_console = (entry: RequestStep) => {
    const step = entry.step;
    const fields = field_of(field_of(step, "body"), "fields");
    const random = fixed_nonce(hex_field(step, "nonce_hex"));
    if (number_field(step, "purpose") === PURPOSE.RUNTIME) {
        const command = runtime_command_from(fields);
        return build_runtime_command(
            RUNTIME,
            { request: command.request, expected_state_revision: command.expected_state_revision, deadline_uptime_us: command.deadline_uptime_us },
            // The Console's view of A's uptime is no fresher than the moment it sends.
            { console_sender_id: CONSOLE_ID, hub_uptime_us: entry.uptime_us },
            random
        );
    }
    const request = roster_request_from(fields);
    const challenge = challenges.get(`${entry.scenario}/${hex_from_bytes(request.challenge_id)}`);
    if (challenge === undefined) {
        throw new Error(`${entry.label} names a challenge no step answered`);
    }
    expect(hex_from_bytes(request.boot_nonce), `${entry.label} uses its challenge's boot nonce`).toBe(hex_from_bytes(challenge.boot_nonce));
    return build_roster_request(
        ROSTER,
        {
            challenge,
            current_revision: request.current_revision,
            next_revision: request.next_revision,
            transaction_id: request.transaction_id,
            expires_uptime_us: request.expires_uptime_us,
            op: request.op
        },
        random
    );
};

describe("class 10 scenarios: the Console's builders", () => {
    const built = steps.filter((entry) => entry.built);
    const challenge_requests = built.filter((entry) => string_field(field_of(entry.step, "body"), "message") === "obduck.admin.AdminChallengeRequest");
    const others = built.filter((entry) => !challenge_requests.includes(entry));

    it("names every step that records a body, and no step that does not exist", () => {
        expect(others.map((entry) => entry.label).sort()).toStrictEqual(Object.keys(BUILDER).sort());
    });

    it.each(challenge_requests.map((entry) => [entry.label, entry] as const))("%s is built", (_label, entry) => {
        const built_request = build_challenge_request(ROSTER, fixed_nonce(hex_field(entry.step, "nonce_hex")));
        expect(built_request.ok && hex_from_bytes(built_request.envelope)).toBe(string_field(entry.step, "envelope_hex"));
    });

    it.each(others.map((entry) => [entry.label, entry] as const))("%s", (_label, entry) => {
        const expectation = BUILDER[entry.label];
        if (expectation === "not_producible") {
            return;
        }
        const result = build_like_the_console(entry);
        if (expectation === "builds") {
            expect(result.ok ? "built" : `${result.refusal}: ${result.reason}`).toBe("built");
            expect(result.ok && hex_from_bytes(result.envelope)).toBe(string_field(entry.step, "envelope_hex"));
        } else {
            expect(result.ok).toBe(false);
            expect(!result.ok && result.refusal).toBe(expectation?.refusal);
            if (expectation?.command_refusal !== undefined) {
                expect(!result.ok && result.command_refusal).toBe(expectation.command_refusal);
            }
        }
    });

    it("refuses a body over 512 bytes, a kind that is not a request, and a failed random source", () => {
        expect(seal_console_request(ROSTER, ROSTER_KIND.ROSTER_REQUEST, new Uint8Array(513), null)).toMatchObject({
            ok: false,
            refusal: E2E_REFUSAL.BODY_TOO_LARGE
        });
        expect(seal_console_request(ROSTER, ROSTER_KIND.ROSTER_RESULT, new Uint8Array(0), null)).toMatchObject({
            ok: false,
            refusal: E2E_REFUSAL.NOT_A_REQUEST_KIND
        });
        expect(seal_console_request(RUNTIME, RUNTIME_KIND.RUNTIME_RESULT, new Uint8Array(0), null)).toMatchObject({
            ok: false,
            refusal: E2E_REFUSAL.NOT_A_REQUEST_KIND
        });
        const failing = (): Uint8Array => {
            throw new Error("no entropy");
        };
        expect(build_challenge_request(ROSTER, failing)).toMatchObject({ ok: false, refusal: E2E_REFUSAL.RANDOM_SOURCE_FAILED });
        expect(build_challenge_request(ROSTER, () => new Uint8Array(11))).toMatchObject({ ok: false, refusal: E2E_REFUSAL.RANDOM_SOURCE_FAILED });
        expect(build_challenge_request(RUNTIME)).toMatchObject({ ok: false, refusal: E2E_REFUSAL.WRONG_PURPOSE });
    });

    it("draws a fresh nonce for every envelope", () => {
        const first = build_challenge_request(ROSTER);
        const second = build_challenge_request(ROSTER);
        expect(first.ok && second.ok).toBe(true);
        if (first.ok && second.ok) {
            expect(hex_from_bytes(first.envelope.slice(40, 52))).not.toBe(hex_from_bytes(second.envelope.slice(40, 52)));
        }
    });

    it("needs A's uptime before it sets a deadline", () => {
        const entry = steps.find((candidate) => candidate.label === "runtime_commands/stop_streaming") as RequestStep;
        const command = runtime_command_from(field_of(field_of(entry.step, "body"), "fields"));
        const result = build_runtime_command(
            RUNTIME,
            { request: command.request, expected_state_revision: 4, deadline_uptime_us: command.deadline_uptime_us },
            { console_sender_id: CONSOLE_ID, hub_uptime_us: null }
        );
        expect(result).toMatchObject({ ok: false, refusal: E2E_REFUSAL.HUB_UPTIME_UNKNOWN });
    });
});

// --- what each answer settles (D-098) ---------------------------------------------------------

const answer_nonce = new Uint8Array(12).fill(0x5a);

/** The answer as it reaches the Console: the target's sealed envelope, a plain refusal, or none. */
const answer_for = (purpose: number, expect_value: JsonValue): E2eAnswer => {
    const answer = string_field(expect_value, "answer");
    if (answer === "none") {
        return { kind: "none" };
    }
    if (answer === "plain_command_result") {
        return { kind: "plain", command_result: encode_command_result(command_result_from(field_of(expect_value, "result"))) };
    }
    const route = route_of(purpose);
    const kind = number_field(expect_value, "kind");
    const body = encode_answer_from(purpose, kind, field_of(expect_value, "body"));
    const envelope = seal_envelope(
        { magic: E2E_MAGIC, major: E2E_MAJOR, minor: E2E_MINOR, purpose, direction: DIRECTION.TARGET_TO_CONSOLE, kind, project_id: PROJECT_ID, target_id: HUB_ID, nonce: answer_nonce },
        route.target_to_console,
        body
    );
    return { kind: "sealed", envelope };
};

/** The identities the Console holds for a step's request, from the body that built it. */
const pending_of = (source: JsonValue): PendingTransaction | PendingRuntime | "challenge" => {
    const body = field_of(source, "body");
    const message = string_field(body, "message");
    if (message === "obduck.admin.AdminChallengeRequest") {
        return "challenge";
    }
    if (message === "obduck.admin.RuntimeCommand") {
        const command = runtime_command_from(field_of(body, "fields"));
        return {
            request_id: command.request.request_id,
            command: command.request.command?.kind ?? null,
            deadline_uptime_us: command.deadline_uptime_us
        };
    }
    if (message === "obduck.admin.RosterRequest") {
        const request = roster_request_from(field_of(body, "fields"));
        return { challenge_id: request.challenge_id, transaction_id: request.transaction_id };
    }
    // A body that is not a message names nothing an answer could echo.
    return { challenge_id: new Uint8Array(16), transaction_id: new Uint8Array(16) };
};

const read_step_answer = (purpose: number, source: JsonValue, answer: E2eAnswer): E2eOutcome<unknown> => {
    const pending = pending_of(source);
    if (pending === "challenge") {
        return read_challenge_answer(ROSTER, answer);
    }
    if ("request_id" in pending) {
        return read_runtime_answer(route_of(purpose), pending, answer);
    }
    return read_roster_answer(route_of(purpose), pending, answer);
};

/** What the Console must conclude from one expected answer. */
const check_outcome = (entry: RequestStep, purpose: number, source: JsonValue, expect_value: JsonValue): void => {
    const outcome = read_step_answer(purpose, source, answer_for(purpose, expect_value));
    const answer = string_field(expect_value, "answer");
    if (answer === "none") {
        expect(outcome).toMatchObject({ settled: false, reason: UNSETTLED.NO_ANSWER });
        return;
    }
    if (answer === "plain_command_result") {
        // Unauthenticated: an unverified report from the path, never an outcome.
        expect(outcome).toMatchObject({
            settled: false,
            reason: UNSETTLED.PLAIN_REFUSAL,
            unverified: { status: status_of(string_field(expect_value, "status")), detail_code: detail_of(string_field(expect_value, "detail")) }
        });
        expect(number_field(field_of(expect_value, "result"), "request_id")).toBe(0);
        expect(number_field(field_of(expect_value, "result"), "state_revision")).toBe(0);
        return;
    }
    const body = field_of(expect_value, "body");
    if (!has_field(expect_value, "status")) {
        // A challenge: settled, and it is the challenge the Console's next request binds.
        expect(outcome).toMatchObject({ settled: true, status: STATUS_CODE.OK });
        expect(outcome.settled && field_mismatches(outcome.body, body)).toStrictEqual([]);
        return;
    }
    const status = status_of(string_field(expect_value, "status"));
    const detail = detail_of(string_field(expect_value, "detail"));
    const result = purpose === PURPOSE.RUNTIME ? field_of(body, "result") : body;
    expect(number_field(result, "status"), `${entry.label}: the body carries the status it names`).toBe(status);
    expect(number_field(result, "detail_code"), `${entry.label}: the body carries the detail it names`).toBe(detail);
    if (string_field(field_of(source, "body"), "message") === "(not protobuf)") {
        expect(outcome).toMatchObject({ settled: false, reason: UNSETTLED.UNBOUND_ANSWER });
        return;
    }
    if (status === STATUS_CODE.WRONG_STATE && detail === DETAIL_CODE.STATE_REVISION_MISMATCH) {
        expect(outcome).toMatchObject({ settled: false, reason: UNSETTLED.NEEDS_STATUS_READ });
        return;
    }
    expect(outcome).toMatchObject({
        settled: true,
        status,
        detail_code: detail,
        already_applied: has_field(body, "already_applied") && body !== null && field_of(body, "already_applied") === true
    });
    expect(outcome.settled && field_mismatches(outcome.body, body)).toStrictEqual([]);
};

describe("class 10 scenarios: what the Console concludes from each answer", () => {
    it.each(steps.map((entry) => [entry.label, entry] as const))("%s", (_label, entry) => {
        const source = source_of(entry);
        const purpose = number_field(source, "purpose");
        const expect_value = field_of(entry.step, "expect");
        if (has_field(expect_value, "one_of")) {
            for (const alternative of as_array(field_of(expect_value, "one_of"))) {
                check_outcome(entry, purpose, source, alternative);
            }
            return;
        }
        check_outcome(entry, purpose, source, expect_value);
    });

    it("every OK answer in the corpus carries detail NONE, and already_applied only with OK", () => {
        for (const entry of steps) {
            const expect_value = field_of(entry.step, "expect");
            const answers = has_field(expect_value, "one_of") ? as_array(field_of(expect_value, "one_of")) : [expect_value];
            for (const answer of answers) {
                if (!has_field(answer, "status")) {
                    continue;
                }
                if (string_field(answer, "status") === "OK") {
                    expect(string_field(answer, "detail"), entry.label).toBe("NONE");
                }
                const body = has_field(answer, "body") ? field_of(answer, "body") : {};
                if (has_field(body, "already_applied") && field_of(body, "already_applied") === true) {
                    expect(string_field(answer, "status"), entry.label).toBe("OK");
                }
            }
        }
    });
});

// --- D-098, worked through the scenarios ------------------------------------------------------

const step_named = (label: string): RequestStep => {
    const found = steps.find((entry) => entry.label === label);
    if (found === undefined) {
        throw new Error(`no step ${label}`);
    }
    return found;
};

const roster_pending = (entry: RequestStep): PendingTransaction => {
    const request = roster_request_from(field_of(field_of(entry.step, "body"), "fields"));
    return { challenge_id: request.challenge_id, transaction_id: request.transaction_id };
};

const sealed_answer_of = (entry: RequestStep): E2eAnswer => answer_for(number_field(source_of(entry), "purpose"), field_of(entry.step, "expect"));

const forged_refusal: E2eAnswer = {
    kind: "plain",
    command_result: encode_command_result({
        request_id: 0,
        status: STATUS_CODE.PERMISSION_DENIED,
        detail_code: DETAIL_CODE.ENVELOPE_AUTH_FAILED,
        state_revision: 0,
        human_detail: ""
    })
};

describe("D-098: a plain refusal is not an outcome until a sealed answer settles it", () => {
    it("a roster request whose sealed OK the Bridge swapped for a plain refusal is settled by the resend", () => {
        const first = step_named("stage_member_and_its_replays/stage_member");
        const resend = step_named("stage_member_and_its_replays/restage_identical");
        expect(read_roster_answer(ROSTER, roster_pending(first), forged_refusal)).toMatchObject({
            settled: false,
            reason: UNSETTLED.PLAIN_REFUSAL
        });
        expect(read_roster_answer(ROSTER, roster_pending(first), { kind: "none" })).toMatchObject({ settled: false, reason: UNSETTLED.NO_ANSWER });

        // The resend is the same transaction and content under a fresh challenge.
        const a = roster_request_from(field_of(field_of(first.step, "body"), "fields"));
        const b = roster_request_from(field_of(field_of(resend.step, "body"), "fields"));
        expect(hex_from_bytes(b.transaction_id)).toBe(hex_from_bytes(a.transaction_id));
        expect(b.op).toStrictEqual(a.op);
        expect([b.current_revision, b.next_revision]).toStrictEqual([a.current_revision, a.next_revision]);
        expect(hex_from_bytes(b.challenge_id)).not.toBe(hex_from_bytes(a.challenge_id));

        const settled = read_roster_answer(ROSTER, roster_pending(resend), sealed_answer_of(resend));
        expect(settled).toMatchObject({ settled: true, status: STATUS_CODE.OK, detail_code: DETAIL_CODE.NONE, already_applied: true });
    });

    it("an earlier sealed answer replayed in place of a new one settles nothing", () => {
        const first = step_named("stage_member_and_its_replays/stage_member");
        const resend = step_named("stage_member_and_its_replays/restage_identical");
        const replayed = read_roster_answer(ROSTER, roster_pending(resend), sealed_answer_of(first));
        expect(replayed).toMatchObject({ settled: false, reason: UNSETTLED.UNBOUND_ANSWER });
    });

    it("an answer sealed under the request's own Console → target key does not open", () => {
        const entry = step_named("stage_member_and_its_replays/stage_member");
        const result = encode_answer_from(PURPOSE.ROSTER, ROSTER_KIND.ROSTER_RESULT, field_of(field_of(entry.step, "expect"), "body"));
        const wrong_key = seal_envelope(
            { magic: E2E_MAGIC, major: E2E_MAJOR, minor: E2E_MINOR, purpose: PURPOSE.ROSTER, direction: DIRECTION.TARGET_TO_CONSOLE, kind: ROSTER_KIND.ROSTER_RESULT, project_id: PROJECT_ID, target_id: HUB_ID, nonce: answer_nonce },
            keys.roster_c2h,
            result
        );
        expect(read_roster_answer(ROSTER, roster_pending(entry), { kind: "sealed", envelope: wrong_key })).toMatchObject({
            settled: false,
            reason: UNSETTLED.UNREADABLE_ANSWER,
            detail: ANSWER_FAULT.AUTH_FAILED
        });
    });

    it("a runtime command whose answer was swapped is unknown until a sealed GetStatus after its deadline", () => {
        const stop = step_named("runtime_commands/stop_streaming");
        const command = runtime_command_from(field_of(field_of(stop.step, "body"), "fields"));
        const pending: PendingRuntime = {
            request_id: command.request.request_id,
            command: "set_streaming",
            deadline_uptime_us: command.deadline_uptime_us
        };
        expect(read_runtime_answer(RUNTIME, pending, forged_refusal)).toMatchObject({ settled: false, reason: UNSETTLED.PLAIN_REFUSAL });
        // No timeout may be reported before the deadline: the command could still run.
        expect(timeout_reportable(pending.deadline_uptime_us, pending.deadline_uptime_us)).toBe(false);
        expect(timeout_reportable(pending.deadline_uptime_us, pending.deadline_uptime_us + 1)).toBe(true);
        // A sealed GetStatus read after the deadline shows whether the effect holds.
        const after = status_report_from(as_object({ streaming: false, state_revision: 5 }));
        expect(desired_state_holds(command.request.command, after)).toBe(true);
        expect(desired_state_holds(command.request.command, { ...after, streaming: true })).toBe(false);
    });

    it("a sealed STATE_REVISION_MISMATCH asks for GetStatus, which shows the replay changed nothing", () => {
        const replay = step_named("the_state_revision_closes_the_replay_undo_window/stop_streaming_replayed_after_eviction");
        const first = step_named("the_state_revision_closes_the_replay_undo_window/stop_streaming");
        const command = runtime_command_from(field_of(field_of(first.step, "body"), "fields"));
        const alternatives = as_array(field_of(field_of(replay.step, "expect"), "one_of"));
        const mismatch = alternatives.find((alternative) => string_field(alternative, "detail") === "STATE_REVISION_MISMATCH") as JsonValue;
        const pending: PendingRuntime = {
            request_id: command.request.request_id,
            command: "set_streaming",
            deadline_uptime_us: command.deadline_uptime_us
        };
        expect(read_runtime_answer(RUNTIME, pending, answer_for(PURPOSE.RUNTIME, mismatch))).toMatchObject({
            settled: false,
            reason: UNSETTLED.NEEDS_STATUS_READ
        });
        const state_after = field_of(replay.step, "state_after");
        const report = status_report_from(as_object({ streaming: field_of(state_after, "streaming"), state_revision: field_of(state_after, "state_revision") }));
        expect(desired_state_holds(command.request.command, report)).toBe(false);
    });
});

describe("the Hub as the Console reads it from sealed answers", () => {
    const boot_of = (scenario: string): string => {
        const found = runtime_scenarios.find((candidate) => string_field(candidate, "name") === scenario) ?? null;
        const boot = as_array(field_of(found, "steps")).find((step) => string_field(step, "op") === "boot") ?? null;
        return string_field(boot, "boot_nonce_hex");
    };

    it("takes A's boot, uptime and state revision from GetStatus, and composes each new command against them", () => {
        const view = new HubRuntimeView();
        const seen_request_ids = new Set<number>();
        let last: RequestStep | null = null;
        for (const entry of steps.filter((candidate) => candidate.scenario === "runtime_commands")) {
            const source = source_of(entry);
            const command = runtime_command_from(field_of(field_of(source, "body"), "fields"));
            const first_send = entry.built && !seen_request_ids.has(command.request.request_id);
            seen_request_ids.add(command.request.request_id);
            if (first_send && command.request.command?.kind !== "get_status" && view.state_revision !== null) {
                expect(command.expected_state_revision, `${entry.label} is composed against the revision last read`).toBe(
                    view.state_revision
                );
            }
            const pending: PendingRuntime = {
                request_id: command.request.request_id,
                command: command.request.command?.kind ?? null,
                deadline_uptime_us: command.deadline_uptime_us
            };
            view.on_settled(pending, command.request.boot_nonce, read_runtime_answer(RUNTIME, pending, sealed_answer_of(entry)));
            if (command.request.command?.kind === "get_status") {
                expect(view.uptime_us).toBe(entry.uptime_us);
                expect(hex_from_bytes(view.boot_nonce ?? new Uint8Array(0))).toBe(boot_of("runtime_commands"));
            }
            last = entry;
        }
        expect(last).not.toBeNull();
        expect(view.state_revision).toBe(number_field(field_of((last as RequestStep).step, "state_after"), "state_revision"));
    });

    it("forgets A's boot when a command that carried it is refused WRONG_STATE / NONE after a reboot", () => {
        const view = new HubRuntimeView();
        const get_status = step_named("runtime_commands/get_status_zero_nonce");
        const status_command = runtime_command_from(field_of(field_of(get_status.step, "body"), "fields"));
        const status_pending: PendingRuntime = {
            request_id: status_command.request.request_id,
            command: "get_status",
            deadline_uptime_us: 0
        };
        view.on_settled(status_pending, status_command.request.boot_nonce, read_runtime_answer(RUNTIME, status_pending, sealed_answer_of(get_status)));
        expect(hex_from_bytes(view.boot_nonce ?? new Uint8Array(0))).toBe(boot_of("runtime_refusals"));

        const replayed = step_named("runtime_refusals/replayed_after_reboot");
        const command = runtime_command_from(field_of(field_of(source_of(replayed), "body"), "fields"));
        const pending: PendingRuntime = {
            request_id: command.request.request_id,
            command: "set_streaming",
            deadline_uptime_us: command.deadline_uptime_us
        };
        const outcome = read_runtime_answer(RUNTIME, pending, sealed_answer_of(replayed));
        expect(outcome).toMatchObject({ settled: true, status: STATUS_CODE.WRONG_STATE, detail_code: DETAIL_CODE.NONE });
        view.on_settled(pending, command.request.boot_nonce, outcome);
        expect(view.boot_nonce).toBeNull();
        expect(view.state_revision).toBeNull();
    });
});
