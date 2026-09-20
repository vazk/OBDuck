import { defineConfig } from "vitest/config";

// Unit tests cover the parts of the Console that do not need an Electron runtime.
// Anything that needs real Electron (`safeStorage`) or real hardware enumeration is
// exercised by `npm run verify:host` instead, which runs inside Electron.
export default defineConfig({
    test: {
        environment: "node",
        include: ["src/**/*.test.ts"],
        reporters: ["default"]
    }
});
