import type { DisplayDocument } from "../domain/model";
import { compile_display_document } from "../compiler/compile";
import type { DisplayBundleIr } from "../compiler/ir";
import { validate_display_document } from "../domain/validation";
import type { DisplayValidationOptions } from "../domain/validation";
import type {
    ActivateDisplayCompilationRequest,
    CompileDisplayDocumentRequest,
    DisplayCompilation,
    DisplayCompilationFailedError,
    DisplayCompilationNotFoundError,
    DisplayCompilationNotInstalledError,
    DisplayDeviceStatus,
    DisplayDocumentIdInvalidError,
    DisplayDocumentNotFoundError,
    DisplayDocumentRevisionConflictError,
    DisplayDocumentSummary,
    DisplayService,
    DisplayServiceResult,
    DisplaySignalDictionaryMismatchError,
    GetDisplayStatusRequest,
    InstallDisplayCompilationRequest,
    SaveDisplayDocumentRequest,
    SavedDisplayDocument
} from "./display_service";

export interface InMemoryDisplayServiceOptions extends DisplayValidationOptions {
    signal_dictionary_id?: string;
}

interface StoredDisplayDocument {
    document: DisplayDocument;
    revision: number;
}

interface StoredDisplayDevice {
    installed_compilation_id: string | null;
    active_compilation_id: string | null;
}

const clone_display_document = (document: DisplayDocument): DisplayDocument => ({
    ...document,
    styles: document.styles.map((style) => ({
        ...style,
        colors: { ...style.colors }
    })),
    views: document.views.map((view) => ({
        ...view,
        widgets: view.widgets.map((widget) => ({
            ...widget,
            signal: { ...widget.signal },
            scale: { ...widget.scale },
            bounds: { ...widget.bounds }
        }))
    }))
});

const clone_saved_document = (stored: StoredDisplayDocument): SavedDisplayDocument => ({
    document: clone_display_document(stored.document),
    revision: stored.revision
});

const clone_ir = (ir: DisplayBundleIr): DisplayBundleIr => ({
    ...ir,
    styles: ir.styles.map((style) => ({ ...style, colors: { ...style.colors } })),
    views: ir.views.map((view) => ({
        ...view,
        widgets: view.widgets.map((widget) => ({
            ...widget,
            signal: { ...widget.signal },
            scale: { ...widget.scale },
            bounds: { ...widget.bounds }
        }))
    })),
    signal_dependencies: ir.signal_dependencies.map((dependency) => ({ ...dependency })),
    summary: { ...ir.summary }
});

const clone_compilation = (compilation: DisplayCompilation): DisplayCompilation => ({
    ...compilation,
    ir: clone_ir(compilation.ir),
    issues: compilation.issues.map((issue) => ({ ...issue }))
});

const compilation_id = (request: CompileDisplayDocumentRequest): string =>
    `mock-compilation:${JSON.stringify([
        request.document_id,
        request.revision,
        request.signal_dictionary_id
    ])}`;

const device_status = (
    display_device_id: string,
    stored: StoredDisplayDevice | undefined
): DisplayDeviceStatus => ({
    display_device_id,
    installed_compilation_id: stored?.installed_compilation_id ?? null,
    active_compilation_id: stored?.active_compilation_id ?? null
});

/**
 * Editor-only service implementation. It retains editable documents, compiles the non-wire IR,
 * and simulates install/activation state. It does not encode a DisplayBundle, open a transport,
 * or claim that a physical device performed an operation.
 */
export class InMemoryDisplayService implements DisplayService {
    readonly #documents = new Map<string, StoredDisplayDocument>();
    readonly #compilations = new Map<string, DisplayCompilation>();
    readonly #devices = new Map<string, StoredDisplayDevice>();
    readonly #validation_options: DisplayValidationOptions;
    readonly #signal_dictionary_id: string;

