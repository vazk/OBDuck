# Gauge styles: the spec for firmware and Console

The design agent's spec for the Gauge styles, agreed with the developer and the owner on
2026-12-27. D-100 is the decision, and D-105 froze the format.
[`14-wire-format.md`](14-wire-format.md) § *Display bundle format 2 — frozen* is normative for
the wire, and it wins where the two disagree. The style sources are in
[`../schema/gauge_styles/`](../schema/gauge_styles/), the catalogue in
[`../schema/gauge_catalogue/`](../schema/gauge_catalogue/), and the generator in
[`../tools/gauge_gen/`](../tools/gauge_gen/). The work is planned in
[`../rollout/execution/04-gauge-v2.md`](../rollout/execution/04-gauge-v2.md).

## Summary

This is the agreed gauge style spec, revised after two rounds with the developer. The design is 7 styles, 20 palettes and 13 gauge types. Bundle format 2 carries it: 5 new widget kinds, a channel list per widget, four optional widget fields, and a style record that names a compiled style instead of a widget kind. Format 2 is the only format a Gauge decodes.

The direction of fit is reversed from the original prompt. The gauges were designed for glance reading on a 1.43 inch and a 1.75 inch round panel, both 466 × 466, and were approved as drawn. The firmware and the Console preview are asked to implement that design. The design gives way only where the panel physically requires it. Those places are listed under Panel rules.

What stays from the original prompt:

- The two implementers (firmware on LVGL 9, Console preview) and the rule that they build from the spec, not from images.
- The tier tags T0, T1 and T2, with the same meanings.
- The four deliverables per style (`style.json`, `kinds/*.svg`, `renders/*.png`, `NOTES.md`) and the top-level `index.json`.
- Geometry as ratios of the widget bounds, never absolute pixels except hairlines.
- The limits of 8 widgets per view, 8 views and 16 styles per bundle.
- The 8 px safe inset, RGB565 awareness, ASCII labels, and the small-dirty-area rule for value changes.

The golden images in each style's `renders/` are the visual reference. The design canvas they were drawn from is private to the owner.

## Design model

A style is a way of drawing. A palette is a colour set plus a value typeface. A kind is a widget type. Any style can draw any kind in any of its palettes, so the design is 7 drawing rules, not 7 × 13 × 19 separate pictures.

### The 7 styles

| `style_id` | Canvas | What defines it | Palettes (first is the default) |
| --- | --- | --- | --- |
| `needle_dial` | A | Printed tick scale with numerals and a tapered needle. No filled ring. | `motorsport_classic`, `flieger`, `chronograph`, `white_face_tuner` |
| `glow_arc` | B | Round-capped fill arc with a soft glow on the indicator only. | `neon_grid`, `synthwave` |
| `rounded_ring` | C | Thick round-capped fill arc, flat colour. | `activity_rings`, `soft_slate`, `ice`, `infograph` |
| `flat_block` | D | Square-cut fill arc, flat colour. | `e_paper`, `heritage_livery` |
| `led_segments` | E | The arc and bars are rows of discrete blocks that light up. | `rally_led`, `carbon_race`, `lcd_retro` |
| `tick_scale` | F | The arc is a dense fan of radial ticks. Ticks up to the value are lit. | `amber_night`, `hud` |
| `fine_line` | G | Slim fill arc on a hairline track, light type. | `stealth`, `blueprint` |

### The 13 gauge types

They are built from 8 widget kinds. Ten map straight to one kind. Three are recipes: layouts of several widgets, with no firmware code of their own.

