# Editor notes: the gauge designer

These notes describe behaviour only. Field names follow `types.json`, `design_rules.json` and the example screens.

## The basic flow

The owner's model of configuring a gauge has three steps, and the designer follows them in this order.

1. **Look and gauge type.** The layout's look (style and palette) is set in the Design column's Look group, and every gauge on every screen has it ("One style and one palette"). Picking a type creates its widgets with the flags and slots from `types.json`, as "Adding and replacing a gauge" says.
2. **Measurement.** Each channel lists the dictionary signals whose unit matches the channel's `dictionary_unit`. The dictionary knows units, not quantities: `quantity` exists only in the catalogue, to group unit options. `pressure_boost` and `pressure_fluid` both list every `kPa` signal, and differ only in the offset of the unit the user picks. Signals marked `proposed` are listed under a separate heading, "Not in this dictionary", with the note that the gauge will show `unavailable` until the dictionary carries them.
3. **Unit.** The list comes from `units` in `types.json` for the channel's quantity. If the quantity has one unit, the step is hidden.

Choosing a unit writes the channel's `source_unit`, `unit`, `gain` and `offset`, and loads that unit's preset: scale, decimals, `dirty_epsilon`, thresholds, target and origin. If the user had edited any of those, the editor asks before replacing them.

A preset can hold fields the kind does not take. The editor fills only the ones it does: `origin` and `target` on `dial`, `bar` and `dual`, and thresholds on every kind except `lamp` and `gforce`. A preset is offered only on a channel of its own quantity.

A `lamp` channel is a signal and a label. It has no unit step, and its numeric fields are written as unset.

On `columns`, the unit, scale and thresholds are set once and written to every channel. Thresholds go on channel 0.

## Adding and replacing a gauge

What a click does depends on the screen's mode ("Two modes"). The selection does not change it.

- **Gauge types: a click on a type.** The type becomes the screen's gauge. It replaces whatever the screen holds, at its default size, centred, in the layout's look. On an empty screen the type is simply placed there. The current type is highlighted. There is no "+ Add" and no Shift+click: a second gauge beside a type is a Custom screen.
- **Custom: a click on a component.** The component is added to the screen, whatever is selected. On an empty screen it goes at its default size, centred. Otherwise it goes in the largest free area, the kind's default shape scaled, that keeps its content shapes inside the safe circle and at least `min_gap_px` from every other widget's content shapes and from the degraded-badge zone. If no area fits down to the minimum size, it goes at its default size, centred, with the overlap warning.
- **Custom: a component dragged onto the canvas.** It is added at its default size, centred where it is dropped, kept inside the panel.
- **Channels carried over.** When a type replaces gauges, each channel of the new gauge, in order, takes the measurement, unit and label of the first replaced channel of the same quantity. If none matches, it takes the first replaced channel it accepts. The replaced channels are taken gauge by gauge, in layer order. A predefined channel accepts the other quantities of its dictionary unit (`pressure_boost` and `pressure_fluid`). A custom channel accepts any quantity of its value type, except a `columns` channel. A replaced channel is carried once. The unit is kept when the new channel's quantity has it, and the scale is the new channel's preset in that unit. A channel with nothing to carry keeps the type's own. On `columns` every channel then takes channel 0's unit.

Each entry's tooltip gives its purpose and what a click does now. A replacement or an addition is one undo step, and the new gauge or component is selected. Esc, or a click beside the gauges, clears the selection.

## Screens

A layout holds up to 8 screens (views), one swipe page each. The editor shows them side by side, in swipe order. The selected screen is drawn full size in the centre and is the one edited. Its nearest neighbours are drawn smaller on either side, and a count stands for the ones beyond them. The selected screen keeps its full size and stays centred; the neighbours take the room it leaves. Two a side are drawn only at half the selected screen's size, one a side at half down to a third, and below that none: as the window narrows, neighbours go before they shrink further. A click on a neighbour, or on the count, selects that screen. PageUp and PageDown select the previous and next screen. "+" after the last screen adds an empty one and selects it, and is disabled at the limit.

Each screen has a menu, opened by a right-click on its neighbour or on the empty part of the selected screen's face, or by the "⋯" button under the selected screen. It renames the screen (in Properties) or deletes it, asking first when the screen holds a gauge. With nothing selected, Properties shows the screen's name and a delete button too. A layout keeps at least one screen.

## Sample screens

"Sample screens" loads one of the catalogue's screens, in its style or restyled into another style's dark default palette. The screens name each widget's type in `type_ref`; the editor works out which widgets form one gauge from the types' recipes. A widget of a type built as one widget is a gauge of its own. The widgets that one placement of a recipe builds, each at its slot of one area, are one gauge, with the recipe's channel mapping. A widget must be what its recipe item builds: the same kind, variant, flags and param. So a loaded sample is made of predefined gauges, not customised widgets. A widget that no recipe places stays customised.

A sample is put on screen as an opened layout is, so one that holds more than one style or palette is brought to its first gauge's ("One style and one palette").

