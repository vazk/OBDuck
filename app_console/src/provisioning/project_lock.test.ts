// D-088: one Console at a time. The project lock the Console's main process and
// `provision_cli` both take, on the host: two holders, a stale lock reclaimed, the release.

import { mkdir, mkdtemp, readdir, readFile, rm, writeFile } from "node:fs/promises";
import { hostname, tmpdir } from "node:os";
import { join } from "node:path";

import { afterEach, describe, expect, it } from "vitest";

import { ProjectNotFoundError } from "./project_store";
import { PROJECT_LOCK_FILE, ProjectLock, ProjectLockedError, ProjectLockReclaimBlockedError } from "./project_lock";

const scratch: string[] = [];

afterEach(async () => {
    for (const directory of scratch.splice(0)) {
        await rm(directory, { recursive: true, force: true });
    }
});

const project_directory = async (): Promise<string> => {
    const root = await mkdtemp(join(tmpdir(), "obduck-lock-"));
    scratch.push(root);
    const directory = join(root, "bench");
    await mkdir(directory);
    return directory;
};

const stale_holder = (pid: number, host: string): string =>
    JSON.stringify({ format: "obduck-project-lock", pid, host, tool: "console", token: "ab".repeat(16), taken_at: "2026-12-24T00:00:00.000Z" });