| Gauge type on the canvas | Built as | Format 2 feature it uses |
| --- | --- | --- |
| Boost, centre-zero arc | kind `dial`, variant 0 (270° sweep), fill starts at zero | Fill-origin rule |
| Oil pressure, sweep arc | kind `dial`, variant 0 | None |
| Oil temperature, semicircle arc | kind `dial`, variant 1 (180° sweep) | Variant field |
| Intake temperature, big number | kind `number` | None |
| Throttle, duty, ethanol, linear bars | three `bar` widgets, variant 0 (horizontal) | None |
| Boost and AFR, dual arcs | kind `dual` | New kind, 2 channels |
| EGT per cylinder, column set | kind `columns` | New kind, up to 8 channels |
| G-force circle with trail | kind `gforce` | New kind, 2 channels, short history |
| Boost history, strip chart | kind `strip` | New kind, history buffer |
| Boost against RPM, XY trace | kind `xy` | New kind, 2 channels, stored reference run |
| AFR, number with bar (recipe) | `number` above a `bar` with origin 14.7 and a target marker | Origin and target fields |
| Four values, quad split (recipe) | four `number` widgets with the level-bar flag set | Flag field |
| RPM and gear, rim ring with centre (recipe) | `dial` with its value text off, under two `number` widgets | Flag field, overlapping widgets |

`lamp` stays as the ninth kind. It was not on the canvas. Its appearance will be defined in each `style.json` as a filled shape in the `warning` role with the label beside it.

## Bundle format 2

Format 2 carries the design in five places.

| # | Level | Format 2 | Why |
| --- | --- | --- | --- |
| 1 | Kind list | `dial`, `number`, `bar`, `lamp`, `dual`, `columns`, `gforce`, `strip`, `xy` | Five gauge types need two or more signals or a history buffer. They cannot be composed from the first four kinds. |
| 2 | Widget | `channels`: 1 to 8 entries. Each holds the label, signal, unit conversion, scale and thresholds. At most 16 channels per view. | `dual`, `gforce` and `xy` read 2 signals. `columns` reads one per cylinder. Thresholds and origin differ per signal, so they live with the channel. |
| 3 | Widget | `variant`, `flags`, `param` and, for `xy`, `reference_run`. All optional. | These are the only choices a user makes per gauge. Everything else about drawing stays compiled into the style. |
| 4 | Style | `style_id`, `font_id` and 7 colour roles | A style record says how to draw and in which colours. The kind lives on the widget. |
| 5 | Bundle | `format: 2`. A Gauge refuses any other format, format 1 included, and shows its built-in layout. | The Console recompiles every layout from its saved document. |

Widgets may overlap, and the widget list is the paint order.

### Channel and widget fields

Each channel entry:

| Field | Required | Meaning |
| --- | --- | --- |
| `label` | Yes | Up to 15 printable ASCII characters |
| `signal` | Yes | The dictionary signal name |
| `source_unit` | Yes | The dictionary unit the conversion expects. If the dictionary carries the signal in another unit, the channel is `unavailable` and the gain is not applied. |
| `unit` | Yes | The display unit. It selects the unit text from the compiled table. |
| `gain`, `offset` | Yes | `display = gain × value + offset`. The Console writes them from its unit table. The Gauge has no unit logic. |
| `min`, `max`, `decimals` | Yes | The scale, in the display unit |
| `dirty_epsilon` | Yes | The smallest change, in the display unit, that repaints the widget |
| `warn_lo`, `warn_hi` | No | Warning thresholds, in the display unit. `columns` reads them from channel 0. |
| `target` | No | Draws a target marker on `dial` and `bar` |
| `origin` | No | Where the fill starts. Unset: 0 if the scale spans 0, otherwise the scale minimum. |

Each widget, beside kind, style index and bounds:

| Field | Used by | Meaning when unset |
| --- | --- | --- |
| `variant` | `dial`: 0 is a 270° sweep, 1 is a 180° sweep. `bar`: 0 horizontal, 1 vertical. | 0 |
| `flags` | `show_value`, `show_label`, `show_peak`, `show_level_bar` | Value and label shown, peak and level bar off |
| `param` | `strip`: window in seconds. `gforce`: trail length in samples. | Style default |
| `reference_run` | `xy`: up to 51 points in display units, built by the Console from a recorded session | No reference line is drawn |

### Illustrative records

Field names and encoding are the developer’s to choose. This shows the content only.

