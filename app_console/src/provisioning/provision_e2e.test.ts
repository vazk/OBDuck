// The real command-line tool against the real firmware, with no board.
//
// The other end of this test is `provision_device_sim`, a host executable running the
// firmware's actual ProductSession, Dispatcher, FlashStagingStore, UsbBundleActivator and
// ConfigStore, behind a pseudo-terminal. The tool is the real `provision_cli` process,
// opening the pty with node-serialport as it would a USB port. So every byte here crosses
// the real tool, the real framing, the real serial library and the real firmware logic.
//
// What it cannot prove: real USB, real flash, or anything about a board. rollout/HANDOVER.md
// is the record of those. This is what "no Console has been connected to a Hub" is replaced
// with until there is a board: a Console connected to everything but the silicon.

import { execFile, spawn } from "node:child_process";
import type { ChildProcess } from "node:child_process";
import { existsSync } from "node:fs";
import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { promisify } from "node:util";

import { build } from "esbuild";
import { afterAll, beforeAll, describe, expect, it } from "vitest";

const exec_file = promisify(execFile);

const REPO_ROOT = resolve(__dirname, "../../..");
const CONSOLE_ROOT = resolve(__dirname, "../..");
const HOST_BUILD = join(REPO_ROOT, "build", "host");
const SIM_BINARY = join(HOST_BUILD, "components", "provisioning", "provision_device_sim");
const DICTIONARY = join(REPO_ROOT, "schema", "generated", "sigdict_canonical_v1.txt");

const SIM_START_TIMEOUT_MS = 20000;
const CLI_TIMEOUT_MS = 45000;
// A commit on the simulator is instant, so a lost reply can be learned about quickly.
const FAST_REQUEST_TIMEOUT_MS = "1500";

interface Finished {
    code: number | null;
    output: string;
}

class Simulator {
    readonly #process: ChildProcess;
    readonly lines: string[] = [];
    #exited = false;

    constructor(link: string, args: readonly string[]) {
        this.#process = spawn(SIM_BINARY, ["--link", link, ...args], { stdio: ["ignore", "pipe", "pipe"] });
        let buffered = "";
        this.#process.stdout?.on("data", (chunk: Buffer) => {
            buffered += chunk.toString();
            const parts = buffered.split("\n");
            buffered = parts.pop() ?? "";
            this.lines.push(...parts);
        });
        this.#process.on("exit", () => {
            this.#exited = true;
        });
    }

    async wait_for(pattern: RegExp, timeout_ms = SIM_START_TIMEOUT_MS): Promise<void> {
        const deadline = Date.now() + timeout_ms;
        while (Date.now() < deadline) {
            if (this.lines.some((line) => pattern.test(line))) {
                return;
            }
            if (this.#exited) {
                throw new Error(`the simulator exited early: ${this.lines.join(" | ")}`);
            }
            await new Promise((done) => setTimeout(done, 25));
        }
        throw new Error(`timed out waiting for ${String(pattern)}: ${this.lines.join(" | ")}`);
    }

    async stop(): Promise<void> {
        if (!this.#exited) {
            this.#process.kill("SIGTERM");
            await new Promise((done) => setTimeout(done, 100));
            if (!this.#exited) {
                this.#process.kill("SIGKILL");
            }
        }
    }
}

let work_directory = "";
let cli_path = "";

const run_cli = (args: readonly string[]): Promise<Finished> => {
    return new Promise((done, fail) => {
        const child = spawn(process.execPath, [cli_path, ...args], {
            env: { ...process.env, NODE_PATH: join(CONSOLE_ROOT, "node_modules") },
            stdio: ["ignore", "pipe", "pipe"]
        });
        let output = "";
        child.stdout?.on("data", (chunk: Buffer) => {
            output += chunk.toString();
        });
        child.stderr?.on("data", (chunk: Buffer) => {
            output += chunk.toString();
        });
        const timer = setTimeout(() => {
            child.kill("SIGKILL");
            fail(new Error(`the tool did not finish: ${output}`));
        }, CLI_TIMEOUT_MS);
        child.on("exit", (code) => {
            clearTimeout(timer);
            done({ code, output });
        });
    });
};

beforeAll(async () => {
    work_directory = await mkdtemp(join(tmpdir(), "obduck-e2e-"));
    cli_path = join(work_directory, "provision_cli.cjs");
    await build({
        entryPoints: [join(CONSOLE_ROOT, "src", "provisioning", "provision_cli.ts")],
        bundle: true,
        platform: "node",
        format: "cjs",
        external: ["serialport"],
        outfile: cli_path,
        logLevel: "error"
    });
    if (!existsSync(SIM_BINARY)) {
        // Normally `make host-test` has built it. Not there means this checkout has not, and
        // a Console-only CI job should still run this test rather than skip it silently.
        await exec_file("cmake", ["-S", join(REPO_ROOT, "lib_firmware"), "-B", HOST_BUILD, "-DCMAKE_BUILD_TYPE=Debug"]);
        await exec_file("cmake", ["--build", HOST_BUILD, "--parallel", "--target", "provision_device_sim"]);
    }
}, 300000);

afterAll(async () => {
    await rm(work_directory, { recursive: true, force: true });
});

const fresh_project = async (name: string): Promise<string> => {
    const project = join(work_directory, name);
    const created = await run_cli(["init", "--project", project, "--channel", "6"]);
    expect(created.code, created.output).toBe(0);
    return project;
};

// Every secret the project holds, in the forms a careless log line might print it.
const secret_forms = async (project: string): Promise<string[]> => {
    const secrets = JSON.parse(await readFile(join(project, "project.secrets.json"), "utf8")) as {
        keys: Record<string, string>;
    };
    const forms: string[] = [];
    for (const value of Object.values(secrets.keys)) {
        forms.push(value, Buffer.from(value, "base64").toString("hex"));
    }
    expect(forms.length).toBeGreaterThan(0);
    return forms;
};

