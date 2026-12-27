// D-088: one Console at a time. The Console's main process and `provision_cli` take this lock
// when they open a project and release it when they close it, so two writers never save the
// same `project.json` or prune each other's keys.
//
// The lock is a file in the project directory, `console.lock`, naming the holder's PID, host
// name and, where the OS offers one without a new dependency, a stable machine ID (macOS's
// IOPlatformUUID, Linux's machine-id, Windows's MachineGuid). It is taken atomically: the
// holder's record is written whole to a uniquely named file, then hard-linked to the lock's
// name, which fails if the name exists. A reader therefore never sees a half-written lock.
//
// A volume with no hard links (exFAT, many SMB shares) refuses link(2). There the lock is
// created with O_EXCL alone and its record written into it. What that gives up: the name exists
// before its record does, so a taker that reads it in that moment finds a lock it cannot read
// and is refused (never a reclaim, so never two holders), and a crash between the create and
// the write leaves an empty lock for the operator to remove. O_EXCL on an SMB share is only as
// exclusive as the server makes it.
//
// A crash leaves the lock behind; the next taker reclaims it when its PID is no longer alive on
// the same machine, since a machine can only see its own processes. Which machine took a lock is
// judged in one of two ways:
//
//   - Both records carry a machine ID: the IDs decide, and the host names are not compared. macOS
//     may rename the host (a network change, a Sharing setting), so a renamed Mac still reclaims
//     its own stale lock; and another machine that shares this host name but carries another ID
//     is another machine, whose lock is not reclaimed here.
//   - Either record has none (an OS where none could be read, or a lock written before IDs were
//     recorded): the host names decide. A namesake machine is then taken for this one, and its
//     lock is reclaimed once no process here has the holder's PID.
//
// A lock judged to be another machine's is never reclaimed here: it is removed by hand once
// nothing there holds it.
//
// Cloned machines break the ID rule, and it is kept anyway, for the renamed Mac. A virtual
// machine cloned from an image that carries its ID (Linux's /etc/machine-id copied with the disk,
// Windows's MachineGuid kept when the image was not generalised with sysprep, a macOS VM whose
// hardware UUID was copied with its configuration) has the original's ID whatever its host name.
// Two such clones each take the other for themselves: a lock held by a live Console on one is
// reclaimed by the other once no process there has the holder's PID, and both then hold the
// project. Give each clone its own ID before it opens a shared project (on Linux, empty
// /etc/machine-id and run `systemd-machine-id-setup`; on Windows, sysprep the image).
//
// Reclaiming is serialised by a second file, `console.lock.reclaim`, created with O_EXCL. Only
// its holder removes a stale lock, and only after reading the lock again under it and finding
// the stale record it judged; it then removes the reclaim file and links its own lock as any
// taker does. Nothing else removes a lock but its holder's release, which removes only its own
// token, so no reclaim can remove a lock another taker took in the meantime: three or more
// takers meeting one stale lock leave exactly one holder. The one window left is a reclaimer
// crashing while it holds the reclaim file (a read and two unlinks). The reclaim file then
// stays, and every later taker that meets a stale lock is refused, naming that file, until the
// operator removes it. It is never removed automatically, because two takers removing it at once
// would reopen the race it closes. A taker that meets no stale lock is not affected.

import { execFile } from "node:child_process";
import { randomBytes } from "node:crypto";
import { readFileSync, unlinkSync } from "node:fs";
import { link, open, readFile, unlink } from "node:fs/promises";
import { hostname } from "node:os";
import { join, resolve } from "node:path";

import { ProjectNotFoundError } from "./project_store";

export const PROJECT_LOCK_FILE = "console.lock";
const RECLAIM_SUFFIX = ".reclaim";
const LOCK_FORMAT = "obduck-project-lock";
const LOCK_FILE_MODE = 0o600;
/** Takes after a release or a reclaim before giving up: each loses only to another taker. */
const MAX_ATTEMPTS = 5;
/** How long a taker waits for another's reclaim to finish before looking again, ms. */
const RECLAIM_WAIT_MS = 20;
/** link(2) failures that mean the volume has no hard links, not that the name is taken. */
const NO_HARD_LINKS: ReadonlySet<string> = new Set(["EPERM", "ENOTSUP", "EOPNOTSUPP", "ENOSYS", "EXDEV"]);

