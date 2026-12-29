# `app_console` — the Console

The user-facing desktop application. Electron is its initial implementation technology, not its
permanent platform identity (D-041). Do not call it Workbench.

The Console is the project source of truth: it owns the project document and the encrypted
project-secret store, and in the MVP/V1 private-fleet trust profile it holds the project
administrator role. Device A is the runtime *manager*; those are different things — see the
vocabulary table in [`../PROJECT.md`](../PROJECT.md).

It is also the only MVP/V1 principal that may request Hub streaming, telemetry-plan, logging,
CAN-mode, or poller changes. MVP sends those operations directly over product USB; V1 may
relay end-to-end Console/A command envelopes through B.

**MVP scope** is a focused project, provisioning and live-view tool delivered first in step 6
of [`../rollout/MVP-PLAN.md`](../rollout/MVP-PLAN.md). Step 7 adds Hub command/status UX. In
step 8 the Console records the log, because the MVP Hub has no log storage (D-095); the Hub's
own log waits until it has storage. Step 7b installs a Display Studio layout on a directly
attached Gauge over USB (D-089, D-094). Use SavvyCAN and python-can for generic reverse
engineering; do not clone them.

TypeScript implements the Console side of the direct product USB protocol and must pass G2's
shared firmware/Console vectors. It does not implement ESP-NOW radio framing, radio replay
windows, or the RT broadcast codec in MVP.

---

## What exists now

The package builds and starts as an Electron desktop application. The app bar holds only the
three area tabs (each with its icon; below 760 px wide a tab shows its icon alone, its name as
its tooltip) and the theme switch, so nothing in it overlaps or hides as the window narrows. A
status bar runs along the foot on every tab (see below), and its info button opens a status
drawer that holds the W0 adapter checks (host versions, the secret store's health, every serial
port the OS reports) and the recent messages:

- **Project & provisioning.** Create, open and close a project; a `headless-file` project asks
  before `project_migrate` moves its keys. The project's name, revision, IDs, key store,
  dictionary and every device record with its status; Add Gauge, Add Bridge, replace and
  remove, each saying how the revision moved and which devices then need provisioning. Replace
  and remove both rotate the broadcast key, and recording a Gauge's factory MAC bumps the
  revision, so the Hub is provisioned again for it (D-086). A Scan
  discovers attached units by `Hello` and lists each as one collapsed row: the kind's icon, its
  record's name (or its kind), its role, its state in a word or two and its port
  (`device_row_summary`). A row expands to the full card: identity, protocol compatibility (and
  why an incompatible one is refused), relation to the project, busy state, and a warning when
  it has no stable USB serial number. The rows are the OBDuck units, Espressif devices that did
  not answer, and busy devices; everything else waits behind "Show all serial ports" with a count
  (`split_attached`): another vendor's USB device, as a row of its own, and the serial ports with
  no USB vendor ID (a Mac's Bluetooth ports, say), which are not USB devices, are never probed
  even with "Probe other vendors" ticked (that box sits behind the toggle too), and are listed
  as one block of paths. A typed project folder
  may start with `~` or `~/` for the home directory; any other relative folder is refused
  (`RELATIVE_PATH`, "give a full path") rather than read from the Console's own working
  directory. The wizard provisions Gauges first, then Bridges,
  then the Hub, which it refuses while a Gauge still needs provisioning or none is in its
  roster; a Gauge provisioned before its Hub shows "Waiting for vehicle unit". Each step offers
  only the units that may go onto that record and says why others are refused, says whether a
  unit's unfinished transaction is resumed or discarded, and shows the `provision_progress`
  lines.
- **Live telemetry and the Hub.** A live view of the Hub or a Bridge: its phase from
  `live_state` with reconnects counted, the project's dictionary and the hash each event proved,
  and the device's and the Console's coalescing per event and in total. An event or subscribe
  answer naming another dictionary ends the view. Each group ages from its last event against
  the smallest `max_age_ms` its members declare, and shows no data once that passes; after
  500 ms with no event at all, nothing shows a value; a reconnect forgets every value. The Hub
  pane reads the Hub's status and sends the MVP commands, each with its in-flight, done or
  refused state. Record, Stop recording and Add marker record the live view to the project's
  `recordings/` folder (see [Recordings](#recordings)), showing the recording's state, duration,
  event count and both drop counts, and why it stopped when the operator did not stop it; the
  list of the project's recordings exports each to CSV.
- **Display Studio.** Exact round AMOLED canvases for the 1.43 inch panels, gauge/style/view
  editing, simulated states, local draft persistence, and editable JSON import/export; Save draft
  is local only. Documents are `obduck/display-document/v2`, display bundle format 2's model
  (D-100): each style is a compiled Gauge style in a palette, and each widget has one to eight
  channels, each with its signal, source unit, display unit, conversion and scale. A draft or file
  saved as v1 is migrated as it loads. One toolbar row carries the Layout menu (New, Open sample
  screen, Import, Export, Save draft), the layout's name, undo and redo, the issue count (which
  opens the issue list) and Install, the one primary button. The centre shows the layout's screens
  side by side in swipe order (`designer/screen_strip.ts`): the selected one full size and
  editable, its neighbours smaller on either side as many as fit, a count for the rest, and "+"
  after the last; a screen's menu renames or deletes it. With nothing selected, Properties shows
  the screen's name, the target size (1.43 or 1.75 inch, the preview's physical-size toggle), snap
  (on a Custom screen) and the counters. The editor is the gauge designer of
  `schema/gauge_catalogue/EDITOR_NOTES.md` (GV8). The left column, Design, has two collapsible
  groups: Look, the screen's style and palette, which restyles the whole screen in one undo step
  and is the only place the look is set; and Gauge, the screen's mode (`designer/screen_mode.ts`):
  Gauge types, where a click makes one of the catalogue's 14 types the screen's gauge, or Custom,
  where the nine components are added by click or drag and then moved and resized. Customise
  turns a type's widgets into components and the screen into Custom. Properties holds the
  measurement (proposed signals under "Not in this dictionary"), the unit (which loads its preset
  and asks before replacing edited fields), labels, scales and thresholds, with a gauge's fixed
  fields read-only and a component's geometry; it never shows the look. Then
  the block and warn list from `design_rules.json` and each style's
  content shapes (an edit that adds a block is refused with its message), the state control and the state strip, and the xy reference
  run built from one of the
  project's recordings (`recording_series`). The logic is `src/display_studio/designer/`; the
  preview still draws placeholders, through one drawer per kind in
  `src/renderer/preview_draw.ts`, for the styled preview to replace.
  `scripts/capture_designer.cjs` screenshots the designer's main states. The toolbar's
  **Install** button opens the Install dialog (step 7b, see [Layouts on a Gauge](#layouts-on-a-gauge)),
  the only way to install. While it is open the Console looks for Gauges every 2 s with the
  existing discovery and lists only units whose `Hello` says they are Gauges: one attached is
  chosen by itself, several are picked from, none says "Plug a Gauge in over USB". It reads what
  the chosen Gauge runs (active, fell back, built-in or refused, with the reason) and whether it
  holds the Console's dictionary, compiles the current layout for it, shows the layout in the six
  preview states with the state strip's drawers, installs it with progress, cancels, and resumes
  after a disconnect or a cancel. Its ⋯ menu restores the previous layout and shows IDENTIFY on
  the Gauge. `scripts/capture_install_dialog.cjs` screenshots the dialog against a simulated
  Gauge.

The **status bar** at the foot of every tab carries one badge per OBDuck device, then the open
project and its revision, then the layout draft's save state, then the info button of the status
drawer. Other serial ports never appear in it, and it counts nothing the OS lists. There is one
badge per device record of the open project, the Hub first, then each Gauge, then each Bridge:
the kind's icon, the record's name, a USB marker when the unit is attached (said in words to a
screen reader; a radio marker is reserved for a unit heard through another, which MVP does not
find), and a dot whose tooltip and `aria-label` say the state in words. Green is attached (the last scan found a unit whose `Hello` carries the record's device
ID) and in step with the project; amber is attached but needing provisioning (behind the record's
revision, a pending transaction, factory) or another note the cards show, such as "Waiting for
vehicle unit" or a Hub whose status reports another revision; red is attached but faulted (a
configuration or storage fault, or `Hello`'s FAULTED state), or a unit answering with the record's
ID that is of another kind or hardware; grey is not attached. With no project open it shows the
units the last scan identified, by kind. It is redrawn on each scan, project open or close,
provisioning result and Hub status read; clicking a badge opens the attached unit's row on the
Project & provisioning tab, expanded, or with no unit attached shows the record's row.
`device_strip_model.ts` derives it
from the wizard's record status, the device card's words and the Hub's status report, and decides
nothing of its own. The icons are Lucide's (`router`, `radio-receiver` and `gauge` for the kinds,
`usb` and `radio` for the link, one per area tab, and the toolbar's; lucide-static 0.469.0, ISC
licence, kept beside the icon data in `device_icons.ts`), drawn inline in the theme's ink; nothing
is fetched at run time.

Every IPC error code has words in the window, with the main process's own message and detail
beside them. Those words arrive as floating notices, four shown at once, that dismiss themselves
(`notice_model.ts`): info and success after 5 s, warnings after 10 s, errors after 15 s, counted
only while the notice is shown and neither hovered nor focused; leaving it starts the full time
again, and Dismiss stays. A notice that waits for the operator's choice never goes by itself (the
migration question is the OS's own dialog, not a notice). Every notice that goes, by itself or by
Dismiss, is kept under "Recent messages" in the status drawer, the last 20, newest first. What
must not be lost with a notice is never only in one: an install whose commit may have taken
effect ("may have activated … Read its status", after an unconfirmed commit or a cancel after
the commit) stays in Display Studio's Install dialog. The renderer reaches devices and projects only through the typed IPC contract the
main process serves. The same project and provisioning code runs headless in the bench tool,
`provision_cli`.

One Console at a time (D-088). The application runs as a single instance: a second launch brings
the first window forward, or opens one if every window was closed, and exits. The main process
and `provision_cli` (for `provision`, `replace` and `remove`) each hold an exclusive lock on the
project they have open, `console.lock` in the project directory, naming the holder's PID, host
name and the OS's stable machine ID (macOS's `IOPlatformUUID`, Linux's machine-id, Windows's
`MachineGuid`; none where it cannot be read); a project held elsewhere is refused with
`PROJECT_LOCKED`, or exit code 4 from the tool. The lock is taken atomically (the record is
written whole, then hard-linked to the lock's name) and released on close. On a volume with no
hard links (exFAT, many SMB shares) it is created with `O_EXCL` alone instead: a taker that reads
it in the instant before its record is written is refused, and a crash in that instant leaves an
empty lock to remove by hand. A lock left by a crash is reclaimed once its PID is no longer alive
on the same machine. When both records carry a machine ID, the IDs alone decide which machine
that is, so a renamed Mac reclaims its own stale lock and a namesake machine with another ID does
not; when either record has none, the host names decide, and a namesake machine is taken for
this one. A lock judged to be another machine's is never reclaimed automatically. Cloned virtual
machines that share an ID (a copied `/etc/machine-id`, a `MachineGuid` kept because the image was
not sysprepped, a macOS VM's copied hardware UUID) are taken for one machine whatever their host
names, so one clone can reclaim a lock a live Console holds on the other: give each clone its own
ID before it opens a shared project.
Reclaims are serialised by `console.lock.reclaim`, so several takers meeting one stale lock leave
exactly one holder. A crash during a reclaim leaves that file, and a taker that then meets a stale
lock is refused, naming it, until it is removed by hand. The window words that refusal apart from a
live holder (`PROJECT_LOCKED` with detail `project_lock_reclaim_blocked`): a previous Console
stopped while taking over a stale lock, the two files to remove by hand, and that removing them is
safe only when no other Console or `provision_cli` is running.

| Path | What it is |
|---|---|
| `src/main/` | The Electron main process. `console_window.ts` wires the real adapters (`safeStorage`, `node-serialport`, the directory dialog, `webContents.send`) into `ConsoleService`, which holds the logic with every effect injected; `ipc_router.ts` validates each request and maps every failure to a contract error code; `live_view.ts` is one telemetry subscription; `recorder.ts` is one recording of it; `display_layouts.ts` is the desk's judgement of a layout for one Gauge and a Gauge's layout status in words, `install_link.ts` the watched, cancellable link a layout install runs over, and `layout_store.ts` the project's kept bundles and assignments; `preload.ts` exposes the bridge. `simulated_hub.ts` and `simulated_gauge.ts` are test doubles nothing in the application imports |
| `src/ipc/` | `console_ipc.ts`, the typed contract both sides import: one `obduck:<method>` channel per method, every answer an `IpcResult` (a value or a declared error code), and main-to-renderer events on `obduck:event` |
| `src/renderer/` | The window: the project and provisioning tab, the live view and Display Studio. `console_controller.ts` holds the Console state over the IPC bridge, `provision_wizard.ts` the wizard's order and matching rules, `live_model.ts` what a live view shows, `recording_model.ts` what a recording shows and when its controls are offered, `display_install_model.ts` what Display Studio's Install dialog shows and when its controls are offered, `device_strip_model.ts` the status bar's device badges, `device_view.ts` and `error_wording.ts` the operator's words; `console_view.ts` draws them, with no rule of its own. It has no serial access and receives no key |
| `src/recording/` | The recording file (D-095): its format and reader (`recording_format.ts`), the writer that flushes at least once a second (`recording_writer.ts`), the files on disk, listing and export (`recording_files.ts`), and the CSV (`recording_csv.ts`) |
| `src/display_studio/` | Display Studio's domain model, validation, editor session and compiler, the display bundle encoder (`compiler/encode.ts`), and the gauge catalogue (`catalogue/`: `schema/gauge_catalogue/`'s unit table, presets, gauge types and design rules, typed, and its example screens as documents), independent of the window |
| `src/display_install/` | The Console side of a layout install over USB (D-094): the install plan and manifest, and `DisplayInstallSession`, the object transfer from Hello to the reconnecting Gauge's confirmation |
| `src/provisioning/` | The project model (`project_store.ts`), the D-068 bundle builder, the provisioning transaction (`provision_session.ts`, `provision_flow.ts`), the serial `DeviceLink`, the telemetry printer, and the bench tool `provision_cli.ts` |
| `src/protocol/` | The Console end of the MVP USB product protocol (gate G2), and step 7's `ExecuteCommand` client; see its README |
| `src/serial/` | Serial discovery: enumerate and group attached devices, and the SLCAN probe that tells a Hub's two interfaces apart |
| `src/secret_store/` | The OS protected-secret store, the `SecretValue` redaction wrapper, and the two project-secret adapters |
| `src/verify/` | `verify:host` — the checks that only a real Electron run can make |

### The project model and its keys

A project is one directory outside every git work tree, holding one public file,
`project.json`: identifiers, the project revision, the channel, the Console's 16-byte ID
(D-084 (4), the `sender_id` of its commands), and one record per device, with each Gauge's
logical address (D-084 (1)) and the revision at which its bundle last changed. Keys appear in it
only as opaque references. A step-5 bench project (format 1) is read and upgraded on its first
save, keeping the original as `project.v1.json`.

The values behind those references go through a `ProjectSecrets` adapter, and the project file
records which one:

| Adapter | Who uses it | Where the keys are |
|---|---|---|
| `OsProtectedProjectSecrets` (`os-protected`) | The Electron Console | `SecretStore`, whose ciphertext is made by the OS-protected key (`safeStorage`) |
| `HeadlessFileSecrets` (`headless-file`) | `provision_cli` under plain Node, and tests | `project.secrets.json`, a 0600 file of base64 keys beside `project.json`. Not OS protection, and named so it cannot pass for it |

A project opened in a process without its adapter fails with that reason. The Console opens a
`headless-file` project only through `project_migrate`, which moves its keys into the OS store
and removes the 0600 file; `provision_cli` refuses a project the Console has migrated. In memory
every key is a `SecretValue`, so a stray log of one prints a redaction.

### The IPC contract

The renderer names a device by the opaque `device_handle` the last discovery returned; only
the main process knows which port that is. The methods are `choose_directory`, the project
methods (`project_create`, `project_open`, `project_migrate`, `project_close`, `project_get`,
`project_add_gauge`, `project_add_bridge`, `project_replace_gauge`, `project_remove_device`),
`devices_discover`, `device_provision`, `live_start`, `live_stop`, step 7's `hub_get_status` and
`hub_execute_command`, step 8's `recording_start`, `recording_stop`, `recording_mark`,
`recording_list` and `recording_export`, and step 7b's `display_status`, `display_identify`,
`display_install_plan`, `display_install` and `display_install_cancel`, which name a Gauge by
the stable device ID of its project record rather than by a handle (`display_identify` also takes
a handle, for a Gauge not yet provisioned). Provisioning reports progress lines as
`provision_progress` events; the live view reports `live_state` and at most one
`live_telemetry` event per flush interval, the latest, counting the ones it replaced, so
backpressure stays visible; a recording reports `recording_state` when it starts, takes a
marker or stops, and about once a second while it runs; a layout install reports
`display_install_progress`: its phase, the bytes the Gauge acknowledged, and the session's lines. Two W0 channels, `list-usb-devices`
and `secret-store-status`, remain beside the contract for the window's adapter checks.

Provisioning over IPC runs the same `prepare_provision`/`run_provision` and `ProvisionSession`
as the bench tool, so resume, confirm-by-Hello and D-085's spent transaction ID are one
implementation. A pending transaction on the device that the record names is resumed; any other
was left by a crash or a lost record, and is aborted and replaced without asking the operator
(D-088).

### Layouts on a Gauge

Step 7b (D-089, D-094; docs/17 § *Object transfer and layout install*). The Console installs a
Display Studio layout on a provisioned Gauge attached directly by USB, with or without a project
open. The Gauge is named by its stable device ID; the main process finds it among the last scan's
units by the ID its `Hello` gave, never by port, and every call checks `Hello` again: the unit must
be a Gauge, carry that ID, and, for a record of the open project, report the record's hardware. A
Gauge the open project records is compiled for as its record says and its layouts are kept in the
project. Any other attached Gauge is compiled for by its own `Hello` (device ID, hardware string)
and `GetObjectStatus` (panel profile), and its layouts are kept in the Console's own folder
(`layouts/` under the user-data directory). That needs no project when the Gauge holds the
dictionary the Console ships: `display_status` reads `GetStatus.dictionary_sha256` and compares it
with the SHA-256 of `schema/generated/sigdict_canonical_v1.txt`, the same identity the generated
signal catalogue carries as `SIGDICT_SHA256` (`install_target.ts`). A Gauge holding another one is
told "This Gauge was provisioned with another dictionary; open its project", and the desk refuses
its layout as `DICTIONARY_MISMATCH`. A Gauge the scan did not find is `DEVICE_NOT_ATTACHED`.

- **Compile** (`display_install_plan`) sends nothing. The renderer's document is checked field by
  field, then compiled to display bundle format 2 for the record's stable ID and hardware, the project's current dictionary,
  and the panel the Gauge reported at its last status read. A document authored for another
  profile of the same geometry is retargeted (one document serves both 1.43 controllers); any
  other panel, a bundle over the Gauge's limit, and every rule a Gauge would refuse are refused at
  the desk with the firmware's rule names. The answer gives the bundle's size and SHA-256 and every
  issue; the main process holds the accepted bundle for `display_install`. A Gauge never
  provisioned has no identity to compile for and is refused as `NOT_PROVISIONED`. A Gauge whose
  `GetObjectStatus` does not list format 2 runs older firmware: it is refused as
  `FORMAT_UNSUPPORTED` and told to update, here and again before Begin. Once `GetObjectStatus`
  reports the styles, fonts and units a Gauge's image has, `gauge_image_of()` reads them and a
  layout naming one it lacks is refused (`IMAGE_UNSUPPORTED`); until then every value
  `display.proto` lists is assumed.
- **Install** (`display_install`) runs `DisplayInstallSession` over its own link to the port,
  holding the port as provisioning does: a port held by provisioning, a live view or a command is
  `DEVICE_BUSY`, and they are refused while an install holds it. Before Begin the transfer's
  transaction ID is written to the project, so a pulled cable or a crash leaves a resumable record.
  The session reconnects by itself across cable bumps and the Gauge's restart, and declares success
  only from the reconnecting Gauge's `GetObjectStatus`. It gives up once the Gauge has answered
  nothing for a minute on the monotonic clock, whatever retries each of its loops would still
  allow, so a Gauge that never comes back holds the port for about that long. The limit bounds a
  single port call too: an open that never completes, or a write whose drain blocks on a hung
  Gauge, ends the session when the minute is up. Before the commit goes out, giving up is
  `LINK_LOST`, and Install again resumes from the Gauge's own staging under the same transaction
  ID. Once the commit has gone out, giving up is `committed_unconfirmed`, whether the commit's
  answer came back or was lost: the window says the Gauge may have activated the layout and reads
  its status, never that it was not installed. So is every other failure after the commit until
  the Gauge, known by its `Hello`, has answered `GetObjectStatus`: another device on the port, a
  version it does not share or an answer that does not read is `committed_unconfirmed` with the
  reason, never a refusal. Only that Gauge reporting another layout active is `NOT_CONFIRMED`. After a refused commit the session reads `GetObjectTransferStatus`
  (D-090): a transfer still staged is resumed by the next install, one the Gauge dropped is begun
  again; a Gauge that could not read its staging, to hash it or after the hash matched
  (`INTERNAL_ERROR`, `STAGING_READ_FAILED`), keeps the transfer, and Install resumes it (D-099). A refusal's detail code is read
  only with its status (D-090 part 1): a store failure is `INTERNAL_ERROR` with
  `CONFIGURATION_STORE_FAILED`, and the same detail under another status is that status's general
  refusal. A bundle already active is not sent again.
- **Cancel** (`display_install_cancel`) is taken from the moment the install is asked for: one
  that arrives before the install holds the port stops it there, and nothing is sent. Later it
  stops the session at its next step, so no request leaves after it, and closes the port; a port
  whose open was still in flight is closed when the open completes, never left open with no
  owner. Every close of a serial port waits at most `CLOSE_TIMEOUT_MS` (2 s) for the port to
  answer: a device that hangs its port's close is then given up as lost, its late answer is
  ignored, and a later open of the same port opens or fails as the system answers. A cancel that comes before
  `BeginObjectTransfer` went out takes back the transfer the project wrote down for this install,
  since nothing was staged for it, and says "nothing was sent" when no byte reached the port. It answers once the session
  has stopped and released the port. What the Gauge staged stays staged, and the window offers
  Resume. The refusal says (`install_cancelled`, `commit_sent`) whether the commit had gone out;
  if it had, the window says the Gauge may have activated the layout and to read its status,
  rather than that Resume continues the transfer.
- **Status** (`display_status`) reads `GetObjectStatus`: the panel, the active and previous slots
  (named by the document they came from when the project keeps them), the boot outcome (active,
  fell back, built-in, refused) with the rule that refused, whether the active layout was compiled
  against the dictionary the Gauge holds, and any staged transfer. **Identify**
  (`display_identify`) asks the Gauge to show its identify screen for ten seconds, with the first 8
  hex digits of its stable ID. It names a project Gauge by its stable ID, or any attached Gauge by
  its discovery handle, so a Gauge not yet provisioned can be identified from its card in the scan;
  that one shows the last 6 hex digits of its factory MAC.
- **Kept bundles.** Every bundle installed is kept in `layouts/bundles/<sha256>.bin` in the project
  directory (the Console's own folder for a Gauge outside the project), with `<sha256>.json` beside it naming the document, revision, profile and dictionary
  it was compiled from and its bundle model. `layouts/assignments.json` records per stable device
  ID the document assigned, the bundles installed newest first, and any transfer begun and not
  seen to finish. Its read-change-write runs one at a time per project, so two Gauges installing
  at once never write over each other's record. A bundle holds no secret. Rollback is a reinstall (D-094 Q9): "Restore the
  previous layout" installs the Gauge's other slot when the project keeps it, otherwise the newest earlier
  bundle the project recorded on that Gauge. A kept bundle is sent only when its bytes hash to its
  name and its model encodes to exactly those bytes, so a file changed on disk is refused
  (`LAYOUT_STORAGE`). A bundle kept in format 1 is refused the same way: this Console no longer
  encodes format 1, and the layout is installed again from its document.

### Recordings

The MVP Hub has no log storage, so the Console records the log (D-095). The operator starts a
recording on a live view of the open project's Hub or a Bridge, once it is live; nothing a device
sends starts, stops or marks one, so a Gauge cannot, and a live view of a Gauge is refused
`WRONG_DEVICE_KIND`. One recording runs at a time per project. The main process taps the live
view after its dictionary check and before the window's 50 ms coalescing, so the file holds every
event the view received, not only the ones the window was shown. It is a record of what the
Console received at the rate it subscribed, not a lossless capture: a dropped event is counted,
never invented, and raw CAN is never in it.

A recording is `recordings/<UTC start>-<6 hex>.obrec` in the project directory (for example
`recordings/20261224T153012Z-a1b2c3.obrec`), created exclusively, 0600. It is newline-delimited
JSON, one record per line, in this order:

| Record | What it holds |
|---|---|
| `header` | `format` `obduck-console-recording`, `version` 1, the recording ID, the project's ID, name and revision, the Hub's stable ID, the Console ID and version, the source device (role, ID, record name, hardware, firmware), the Console's wall clock (UTC and epoch ms) and monotonic time at the start, the requested and granted rates, and the dictionary: its name, its SHA-256, and its full canonical text (invariant 11) |
| `event` | `console_ms` (Console monotonic time since the start), the Hub's `sequence` and `hub_monotonic_us`, every group's age and staleness as the device reported them (a never-heard age is `null`), every signal's slot, name, group, value and validity (an invalid signal's value is `null`), the device's `dropped_since_last` (with the device's drops of any event the Console could not queue since the last event record added in, so no device drop goes unrecorded), and `console_dropped_since_last`: events the Console received but could not queue for the disk since the last event record |
| `marker` | The operator's label, with `console_ms` and the wall clock |
| `link` | The live view lost its link (`reconnecting`) or subscribed again (`live`, with the granted rate): a gap, and a Hub that may have restarted, are written down |
| `end` | The stop reason (`operator`, `storage_error`, `live_view_ended`, `project_closed`, `console_closed`, `source_changed`), its words when it has them, and the totals |

The header is fsynced before `recording_start` answers. After that the writer fsyncs whatever
reached the file within a second of it, and again on stop, so a power cut on the laptop loses at
most the last second. On macOS too that holds to the drive, past its own write cache: Node's
`fsync` (`FileHandle.sync()`, which the writer calls) is libuv's `uv_fs_fsync`, and on Apple
platforms libuv issues `fcntl(F_FULLFSYNC)` there, not a plain `fsync(2)`, which macOS does not
make flush the drive. Only on a file system that refuses `F_FULLFSYNC` (some network volumes)
does libuv fall back to `F_BARRIERFSYNC`, then `fsync(2)`, and the guarantee is then that call's.
This is read from libuv's source (`uv__fs_fsync` in `src/unix/fs.c`, whose comment gives the same
reason) and measured: on an Apple-silicon Mac, Node 22 (libuv 1.51) spends about 3.5 ms per
`fsync`, the same as an explicit `F_FULLFSYNC`, against about 20 µs for a plain `fsync(2)`. Its
queue is bounded (4096 lines): an event that would overflow it is
counted as the Console's drop, never the header, a marker or the end record, and the drops the
device counted in it are carried into the next event record and the end record's totals. The first write or
fsync that fails stops the recording as `storage_error`, keeping what reached the file before;
the live view goes on. A live view that stops or fails ends its recording as `live_view_ended`,
closing the project ends it as `project_closed`, and quitting the Console ends it as
`console_closed`, waiting up to three seconds for its end record. A live view that reconnects to
another unit of the project on the same port (a different Bridge plugged in, say) goes on, but
its recording, which is of the unit its header names, stops as `source_changed`, naming the unit
that answered; nothing that unit sent is written.

