# needle_dial: notes

A printed tick scale with numerals and a tapered needle; the classic pod gauge, and the best style for reading rate of change.

## Essential to the style

- The tapered needle and its hub.
- The dial sweeps 240 degrees, not 270, so the end numerals clear the value. Four numerals on that sweep, three on the 180 degree sweep.
- The value sits below the hub, so the needle never crosses it.
- The label sits above the hub, centred between it and the top numerals, clear of both.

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
- **Needle.** It is removed in `no_data` and `unavailable`; the hub stays in `no_data` and `blocked`. Numerals above 1,000 are shown in thousands.

## Sizes

Fonts are bitmaps at fixed steps: 140, 84 and 44 px for values, 34, 28, 24 and 14 px for labels. A widget takes the largest step not above its target height, and the smallest if none fits. Values that the canvas drew near 200 px are 140 px here until the run-time font test.

## Where the panel rules changed the drawing

- Rings and scales sit 10 px from the edge.
- The bezel ring on chronograph and white_face_tuner is dropped.
- Every palette now draws the thin value arc.
- The ticks are 4 px (minor) and 8 px (major) wide, not 3 and 7, and about 2 px longer, to be seen on the 1.43 inch panel.
- The numerals are in the palette's value face, about 40 px at full size, not 34 px Montserrat: the label font has no larger step, and the face gives each palette's scale its character.
- motorsport_classic and white_face_tuner use the same red for accent and warning: the warning state shows in the value text and the edge band, not in the needle.
- The g-force plot is 0.24 of the size per g, not 0.223, and its reading sits at 0.86, not 0.83: the plot is larger, and the reading stays below it and above the degraded badge.

## Content shapes and overlays

Each kind lists its drawn extent in `style.json` as `content_shape`. The Console checks those shapes against the safe circle, so a full-face dial passes. A dial and a dual name `keep_clear`, the open bottom of their sweep, where they draw nothing: the degraded badge sits there on a full-face dial without touching it.
The degraded badge is 32 px across at `(233, 439)` and is drawn last. The built-in-layout notice is 24 px text above it and appears only on the built-in layout.

## Golden images

104 images, listed in `renders/index.json` with kind, state, bounds, values and palette. Pixels outside the circle are `#202020` and are not compared. The first palette has every state. Each other palette has one image per kind.
