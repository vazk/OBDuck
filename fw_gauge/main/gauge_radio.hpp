#pragma once

// The Gauge's radio: the Hub's RT under the provisioned keys, onto the snapshot the renderer
// reads (MVP-PLAN.md step 5).
//
// Everything comes from the active provisioning bundle: the channel, the project, the Gauge's own
// stable ID and logical address, the broadcast key, the Hub's stable ID, the pair root and the
// dictionary. Nothing is compiled in. An unprovisioned Gauge never starts Wi-Fi and renders
// nothing: there is no demo dictionary to fall back to (invariant 1).
//
// The rules are host-tested elsewhere: rt_receiver (what counts, the binding, freshness by
// D-084's rule), gauge_link (the configuration and the join), radio_session, ctl_transport,
// radio_runner. This file is the device glue: NVS, the epoch, ESP-NOW, one task that owns the
// radio, and the lock the renderer takes to read what that task writes.
//
// ONE TASK OWNS THE RADIO. It wakes on a received frame (EspNowLink::set_receive_notify) or
// every RADIO_TICK_MS for the ctl transport's timers, and runs one runner cycle: received frames
// into the session, then the transport's poll; then the candidate Hub from the latest beacon and
// the join. RT never waits for ctl: the Gauge sends no RT, and a received RT frame is applied in
// the same cycle that takes it, before any ctl is sent (invariant 4).

#include "obduck/gauge_ui/interpreter.hpp"
#include "obduck/product_stack/product_stack.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck_gauge {
namespace radio {

// product_stack's boot handler: copies what the radio needs out of the active configuration and
// parses its dictionary, before a commit can reuse the bundle's storage.
void on_configuration(const obduck::product_stack::BootConfiguration& configuration, void* context);

// Starts the radio once. False, with the reason logged and in notice(), when the Gauge is not
// provisioned or anything on the way fails; nothing is transmitted then.
bool start();

// The renderer's one view of the radio, under the radio's lock: re-resolves the interpreter's
// layout when the dictionary's binding changed, then evaluates `plan` from the receiver's
// snapshot at the time read after the lock was taken, so no frame is newer than it. Without a
// provisioned dictionary the interpreter has none, so every widget is BLOCKED.
void evaluate(obduck::gauge_ui::LayoutInterpreter& interpreter, obduck::gauge_ui::RenderPlan& plan);

// One line for the foot of the screen: the provisioned dictionary's hash, shortened, or why
// nothing is shown.
void notice(char* out, std::size_t capacity);

// Device info's dictionary line (D-104): the provisioned dictionary's hash, shortened as the foot
// of the screen shows it, or why there is none.
void dictionary_id(char* out, std::size_t capacity);

// Why nothing can render, in a word or two for the screen's centre, or null when the radio is
// running and bound (the interpreter's own screen state then says the rest).
const char* screen_reason();

// One line for the status log, with the full dictionary hash.
void log_status();

}  // namespace radio
}  // namespace obduck_gauge