export interface LockHolder {
    pid: number;
    host: string;
    /** The OS's stable machine identifier, or null where none could be read. */
    machine_id: string | null;
    /** Which tool holds it: "console" or "provision_cli". */
    tool: string;
    taken_at: string;
}

interface LockRecord extends LockHolder {
    format: typeof LOCK_FORMAT;
    /** Names this taking, so a release never removes a lock someone else took since. */
    token: string;
}

export interface ProjectLockOptions {
    tool: string;
    /** For tests: whether a process on this machine is alive. */
    is_alive?: (pid: number) => boolean;
    /** For tests: link(2), to play a volume that has no hard links. */
    link?: (existing: string, name: string) => Promise<void>;
    /** For tests: this machine's stable ID. */
    machine_id?: () => Promise<string | null>;
    /** For tests: how long to wait for another taker's reclaim, ms. */
    reclaim_wait_ms?: number;
    /** For tests: runs once the reclaim file is held and before the lock is read again under it,
     * so a test can play another taker changing the lock in that window. */
    after_reclaim_guard?: () => Promise<void>;
}

/** Another Console or `provision_cli` holds the project open. */
export class ProjectLockedError extends Error {
    readonly path: string;
    /** Null when the lock file cannot be read as a lock. */
    readonly holder: LockHolder | null;
    constructor(path: string, holder: LockHolder | null, here: Machine, message: string | null = null) {
        super(message ?? locked_message(path, holder, here));
        this.path = path;
        this.holder = holder;
    }
}

/** The lock was left by a process that is gone, and it cannot be reclaimed because the reclaim
 * file is there: a reclaim is under way, or more likely a Console or `provision_cli` stopped while
 * it held that file. Only the operator removes it, and both files, and only when nothing else is
 * opening the project. Not a live holder: the window words it apart from one. */
export class ProjectLockReclaimBlockedError extends ProjectLockedError {
    /** `console.lock.reclaim`, the file the interrupted reclaim left. */
    readonly reclaim_path: string;
    constructor(path: string, reclaim_path: string, holder: LockHolder | null, here: Machine) {
        super(path, holder, here,
            `the project's lock ${path} was left by a process that is gone, and it cannot be reclaimed while ` +
            `${reclaim_path} exists: another reclaim is under way, or one was interrupted by a crash. If no Console or ` +
            `provision_cli is opening this project, remove ${reclaim_path} and ${path}.`);
        this.reclaim_path = reclaim_path;
    }
}

/** Which machine a lock was taken on: its host name, and its stable ID where it has one. */
interface Machine {
    host: string;
    machine_id: string | null;
}

const locked_message = (path: string, holder: LockHolder | null, here: Machine): string => {
    if (holder === null) {
        return `the project is locked: ${path} exists but is not a lock this tool can read. ` +
            "If no Console or provision_cli has this project open, remove that file.";
    }
    const who = `${holder.tool} (process ${String(holder.pid)} on ${holder.host}, since ${holder.taken_at})`;
    if (!same_machine(holder, here)) {
        const other = holder.host === here.host ? "That is another machine with this host's name" : "That host is not this one";
        return `the project is open in ${who}; one Console at a time. ${other}, so ` +
            `the lock is not reclaimed here: close it there, or remove ${path} once nothing there holds it.`;
    }
    return `the project is open in ${who}; one Console at a time. Close it there first. ` +
        `If no such process is running, remove ${path}.`;
};

/** kill(pid, 0) sends nothing: it only asks whether the process exists. EPERM: it does. */
const process_alive = (pid: number): boolean => {
    try {
        process.kill(pid, 0);
        return true;
    } catch (error: unknown) {
        return (error as NodeJS.ErrnoException).code === "EPERM";
    }
};

const output_of = (file: string, args: string[]): Promise<string> =>
    new Promise((done) => {
        execFile(file, args, { timeout: 2000, windowsHide: true }, (error, stdout) => {
            done(error === null ? stdout : "");
        });
    });