The reader ignores a torn last line, and refuses (`RECORDING_INVALID`) a file whose header is
missing, torn or of another format or version, whose dictionary text does not hash to the SHA-256
it names, or with a record after its end record. Any other line that does not read is skipped and
counted, and the rest of the file is read: `recording_export` reports the count, and the CSV
leaves those lines out. `recording_list` checks each header and reads
the end record from the file's tail; a file with no end record was cut short. `recording_export`
streams a stopped recording to `<recording ID>.csv` beside it, written under a temporary name and
renamed whole: one row per record, the fixed columns `kind`, `console_ms`, `hub_monotonic_us`,
`sequence`, `device_dropped_since_last`, `console_dropped_since_last` and `note`, then one column
per active slot of the recording's own dictionary, named by signal. A cell holds a value only when
the signal was valid, its group was not stale, had an age, and was within its group's max age;
anything else is an empty cell.

## Commands

Run from this directory, or from the repository root with `npm --prefix app_console run <script>`.

For a normal local launch on the currently supported Node line:

```bash
cd app_console
source "$HOME/.nvm/nvm.sh"
nvm use 22.23.2
npm ci
npm start
```

After the first install, `npm start` is normally enough. Run `npm ci` again when
`package-lock.json` changes.

| Command | What it does |
|---|---|
| `npm ci` | Install exactly the pinned dependency tree. Use this in CI, not `npm install` |
| `npm run build` | Clean `dist/`, compile TypeScript, bundle the sandboxed renderer, copy renderer assets |
| `npm test` | Vitest unit tests. No Electron, no hardware, no network |
| `npm run lint` | ESLint, including the repository naming conventions |
| `npm run typecheck` | Type-check sources *and* tests without emitting |
| `npm start` | Build, then launch the Console |
| `npm run verify:host` | Build, then run the host checks inside Electron. Exits non-zero on failure |

