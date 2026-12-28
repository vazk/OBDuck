// The preview's geometry helpers: pure functions over a widget's bounds and its style's tables,
// shared by the painter and its tests. Each mirrors a helper of `tools/gauge_gen/gen.py` (which
// draws the golden images) or of the firmware's painter, as named.

import type { BlendName, Palette, Role, SizeStep, StyleTables } from "./gauge_styles_generated";
import { BLEND_RULES, GAUGE_STYLES, ROLES, VALUE_FONTS } from "./gauge_styles_generated";

/** The ratio base of a radial kind: S = min(width, height), the square centred in the bounds. */
export interface RadialFrame {
    s: number;
    cx: number;
    cy: number;
    /** The top and left of the square. */
    top: number;
    left: number;
}

export const radial_frame = (x: number, y: number, w: number, h: number): RadialFrame => {
    const s = Math.min(w, h);
    return { s, cx: x + w / 2, cy: y + h / 2, top: y + (h - s) / 2, left: x + (w - s) / 2 };
};

export const clamp01 = (value: number): number => value < 0 ? 0 : value > 1 ? 1 : value;

/** Where `value` sits on a scale, 0 to 1, held at the ends. A scale without a span is 0. */
export const fraction = (minimum: number, maximum: number, value: number): number => {
    const span = maximum - minimum;
    return span > 0 ? clamp01((value - minimum) / span) : 0;
};

/** Where the fill starts: the channel's origin when it may have one, else 0 if the scale spans 0,
 * otherwise the minimum (docs/18, the channel's `origin`). */
export const origin_of = (minimum: number, maximum: number, origin: number | null, allow = true): number => {
    if (allow && origin !== null) {
        return origin;
    }
    return minimum < 0 && 0 < maximum ? 0 : minimum;
};

/** A point at radius `r` and angle `a` degrees from (`cx`, `cy`). */
export const polar = (cx: number, cy: number, r: number, a: number): [number, number] => {
    const t = a * Math.PI / 180;
    return [cx + r * Math.cos(t), cy + r * Math.sin(t)];
};

/** The largest font step not above `target_px`, the smallest when none fits (style.json's rule). */
export const pick_step = (steps: readonly number[], target_px: number): number => {
    let best = 0;
    let smallest = 0;
    for (const step of steps) {
        if (smallest === 0 || step < smallest) {
            smallest = step;
        }
        if (step <= target_px && step > best) {
            best = step;
        }
    }
    return best === 0 ? smallest : best;
};

/** The parts a widget shows at its size: the first size step it reaches, largest first, or the
 * last step when it reaches none. A kind without steps shows everything (null). */
export const shown_parts = (steps: readonly SizeStep[], w: number, h: number): ReadonlySet<string> | null => {
    if (steps.length === 0) {
        return null;
    }
    for (const step of steps) {
        const measure = step.basis === "height" ? h : Math.min(w, h);
        if (measure >= step.min_px) {
            return new Set(step.show);
        }
    }
    return new Set(steps[steps.length - 1]!.show);
};

/** Python's round(): half to even, as gen.py snaps segment ends with it. */
export const round_half_even = (value: number): number => {
    const floor = Math.floor(value);
    const diff = value - floor;
    if (Math.abs(diff - 0.5) < 1e-9) {
        return floor % 2 === 0 ? floor : floor + 1;
    }
    return Math.round(value);
};

/** `a mod m` with the sign of `m`, as Python's `%`. */
export const py_mod = (a: number, m: number): number => ((a % m) + m) % m;

/** The degrees one segment or tick of a dial spans, or null in the fill and needle modes. */
export const step_deg = (tables: StyleTables): number | null => {
    const g = tables.kinds.dial.geometry;
    if (g.indicator_mode === "segments" && g.segments?.count_per_270_deg) {
        return 270 / g.segments.count_per_270_deg;
    }
    if (g.indicator_mode === "ticks" && g.tick_fill?.count_per_270_deg) {
        return 270 / g.tick_fill.count_per_270_deg;
    }
    return null;
};

/** gen.py's snap(): an angle rounded to the nearest segment or tick edge from `base`. */
export const snap_angle = (tables: StyleTables, a: number, base: number): number => {
    const step = step_deg(tables);
    return step === null ? a : base + round_half_even((a - base) / step) * step;
};

