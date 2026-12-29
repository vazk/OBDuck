# tick_scale: notes

The arc is a dense fan of radial ticks in one hue; ticks up to the value are lit.

## Essential to the style

- Ticks 5 px wide at a 10 px pitch along the arc, 97 over a full-face dial's 270 degrees; 5 px with 3 px gaps along a bar or column. The count follows the length.
- Unlit ticks stay visible in the track colour.
- One hue per palette.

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

## Sizes

Fonts are bitmaps at fixed steps: 140, 84 and 44 px for values, 34, 28, 24 and 14 px for labels. A widget takes the largest step not above its target height, and the smallest if none fits. Values that the canvas drew near 200 px are 140 px here until the run-time font test.

## Where the panel rules changed the drawing

- Rings and scales sit 10 px from the edge.
- Both palettes are true black.
- The ticks are 5 px with gaps of 3 px or more, not 135 ticks of 3 px with 3.5 px gaps over 270 degrees (and 0.2 px on the vertical bar), to be seen on the 1.43 inch panel.
- accent2 differs from accent only in lightness, so dual and the xy reference run are weak in this style.
- The g-force plot is 0.24 of the size per g, not 0.223, and its reading sits at 0.86, not 0.83: the plot is larger, and the reading stays below it and above the degraded badge.

## Content shapes and overlays

Each kind lists its drawn extent in `style.json` as `content_shape`. The Console checks those shapes against the safe circle, so a full-face dial passes. A dial and a dual name `keep_clear`, the open bottom of their sweep, where they draw nothing: the degraded badge sits there on a full-face dial without touching it.
The degraded badge is 32 px across at `(233, 439)` and is drawn last. The built-in-layout notice is 24 px text above it and appears only on the built-in layout.

## Golden images

86 images, listed in `renders/index.json` with kind, state, bounds, values and palette. Pixels outside the circle are `#202020` and are not compared. The first palette has every state. Each other palette has one image per kind.
