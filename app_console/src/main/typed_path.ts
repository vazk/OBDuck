// A folder the operator typed, made into the path the main process opens.
//
// The window's folder fields take whatever the operator types, and a shell is not there to expand
// it. So a leading `~` or `~/` is the home directory here, and any other path must be absolute:
// a relative one would be resolved against the Console's working directory (the app's own folder
// when launched with `npm start`), which is never what the operator meant. It is refused with
// words instead. `~user` is not expanded; it is relative, so it is refused too.
//
// `home` and `platform` are parameters so every branch is testable from any host.

import { posix, win32 } from "node:path";

export class RelativePathError extends Error {}

export const resolve_typed_directory = (typed: string, home: string, platform: string = process.platform): string => {
    const path = platform === "win32" ? win32 : posix;
    const trimmed = typed.trim();
    const separators = platform === "win32" ? ["/", "\\"] : ["/"];
    if (trimmed === "~") {
        return path.normalize(home);
    }
    if (trimmed.startsWith("~") && separators.includes(trimmed.charAt(1))) {
        return path.join(home, trimmed.slice(2));
    }
    if (!path.isAbsolute(trimmed)) {
        throw new RelativePathError(
            `'${trimmed}' is a relative path: give a full path, such as ${path.join(home, "obduck", "bench")} or ~/obduck/bench`
        );
    }
    return path.normalize(trimmed);
};