const read_machine_id = async (): Promise<string | null> => {
    if (process.platform === "darwin") {
        const text = await output_of("/usr/sbin/ioreg", ["-rd1", "-c", "IOPlatformExpertDevice"]);
        return /"IOPlatformUUID" = "([0-9A-Fa-f-]{36})"/u.exec(text)?.[1]?.toLowerCase() ?? null;
    }
    if (process.platform === "linux") {
        for (const path of ["/etc/machine-id", "/var/lib/dbus/machine-id"]) {
            const text = (await readFile(path, "utf8").catch(() => "")).trim();
            if (/^[0-9a-f]{32}$/u.test(text)) {
                return text;
            }
        }
        return null;
    }
    if (process.platform === "win32") {
        const text = await output_of("reg", ["query", "HKLM\\SOFTWARE\\Microsoft\\Cryptography", "/v", "MachineGuid"]);
        return /MachineGuid\s+REG_SZ\s+([0-9A-Fa-f-]{36})/u.exec(text)?.[1]?.toLowerCase() ?? null;
    }
    return null;
};

let machine_id_once: Promise<string | null> | null = null;

/** This machine's stable ID, read once per process; null where the OS offers none. */
const system_machine_id = (): Promise<string | null> => {
    machine_id_once ??= read_machine_id().catch(() => null);
    return machine_id_once;
};

const read_holder = (text: string): LockRecord | null => {
    let parsed: unknown;
    try {
        parsed = JSON.parse(text);
    } catch {
        return null;
    }
    if (typeof parsed !== "object" || parsed === null) {
        return null;
    }
    const record = parsed as Record<string, unknown>;
    const { pid, host, tool, token, taken_at } = record;
    // A lock written before the machine ID was recorded has none, and is judged by host name.
    const machine_id = record["machine_id"] ?? null;
    if (record["format"] !== LOCK_FORMAT || typeof pid !== "number" || !Number.isInteger(pid) || pid <= 0 ||
        typeof host !== "string" || typeof tool !== "string" || typeof token !== "string" || typeof taken_at !== "string" ||
        (machine_id !== null && typeof machine_id !== "string")) {
        return null;
    }
    return { format: LOCK_FORMAT, pid, host, machine_id, tool, token, taken_at };
};

const public_holder = (record: LockRecord): LockHolder => ({
    pid: record.pid,
    host: record.host,
    machine_id: record.machine_id,
    tool: record.tool,
    taken_at: record.taken_at
});

/** By machine ID when both records carry one, else by host name. Two records with one ID are one
 * machine whatever their host names: right for a renamed Mac, wrong for clones that share an ID
 * (see the head of this file). */
const same_machine = (held: Machine, here: Machine): boolean =>
    held.machine_id !== null && here.machine_id !== null ? held.machine_id === here.machine_id : held.host === here.host;

const code_of = (error: unknown): string | undefined => (error as NodeJS.ErrnoException).code;

const sleep = (ms: number): Promise<void> => new Promise((done) => setTimeout(done, ms));

const read_if_present = async (path: string): Promise<string | null> => {
    try {
        return await readFile(path, "utf8");
    } catch (error: unknown) {
        if (code_of(error) === "ENOENT") {
            return null;
        }
        throw error;
    }
};

/** Creates `path` exclusively and writes `text` into it. EEXIST: the name is taken. */
const write_new_file = async (path: string, text: string): Promise<void> => {
    const handle = await open(path, "wx", LOCK_FILE_MODE);
    try {
        await handle.writeFile(text, "utf8");
        await handle.sync();
    } catch (error: unknown) {
        await handle.close().catch(() => undefined);
        await unlink(path).catch(() => undefined);
        throw error;
    }
    await handle.close();
};

const lock_failure = (root: string, error: unknown): Error =>
    new Error(`the project lock could not be taken in ${root}: ${error instanceof Error ? error.message : String(error)}`);

/** removed: the stale lock is gone. changed: it was taken or released since it was read. busy:
 * another taker is reclaiming it now. */
type Reclaim = "removed" | "changed" | "busy";

/** Under the reclaim file, removes the lock if it still holds the stale record read. */
const reclaim = async (
    path: string,
    stale_text: string,
    record_text: string,
    after_guard: () => Promise<void>
): Promise<Reclaim> => {
    const guard = `${path}${RECLAIM_SUFFIX}`;
    try {
        await write_new_file(guard, record_text);
    } catch (error: unknown) {
        if (code_of(error) === "EEXIST") {
            return "busy";
        }
        throw error;
    }
    try {
        await after_guard();
        // The stale record was read before the guard was held: another taker may have reclaimed
        // it and taken the lock since. Only the record judged stale is ever removed.
        if ((await read_if_present(path)) !== stale_text) {
            return "changed";
        }
        await unlink(path).catch((error: unknown) => {
            if (code_of(error) !== "ENOENT") {
                throw error;
            }
        });
        return "removed";
    } finally {
        await unlink(guard).catch(() => undefined);
    }
};

