# Console UI: review and structure

A review of the Console's layout after the owner's first sessions with the gauge designer
(2026-12-28), and the structure the owner approved. It is being built on `feat/gaugev2`; see
[`04-gauge-v2-handoff.md`](04-gauge-v2-handoff.md).

## The owner's points

| Point | Verdict |
|---|---|
| Keep the three areas: Project & provisioning, Live telemetry, Display Studio | **Agree.** It is the one part that works. |
| The header hides or overlaps items when the window narrows | **Agree.** The header carries Display Studio's own actions: New, Sample screens, Import, Export, Save draft and Install, plus a layout name and a scan indicator. Most of them belong to one tab only. |
| The footer's "3 devices" | **Agree, and it is wrong, not just unclear.** It counts every serial port on the Mac, the Bluetooth ones included. |
| Put device badges in the footer | **Agree, and make the footer their only home.** The header's device strip moves down, which also frees the header. |
| Attached devices: collapse each to its name; hide other serial ports | **Agree.** Keep the other ports behind a "Show all serial ports" toggle, for troubleshooting. |
| Display Studio is confusing | **Agree.** The causes are below. |
| An install component is needed | **Agree.** It should open from one button, not live as a permanent tab. |
| Why a Scan button? | **It should go.** The Console should detect Gauges as they are plugged in. |
| Do we need a project to install? | **No, in the usual case.** The Gauge reports its device ID and hardware (Hello), its panel (`GetObjectStatus`), and its dictionary's hash (`GetStatus`). When that hash matches the dictionary the Console ships with, it compiles and installs with no project. A project is needed only when the Gauge was provisioned with another dictionary. |
| What is "Reinstall previous"? | **A rollback.** D-094 has the Console keep the previous bundle by its hash, because the Gauge has no on-device revert. It belongs in the install dialog as "Restore the previous layout", not as a main button. |
| Properties repeats style and palette | **Agree.** The look gets one home, on the left. |
| Style and palette above the type tabs, perhaps as collapsible groups. Mutually exclusive? | **Agree.** Style and palette are the screen's look, so they go first. "Gauge types" and "Custom" are two ways to fill a screen, so they are mutually exclusive per screen. |
| No "Add" on gauge types: one gauge per screen | **Agree.** A predefined type *is* the screen's gauge. Composing several pieces is what Custom is for. |
| Custom builds a gauge from the atomic components | **Agree.** That is its whole purpose. |
| The centre has buttons scattered over several rows. Use a more traditional menu? | **Agree.** One toolbar and one Layout menu, as below. |
| Make the state strip itself collapsible, not a button that hides it | **Agree, and go further.** The strip should *be* the state control. Clicking a state previews it on the canvas. That removes the separate Value, No data, Unavailable and Blocked buttons. |
| Target, snap and similar move to Properties | **Agree.** With nothing selected, Properties shows the screen's and the layout's settings. |
| Warnings to the bottom | **Agree.** Put them in a collapsible Issues panel, as editors do, with a count in the toolbar. |

## What else is wrong

1. **Too many words on screen.** Explanatory paragraphs sit in every panel: under the palette, in the empty inspector, under the canvas. They push the controls apart and are read once. Use short labels, and tooltips for the rest.
2. **No single vocabulary.** The UI says layout, configuration, view, screen, gauge and widget for overlapping things. Proposal: a **layout** is what is installed. A **screen** is one swipe page of it. A **gauge** fills a screen. A **component** is one atomic piece in Custom. The docs keep "view" and "widget kind", and the UI says "screen" and "component".
3. **Screens are hidden.** A layout holds up to 8 screens, but the screen list is buried in the left column. They should be visible, side by side in swipe order (decision 2).
4. **The state strip gates Install** ("show the strip before installing"). That is a hurdle with no clear reason. If the strip is always there, the install dialog can show the six states as its confirmation, and the gate can go.
5. **The canvas competes with the chrome.** The round preview is the product, yet it shares the centre with two rows of controls and a banner.

## Proposed structure