`build`, `test` and `lint` are the three the root-level repository commands and CI call.
`verify:host` needs a real desktop session and is not a substitute for `npm test`.

## Testing, in two tiers

`npm test` covers everything that does not need Electron: port normalization, grouping and the
SLCAN probe; secret-store persistence, durability, refusal behaviour and redaction; the project
model, the bundle builder and the provisioning session, including an end-to-end run of the real
`provision_cli` process against `provision_device_sim`, the firmware's product session behind a
pseudo-terminal; the protocol module (see its README); Display Studio; and the main
process. `display_install.test.ts` in `src/main/` drives step 7b's handlers against
`simulated_gauge.ts`, a Gauge with two display slots, object staging and a boot selection, after
provisioning it through the IPC: compile, install with progress, resume within an install and
across installs, cancel, `DEVICE_BUSY`, refused commits, reinstalling a kept bundle after a
restart of the Console, boot fallback, identify (by record and by discovery handle), an early
cancel, and a detail code read only with its status. `simulated_gauge.test.ts` pins the simulated
Gauge's object refusals to docs/17 and D-090 with hand-built frames, and `layout_store.test.ts`
two Gauges' records written at once. `src/renderer/display_install.test.ts`
checks the Install dialog's view model (the Gauge listing, the automatic choice, the dictionary
words) and its controller, against a scripted bridge and against the real main process, with and
without a project; `install_target.test.ts` the dictionary match decision. `console_service.test.ts` drives every IPC handler without Electron, a window or a
port: it checks that the preload lists exactly the contract's methods, that a malformed request
is `INVALID_REQUEST`, the project, discovery, provisioning and live-view flows, and that no
answer to the renderer carries one of the project's keys. `recorder.test.ts` drives the
recording handlers the same way against a simulated Bridge: every event the window coalesced is
still in the file, and a recording ends with its live view, the project, the Console, another
unit on its port or a storage error, saying which. The recording file's writer is tested on an injected clock for its
fsync cadence, and its reader for the header, a round trip, a torn tail, a corrupt line skipped
and counted, and a forged dictionary. The encryption backend is injected,
so the store's logic is tested against a fake and the real `safeStorage` never enters a unit
test.