describe("ProjectLock", () => {
    it("records this process and host, and refuses a second holder until the first releases", async () => {
        const directory = await project_directory();
        const first = await ProjectLock.acquire(directory, { tool: "console" });
        const held = JSON.parse(await readFile(join(directory, PROJECT_LOCK_FILE), "utf8")) as { pid: number; host: string; tool: string };
        expect(held).toMatchObject({ pid: process.pid, host: hostname(), tool: "console" });

        const second = await ProjectLock.acquire(directory, { tool: "provision_cli" }).catch((error: unknown) => error);
        expect(second).toBeInstanceOf(ProjectLockedError);
        const refused = second as ProjectLockedError;
        expect(refused.holder).toMatchObject({ pid: process.pid, host: hostname(), tool: "console" });
        expect(refused.message).toContain(`process ${String(process.pid)} on ${hostname()}`);
        expect(refused.message).toContain(join(directory, PROJECT_LOCK_FILE));

        await first.release();
        expect(await readdir(directory)).toStrictEqual([]);
        const third = await ProjectLock.acquire(directory, { tool: "provision_cli" });
        await third.release();
    });

    it("lets only one of many simultaneous takers hold it", async () => {
        const directory = await project_directory();
        const attempts = await Promise.allSettled(
            Array.from({ length: 8 }, () => ProjectLock.acquire(directory, { tool: "console" }))
        );
        const won = attempts.filter((attempt) => attempt.status === "fulfilled");
        expect(won).toHaveLength(1);
        for (const attempt of attempts) {
            if (attempt.status === "rejected") {
                expect(attempt.reason).toBeInstanceOf(ProjectLockedError);
            }
        }
        for (const attempt of won) {
            await attempt.value.release();
        }
        expect(await readdir(directory)).toStrictEqual([]);
    });

    it("reclaims a lock whose process is gone on this host", async () => {
        const directory = await project_directory();
        const dead_pid = 999_999;
        await writeFile(join(directory, PROJECT_LOCK_FILE), stale_holder(dead_pid, hostname()));
        const lock = await ProjectLock.acquire(directory, { tool: "console", is_alive: (pid) => pid !== dead_pid });
        const held = JSON.parse(await readFile(join(directory, PROJECT_LOCK_FILE), "utf8")) as { pid: number };
        expect(held.pid).toBe(process.pid);
        await lock.release();
    });

    it("reclaims a stale lock through the real liveness check", async () => {
        // A PID above the kernel's limit is never alive.
        const directory = await project_directory();
        await writeFile(join(directory, PROJECT_LOCK_FILE), stale_holder(2 ** 31 - 2, hostname()));
        const lock = await ProjectLock.acquire(directory, { tool: "console" });
        await lock.release();
    });

    it("does not reclaim a lock held by a live process, or one from another host", async () => {
        const directory = await project_directory();
        await writeFile(join(directory, PROJECT_LOCK_FILE), stale_holder(4242, hostname()));
        await expect(ProjectLock.acquire(directory, { tool: "console", is_alive: () => true }))
            .rejects.toBeInstanceOf(ProjectLockedError);

        await writeFile(join(directory, PROJECT_LOCK_FILE), stale_holder(4242, "another-host"));
        const refused = await ProjectLock.acquire(directory, { tool: "console", is_alive: () => false })
            .catch((error: unknown) => error);
        expect(refused).toBeInstanceOf(ProjectLockedError);
        expect((refused as ProjectLockedError).message).toContain("another-host");
    });

    it("refuses an unreadable lock file rather than guess who holds it", async () => {
        const directory = await project_directory();
        await writeFile(join(directory, PROJECT_LOCK_FILE), "");
        const refused = await ProjectLock.acquire(directory, { tool: "console", is_alive: () => false })
            .catch((error: unknown) => error);
        expect(refused).toBeInstanceOf(ProjectLockedError);
        expect((refused as ProjectLockedError).holder).toBeNull();
    });

    it("releases once, and never removes a lock another holder took since", async () => {
        const directory = await project_directory();
        const lock = await ProjectLock.acquire(directory, { tool: "console" });
        await lock.release();
        const other = await ProjectLock.acquire(directory, { tool: "provision_cli" });
        await lock.release();
        expect(await readdir(directory)).toStrictEqual([PROJECT_LOCK_FILE]);
        await other.release();
    });

    it("lets only one of many simultaneous takers reclaim a stale lock and hold it", async () => {
        // Three or more takers meeting one stale lock: one reclaiming while another has already
        // taken the lock must never leave two holders.
        for (let round = 0; round < 10; round += 1) {
            const directory = await project_directory();
            await writeFile(join(directory, PROJECT_LOCK_FILE), stale_holder(999_999, hostname()));
            const attempts = await Promise.allSettled(
                Array.from({ length: 6 }, () => ProjectLock.acquire(directory, { tool: "console", is_alive: (pid) => pid !== 999_999 }))
            );
            const won = attempts.filter((attempt) => attempt.status === "fulfilled");
            expect(won).toHaveLength(1);
            for (const attempt of attempts) {
                if (attempt.status === "rejected") {
                    expect(attempt.reason).toBeInstanceOf(ProjectLockedError);
                }
            }
            for (const attempt of won) {
                await attempt.value.release();
            }
            expect(await readdir(directory)).toStrictEqual([]);
        }
    });

    it("reads the lock again under the reclaim file, and leaves a lock another taker took since", async () => {
        // This taker judged the lock stale; before it held the reclaim file, another taker
        // reclaimed it and took the lock. The re-read under the reclaim file must find that.
        const directory = await project_directory();
        const lock_path = join(directory, PROJECT_LOCK_FILE);
        await writeFile(lock_path, stale_holder(999_999, hostname()));
        const live_pid = 4242;
        const other = JSON.stringify({ ...JSON.parse(stale_holder(live_pid, hostname())) as object, token: "cd".repeat(16) });
        let hooked = 0;
        const refused = await ProjectLock.acquire(directory, {
            tool: "console",
            is_alive: (pid) => pid === live_pid,
            after_reclaim_guard: async () => {
                hooked += 1;
                await rm(lock_path);
                await writeFile(lock_path, other);
            }
        }).catch((error: unknown) => error);
        expect(hooked).toBe(1);
        expect(refused).toBeInstanceOf(ProjectLockedError);
        expect((refused as ProjectLockedError).holder).toMatchObject({ pid: live_pid });
        // The other taker's lock is untouched, and nothing of this taker's is left behind.
        expect(await readFile(lock_path, "utf8")).toBe(other);
        expect(await readdir(directory)).toStrictEqual([PROJECT_LOCK_FILE]);
    });

    it("refuses, naming it, a reclaim left unfinished by a crash, and reclaims nothing under it", async () => {
        const directory = await project_directory();
        await writeFile(join(directory, PROJECT_LOCK_FILE), stale_holder(999_999, hostname()));
        await writeFile(join(directory, `${PROJECT_LOCK_FILE}.reclaim`), stale_holder(999_998, hostname()));
        const refused = await ProjectLock.acquire(directory, { tool: "console", is_alive: () => false, reclaim_wait_ms: 1 })
            .catch((error: unknown) => error);
        expect(refused).toBeInstanceOf(ProjectLockedError);
        expect((refused as ProjectLockedError).message).toContain(join(directory, `${PROJECT_LOCK_FILE}.reclaim`));
        expect(JSON.parse(await readFile(join(directory, PROJECT_LOCK_FILE), "utf8"))).toMatchObject({ pid: 999_999 });
        // Its own kind, naming both files, so the window does not call it a live holder.
        expect(refused).toBeInstanceOf(ProjectLockReclaimBlockedError);
        expect((refused as ProjectLockReclaimBlockedError).reclaim_path).toBe(join(directory, `${PROJECT_LOCK_FILE}.reclaim`));
        expect((refused as ProjectLockReclaimBlockedError).path).toBe(join(directory, PROJECT_LOCK_FILE));
    });

    it("refuses a live holder as a plain lock, never as a blocked reclaim, even with a reclaim file left", async () => {
        const directory = await project_directory();
        await writeFile(join(directory, PROJECT_LOCK_FILE), stale_holder(4242, hostname()));
        await writeFile(join(directory, `${PROJECT_LOCK_FILE}.reclaim`), stale_holder(999_998, hostname()));
        const refused = await ProjectLock.acquire(directory, { tool: "console", is_alive: () => true, reclaim_wait_ms: 1 })
            .catch((error: unknown) => error);
        expect(refused).toBeInstanceOf(ProjectLockedError);
        expect(refused).not.toBeInstanceOf(ProjectLockReclaimBlockedError);
        expect((refused as ProjectLockedError).holder).toMatchObject({ pid: 4242 });
    });

    it("falls back to an exclusive create where the volume has no hard links", async () => {
        // exFAT and SMB volumes refuse link(2); the lock is then created with O_EXCL alone.
        for (const code of ["EPERM", "ENOTSUP", "ENOSYS"]) {
            const directory = await project_directory();
            const no_links = (): Promise<void> => Promise.reject(Object.assign(new Error(`${code}: operation not permitted, link`), { code }));
            const lock = await ProjectLock.acquire(directory, { tool: "console", link: no_links });
            const held = JSON.parse(await readFile(join(directory, PROJECT_LOCK_FILE), "utf8")) as { pid: number };
            expect(held.pid).toBe(process.pid);
            const second = await ProjectLock.acquire(directory, { tool: "provision_cli", link: no_links }).catch((error: unknown) => error);
            expect(second).toBeInstanceOf(ProjectLockedError);
            await lock.release();
            expect(await readdir(directory)).toStrictEqual([]);
        }
        // Any other failure is said plainly, with the directory it was in.
        const directory = await project_directory();
        const broken = (): Promise<void> => Promise.reject(Object.assign(new Error("EIO: i/o error, link"), { code: "EIO" }));
        await expect(ProjectLock.acquire(directory, { tool: "console", link: broken }))
            .rejects.toThrow(`the project lock could not be taken in ${directory}`);
    });

    it("records a stable machine ID, and tells this machine by it when its host name changed", async () => {
        const directory = await project_directory();
        const lock = await ProjectLock.acquire(directory, { tool: "console", machine_id: () => Promise.resolve("machine-a") });
        const held = JSON.parse(await readFile(join(directory, PROJECT_LOCK_FILE), "utf8")) as { machine_id: string | null };
        expect(held.machine_id).toBe("machine-a");
        await lock.release();

        // The host was renamed since, and the machine is the same: the stale lock is reclaimed.
        const renamed = JSON.stringify({ ...JSON.parse(stale_holder(999_999, "old-name")) as object, machine_id: "machine-a" });
        await writeFile(join(directory, PROJECT_LOCK_FILE), renamed);
        const reclaimed = await ProjectLock.acquire(directory, {
            tool: "console", is_alive: (pid) => pid !== 999_999, machine_id: () => Promise.resolve("machine-a")
        });
        await reclaimed.release();

        // Another machine that shares this host name, with both records carrying different
        // machine IDs, is not reclaimed from here. (Without an ID on either side, the host name
        // decides, and a namesake is taken for this machine.)
        const namesake = JSON.stringify({ ...JSON.parse(stale_holder(999_999, hostname())) as object, machine_id: "machine-b" });
        await writeFile(join(directory, PROJECT_LOCK_FILE), namesake);
        const refused = await ProjectLock.acquire(directory, { tool: "console", is_alive: () => false, machine_id: () => Promise.resolve("machine-a") })
            .catch((error: unknown) => error);
        expect(refused).toBeInstanceOf(ProjectLockedError);
        expect((refused as ProjectLockedError).message).toContain("another machine with this host's name");
    });

    it("reports a missing project directory as not found", async () => {
        const directory = join(await project_directory(), "absent");
        await expect(ProjectLock.acquire(directory, { tool: "console" })).rejects.toBeInstanceOf(ProjectNotFoundError);
    });
});
