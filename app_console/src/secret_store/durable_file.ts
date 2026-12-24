// One durable file write: a uniquely named temporary file, fsynced, renamed into place, and the
// directory fsynced so the rename itself survives a power cut. `SecretStore` does the same for
// its own file; the project files and the headless key file use this.

import { randomUUID } from "node:crypto";
import { chmod, open, rename, unlink } from "node:fs/promises";
import { dirname } from "node:path";

// A failure at any step before the rename unlinks the temporary file: it may hold key material,
// and nothing would ever read or remove it.
export const write_file_durably = async (path: string, text: string, mode: number): Promise<void> => {
    const temp_path = `${path}.${randomUUID()}.tmp`;
    try {
        const handle = await open(temp_path, "w", mode);
        try {
            await handle.writeFile(text, "utf8");
            await handle.sync();
        } finally {
            await handle.close();
        }
        // `open`'s mode is filtered by the umask; the mode asked for is the mode meant.
        await chmod(temp_path, mode);
        await rename(temp_path, path);
    } catch (error: unknown) {
        await unlink(temp_path).catch(() => undefined);
        throw error;
    }
    await sync_directory(dirname(path));
};

const sync_directory = async (directory: string): Promise<void> => {
    let handle;
    try {
        handle = await open(directory, "r");
    } catch (error: unknown) {
        // Windows cannot open a directory this way and does not need the step.
        if (process.platform === "win32") {
            return;
        }
        throw error;
    }
    try {
        await handle.sync();
    } finally {
        await handle.close();
    }
};
