// What the main process decides about a layout before and after it talks to a Gauge, with no
// effect of its own: the dictionary's signals, the desk's judgement of a document for one Gauge,
// and a Gauge's object status in the contract's words. `console_service.ts` does the effects.
//
// The desk (D-094, docs/14 § "Producer rules"): a document is compiled for the Gauge's own stable
// ID and hardware, the project's current dictionary, and the panel the Gauge last said it has.
// A document authored for another profile of the same geometry is retargeted, so one document
// serves both 1.43 controllers; any other panel is refused here rather than at the Gauge. What
// the Gauge would refuse for the bundle's own sake is refused too, with the Gauge's rule names.

import { createHash } from "node:crypto";

import type {
    DisplayInstallPlan,
    DisplayLayoutStatus,
    DisplayPlanIssue,
    LayoutBootOutcome,
    StoredLayout
} from "../ipc/console_ipc";
import type { DisplayBundleModel } from "../display_studio/compiler/bundle_rules";
import { DISPLAY_BUNDLE_FORMAT_VERSION, describe_bundle_issue, type BundleImage } from "../display_studio/compiler/bundle_rules";
import { compile_display_bundle } from "../display_studio/compiler/encode";
import type { DisplayDocument, SignalCatalogEntry } from "../display_studio/domain/model";
import {
    DISPLAY_PROFILES,
    get_display_profile,
    get_display_profile_for_wire,
    profiles_share_geometry,
    retarget_display_document
} from "../display_studio/domain/profiles";
import type { GetObjectStatusResponse, StoredObject } from "../protocol/object_messages";
import { OBJECT_BOOT_OUTCOME } from "../protocol/usb_constants";
import { NO_DICTIONARY_MESSAGE, OTHER_DICTIONARY_MESSAGE } from "../display_install/install_target";
import { bundle_brightness_of } from "../provisioning/project_store";
import { CANONICAL_FORM_V1 } from "../provisioning/telemetry_view";

const hex = (bytes: Uint8Array): string => Buffer.from(bytes).toString("hex");

/**
 * The active signals of a canonical dictionary text: name, unit and type. A retired slot is a
 * tombstone and binds nothing. The device's parser is the authority on whether the text is well
 * formed; this reads the three fields a layout binds to.
 */
export const signal_catalog_of = (text: Uint8Array): SignalCatalogEntry[] => {
    const lines = Buffer.from(text).toString("latin1").split("\n");
    if (lines[0] !== CANONICAL_FORM_V1) {
        throw new Error(`not a canonical dictionary: the first line is not ${CANONICAL_FORM_V1}`);
    }
    const values = new Map<string, string>();
    for (const line of lines.slice(1)) {
        const equals = line.indexOf("=");
        if (equals > 0) {
            values.set(line.slice(0, equals), line.slice(equals + 1));
        }
    }
    const signals: SignalCatalogEntry[] = [];
    for (const [key, value] of values) {
        const slot = /^slot\.(\d{3})\.status$/u.exec(key);
        if (slot?.[1] === undefined || value !== "active") {
            continue;
        }
        const prefix = `slot.${slot[1]}`;
        const type = values.get(`${prefix}.type`);
        const name = values.get(`${prefix}.name`);
        if (name === undefined || (type !== "f32" && type !== "bool")) {
            continue;
        }
        signals.push({ name, unit: values.get(`${prefix}.unit`) ?? "", type });
    }
    return signals;
};

export const dictionary_sha256_of = (text: Uint8Array): Uint8Array =>
    Uint8Array.from(createHash("sha256").update(text).digest());

/** What the Gauge last said about its panel and limits, kept from its last status read. */
export interface KnownGauge {
    /** `GetObjectStatus.display.display_profile`; 0 when its display did not start. */
    wire_profile: number;
    max_encoded_bytes: number;
    active_sha256_hex: string | null;
    /** `GetObjectStatus.supported_formats`: the bundle formats its firmware decodes. */
    supported_formats: readonly number[];
    /** The styles, fonts and units its image draws, from `GetObjectStatus`'s `display.supported`
     * (`gauge_image_of()`); null when it reports none, and then every value display.proto lists
     * is assumed. */
    image: BundleImage | null;
    /** `GetStatus.dictionary_sha256`, hex: the dictionary the Gauge holds; null when not read. */
    dictionary_sha256_hex: string | null;
}

export interface PlanTarget {
    device_id_hex: string;
    record_name: string;
    hardware: string;
    dictionary_text: Uint8Array;
    /** The brightness the bundle carries (D-101): the open project's level, 20 to 100, when the
     * Gauge is one of its own, or null for unset, and the Gauge keeps its built-in level. */
    brightness_percent: number | null;
}

