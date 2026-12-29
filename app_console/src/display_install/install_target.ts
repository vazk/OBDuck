// Whether a layout can be compiled for an attached Gauge without opening its project (D-094).
//
// A bundle names the dictionary it was compiled against, and a Gauge activates it only when that
// is the dictionary it holds (docs/17 step 2, GetStatus.dictionary_sha256). The Console ships one
// dictionary, schema/generated's canonical text, and compiles against it. When the Gauge holds
// that one, nothing else is needed: the bundle is compiled for the Gauge's own stable ID, hardware
// string and panel, as Hello and GetObjectStatus report them. When it holds another, only the
// project that provisioned it knows that dictionary, so the operator opens it.
//
// Pure: the main process reads the hashes and acts on the answer.

/** What the Gauge holds against what the Console could compile with. */
export interface DictionaryDecision {
    /** A layout compiled with the Console's dictionary, or the open project's, would activate. */
    match: boolean;
    /** Which dictionary to compile with when it matches. */
    source: "console" | "project" | null;
    /** In words, for the Install dialog. */
    message: string;
}

export const NO_DICTIONARY_MESSAGE = "This Gauge holds no dictionary yet: provision it first.";
export const OTHER_DICTIONARY_MESSAGE = "This Gauge was provisioned with another dictionary; open its project.";

/**
 * The Gauge's dictionary hash against the Console's and, when a project is open, the project's.
 * All three are lowercase hex; an empty Gauge hash means it holds none.
 */
export const dictionary_decision = (
    gauge_sha256_hex: string,
    console_sha256_hex: string,
    project_sha256_hex: string | null
): DictionaryDecision => {
    if (gauge_sha256_hex === "") {
        return { match: false, source: null, message: NO_DICTIONARY_MESSAGE };
    }
    if (gauge_sha256_hex === console_sha256_hex) {
        return { match: true, source: "console", message: "This Gauge holds the dictionary this Console ships, so no project is needed." };
    }
    if (project_sha256_hex !== null && gauge_sha256_hex === project_sha256_hex) {
        return { match: true, source: "project", message: "This Gauge holds the open project's dictionary." };
    }
    return { match: false, source: null, message: OTHER_DICTIONARY_MESSAGE };
};