`npm run verify:host` covers what only a real run can prove, and is the evidence behind the
recorded decisions below: serial enumeration on the actual machine, `safeStorage` round-trip
through a reopened store, and a window startup check that loads the real window offscreen and
confirms the preload bridge crosses the context-isolation boundary and IPC completes.

## Recorded decisions

These are implementation choices made under W0. None of them changes the architecture in
[`../PROJECT.md`](../PROJECT.md); if one ever needs to, it becomes a `D-nnn` in
[`../docs/00-decisions.md`](../docs/00-decisions.md) first.

### Primary MVP host OS: macOS on Apple silicon

Verified on macOS 14.3, darwin 23.3.0, arm64. This is the developer's machine and the only
platform where the Console has been run. Linux and Windows are best-effort until V1, and
cross-platform packaging is explicitly not allowed to block the first working Console
(`../rollout/MVP-PLAN.md` § W0). Nothing in the source is macOS-only: the one place the
platform matters is `resolve_open_path`, which takes the platform as a parameter and is
tested for all three.

### Protected secret store: Electron `safeStorage`, not `keytar`

| | |
|---|---|
| **`safeStorage`** | Ships inside Electron. No native module, so nothing to rebuild against each Electron ABI, which is what `../docs/07-libraries.md` warns about. Maintained as long as Electron is. On macOS the key lives in the login Keychain |
| **`keytar`** | Archived by its maintainers in 2023. A native module needing a rebuild per Electron ABI, plus a libsecret dependency on Linux. Adding an unmaintained native dependency to store keys is the wrong trade |

