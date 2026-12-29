// The project's display brightness in the window's words, and what the operator typed for it
// (D-101). A project holds one level, 20 to 100 %, or none, when every Gauge keeps its built-in
// level. The Console writes it into every layout it compiles for the project's Gauges, so a
// Gauge takes a new level at its next layout install. No DOM: the view draws these.

import { BRIGHTNESS_PERCENT } from "../display_studio/compiler/bundle_rules";

/** What a Gauge shows when the project sets no level (D-101, docs/14 § format 2). */
export const BUILT_IN_BRIGHTNESS_PERCENT = 63;

export type BrightnessInput = { ok: true; percent: number } | { ok: false; message: string };

const RANGE_WORDS = `${String(BRIGHTNESS_PERCENT.minimum)} to ${String(BRIGHTNESS_PERCENT.maximum)} %`;

/**
 * The level the operator typed: a whole number from 20 to 100, a trailing `%` allowed. Anything
 * else is refused with words, never read as unset: unsetting is its own button, so a mistyped
 * level cannot clear the project's.
 */
export const brightness_from_input = (text: string): BrightnessInput => {
    const trimmed = text.trim().replace(/\s*%$/u, "");
    if (!/^\d{1,3}$/u.test(trimmed)) {
        return { ok: false, message: `Type a whole number from ${RANGE_WORDS}, or use the Gauge's built-in level.` };
    }
    const percent = Number(trimmed);
    if (percent < BRIGHTNESS_PERCENT.minimum || percent > BRIGHTNESS_PERCENT.maximum) {
        return {
            ok: false,
            message: `${String(percent)} % is outside ${RANGE_WORDS}. Below ${String(BRIGHTNESS_PERCENT.minimum)} % a Gauge is too dark to read.`
        };
    }
    return { ok: true, percent };
};

/** The project's level, as the Project tab states it. */
export const project_brightness_words = (percent: number | null): string =>
    percent === null
        ? `Not set: each Gauge uses its built-in ${String(BUILT_IN_BRIGHTNESS_PERCENT)} %. A level set here applies to every Gauge at its next layout install.`
        : `${String(percent)} % for every Gauge, applied at each Gauge's next layout install.`;

/** The level a planned bundle carries, as the Install dialog states it. */
export const install_brightness_words = (percent: number | null): string =>
    percent === null ? "the Gauge's built-in level" : `${String(percent)} % (project)`;
