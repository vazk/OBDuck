#pragma once

// A ByteOutput over one TinyUSB CDC-ACM interface. Device-only, included by the application
// that owns the USB descriptors, because only that application knows which interface carries
// the product protocol.
//
// Separate from product_session.hpp so the session stays buildable on the host.

#include "obduck/usb_transport/product_session.hpp"

#include "tinyusb.h"
#include "tinyusb_cdc_acm.h"

namespace obduck {
namespace usb_transport {

class TinyUsbCdcOutput : public ByteOutput {
public:
    explicit TinyUsbCdcOutput(tinyusb_cdcacm_itf_t interface) : interface_(interface) {}

    bool queue(const uint8_t* bytes, std::size_t length) override {
        // All or nothing: a record split across two queue calls is corrupted if the second
        // one is dropped. esp_tinyusb's own write_queue would quietly accept what fits.
        if (tud_cdc_n_write_available(interface_) < length) {
            return false;
        }
        return tinyusb_cdcacm_write_queue(interface_, bytes, length) == length;
    }

    void flush() override {
        tinyusb_cdcacm_write_flush(interface_, 0);
    }

private:
    tinyusb_cdcacm_itf_t interface_;
};

}  // namespace usb_transport
}  // namespace obduck
