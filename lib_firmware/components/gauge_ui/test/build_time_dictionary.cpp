// The only translation unit in the repository that includes the generated build-time
// dictionary. See build_time_dictionary.hpp for why it is quarantined here.

#include "build_time_dictionary.hpp"

#include "sigdict_generated.h"

#include <cstddef>

namespace obduck {
namespace gauge_ui_test {
namespace {

char IDENTITY_HEX[(2 * sizeof(OBDUCK_SIGDICT_SHA256)) + 1];

const char* hex_of_build_time_identity() {
    static const char DIGITS[] = "0123456789abcdef";
    for (std::size_t index = 0; index < sizeof(OBDUCK_SIGDICT_SHA256); index++) {
        IDENTITY_HEX[index * 2] = DIGITS[(OBDUCK_SIGDICT_SHA256[index] >> 4) & 0x0Fu];
        IDENTITY_HEX[(index * 2) + 1] = DIGITS[OBDUCK_SIGDICT_SHA256[index] & 0x0Fu];
    }
    IDENTITY_HEX[sizeof(IDENTITY_HEX) - 1] = '\0';
    return IDENTITY_HEX;
}

}  // namespace

bool build_time_dictionary_contains(const char* signal_name) {
    const uint8_t slot = sigdict_slot_for_name(signal_name);
    if (slot == SLOT_INVALID) {
        return false;
    }
    const SignalDescriptor* descriptor = sigdict_descriptor_for_slot(slot);
    return descriptor != nullptr && descriptor->status == SIGNAL_STATUS_ACTIVE;
}

const char* build_time_dictionary_sha256_hex() {
    return hex_of_build_time_identity();
}

unsigned build_time_dictionary_signal_count() {
    // Referencing OBDUCK_GROUPS keeps the generated file's other static table used, so a
    // -Wunused-const-variable build stays clean.
    return static_cast<unsigned>(OBDUCK_SIGNAL_COUNT) + (OBDUCK_GROUPS[0].rate_hz > 0.0 ? 0u : 0u);
}

}  // namespace gauge_ui_test
}  // namespace obduck
