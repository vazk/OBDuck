// The IPC surface between the Electron main process and the renderer.
//
// The renderer has no Node access, so every adapter it needs reaches it through one named
// channel declared here. `preload.ts` repeats the channel strings as literals because a
// sandboxed preload script cannot `require` a relative module; it types them as `IpcChannel`
// so a typo is a compile error rather than a silent no-op at runtime.

export const IPC_LIST_USB_DEVICES = "obduck:list-usb-devices";
export const IPC_SECRET_STORE_STATUS = "obduck:secret-store-status";

export type IpcChannel = typeof IPC_LIST_USB_DEVICES | typeof IPC_SECRET_STORE_STATUS;

/** Health of the OS protected-secret store. Carries no secret material, by construction. */
export interface SecretStoreStatus {
    /** Which backend answered, for diagnostics, e.g. `electron-safeStorage(darwin)`. */
    backend: string;
    /** False means the OS is not protecting the key; provisioning must not proceed. */
    is_available: boolean;
    store_file_path: string;
    /** How many references the store holds. References are not secret; values are. */
    reference_count: number;
    error: string | null;
}
