// A typed project folder: `~` is the home directory, and a relative path is refused rather than
// read from the Console's working directory.

import { describe, expect, it } from "vitest";

import { RelativePathError, resolve_typed_directory } from "./typed_path";

describe("a typed project folder", () => {
    it("expands a leading ~ or ~/ to the home directory", () => {
        expect(resolve_typed_directory("~/.obduck/bench", "/Users/op", "darwin")).toBe("/Users/op/.obduck/bench");
        expect(resolve_typed_directory("~", "/Users/op", "darwin")).toBe("/Users/op");
        expect(resolve_typed_directory("~/", "/Users/op", "darwin")).toBe("/Users/op");
        expect(resolve_typed_directory("  ~/bench/  ", "/home/op", "linux")).toBe("/home/op/bench/");
    });

    it("keeps an absolute path, normalised", () => {
        expect(resolve_typed_directory("/Users/op/bench", "/Users/op", "darwin")).toBe("/Users/op/bench");
        expect(resolve_typed_directory("/Users/op/./x/../bench", "/Users/op", "darwin")).toBe("/Users/op/bench");
        expect(resolve_typed_directory("/tmp/~/bench", "/Users/op", "darwin")).toBe("/tmp/~/bench");
    });

    it("refuses a relative path, asking for a full one, instead of resolving it against the working directory", () => {
        for (const typed of ["bench", ".obduck/bench", "./bench", "../bench", "~op/bench", "~bench"]) {
            expect(() => resolve_typed_directory(typed, "/Users/op", "darwin")).toThrow(RelativePathError);
        }
        expect(() => resolve_typed_directory(".obduck/bench", "/Users/op", "darwin")).toThrow(
            "'.obduck/bench' is a relative path: give a full path, such as /Users/op/obduck/bench or ~/obduck/bench"
        );
    });

    it("follows Windows's rules on Windows", () => {
        expect(resolve_typed_directory("~\\obduck\\bench", "C:\\Users\\op", "win32")).toBe("C:\\Users\\op\\obduck\\bench");
        expect(resolve_typed_directory("~/obduck", "C:\\Users\\op", "win32")).toBe("C:\\Users\\op\\obduck");
        expect(resolve_typed_directory("D:\\projects\\sti", "C:\\Users\\op", "win32")).toBe("D:\\projects\\sti");
        expect(() => resolve_typed_directory("projects\\sti", "C:\\Users\\op", "win32")).toThrow(RelativePathError);
        // On macOS and Linux a backslash is part of a name, so `~\x` is relative there.
        expect(() => resolve_typed_directory("~\\obduck", "/Users/op", "darwin")).toThrow(RelativePathError);
    });
});