Every sample loads with no block and no warning in every style. The one exception is `tick_scale`, whose single-hue palettes earn the xy pull's reference run a warning.

## Two modes

The Gauge group of the Design column chooses how a screen is filled: **Gauge types** or **Custom**. They are the screen's mode and exclusive per screen. The mode is read from what the screen holds: one predefined gauge and nothing else is Gauge types, anything else is Custom, and an empty screen keeps the mode the user chose (Gauge types by default). So undo brings the mode back with the widgets. Switching the mode of a screen that holds anything asks first, then discards it in one undo step.

- **Gauge types.** One predefined gauge fills the screen. The user edits only the measurement, unit, label, scale and thresholds. Geometry, flags and slots stay as the type defines them. Properties shows them read-only under "Fixed by the type", with the tooltip "Fixed by the gauge type — Customise to change", and "Customise" at the bottom.
- **Custom.** The user composes the screen from components: the kinds `dial`, `number`, `bar`, `lamp`, `dual`, `columns`, `gforce`, `strip` and `xy`, added by a click or a drag onto the canvas, then moved and resized. Properties shows a component's measurement, unit, label, scale and thresholds, any field that `adjustable_by_kind` allows, and its geometry. "Customise" on a predefined gauge switches the screen to Custom: it turns the type's widgets into components. `type_ref` is kept so the origin stays traceable. Undo is the only way back.

## Preview states

The state control is the States strip below the screens, not a control above the preview. It shows the screen in every state side by side: value mid, warning, over-range, `no_data`, `unavailable`, `blocked`. Clicking a tile previews that state on the canvas, for the selected widget, or for the whole screen when nothing is selected.

- The Value tile holds a slider from below the scale minimum to above the maximum. This shows normal, warning and over-range.
- The toggles for the degraded badge and for the built-in-layout notice sit at the strip's end.

The strip is always available, and nothing has to be shown before installing: the Install dialog shows the layout in the six states.

## Counters

With nothing selected, Properties shows the counters: screens (n of 8) for the layout, and components, that is widgets (n of 8), and channels (n of 16) for the screen. A counter turns to the warning colour at its limit. An action that would pass a limit is blocked, and the message names the limit.

A signal bound to two widgets counts as two channels. The rim-ring recipe uses three.

## Block or warn

| The editor blocks | The editor warns |
| --- | --- |
| A content shape that leaves the safe circle. The shapes come from the style's `style.json`; the bounds rectangle is not checked. | An overlap that is not on the allowed list |
| A widget below its type's minimum size | A gap under 6 px between content shapes |
| Any limit exceeded | A light palette: night glare, and the firmware caps brightness |
| A label with non-ASCII characters or more than 15 characters | A proposed signal: the gauge will show `unavailable` |
| A scale with min not below max | A widget smaller than its type draws it: the parts that are dropped are listed |
| A scale whose widest value needs more than 5 characters | `dual` or an `xy` reference run in a single-hue palette |
| A threshold, target or origin outside the scale | A content shape inside the degraded-badge zone. The badge is drawn on top. |
| `columns` channels of different quantity or unit | |

A palette from another style is not an issue of each gauge: the Look group marks it, where it is chosen, as not tuned for the style.

The size a type draws a widget at is its slot of the gauge's area, for a widget of a predefined gauge, so such a widget never warns about its size step: a quad split's cells drop the unit by design. A customised widget is compared with its slot at the type's default size, and a custom widget with its kind's largest size step.

A dial's and a dual's content shape is a circle with a `keep_clear` rectangle: the open bottom of the sweep, where nothing is drawn. A shape wholly inside that rectangle does not touch the dial, so the degraded badge on a full-face dial is not a warning.

The issues are listed in a collapsible Issues panel below the States strip. It is closed by default and opens from the toolbar's issue count; there is no banner above the canvas. The issues are listed as plain text. The user can select it and copy it (Cmd+C). Each row about a gauge has a small select button that selects that gauge. A click on the text does not change the selection, so the user can drag across it to select it.

## One style and one palette

A layout has one look, a style and one palette, and every gauge and component on every screen uses it: they all point at one style record. Only the Look group of the Design column sets it; Properties never shows it, and a gauge cannot have a look of its own. Look shows the layout's look: its first gauge's record, or on a layout with no gauge the look its first gauge or component will take.

A change restyles every gauge and component on every screen, in one undo step, whatever is selected. The record keeps its ID and takes the new style and palette. Whatever is added later takes the layout's look: a gauge type, a component, and a pasted gauge, which keeps the layout's record.

A layout that holds more than one style or palette is brought to its first gauge's when it is opened: a saved draft, an imported file, a new layout or a sample. Its first gauge is the first in layer order on the first screen that has one. Every widget is pointed at that gauge's record, and the other records are dropped. A notice names the look and, screen by screen, how many gauges had another. Records that look the same, or that no gauge uses, are dropped without a notice. So the compiled layout carries one style record. The bundle format and the document format are unchanged: they still allow a record for each widget.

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
