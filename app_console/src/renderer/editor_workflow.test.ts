import { describe, expect, it } from "vitest";

import { create_display_document, single_channel_widget } from "../display_studio/domain/defaults";
import type { DisplayDocument, GaugeInstance, SignalCatalogEntry } from "../display_studio/domain/model";
import { DISPLAY_PROFILE_IDS } from "../display_studio/domain/profiles";
import {
    apply_editor_edit_result,
    next_widget_identity,
    parse_valid_local_draft,
    replace_local_draft,
    suppress_click_after_drag,
    type DraftStorage
} from "./editor_workflow";

const SIGNALS: readonly SignalCatalogEntry[] = [
    { name: "engine_rpm", unit: "rpm", type: "f32" }
];

const widget = (id: string): GaugeInstance => single_channel_widget({
    id,
    kind: "dial",
    label: "RPM",
    signal_name: "engine_rpm",
    source_unit: "rpm",
    scale: { minimum: 0, maximum: 8000, decimals: 0, dirty_epsilon: 25 },
    bounds: { x: 0, y: 0, width: 100, height: 100 }
});

const with_widgets = (document: DisplayDocument, widgets: readonly GaugeInstance[]): DisplayDocument => ({
    ...document,
    views: [{ ...document.views[0]!, widgets }]
});

const memory_storage = (): DraftStorage => {
    const values = new Map<string, string>();
    return {
        get_item: (key) => values.get(key) ?? null,
        set_item: (key, value) => values.set(key, value)
    };
};

describe("renderer editor workflow", () => {
    it("derives a collision-free gauge id from a reopened document", () => {
        const document = with_widgets(
            create_display_document({ id: "reload", name: "Reload" }),
            [widget("dial-1"), widget("dial-2")]
        );
        expect(next_widget_identity(document, "dial")).toEqual({ id: "dial-3", number: 3 });
        expect(next_widget_identity(document, "number")).toEqual({ id: "number-1", number: 1 });
    });

    it("re-renders rejected edits without persisting them", () => {
        const calls: string[] = [];
        const changed = apply_editor_edit_result(
            { changed: false, reason: "bounds_invalid" },
            {
                persist: () => calls.push("persist"),
                render: () => calls.push("render"),
                notify: (message) => calls.push(`notify:${message}`)
            }
        );
        expect(changed).toBe(false);
        expect(calls).toEqual(["render", "notify:bounds invalid"]);
    });

    it("refuses an invalid local draft before EditorSession sees it", () => {
        const valid = create_display_document({ id: "draft", name: "Draft" });
        const invalid = {
            ...valid,
            views: [{
                ...valid.views[0]!,
                widgets: [widget("dial-1")].map((candidate) => ({ ...candidate, style_id: "missing" }))
            }]
        };
        expect(parse_valid_local_draft(
            JSON.stringify(valid),
            DISPLAY_PROFILE_IDS.WAVESHARE_143_SH8601,
            { signals: SIGNALS }
        )).not.toBeNull();
        expect(parse_valid_local_draft(
            JSON.stringify(invalid),
            DISPLAY_PROFILE_IDS.WAVESHARE_143_SH8601,
            { signals: SIGNALS }
        )).toBeNull();
    });

    it("migrates a draft autosaved as a v1 document, so it keeps working", () => {
        const v1 = {
            format: "obduck/display-document/v1",
            revision: 3,
            id: "old",
            name: "Old draft",
            display_profile_id: DISPLAY_PROFILE_IDS.WAVESHARE_143_SH8601,
            default_view_id: "view-1",
            follow_group: false,
            styles: [{
                id: "technical-dial",
                name: "Technical dial",
                kind: "dial",
                colors: { background_rgb: 0, foreground_rgb: 0xf0eee8, accent_rgb: 0xe8a52b, muted_rgb: 0x70736f, warning_rgb: 0xef5b3f }
            }],
            views: [{
                id: "view-1",
                name: "Main",
                widgets: [{
                    id: "dial-1",
                    kind: "dial",
                    style_id: "technical-dial",
                    label: "RPM",
                    signal: { signal_name: "engine_rpm", expected_unit: "" },
                    scale: { minimum: 0, maximum: 8000, decimals: 0, dirty_epsilon: 25 },
                    bounds: { x: 0, y: 0, width: 100, height: 100 }
                }]
            }]
        };
        const draft = parse_valid_local_draft(JSON.stringify(v1), DISPLAY_PROFILE_IDS.WAVESHARE_143_SH8601, { signals: SIGNALS });
        expect(draft?.format).toBe("obduck/display-document/v2");
        expect(draft?.views[0]?.widgets[0]?.channels[0]).toMatchObject({ source_unit: "rpm", unit: "rpm", gain: 1, offset: 0 });
    });

    it("keeps the existing autosave byte-for-byte when import replacement is declined", () => {
        const storage = memory_storage();
        const key = "draft.round";
        const previous = create_display_document({ id: "previous", name: "Unsaved work" });
        const incoming = create_display_document({ id: "incoming", name: "Imported" });
        storage.set_item(key, JSON.stringify(previous));

        expect(replace_local_draft(storage, key, incoming, () => false)).toBe(false);
        expect(storage.get_item(key)).toBe(JSON.stringify(previous));
        expect(replace_local_draft(storage, key, incoming, () => true)).toBe(true);
        expect(storage.get_item(key)).toBe(JSON.stringify(incoming));
    });

    it("suppresses only the click generated by a completed moved pointer gesture", () => {
        expect(suppress_click_after_drag("pointer_up", true)).toBe(true);
        expect(suppress_click_after_drag("pointer_up", false)).toBe(false);
        expect(suppress_click_after_drag("cancel", true)).toBe(false);
    });
});
