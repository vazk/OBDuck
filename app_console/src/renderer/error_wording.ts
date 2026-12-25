// What the operator reads when an IPC call fails.
//
// Every code the contract declares has words here; the `Record` makes a new code without words
// a compile error. The main process's own message is kept beside the words, never replaced by
// them: it names the rule that failed, and dropping it would swallow the one detail that says
// what to do. Detail objects (a device refusal, another protocol major, a Hub command)
// are spelled out too.
//
// Nothing here touches the DOM, so it is tested without a window.

import type { IpcError, IpcErrorCode, IpcErrorDetail } from "../ipc/console_ipc";

export interface OperatorMessage {
    code: IpcErrorCode;
    /** One short line: what happened, in words. */
    title: string;
    /** What it means, and what the operator can do. */
    advice: string;
    /** The main process's own message, as sent. */
    message: string;
    /** The detail object, in words, when the error carried one. */
    detail: string | null;
}

interface Wording {
    title: string;
    advice: string;
}

/** Every contract code, in words. */
export const IPC_ERROR_WORDING: Readonly<Record<IpcErrorCode, Wording>> = {
    INVALID_REQUEST: {
        title: "The Console sent a request the main process could not read",
        advice: "This is a fault in the Console itself, not in the device or the project. Report it with the text below."
    },
    NO_PROJECT_OPEN: {
        title: "No project is open",
        advice: "Create or open a project first."
    },
    PROJECT_EXISTS: {
        title: "That folder already holds a project",
        advice: "Open it instead, or choose an empty folder for the new project."
    },
    PROJECT_NOT_FOUND: {
        title: "No project was found in that folder",
        advice: "Choose the folder that holds project.json, or create a new project."
    },
    PROJECT_LOCKED: {
        title: "Another Console or provision_cli has this project open",
        advice: "One Console at a time. Close the project there first. The message below names the process and host holding it, and the lock file to remove if that process is gone."
    },
    PROJECT_INVALID: {
        title: "This Console cannot read the project",
        advice: "The project file or one of its keys is not in a form this Console reads. The file was not changed."
    },
    INSIDE_REPOSITORY: {
        title: "Project folders may not be inside a git work tree",
        advice: "Keys must never be committed. Choose a folder outside any repository."
    },
    NEEDS_MIGRATION: {
        title: "This project's keys are still in the bench tool's file",
        advice: "Move them into the OS-protected store to open the project here."
    },
    SECRET_STORE_UNAVAILABLE: {
        title: "The operating system is not protecting keys",
        advice: "Nothing that creates, opens or uses project keys can proceed until the OS key store works (for example, a keyring on Linux)."
    },
    RECORD_CONFLICT: {
        title: "The project refused the change",
        advice: "The project was left as it was on disk."
    },
    UNKNOWN_DEVICE_HANDLE: {
        title: "That device is from an earlier scan",
        advice: "Device names last only until the next scan. Scan again and choose the device from the new list."
    },
    DEVICE_BUSY: {
        title: "Another operation is using this device",
        advice: "Wait for the provisioning or the Hub command to finish, or stop the live view that holds it. " +
            "Hub commands share a live view's connection, so only provisioning keeps them out."
    },
    NOT_PRODUCT_PORT: {
        title: "That interface is the Hub's SLCAN port, not its Console port",
        advice: "Scan again; the Console finds the product interface by asking each one for Hello."
    },
    LINK_LOST: {
        title: "The device stopped answering",
        advice: "It went away or stayed silent. Check the cable and power, then scan again."
    },
    VERSION_MISMATCH: {
        title: "The device speaks another product-protocol major",
        advice: "This Console refuses it. Update the device firmware or the Console so both speak the same major."
    },
    WRONG_DEVICE_KIND: {
        title: "The device is not the kind this step needs",
        advice: "Attach the right unit, or choose the step for this kind of device."
    },
    DEVICE_IDENTITY: {
        title: "The device holds an identity this project cannot provision over",
        advice: "It belongs to another project or to another record. To recover it, erase its provisioning partitions (prov_a, prov_b, prov_stage) with esptool, never all of flash: NVS holds the radio epoch."
    },
    DEVICE_REFUSED: {
        title: "The device refused",
        advice: "The device answered, and the answer is no. Its active configuration was left as it was."
    },
    BUNDLE_INVALID: {
        title: "The Console refused to build this device's bundle",
        advice: "The device would have refused it at commit. Nothing was sent."
    },
    NOT_IN_PROJECT: {
        title: "That device is not provisioned in the open project",
        advice: "There is nothing to show until it is. Provision it first."
    },
    HUB_STATE_CHANGED: {
        title: "The Hub refused the command as out of date",
        advice: "It named another Hub boot or another project revision, so nothing was applied. " +
            "The Console read the Hub's status again; the message says which it was."
    },
    NEEDS_STORAGE: {
        title: "This Hub has no log storage yet",
        advice: "The Hub logs only once it has storage, which this Hub build does not have. Nothing was started, stopped or marked. In MVP the Console records the log: use Record in the live view (D-095)."
    },
    REQUEST_ID_CONFLICT: {
        title: "The Hub holds a different command under this request ID",
        advice: "It did not run this one, and the Console does not take it for success. " +
            "Request IDs are random, so this is a rare collision or another Console's command. Read the status before sending again."
    },
    COMMAND_UNANSWERED: {
        title: "The Hub did not answer the command",
        advice: "The same bytes went out more than once without an answer, so it may or may not have run. " +
            "Every command sets a state, so sending it again is safe; read the status to see what the Hub holds."
    },
    NO_LIVE_VIEW: {
        title: "There is no live view to record",
        advice: "A recording is of a running live view of the Hub or a Bridge. Start the live view, wait until it is live, then record."
    },
    RECORDING_ACTIVE: {
        title: "A recording is running",
        advice: "One recording at a time per project. Stop it first; a running recording is exported once it is stopped."
    },
    RECORDING_NOT_FOUND: {
        title: "That recording is not there",
        advice: "It has stopped already, or its file is gone from the project's recordings folder. Refresh the list."
    },
    RECORDING_INVALID: {
        title: "The Console cannot read that recording",
        advice: "Its header is missing or not this format, or its dictionary text does not match the hash it names, so nothing in it is decoded. The file was not changed."
    },
    RECORDING_STORAGE: {
        title: "The recording's file could not be written or read",
        advice: "Check the disk has room and the project folder is writable. A recording stopped by a storage error keeps what was flushed before it."
    },
    INTERNAL: {
        title: "Something failed inside the Console",
        advice: "Report it with the text below."
    }
};

