// The display slots across restarts: boot selection, the fallback, committing to the slot not
// in use, and power cuts at every byte and every erase of a commit (D-094, docs/17 § At boot).
//
// The one trap this file exists for (P1 § 4): after a FELL_BACK boot the Gauge shows the OLDER
// slot. A store that commits to "the slot that is not the newest", as ConfigStore does, would
// erase the layout on screen. Every fallback test below checks that the layout in use survives
// a commit, and a power cut at any point of one.

#include "display_bundle_test_support.hpp"

#include "obduck/usb_protocol/dispatcher.hpp"

#include "obduck_test.hpp"

#include <string>
#include <vector>

using namespace obduck::display_bundle;  // NOLINT: a test of one component's whole surface
using namespace obduck::display_bundle::test_support;  // NOLINT

using obduck::usb_protocol::DetailCode;
using obduck::usb_protocol::ObjectActivationResult;
using obduck::usb_protocol::ObjectStatus;
using obduck::usb_protocol::StatusCode;
using obduck::vectors::JsonValue;

namespace {

std::vector<uint8_t> case_bytes(const std::string& name) {
    const char* const sections[] = {"encode", "decode_only", "refused", "dictionary"};
    for (const char* section : sections) {
        const JsonValue& cases = fixture().root.at(section);
        for (std::size_t index = 0; index < cases.size(); index++) {
            if (cases.at(index).at("name").as_string() == name) {
                return hex_bytes(cases.at(index).at("hex").as_string());
            }
        }
    }
    std::abort();
}

// Two bundles this Gauge accepts, and one it refuses at boot with a valid slot digest.
const std::vector<uint8_t>& bundle_x() {
    static const std::vector<uint8_t> bytes = case_bytes("minimal");
    return bytes;
}

const std::vector<uint8_t>& bundle_y() {
    static const std::vector<uint8_t> bytes = case_bytes("kind_dial");
    return bytes;
}

const std::vector<uint8_t>& refused_at_boot() {
    static const std::vector<uint8_t> bytes = case_bytes("format_3");
    return bytes;
}

std::string active_hex(const ObjectStatus& status) {
    return status.active.present ? sha_hex(status.active.sha256) : std::string("none");
}

std::string previous_hex(const ObjectStatus& status) {
    return status.previous.present ? sha_hex(status.previous.sha256) : std::string("none");
}

std::string detail_text(const ObjectStatus& status) {
    return std::string(status.boot_detail.data(), status.boot_detail.length());
}

std::string slot_hex(GaugeRig& rig, uint8_t slot) {
    DisplaySlotStore raw(rig.slots(), rig.workspace().slot_work, sizeof(rig.workspace().slot_work));
    const SlotInfo info = raw.inspect(slot);
    if (!info.valid) {
        return "invalid";
    }
    return obduck::vectors::hex_from_bytes(info.object_sha256.data(), info.object_sha256.size());
}

// The FELL_BACK state: X accepted in slot 0 (sequence 1), a refused bundle newer in slot 1.
void make_fallback(GaugeRig& rig) {
    rig.plant(0, bundle_x(), 1);
    rig.plant(1, refused_at_boot(), 2);
    rig.reboot();
}

}  // namespace

OBDUCK_TEST(nothing_stored_shows_the_built_in_layout) {
    GaugeRig rig;
    OBDUCK_CHECK(!rig.has_layout());
    const ObjectStatus status = rig.status();
    OBDUCK_CHECK_EQ(status.boot_outcome, obduck::usb_protocol::OBJECT_BOOT_OUTCOME_NONE);
    OBDUCK_CHECK(status.built_in_layout);
    OBDUCK_CHECK(!status.active.present);
    OBDUCK_CHECK_EQ(detail_text(status), std::string(""));
}

OBDUCK_TEST(factory_considers_no_layout_and_renders_nothing) {
    GaugeRig rig;
    rig.plant(0, bundle_x(), 1);
    OBDUCK_CHECK(!rig.reboot(false));
    const ObjectStatus status = rig.status();
    OBDUCK_CHECK_EQ(status.boot_outcome, obduck::usb_protocol::OBJECT_BOOT_OUTCOME_NONE);
    OBDUCK_CHECK(!status.built_in_layout);
    OBDUCK_CHECK(!status.active.present);

    const ObjectActivationResult result = rig.install(bundle_y());
    OBDUCK_CHECK(!result.activated);
    OBDUCK_CHECK(result.status == StatusCode::WRONG_STATE);
    OBDUCK_CHECK_EQ(result.detail_code, static_cast<uint32_t>(DetailCode::NOT_PROVISIONED));
}

