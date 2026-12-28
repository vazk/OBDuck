# Editor notes: the gauge designer

These notes describe behaviour only. Field names follow `types.json`, `design_rules.json` and the example screens.

## The basic flow

The owner's model of configuring a gauge has three steps, and the designer follows them in this order.

1. **Style, gauge type and palette.** Picking a type creates its widgets at the default size, with the flags and slots from `types.json`.
2. **Measurement.** Each channel lists the dictionary signals whose unit matches the channel's `dictionary_unit`. The dictionary knows units, not quantities: `quantity` exists only in the catalogue, to group unit options. `pressure_boost` and `pressure_fluid` both list every `kPa` signal, and differ only in the offset of the unit the user picks. Signals marked `proposed` are listed under a separate heading, "Not in this dictionary", with the note that the gauge will show `unavailable` until the dictionary carries them.
3. **Unit.** The list comes from `units` in `types.json` for the channel's quantity. If the quantity has one unit, the step is hidden.

Choosing a unit writes the channel's `source_unit`, `unit`, `gain` and `offset`, and loads that unit's preset: scale, decimals, `dirty_epsilon`, thresholds, target and origin. If the user had edited any of those, the editor asks before replacing them.

A preset can hold fields the kind does not take. The editor fills only the ones it does: `origin` and `target` on `dial`, `bar` and `dual`, and thresholds on every kind except `lamp` and `gforce`. A preset is offered only on a channel of its own quantity.

A `lamp` channel is a signal and a label. It has no unit step, and its numeric fields are written as unset.

On `columns`, the unit, scale and thresholds are set once and written to every channel. Thresholds go on channel 0.

## Two modes

- **Predefined type.** The user edits only the measurement, unit, label, scale and thresholds. Geometry, flags and slots stay as the type defines them.
- **Custom.** The user starts from a blank view and adds kinds from the toolbox, or presses "Customise" on a predefined gauge. Customise turns the type's widgets into ordinary widgets: each can be moved, resized and given any field that `adjustable_by_kind` allows. `type_ref` is kept so the origin stays traceable. Undo is the only way back.

## Preview states

A state control sits above the preview. It applies to the selected widget, or to the whole view when nothing is selected.

- `value`, with a slider from below the scale minimum to above the maximum. This shows normal, warning and over-range.
- `no_data`, `unavailable` and `blocked`.
- A toggle for the degraded badge, and one for the built-in-layout notice.

Before install, the editor shows a strip with the view in every state side by side: value mid, warning, over-range, `no_data`, `unavailable`, `blocked`. The Install button is enabled once that strip has been shown for each view.

## Counters

The view header shows widgets (n of 8) and channels (n of 16). The bundle header shows views (n of 8) and style records (n of 16). A counter turns to the warning colour at its limit. An action that would pass a limit is blocked, and the message names the limit.

A signal bound to two widgets counts as two channels. The rim-ring recipe uses three.

## Block or warn

| The editor blocks | The editor warns |
| --- | --- |
| A content shape that leaves the safe circle. The shapes come from the style's `style.json`; the bounds rectangle is not checked. | An overlap that is not on the allowed list |
| A widget below its type's minimum size | A gap under 6 px between content shapes |
| Any limit exceeded | A light palette: night glare, and the firmware caps brightness |
| A label with non-ASCII characters or more than 15 characters | A palette borrowed from another style |
| A scale with min not below max | A proposed signal: the gauge will show `unavailable` |
| A scale whose widest value needs more than 5 characters | A widget between size steps: the parts that are dropped are listed |
| A threshold, target or origin outside the scale | `dual` or an `xy` reference run in a single-hue palette |
| | A content shape inside the degraded-badge zone. The badge is drawn on top. |
| `columns` channels of different quantity or unit | |

## Changing the style or palette

A style record is shared by every widget that points to it, so a change redraws all of them. "Apply to this gauge only" creates a new style record, which counts against the 16.

No widget field is changed or deleted by a style or palette change. A field the new style does not draw is kept and shown as inactive. If the new style has a larger minimum size, widgets that are now too small are flagged. They are not resized.

## The xy reference run

1. The user opens "Reference run" on an `xy` widget and picks a recorded session.
2. The Console proposes a time range: the longest stretch where the x signal rises without falling. The user can adjust it.
3. The Console resamples that range to at most 51 points, evenly spaced across the widget's x scale, in the display units of both channels.
4. The preview draws the run as a dashed line. The run is stored in the widget.

If the user later changes a unit or a scale, the Console rebuilds the run from the session. It does not convert the stored points. With no run attached, the widget draws no reference line.

## Overlays

The degraded badge can appear on any layout. It is 32 px across at the bottom of the face and is drawn last. The built-in-layout notice appears only on the built-in layout, so user layouts do not reserve room for it.

## The two displays

Both displays are round and 466 × 466: 1.43 inch and 1.75 inch. One layout serves both. The preview has a physical-size toggle for the two, so the user can judge legibility on the smaller panel.