/** A bundle the desk accepted, held until it is installed. */
export interface CompiledLayout {
    sha256_hex: string;
    bytes: Uint8Array;
    model: DisplayBundleModel;
    document: { id: string; name: string; revision: number };
    display_profile_id: string;
    dictionary_sha256_hex: string;
}

const refused = (code: string, message: string): DisplayPlanIssue => ({ severity: "error", code, message });

/** The document compiled for one Gauge, and the desk's judgement of it. Sends nothing. */
export const plan_layout = (
    document: DisplayDocument,
    target: PlanTarget,
    known: KnownGauge | null
): { plan: DisplayInstallPlan; compiled: CompiledLayout | null } => {
    const dictionary_sha256 = dictionary_sha256_of(target.dictionary_text);
    const issues: DisplayPlanIssue[] = [];
    let compiled_document = document;
    let retargeted_from: string | null = null;
    const authored = get_display_profile(document.display_profile_id);
    const panel = known === null || known.wire_profile === 0 ? undefined : get_display_profile_for_wire(known.wire_profile);
    if (known !== null && known.wire_profile !== 0 && panel === undefined) {
        issues.push(refused("PANEL_UNKNOWN", `the Gauge reports panel ${String(known.wire_profile)}, which this Console has no profile for`));
    } else if (known !== null && known.wire_profile === 0) {
        issues.push(refused("DISPLAY_UNAVAILABLE", "the Gauge's display did not start, so it takes no layout"));
    } else if (panel !== undefined && authored !== undefined && panel.id !== authored.id) {
        if (profiles_share_geometry(panel, authored)) {
            compiled_document = retarget_display_document(document, panel.id);
            retargeted_from = authored.id;
        } else {
            issues.push(refused(
                "PANEL_MISMATCH",
                `the layout is for ${authored.product_name} (${authored.hardware_revision}, ${String(authored.width_px)} x ${String(authored.height_px)}), ` +
                    `and this Gauge's panel is ${panel.product_name} (${panel.hardware_revision}, ${String(panel.width_px)} x ${String(panel.height_px)})`
            ));
        }
    }
    // A Gauge decodes one format only (D-100). One whose firmware still runs format 1 is told to
    // update, at the desk, before anything is compiled for it.
    if (known !== null && !known.supported_formats.includes(DISPLAY_BUNDLE_FORMAT_VERSION)) {
        const listed = known.supported_formats.length === 0 ? "no layout format" : `layout format ${known.supported_formats.join(", ")}`;
        issues.push(refused("FORMAT_UNSUPPORTED",
            `this Gauge's firmware takes ${listed}, and this Console compiles format ${String(DISPLAY_BUNDLE_FORMAT_VERSION)}: update the Gauge's firmware`));
    }
    // The Gauge activates a bundle only under the dictionary it holds (docs/17 step 2).
    if (known?.dictionary_sha256_hex !== null && known?.dictionary_sha256_hex !== undefined && known.dictionary_sha256_hex !== hex(dictionary_sha256)) {
        issues.push(refused("DICTIONARY_MISMATCH", known.dictionary_sha256_hex === "" ? NO_DICTIONARY_MESSAGE : OTHER_DICTIONARY_MESSAGE));
    }
    const base = {
        device_id_hex: target.device_id_hex,
        record_name: target.record_name,
        document: { id: document.id, name: document.name, revision: document.revision },
        display_profile_id: compiled_document.display_profile_id,
        retargeted_from,
        panel_known: panel !== undefined,
        max_encoded_bytes: known?.max_encoded_bytes ?? null,
        dictionary_sha256_hex: hex(dictionary_sha256),
        brightness_percent: target.brightness_percent
    };
    const result = compile_display_bundle(compiled_document, {
        signals: signal_catalog_of(target.dictionary_text),
        target: {
            device_id: Uint8Array.from(Buffer.from(target.device_id_hex, "hex")),
            hardware: target.hardware,
            dictionary_sha256
        },
        profiles: DISPLAY_PROFILES,
        brightness_percent: bundle_brightness_of(target.brightness_percent),
        ...(known?.image === null || known?.image === undefined ? {} : { image: known.image })
    });
    issues.push(...result.issues.map((issue): DisplayPlanIssue => ({
        severity: issue.severity,
        code: issue.code,
        message: issue.path === "" ? issue.message : `${issue.path}: ${issue.message}`
    })));
    if (!result.ok) {
        issues.push(...result.bundle_issues.map((issue) => refused(issue.rule, describe_bundle_issue(issue))));
    }
    if (result.ok && known !== null && known.max_encoded_bytes > 0 && result.bytes.length > known.max_encoded_bytes) {
        issues.push(refused("BUNDLE_TOO_LARGE",
            `the bundle is ${String(result.bytes.length)} bytes, and this Gauge takes at most ${String(known.max_encoded_bytes)}`));
    }
    const ok = result.ok && !issues.some((issue) => issue.severity === "error");
    if (!result.ok) {
        return {
            plan: { ...base, ok: false, issues, sha256_hex: null, encoded_size: null, already_active: false },
            compiled: null
        };
    }
    const sha256_hex = hex(dictionary_sha256_of(result.bytes));
    const plan: DisplayInstallPlan = {
        ...base,
        ok,
        issues,
        sha256_hex,
        encoded_size: result.bytes.length,
        already_active: known?.active_sha256_hex === sha256_hex
    };
    return {
        plan,
        compiled: ok
            ? {
                sha256_hex,
                bytes: result.bytes,
                model: result.model,
                document: base.document,
                display_profile_id: compiled_document.display_profile_id,
                dictionary_sha256_hex: base.dictionary_sha256_hex
            }
            : null
    };
};

