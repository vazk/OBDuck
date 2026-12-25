#include "obduck/gauge_ui/identify.hpp"

namespace obduck {
namespace gauge_ui {

namespace {

constexpr std::size_t STABLE_ID_DIGITS = 8;
constexpr std::size_t MAC_DIGITS = 6;

void hex_digits(const uint8_t* bytes, std::size_t first_digit, std::size_t digits, char* out) {
    static const char DIGITS[] = "0123456789abcdef";
    for (std::size_t index = 0; index < digits; index = index + 1) {
        const std::size_t digit = first_digit + index;
        const uint8_t byte = bytes[digit / 2];
        out[index] = DIGITS[(digit % 2 == 0) ? ((byte >> 4) & 0x0Fu) : (byte & 0x0Fu)];
    }
    out[digits] = '\0';
}

}  // namespace

uint32_t IdentifyWindow::request(uint32_t duration_ms, uint32_t now_ms) {
    if (duration_ms == 0) {
        deadline_ms_.store(OFF, std::memory_order_release);
        return 0;
    }
    const uint32_t clamped = duration_ms < MAX_IDENTIFY_MS ? duration_ms : MAX_IDENTIFY_MS;
    uint32_t deadline = now_ms + clamped;
    if (deadline == OFF) {
        deadline = deadline + 1;
    }
    deadline_ms_.store(deadline, std::memory_order_release);
    return clamped;
}

bool IdentifyWindow::showing(uint32_t now_ms) const {
    uint32_t deadline = deadline_ms_.load(std::memory_order_acquire);
    if (deadline == OFF) {
        return false;
    }
    // The signed difference is right across the clock's wrap, for any window under 2^31 ms.
    if (static_cast<int32_t>(deadline - now_ms) > 0) {
        return true;
    }
    // Expired. Cleared on the first expiry seen: left in place, the same difference reads as
    // ahead again 2^31 ms later. Only this deadline is cleared, so a request the product task
    // made meanwhile stands.
    deadline_ms_.compare_exchange_strong(deadline, OFF, std::memory_order_acq_rel,
                                         std::memory_order_acquire);
    return false;
}

bool identify_code(const uint8_t* device_id, std::size_t device_id_bytes, const uint8_t* mac,
                   std::size_t mac_bytes, char* out, std::size_t capacity) {
    if (out == nullptr || capacity < IDENTIFY_CODE_CHARS + 1) {
        return false;
    }
    out[0] = '\0';
    if (device_id != nullptr && device_id_bytes * 2 >= STABLE_ID_DIGITS) {
        hex_digits(device_id, 0, STABLE_ID_DIGITS, out);
        return true;
    }
    if (mac != nullptr && mac_bytes * 2 >= MAC_DIGITS) {
        hex_digits(mac, (mac_bytes * 2) - MAC_DIGITS, MAC_DIGITS, out);
        return true;
    }
    return false;
}

}  // namespace gauge_ui
}  // namespace obduck
