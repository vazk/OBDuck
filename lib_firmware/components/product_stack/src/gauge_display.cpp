// A Gauge's display bundles, assembled in display_bundle's boot order. See gauge_display.hpp.

#include "obduck/product_stack/gauge_display.hpp"

#include <cstring>

namespace obduck {
namespace product_stack {

GaugeDisplay::GaugeDisplay(provisioning::SlotStorage& slots,
                           provisioning::StagingFlash& staging_flash,
                           const GaugeDisplayMemory& memory, Clock clock)
    : memory_(memory),
      clock_(clock),
      store_(slots, *memory.workspace),
      activator_(store_, target_),
      status_(store_, target_),
      staging_(staging_flash, usb_protocol::MAX_DISPLAY_BUNDLE_BYTES) {}

void GaugeDisplay::boot(const uint8_t* device_id, const char* hardware,
                        const uint8_t* dictionary_text, std::size_t dictionary_length) {
    // Step 2. A configuration that validated holds a dictionary the canonical parser accepted;
    // one that does not parse here is treated as no configuration, never half of one.
    memory_.dictionary->reset();
    const bool configured =
        device_id != nullptr && dictionary_text != nullptr &&
        memory_.dictionary->parse(dictionary_text, dictionary_length) == gauge_ui::ParseStatus::OK;
    if (configured) {
        std::memcpy(device_id_, device_id, sizeof(device_id_));
        target_.set_configuration(device_id_, hardware, memory_.dictionary);
    } else {
        memory_.dictionary->reset();
        target_.set_configuration(nullptr, hardware, nullptr);
    }

    // Step 4, over the store step 3 built. FACTORY and FAULTED consider nothing. The layout is
    // written only when a bundle is chosen.
    has_layout_ = store_.select_at_boot(target_, *memory_.layout);

    // The staging slot keeps a transfer a previous boot left pending, and scrubs anything else.
    staging_.boot();
}

void GaugeDisplay::boot(const usb_protocol::DeviceState& state,
                        const provisioning::Bundle* active_bundle, const char* hardware) {
    const bool configured = active_bundle != nullptr && !state.configuration_fault &&
                            !state.project_id.empty() &&
                            state.device_id.length() == display_bundle::DEVICE_ID_BYTES;
    boot(configured ? state.device_id.data() : nullptr, hardware,
         configured ? active_bundle->signal_dictionary.bytes : nullptr,
         configured ? active_bundle->signal_dictionary.size : 0);
}

usb_protocol::ObjectService GaugeDisplay::service() {
    usb_protocol::ObjectService service;
    service.staging = &staging_;
    service.activator = &activator_;
    service.status = &status_;
    service.identify = this;
    return service;
}

bool GaugeDisplay::identify(uint32_t duration_ms) {
    // docs/17: with no display running the answer is DISPLAY_UNAVAILABLE. The panel's profile
    // is set only once the display came up, so it is the one fact both refusals read.
    if (target_.display_profile() == usb_protocol::DISPLAY_PROFILE_UNSPECIFIED) {
        return false;
    }
    identify_.request(duration_ms, clock_());
    return true;
}

}  // namespace product_stack
}  // namespace obduck