export const boot_outcome_name = (value: number): LayoutBootOutcome => {
    switch (value) {
        case OBJECT_BOOT_OUTCOME.NONE:
            return "none";
        case OBJECT_BOOT_OUTCOME.ACTIVE:
            return "active";
        case OBJECT_BOOT_OUTCOME.FELL_BACK:
            return "fell_back";
        case OBJECT_BOOT_OUTCOME.REFUSED:
            return "refused";
        default:
            return "unknown";
    }
};

/** One slot, with what the project keeps of it. */
export type DescribeKept = (sha256_hex: string) => Promise<{ kept: boolean; document: StoredLayout["document"] }>;

const stored_layout = async (stored: StoredObject | null, describe: DescribeKept): Promise<StoredLayout | null> => {
    if (stored === null || stored.sha256.length === 0) {
        return null;
    }
    const sha256_hex = hex(stored.sha256);
    const kept = await describe(sha256_hex);
    return {
        sha256_hex,
        encoded_size: stored.encoded_size,
        format_version: stored.format_version,
        kept_in_project: kept.kept,
        document: kept.document
    };
};

export interface StatusContext {
    device_id_hex: string;
    record_name: string;
    in_project: boolean;
    dictionary: DisplayLayoutStatus["dictionary"];
    hardware: string;
    firmware: string;
    /** What the project recorded on this Gauge, newest first. */
    installed_history: readonly string[];
    describe: DescribeKept;
}

/**
 * A Gauge's `GetObjectStatus` in the contract's words. "Restore the previous layout" is the other
 * slot's bundle when the project (or, for a Gauge outside it, the Console) keeps it; otherwise the
 * newest bundle recorded on this Gauge that is not the one active now and that is kept.
 */
export const layout_status_of = async (status: GetObjectStatusResponse, context: StatusContext): Promise<DisplayLayoutStatus> => {
    const active = await stored_layout(status.active, context.describe);
    const previous = await stored_layout(status.previous, context.describe);
    const wire_profile = status.display?.display_profile ?? 0;
    const profile = wire_profile === 0 ? undefined : get_display_profile_for_wire(wire_profile);
    let reinstall_previous: StoredLayout | null = previous !== null && previous.kept_in_project ? previous : null;
    if (reinstall_previous === null) {
        for (const sha256_hex of context.installed_history) {
            if (sha256_hex === active?.sha256_hex) {
                continue;
            }
            const kept = await context.describe(sha256_hex);
            if (kept.kept) {
                reinstall_previous = {
                    sha256_hex,
                    encoded_size: 0,
                    format_version: DISPLAY_BUNDLE_FORMAT_VERSION,
                    kept_in_project: true,
                    document: kept.document
                };
                break;
            }
        }
    }
    return {
        device_id_hex: context.device_id_hex,
        record_name: context.record_name,
        in_project: context.in_project,
        dictionary: context.dictionary,
        hardware: context.hardware,
        firmware: context.firmware,
        panel: wire_profile === 0
            ? null
            : {
                wire_profile,
                profile_id: profile?.id ?? null,
                product_name: profile === undefined ? null : `${profile.product_name} (${profile.hardware_revision})`,
                controller: profile?.panel_controller ?? null
            },
        supported_formats: [...status.supported_formats],
        max_encoded_bytes: status.max_encoded_bytes,
        active,
        previous,
        boot_outcome: boot_outcome_name(status.boot_outcome),
        boot_outcome_value: status.boot_outcome,
        boot_detail: status.boot_detail,
        built_in_layout: status.display?.built_in_layout ?? false,
        dictionary_current: status.display?.dictionary_current ?? false,
        pending_transaction_id_hex: hex(status.pending_transaction_id),
        recorded_sha256_hex: context.installed_history[0] ?? null,
        reinstall_previous
    };
};
