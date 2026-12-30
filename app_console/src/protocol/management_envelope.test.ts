// Wire-format class 11, the Console's half: `schema/testvectors/management_envelope_v1.json`.
//
// The same contract as class 10's runner (`admin_envelope.test.ts`), for the Console ↔ Gauge
// management envelope: the two keys from one Gauge's `device_management_root`; the four kinds
// byte for byte; every scenario step sealed under the Console's key for this Gauge re-sealed to
// its exact bytes; the Console's builder against each step; and every answer read as D-098
// says. The Gauge firmware runs the same file as the target.

import { describe, expect, it } from "vitest";

import { as_array, field_of, has_field, hex_field, hex_from_bytes, load_vector, number_field, string_field } from "./vector_corpus";
import type { JsonValue } from "./vector_corpus";
import {
    challenges_answered,
    code_of,
    command_result_from,
    encode_answer_from,
    encode_body_from,
    field_mismatches,
    management_request_from,
    request_steps,
    reseal_step
} from "./e2e_corpus";
import type { HeaderChange, RequestStep } from "./e2e_corpus";
import { decode_challenge, decode_management_result } from "./admin_messages";
import { encode_command_result } from "./commands";
import { aead_open } from "./aead";
import {
    ANSWER_FAULT,
    build_challenge_request,
    build_management_request,
    derive_management_keys,
    DIRECTION,
    E2E_MAGIC,
    E2E_MAJOR,
    E2E_MINOR,
    E2E_REFUSAL,
    LABEL_MANAGEMENT_C2D,
    LABEL_MANAGEMENT_D2C,
    LABEL_MANAGEMENT_SALT,
    MANAGEMENT_KIND,
    management_route,
    open_target_answer,
    PURPOSE,
    read_challenge_answer,
    read_management_answer,
    seal_console_request,
    seal_envelope,
    UNSETTLED
} from "./e2e_envelope";
import type { E2eAnswer, E2eRefusalValue, PendingTransaction } from "./e2e_envelope";
import { DETAIL_CODE, STATUS_CODE } from "./usb_constants";

const file = load_vector("management_envelope_v1.json");
const constants = field_of(file, "constants");
const kdf = field_of(file, "kdf");
const fixture = field_of(file, "fixture");
const STATUS_CODES = field_of(constants, "status_codes");
const DETAIL_CODES = field_of(constants, "detail_codes");

const PROJECT_ID = hex_field(fixture, "project_id_hex");
const GAUGE_ID = hex_field(fixture, "gauge_id_hex");
const ROOT = hex_field(field_of(kdf, "inputs"), "device_management_root_hex");

const keys = derive_management_keys(ROOT, PROJECT_ID, GAUGE_ID);
const ROUTE = management_route(keys, PROJECT_ID, GAUGE_ID);

const scenarios = as_array(field_of(file, "scenarios"));
const steps = request_steps(scenarios);
const challenges = challenges_answered(scenarios);

const fixed_nonce = (nonce: Uint8Array) => (count: number): Uint8Array => {
    expect(count).toBe(nonce.length);
    return Uint8Array.from(nonce);
};

const status_of = (name: string): number => code_of(STATUS_CODES, name);
const detail_of = (name: string): number => code_of(DETAIL_CODES, name);

const source_of = (entry: RequestStep): JsonValue => {
    const source = entry.built ? entry.step : entry.original;
    if (source === null) {
        throw new Error(`${entry.label} repeats no earlier envelope`);
    }
    return source;
};

describe("class 11 keys", () => {
    const labels = field_of(kdf, "labels_ascii");
    const want = field_of(kdf, "expected");

    it("states the labels this module uses", () => {
        expect(string_field(labels, "salt")).toBe(LABEL_MANAGEMENT_SALT);
        expect(string_field(labels, "mgmt_c2d")).toBe(LABEL_MANAGEMENT_C2D);
        expect(string_field(labels, "mgmt_d2c")).toBe(LABEL_MANAGEMENT_D2C);
    });

    it("derives the salt, the PRK and both direction keys exactly", () => {
        expect(hex_from_bytes(hex_field(field_of(kdf, "inputs"), "device_id_hex"))).toBe(hex_from_bytes(GAUGE_ID));
        for (const name of ["salt", "prk", "mgmt_c2d", "mgmt_d2c"] as const) {
            expect(hex_from_bytes(keys[name]), name).toBe(string_field(want, `${name}_hex`));
        }
        expect(hex_from_bytes(ROUTE.console_to_target)).toBe(string_field(want, "mgmt_c2d_hex"));
        expect(hex_from_bytes(ROUTE.target_to_console)).toBe(string_field(want, "mgmt_d2c_hex"));
    });

    it("binds the keys to the device: another device ID under the same root derives other keys", () => {
        const other_id = Uint8Array.from(GAUGE_ID);
        other_id[15] = (other_id[15] as number) ^ 0x01;
        const other = derive_management_keys(ROOT, PROJECT_ID, other_id);
        expect(hex_from_bytes(other.mgmt_c2d)).not.toBe(hex_from_bytes(keys.mgmt_c2d));
        expect(hex_from_bytes(other.mgmt_d2c)).not.toBe(hex_from_bytes(keys.mgmt_d2c));
    });
});

