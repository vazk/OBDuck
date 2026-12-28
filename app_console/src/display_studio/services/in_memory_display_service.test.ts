import { describe, expect, it } from "vitest";

import { create_display_document, single_channel_widget } from "../domain/defaults";
import type { DisplayDocument, SignalCatalogEntry } from "../domain/model";
import { InMemoryDisplayService } from "./in_memory_display_service";

const SIGNALS: readonly SignalCatalogEntry[] = [{ name: "engine_rpm", unit: "rpm", type: "f32" }];
const DICTIONARY_ID = "test-dictionary";

const service_with_signals = (signals: readonly SignalCatalogEntry[] = SIGNALS): InMemoryDisplayService =>
    new InMemoryDisplayService({ signals, signal_dictionary_id: DICTIONARY_ID });

const create_document = (id: string, name: string = "Engine"): DisplayDocument =>
    create_display_document({ id, name });

const with_rpm_widget = (document: DisplayDocument): DisplayDocument => ({
    ...document,
    views: [
        {
            ...document.views[0]!,
            widgets: [
                single_channel_widget({
                    id: "rpm",
                    kind: "number",
                    label: "RPM",
                    signal_name: "engine_rpm",
                    source_unit: "rpm",
                    scale: { minimum: 0, maximum: 8000, decimals: 0, dirty_epsilon: 25 },
                    bounds: { x: 0, y: 0, width: 466, height: 466 }
                })
            ]
        }
    ]
});