export const describe_error_detail = (detail: IpcErrorDetail | null): string | null => {
    if (detail === null) {
        return null;
    }
    if (detail.kind === "device_refused") {
        const human = detail.human_detail === "" ? "" : `: ${detail.human_detail}`;
        return `Refused at ${detail.stage}, status ${String(detail.status)}, detail ${String(detail.detail_code)}${human}`;
    }
    if (detail.kind === "hub_command") {
        const human = detail.human_detail === "" ? "" : `: ${detail.human_detail}`;
        return `Request ${detail.request_id.toString(16).padStart(8, "0")} answered ${detail.status_name} ` +
            `(${String(detail.status)}), detail ${detail.detail_name} (${String(detail.detail_code)})${human}`;
    }
    return `The device speaks protocol ${String(detail.device_major)}.${String(detail.device_minor)}`;
};

/** A code the contract does not declare still reaches the operator, as itself. */
const wording_of = (code: string): Wording =>
    (IPC_ERROR_WORDING as Readonly<Record<string, Wording | undefined>>)[code] ?? {
        title: `The main process answered ${code}`,
        advice: "This Console does not know that answer. Report it with the text below."
    };

export const describe_ipc_error = (error: IpcError): OperatorMessage => {
    const wording = wording_of(error.code);
    return {
        code: error.code,
        title: wording.title,
        advice: wording.advice,
        message: error.message,
        detail: describe_error_detail(error.detail)
    };
};

/** An IPC call that rejected instead of answering: the bridge itself failed. */
export const rejected_call_error = (method: string, reason: unknown): IpcError => ({
    code: "INTERNAL",
    message: `the ${method} call did not complete: ${reason instanceof Error ? reason.message : String(reason)}`,
    detail: null
});
