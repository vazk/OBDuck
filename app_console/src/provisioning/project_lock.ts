// D-088: one Console at a time. The Console's main process and `provision_cli` take this lock
// when they open a project and release it when they close it, so two writers never save the
// same `project.json` or prune each other's keys.
//
// The lock is a file in the project directory, `console.lock`, naming the holder's PID and host.
// It is taken atomically: the holder's record is written whole to a uniquely named file, then
// hard-linked to the lock's name, which fails if the name exists. A reader therefore never sees
// a half-written lock. A crash leaves the file behind; the next taker reclaims it when its PID
// is no longer alive on the same host. A lock from another host is never reclaimed here, since
// this host cannot see that process: it is removed by hand once nothing there holds it.
//
// Reclaiming moves the stale file aside under a unique name and checks that what it moved is
// the stale record it read. If another taker reclaimed it first and its own lock was moved
// instead, that lock is linked back.

import { randomBytes } from "node:crypto";
import { readFileSync, unlinkSync } from "node:fs";
import { link, open, readFile, rename, unlink } from "node:fs/promises";
import { hostname } from "node:os";
import { join, resolve } from "node:path";

import { ProjectNotFoundError } from "./project_store";

export const PROJECT_LOCK_FILE = "console.lock";
const LOCK_FORMAT = "obduck-project-lock";
const LOCK_FILE_MODE = 0o600;
/** Takes after a release or a reclaim before giving up: each loses only to another taker. */
const MAX_ATTEMPTS = 5;

export interface LockHolder {
    pid: number;
    host: string;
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
    /** For tests: whether a process on this host is alive. */
    is_alive?: (pid: number) => boolean;
}

/** Another Console or `provision_cli` holds the project open. */
export class ProjectLockedError extends Error {
    readonly path: string;
    /** Null when the lock file cannot be read as a lock. */
    readonly holder: LockHolder | null;
    constructor(path: string, holder: LockHolder | null, this_host: string) {
        super(locked_message(path, holder, this_host));
        this.path = path;
        this.holder = holder;
    }
}

const locked_message = (path: string, holder: LockHolder | null, this_host: string): string => {
    if (holder === null) {
        return `the project is locked: ${path} exists but is not a lock this tool can read. ` +
            "If no Console or provision_cli has this project open, remove that file.";
    }
    const who = `${holder.tool} (process ${String(holder.pid)} on ${holder.host}, since ${holder.taken_at})`;
    if (holder.host !== this_host) {
        return `the project is open in ${who}; one Console at a time. That host is not this one, so ` +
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
    if (record["format"] !== LOCK_FORMAT || typeof pid !== "number" || !Number.isInteger(pid) || pid <= 0 ||
        typeof host !== "string" || typeof tool !== "string" || typeof token !== "string" || typeof taken_at !== "string") {
        return null;
    }
    return { format: LOCK_FORMAT, pid, host, tool, token, taken_at };
};

const public_holder = (record: LockRecord): LockHolder => ({
    pid: record.pid,
    host: record.host,
    tool: record.tool,
    taken_at: record.taken_at
});

const code_of = (error: unknown): string | undefined => (error as NodeJS.ErrnoException).code;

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

const write_new_file = async (path: string, text: string): Promise<void> => {
    const handle = await open(path, "wx", LOCK_FILE_MODE);
    try {
        await handle.writeFile(text, "utf8");
        await handle.sync();
    } finally {
        await handle.close();
    }
};

/** Moves the stale lock aside, if it is still the one read. */
const reclaim = async (path: string, stale_text: string): Promise<void> => {
    const aside = `${path}.${randomBytes(8).toString("hex")}.stale`;
    try {
        await rename(path, aside);
    } catch (error: unknown) {
        if (code_of(error) === "ENOENT") {
            return;
        }
        throw error;
    }
    try {
        const moved = await readFile(aside, "utf8");
        if (moved !== stale_text) {
            // Another taker reclaimed it first, and this moved its lock: put that back.
            await link(aside, path).catch((error: unknown) => {
                if (code_of(error) !== "EEXIST") {
                    throw error;
                }
            });
        }
    } finally {
        await unlink(aside).catch(() => undefined);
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

    /** Takes the project's lock, reclaiming one left by a process gone from this host. */
    static async acquire(directory: string, options: ProjectLockOptions): Promise<ProjectLock> {
        const root = resolve(directory);
        const path = join(root, PROJECT_LOCK_FILE);
        const this_host = hostname();
        const is_alive = options.is_alive ?? process_alive;
        const record: LockRecord = {
            format: LOCK_FORMAT,
            pid: process.pid,
            host: this_host,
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
            throw error;
        }

        try {
            let last: LockHolder | null = null;
            for (let attempt = 0; attempt < MAX_ATTEMPTS; attempt += 1) {
                try {
                    await link(temp_path, path);
                    return new ProjectLock(path, record.token);
                } catch (error: unknown) {
                    if (code_of(error) !== "EEXIST") {
                        throw error;
                    }
                }
                const held_text = await read_if_present(path);
                if (held_text === null) {
                    continue;
                }
                const held = read_holder(held_text);
                if (held === null) {
                    throw new ProjectLockedError(path, null, this_host);
                }
                last = public_holder(held);
                if (held.host !== this_host || is_alive(held.pid)) {
                    throw new ProjectLockedError(path, last, this_host);
                }
                await reclaim(path, held_text);
            }
            throw new ProjectLockedError(path, last, this_host);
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
