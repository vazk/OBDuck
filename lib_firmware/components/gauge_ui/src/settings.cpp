#include "obduck/gauge_ui/settings.hpp"

namespace obduck {
namespace gauge_ui {

namespace {

SettingsPage step_page(SettingsPage page, bool forward) {
    const uint8_t index = static_cast<uint8_t>(page);
    const uint8_t next = forward ? static_cast<uint8_t>((index + 1u) % SETTINGS_PAGE_COUNT)
                                 : static_cast<uint8_t>((index + SETTINGS_PAGE_COUNT - 1u) % SETTINGS_PAGE_COUNT);
    return static_cast<SettingsPage>(next);
}

}  // namespace

void SettingsMode::close() {
    open_ = false;
    page_ = SettingsPage::RESET_PEAKS;
    acknowledging_ = false;
}

bool SettingsMode::advance(uint32_t now_ms) {
    // The unsigned difference is right across the clock's wrap.
    if (open_ && now_ms - last_touch_ms_ >= SETTINGS_TIMEOUT_MS) {
        close();
        return true;
    }
    return false;
}

SettingsEffect SettingsMode::input(TouchInput touch, uint32_t now_ms) {
    // What the renderer is told follows open(), asked every tick, so a close here needs no effect.
    advance(now_ms);
    if (!open_) {
        switch (touch) {
            case TouchInput::SWIPE_LEFT:
                return SettingsEffect::NEXT_VIEW;
            case TouchInput::SWIPE_RIGHT:
                return SettingsEffect::PREVIOUS_VIEW;
            case TouchInput::LONG_PRESS:
                open_ = true;
                page_ = SettingsPage::RESET_PEAKS;
                acknowledging_ = false;
                last_touch_ms_ = now_ms;
                return SettingsEffect::OPENED;
            case TouchInput::SWIPE_UP:
            case TouchInput::SWIPE_DOWN:
            case TouchInput::TAP_ON_BUTTON:
            case TouchInput::TAP_ELSEWHERE:
                break;
        }
        // Taps act only inside settings mode, and a vertical swipe means nothing outside it.
        return SettingsEffect::NONE;
    }

    last_touch_ms_ = now_ms;
    switch (touch) {
        case TouchInput::LONG_PRESS:
            close();
            return SettingsEffect::CLOSED;
        case TouchInput::SWIPE_UP:
        case TouchInput::SWIPE_DOWN:
            page_ = step_page(page_, touch == TouchInput::SWIPE_UP);
            acknowledging_ = false;
            return SettingsEffect::PAGE_CHANGED;
        case TouchInput::TAP_ON_BUTTON:
            switch (page_) {
                case SettingsPage::RESET_PEAKS:
                    acknowledging_ = true;
                    reset_at_ms_ = now_ms;
                    return SettingsEffect::RESET_PEAKS;
                case SettingsPage::EXIT:
                    close();
                    return SettingsEffect::CLOSED;
                case SettingsPage::DEVICE_INFO:
                    // Device info changes nothing, and draws no button.
                    break;
            }
            return SettingsEffect::NONE;
        case TouchInput::SWIPE_LEFT:
        case TouchInput::SWIPE_RIGHT:
        case TouchInput::TAP_ELSEWHERE:
            break;
    }
    return SettingsEffect::NONE;
}

bool SettingsMode::peaks_reset_shown(uint32_t now_ms) const {
    return open_ && acknowledging_ && page_ == SettingsPage::RESET_PEAKS && now_ms - reset_at_ms_ < PEAKS_RESET_SHOWN_MS;
}

bool PressInputs::on(PressEvent event, bool moved, TouchInput& out) {
    if (event == PressEvent::PRESSED) {
        claimed_ = false;
        return false;
    }
    if (claimed_) {
        return false;
    }
    switch (event) {
        case PressEvent::SWIPE_LEFT:
            out = TouchInput::SWIPE_LEFT;
            break;
        case PressEvent::SWIPE_RIGHT:
            out = TouchInput::SWIPE_RIGHT;
            break;
        case PressEvent::SWIPE_UP:
            out = TouchInput::SWIPE_UP;
            break;
        case PressEvent::SWIPE_DOWN:
            out = TouchInput::SWIPE_DOWN;
            break;
        case PressEvent::LONG_PRESSED:
            out = TouchInput::LONG_PRESS;
            break;
        case PressEvent::SHORT_RELEASED:
            if (moved) {
                // A drag too short or too slow to be a swipe is not a tap either.
                claimed_ = true;
                return false;
            }
            out = TouchInput::TAP_ELSEWHERE;
            break;
        case PressEvent::PRESSED:
            return false;
    }
    claimed_ = true;
    return true;
}

}  // namespace gauge_ui
}  // namespace obduck
