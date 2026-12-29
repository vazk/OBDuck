# Editor notes: the gauge designer

These notes describe behaviour only. Field names follow `types.json`, `design_rules.json` and the example screens.

## The basic flow

The owner's model of configuring a gauge has three steps, and the designer follows them in this order.

1. **Style, gauge type and palette.** Picking a type creates its widgets with the flags and slots from `types.json`, where "Adding and replacing a gauge" says.
2. **Measurement.** Each channel lists the dictionary signals whose unit matches the channel's `dictionary_unit`. The dictionary knows units, not quantities: `quantity` exists only in the catalogue, to group unit options. `pressure_boost` and `pressure_fluid` both list every `kPa` signal, and differ only in the offset of the unit the user picks. Signals marked `proposed` are listed under a separate heading, "Not in this dictionary", with the note that the gauge will show `unavailable` until the dictionary carries them.
3. **Unit.** The list comes from `units` in `types.json` for the channel's quantity. If the quantity has one unit, the step is hidden.

Choosing a unit writes the channel's `source_unit`, `unit`, `gain` and `offset`, and loads that unit's preset: scale, decimals, `dirty_epsilon`, thresholds, target and origin. If the user had edited any of those, the editor asks before replacing them.

A preset can hold fields the kind does not take. The editor fills only the ones it does: `origin` and `target` on `dial`, `bar` and `dual`, and thresholds on every kind except `lamp` and `gforce`. A preset is offered only on a channel of its own quantity.

A `lamp` channel is a signal and a label. It has no unit step, and its numeric fields are written as unset.

On `columns`, the unit, scale and thresholds are set once and written to every channel. Thresholds go on channel 0.

## Adding and replacing a gauge

One gauge type per screen by default. A type, or a kind in Custom, acts on the view and the selection.

- **A click.** The type replaces every gauge of the view. It goes at its default size, centred, in the style the library shows. On an empty view the type is simply placed there.
- **A click with one gauge selected, on a view of several.** The type replaces that gauge: every widget of a predefined gauge, or the one selected widget. The new gauge takes the replaced gauge's area, scaled to the new type's slots, and its style record. A lamp keeps its default size inside that area. A gauge below its minimum size is raised to it. A gauge that would leave the safe circle is shrunk about its centre, down to its minimum, then moved toward the panel's centre. If the selected gauge is the only one on the view, the click replaces the whole view.
- **"+ Add to screen", or Shift+click.** Each entry has a small "+ Add" button. It adds the type alongside the view's gauges, whatever is selected. On an empty view the type goes at its default size, centred. Otherwise it goes in the largest free area, the type's default shape scaled, that keeps its content shapes inside the safe circle and at least `min_gap_px` from every other widget's content shapes and from the degraded-badge zone. If no area fits down to the minimum size, it goes at its default size, centred, with the overlap warning.
- **Several gauges selected, but not all.** A click does nothing, and the editor asks the user to select one gauge, or to press Esc and click to replace the whole view.
- **Channels carried over.** When a type replaces gauges, each channel of the new gauge, in order, takes the measurement, unit and label of the first replaced channel of the same quantity. If none matches, it takes the first replaced channel it accepts. The replaced channels are taken gauge by gauge, in layer order. A predefined channel accepts the other quantities of its dictionary unit (`pressure_boost` and `pressure_fluid`). A custom channel accepts any quantity of its value type, except a `columns` channel. A replaced channel is carried once. The unit is kept when the new channel's quantity has it, and the scale is the new channel's preset in that unit. A channel with nothing to carry keeps the type's own. On `columns` every channel then takes channel 0's unit.

Each entry's tooltip, and the note under the palette, say which of these a click does now. A replacement is one undo step, and the new gauge is selected. Esc, or a click beside the gauges, clears the selection.

## Screens

A layout holds up to 8 screens (views), one swipe page each. The editor shows them side by side, in swipe order. The selected screen is drawn full size in the centre and is the one edited. Its nearest neighbours are drawn smaller on either side, as many as fit, and a count stands for the ones beyond them. A click on a neighbour, or on the count, selects that screen. PageUp and PageDown select the previous and next screen. "+" after the last screen adds an empty one and selects it, and is disabled at the limit.

Each screen has a menu, opened by a right-click on its neighbour or on the empty part of the selected screen's face, or by the "⋯" button under the selected screen. It renames the screen (in Properties) or deletes it, asking first when the screen holds a gauge. With nothing selected, Properties shows the screen's name and a delete button too. A layout keeps at least one screen.

