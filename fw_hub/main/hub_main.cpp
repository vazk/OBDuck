// Hub (device A) application entry point.
//
// W0 scaffold only. Its whole job right now is to prove that an ESP-IDF application links
// against a shared lib_firmware component, which is rollout/MVP-PLAN.md's W0 exit criterion.
//
// Keep this file thin. Acquisition, dictionary, transport, manager, security and logger
// logic belongs in lib_firmware so it builds and unit-tests on the host against
// link_loopback (CLAUDE.md, and PROJECT.md invariant 9). Anything written here instead is
// code that can only be tested on hardware.
//
// Nothing here touches CAN. docs/15-can-modes.md requires the Hub to power on in
// listen-only behind a hardware TX gate (invariant 5); that is step 1 work, not W0.

#include "obduck/link/link.hpp"

#include "esp_log.h"

namespace {

const char* TAG = "hub";

}  // namespace

extern "C" void app_main(void) {
    ESP_LOGI(TAG, "OBDuck Hub - W0 scaffold, no vehicle or radio function yet");
    ESP_LOGI(TAG, "link layer: mtu %u bytes, address width %u bytes, send status names as %s",
             static_cast<unsigned>(obduck::link::LINK_MAX_PAYLOAD_BYTES),
             static_cast<unsigned>(obduck::link::LINK_ADDRESS_BYTES),
             obduck::link::status_name(obduck::link::Status::OK));
}