```json
{
  "format": 2,
  "styles": [
    {
      "style_id": "rounded_ring",
      "font_id": "nunito_800",
      "roles": {
        "background": "#000000", "foreground": "#FFFFFF", "accent": "#FA114F",
        "muted": "#A0A0A6", "warning": "#FFD60A",
        "track": "#370411", "accent2": "#A6FF00"
      }
    }
  ],
  "widget": {
    "kind": "dial", "style": 0, "bounds": [0, 0, 466, 466],
    "channels": [
      { "label": "BOOST", "signal": "map_kpa", "source_unit": "kPa",
        "unit": "bar", "gain": 0.01, "offset": -1.013,
        "min": -1, "max": 2, "decimals": 2, "dirty_epsilon": 0.01,
        "warn_hi": 1.8, "origin": 0 }
    ],
    "variant": 0, "flags": ["show_value", "show_label", "show_peak"]
  }
}
```

Boost in bar from `map_kpa` assumes a fixed atmosphere of 101.3 kPa. At 1,500 m it reads about 0.16 bar low. A boost signal calculated on the Hub from a barometric signal would fix that without changing the Gauge.

The 16-style limit now means 16 combinations of style and palette in one bundle. The full catalogue of 19 palettes lives in the Console, which writes only the ones a layout uses.

## The nine kinds

Each kind has the same parts in every style. The style decides how the indicator is drawn. The last column says what repaints when a value changes.

| Kind | Channels | Parts | Firmware state | Repaints on a value change |
| --- | --- | --- | --- | --- |
| `dial` | 1 | Track, warning band, indicator, zero mark, peak marker, target marker, ticks, tick numerals, value, label, unit | Peak hold | The arc end or needle, and the value text |
| `number` | 1 | Value, label, unit, secondary line, optional level bar | Peak hold | The value text, and the bar end if shown |
| `bar` | 1 | Track, warning band, indicator, origin mark, target marker, value, label | None | The bar end and the value text |
| `lamp` | 1, boolean | Shape, label | None | The shape |
| `dual` | 2 | Outer and inner track, outer and inner indicator, warning band, two values, two labels with colour dots | None | Each arc end and its value text |
| `columns` | 2 to 8 | A track and indicator per channel, mean line, highest-channel marker, channel numbers, value of the highest channel, label, spread | None | Each column top, the marker, the value text |
| `gforce` | 2 (lateral, longitudinal) | Rings at 0.5, 1.0 and 1.5 g, cross lines, peak envelope, trail, dot, value | Trail of 8 samples, peak envelope in 12 directions | The dot, the oldest and newest trail segment, the value text |
| `strip` | 1 | Zero line, grid lines, plot, end dot, peak marker, value, label, peak readout | History of 60 samples over the window | The plot area, once per sample period, not once per signal update |
| `xy` | 2 (x, y) | Axes, grid line, reference run, live trace, dot, value, label, axis end labels | 51 bins along the x axis, each holding the latest y value; a bin not refreshed for 10 s is cleared | The new trace segment and the dot |

### How each style draws the indicator

| `style_id` | `dial` and `dual` | `bar` and `columns` | `strip` and `xy` plot |
| --- | --- | --- | --- |
| `needle_dial` | Tapered needle over a tick scale, with a thin arc from origin to value. The sweep is 240°, so the end numerals clear the value below the hub. The label sits above the hub, between it and the top numerals. | Thin track, thin fill, pointer triangle | Line |
| `glow_arc` | Round-capped fill arc with a glow drawn as two wider arcs behind it | Round-capped fill with glow | Line with area fill |
| `rounded_ring` | Round-capped fill arc | Round-capped fill | Line with area fill |
| `flat_block` | Square-cut fill arc | Square-cut fill | Stepped line |
| `led_segments` | Arc segments at an 18 px pitch with 4 px gaps (54 on a full-face dial), lit up to the value | Blocks at a 12 px pitch with 4 px gaps, lit up to the value | Bars |
| `tick_scale` | 5 px radial ticks at a 10 px pitch (97 on a full-face dial), lit up to the value | 5 px ticks with 3 px gaps, lit up to the value | Line |
| `fine_line` | Slim fill arc on a hairline track | Thin track, thin fill | Line or stepped line |

**Small features have one size rule (D-106).** The panels are small: 466 px across 1.43 inches is 0.078 mm a pixel, and from a dashboard about 60 cm away the eye resolves about 2 px. So at any widget size a tick or a segment is at least 4 px wide and the gap between two is at least 3 px, and the count of ticks or segments is derived from the length available, never fixed per style. The pitches are in each style's `style.json`:

| Style | Along an arc's centre line | Along a bar's or a column's track |
| --- | --- | --- |
| `led_segments` | 18 px pitch, 4 px gap: 54 segments over a full-face dial's 270°, 36 over its 180°, 54 and 45 on dual's two rings | 12 px pitch, 4 px gap: 26 blocks on the 306 px bar, 16 on the vertical bar, 13 on a full-face column |
| `tick_scale` | 5 px ticks at a 10 px pitch: 97 over a full-face dial's 270°, 65 over its 180°, 98 and 81 on dual's rings | 5 px ticks with 3 px gaps (8 px pitch): 38 on the 306 px bar, 24 on the vertical bar, 20 on a full-face column |
| `needle_dial` | Minor ticks 4 px wide and 0.038 of the size long, major ticks 8 px and 0.077. Their counts are scale divisions, not texture, and stay fixed: 7 majors with 4 minors between on the 240° sweep, 5 on the 180° | Thin bars, no pattern |

A track's count is its length over the pitch, to the nearest whole number, at least one: the arc's centre line over its sweep, or the bar's or column's track. A tie, or a value within 1/1000 below one, goes up, so the Gauge's float and the generator's double round the same way. The count divides the track evenly from its start, so the zero mark and the warning band fall on a segment edge, and a smaller widget has fewer segments of the same size and gap. The indicator's end is rounded to the nearest segment or tick by the same rule.

## style.json

The shape from the original prompt is kept. Six things change.

| # | Change | Why |
| --- | --- | --- |
| 1 | `ref_size_px` is 466, not 200 | Every gauge was designed as a full-face widget. Ratios taken at 466 are exact. Ratios taken from a 200 px redraw would be guesses. |
| 2 | `roles` has 7 entries. `track` and `accent2` move out of `extra_roles`. | Both are used by every style. `track` is the unlit ring. `accent2` is the second series, the peak marker and the target marker. |
| 3 | Each palette adds `font_id`, `value_scale` and `face` (`dark` or `light`) | The value typeface belongs to the palette. `value_scale` evens out wide and narrow typefaces. `face` lets firmware treat light faces differently. |
| 4 | `kinds` has nine entries | See the kinds table. |
| 5 | `geometry` adds `inset_ratio`, `indicator_mode`, and one block per mode: `segments`, `tick_fill` or `needle` | The original shape could describe only a plain fill arc or a line needle. |
| 6 | Each kind adds `size_steps` | Widgets are resized. Fonts are drawn at fixed sizes. The spec must say what is dropped as a widget shrinks. |

`style.json` is the source. A generator turns it into the firmware’s style tables and the Console’s, and nobody edits those tables by hand. The file for `rounded_ring` exists at `schema/gauge_styles/rounded_ring/style.json` and is the reference for the shape. An excerpt:

```json
{
  "style_id": "rounded_ring",
  "angle_convention": "0 = 3 o'clock, clockwise",
  "palettes": [
    {
      "palette_id": "activity_rings", "face": "dark", "font_id": "nunito_800", "value_scale": 1.0,
      "roles": {
        "background": { "hex": "#000000", "rgb565": "0x0000" },
        "accent": { "hex": "#FA114F", "rgb565": "0xF889" },
        "track": { "hex": "#370411", "rgb565": "0x3022" }
      },
      "blends": {
        "warning_band": { "of": "warning 60% over track", "hex": "#AF820D", "rgb565": "0xAC01" }
      }
    }
  ],
  "type": {
    "value_font": { "source": "palette.font_id", "steps_px": [140, 84, 44], "glyphs": "0123456789.-+:", "tier": "T1" },
    "label_font": { "family": "Montserrat", "weight": 500, "steps_px": [34, 28, 24, 14], "tier": "T1" }
  },
  "kinds": {
    "dial": {
      "ref_size_px": 466,
      "ratio_base": "S = min(width, height), centred in bounds",
      "content_shape": [ { "circle": "drawn outline" }, { "keep_clear": "the open bottom" } ],
      "geometry": {
        "inset_ratio": 0.0215, "track_width_ratio": 0.086, "end_caps": "round", "indicator_mode": "fill_arc",
        "variants": {
          "0": { "sweep_start_deg": 135, "sweep_end_deg": 45, "label_cy": 0.27, "value_cy": 0.515 },
          "1": { "sweep_start_deg": 180, "sweep_end_deg": 0, "label_cy": 0.36, "value_cy": 0.575 }
        }
      },
      "draw_order": [
        { "part": "track", "color": "track" },
        { "part": "warning_band_hi / warning_band_lo", "color": "blend: warning 60% over track" },
        { "part": "indicator", "color": "accent; warning in the warning state" }
      ],
      "size_steps": [
        { "min_bounds_px": 380, "show": ["value", "label", "unit", "secondary", "peak_marker"] },
        { "min_bounds_px": 220, "show": ["value", "label", "peak_marker"] },
        { "min_bounds_px": 120, "show": ["value"] }
      ]
    }
  }
}
```