```
┌──────────────────────────────────────────────────────────────────────────────────────┐
│ ◉ OBDuck   [Project & provisioning] [Live telemetry] [Display Studio]           ◐   │  app bar: tabs only
├──────────────────────────────────────────────────────────────────────────────────────┤
│ Layout ▾  Road layout   ↶ ↷                                   │ ⚠ 2   [Install ▸] │  Display Studio toolbar
├───────────────────┬─────────────────────────────────────────┬────────────────────────┤
│ ▾ Look            │                                         │ PROPERTIES             │
│   Style  [Rounded]│                                         │  (nothing selected)    │
│   Palette[Rings ] │              ╭─────────╮                │  Screen name           │
│                   │            ╭─╯         ╰─╮              │  Target 1.43 | 1.75    │
│ ▾ Gauge           │            │   ROUND     │              │  Snap to 2 px  (Custom)│
│  (•) Gauge types  │            │   PREVIEW   │              │                        │
│  ( ) Custom       │            ╰─╮         ╭─╯              │  (gauge selected)      │
│  ┌────┐ ┌────┐    │              ╰─────────╯                │  Measurement  [▾]      │
│  │ ◔  │ │ ◑  │    │                                         │  Unit         [▾]      │
│  └────┘ └────┘    │                                         │  Label, scale,         │
│  ┌────┐ ┌────┐    │                                         │  thresholds            │
│  │ 88 │ │ ▭▭ │    ├─────────────────────────────────────────┤  Customise ▸           │
│  └────┘ └────┘    │ ▾ States  [Value ━━●━━] [Warning] [Over]│                        │
│                   │           [No data] [Unavailable] [Blk] │                        │
│                   ├─────────────────────────────────────────┤                        │
│                   │ ▸ Issues (2)                            │                        │
├───────────────────┴─────────────────────────────────────────┴────────────────────────┤
│ ● Hub  ● Gauge-1 (USB)  ○ Bridge     Project: bench · rev 3            Saved locally │  status bar
└──────────────────────────────────────────────────────────────────────────────────────┘
```

**The app bar** holds the three tabs and the theme switch, nothing else. At narrow widths the tabs collapse to icons.

**The Display Studio toolbar**, from left to right:
- a **Layout menu** with New, Open sample screen, Import, Export, Save draft and Restore previous;
- the layout's name;
- undo and redo;
- the issue count, which opens the Issues panel;
- **Install**, the one primary button.

Everything that lived in the header or in loose rows moves here.

**The left column, Design**, in two collapsible groups:
- **Look:** style and palette for the current screen. A change applies to the whole screen, with one undo step. No other control sets the look.
- **Gauge:** a two-way choice between *Gauge types* and *Custom*. It is the screen's mode, and switching it asks before it discards the screen's gauge.
  - **Gauge types** is a grid of thumbnails. A click makes that type the screen's gauge, and the current type is highlighted. There is no Add.
  - **Custom** is a palette of components: dial, number, bar, lamp, dual, columns, g-force, strip and xy. The user drags or clicks them onto the canvas, then arranges and resizes them.
  - "Customise" on a predefined gauge switches the screen to Custom, with its pieces as components.

**The centre** shows the layout's screens side by side, in swipe order. The selected screen is
full size and editable, its neighbours are smaller on either side, and **+** adds a screen.
Below them:
- **States:** a collapsible strip of the six states. Clicking one previews it on the canvas, and the Value tile holds the value slider. The degraded-badge and notice toggles sit at the strip's end.
- **Issues:** a collapsible list of plain, selectable text, closed by default. The toolbar shows its count. Each row has a button that selects its gauge.

**The right column, Properties**, depends on what is selected:
- with nothing selected, the screen and the layout: name, target size (1.43 or 1.75), and snap, which shows in Custom only;
- with a gauge selected, its measurements, units, labels, scales and thresholds. Fixed fields are read-only, and Customise is at the bottom;
- with a component selected in Custom, the same plus its geometry.

It never repeats the look.

**The Install dialog** opens from the toolbar:
1. It detects the attached Gauge automatically and names it. With several attached, the user picks one.
2. It shows what the Gauge is running now, and the six states of what will be sent.
3. **Install** shows progress, then the result.
4. Its menu has "Restore the previous layout".
5. With no project open and a dictionary that matches the Console's, it just works. Otherwise it says which project to open, and why.

**The status bar** shows:
- a badge per OBDuck device, with a status dot, a USB or radio marker, and a click that opens its details;
- the open project and its revision;
- the save state.

Other serial ports never appear.

**Project & provisioning:** one row per attached device, collapsed to its icon, name, role, state and port. A click expands the details. The other serial ports sit behind a toggle.

## Decisions (owner, 2026-12-28)

1. **Types and Custom are mutually exclusive per screen.** Yes.
2. **Several screens per layout, shown side by side,** not as tabs on top. The canvas area shows
   the screens in swipe order. The selected screen is full size and editable, its neighbours are
   smaller on either side, and **+** at the end adds a screen.
3. **The state strip no longer gates Install.** The install dialog shows the six states instead.
4. **Installing needs no project** when the Gauge's dictionary matches the Console's.
5. **The device badges move from the header to the status bar.**

## How to build it

One agent, in its own worktree, in four steps, each usable on its own:
1. the app bar, the status bar and the device badges, plus the collapsible device rows;
2. the Display Studio toolbar and its Layout menu, with the screens side by side;
3. the left column, the States and Issues panels, and Properties without the look;
4. the Install dialog, with automatic detection and installing without a project.

Each step comes with screenshots at three window widths (1440, 1100 and 900 px), in dark and light, and keeps the Console's gates green.