OBDUCK_TEST(an_install_persists_to_a_slot_and_is_active_after_the_restart) {
    GaugeRig rig;
    const ObjectActivationResult result = rig.install(bundle_x());
    OBDUCK_CHECK(result.activated);
    OBDUCK_CHECK_EQ(active_hex(rig.status()), sha_hex_of(bundle_x()));
    // The screen does not change until the restart.
    OBDUCK_CHECK(rig.status().built_in_layout);

    OBDUCK_CHECK(rig.reboot());
    const ObjectStatus status = rig.status();
    OBDUCK_CHECK_EQ(status.boot_outcome, obduck::usb_protocol::OBJECT_BOOT_OUTCOME_ACTIVE);
    OBDUCK_CHECK_EQ(active_hex(status), sha_hex_of(bundle_x()));
    OBDUCK_CHECK_EQ(status.active.encoded_size, static_cast<uint64_t>(bundle_x().size()));
    OBDUCK_CHECK_EQ(status.active.format_version, FORMAT_VERSION);
    OBDUCK_CHECK_EQ(previous_hex(status), std::string("none"));
    OBDUCK_CHECK(!status.built_in_layout);
    OBDUCK_CHECK(status.dictionary_current);
    OBDUCK_CHECK(status.has_display);
    OBDUCK_CHECK_EQ(status.display_profile, rig.panel());
    OBDUCK_CHECK_EQ(status.supported_format_count, static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(status.supported_formats[0], 2u);
    OBDUCK_CHECK_EQ(status.max_encoded_bytes, obduck::usb_protocol::MAX_DISPLAY_BUNDLE_BYTES);
    // D-100: every GaugeStyle, ValueFont and DisplayUnit value display.proto lists.
    const obduck::usb_protocol::DisplaySupport& support = status.display_support;
    OBDUCK_CHECK(support.present);
    OBDUCK_CHECK_EQ(support.gauge_style_count, static_cast<std::size_t>(7));
    OBDUCK_CHECK_EQ(support.gauge_styles[0], 1u);
    OBDUCK_CHECK_EQ(support.gauge_styles[6], 7u);
    OBDUCK_CHECK_EQ(support.value_font_count, static_cast<std::size_t>(19));
    OBDUCK_CHECK_EQ(support.value_fonts[18], 19u);
    OBDUCK_CHECK_EQ(support.display_unit_count, static_cast<std::size_t>(15));
    OBDUCK_CHECK_EQ(support.display_units[0], 0u);
    OBDUCK_CHECK_EQ(support.display_units[14], 14u);
    OBDUCK_CHECK_EQ(std::string(rig.layout().views[0].name), std::string("Main"));
    OBDUCK_CHECK_EQ(rig.slots().illegal_programs, static_cast<std::size_t>(0));
}

OBDUCK_TEST(rollback_by_reinstalling_swaps_active_and_previous) {
    GaugeRig rig;
    OBDUCK_CHECK(rig.install(bundle_x()).activated);
    rig.reboot();
    OBDUCK_CHECK(rig.install(bundle_y()).activated);
    rig.reboot();
    ObjectStatus status = rig.status();
    OBDUCK_CHECK_EQ(active_hex(status), sha_hex_of(bundle_y()));
    OBDUCK_CHECK_EQ(previous_hex(status), sha_hex_of(bundle_x()));

    OBDUCK_CHECK(rig.install(bundle_x()).activated);
    rig.reboot();
    status = rig.status();
    OBDUCK_CHECK_EQ(status.boot_outcome, obduck::usb_protocol::OBJECT_BOOT_OUTCOME_ACTIVE);
    OBDUCK_CHECK_EQ(active_hex(status), sha_hex_of(bundle_x()));
    OBDUCK_CHECK_EQ(previous_hex(status), sha_hex_of(bundle_y()));
}

OBDUCK_TEST(the_active_bundle_again_is_already_active_and_writes_nothing) {
    GaugeRig rig;
    OBDUCK_CHECK(rig.install(bundle_x()).activated);
    rig.reboot();
    const std::vector<uint8_t> before = rig.slots().image();
    OBDUCK_CHECK(rig.activator().matches_active(
        obduck::usb_protocol::ObjectManifest(
            manifest_for(bundle_x(), rig.device_id().data(), rig.hardware().c_str()))
            .sha256,
        bundle_x().size()));

    const ObjectActivationResult result = rig.install(bundle_x());
    OBDUCK_CHECK(!result.activated);
    OBDUCK_CHECK(result.already_active);
    OBDUCK_CHECK(result.status == StatusCode::OK);
    OBDUCK_CHECK(rig.slots().image() == before);
}

OBDUCK_TEST(a_refused_newest_slot_falls_back_to_the_other) {
    GaugeRig rig;
    make_fallback(rig);
    OBDUCK_CHECK(rig.has_layout());
    const ObjectStatus status = rig.status();
    OBDUCK_CHECK_EQ(status.boot_outcome, obduck::usb_protocol::OBJECT_BOOT_OUTCOME_FELL_BACK);
    OBDUCK_CHECK_EQ(detail_text(status), std::string("FORMAT_UNSUPPORTED"));
    OBDUCK_CHECK_EQ(active_hex(status), sha_hex_of(bundle_x()));
    OBDUCK_CHECK_EQ(previous_hex(status), std::string("none"));
    OBDUCK_CHECK(!status.built_in_layout);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(rig.store().in_use_slot()), 0u);
}