    constructor(options: InMemoryDisplayServiceOptions = {}) {
        this.#signal_dictionary_id = options.signal_dictionary_id ?? "unidentified";
        this.#validation_options = {
            ...(options.signals === undefined
                ? {}
                : { signals: options.signals.map((signal) => ({ ...signal })) }),
            ...(options.profiles === undefined
                ? {}
                : {
                    profiles: Object.fromEntries(
                        Object.entries(options.profiles).map(([id, profile]) => [
                            id,
                            { ...profile, supported_widget_kinds: [...profile.supported_widget_kinds] }
                        ])
                    )
                })
        };
    }

    async list_documents(): Promise<DisplayServiceResult<readonly DisplayDocumentSummary[], never>> {
        const documents = [...this.#documents.values()]
            .map(({ document, revision }) => ({
                id: document.id,
                name: document.name,
                display_profile_id: document.display_profile_id,
                revision
            }))
            .sort((left, right) => left.id.localeCompare(right.id));

        return { ok: true, value: documents };
    }

    async load_document(
        document_id: string
    ): Promise<DisplayServiceResult<SavedDisplayDocument, DisplayDocumentNotFoundError>> {
        const stored = this.#documents.get(document_id);
        if (stored === undefined) {
            return { ok: false, error: { kind: "document_not_found", document_id } };
        }

        return { ok: true, value: clone_saved_document(stored) };
    }

    async save_document(
        request: SaveDisplayDocumentRequest
    ): Promise<
        DisplayServiceResult<
            SavedDisplayDocument,
            DisplayDocumentIdInvalidError | DisplayDocumentRevisionConflictError
        >
    > {
        const document_id = request.document.id;
        if (document_id.trim().length === 0) {
            return {
                ok: false,
                error: {
                    kind: "document_id_invalid",
                    document_id,
                    reason: "Editable documents need a non-empty ID before they can be persisted."
                }
            };
        }

        const existing = this.#documents.get(document_id);
        if (existing === undefined) {
            if (request.expected_revision !== undefined) {
                return {
                    ok: false,
                    error: {
                        kind: "document_revision_conflict",
                        document_id,
                        expected_revision: request.expected_revision,
                        actual_revision: undefined
                    }
                };
            }

            return this.#store_document(document_id, request.document, 1);
        }

        if (request.expected_revision !== existing.revision) {
            return {
                ok: false,
                error: {
                    kind: "document_revision_conflict",
                    document_id,
                    expected_revision: request.expected_revision,
                    actual_revision: existing.revision
                }
            };
        }

        return this.#store_document(document_id, request.document, existing.revision + 1);
    }

    async validate_document(
        document: DisplayDocument,
        options?: DisplayValidationOptions
    ): Promise<DisplayServiceResult<ReturnType<typeof validate_display_document>, never>> {
        return { ok: true, value: validate_display_document(document, options ?? this.#validation_options) };
    }

    async compile_document(
        request: CompileDisplayDocumentRequest
    ): Promise<
        DisplayServiceResult<
            DisplayCompilation,
            DisplayDocumentNotFoundError
                | DisplayDocumentRevisionConflictError
                | DisplayCompilationFailedError
                | DisplaySignalDictionaryMismatchError
        >
    > {
        const stored = this.#documents.get(request.document_id);
        if (stored === undefined) {
            return {
                ok: false,
                error: { kind: "document_not_found", document_id: request.document_id }
            };
        }
        if (stored.revision !== request.revision) {
            return {
                ok: false,
                error: {
                    kind: "document_revision_conflict",
                    document_id: request.document_id,
                    expected_revision: request.revision,
                    actual_revision: stored.revision
                }
            };
        }
        if (request.signal_dictionary_id !== this.#signal_dictionary_id) {
            return {
                ok: false,
                error: {
                    kind: "signal_dictionary_mismatch",
                    requested_signal_dictionary_id: request.signal_dictionary_id,
                    available_signal_dictionary_id: this.#signal_dictionary_id
                }
            };
        }

        const result = compile_display_document(stored.document, {
            signals: this.#validation_options.signals ?? [],
            ...(this.#validation_options.profiles === undefined
                ? {}
                : { profiles: this.#validation_options.profiles })
        });
        if (!result.ok) {
            return {
                ok: false,
                error: {
                    kind: "compilation_failed",
                    document_id: request.document_id,
                    issues: result.issues.map((issue) => ({ ...issue }))
                }
            };
        }

        const compilation: DisplayCompilation = {
            id: compilation_id(request),
            document_id: request.document_id,
            document_revision: request.revision,
            signal_dictionary_id: request.signal_dictionary_id,
            ir: clone_ir(result.ir),
            issues: result.issues.map((issue) => ({ ...issue }))
        };
        this.#compilations.set(compilation.id, compilation);
        return { ok: true, value: clone_compilation(compilation) };
    }

    async install_compilation(
        request: InstallDisplayCompilationRequest
    ): Promise<DisplayServiceResult<DisplayDeviceStatus, DisplayCompilationNotFoundError>> {
        if (!this.#compilations.has(request.compilation_id)) {
            return {
                ok: false,
                error: { kind: "compilation_not_found", compilation_id: request.compilation_id }
            };
        }

        const existing = this.#devices.get(request.display_device_id);
        const stored: StoredDisplayDevice = {
            installed_compilation_id: request.compilation_id,
            active_compilation_id: existing?.active_compilation_id ?? null
        };
        this.#devices.set(request.display_device_id, stored);
        return { ok: true, value: device_status(request.display_device_id, stored) };
    }

    async activate_compilation(
        request: ActivateDisplayCompilationRequest
    ): Promise<
        DisplayServiceResult<
            DisplayDeviceStatus,
            DisplayCompilationNotFoundError | DisplayCompilationNotInstalledError
        >
    > {
        if (!this.#compilations.has(request.compilation_id)) {
            return {
                ok: false,
                error: { kind: "compilation_not_found", compilation_id: request.compilation_id }
            };
        }

        const stored = this.#devices.get(request.display_device_id);
        if (stored?.installed_compilation_id !== request.compilation_id) {
            return {
                ok: false,
                error: {
                    kind: "compilation_not_installed",
                    display_device_id: request.display_device_id,
                    compilation_id: request.compilation_id,
                    installed_compilation_id: stored?.installed_compilation_id ?? null
                }
            };
        }

        stored.active_compilation_id = request.compilation_id;
        return { ok: true, value: device_status(request.display_device_id, stored) };
    }

    async get_display_status(
        request: GetDisplayStatusRequest
    ): Promise<DisplayServiceResult<DisplayDeviceStatus, never>> {
        return {
            ok: true,
            value: device_status(request.display_device_id, this.#devices.get(request.display_device_id))
        };
    }

    #store_document(
        document_id: string,
        document: DisplayDocument,
        revision: number
    ): DisplayServiceResult<SavedDisplayDocument, never> {
        // The stored revision is authoritative. The authoring model carries it so an editor can
        // put the returned document straight back into its draft state on a successful save.
        const stored: StoredDisplayDocument = {
            document: { ...clone_display_document(document), revision },
            revision
        };
        this.#documents.set(document_id, stored);
        return { ok: true, value: clone_saved_document(stored) };
    }
}
