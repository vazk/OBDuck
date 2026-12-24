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
import { createHash } from "node:crypto";
import type { ChildProcess } from "node:child_process";
import { existsSync } from "node:fs";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { promisify } from "node:util";

import { build } from "esbuild";
import type { Plugin } from "esbuild";
import { afterAll, beforeAll, describe, expect, it } from "vitest";

const exec_file = promisify(execFile);

const REPO_ROOT = resolve(__dirname, "../../..");
const CONSOLE_ROOT = resolve(__dirname, "../..");
const CLI_SOURCE = join(CONSOLE_ROOT, "src", "provisioning", "provision_cli.ts");
const LOST_REPLY_LINK_SOURCE = join(CONSOLE_ROOT, "src", "provisioning", "lost_commit_reply_link.ts");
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

    /** SIGUSR1 switches the simulated Hub off, SIGUSR2 on again (provision_device_sim.cpp). */
    send(signal: NodeJS.Signals): void {
        this.#process.kill(signal);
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
let lost_reply_cli_path = "";

// The same tool with `./serial_link` resolved to lost_commit_reply_link.ts, for provision_cli.ts
// alone. An entry of its own that imports `run_cli` would not do: bundled, provision_cli.ts's
// `require.main === module` guard is true too, and the tool would run twice.
const losing_commit_reply = (substituted: string[]): Plugin => ({
    name: "losing-commit-reply",
    setup: (builder) => {
        // No `u` flag: esbuild compiles this as a Go regular expression, which refuses it.
        builder.onResolve({ filter: /^\.\/serial_link$/ }, (args) => {
            if (args.importer !== CLI_SOURCE) {
                return undefined;
            }
            substituted.push(args.importer);
            return { path: LOST_REPLY_LINK_SOURCE };
        });
    }
});

const bundle_cli = async (outfile: string, plugins: Plugin[]): Promise<void> => {
    await build({
        entryPoints: [CLI_SOURCE],
        bundle: true,
        platform: "node",
        format: "cjs",
        external: ["serialport"],
        outfile,
        logLevel: "error",
        plugins
    });
};

const run_cli = (args: readonly string[], tool: string = cli_path): Promise<Finished> => {
    return new Promise((done, fail) => {
        const child = spawn(process.execPath, [tool, ...args], {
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
    await bundle_cli(cli_path, []);
    lost_reply_cli_path = join(work_directory, "provision_cli_lost_reply.cjs");
    const substituted: string[] = [];
    await bundle_cli(lost_reply_cli_path, [losing_commit_reply(substituted)]);
    // Without the substitution the lost-reply test would quietly go back to racing.
    expect(substituted).toEqual([CLI_SOURCE]);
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
            // Added at 2; recording its MAC, which the Hub's roster carries, moved it to 3 (D-086 (6)).
            expect(done.output).toContain("confirmed: the device reports revision 3");
            expect(done.output).toContain("provisioned gauge-1: revision 3");
            // The device really restarted into it.
            await gauge.wait_for(/^RESTART revision 3/u);

            const after = await run_cli(["status", "--port", gauge_port]);
            expect(after.code, after.output).toBe(0);
            expect(after.output).toContain("state=provisioned");
            expect(after.output).toContain("revision=3");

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
            expect(done.output).toContain("provisioned hub: revision 3");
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
            expect(done.output).toContain("provisioned gauge-1: revision 3");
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
            await device.wait_for(/^RESTART revision 3/u);
        } finally {
            await device.stop();
        }
    });

    it("confirms by Hello when the restart outruns the commit's reply", { timeout: 60000 }, async () => {
        const project = await fresh_project("lost-reply");
        const port = join(work_directory, "lost-reply-port");
        // The device restarts the moment the reply is queued, and the tool never sees the reply
        // (lost_commit_reply_link.ts). With --settle-ms 0 alone, a tool that read the reply in
        // the microseconds before the restart confirmed the ordinary way, after "commit accepted".
        const device = new Simulator(port, ["--settle-ms", "0"]);
        await device.wait_for(/^READY /u);
        try {
            const done = await run_cli(provision_args(project, "gauge", "gauge-1", port), lost_reply_cli_path);
            expect(done.code, done.output).toBe(0);
            expect(done.output).not.toContain("commit accepted");
            expect(done.output).toContain("link lost (");
            expect(done.output).toContain("commit confirmed by the reconnecting Hello");
            expect(done.output).toContain("provisioned gauge-1: revision 3");
            // The device really restarted, so the confirming Hello came from its next boot.
            await device.wait_for(/^RESTART revision 3/u);
            await device.wait_for(/^BOOT 2/u);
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

// MVP step 4b: the receive-only Bridge. The simulator, provisioned as a Bridge, hears a
// simulated Hub in the same process over link_loopback - rt_publisher under the Bridge's own
// provisioned key and dictionary - through the real radio_session and bridge_rx, and serves the
// result through the real dispatcher. `watch` is the real tool reading it over the pty.
describe("provision_cli against a simulated Bridge over a pseudo-terminal", () => {
    // Hold the last group (polled_obd) for 2.5 s of every 4 s: its strictest member's
    // max_age_ms is 1500, so every period shows it stale while the others keep updating.
    const BRIDGE_ARGS = ["--role", "bridge", "--hold-group", "2", "--hold-period-ms", "4000", "--hold-ms", "2500"];

    it("provisions a Bridge at the project's revision, then watches the Hub's values, ages and stale groups", { timeout: 90000 }, async () => {
        const project = await fresh_project("bridge");
        const port = join(work_directory, "bridge-port");
        const bridge = new Simulator(port, BRIDGE_ARGS);
        await bridge.wait_for(/^READY /u);
        try {
            const done = await run_cli(provision_args(project, "bridge", "bridge-1", port));
            expect(done.code, done.output).toBe(0);
            // D-069: not in the Hub's roster, so adding it bumps nothing.
            expect(done.output).toContain("provisioned bridge-1: revision 1");
            expect(done.output).toContain("kind=bridge");
            await bridge.wait_for(/^RESTART revision 1/u);
            await bridge.wait_for(/^AIR hub publishing/u);

            const document = JSON.parse(await readFile(join(project, "project.json"), "utf8")) as {
                project_revision: number;
                devices: { role: string; pair_root_ref: string | null }[];
            };
            expect(document.project_revision).toBe(1);
            expect(document.devices.find((device) => device.role === "bridge")?.pair_root_ref).toBeNull();

            const watched = await run_cli(["watch", "--port", port, "--dictionary", DICTIONARY, "--hz", "10", "--seconds", "6", "--request-timeout-ms", FAST_REQUEST_TIMEOUT_MS]);
            expect(watched.code, watched.output).toBe(0);
            const identity = createHash("sha256").update(await readFile(DICTIONARY)).digest("hex");
            expect(watched.output).toContain(`dictionary obduck_mvp ${identity}`);
            expect(watched.output).toContain("status: streaming=yes configuration_fault=no");
            expect(watched.output).toMatch(/passive_engine age \d+ ms: engine_rpm \d+\.\d\d rpm/u);
            // The held group is stale while the others keep updating, in the same event.
            expect(watched.output).toMatch(/passive_engine age \d+ ms: engine_rpm \d+\.\d\d rpm[^\n]*polled_obd STALE \(age \d+ ms\): coolant_c --/u);
            // A stale value is never printed.
            expect(watched.output).not.toMatch(/polled_obd STALE[^|\n]*map_kpa \d/u);

            for (const form of await secret_forms(project)) {
                expect(watched.output).not.toContain(form);
            }

            // The Hub is switched off: within 500 ms there is no data at all.
            bridge.send("SIGUSR1");
            await new Promise((done) => setTimeout(done, 700));
            const dark = await run_cli(["watch", "--port", port, "--dictionary", DICTIONARY, "--hz", "10", "--seconds", "2", "--request-timeout-ms", FAST_REQUEST_TIMEOUT_MS]);
            expect(dark.code, dark.output).toBe(0);
            expect(dark.output).toContain("status: streaming=no");
            const lines = dark.output.split("\n").filter((line) => line.startsWith("hub t="));
            expect(lines.length).toBeGreaterThan(5);
            for (const line of lines) {
                expect(line).toContain("passive_engine STALE");
                expect(line).toContain("passive_vehicle STALE");
                expect(line).toContain("polled_obd STALE");
                // Heard before the Hub went off: stale with the Hub's last age, not unknown.
                expect(line).not.toContain("never heard");
                expect(line).not.toMatch(/ [0-9]+\.[0-9]{2} /u);
            }
        } finally {
            await bridge.stop();
        }
    });

    it("refuses to watch under a dictionary the Bridge does not hold", { timeout: 60000 }, async () => {
        const project = await fresh_project("bridge-mismatch");
        const port = join(work_directory, "bridge-mismatch-port");
        const bridge = new Simulator(port, BRIDGE_ARGS);
        await bridge.wait_for(/^READY /u);
        try {
            const done = await run_cli(provision_args(project, "bridge", "bridge-1", port));
            expect(done.code, done.output).toBe(0);
            await bridge.wait_for(/^AIR hub publishing/u);

            const other = join(work_directory, "other-dictionary.txt");
            const text = (await readFile(DICTIONARY, "latin1")).replace("slot.000.max_age_ms=200", "slot.000.max_age_ms=250");
            await writeFile(other, text, "latin1");
            const refused = await run_cli(["watch", "--port", port, "--dictionary", other, "--seconds", "1", "--request-timeout-ms", FAST_REQUEST_TIMEOUT_MS]);
            expect(refused.code, refused.output).toBe(7);
            expect(refused.output).toContain("the device holds a different dictionary");
            expect(refused.output).not.toMatch(/hub t=/u);
        } finally {
            await bridge.stop();
        }
    });

    it("says an unprovisioned Bridge has nothing to watch", { timeout: 60000 }, async () => {
        const port = join(work_directory, "bridge-factory-port");
        const bridge = new Simulator(port, ["--role", "bridge"]);
        await bridge.wait_for(/^READY /u);
        try {
            const watched = await run_cli(["watch", "--port", port, "--dictionary", DICTIONARY, "--seconds", "1", "--request-timeout-ms", FAST_REQUEST_TIMEOUT_MS]);
            expect(watched.code, watched.output).toBe(6);
            expect(watched.output).toContain("state=factory");
            expect(watched.output).toContain("not provisioned");
        } finally {
            await bridge.stop();
        }
    });
});