const envelopes = as_array(field_of(file, "envelopes"));

describe("class 11 envelopes, byte for byte", () => {
    for (const entry of envelopes) {
        const name = string_field(entry, "name");
        const direction = number_field(entry, "direction");
        const kind = number_field(entry, "kind");
        const body = field_of(entry, "body");
        const nonce = hex_field(entry, "nonce_hex");
        const envelope = hex_field(entry, "envelope_hex");

        it(`${name}: the body encodes to body_hex and seals to envelope_hex`, () => {
            expect(number_field(entry, "purpose")).toBe(PURPOSE.MANAGEMENT);
            const encoded = encode_body_from(body);
            expect(hex_from_bytes(encoded)).toBe(string_field(body, "body_hex"));
            const outbound = direction === DIRECTION.CONSOLE_TO_TARGET;
            expect(string_field(entry, "key")).toBe(outbound ? "mgmt_c2d" : "mgmt_d2c");
            const sealed = seal_envelope(
                {
                    magic: E2E_MAGIC,
                    major: E2E_MAJOR,
                    minor: E2E_MINOR,
                    purpose: PURPOSE.MANAGEMENT,
                    direction,
                    kind,
                    project_id: PROJECT_ID,
                    target_id: GAUGE_ID,
                    nonce
                },
                outbound ? ROUTE.console_to_target : ROUTE.target_to_console,
                encoded
            );
            expect(hex_from_bytes(sealed.slice(0, 52))).toBe(string_field(entry, "header_hex"));
            expect(hex_from_bytes(sealed.slice(52, sealed.length - 16))).toBe(string_field(entry, "ciphertext_hex"));
            expect(hex_from_bytes(sealed.slice(sealed.length - 16))).toBe(string_field(entry, "tag_hex"));
            expect(hex_from_bytes(sealed)).toBe(hex_from_bytes(envelope));
        });

        if (direction === DIRECTION.CONSOLE_TO_TARGET) {
            it(`${name}: the Console's sealer gives the same bytes, and they do not open as an answer`, () => {
                const built = seal_console_request(ROUTE, kind, encode_body_from(body), null, fixed_nonce(nonce));
                expect(built.ok && hex_from_bytes(built.envelope)).toBe(hex_from_bytes(envelope));
                expect(open_target_answer(ROUTE, kind, envelope)).toStrictEqual({ ok: false, fault: ANSWER_FAULT.NOT_AN_ANSWER });
            });
        } else {
            const request_kind =
                kind === MANAGEMENT_KIND.MANAGEMENT_CHALLENGE
                    ? MANAGEMENT_KIND.MANAGEMENT_CHALLENGE_REQUEST
                    : MANAGEMENT_KIND.MANAGEMENT_REQUEST;

            it(`${name}: the Console opens it and decodes every field`, () => {
                const opened = open_target_answer(ROUTE, request_kind, envelope);
                expect(opened.ok).toBe(true);
                if (!opened.ok) {
                    return;
                }
                const decoded =
                    kind === MANAGEMENT_KIND.MANAGEMENT_CHALLENGE
                        ? decode_challenge(opened.body, "obduck.admin.ManagementChallenge")
                        : decode_management_result(opened.body);
                expect(field_mismatches(decoded, field_of(body, "fields"))).toStrictEqual([]);
                expect(aead_open(ROUTE.console_to_target, nonce, envelope.slice(0, 52), envelope.slice(52))).toBeNull();
            });
        }

        if (kind === MANAGEMENT_KIND.MANAGEMENT_RESULT) {
            it(`${name}: is settled OK / NONE, with already_applied as the body says`, () => {
                const fields = field_of(body, "fields");
                const pending: PendingTransaction = {
                    challenge_id: hex_field(fields, "challenge_id"),
                    transaction_id: hex_field(fields, "transaction_id")
                };
                const applied = has_field(fields, "already_applied") && field_of(fields, "already_applied") === true;
                expect(read_management_answer(ROUTE, pending, { kind: "sealed", envelope })).toMatchObject({
                    settled: true,
                    status: STATUS_CODE.OK,
                    detail_code: DETAIL_CODE.NONE,
                    already_applied: applied
                });
            });
        }
    }
});

