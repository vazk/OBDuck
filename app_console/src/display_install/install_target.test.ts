import { describe, expect, it } from "vitest";

import { dictionary_decision, NO_DICTIONARY_MESSAGE, OTHER_DICTIONARY_MESSAGE } from "./install_target";

const CONSOLE = "cd".repeat(32);
const OTHER = "ee".repeat(32);

describe("dictionary_decision", () => {
    it("needs no project when the Gauge holds the Console's dictionary", () => {
        expect(dictionary_decision(CONSOLE, CONSOLE, null)).toMatchObject({ match: true, source: "console" });
        expect(dictionary_decision(CONSOLE, CONSOLE, OTHER)).toMatchObject({ match: true, source: "console" });
    });

    it("uses the open project's dictionary when only that one matches", () => {
        expect(dictionary_decision(OTHER, CONSOLE, OTHER)).toMatchObject({ match: true, source: "project" });
    });

    it("asks for the Gauge's project when neither matches", () => {
        expect(dictionary_decision(OTHER, CONSOLE, null)).toStrictEqual({ match: false, source: null, message: OTHER_DICTIONARY_MESSAGE });
        expect(dictionary_decision(OTHER, CONSOLE, CONSOLE)).toStrictEqual({ match: false, source: null, message: OTHER_DICTIONARY_MESSAGE });
    });

    it("says to provision a Gauge that holds no dictionary", () => {
        expect(dictionary_decision("", CONSOLE, CONSOLE)).toStrictEqual({ match: false, source: null, message: NO_DICTIONARY_MESSAGE });
    });
});