OBDUCK_TEST(a_commit_after_a_fallback_overwrites_the_refused_slot_never_the_one_on_screen) {
    GaugeRig rig;
    make_fallback(rig);
    const std::string on_screen = slot_hex(rig, 0);
    OBDUCK_CHECK_EQ(on_screen, sha_hex_of(bundle_x()));

    OBDUCK_CHECK(rig.install(bundle_y()).activated);
    OBDUCK_CHECK_EQ(slot_hex(rig, 0), on_screen);
    OBDUCK_CHECK_EQ(slot_hex(rig, 1), sha_hex_of(bundle_y()));

    OBDUCK_CHECK(rig.reboot());
    const ObjectStatus status = rig.status();
    OBDUCK_CHECK_EQ(status.boot_outcome, obduck::usb_protocol::OBJECT_BOOT_OUTCOME_ACTIVE);
    OBDUCK_CHECK_EQ(active_hex(status), sha_hex_of(bundle_y()));
    OBDUCK_CHECK_EQ(previous_hex(status), sha_hex_of(bundle_x()));
}

OBDUCK_TEST(the_fallback_is_symmetric_in_the_slots) {
    GaugeRig rig;
    rig.plant(1, bundle_x(), 4);
    rig.plant(0, refused_at_boot(), 5);
    OBDUCK_CHECK(rig.reboot());
    OBDUCK_CHECK_EQ(rig.status().boot_outcome, obduck::usb_protocol::OBJECT_BOOT_OUTCOME_FELL_BACK);
    OBDUCK_CHECK(rig.install(bundle_y()).activated);
    OBDUCK_CHECK_EQ(slot_hex(rig, 1), sha_hex_of(bundle_x()));
    OBDUCK_CHECK_EQ(slot_hex(rig, 0), sha_hex_of(bundle_y()));
    rig.reboot();
    OBDUCK_CHECK_EQ(active_hex(rig.status()), sha_hex_of(bundle_y()));
}

OBDUCK_TEST(a_power_cut_anywhere_in_a_commit_after_a_fallback_keeps_the_layout_on_screen) {
    GaugeRig rig;
    make_fallback(rig);
    const std::vector<uint8_t> image = rig.slots().image();
    const std::string x = sha_hex_of(bundle_x());
    const std::string y = sha_hex_of(bundle_y());

    std::size_t cuts = 0;
    std::size_t became_y = 0;
    std::string failure;
    for (std::size_t budget = 0;; budget++) {
        rig.slots().restore(image);
        rig.reboot();
        rig.power().set_budget(budget);
        const ObjectActivationResult result = rig.install(bundle_y());
        const bool completed = result.activated;
        const bool shown = rig.reboot();
        const ObjectStatus status = rig.status();
        const std::string active = active_hex(status);
        if (!shown || slot_hex(rig, 0) != x || (active != x && active != y) ||
            (completed && active != y)) {
            failure = "budget " + std::to_string(budget) + ": shown " + std::to_string(shown) +
                      ", slot 0 " + slot_hex(rig, 0) + ", active " + active;
            break;
        }
        if (active == y) {
            became_y++;
        }
        if (completed) {
            break;
        }
        cuts++;
    }
    OBDUCK_CHECK_EQ(failure, std::string(""));
    // Every cut point: three sector erases, then each payload, header and digest byte.
    OBDUCK_CHECK_EQ(cuts, SLOT_BYTES / FLASH_SECTOR + bundle_y().size() + DISPLAY_SLOT_PAYLOAD_OFFSET);
    OBDUCK_CHECK(became_y >= 1);
    OBDUCK_CHECK_EQ(rig.slots().illegal_programs, static_cast<std::size_t>(0));
}