What `safeStorage` actually is matters: an encrypt/decrypt oracle keyed by an OS-protected
key, not a per-item credential vault. Ciphertext lives in the Console's own store file and
anything running as the signed-in user with access to the Console's Keychain entry can
decrypt it. That matches MVP's stated trust model, where
[`../docs/17-mvp-usb-protocol.md`](../docs/17-mvp-usb-protocol.md) already says the USB
stream is unencrypted and an MVP device's flash is not extraction-resistant.

One trap is handled in `safe_storage_backend.ts`: on Linux with no keyring, `safeStorage`
falls back to a hardcoded password (`basic_text`) and still reports encryption as available.
That is obfuscation, not OS protection, so the backend rejects it rather than accepting it
quietly. Revisit the whole choice for V1, where flash encryption and Secure Boot arrive and
the threat model changes.

A second trap is macOS-specific and surfaces on **every Electron upgrade during development**.
The prebuilt Electron binary is ad-hoc (linker) signed with no stable designated requirement,
so the login-Keychain item holding the `safeStorage` key — `Electron Safe Storage`, created by
whichever Electron first ran the app — grants access to that exact binary and no other. After
an upgrade the lookup returns `userCanceledErr (-128)`, `isEncryptionAvailable()` reports
false, and `verify:host` fails its secret-store check. Nothing is corrupted and no other check
is affected; clearing the stale `Electron Safe Storage` item from the login keychain lets the
new binary create one it owns. This is a consequence of running an unsigned development
Electron, and V1 packaging should end it — a Developer ID signed application keeps a stable
code requirement across versions, which is why a released app does not re-prompt on update.

