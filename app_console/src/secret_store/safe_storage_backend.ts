// The shipped `EncryptionBackend`: Electron's `safeStorage`.
//
// Why `safeStorage` rather than `keytar` — the choice is recorded in `../../README.md`
// § Recorded decisions. In short: `safeStorage` ships with Electron, adds no native module to
// rebuild against each Electron ABI, and `keytar` was archived by its maintainers in 2023.
//
// What it actually is: an encrypt/decrypt oracle keyed by an OS-protected key, not a
// per-item credential vault. On macOS the key lives in the login Keychain and the ciphertext
// lives wherever the application puts it — here, `SecretStore`'s file. Anything running as
// the signed-in user with access to the Console's Keychain entry can decrypt. That matches
// MVP's stated trust model, where `docs/17-mvp-usb-protocol.md` already treats an MVP device
// as a development unit whose flash is not extraction-resistant.
//
// This file must only be imported from Electron main-process code; `require("electron")`
// resolves to a stub elsewhere.

import { safeStorage } from "electron";
import type { EncryptionBackend } from "./secret_store";

/** Linux backends `safeStorage` may select. `basic_text` is NOT OS protection. */
const UNPROTECTED_LINUX_BACKENDS = new Set(["basic_text"]);

const selected_backend_name = (): string => {
    // `getSelectedStorageBackend` is documented as Linux-only; do not call it elsewhere.
    if (process.platform !== "linux") {
        return process.platform;
    }

    try {
        return safeStorage.getSelectedStorageBackend();
    } catch {
        return "unknown";
    }
};

/**
 * True only when the OS is genuinely protecting the key.
 *
 * On Linux with no keyring, `safeStorage` silently falls back to a hardcoded password
 * (`basic_text`) and still reports encryption as available. That is obfuscation, not
 * protection, so it is rejected here rather than quietly accepted.
 */
const is_os_protected = (): boolean => {
    if (!safeStorage.isEncryptionAvailable()) {
        return false;
    }

    return !UNPROTECTED_LINUX_BACKENDS.has(selected_backend_name());
};

export const create_safe_storage_backend = (): EncryptionBackend => {
    return {
        is_available: () => is_os_protected(),
        describe: () => `electron-safeStorage(${selected_backend_name()})`,
        encrypt_string: (plain_text: string) => safeStorage.encryptString(plain_text),
        decrypt_string: (cipher_text: Buffer) => safeStorage.decryptString(cipher_text)
    };
};