OBDUCK_TEST(a_power_cut_anywhere_in_a_commit_leaves_one_complete_bundle) {
    GaugeRig rig;
    OBDUCK_CHECK(rig.install(bundle_x()).activated);
    rig.reboot();
    OBDUCK_CHECK(rig.install(bundle_y()).activated);
    rig.reboot();   // Y in use, X previous
    const std::vector<uint8_t> image = rig.slots().image();
    const std::string x = sha_hex_of(bundle_x());
    const std::string y = sha_hex_of(bundle_y());

    // Reinstall X over the slot that holds it: at every cut, Y or X, complete.
    std::string failure;
    std::size_t budget = 0;
    for (;; budget++) {
        rig.slots().restore(image);
        rig.reboot();
        rig.power().set_budget(budget);
        const bool completed = rig.install(bundle_x()).activated;
        const bool shown = rig.reboot();
        const std::string active = active_hex(rig.status());
        if (!shown || (active != x && active != y) || (completed && active != x)) {
            failure = "budget " + std::to_string(budget) + ": active " + active;
            break;
        }
        if (completed) {
            break;
        }
    }
    OBDUCK_CHECK_EQ(failure, std::string(""));
    OBDUCK_CHECK_EQ(budget, SLOT_BYTES / FLASH_SECTOR + bundle_x().size() + DISPLAY_SLOT_PAYLOAD_OFFSET);
}

OBDUCK_TEST(a_store_failure_is_reported_and_leaves_the_active_object) {
    GaugeRig rig;
    OBDUCK_CHECK(rig.install(bundle_x()).activated);
    rig.reboot();
    rig.power().set_budget(0);
    const ObjectActivationResult result = rig.install(bundle_y());
    OBDUCK_CHECK(!result.activated);
    OBDUCK_CHECK(result.status == StatusCode::INTERNAL_ERROR);
    OBDUCK_CHECK_EQ(result.detail_code,
                    static_cast<uint32_t>(obduck::usb_protocol::DetailCode::CONFIGURATION_STORE_FAILED));
    // D-085: bytes that passed and could not be kept were examined; staging goes.
    OBDUCK_CHECK(result.bytes_examined);
    OBDUCK_CHECK_EQ(active_hex(rig.status()), sha_hex_of(bundle_x()));
    rig.reboot();
    OBDUCK_CHECK_EQ(active_hex(rig.status()), sha_hex_of(bundle_x()));
}

OBDUCK_TEST(a_format_1_bundle_left_in_a_slot_boots_the_built_in_layout) {
    // D-100: a Gauge decodes one format. A Gauge flashed with this build over a format 1
    // layout keeps the slot's bytes, refuses them at boot, and shows its built-in layout with
    // the notice (D-094's fallback) until a format 2 bundle is installed.
    GaugeRig rig;
    DisplaySlotStore raw(rig.slots(), rig.workspace().slot_work, sizeof(rig.workspace().slot_work));
    const std::vector<uint8_t> format_1 = case_bytes("format_1_bundle");
    OBDUCK_CHECK(raw.write(0, format_1.data(), format_1.size(), 1, 1) ==
                 obduck::provisioning::StoreError::OK);
    OBDUCK_CHECK(!rig.reboot());
    const ObjectStatus status = rig.status();
    OBDUCK_CHECK_EQ(status.boot_outcome, obduck::usb_protocol::OBJECT_BOOT_OUTCOME_REFUSED);
    OBDUCK_CHECK_EQ(detail_text(status), std::string("FORMAT_UNSUPPORTED"));
    OBDUCK_CHECK(status.built_in_layout);
    OBDUCK_CHECK(!status.active.present);

    // The next install writes the other slot and is shown after the restart.
    OBDUCK_CHECK(rig.install(bundle_x()).activated);
    OBDUCK_CHECK(rig.reboot());
    OBDUCK_CHECK_EQ(rig.status().boot_outcome, obduck::usb_protocol::OBJECT_BOOT_OUTCOME_ACTIVE);
    OBDUCK_CHECK(!rig.status().built_in_layout);
}