Nothing is T0. A style is compiled into the firmware, so every style needs at least T1. The tiers now separate two things: what is compiled per style (T1) and what the bundle carries (T2).

The mode blocks hold these fields:

- `segments`: `gap_px`, `arc_pitch_px`, `bar_pitch_px`, and `count_rule`, the size rule above in words.
- `tick_fill`: `width_px`, `arc_pitch_px`, `bar_pitch_px`, and `count_rule`.
- `needle`: `base_width_ratio`, `tip_width_ratio`, `tail_ratio`, `hub_ratio`, plus the `ticks` block from the original shape.

## Panel rules

Six rules from the original prompt are kept, three are changed, and the design gives way in three places.

| Rule in the original prompt | Status | What applies now | Why |
| --- | --- | --- | --- |
| Keep content 8 px inside the circle | Kept | Rings move from 6 px to 10 px inset. `glow_arc`’s ring sits a further 0.04 of the widget size in, so its outer glow is what ends 10 px from the edge. | The design gives way. The change is not visible at arm’s length. |
| RGB565, avoid gradients | Kept | All face gradients are flattened to one colour. This affects 7 palettes. | The design gives way. The gradients were subtle and would band. |
| Near-black backgrounds | Kept | Eight palettes with backgrounds between `#020803` and `#121212` snap to `#000000`. | The design gives way. On OLED the difference is invisible and true black is free. |
| Value changes repaint a small area | Kept | See the last column of the kinds table. | No change needed. |
| Labels are printable ASCII | Kept, plus one glyph | The degree sign (U+00B0) is added to the label font. | Temperature units need it. One glyph. |
| Main numbers at least 24 px tall | Kept | Main numbers are 95 to 165 px at full face. | The design exceeds it. |
| Background is true black | Changed | `background` is a palette role. 10 palettes are true black, 3 are dark colours, 6 are light. | Light faces (white-face tuner, chronograph, e-paper, ice, heritage, LCD) were chosen on purpose and are a known gauge tradition. |
| Static chrome must be dim | Changed | Applies to dark palettes: static parts use `muted` or `track`. Exempt: `needle_dial` scale and numerals, and all light faces. | On a needle dial the printed scale is the reading. On a light face the whole panel is lit, so wear is even across the face. |
| No whole-face repaint | Changed | Forbidden for effects that follow the value. Allowed when the state changes (value, warning, no data, unavailable, blocked). | A state change is rare, and warning must be visible in peripheral vision. The two rules conflicted as written. |

Light faces cost power and panel life, and glare at night. Each palette carries `face`. A view with a light-face palette is shown at 60 % of the Gauge's brightness level, so it stays dimmer than a dark face at every level, and the first palette of every style is dark. The level itself is one project setting, carried in the display bundle (D-101). There is no automatic night switch, because the Gauge has no ambient-light sensor.

Every part drawn at less than full opacity is listed in `style.json` as one blended colour against the part beneath it, so the acceptance check compares exact values. The draw order is fixed so that no part is blended twice.