/** How many blocks or ticks a straight track holds, for bars or columns; null in the fill modes. */
export const pattern_count = (tables: StyleTables, use: "bar" | "column"): number | null => {
    const g = tables.kinds.dial.geometry;
    if (g.indicator_mode === "segments" && g.segments !== null) {
        return (use === "bar" ? g.segments.blocks_per_bar : g.segments.blocks_per_column) ?? null;
    }
    if (g.indicator_mode === "ticks" && g.tick_fill !== null) {
        return (use === "bar" ? g.tick_fill.ticks_per_bar : g.tick_fill.ticks_per_column) ?? null;
    }
    return null;
};

/** gen.py's snapf(): a fraction rounded to whole blocks or ticks. */
export const snap_fraction = (tables: StyleTables, f: number, use: "bar" | "column"): number => {
    const count = pattern_count(tables, use);
    return count === null ? f : round_half_even(f * count) / count;
};

/** Whether ends are round: the style's caps, and only in the fill mode (gen.py's `rnd`). */
export const round_ends = (tables: StyleTables): boolean =>
    tables.kinds.dial.geometry.end_caps === "round" && tables.kinds.dial.geometry.indicator_mode === "fill";

// --- palettes --------------------------------------------------------------------------------

const hex_of = (rgb: number): string => `#${rgb.toString(16).toUpperCase().padStart(6, "0")}`;
const rgb_of = (hex: string): [number, number, number] => {
    const value = Number.parseInt(hex.slice(1), 16);
    return [(value >> 16) & 0xff, (value >> 8) & 0xff, value & 0xff];
};

/** The blend of `top` over `base` at `alpha`, as style.json lists its blends: each channel
 * round(top x alpha + base x (1 - alpha)). */
export const blend_hex = (top: string, base: string, alpha: number): string => {
    const t = rgb_of(top);
    const b = rgb_of(base);
    // Half to even, as gen.py's Python rounds: accent 0xFA at 25 % over black is 0x3E.
    const channel = (index: 0 | 1 | 2): number => round_half_even(t[index] * alpha + b[index] * (1 - alpha));
    return hex_of((channel(0) << 16) | (channel(1) << 8) | channel(2));
};

/** RGB565 of a `#RRGGBB`: the colour the Gauge stores. */
export const rgb565_of = (hex: string): number => {
    const [r, g, b] = rgb_of(hex);
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);
};

/** A palette as the painter draws it: the seven roles and each blend its style lists, computed by
 * the blend rules from those roles, as the firmware's `make_palette()`. */
export interface ScenePalette {
    roles: Readonly<Record<Role, string>>;
    blends: Readonly<Partial<Record<BlendName, string>>>;
    single_hue: boolean;
    light_face: boolean;
    font_id: string;
    value_scale: number;
}

export const scene_palette = (
    tables: StyleTables,
    roles: Readonly<Record<Role, string>>,
    font_id: string,
    light_face: boolean,
    value_scale: number
): ScenePalette => {
    // The blends a style lists are the same for each of its palettes: the first one's names them.
    const listed = Object.keys(tables.palettes[0]?.blends ?? {}) as BlendName[];
    const blends: Partial<Record<BlendName, string>> = {};
    for (const name of listed) {
        const rule = BLEND_RULES[name];
        blends[name] = blend_hex(roles[rule.top], roles[rule.base], rule.alpha);
    }
    return { roles, blends, single_hue: roles.warning === roles.foreground, light_face, font_id, value_scale };
};

/** A palette of the tables, as compiled. */
export const palette_of_tables = (tables: StyleTables, palette: Palette): ScenePalette =>
    scene_palette(
        tables,
        Object.fromEntries(ROLES.map((role) => [role, palette.roles[role].hex])) as Record<Role, string>,
        palette.font_id,
        palette.light_face,
        palette.value_scale
    );

/** A style's tables by `style_id`. */
export const tables_of = (style_id: string): StyleTables | undefined => GAUGE_STYLES.find((tables) => tables.style_id === style_id);

/** A value face's scale, which evens out wide and narrow typefaces; 1 for a face no style lists. */
export const value_scale_of = (font_id: string): number =>
    VALUE_FONTS.find((entry) => entry.font_id === font_id)?.value_scale ?? 1;