export class ProjectLock {
    readonly path: string;
    readonly #token: string;
    #released = false;

    private constructor(path: string, token: string) {
        this.path = path;
        this.#token = token;
    }

    /** Takes the project's lock, reclaiming one left by a process gone from this machine. */
    static async acquire(directory: string, options: ProjectLockOptions): Promise<ProjectLock> {
        const root = resolve(directory);
        const path = join(root, PROJECT_LOCK_FILE);
        const this_host = hostname();
        const is_alive = options.is_alive ?? process_alive;
        const link_name = options.link ?? link;
        const reclaim_wait_ms = options.reclaim_wait_ms ?? RECLAIM_WAIT_MS;
        const after_reclaim_guard = options.after_reclaim_guard ?? (() => Promise.resolve());
        const record: LockRecord = {
            format: LOCK_FORMAT,
            pid: process.pid,
            host: this_host,
            machine_id: await (options.machine_id ?? system_machine_id)(),
            tool: options.tool,
            token: randomBytes(16).toString("hex"),
            taken_at: new Date().toISOString()
        };
        const text = `${JSON.stringify(record, null, 2)}\n`;
        const temp_path = `${path}.${record.token}.tmp`;
        try {
            await write_new_file(temp_path, text);
        } catch (error: unknown) {
            if (code_of(error) === "ENOENT") {
                throw new ProjectNotFoundError(`${root} does not exist`);
            }
            throw lock_failure(root, error);
        }

        /** True when this taking now holds the lock; false when the name is taken. */
        let hard_links = true;
        const take = async (): Promise<boolean> => {
            if (hard_links) {
                try {
                    await link_name(temp_path, path);
                    return true;
                } catch (error: unknown) {
                    const code = code_of(error) ?? "";
                    if (code === "EEXIST") {
                        return false;
                    }
                    if (!NO_HARD_LINKS.has(code)) {
                        throw lock_failure(root, error);
                    }
                    hard_links = false;
                }
            }
            try {
                await write_new_file(path, text);
                return true;
            } catch (error: unknown) {
                if (code_of(error) === "EEXIST") {
                    return false;
                }
                throw lock_failure(root, error);
            }
        };

        try {
            let last: LockHolder | null = null;
            let reclaim_busy = 0;
            for (let attempt = 0; attempt < MAX_ATTEMPTS; attempt += 1) {
                if (await take()) {
                    return new ProjectLock(path, record.token);
                }
                const held_text = await read_if_present(path);
                if (held_text === null) {
                    continue;
                }
                const held = read_holder(held_text);
                if (held === null) {
                    throw new ProjectLockedError(path, null, record);
                }
                last = public_holder(held);
                if (!same_machine(held, record) || is_alive(held.pid)) {
                    throw new ProjectLockedError(path, last, record);
                }
                if (await reclaim(path, held_text, text, after_reclaim_guard) === "busy") {
                    reclaim_busy += 1;
                    await sleep(reclaim_wait_ms);
                }
            }
            if (reclaim_busy === MAX_ATTEMPTS) {
                throw new ProjectLockReclaimBlockedError(path, `${path}${RECLAIM_SUFFIX}`, last, record);
            }
            throw new ProjectLockedError(path, last, record);
        } finally {
            await unlink(temp_path).catch(() => undefined);
        }
    }

    /** Removes the lock if it is still this taking's. Safe to call more than once. */
    async release(): Promise<void> {
        this.release_now();
        return Promise.resolve();
    }

    /** `release`, synchronously: for a process on its way out, which cannot wait for a promise. */
    release_now(): void {
        if (this.#released) {
            return;
        }
        this.#released = true;
        let text: string;
        try {
            text = readFileSync(this.path, "utf8");
        } catch (error: unknown) {
            if (code_of(error) === "ENOENT") {
                return;
            }
            throw error;
        }
        if (read_holder(text)?.token !== this.#token) {
            return;
        }
        try {
            unlinkSync(this.path);
        } catch (error: unknown) {
            if (code_of(error) !== "ENOENT") {
                throw error;
            }
        }
    }
}