describe("InMemoryDisplayService", () => {
    it("persists independent document copies across saves and loads", async () => {
        const service = new InMemoryDisplayService();
        const source = create_document("engine");

        const saved = await service.save_document({ document: source });
        expect(saved).toMatchObject({ ok: true, value: { revision: 1, document: { name: "Engine" } } });

        source.name = "Mutated source";
        source.styles[0]!.colors.accent_rgb = 0x123456;

        const first_load = await service.load_document("engine");
        expect(first_load).toMatchObject({ ok: true, value: { document: { name: "Engine" } } });
        if (!first_load.ok) {
            throw new Error("expected saved document");
        }
        expect(first_load.value.document.styles[0]!.colors.accent_rgb).toBe(0xfa114f);

        first_load.value.document.name = "Mutated load";
        first_load.value.document.views[0]!.name = "Mutated view";
        const second_load = await service.load_document("engine");
        expect(second_load).toMatchObject({
            ok: true,
            value: { document: { name: "Engine", views: [{ name: "Main" }] } }
        });
    });

    it("validates editable documents without requiring persistence or hardware", async () => {
        const service = service_with_signals();
        const document = with_rpm_widget(create_document("engine"));

        const valid = await service.validate_document(document);
        expect(valid).toEqual({ ok: true, value: { valid: true, issues: [] } });

        document.views[0]!.widgets[0]!.channels[0]!.source_unit = "psi";
        const invalid = await service.validate_document(document);
        expect(invalid).toMatchObject({
            ok: true,
            value: { valid: false, issues: [{ code: "SOURCE_UNIT_MISMATCH", path: "/views/0/widgets/0/channels/0/source_unit" }] }
        });
    });

    it("replaces only the expected revision and returns a monotonic revision", async () => {
        const service = new InMemoryDisplayService();
        const original = create_document("engine");
        const created = await service.save_document({ document: original });
        expect(created).toMatchObject({ ok: true, value: { revision: 1, document: { revision: 1 } } });

        const replacement = create_document("engine", "Updated engine");
        const updated = await service.save_document({ document: replacement, expected_revision: 1 });
        expect(updated).toMatchObject({ ok: true, value: { revision: 2, document: { revision: 2, name: "Updated engine" } } });

        const conflict = await service.save_document({ document: create_document("engine", "Stale"), expected_revision: 1 });
        expect(conflict).toEqual({
            ok: false,
            error: {
                kind: "document_revision_conflict",
                document_id: "engine",
                expected_revision: 1,
                actual_revision: 2
            }
        });

        const listed = await service.list_documents();
        expect(listed).toEqual({
            ok: true,
            value: [{ id: "engine", name: "Updated engine", display_profile_id: original.display_profile_id, revision: 2 }]
        });
    });

    it("reports missing documents as a typed result", async () => {
        const service = new InMemoryDisplayService();

        await expect(service.load_document("missing")).resolves.toEqual({
            ok: false,
            error: { kind: "document_not_found", document_id: "missing" }
        });
    });

    it("compiles an exact persisted revision to isolated non-wire IR", async () => {
        const service = service_with_signals();
        const document = with_rpm_widget(create_document("engine"));
        await service.save_document({ document });

        const compiled = await service.compile_document({
            document_id: "engine",
            revision: 1,
            signal_dictionary_id: DICTIONARY_ID
        });
        expect(compiled).toMatchObject({
            ok: true,
            value: {
                document_id: "engine",
                document_revision: 1,
                signal_dictionary_id: DICTIONARY_ID,
                issues: [],
                ir: { views: [{ channels: [{ signal_name: "engine_rpm" }] }] }
            }
        });
        if (!compiled.ok) {
            throw new Error("expected compilation to succeed");
        }
        expect(compiled.value.id).toContain("mock-compilation:");
    });

    it("returns warnings for future signals and validation errors for unsafe documents", async () => {
        const service = service_with_signals();
        const future = with_rpm_widget(create_document("future"));
        future.views[0]!.widgets[0]!.channels[0]!.signal_name = "oil_pressure_kpa";
        future.views[0]!.widgets[0]!.channels[0]!.source_unit = "kPa";
        await service.save_document({ document: future });

        const future_result = await service.compile_document({
            document_id: "future",
            revision: 1,
            signal_dictionary_id: DICTIONARY_ID
        });
        expect(future_result).toMatchObject({
            ok: true,
            value: { issues: [{ severity: "warning", code: "SIGNAL_UNKNOWN" }] }
        });

        const invalid = with_rpm_widget(create_document("invalid"));
        invalid.views[0]!.widgets[0]!.channels[0]!.source_unit = "psi";
        await service.save_document({ document: invalid });
        const invalid_result = await service.compile_document({
            document_id: "invalid",
            revision: 1,
            signal_dictionary_id: DICTIONARY_ID
        });
        expect(invalid_result).toMatchObject({
            ok: false,
            error: {
                kind: "compilation_failed",
                document_id: "invalid",
                issues: [{ code: "SOURCE_UNIT_MISMATCH" }]
            }
        });
    });

    it("refuses compilation of a missing or different document revision", async () => {
        const service = service_with_signals();
        await service.save_document({ document: create_document("engine") });

        await expect(
            service.compile_document({
                document_id: "missing",
                revision: 1,
                signal_dictionary_id: DICTIONARY_ID
            })
        ).resolves.toEqual({
            ok: false,
            error: { kind: "document_not_found", document_id: "missing" }
        });
        await expect(
            service.compile_document({
                document_id: "engine",
                revision: 2,
                signal_dictionary_id: DICTIONARY_ID
            })
        ).resolves.toEqual({
            ok: false,
            error: {
                kind: "document_revision_conflict",
                document_id: "engine",
                expected_revision: 2,
                actual_revision: 1
            }
        });
    });

    it("refuses a requested dictionary identity it does not own", async () => {
        const service = service_with_signals();
        await service.save_document({ document: with_rpm_widget(create_document("engine")) });

        await expect(service.compile_document({
            document_id: "engine",
            revision: 1,
            signal_dictionary_id: "some-other-dictionary"
        })).resolves.toEqual({
            ok: false,
            error: {
                kind: "signal_dictionary_mismatch",
                requested_signal_dictionary_id: "some-other-dictionary",
                available_signal_dictionary_id: DICTIONARY_ID
            }
        });
    });

    it("owns a snapshot of constructor catalogs instead of observing caller mutation", async () => {
        const caller_signals: SignalCatalogEntry[] = [
            { name: "engine_rpm", unit: "rpm", type: "f32" }
        ];
        const service = service_with_signals(caller_signals);
        await service.save_document({ document: with_rpm_widget(create_document("engine")) });
        caller_signals.length = 0;

        const compiled = await service.compile_document({
            document_id: "engine",
            revision: 1,
            signal_dictionary_id: DICTIONARY_ID
        });
        expect(compiled).toMatchObject({ ok: true, value: { issues: [] } });
        if (!compiled.ok) {
            throw new Error("expected compilation to use the constructor snapshot");
        }
        expect(compiled.value.ir.signal_dependencies).toEqual([
            expect.objectContaining({ signal_name: "engine_rpm", resolution: "resolved" })
        ]);
    });

    it("simulates install and atomic activation state without claiming a device transfer", async () => {
        const service = service_with_signals();
        await service.save_document({ document: with_rpm_widget(create_document("engine")) });
        const compiled = await service.compile_document({
            document_id: "engine",
            revision: 1,
            signal_dictionary_id: DICTIONARY_ID
        });
        if (!compiled.ok) {
            throw new Error("expected compilation to succeed");
        }

        await expect(service.get_display_status({ display_device_id: "gauge-1" })).resolves.toEqual({
            ok: true,
            value: {
                display_device_id: "gauge-1",
                installed_compilation_id: null,
                active_compilation_id: null
            }
        });
        await expect(
            service.activate_compilation({
                display_device_id: "gauge-1",
                compilation_id: compiled.value.id
            })
        ).resolves.toMatchObject({ ok: false, error: { kind: "compilation_not_installed" } });
        await expect(
            service.install_compilation({
                display_device_id: "gauge-1",
                compilation_id: compiled.value.id
            })
        ).resolves.toEqual({
            ok: true,
            value: {
                display_device_id: "gauge-1",
                installed_compilation_id: compiled.value.id,
                active_compilation_id: null
            }
        });
        await expect(
            service.activate_compilation({
                display_device_id: "gauge-1",
                compilation_id: compiled.value.id
            })
        ).resolves.toEqual({
            ok: true,
            value: {
                display_device_id: "gauge-1",
                installed_compilation_id: compiled.value.id,
                active_compilation_id: compiled.value.id
            }
        });
        await expect(
            service.install_compilation({ display_device_id: "gauge-1", compilation_id: "missing" })
        ).resolves.toEqual({
            ok: false,
            error: { kind: "compilation_not_found", compilation_id: "missing" }
        });
    });
});