### Serial library: `node-serialport`

As recommended in `../docs/07-libraries.md`. Its native bindings are N-API, so the published
prebuild loads in Electron with no rebuild step — confirmed by `verify:host` running
enumeration inside Electron 41 on this machine.

The Electron 39 → 41 bump (D-058) is what actually tested that claim, and it held: `npm ci`
ran no `node-gyp` step and left no `build/` directory, and the same
`prebuilds/darwin-x64+arm64/` binary enumerated ports inside both Electron majors even though
Electron's in-process Node went from 22 to 24. That is the whole reason the library was chosen
over an ABI-bound native module.

## Two things about serial ports that the Console must not get wrong

**macOS never enumerates the path you open.** `@serialport/bindings-cpp` reads
`kIODialinDeviceKey`, so every macOS port comes back as `/dev/tty.*`, and the `/dev/cu.*`
callout twin the kernel also publishes is never listed. `SerialPortDescriptor` therefore
carries both `path` (as reported) and `open_path` (what to open). Filtering dial-in paths out
would discard every macOS port, including the Hub's.

**Identity comes from probing, not from position.** Step 6 must identify a Hub or Gauge
"without guessing serial-port order". A Hub exposes two CDC interfaces — the Console product
interface and SLCAN — and on macOS there is no interface number to tell them apart, because
macOS supplies no `pnpId`. The foundation this package provides is grouping: ports are
collected into the physical device they belong to, keyed on the USB serial number where there
is one, and `select_probe_candidates` returns that device's interfaces in a defined probe
order. Which interface is the product interface is then settled by a `Hello` request, per
[`../docs/17-mvp-usb-protocol.md`](../docs/17-mvp-usb-protocol.md), in `src/protocol/`.