const HEADER_CHANGES: Readonly<Record<string, readonly HeaderChange[]>> = {
    "management_refusals/another_device_target_id": ["target_id"],
    "management_refusals/another_project": ["project_id"]
};

describe("class 11 scenarios: every step sealed with the Console's key, re-sealed", () => {
    const built = steps.filter((entry) => entry.built);

    it("the corpus has steps of every kind this runner reads", () => {
        expect(built.length).toBeGreaterThan(15);
        expect(steps.filter((entry) => !entry.built).length).toBeGreaterThan(1);
        expect(steps.every((entry) => entry.built || entry.original !== null)).toBe(true);
    });

    it.each(built.map((entry) => [entry.label, entry] as const))("%s", (_label, entry) => {
        const body = field_of(entry.step, "body");
        expect(hex_from_bytes(encode_body_from(body))).toBe(string_field(body, "body_hex"));
        const sealed_with = string_field(entry.step, "sealed_with");
        if (sealed_with !== "mgmt_c2d") {
            // A key derived for another device. The Console does not hold it for this Gauge, and
            // the envelope does not verify under the key it does hold.
            expect(sealed_with).toBe("mgmt_c2d_of_another_device");
            expect(aead_open(keys.mgmt_c2d, entry.envelope.slice(40, 52), entry.envelope.slice(0, 52), entry.envelope.slice(52))).toBeNull();
            return;
        }
        const resealed = reseal_step(entry, keys.mgmt_c2d, PROJECT_ID, GAUGE_ID, HEADER_CHANGES[entry.label] ?? []);
        expect(hex_from_bytes(resealed)).toBe(string_field(entry.step, "envelope_hex"));
    });
});

type BuilderExpectation = "builds" | "not_producible" | { refusal: E2eRefusalValue };

/** Every `ManagementRequest` step, and what the Console's builder does with it. */
const BUILDER: Readonly<Record<string, BuilderExpectation>> = {
    "install_manager_peer/install_manager_peer": "builds",
    "install_manager_peer/same_transaction_again": "builds",
    "management_refusals/another_device_target_id": "not_producible",
    "management_refusals/another_project": "not_producible",
    "management_refusals/key_of_another_device": "not_producible",
    "management_refusals/tampered_ciphertext_byte": "not_producible",
    "management_refusals/stale_revision": "builds",
    "management_refusals/next_revision_not_above_current": { refusal: E2E_REFUSAL.REVISION_NOT_ABOVE },
    "management_refusals/base_configuration_mismatch": "builds",
    "management_refusals/boot_nonce_of_another_boot": "not_producible",
    "management_refusals/challenge_expired": "builds"
};

