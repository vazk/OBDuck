// The editor depends on this narrow capability boundary rather than on Electron, USB, or a
// particular persistence backend. Compile and device operations are deliberately named here
// before they are implemented so the editor does not need to be reshaped when those layers land.

import type { DisplayDocument } from "../domain/model";
import type { DisplayBundleIr } from "../compiler/ir";
import type {
    DisplayValidationIssue,
    DisplayValidationOptions,
    DisplayValidationResult
} from "../domain/validation";

export interface DisplayDocumentSummary {
    id: string;
    name: string;
    display_profile_id: string;
    revision: number;
}

export interface SavedDisplayDocument {
    document: DisplayDocument;
    revision: number;
}

export interface SaveDisplayDocumentRequest {
    document: DisplayDocument;

    // Omit only when creating a document. Replacements must name the revision they replace,
    // preventing an editor with an older draft from silently overwriting a newer one.
    expected_revision?: number | undefined;
}

export interface CompileDisplayDocumentRequest {
    document_id: string;
    revision: number;
    signal_dictionary_id: string;
}

export interface InstallDisplayCompilationRequest {
    display_device_id: string;
    compilation_id: string;
}

export interface ActivateDisplayCompilationRequest {
    display_device_id: string;
    compilation_id: string;
}

export interface GetDisplayStatusRequest {
    display_device_id: string;
}

export interface DisplayCompilation {
    // Service-local identity for editor/mock workflows. This is not a content hash, object ID,
    // bundle ID, or value that may be sent on the wire.
    id: string;
    document_id: string;
    document_revision: number;
    signal_dictionary_id: string;
    ir: DisplayBundleIr;
    issues: readonly DisplayValidationIssue[];
}

export interface DisplayDeviceStatus {
    display_device_id: string;
    installed_compilation_id: string | null;
    active_compilation_id: string | null;
}

export interface DisplayDocumentNotFoundError {
    kind: "document_not_found";
    document_id: string;
}

export interface DisplayDocumentIdInvalidError {
    kind: "document_id_invalid";
    document_id: string;
    reason: string;
}

export interface DisplayDocumentRevisionConflictError {
    kind: "document_revision_conflict";
    document_id: string;
    expected_revision: number | undefined;
    actual_revision: number | undefined;
}

export interface DisplayCompilationFailedError {
    kind: "compilation_failed";
    document_id: string;
    issues: readonly DisplayValidationIssue[];
}

export interface DisplaySignalDictionaryMismatchError {
    kind: "signal_dictionary_mismatch";
    requested_signal_dictionary_id: string;
    available_signal_dictionary_id: string;
}

export interface DisplayCompilationNotFoundError {
    kind: "compilation_not_found";
    compilation_id: string;
}

export interface DisplayCompilationNotInstalledError {
    kind: "compilation_not_installed";
    display_device_id: string;
    compilation_id: string;
    installed_compilation_id: string | null;
}

export type DisplayServiceError =
    | DisplayDocumentNotFoundError
    | DisplayDocumentIdInvalidError
    | DisplayDocumentRevisionConflictError
    | DisplayCompilationFailedError
    | DisplaySignalDictionaryMismatchError
    | DisplayCompilationNotFoundError
    | DisplayCompilationNotInstalledError;

export type DisplayServiceResult<Value, Error extends DisplayServiceError = DisplayServiceError> =
    | { ok: true; value: Value }
    | { ok: false; error: Error };

export interface DisplayService {
    list_documents(): Promise<DisplayServiceResult<readonly DisplayDocumentSummary[], never>>;
    load_document(
        document_id: string
    ): Promise<DisplayServiceResult<SavedDisplayDocument, DisplayDocumentNotFoundError>>;
    save_document(
        request: SaveDisplayDocumentRequest
    ): Promise<
        DisplayServiceResult<
            SavedDisplayDocument,
            DisplayDocumentIdInvalidError | DisplayDocumentRevisionConflictError
        >
    >;
    validate_document(
        document: DisplayDocument,
        options?: DisplayValidationOptions
    ): Promise<DisplayServiceResult<DisplayValidationResult, never>>;

    compile_document(
        request: CompileDisplayDocumentRequest
    ): Promise<
        DisplayServiceResult<
            DisplayCompilation,
            DisplayDocumentNotFoundError
                | DisplayDocumentRevisionConflictError
                | DisplayCompilationFailedError
                | DisplaySignalDictionaryMismatchError
        >
    >;
    install_compilation(
        request: InstallDisplayCompilationRequest
    ): Promise<DisplayServiceResult<DisplayDeviceStatus, DisplayCompilationNotFoundError>>;
    activate_compilation(
        request: ActivateDisplayCompilationRequest
    ): Promise<
        DisplayServiceResult<
            DisplayDeviceStatus,
            DisplayCompilationNotFoundError | DisplayCompilationNotInstalledError
        >
    >;
    get_display_status(
        request: GetDisplayStatusRequest
    ): Promise<DisplayServiceResult<DisplayDeviceStatus, never>>;
}