Each kind publishes its `content_shape`: the outline of what it draws, as circles and rectangles in ratios of its bounds, per style. The Console checks it against the safe circle and the badge zone. A dial (both variants) and `dual` publish their circle with a `keep_clear` rectangle for the open bottom of the sweep: x 0.30 to 0.70 of the dial size, from 0.86 down (0.90 for the 180° dial). Nothing is drawn there in any state, so the degraded badge can sit in it. A full-face `gforce` plot is 0.24 of the size per g, centred 0.448 of the size down, so its 1.5 g ring is 0.36 of the size in radius; its reading is centred at 0.86, below the plot and above the badge's zone (D-106). The firmware does not read content shapes.

### Drawing beyond the listed primitives

Four styles and three kinds need more than arc, bar, scale, line, label and rectangle. Each has a cheaper fallback, listed in that style’s `NOTES.md`.

| Need | Used by | Fallback if too costly |
| --- | --- | --- |
| Arc drawn as N separate segments | `led_segments` | None. It defines the style. |
| Radial ticks with a different colour up to the value | `tick_scale` | None. It defines the style. |
| Filled triangle or quad for a tapered needle, pointers and markers | `needle_dial`, all markers | A constant-width line for the needle. Small rectangles for markers. |
| A glow built from two wider arcs behind the indicator, in listed blended colours | `glow_arc` | Drop the glow. The style then matches `rounded_ring` with a thinner ring. |
| Polyline, solid and dashed | `strip`, `xy`, `gforce` | Dots in place of dashes |

## States

The states are the Gauge firmware’s own. The design draws them and adds no timeouts. A stale value is a failure, not a value: the last reading is never shown, in any colour.

| State | When the firmware enters it | What the design shows |
| --- | --- | --- |
| `value` | A fresh value has arrived | The indicator runs from the origin to the value. |
| `value`, warning | The value is beyond `warn_lo` or `warn_hi`. It clears after the value returns inside by 2% of the scale span. | Indicator and value text switch to the `warning` role. A band at the outer edge blinks at 2 Hz for 3 s and then stays lit. |
| `value`, over range | The value is beyond a scale end | The indicator stops at the end. A chevron in `foreground` sits just past it. The value text shows the true number. |
| `no_data` | The signal resolved, but its data is older than its group allows, has not arrived yet, or is the failure sentinel | The indicator is removed. The value shows `---` in `muted`. The track, the label and the peak marker stay. |
| `unavailable` | The dictionary lacks the signal, or carries it in another unit than `source_unit` | The track, indicator and value are removed. One diagonal line in `muted` crosses the widget. The label stays. |
| `blocked` | The Gauge has no dictionary it may render from | Only the track and other static chrome, which includes `needle_dial`'s printed scale and its numerals (they belong to the face, not to a reading). No other text. |

Rules for particular kinds:

- **`dual` and `columns`:** each channel has its own state. A missing column shows an empty track and a dash in place of its number.
- **`gforce` and `xy`:** the widget is `no_data` if either channel is. The dot, the trail and the live trace are removed. The peak envelope and the reference run stay, because they are records, not readings.
- **`strip`:** plotted samples stay and keep scrolling. A sample taken during `no_data` is a gap. There is no end dot.
- **`gforce`:** has no warning state.
- **Single-hue palettes** (`lcd_retro`, where `warning` equals `foreground`): in the warning state the value is drawn inverted, as `background` text on a `foreground` box.
- **Warning band on the scale:** the part of the scale beyond a threshold is drawn in a blended colour, `warning` at 60% over `track`. It is static.
- **Peak hold:** local to the Gauge and never stored. It resets from the “Reset peaks” menu item and at power-on. It survives a view change.

Two overlays can appear at the bottom of the face. The degraded badge is 32 px across, centred at (233, 439), drawn last, and may appear on any layout. The built-in-layout notice is 24 px text above it and appears only on the built-in layout. Three full-screen states are drawn once, independent of style: waiting for vehicle, dictionary updating, and incompatible.

The Console checks each widget’s content shape, not its bounds, against the safe circle. A content shape is the outer edge of what a kind draws. It is defined per style in `style.json`, so a full-face dial, whose ring ends at 223 px, passes.

The 2% hysteresis and the blink timing are compiled defaults (T1). The thresholds are per channel (T2). Freshness is the dictionary’s, per acquisition group.

## Fonts