## Sample screens

"Sample screens" loads one of the catalogue's screens, in its style or restyled into another style's dark default palette. The screens name each widget's type in `type_ref`; the editor works out which widgets form one gauge from the types' recipes. A widget of a type built as one widget is a gauge of its own. The widgets that one placement of a recipe builds, each at its slot of one area, are one gauge, with the recipe's channel mapping. A widget must be what its recipe item builds: the same kind, variant, flags and param. So a loaded sample is made of predefined gauges, not customised widgets. A widget that no recipe places stays customised.

Every sample loads with no block and no warning in every style. The one exception is `tick_scale`, whose single-hue palettes earn the xy pull's reference run a warning.

## Two modes

- **Predefined type.** The user edits only the measurement, unit, label, scale and thresholds. Geometry, flags and slots stay as the type defines them. The inspector shows them read-only, with the note "Fixed by the gauge type — Customise to change".
- **Custom.** The user starts from a blank view and adds kinds from the toolbox, or presses "Customise" on a predefined gauge. Customise turns the type's widgets into ordinary widgets: each can be moved, resized and given any field that `adjustable_by_kind` allows. `type_ref` is kept so the origin stays traceable. Undo is the only way back.

## Preview states

A state control sits above the preview. It applies to the selected widget, or to the whole view when nothing is selected.

- `value`, with a slider from below the scale minimum to above the maximum. This shows normal, warning and over-range.
- `no_data`, `unavailable` and `blocked`.
- A toggle for the degraded badge, and one for the built-in-layout notice.

Before install, the editor shows a strip with the view in every state side by side: value mid, warning, over-range, `no_data`, `unavailable`, `blocked`. The Install button is enabled once that strip has been shown for each view.

## Counters

With nothing selected, Properties shows the counters: screens (n of 8) and style records (n of 16) for the layout, and components, that is widgets (n of 8), and channels (n of 16) for the screen. A counter turns to the warning colour at its limit. An action that would pass a limit is blocked, and the message names the limit.

A signal bound to two widgets counts as two channels. The rim-ring recipe uses three.

## Block or warn

| The editor blocks | The editor warns |
| --- | --- |
| A content shape that leaves the safe circle. The shapes come from the style's `style.json`; the bounds rectangle is not checked. | An overlap that is not on the allowed list |
| A widget below its type's minimum size | A gap under 6 px between content shapes |
| Any limit exceeded | A light palette: night glare, and the firmware caps brightness |
| A label with non-ASCII characters or more than 15 characters | A palette borrowed from another style |
| A scale with min not below max | A proposed signal: the gauge will show `unavailable` |
| A scale whose widest value needs more than 5 characters | A widget smaller than its type draws it: the parts that are dropped are listed |
| A threshold, target or origin outside the scale | `dual` or an `xy` reference run in a single-hue palette |
| | A content shape inside the degraded-badge zone. The badge is drawn on top. |
| `columns` channels of different quantity or unit | |

The size a type draws a widget at is its slot of the gauge's area, for a widget of a predefined gauge, so such a widget never warns about its size step: a quad split's cells drop the unit by design. A customised widget is compared with its slot at the type's default size, and a custom widget with its kind's largest size step.

A dial's and a dual's content shape is a circle with a `keep_clear` rectangle: the open bottom of the sweep, where nothing is drawn. A shape wholly inside that rectangle does not touch the dial, so the degraded badge on a full-face dial is not a warning.

The issues are listed as plain text. The user can select it and copy it (Cmd+C). Each row about a gauge has a small select button that selects that gauge. A click on the text does not change the selection, so the user can drag across it to select it.

## Changing the style or palette

The library's style and palette, and the inspector's, show the selected gauge's and act on the selection. With nothing selected, the library's show the style that new gauges take.

- **A gauge selected.** The change goes to the style record the gauge points to.
- **Nothing selected.** The change restyles every gauge in the view, in one undo step, and new gauges take it. A record that only this view uses is changed. Widgets whose record another view also uses are pointed at a record in the new style, so the other view keeps its look.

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

Both displays are round and 466 × 466: 1.43 inch and 1.75 inch. One layout serves both. The preview has a physical-size toggle for the two, "Target size" in Properties with nothing selected: 1.75 inch draws the screen at 466 px, and 1.43 inch draws it smaller in proportion, so the user can judge legibility on the smaller panel. When the window leaves less room, both are drawn at the room there is. The toggle changes only the preview, never the layout.