OBDUCK_TEST(neither_slot_acceptable_shows_the_built_in_layout_and_names_the_newest_rule) {
    GaugeRig rig;
    rig.plant(0, case_bytes("format_0"), 1);
    rig.plant(1, case_bytes("width_0"), 2);
    OBDUCK_CHECK(!rig.reboot());
    const ObjectStatus status = rig.status();
    OBDUCK_CHECK_EQ(status.boot_outcome, obduck::usb_protocol::OBJECT_BOOT_OUTCOME_REFUSED);
    OBDUCK_CHECK_EQ(detail_text(status), std::string("BOUNDS_INVALID"));
    OBDUCK_CHECK(status.built_in_layout);
    OBDUCK_CHECK(!status.active.present);

    // With nothing on screen, the commit spares the newest slot.
    OBDUCK_CHECK(rig.install(bundle_x()).activated);
    OBDUCK_CHECK_EQ(slot_hex(rig, 0), sha_hex_of(bundle_x()));
    OBDUCK_CHECK(rig.reboot());
    OBDUCK_CHECK_EQ(rig.status().boot_outcome, obduck::usb_protocol::OBJECT_BOOT_OUTCOME_ACTIVE);
}

OBDUCK_TEST(a_newest_slot_torn_by_a_power_cut_leaves_the_other_active) {
    GaugeRig rig;
    rig.plant(0, bundle_x(), 1);
    rig.plant(1, bundle_y(), 2);
    rig.slots().raw(1)[DISPLAY_SLOT_PAYLOAD_OFFSET + 7] ^= 0x01u;
    OBDUCK_CHECK(rig.reboot());
    const ObjectStatus status = rig.status();
    OBDUCK_CHECK_EQ(status.boot_outcome, obduck::usb_protocol::OBJECT_BOOT_OUTCOME_ACTIVE);
    OBDUCK_CHECK_EQ(active_hex(status), sha_hex_of(bundle_x()));
    OBDUCK_CHECK_EQ(previous_hex(status), std::string("none"));
    OBDUCK_CHECK_EQ(detail_text(status), std::string(""));
}

OBDUCK_TEST(another_devices_bundles_are_ignored_as_nothing_stored) {
    // docs/17: after the provisioning partitions are erased the display slots target a stable
    // ID the Gauge no longer has, "so they are ignored".
    GaugeRig rig;
    rig.plant(0, case_bytes("another_device"), 1);
    OBDUCK_CHECK(!rig.reboot());
    ObjectStatus status = rig.status();
    OBDUCK_CHECK_EQ(status.boot_outcome, obduck::usb_protocol::OBJECT_BOOT_OUTCOME_NONE);
    OBDUCK_CHECK(status.built_in_layout);
    OBDUCK_CHECK_EQ(detail_text(status), std::string("DEVICE_MISMATCH"));

    // And a newer foreign slot does not make an accepted older one a fallback.
    rig.plant(0, bundle_x(), 1);
    rig.plant(1, case_bytes("another_device"), 2);
    OBDUCK_CHECK(rig.reboot());
    status = rig.status();
    OBDUCK_CHECK_EQ(status.boot_outcome, obduck::usb_protocol::OBJECT_BOOT_OUTCOME_ACTIVE);
    OBDUCK_CHECK_EQ(active_hex(status), sha_hex_of(bundle_x()));
}

OBDUCK_TEST(a_layout_compiled_against_another_dictionary_boots_with_dictionary_current_false) {
    GaugeRig rig;
    rig.plant(0, case_bytes("another_dictionary"), 1);
    OBDUCK_CHECK(rig.reboot());
    const ObjectStatus status = rig.status();
    OBDUCK_CHECK_EQ(status.boot_outcome, obduck::usb_protocol::OBJECT_BOOT_OUTCOME_ACTIVE);
    OBDUCK_CHECK(!status.dictionary_current);
}

OBDUCK_TEST(a_commit_with_no_panel_running_is_display_unavailable) {
    GaugeRig rig;
    rig.target().set_display_profile(obduck::usb_protocol::DISPLAY_PROFILE_UNSPECIFIED);
    const ObjectActivationResult result = rig.install(bundle_x());
    OBDUCK_CHECK(!result.activated);
    OBDUCK_CHECK(result.status == StatusCode::WRONG_STATE);
    OBDUCK_CHECK_EQ(result.detail_code, static_cast<uint32_t>(DetailCode::DISPLAY_UNAVAILABLE));
    // Refused on the device's state, before the bytes were read: the dispatcher keeps staging.
    OBDUCK_CHECK(!result.bytes_examined);
    OBDUCK_CHECK_EQ(rig.status().display_profile, obduck::usb_protocol::DISPLAY_PROFILE_UNSPECIFIED);
    OBDUCK_CHECK(!rig.status().active.present);
}

