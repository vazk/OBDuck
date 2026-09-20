// Reading the committed vector corpus.
//
// Test support, not application code. Nothing outside `*.test.ts` imports it and the built
// application never loads it; it is a normal module rather than a `.test.ts` file only
// because several test files share it.
//
// The firmware component reads the same files through `lib_firmware/components/vectors`.
// Neither endpoint copies the expected bytes into its own source: `docs/17-mvp-usb-protocol.md`
// makes these files the specification, and a copy drifts.

import { existsSync, readFileSync } from "node:fs";
import { dirname, resolve } from "node:path";

export type JsonValue =
    | string
    | number
    | boolean
    | null
    | JsonValue[]
    | { [key: string]: JsonValue };

// Walks up from this module to the repository's schema directory, so the path holds whether
// the tests run from `src/` or from a compiled copy.
const find_testvectors_dir = (): string => {
    let directory = __dirname;
    for (let depth = 0; depth < 8; depth += 1) {
        const candidate = resolve(directory, "schema/testvectors");
        if (existsSync(candidate)) {
            return candidate;
        }
        const parent = dirname(directory);
        if (parent === directory) {
            break;
        }
        directory = parent;
    }
    throw new Error("schema/testvectors was not found above " + __dirname);
};

export const TESTVECTORS_DIR = find_testvectors_dir();

export const load_vector = (file_name: string): JsonValue => {
    const text = readFileSync(resolve(TESTVECTORS_DIR, file_name), "utf8");
    return JSON.parse(text) as JsonValue;
};

/** A missing key or a wrong type means the vector file and the test disagree about the
 * specification, which is a repository defect and must be loud rather than degrade. */
export const as_object = (value: JsonValue): { [key: string]: JsonValue } => {
    if (value === null || typeof value !== "object" || Array.isArray(value)) {
        throw new Error(`expected an object, got ${JSON.stringify(value)?.slice(0, 80)}`);
    }
    return value;
};

export const as_array = (value: JsonValue): JsonValue[] => {
    if (!Array.isArray(value)) {
        throw new Error(`expected an array, got ${JSON.stringify(value)?.slice(0, 80)}`);
    }
    return value;
};

export const field_of = (value: JsonValue, key: string): JsonValue => {
    const object = as_object(value);
    const found = object[key];
    if (found === undefined) {
        throw new Error(`vector has no field "${key}"`);
    }
    return found;
};

export const has_field = (value: JsonValue, key: string): boolean =>
    Object.prototype.hasOwnProperty.call(as_object(value), key);

export const as_string = (value: JsonValue): string => {
    if (typeof value !== "string") {
        throw new Error(`expected a string, got ${typeof value}`);
    }
    return value;
};

export const as_number = (value: JsonValue): number => {
    if (typeof value !== "number") {
        throw new Error(`expected a number, got ${typeof value}`);
    }
    return value;
};

export const as_boolean = (value: JsonValue): boolean => {
    if (typeof value !== "boolean") {
        throw new Error(`expected a boolean, got ${typeof value}`);
    }
    return value;
};

export const string_field = (value: JsonValue, key: string): string =>
    as_string(field_of(value, key));

export const number_field = (value: JsonValue, key: string): number =>
    as_number(field_of(value, key));

export const boolean_field = (value: JsonValue, key: string): boolean =>
    as_boolean(field_of(value, key));

export const bytes_from_hex = (text: string): Uint8Array => {
    if (text.length % 2 !== 0) {
        throw new Error(`hex string of odd length: ${text.length}`);
    }
    const out = new Uint8Array(text.length / 2);
    for (let index = 0; index < out.length; index += 1) {
        const pair = text.slice(index * 2, index * 2 + 2);
        if (!/^[0-9a-f]{2}$/.test(pair)) {
            throw new Error(`not lowercase hex: "${pair}"`);
        }
        out[index] = Number.parseInt(pair, 16);
    }
    return out;
};

export const hex_from_bytes = (bytes: Uint8Array): string =>
    Array.from(bytes, (value) => value.toString(16).padStart(2, "0")).join("");

export const hex_field = (value: JsonValue, key: string): Uint8Array =>
    bytes_from_hex(string_field(value, key));

/** Finds a named case, failing loudly when a test names one that is not in the file. */
export const find_case = (cases: JsonValue[], name: string): JsonValue => {
    const found = cases.find((entry) => string_field(entry, "name") === name);
    if (found === undefined) {
        throw new Error(`no vector case named "${name}"`);
    }
    return found;
};