The value typeface carries much of each palette’s character, so the design asks for 19 value faces. Labels and units give way to one family, Montserrat, in every palette.

**Value fonts.** Each is a TrueType subset of the 14 value characters only (`0123456789.-+:`), plus at most two glyphs of its no-data form (below), drawn on the Gauge at three sizes: 140, 84 and 44 px (D-102). A build option draws compiled bitmaps instead, for `rounded_ring`'s four faces, and that image reports only those four as supported. A widget uses the largest size that fits its `value_pos.height_ratio` times `value_scale`. Letters next to a value, such as `g` or `rpm`, are drawn in the label font. The Gauge does no text shaping, so what a shaper does to value text is built into each subset when `tools/fonts` generates it, with HarfBuzz as the oracle, the shaper the golden images' Chromium uses (D-106). A subset keeps the face's pair kerning. A sign is always followed by a digit, so a face that gives `-` or `+` another glyph there maps the sign to it: Inter's raised minus and plus. The no-data text `---` is shaped whole, and each face has its own no-data form, which the renderer draws in place of `---`. A glyph the form needs that no value glyph reaches is mapped to a private-use code point from U+E000. Five faces need a form: Barlow Condensed and Manrope join two dashes into one long dash, JetBrains Mono joins all three, and Inter keeps three plain hyphens, which `-` no longer reaches. The other 14 faces draw `---` as written. The generator checks every subset: drawn unshaped, each pair of neighbouring value letters and the no-data form give the same glyphs and advances as HarfBuzz gives the published face. The bitmap option carries the same forms for its four faces. `:` is not a value character, so its contextual forms, such as Inter's raised colon between figures, are not built in. The Console's preview draws the published faces, and the browser shapes them.

**Numerals.** `needle_dial`'s printed scale numbers its ticks in the palette's value face too, by the same TrueType path, so each palette's scale has its face's character (D-106). They have their own steps, `type.numeral_font` in its `style.json`: 40, 32, 24 and 18 px, the largest not above `numeral_h_ratio` (0.086) times the dial's size times `value_scale`. A full-face dial draws them at 40 px, `white_face_tuner`'s wide Russo One at 32, a 220 px dial at 18. They use the digits and the minus, which every value subset holds. The bitmap build option compiles only the value steps, so it draws numerals in the label font at the label step, as it draws an absent value face in another.

| Palette | `font_id` | Palette | `font_id` |
| --- | --- | --- | --- |
| `motorsport_classic` | `barlow_condensed_600` | `e_paper` | `space_grotesk_600` |
| `flieger` | `oswald_500` | `heritage_livery` | `bebas_neue_400` |
| `chronograph` | `jost_500` | `rally_led` | `teko_600` |
| `white_face_tuner` | `russo_one_400` | `carbon_race` | `saira_condensed_700` |
| `neon_grid` | `orbitron_600` | `lcd_retro` | `share_tech_mono_400` |
| `synthwave` | `audiowide_400` | `amber_night` | `saira_condensed_600` |
| `activity_rings` | `nunito_800` | `hud` | `chakra_petch_600` |
| `soft_slate` | `outfit_500` | `stealth` | `inter_300` |
| `ice` | `manrope_700` | `blueprint` | `jetbrains_mono_500` |
| `infograph` | `inter_600` |  |  |

All 19 faces come from Google Fonts under the OFL. Five declare a Reserved Font Name: Russo One, Orbitron, Audiowide, Saira Condensed and Share Tech Mono. A subset or bitmap made from them may not carry that name, so every one of the firmware's subsets is named by its `ValueFont` number, `OBDuck Value 08` and so on, keeping its copyright and licence records, and nothing the firmware or the Console shows calls a converted face by its reserved name.

The canvas draws two values larger than 140 px: the gear digit and the intake-temperature number, both near 200 px. They are drawn at 140 px. TrueType could draw 200 px at no flash cost, and is deferred.

**Label font.** Montserrat at 14 and 24 px is already built in. The design adds 28 and 34 px, with printable ASCII plus the degree sign. At full face, labels are 28 px and secondary readouts are 34 px.