A device with no USB serial number is flagged `has_stable_key: false`: it cannot be
recognised after a replug and two identical units are indistinguishable until probed. Surface
that to the operator rather than hiding it.

## Pinned versions

Every dependency is pinned to an exact version, per `../rollout/MVP-PLAN.md` § W0 — no `^`,
no `*`, no moving branch. **`package.json` is the source of truth for these**;
`package-lock.json` is committed and CI must use `npm ci`. The notes below are the reasoning
behind the choices, not a second place to read the numbers from.

- **Electron** targets 41.7.2 or newer, and **Node 22.12 or newer** is the baseline (D-058).
  Electron 39 carried two high-severity `extract-zip` advisories with no `overrides` remedy —
  install-time and dev-only, but unfixable while Node 20 capped the Electron line. Taking the
  jump while the Console is still scaffolding costs almost nothing; every week of interface
  work would have made it cost more. The bump is applied: `engines.node` is the 22.12 floor,
  `electron` is the pinned 41.x, and `npm audit` reports no vulnerabilities at any level
  because Electron 41 replaced `extract-zip` with a vendored fork.
- **Vitest** is on 5.x, which requires Node 22.12 or newer. It was held on 4.x only by the
  Node 20 cap, so it moved with the same bump; the 193 tests pass unchanged and neither the
  config nor any test needed an edit.
- **TypeScript** stays on 5.x. TypeScript 7's native port is not yet worth the ecosystem
  churn, particularly against typescript-eslint.
- **ESLint** stays on 9.x, which is the major typescript-eslint 8 supports.
- **esbuild** is a build-time-only MIT dependency. It bundles the renderer with the display
  authoring core so Chromium receives one local script; no bundler or UI framework ships at
  runtime.
