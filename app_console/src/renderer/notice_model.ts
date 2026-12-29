// The Console's floating notices: what they are, how long each stays, and the recent ones kept.
//
// A notice dismisses itself after a time set by its severity, counted only while it is one of
// the notices the window shows and nobody is hovering over or focused in it; leaving it starts
// the count again from the full time. A notice that waits for the operator's choice never goes by
// itself. Every notice that goes, by itself or by Dismiss, is kept in a short list of recent
// messages, so a missed one can still be read.
//
// What a notice must not lose by going is never only in a notice: a layout install whose commit
// may have taken effect says so in the Install dialog too (`display_install_model.ts`).
//
// No DOM and no timers here: the controller keeps the timers, and the view draws.

import type { OperatorMessage } from "./error_wording";

export type NoticeTone = "error" | "warn" | "info" | "success";

export interface Notice {
    id: number;
    tone: NoticeTone;
    title: string;
    text: string;
    /** Set for an IPC error: its code, words, message and detail. */
    error: OperatorMessage | null;
    /** The notice asks the operator something and waits for an answer: it never goes by itself. */
    awaits_choice: boolean;
}

export const INFO_DISMISS_MS = 5_000;
export const SUCCESS_DISMISS_MS = 5_000;
export const WARN_DISMISS_MS = 10_000;
export const ERROR_DISMISS_MS = 15_000;

export const NOTICE_DISMISS_MS: Readonly<Record<NoticeTone, number>> = {
    info: INFO_DISMISS_MS,
    success: SUCCESS_DISMISS_MS,
    warn: WARN_DISMISS_MS,
    error: ERROR_DISMISS_MS
};

/** How many notices the window shows at once; only those count down. */
export const MAX_VISIBLE_NOTICES = 4;

/** How many gone notices "Recent messages" keeps. */
export const MAX_RECENT_NOTICES = 20;

/** How long this notice stays by itself, or null when it waits for the operator. */
export const auto_dismiss_ms = (notice: Pick<Notice, "tone" | "awaits_choice">): number | null =>
    notice.awaits_choice ? null : NOTICE_DISMISS_MS[notice.tone];

/** The recent messages once these notices have gone, newest first. */
export const with_recent = (recent: readonly Notice[], gone: readonly Notice[]): Notice[] =>
    [...gone, ...recent].slice(0, MAX_RECENT_NOTICES);