**Cost, measured on the board** (`rollout/execution/gv6-font-spike.md`). All 19 TrueType subsets take 43 KB of flash, and Tiny TTF's code 17 KB. A cached 140 px value draws in 6.4 ms. The first draw of each size rasterises its glyphs, about 21 ms at 140 px, and the caches take about 137 KB of PSRAM per face at three sizes. A numeral size is a font of its own, made and warmed the first time a needle dial draws at it. Every palette keeps its face. Raw 4 bpp bitmaps of all 19 faces would take about 1 MB of flash; 4 bpp RLE bitmaps missed the 20 ms frame.

## Deliverables and acceptance

The designer produces one directory per style, `styles/<style_id>/`, with the same four files as the original prompt. The contents change as follows.

| Path | Contents |
| --- | --- |
| `schema/gauge_styles/<style_id>/style.json` | The source for one style: palettes with RGB565 values and blended colours, fonts, all nine kinds, states and overlays. |
| `schema/gauge_styles/<style_id>/kinds/<kind>.svg` | Nine vector references at 466 px in the default palette. Each element’s `id` is its part name. Literal hex fills, live text, no filters. |
| `schema/gauge_styles/<style_id>/renders/*.png` | Golden images at exactly 466 × 466. Eight states per kind in the default palette, plus the variants, the two overlays, and one `value-mid` image per kind for each other palette. |
| `schema/gauge_styles/<style_id>/renders/index.json` | Kind, state, bounds, values, variant, flags and palette for every image. |
| `schema/gauge_styles/<style_id>/NOTES.md` | One page: what is essential, what may be dropped, and where the panel rules changed the drawing. |
| `schema/gauge_styles/_system/` | The three full-screen states, as SVG and PNG, with `system.json`. |
| `schema/gauge_styles/index.json` | The styles generated so far and those pending. |
| `schema/gauge_catalogue/` | `types.json`, `design_rules.json`, `EDITOR_NOTES.md`, `screens/` and `thumbs/`. |
| `tools/gauge_gen/` | The generator. Golden images are rebuilt from it and never edited by hand. |

The golden state names are `value-low`, `value-mid`, `value-high`, `warning`, `over-range`, `no_data`, `unavailable` and `blocked`. Recipes have no directory of their own. The catalogue’s example screens and thumbnails cover them.

### Acceptance

Golden images are drawn by a browser and will not match LVGL pixel for pixel. An implementation passes when:

- **Geometry:** every part’s centre, radius, angle and thickness is within 2 px of the golden image at 466 px.
- **Colour:** every part uses the RGB565 value listed for its role.
- **Text:** the right font and size step is used and the text is centred on the stated position. Glyph edges are not compared.
- **States:** each of the eight golden states is distinguishable from the others in a 466 px screenshot without reading the text.
- **Console and firmware:** the two agree with each other under the same rules.

### Order of work

The implementation order is [`../rollout/execution/04-gauge-v2.md`](../rollout/execution/04-gauge-v2.md).

## Settled questions

| Question | Answer |
| --- | --- |
| Font budget | All 19 value faces fit, as TrueType subsets of 43 KB in all. |
| Run-time font scaling | Value fonts are TrueType, drawn on the Gauge (D-102). The spec keeps the three sizes; larger sizes are deferred. |
| Filled shapes | Triangles and quads are available. The tapered needle and all markers stay as designed. |
| History memory | Under 1 KB per widget, reserved at boot for every widget, so history survives a swipe. |
| Reference run | Built by the Console from a recorded session and carried in the bundle. |
| Peak hold reset | From the menu and at power-on. Not on a view change, and not by a long press, which opens the menu. |
| Channel limit | 8 per widget, 16 per view. |
| Light faces | Shown at 60 % of the Gauge's brightness level. No automatic night switch. |
| Strip sample period | 2 samples per second over a 30 s window by default. `param` sets the window. |
| Console fonts | The Console ships the same font files, each with its licence file. The same files feed the firmware’s font converter. |
| Displays | Two round panels, 1.43 inch and 1.75 inch, both 466 × 466. The 1.43 inch panel sets the legibility floor. |
| Units | The Console writes a gain and offset per channel. `source_unit` guards the conversion. The Hub does not broadcast per unit. |
