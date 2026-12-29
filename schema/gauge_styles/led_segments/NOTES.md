# led_segments: notes

Rows of discrete blocks that light up; built to be read at a glance.

## Essential to the style

- Segments at an 18 px pitch along the arc, 54 over a full-face dial's 270 degrees, with a 4 px gap; the count follows the arc's length.
- The indicator ends on a segment edge: the value is rounded to the nearest segment.
- Bars and columns use the same blocks: a 12 px pitch with a 4 px gap.

## May be dropped if it costs too much

- `zero_mark` and `target_marker`. The origin is still clear from where the fill or the value arc starts.
- `peak_envelope` and `halo` on `gforce`.
- `divider` between the two `dual` values.
- The `secondary` line (peak readout), where the style draws one.

## Rules that are easy to miss

- **Origin.** The indicator runs from the origin to the value, not from the scale minimum.
- **Warning bands are static.** They are drawn only when the channel has a threshold.
- **Blends.** Every blended colour is listed per palette in `style.json`, against the part beneath it. No part is blended twice.
- **`gforce` and `lamp`** take no thresholds and have no warning state.
- **`dual` and `columns`** hold one state per channel.
- **Counts.** A track holds as many segments or ticks as its length allows at the style's pitch, never a fixed number (`count_rule` in `style.json`): the arc's centre line over its sweep, a bar's or a column's track. A smaller widget has fewer, of the same size and gap, and each of dual's rings counts its own.
- **Snapping.** Arc and bar ends are rounded to the nearest segment or tick (a tie, or within 1/1000 below one, going up), and patterns are aligned to the start of the track.
- **Single-hue palettes** draw the warning value inverted: `background` text on a `foreground` box named `value_box`.

## Sizes

Fonts are bitmaps at fixed steps: 140, 84 and 44 px for values, 34, 28, 24 and 14 px for labels. A widget takes the largest step not above its target height, and the smallest if none fits. Values that the canvas drew near 200 px are 140 px here until the run-time font test.

## Where the panel rules changed the drawing

- Rings and scales sit 10 px from the edge.
- rally_led has the style's pitch, not its own 27 segments: segments are counted from the arc's length, so every palette and every size has the same segment and gap.
- The gaps are 4 px, not 3, and a bar or column has as many blocks as its length holds at 12 px (16 on the vertical bar, not 26), to be seen on the 1.43 inch panel.
- carbon_race is upright: Saira Condensed has no italic.
- lcd_retro is single-hue, so its warning state inverts the value.
- The g-force plot is 0.24 of the size per g, not 0.223, and its reading sits at 0.86, not 0.83: the plot is larger, and the reading stays below it and above the degraded badge.

## Content shapes and overlays

Each kind lists its drawn extent in `style.json` as `content_shape`. The Console checks those shapes against the safe circle, so a full-face dial passes. A dial and a dual name `keep_clear`, the open bottom of their sweep, where they draw nothing: the degraded badge sits there on a full-face dial without touching it.
The degraded badge is 32 px across at `(233, 439)` and is drawn last. The built-in-layout notice is 24 px text above it and appears only on the built-in layout.

## Golden images

102 images, listed in `renders/index.json` with kind, state, bounds, values and palette. Pixels outside the circle are `#202020` and are not compared. The first palette has every state. Each other palette has one image per kind.