describe("class 11 scenarios: the Console's builder", () => {
    const built = steps.filter((entry) => entry.built);
    const challenge_requests = built.filter(
        (entry) => string_field(field_of(entry.step, "body"), "message") === "obduck.admin.ManagementChallengeRequest"
    );
    const others = built.filter((entry) => !challenge_requests.includes(entry));

    it("names every step that records a body", () => {
        expect(others.map((entry) => entry.label).sort()).toStrictEqual(Object.keys(BUILDER).sort());
    });

    it.each(challenge_requests.map((entry) => [entry.label, entry] as const))("%s is built", (_label, entry) => {
        const result = build_challenge_request(ROUTE, fixed_nonce(hex_field(entry.step, "nonce_hex")));
        expect(result.ok && hex_from_bytes(result.envelope)).toBe(string_field(entry.step, "envelope_hex"));
    });

    it.each(others.map((entry) => [entry.label, entry] as const))("%s", (_label, entry) => {
        const expectation = BUILDER[entry.label];
        if (expectation === "not_producible") {
            return;
        }
        const request = management_request_from(field_of(field_of(entry.step, "body"), "fields"));
        const challenge = challenges.get(`${entry.scenario}/${hex_from_bytes(request.challenge_id)}`);
        expect(challenge).toBeDefined();
        if (challenge === undefined || request.op === null) {
            return;
        }
        expect(hex_from_bytes(request.boot_nonce)).toBe(hex_from_bytes(challenge.boot_nonce));
        const result = build_management_request(
            ROUTE,
            {
                challenge,
                current_revision: request.current_revision,
                next_revision: request.next_revision,
                transaction_id: request.transaction_id,
                base_configuration_sha256: request.base_configuration_sha256,
                install_manager_peer: request.op.install_manager_peer
            },
            fixed_nonce(hex_field(entry.step, "nonce_hex"))
        );
        if (expectation === "builds") {
            expect(result.ok ? "built" : `${result.refusal}: ${result.reason}`).toBe("built");
            expect(result.ok && hex_from_bytes(result.envelope)).toBe(string_field(entry.step, "envelope_hex"));
        } else {
            expect(!result.ok && result.refusal).toBe(expectation?.refusal);
        }
    });

    it("refuses peer content the Gauge would refuse, before asking", () => {
        const entry = steps.find((candidate) => candidate.label === "install_manager_peer/install_manager_peer") as RequestStep;
        const request = management_request_from(field_of(field_of(entry.step, "body"), "fields"));
        const challenge = challenges.get(`${entry.scenario}/${hex_from_bytes(request.challenge_id)}`);
        if (challenge === undefined || request.op === null) {
            throw new Error("the install step names its challenge and its peer");
        }
        const peer = request.op.install_manager_peer;
        const draft = {
            challenge,
            current_revision: request.current_revision,
            next_revision: request.next_revision,
            transaction_id: request.transaction_id,
            base_configuration_sha256: request.base_configuration_sha256,
            install_manager_peer: peer
        };
        const multicast = Uint8Array.from(peer.hub_mac);
        multicast[0] = (multicast[0] as number) | 0x01;
        const cases: [string, Partial<typeof draft>, E2eRefusalValue][] = [
            ["the Gauge's own ID as the Hub's", { install_manager_peer: { ...peer, hub_device_id: GAUGE_ID } }, E2E_REFUSAL.PEER_INVALID],
            ["a multicast MAC", { install_manager_peer: { ...peer, hub_mac: multicast } }, E2E_REFUSAL.PEER_INVALID],
            ["address 0x02", { install_manager_peer: { ...peer, hub_logical_address: 0x02 } }, E2E_REFUSAL.PEER_INVALID],
            ["a zero root", { install_manager_peer: { ...peer, a_to_c_pair_root: new Uint8Array(32) } }, E2E_REFUSAL.PEER_INVALID],
            ["a zero transaction", { transaction_id: new Uint8Array(16) }, E2E_REFUSAL.TRANSACTION_ID_INVALID],
            ["a 31-byte base hash", { base_configuration_sha256: new Uint8Array(31) }, E2E_REFUSAL.BASE_CONFIGURATION_INVALID]
        ];
        for (const [name, change, refusal] of cases) {
            expect(build_management_request(ROUTE, { ...draft, ...change }), name).toMatchObject({ ok: false, refusal });
        }
    });
});

const answer_nonce = new Uint8Array(12).fill(0xa5);

const answer_for = (expect_value: JsonValue): E2eAnswer => {
    const answer = string_field(expect_value, "answer");
    if (answer === "none") {
        return { kind: "none" };
    }
    if (answer === "plain_command_result") {
        return { kind: "plain", command_result: encode_command_result(command_result_from(field_of(expect_value, "result"))) };
    }
    const kind = number_field(expect_value, "kind");
    const envelope = seal_envelope(
        {
            magic: E2E_MAGIC,
            major: E2E_MAJOR,
            minor: E2E_MINOR,
            purpose: PURPOSE.MANAGEMENT,
            direction: DIRECTION.TARGET_TO_CONSOLE,
            kind,
            project_id: PROJECT_ID,
            target_id: GAUGE_ID,
            nonce: answer_nonce
        },
        keys.mgmt_d2c,
        encode_answer_from(PURPOSE.MANAGEMENT, kind, field_of(expect_value, "body"))
    );
    return { kind: "sealed", envelope };
};

const pending_of = (source: JsonValue): PendingTransaction | null => {
    const body = field_of(source, "body");
    if (string_field(body, "message") === "obduck.admin.ManagementChallengeRequest") {
        return null;
    }
    const request = management_request_from(field_of(body, "fields"));
    return { challenge_id: request.challenge_id, transaction_id: request.transaction_id };
};

