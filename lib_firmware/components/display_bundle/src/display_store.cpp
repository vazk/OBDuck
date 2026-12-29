// Boot selection, commit to the slot not in use, and the object family's seams for display
// bundles. See display_store.hpp.

#include "obduck/display_bundle/display_store.hpp"

#include "obduck/usb_protocol/dispatcher.hpp"

#include <cstdio>
#include <cstring>

namespace obduck {
namespace display_bundle {

// --- display.options is the single source of the layout's bounds (D-094, D-100) ------------
//
// The model's arrays are sized by gauge_ui's constants and the decoder's by nanopb's generated
// ones. These tie the two, so raising a bound in one place without the other fails the build
// instead of truncating a name.

static_assert(sizeof(obduck_display_Channel::signal_name) == gauge_ui::MAX_SIGNAL_NAME_BYTES,
              "display.options Channel.signal_name and dictionary.hpp MAX_SIGNAL_NAME_BYTES differ");
static_assert(sizeof(obduck_display_Channel::source_unit) == gauge_ui::MAX_UNIT_BYTES,
              "display.options Channel.source_unit and dictionary.hpp MAX_UNIT_BYTES differ");
static_assert(sizeof(obduck_display_Channel::label) == gauge_ui::MAX_LABEL_BYTES,
              "display.options Channel.label and layout.hpp MAX_LABEL_BYTES differ");
static_assert(sizeof(obduck_display_ViewV2::name) == gauge_ui::MAX_VIEW_NAME_BYTES,
              "display.options ViewV2.name and layout.hpp MAX_VIEW_NAME_BYTES differ");
static_assert(sizeof(obduck_display_ViewV2::widgets) / sizeof(obduck_display_WidgetV2) ==
                  gauge_ui::MAX_WIDGETS_PER_VIEW,
              "display.options ViewV2.widgets and layout.hpp MAX_WIDGETS_PER_VIEW differ");
static_assert(sizeof(obduck_display_ViewV2::channels) / sizeof(obduck_display_Channel) ==
                  gauge_ui::MAX_CHANNELS_PER_VIEW,
              "display.options ViewV2.channels and layout.hpp MAX_CHANNELS_PER_VIEW differ");
static_assert(sizeof(obduck_display_ViewV2::reference_points) / sizeof(obduck_display_Point) ==
                  gauge_ui::MAX_REFERENCE_POINTS_PER_VIEW,
              "display.options ViewV2.reference_points and layout.hpp differ");
static_assert(sizeof(obduck_display_DisplayBundleV2::styles) / sizeof(obduck_display_StyleV2) ==
                  gauge_ui::MAX_STYLES_PER_LAYOUT,
              "display.options styles and layout.hpp MAX_STYLES_PER_LAYOUT differ");
static_assert(sizeof(obduck_display_DisplayBundleV2::views) / sizeof(obduck_display_ViewV2) ==
                  gauge_ui::MAX_VIEWS_PER_LAYOUT,
              "display.options views and layout.hpp MAX_VIEWS_PER_LAYOUT differ");
static_assert(sizeof(obduck_display_DisplayBundleV2::target_hardware) ==
                  usb_protocol::HardwareString::MAX_CHARS + 1,
              "display.options target_hardware and the USB hardware string differ");
static_assert(sizeof(obduck_display_DisplayBundleV2_target_device_id_t::bytes) ==
                      DEVICE_ID_BYTES &&
                  DEVICE_ID_BYTES == usb_protocol::DeviceId::MAX_BYTES,
              "display.options target_device_id is the 16-byte stable device ID");
static_assert(sizeof(obduck_display_DisplayBundleV2_dictionary_sha256_t::bytes) ==
                      DICTIONARY_SHA256_BYTES &&
                  DICTIONARY_SHA256_BYTES == crypto::SHA256_DIGEST_BYTES,
              "display.options dictionary_sha256 is one SHA-256");
static_assert(obduck_display_DisplayBundleV2_size == usb_protocol::MAX_DISPLAY_BUNDLE_BYTES,
              "object_service.hpp MAX_DISPLAY_BUNDLE_BYTES is the largest valid encoding");
static_assert(FORMAT_VERSION == usb_protocol::SUPPORTED_DISPLAY_BUNDLE_FORMAT,
              "the format this decoder reads is the one GetObjectStatus advertises");

// The enum numbers object_service.hpp spells out, and the last value of each enum. A value
// appended to display.proto fails here until model_profile(), model_kind() or the supported
// lists in bundle.hpp take it.
static_assert(obduck_display_DisplayProfile_DISPLAY_PROFILE_UNSPECIFIED ==
                      usb_protocol::DISPLAY_PROFILE_UNSPECIFIED &&
                  obduck_display_DisplayProfile_DISPLAY_PROFILE_WAVESHARE_143_SH8601 ==
                      usb_protocol::DISPLAY_PROFILE_WAVESHARE_143_SH8601 &&
                  obduck_display_DisplayProfile_DISPLAY_PROFILE_WAVESHARE_143_CO5300 ==
                      usb_protocol::DISPLAY_PROFILE_WAVESHARE_143_CO5300,
              "display.proto DisplayProfile and object_service.hpp differ");
static_assert(_obduck_display_DisplayProfile_MAX ==
                  obduck_display_DisplayProfile_DISPLAY_PROFILE_WAVESHARE_164_CO5300_V2,
              "a new DisplayProfile needs its row in model_profile() and panel_extent()");
static_assert(_obduck_display_WidgetKind_MAX == obduck_display_WidgetKind_WIDGET_KIND_XY,
              "a new WidgetKind needs its row in model_kind() and in gauge_ui");
static_assert(sizeof(SUPPORTED_GAUGE_STYLES) / sizeof(uint32_t) == _obduck_display_GaugeStyle_MAX &&
                  sizeof(SUPPORTED_DISPLAY_UNITS) / sizeof(uint32_t) ==
                      _obduck_display_DisplayUnit_MAX + 1u,
              "this image supports every display.proto value: a new one needs its row in "
              "bundle.hpp's lists and in the renderer");
#if defined(OBDUCK_GAUGE_VALUE_FONTS_BITMAP) && OBDUCK_GAUGE_VALUE_FONTS_BITMAP
static_assert(sizeof(SUPPORTED_VALUE_FONTS) / sizeof(uint32_t) <= _obduck_display_ValueFont_MAX,
              "the bitmap value-font option reports the faces it compiles (bundle.hpp)");
#else
static_assert(sizeof(SUPPORTED_VALUE_FONTS) / sizeof(uint32_t) == _obduck_display_ValueFont_MAX,
              "this image draws every display.proto value font: a new one needs its row in "
              "bundle.hpp's list and a face in gauge_render's fonts");
#endif
static_assert(sizeof(SUPPORTED_GAUGE_STYLES) / sizeof(uint32_t) <=
                      usb_protocol::MAX_SUPPORTED_GAUGE_STYLES &&
                  sizeof(SUPPORTED_VALUE_FONTS) / sizeof(uint32_t) <=
                      usb_protocol::MAX_SUPPORTED_VALUE_FONTS &&
                  sizeof(SUPPORTED_DISPLAY_UNITS) / sizeof(uint32_t) <=
                      usb_protocol::MAX_SUPPORTED_DISPLAY_UNITS,
              "GetObjectStatus can report every supported value (usb.options)");

// fw_gauge/partitions.csv sizes disp_a and disp_b at 8 sectors for format 2.
static_assert(DISPLAY_SLOT_PAYLOAD_OFFSET + usb_protocol::MAX_DISPLAY_BUNDLE_BYTES <= 0x8000,
              "a maximal bundle fits a 32 KB display slot, as fw_gauge/partitions.csv sizes "
              "disp_a and disp_b");

namespace {

using provisioning::StoreError;
using usb_protocol::DetailCode;
using usb_protocol::StatusCode;

struct Mapping {
    StatusCode status;
    uint32_t detail;
};

// docs/17 § CommitObjectTransfer outcomes. A registry code is reused wherever one already says
// the same thing; every other rule is BUNDLE_CONTENT_INVALID with the rule in human_detail.
Mapping map_rule(BundleRule rule) {
    switch (rule) {
        case BundleRule::DECODE_FAILED:
            return {StatusCode::INVALID_ARGUMENT, static_cast<uint32_t>(DetailCode::MALFORMED_PAYLOAD)};
        case BundleRule::FORMAT_UNSUPPORTED:
            return {StatusCode::UNSUPPORTED,
                    static_cast<uint32_t>(DetailCode::UNSUPPORTED_BUNDLE_FORMAT)};
        case BundleRule::DEVICE_MISMATCH:
        case BundleRule::HARDWARE_MISMATCH:
        case BundleRule::DISPLAY_PROFILE_MISMATCH:
            return {StatusCode::INVALID_ARGUMENT, static_cast<uint32_t>(DetailCode::WRONG_TARGET)};
        // The bundle is valid; what disagrees is the dictionary the device holds.
        case BundleRule::DICTIONARY_MISMATCH:
            return {StatusCode::WRONG_STATE, static_cast<uint32_t>(DetailCode::DICTIONARY_MISMATCH)};
        default:
            return {StatusCode::INVALID_ARGUMENT,
                    static_cast<uint32_t>(DetailCode::BUNDLE_CONTENT_INVALID)};
    }
}

bool foreign(const SlotRecord& record) {
    return record.checked && record.verdict.rule == BundleRule::DEVICE_MISMATCH;
}

template <std::size_t N, std::size_t M>
void copy_values(uint32_t (&out)[N], std::size_t& out_count, const uint32_t (&in)[M]) {
    static_assert(M <= N, "the reported list holds every supported value");
    for (std::size_t index = 0; index < M; index = index + 1) {
        out[index] = in[index];
    }
    out_count = M;
}

// D-100: the style, font and unit values this image draws, so a Console finds out before a
// transfer which bundles step 6 would refuse.
void fill_support(usb_protocol::DisplaySupport& out) {
    out.present = true;
    copy_values(out.gauge_styles, out.gauge_style_count, SUPPORTED_GAUGE_STYLES);
    copy_values(out.value_fonts, out.value_font_count, SUPPORTED_VALUE_FONTS);
    copy_values(out.display_units, out.display_unit_count, SUPPORTED_DISPLAY_UNITS);
}

void fill_stored(const SlotRecord& record, usb_protocol::StoredObjectStatus& out) {
    out.present = true;
    out.sha256.assign(record.info.object_sha256.data(), record.info.object_sha256.size());
    out.encoded_size = record.info.length;
    out.format_version = record.info.object_format;
}

}  // namespace

// --- DisplayTarget ------------------------------------------------------------------------

void DisplayTarget::set_configuration(const uint8_t* device_id, const char* hardware,
                                      const gauge_ui::SignalDictionary* dictionary) {
    device_id_ = device_id;
    hardware_ = hardware == nullptr ? "" : hardware;
    dictionary_ = dictionary;
}

// --- DisplayBundleStore -------------------------------------------------------------------

DisplayBundleStore::DisplayBundleStore(provisioning::SlotStorage& storage,
                                       DisplayBundleWorkspace& workspace)
    : workspace_(workspace),
      slots_(storage, workspace.slot_work, sizeof(workspace.slot_work)) {}

void DisplayBundleStore::judge(uint8_t slot, const DisplayTarget& target) {
    SlotRecord& record = records_[slot];
    record.checked = true;
    if (!slots_.read_payload(slot, record.info.length, workspace_.encoded,
                             sizeof(workspace_.encoded))) {
        // A slot that verified a moment ago and cannot be read now is refused, never trusted.
        record.verdict = BundleVerdict();
        record.verdict.rule = BundleRule::DECODE_FAILED;
        return;
    }
    BundleExpectation expected;
    expected.stage = BundleStage::BOOT;
    expected.device_id = target.device_id();
    expected.hardware = target.hardware();
    record.verdict = check_bundle(workspace_.encoded, record.info.length, expected,
                                  workspace_.decoded, workspace_.candidate);
    record.accepted = record.verdict.ok();
    const obduck_display_DisplayBundleV2& message = workspace_.decoded.message;
    if (record.verdict.rule != BundleRule::DECODE_FAILED &&
        message.dictionary_sha256.size == DICTIONARY_SHA256_BYTES) {
        record.has_dictionary_sha256 = true;
        std::memcpy(record.dictionary_sha256, message.dictionary_sha256.bytes,
                    DICTIONARY_SHA256_BYTES);
    }
}

bool DisplayBundleStore::select_at_boot(const DisplayTarget& target,
                                        gauge_ui::DisplayLayout& layout_out) {
    for (uint8_t slot = 0; slot < DISPLAY_SLOT_COUNT; slot = slot + 1) {
        records_[slot] = SlotRecord();
    }
    in_use_slot_ = DISPLAY_SLOT_NONE;
    active_slot_ = DISPLAY_SLOT_NONE;
    boot_outcome_ = usb_protocol::OBJECT_BOOT_OUTCOME_NONE;
    boot_rule_ = BundleRule::OK;
    built_in_layout_ = false;

    // FACTORY: no stable ID for a bundle to name. Nothing is considered and nothing renders.
    if (target.device_id() == nullptr) {
        return false;
    }

    for (uint8_t slot = 0; slot < DISPLAY_SLOT_COUNT; slot = slot + 1) {
        records_[slot].info = slots_.inspect(slot);
    }

    // Newest first, by sequence. Two valid slots with one sequence cannot come from a commit;
    // if storage shows it anyway, slot 0 goes first, so the order is still fixed.
    uint8_t order[DISPLAY_SLOT_COUNT] = {0, 1};
    if (records_[1].info.valid &&
        (!records_[0].info.valid || records_[1].info.sequence > records_[0].info.sequence)) {
        order[0] = 1;
        order[1] = 0;
    }

    uint8_t first_refused = DISPLAY_SLOT_NONE;   // the newest refused slot for this device
    uint8_t first_foreign = DISPLAY_SLOT_NONE;
    for (uint8_t position = 0; position < DISPLAY_SLOT_COUNT; position = position + 1) {
        const uint8_t slot = order[position];
        if (!records_[slot].info.valid) {
            continue;   // torn or empty: never verified, so never a candidate
        }
        judge(slot, target);
        const SlotRecord& record = records_[slot];
        if (record.accepted) {
            if (in_use_slot_ == DISPLAY_SLOT_NONE) {
                in_use_slot_ = slot;
                layout_out = workspace_.candidate;
            }
        } else if (foreign(record)) {
            if (first_foreign == DISPLAY_SLOT_NONE) {
                first_foreign = slot;
            }
        } else if (in_use_slot_ == DISPLAY_SLOT_NONE && first_refused == DISPLAY_SLOT_NONE) {
            first_refused = slot;
        }
    }

    active_slot_ = in_use_slot_;
    if (in_use_slot_ != DISPLAY_SLOT_NONE) {
        if (first_refused != DISPLAY_SLOT_NONE) {
            boot_outcome_ = usb_protocol::OBJECT_BOOT_OUTCOME_FELL_BACK;
            boot_rule_ = records_[first_refused].verdict.rule;
        } else {
            boot_outcome_ = usb_protocol::OBJECT_BOOT_OUTCOME_ACTIVE;
        }
        return true;
    }

    // Q8: with no acceptable bundle the Gauge shows its built-in layout, with a notice.
    built_in_layout_ = true;
    if (first_refused != DISPLAY_SLOT_NONE) {
        boot_outcome_ = usb_protocol::OBJECT_BOOT_OUTCOME_REFUSED;
        boot_rule_ = records_[first_refused].verdict.rule;
    } else {
        boot_outcome_ = usb_protocol::OBJECT_BOOT_OUTCOME_NONE;
        if (first_foreign != DISPLAY_SLOT_NONE) {
            boot_rule_ = records_[first_foreign].verdict.rule;
        }
    }
    return false;
}

StoreError DisplayBundleStore::commit(const uint8_t* payload, std::size_t length,
                                      uint32_t object_format, const uint8_t* dictionary_sha256) {
    if (payload == nullptr && length != 0) {
        return StoreError::INVALID_ARGUMENT;
    }
    if (length > slots_.max_payload()) {
        return StoreError::TOO_LARGE;
    }

    // The sequence rests on what storage holds now, not on what boot cached.
    const SlotInfo current[DISPLAY_SLOT_COUNT] = {slots_.inspect(0), slots_.inspect(1)};
    uint32_t highest = 0;
    uint8_t newest = DISPLAY_SLOT_NONE;
    for (uint8_t slot = 0; slot < DISPLAY_SLOT_COUNT; slot = slot + 1) {
        if (current[slot].valid && (newest == DISPLAY_SLOT_NONE || current[slot].sequence > highest)) {
            highest = current[slot].sequence;
            newest = slot;
        }
    }

    // The slot not in use. With nothing on screen, the slot that is not the newest, so the
    // most recent bundle survives one more install.
    uint8_t target = 0;
    if (in_use_slot_ != DISPLAY_SLOT_NONE) {
        target = in_use_slot_ == 0 ? 1 : 0;
    } else if (newest != DISPLAY_SLOT_NONE) {
        target = newest == 0 ? 1 : 0;
    }
    const uint32_t sequence = newest == DISPLAY_SLOT_NONE ? 1 : highest + 1;

    // From the first erase on, the target slot no longer holds what boot judged.
    records_[target] = SlotRecord();
    if (active_slot_ == target) {
        active_slot_ = DISPLAY_SLOT_NONE;
    }
    const StoreError stored = slots_.write(target, payload, length, sequence, object_format);
    if (stored != StoreError::OK) {
        return stored;
    }

    SlotRecord& record = records_[target];
    record.info = slots_.inspect(target);
    record.checked = true;
    record.accepted = true;
    if (dictionary_sha256 != nullptr) {
        record.has_dictionary_sha256 = true;
        std::memcpy(record.dictionary_sha256, dictionary_sha256, DICTIONARY_SHA256_BYTES);
    }
    active_slot_ = target;
    return StoreError::OK;
}

// --- DisplayBundleActivator ---------------------------------------------------------------

DisplayBundleActivator::DisplayBundleActivator(DisplayBundleStore& store,
                                               const DisplayTarget& target)
    : store_(store), target_(target) {}

usb_protocol::ObjectActivationResult DisplayBundleActivator::refuse(StatusCode status,
                                                                    uint32_t detail,
                                                                    const char* rule,
                                                                    bool bytes_examined,
                                                                    const BundleVerdict* verdict) {
    int written = std::snprintf(reason_, sizeof(reason_), "%s", rule);
    if (verdict != nullptr) {
        const uint8_t indices[4] = {verdict->view_index, verdict->widget_index,
                                    verdict->channel_index, verdict->style_index};
        const char* const names[4] = {"view", "widget", "channel", "style"};
        for (std::size_t index = 0; index < 4; index = index + 1) {
            if (indices[index] == INDEX_NONE || written < 0 ||
                static_cast<std::size_t>(written) >= sizeof(reason_)) {
                continue;
            }
            const std::size_t used = static_cast<std::size_t>(written);
            const int more = std::snprintf(reason_ + used, sizeof(reason_) - used, " %s %u",
                                           names[index], static_cast<unsigned>(indices[index]));
            written = more < 0 ? written : written + more;
        }
    }
    usb_protocol::ObjectActivationResult result;
    result.activated = false;
    result.bytes_examined = bytes_examined;
    result.status = status;
    result.detail_code = detail;
    result.reason = reason_;
    return result;
}

bool DisplayBundleActivator::matches_active(const usb_protocol::Sha256& sha256,
                                            uint64_t encoded_size) const {
    const uint8_t slot = store_.active_slot();
    if (slot == DISPLAY_SLOT_NONE || sha256.length() != crypto::SHA256_DIGEST_BYTES) {
        return false;
    }
    const SlotRecord& record = store_.record(slot);
    return record.info.valid && record.info.length == encoded_size &&
           std::memcmp(record.info.object_sha256.data(), sha256.data(),
                       crypto::SHA256_DIGEST_BYTES) == 0;
}

usb_protocol::ObjectActivationResult DisplayBundleActivator::activate(
    const usb_protocol::ObjectStagingStore& staging, std::size_t length,
    const usb_protocol::ObjectManifest& manifest) {
    DisplayBundleWorkspace& workspace = store_.workspace();

    if (manifest.object_type != usb_protocol::OBJECT_TYPE_DISPLAY_BUNDLE) {
        return refuse(StatusCode::UNSUPPORTED,
                      static_cast<uint32_t>(DetailCode::OBJECT_TYPE_UNSUPPORTED),
                      "OBJECT_TYPE_UNSUPPORTED", false);
    }
    // Begin bounded the size by the advertised maximum; the buffer is a limit of its own, and a
    // device must refuse rather than overrun it. The size is the staged object's own, so this
    // judges it: no retry of these bytes fits either.
    if (length > sizeof(workspace.encoded) || length > store_.max_payload()) {
        return refuse(StatusCode::OUT_OF_SPACE, static_cast<uint32_t>(DetailCode::BUNDLE_TOO_LARGE),
                      "BUNDLE_TOO_LARGE", true);
    }
    // The device's state, before the bytes are read: staging is kept (D-085).
    if (!target_.provisioned()) {
        return refuse(StatusCode::WRONG_STATE, static_cast<uint32_t>(DetailCode::NOT_PROVISIONED),
                      "NOT_PROVISIONED", false);
    }
    // docs/17: staged bytes equal to the active object are OK, already_active, no slot written
    // and no restart. Before the panel check: re-sending what is installed needs no panel.
    if (matches_active(manifest.sha256, length)) {
        usb_protocol::ObjectActivationResult result;
        result.already_active = true;
        return result;
    }
    // object_service.hpp: a panel that did not identify refuses every display bundle, as
    // BeginObjectTransfer does. A transfer staged in an earlier boot can reach a commit here.
    if (target_.display_profile() == usb_protocol::DISPLAY_PROFILE_UNSPECIFIED) {
        return refuse(StatusCode::WRONG_STATE,
                      static_cast<uint32_t>(DetailCode::DISPLAY_UNAVAILABLE),
                      "DISPLAY_UNAVAILABLE", false);
    }
    if (length != 0 && !staging.read(0, workspace.encoded, length)) {
        // Nothing examined the bytes, as when the dispatcher's read failed during the hash:
        // staging is kept (D-099).
        return refuse(StatusCode::INTERNAL_ERROR, static_cast<uint32_t>(DetailCode::NONE),
                      "STAGING_READ_FAILED", false);
    }

    BundleExpectation expected;
    expected.stage = BundleStage::INSTALL;
    expected.device_id = target_.device_id();
    expected.hardware = target_.hardware();
    expected.manifest_format_version = manifest.format_version;
    expected.panel_profile = target_.display_profile();
    expected.dictionary = target_.dictionary();
    const BundleVerdict verdict = check_bundle(workspace.encoded, length, expected,
                                               workspace.decoded, workspace.candidate);
    if (!verdict.ok()) {
        const Mapping mapping = map_rule(verdict.rule);
        return refuse(mapping.status, mapping.detail, bundle_rule_name(verdict.rule), true,
                      &verdict);
    }

    // Persisted before the dispatcher is told anything, so "activated" means it survives the
    // restart and not merely that it passed validation.
    const StoreError stored =
        store_.commit(workspace.encoded, length, workspace.decoded.message.format_version,
                      workspace.decoded.message.dictionary_sha256.bytes);
    if (stored != StoreError::OK) {
        return refuse(StatusCode::INTERNAL_ERROR,
                      static_cast<uint32_t>(DetailCode::CONFIGURATION_STORE_FAILED),
                      provisioning::store_error_name(stored), true);
    }

    usb_protocol::ObjectActivationResult result;
    result.activated = true;
    return result;
}

// --- DisplayBundleStatus ------------------------------------------------------------------

DisplayBundleStatus::DisplayBundleStatus(const DisplayBundleStore& store,
                                         const DisplayTarget& target)
    : store_(store), target_(target) {}

bool DisplayBundleStatus::accepts(uint32_t object_type) const {
    return object_type == usb_protocol::OBJECT_TYPE_DISPLAY_BUNDLE;
}

void DisplayBundleStatus::object_status(uint32_t object_type,
                                        usb_protocol::ObjectStatus& out) const {
    out = usb_protocol::ObjectStatus();
    if (!accepts(object_type)) {
        return;
    }
    out.supported_formats[0] = FORMAT_VERSION;
    out.supported_format_count = 1;
    const std::size_t limit = store_.max_payload();
    out.max_encoded_bytes = static_cast<uint32_t>(
        limit < usb_protocol::MAX_DISPLAY_BUNDLE_BYTES ? limit
                                                       : usb_protocol::MAX_DISPLAY_BUNDLE_BYTES);

    const uint8_t active = store_.active_slot();
    if (active != DISPLAY_SLOT_NONE) {
        const SlotRecord& record = store_.record(active);
        fill_stored(record, out.active);
        const gauge_ui::SignalDictionary* dictionary = target_.dictionary();
        out.dictionary_current =
            record.has_dictionary_sha256 && dictionary != nullptr && dictionary->is_parsed() &&
            std::memcmp(record.dictionary_sha256, dictionary->identity().data(),
                        DICTIONARY_SHA256_BYTES) == 0;
        // docs/17: previous is the other slot when it is acceptable for this device.
        const uint8_t other = active == 0 ? 1 : 0;
        const SlotRecord& previous = store_.record(other);
        if (previous.info.valid && previous.accepted) {
            fill_stored(previous, out.previous);
        }
    }

    out.boot_outcome = store_.boot_outcome();
    if (store_.boot_rule() != BundleRule::OK) {
        out.boot_detail.assign(bundle_rule_name(store_.boot_rule()));
    }
    out.has_display = true;
    out.display_profile = target_.display_profile();
    out.built_in_layout = store_.built_in_layout();
    fill_support(out.display_support);
}

}  // namespace display_bundle
}  // namespace obduck