OBDUCK_TEST(a_commit_with_no_configuration_is_not_provisioned_before_the_bytes_are_read) {
    GaugeRig rig;
    rig.reboot(false);
    const ObjectActivationResult result = rig.install(bundle_x());
    OBDUCK_CHECK(!result.activated);
    OBDUCK_CHECK(result.status == StatusCode::WRONG_STATE);
    OBDUCK_CHECK_EQ(result.detail_code, static_cast<uint32_t>(DetailCode::NOT_PROVISIONED));
    OBDUCK_CHECK(!result.bytes_examined);
}

OBDUCK_TEST(a_content_refusal_says_the_bytes_were_examined) {
    GaugeRig rig;
    const ObjectActivationResult result = rig.install(case_bytes("another_dictionary"));
    OBDUCK_CHECK(!result.activated);
    OBDUCK_CHECK_EQ(result.detail_code, static_cast<uint32_t>(DetailCode::DICTIONARY_MISMATCH));
    OBDUCK_CHECK(result.bytes_examined);
}

// D-099: a staging read that fails after the dispatcher's SHA-256 matched examined nothing, so
// the dispatcher keeps the transfer staged for the same commit to try again.
OBDUCK_TEST(a_staging_read_fault_says_the_bytes_were_not_examined) {
    GaugeRig rig;
    MemoryStaging staging;
    staging.load(bundle_x());
    staging.fail_read = true;
    const ObjectActivationResult result = rig.activator().activate(
        staging, bundle_x().size(),
        manifest_for(bundle_x(), rig.device_id().data(), rig.hardware().c_str()));
    OBDUCK_CHECK(!result.activated);
    OBDUCK_CHECK(result.status == StatusCode::INTERNAL_ERROR);
    OBDUCK_CHECK_EQ(result.detail_code, static_cast<uint32_t>(DetailCode::NONE));
    OBDUCK_CHECK_EQ(std::string(result.reason), std::string("STAGING_READ_FAILED"));
    OBDUCK_CHECK(!result.bytes_examined);
    OBDUCK_CHECK(!rig.status().active.present);

    staging.fail_read = false;
    OBDUCK_CHECK(rig.activator()
                     .activate(staging, bundle_x().size(),
                               manifest_for(bundle_x(), rig.device_id().data(),
                                            rig.hardware().c_str()))
                     .activated);
}

OBDUCK_TEST(another_object_type_is_refused_unsupported) {
    GaugeRig rig;
    MemoryStaging staging;
    staging.load(bundle_x());
    obduck::usb_protocol::ObjectManifest manifest =
        manifest_for(bundle_x(), rig.device_id().data(), rig.hardware().c_str());
    manifest.object_type = obduck::usb_protocol::OBJECT_TYPE_SIGNAL_DICTIONARY;
    const ObjectActivationResult result =
        rig.activator().activate(staging, bundle_x().size(), manifest);
    OBDUCK_CHECK(!result.activated);
    OBDUCK_CHECK(result.status == StatusCode::UNSUPPORTED);
    OBDUCK_CHECK_EQ(result.detail_code,
                    static_cast<uint32_t>(DetailCode::OBJECT_TYPE_UNSUPPORTED));
    OBDUCK_CHECK(!result.bytes_examined);

    DisplayBundleStatus status(rig.store(), rig.target());
    OBDUCK_CHECK(status.accepts(obduck::usb_protocol::OBJECT_TYPE_DISPLAY_BUNDLE));
    OBDUCK_CHECK(!status.accepts(obduck::usb_protocol::OBJECT_TYPE_SIGNAL_DICTIONARY));
}

OBDUCK_TEST(a_manifest_format_other_than_the_bundles_is_format_unsupported) {
    GaugeRig rig;
    MemoryStaging staging;
    staging.load(bundle_x());
    const ObjectActivationResult result = rig.activator().activate(
        staging, bundle_x().size(),
        manifest_for(bundle_x(), rig.device_id().data(), rig.hardware().c_str(), 3));
    OBDUCK_CHECK(result.status == StatusCode::UNSUPPORTED);
    OBDUCK_CHECK_EQ(std::string(result.reason), std::string("FORMAT_UNSUPPORTED"));
    OBDUCK_CHECK(result.bytes_examined);
}