describe("class 11 scenarios: what the Console concludes from each answer", () => {
    it.each(steps.map((entry) => [entry.label, entry] as const))("%s", (_label, entry) => {
        const source = source_of(entry);
        const expect_value = field_of(entry.step, "expect");
        const pending = pending_of(source);
        const answer = answer_for(expect_value);
        const outcome = pending === null ? read_challenge_answer(ROUTE, answer) : read_management_answer(ROUTE, pending, answer);
        const kind = string_field(expect_value, "answer");
        if (kind === "none") {
            expect(outcome).toMatchObject({ settled: false, reason: UNSETTLED.NO_ANSWER });
            return;
        }
        if (kind === "plain_command_result") {
            expect(outcome).toMatchObject({
                settled: false,
                reason: UNSETTLED.PLAIN_REFUSAL,
                unverified: { status: status_of(string_field(expect_value, "status")), detail_code: detail_of(string_field(expect_value, "detail")) }
            });
            return;
        }
        const body = field_of(expect_value, "body");
        if (!has_field(expect_value, "status")) {
            expect(outcome).toMatchObject({ settled: true, status: STATUS_CODE.OK });
            expect(outcome.settled && field_mismatches(outcome.body, body)).toStrictEqual([]);
            return;
        }
        const status = status_of(string_field(expect_value, "status"));
        const detail = detail_of(string_field(expect_value, "detail"));
        expect(number_field(body, "status")).toBe(status);
        expect(number_field(body, "detail_code")).toBe(detail);
        expect(outcome).toMatchObject({
            settled: true,
            status,
            detail_code: detail,
            already_applied: field_of(body, "already_applied") === true
        });
    });

    it("settles a lost or forged answer to InstallManagerPeer by the same transaction under a fresh challenge", () => {
        const first = steps.find((entry) => entry.label === "install_manager_peer/install_manager_peer") as RequestStep;
        const again = steps.find((entry) => entry.label === "install_manager_peer/same_transaction_again") as RequestStep;
        const first_pending = pending_of(first.step) as PendingTransaction;
        const forged: E2eAnswer = {
            kind: "plain",
            command_result: encode_command_result({
                request_id: 0,
                status: STATUS_CODE.INVALID_ARGUMENT,
                detail_code: DETAIL_CODE.WRONG_TARGET,
                state_revision: 0,
                human_detail: ""
            })
        };
        expect(read_management_answer(ROUTE, first_pending, forged)).toMatchObject({ settled: false, reason: UNSETTLED.PLAIN_REFUSAL });
        expect(hex_from_bytes((pending_of(again.step) as PendingTransaction).transaction_id)).toBe(
            hex_from_bytes(first_pending.transaction_id)
        );
        const settled = read_management_answer(ROUTE, pending_of(again.step) as PendingTransaction, answer_for(field_of(again.step, "expect")));
        expect(settled).toMatchObject({ settled: true, status: STATUS_CODE.OK, detail_code: DETAIL_CODE.NONE, already_applied: true });
        // The first answer, replayed against the resend, is bound to the first challenge only.
        const replayed = read_management_answer(ROUTE, pending_of(again.step) as PendingTransaction, answer_for(field_of(first.step, "expect")));
        expect(replayed).toMatchObject({ settled: false, reason: UNSETTLED.UNBOUND_ANSWER });
    });

    it("refuses an answer that breaks D-090's rule: an OK with a detail, or already_applied without OK", () => {
        const entry = steps.find((candidate) => candidate.label === "install_manager_peer/install_manager_peer") as RequestStep;
        const pending = pending_of(entry.step) as PendingTransaction;
        const body = { ...(field_of(field_of(entry.step, "expect"), "body") as Record<string, JsonValue>) };
        const bad_ok = answer_for({ answer: "sealed", kind: MANAGEMENT_KIND.MANAGEMENT_RESULT, body: { ...body, detail_code: 38 } });
        const bad_applied = answer_for({
            answer: "sealed",
            kind: MANAGEMENT_KIND.MANAGEMENT_RESULT,
            body: { ...body, status: 3, detail_code: 34, already_applied: true }
        });
        expect(read_management_answer(ROUTE, pending, bad_ok)).toMatchObject({ settled: false, reason: UNSETTLED.UNREADABLE_ANSWER });
        expect(read_management_answer(ROUTE, pending, bad_applied)).toMatchObject({ settled: false, reason: UNSETTLED.UNREADABLE_ANSWER });
    });
});
