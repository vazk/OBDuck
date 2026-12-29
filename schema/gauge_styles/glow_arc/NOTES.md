# glow_arc: notes

A round-capped arc with a soft glow, for a neon look after dark.

## Essential to the style

- The two glow layers behind the indicator of dial, dual and bar.
- Round caps.
- A wide display typeface for the value.

## May be dropped if it costs too much

- `zero_mark` and `target_marker`. The origin is still clear from where the fill or the value arc starts.
- `peak_envelope` and `halo` on `gforce`.
- `divider` between the two `dual` values.
- The `secondary` line (peak readout), where the style draws one.
- The glow layers. Without them the style matches `rounded_ring` with a thinner ring.
- `plot_fill` under the `strip` line.

## Rules that are easy to miss

- **Origin.** The indicator runs from the origin to the value, not from the scale minimum.
- **Warning bands are static.** They are drawn only when the channel has a threshold.
- **Blends.** Every blended colour is listed per palette in `style.json`, against the part beneath it. No part is blended twice.
- **`gforce` and `lamp`** take no thresholds and have no warning state.
- **`dual` and `columns`** hold one state per channel.
- **Glow order.** The glow layers are drawn first, then the track, then the indicator, so the glow shows only outside the ring and is blended against the background alone.

## Sizes

Fonts are bitmaps at fixed steps: 140, 84 and 44 px for values, 34, 28, 24 and 14 px for labels. A widget takes the largest step not above its target height, and the smallest if none fits. Values that the canvas drew near 200 px are 140 px here until the run-time font test.

## Where the panel rules changed the drawing

- The outer glow sits 10 px from the edge, and the ring 29 px.
- The glow is two wider arcs in fixed blended colours, not a blur.
- The ring sits 0.04 of the size further in than the other styles' rings, so its outer glow ends where theirs do, inside the safe circle.
- neon_grid and synthwave lost their background gradients; neon_grid is true black.
- synthwave: warning is now gold and accent2 is cyan, so warning differs from the pink accent.
- The g-force plot is 0.24 of the size per g, not 0.223, and its reading sits at 0.86, not 0.83: the plot is larger, and the reading stays below it and above the degraded badge.

## Content shapes and overlays

Each kind lists its drawn extent in `style.json` as `content_shape`. The Console checks those shapes against the safe circle, so a full-face dial passes. A dial and a dual name `keep_clear`, the open bottom of their sweep, where they draw nothing: the degraded badge sits there on a full-face dial without touching it.
The degraded badge is 32 px across at `(233, 439)` and is drawn last. The built-in-layout notice is 24 px text above it and appears only on the built-in layout.

## Golden images

86 images, listed in `renders/index.json` with kind, state, bounds, values and palette. Pixels outside the circle are `#202020` and are not compared. The first palette has every state. Each other palette has one image per kind.