const provision_args = (project: string, role: string, name: string, port: string): string[] =>
    ["provision", "--project", project, "--role", role, "--name", name, "--port", port, "--dictionary", DICTIONARY, "--request-timeout-ms", FAST_REQUEST_TIMEOUT_MS];

describe("provision_cli against the firmware over a pseudo-terminal", () => {
    it("provisions a Gauge and then a Hub, and the reconnecting Hello confirms each", { timeout: 90000 }, async () => {
        const project = await fresh_project("two-devices");
        const gauge_port = join(work_directory, "gauge-port");
        const gauge = new Simulator(gauge_port, ["--role", "gauge"]);
        await gauge.wait_for(/^READY /u);
        try {
            const before = await run_cli(["status", "--port", gauge_port]);
            expect(before.code, before.output).toBe(0);
            expect(before.output).toContain("state=factory");

            const done = await run_cli(provision_args(project, "gauge", "gauge-1", gauge_port));
            expect(done.code, done.output).toBe(0);
            expect(done.output).toContain("confirmed: the device reports revision 2");
            expect(done.output).toContain("provisioned gauge-1: revision 2");
            // The device really restarted into it.
            await gauge.wait_for(/^RESTART revision 2/u);

            const after = await run_cli(["status", "--port", gauge_port]);
            expect(after.code, after.output).toBe(0);
            expect(after.output).toContain("state=provisioned");
            expect(after.output).toContain("revision=2");

            for (const form of await secret_forms(project)) {
                expect(done.output).not.toContain(form);
                expect(after.output).not.toContain(form);
            }
            const public_text = await readFile(join(project, "project.json"), "utf8");
            for (const form of await secret_forms(project)) {
                expect(public_text).not.toContain(form);
            }
        } finally {
            await gauge.stop();
        }

        const hub_port = join(work_directory, "hub-port");
        const hub = new Simulator(hub_port, ["--role", "hub"]);
        await hub.wait_for(/^READY /u);
        try {
            const done = await run_cli(provision_args(project, "hub", "hub", hub_port));
            expect(done.code, done.output).toBe(0);
            expect(done.output).toContain("provisioned hub: revision 2");
            const document = JSON.parse(await readFile(join(project, "project.json"), "utf8")) as {
                hub_device_id_hex: string;
            };
            const status = await run_cli(["status", "--port", hub_port]);
            expect(status.output).toContain(`device=${document.hub_device_id_hex}`);
            expect(status.output).toContain("kind=hub");
        } finally {
            await hub.stop();
        }
    });

    it("resumes from the device's offset after the cable is pulled mid-transfer", { timeout: 60000 }, async () => {
        const project = await fresh_project("cable-bump");
        const port = join(work_directory, "cable-port");
        const device = new Simulator(port, ["--cut-at-offset", "1024", "--cut", "disconnect"]);
        await device.wait_for(/^READY /u);
        try {
            const done = await run_cli(provision_args(project, "gauge", "gauge-1", port));
            expect(done.code, done.output).toBe(0);
            expect(done.output).toContain("link lost");
            expect(done.output).toContain("resuming at offset 1024");
            expect(done.output).toContain("provisioned gauge-1: revision 2");
            await device.wait_for(/^CUT disconnect/u);
        } finally {
            await device.stop();
        }
    });

    it("resumes from flash after a power cut mid-transfer", { timeout: 60000 }, async () => {
        const project = await fresh_project("power-cut");
        const port = join(work_directory, "power-port");
        const device = new Simulator(port, ["--cut-at-offset", "1024", "--cut", "reboot"]);
        await device.wait_for(/^READY /u);
        try {
            const done = await run_cli(provision_args(project, "gauge", "gauge-1", port));
            expect(done.code, done.output).toBe(0);
            // Persistence is the whole point: a reboot wiped RAM, and the offset survived.
            expect(done.output).toContain("resuming at offset 1024");
            await device.wait_for(/^CUT reboot/u);
            await device.wait_for(/^BOOT 2/u);
            await device.wait_for(/^RESTART revision 2/u);
        } finally {
            await device.stop();
        }
    });

    it("confirms by Hello when the restart outruns the commit's reply", { timeout: 60000 }, async () => {
        const project = await fresh_project("lost-reply");
        const port = join(work_directory, "lost-reply-port");
        const device = new Simulator(port, ["--settle-ms", "0"]);
        await device.wait_for(/^READY /u);
        try {
            const done = await run_cli(provision_args(project, "gauge", "gauge-1", port));
            expect(done.code, done.output).toBe(0);
            expect(done.output).toContain("commit confirmed by the reconnecting Hello");
        } finally {
            await device.stop();
        }
    });

    it("a second run resumes the transaction the first run left pending on the device", { timeout: 60000 }, async () => {
        const project = await fresh_project("two-runs");
        const port = join(work_directory, "two-runs-port");
        const device = new Simulator(port, ["--cut-at-offset", "1024", "--cut", "reboot"]);
        await device.wait_for(/^READY /u);
        try {
            const first = spawn(process.execPath, [cli_path, ...provision_args(project, "gauge", "gauge-1", port)], {
                env: { ...process.env, NODE_PATH: join(CONSOLE_ROOT, "node_modules") },
                stdio: "ignore"
            });
            await device.wait_for(/^CUT reboot/u);
            first.kill("SIGKILL");
            await new Promise((done) => setTimeout(done, 300));

            const second = await run_cli(provision_args(project, "gauge", "gauge-1", port));
            expect(second.code, second.output).toBe(0);
            expect(second.output).toContain("resuming at offset");
        } finally {
            await device.stop();
        }
    });
});
