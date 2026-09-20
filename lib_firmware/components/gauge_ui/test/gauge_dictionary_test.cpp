// The runtime signal dictionary: canonical parsing, identity, and the refusals.
//
// Every "is refused" case below is invariant 1 in a different costume. A dictionary this
// parser cannot fully account for is one the Gauge cannot prove it understands, and the
// alternative to refusing is a gauge in the wrong units.

#include "gauge_test_support.hpp"

#include "obduck/gauge_ui/dictionary.hpp"
#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"
#include "obduck_test.hpp"

#include <cstring>
#include <algorithm>
#include <string>
#include <vector>

using obduck::gauge_ui::AGE_MS_STALE_UNKNOWN;
using obduck::gauge_ui::ParseStatus;
using obduck::gauge_ui::parse_status_name;
using obduck::gauge_ui::SignalDescriptor;
using obduck::gauge_ui::SignalDictionary;
using obduck::gauge_ui::SignalStatus;
using obduck::gauge_ui::SignalType;
using obduck::gauge_ui::SLOT_INVALID;
using obduck::gauge_ui_test::canonical_text_with_appended_signal;
using obduck::gauge_ui_test::committed_canonical_text;
using obduck::gauge_ui_test::committed_identity_bytes;
using obduck::gauge_ui_test::load_and_bind;
using obduck::gauge_ui_test::parse_text;
using obduck::gauge_ui_test::with_replacement;

OBDUCK_TEST(the_committed_canonical_dictionary_parses) {
    SignalDictionary dictionary;
    const ParseStatus status = parse_text(dictionary, committed_canonical_text());
    OBDUCK_CHECK_EQ(std::string(parse_status_name(status)), std::string("OK"));
    OBDUCK_CHECK(dictionary.is_parsed());
    OBDUCK_CHECK_EQ(dictionary.signal_count(), static_cast<std::size_t>(8));
    OBDUCK_CHECK_EQ(dictionary.group_count(), static_cast<std::size_t>(3));
    OBDUCK_CHECK_EQ(dictionary.topic_id(), static_cast<uint8_t>(1));
    OBDUCK_CHECK(dictionary.is_provisional());
    OBDUCK_CHECK_EQ(std::string(dictionary.name()), std::string("obduck_mvp"));
}

OBDUCK_TEST(the_parsed_identity_is_the_identity_the_committed_vector_records) {
    SignalDictionary dictionary;
    OBDUCK_CHECK(parse_text(dictionary, committed_canonical_text()) == ParseStatus::OK);

    const std::vector<uint8_t> expected = committed_identity_bytes();
    OBDUCK_CHECK_EQ(expected.size(), static_cast<std::size_t>(32));
    OBDUCK_CHECK_EQ(obduck::vectors::hex_from_bytes(dictionary.identity().data(), 32),
                    obduck::vectors::hex_from_bytes(expected));
}

OBDUCK_TEST(the_generated_canonical_file_is_byte_identical_to_the_vectors_copy) {
    const obduck::vectors::JsonValue vector =
        obduck::vectors::load_vector("sigdict_identity_v1.json");
    const std::string& from_vector = vector.at("expected").at("canonical_text").as_string();
    const std::string from_file = committed_canonical_text();
    OBDUCK_CHECK_EQ(from_file.size(), from_vector.size());
    OBDUCK_CHECK(from_file == from_vector);
    OBDUCK_CHECK_EQ(from_file.size(),
                    static_cast<std::size_t>(
                        vector.at("expected").at("canonical_length_bytes").as_uint64()));
}

OBDUCK_TEST(every_slot_in_the_committed_vector_is_resolvable_by_name) {
    SignalDictionary dictionary;
    OBDUCK_CHECK(parse_text(dictionary, committed_canonical_text()) == ParseStatus::OK);

    const obduck::vectors::JsonValue vector =
        obduck::vectors::load_vector("sigdict_identity_v1.json");
    const obduck::vectors::JsonValue& slots = vector.at("expected").at("slots");
    OBDUCK_CHECK(slots.size() > 0);

    for (std::size_t index = 0; index < slots.size(); index++) {
        const obduck::vectors::JsonValue& entry = slots.at(index);
        const std::string name = entry.at("name").as_string();
        const uint8_t slot = dictionary.slot_for_name(name.c_str());
        OBDUCK_CHECK_EQ(static_cast<unsigned>(slot),
                        static_cast<unsigned>(entry.at("slot").as_uint64()));

        const SignalDescriptor* descriptor = dictionary.descriptor_for_slot(slot);
        OBDUCK_CHECK(descriptor != nullptr);
        OBDUCK_CHECK_EQ(std::string(descriptor->unit), entry.at("unit").as_string());
        OBDUCK_CHECK_EQ(static_cast<unsigned>(descriptor->max_age_ms),
                        static_cast<unsigned>(entry.at("max_age_ms").as_uint64()));
        const bool expect_bool = entry.at("type").as_string() == "bool";
        OBDUCK_CHECK_EQ(descriptor->type == SignalType::BOOL, expect_bool);

        const obduck::gauge_ui::AcquisitionGroup* group =
            dictionary.group_at(descriptor->group_index);
        OBDUCK_CHECK(group != nullptr);
        OBDUCK_CHECK_EQ(std::string(group->name), entry.at("group").as_string());
    }
}

OBDUCK_TEST(group_rates_come_from_the_dictionary_not_from_a_constant) {
    SignalDictionary dictionary;
    OBDUCK_CHECK(parse_text(dictionary, committed_canonical_text()) == ParseStatus::OK);

    const obduck::gauge_ui::AcquisitionGroup* passive_engine = dictionary.group_at(0);
    OBDUCK_CHECK(passive_engine != nullptr);
    OBDUCK_CHECK_EQ(std::string(passive_engine->name), std::string("passive_engine"));
    OBDUCK_CHECK_EQ(passive_engine->rate_hz, 50.0f);

    const obduck::gauge_ui::AcquisitionGroup* polled = dictionary.group_at(2);
    OBDUCK_CHECK(polled != nullptr);
    OBDUCK_CHECK_EQ(std::string(polled->name), std::string("polled_obd"));
    OBDUCK_CHECK_EQ(polled->rate_hz, 5.0f);
}

OBDUCK_TEST(parsing_a_dictionary_is_not_permission_to_render_it) {
    SignalDictionary dictionary;
    OBDUCK_CHECK(parse_text(dictionary, committed_canonical_text()) == ParseStatus::OK);
    OBDUCK_CHECK(dictionary.is_parsed());
    // Invariant 1. Well formed is not the same thing as "the one device A told us to use".
    OBDUCK_CHECK(!dictionary.is_renderable());
}

OBDUCK_TEST(binding_to_a_different_identity_leaves_the_dictionary_unrenderable) {
    SignalDictionary dictionary;
    OBDUCK_CHECK(parse_text(dictionary, committed_canonical_text()) == ParseStatus::OK);

    obduck::crypto::Sha256Digest wrong = dictionary.identity();
    wrong[31] = static_cast<uint8_t>(wrong[31] ^ 0x01u);

    OBDUCK_CHECK(!dictionary.bind_to(wrong, 3));
    OBDUCK_CHECK(!dictionary.is_renderable());
}

OBDUCK_TEST(binding_to_its_own_identity_makes_the_dictionary_renderable) {
    SignalDictionary dictionary;
    OBDUCK_CHECK(parse_text(dictionary, committed_canonical_text()) == ParseStatus::OK);
    OBDUCK_CHECK(dictionary.bind_to(dictionary.identity(), 42));
    OBDUCK_CHECK(dictionary.is_renderable());
    OBDUCK_CHECK_EQ(static_cast<unsigned>(dictionary.dict_id()), 42u);
}

OBDUCK_TEST(a_rebind_that_fails_revokes_the_previous_binding) {
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text());
    OBDUCK_CHECK(dictionary.is_renderable());

    obduck::crypto::Sha256Digest wrong = dictionary.identity();
    wrong[0] = static_cast<uint8_t>(wrong[0] ^ 0xFFu);
    OBDUCK_CHECK(!dictionary.bind_to(wrong, 9));
    // A failed rebind must not leave the old binding standing: the caller was told the
    // dictionary changed, and the one held here is no longer the one in use.
    OBDUCK_CHECK(!dictionary.is_renderable());
}

OBDUCK_TEST(a_dictionary_in_an_unknown_canonical_form_is_refused) {
    const std::string text = with_replacement(committed_canonical_text(),
                                              "obduck/sigdict-canonical/v1",
                                              "obduck/sigdict-canonical/v2");
    SignalDictionary dictionary;
    OBDUCK_CHECK(parse_text(dictionary, text) == ParseStatus::UNKNOWN_FORM);
    OBDUCK_CHECK(!dictionary.is_parsed());
}

OBDUCK_TEST(a_carriage_return_is_not_canonical) {
    std::string text = committed_canonical_text();
    const std::size_t first_newline = text.find('\n');
    text.insert(first_newline, "\r");
    SignalDictionary dictionary;
    OBDUCK_CHECK(parse_text(dictionary, text) == ParseStatus::NOT_CANONICAL);
}

OBDUCK_TEST(trailing_whitespace_is_not_canonical) {
    const std::string text =
        with_replacement(committed_canonical_text(), "topic.name=powertrain\n",
                         "topic.name=powertrain \n");
    SignalDictionary dictionary;
    OBDUCK_CHECK(parse_text(dictionary, text) == ParseStatus::NOT_CANONICAL);
}

OBDUCK_TEST(a_missing_final_newline_is_not_canonical) {
    std::string text = committed_canonical_text();
    text.pop_back();
    SignalDictionary dictionary;
    OBDUCK_CHECK(parse_text(dictionary, text) == ParseStatus::NOT_CANONICAL);
}

OBDUCK_TEST(an_empty_line_is_not_canonical) {
    const std::string text = with_replacement(committed_canonical_text(),
                                              "topic.id=1\n", "topic.id=1\n\n");
    SignalDictionary dictionary;
    OBDUCK_CHECK(parse_text(dictionary, text) == ParseStatus::NOT_CANONICAL);
}

OBDUCK_TEST(an_unknown_key_is_refused_rather_than_ignored) {
    // D-053's "accept a higher minor and ignore what you do not understand" is about the
    // PROTOCOL. This artifact's identity is a hash of exactly these bytes, and a key this
    // parser skipped would mean rendering from a dictionary it only partly read.
    const std::string text = with_replacement(committed_canonical_text(), "topic.id=1\n",
                                              "topic.id=1\ntopic.colour=green\n");
    SignalDictionary dictionary;
    OBDUCK_CHECK(parse_text(dictionary, text) == ParseStatus::UNKNOWN_KEY);
}

OBDUCK_TEST(an_unknown_slot_key_is_refused) {
    const std::string text = with_replacement(committed_canonical_text(),
                                              "slot.000.unit=rpm\n",
                                              "slot.000.unit=rpm\nslot.000.redline=7000\n");
    SignalDictionary dictionary;
    OBDUCK_CHECK(parse_text(dictionary, text) == ParseStatus::UNKNOWN_KEY);
}

OBDUCK_TEST(a_duplicate_key_is_refused) {
    const std::string text = with_replacement(committed_canonical_text(),
                                              "slot.000.unit=rpm\n",
                                              "slot.000.unit=rpm\nslot.000.unit=rpm\n");
    SignalDictionary dictionary;
    OBDUCK_CHECK(parse_text(dictionary, text) == ParseStatus::MALFORMED);
}

OBDUCK_TEST(a_slot_index_at_or_above_sixteen_is_refused) {
    // D-055: a topic carries at most 16 slots under either RT candidate, so slot 16 is a
    // dictionary describing something this system cannot carry.
    const std::string text = canonical_text_with_appended_signal(
        committed_canonical_text(), "016", "oil_pressure_kpa", "kPa", "polled_obd", "2000");
    SignalDictionary dictionary;
    OBDUCK_CHECK(parse_text(dictionary, text) == ParseStatus::TOO_LARGE);
}

OBDUCK_TEST(slots_out_of_ascending_order_are_refused) {
    std::string text = committed_canonical_text();
    // Append slot 004 again, after 007. Ascending order is part of the canonical form, and
    // a repeat would make "which slot is this" depend on which line won.
    text += "slot.004.status=active\n";
    SignalDictionary dictionary;
    OBDUCK_CHECK(parse_text(dictionary, text) == ParseStatus::INCONSISTENT);
}

OBDUCK_TEST(a_second_slot_reusing_an_existing_name_is_refused) {
    // Invariant 7: a name is never reused, not even from a retired slot.
    const std::string text = canonical_text_with_appended_signal(
        committed_canonical_text(), "008", "engine_rpm", "rpm", "passive_engine", "200");
    SignalDictionary dictionary;
    OBDUCK_CHECK(parse_text(dictionary, text) == ParseStatus::INCONSISTENT);
}

OBDUCK_TEST(a_slot_naming_an_undeclared_acquisition_group_is_refused) {
    const std::string text = canonical_text_with_appended_signal(
        committed_canonical_text(), "008", "oil_pressure_kpa", "kPa", "polled_can", "2000");
    SignalDictionary dictionary;
    OBDUCK_CHECK(parse_text(dictionary, text) == ParseStatus::INCONSISTENT);
}

OBDUCK_TEST(a_max_age_of_the_stale_sentinel_is_not_a_legal_declaration) {
    const std::string text = with_replacement(committed_canonical_text(),
                                              "slot.000.max_age_ms=200\n",
                                              "slot.000.max_age_ms=65535\n");
    SignalDictionary dictionary;
    OBDUCK_CHECK(parse_text(dictionary, text) == ParseStatus::INCONSISTENT);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(AGE_MS_STALE_UNKNOWN), 65535u);
}

OBDUCK_TEST(a_max_age_of_zero_is_not_a_legal_declaration) {
    const std::string text = with_replacement(committed_canonical_text(),
                                              "slot.000.max_age_ms=200\n",
                                              "slot.000.max_age_ms=0\n");
    SignalDictionary dictionary;
    OBDUCK_CHECK(parse_text(dictionary, text) == ParseStatus::INCONSISTENT);
}

OBDUCK_TEST(an_active_slot_missing_a_required_key_is_refused) {
    const std::string text =
        with_replacement(committed_canonical_text(), "slot.003.unit=degC\n", "");
    SignalDictionary dictionary;
    OBDUCK_CHECK(parse_text(dictionary, text) == ParseStatus::MALFORMED);
}

OBDUCK_TEST(a_header_key_after_the_slots_begin_is_refused) {
    std::string text = committed_canonical_text();
    text += "topic.name=powertrain\n";
    SignalDictionary dictionary;
    OBDUCK_CHECK(parse_text(dictionary, text) == ParseStatus::INCONSISTENT);
}

OBDUCK_TEST(a_non_ascii_byte_is_not_canonical) {
    std::string text = committed_canonical_text();
    text = with_replacement(text, "topic.name=powertrain", "topic.name=powertrai\xC3\xA9");
    SignalDictionary dictionary;
    OBDUCK_CHECK(parse_text(dictionary, text) == ParseStatus::NOT_CANONICAL);
}

namespace {

// D-062: the committed dictionary has no retired slot, so the tombstone form is proved from
// the vector the generator produces out of a fixture that has one. Not a copy of the
// generator's text pasted here, and not a tombstone fabricated by flipping `status` on an
// active slot - that shape is one the generator never emits, and testing it is how the
// original mismatch went unnoticed.
obduck::vectors::JsonValue tombstone_vector() {
    return obduck::vectors::load_vector("sigdict_tombstone_v1.json");
}

}  // namespace

OBDUCK_TEST(the_tombstone_the_generator_produces_parses_and_never_resolves_by_name) {
    const obduck::vectors::JsonValue vector = tombstone_vector();
    const std::string text = vector.at("expected").at("canonical_text").as_string();

    SignalDictionary dictionary;
    const ParseStatus status = parse_text(dictionary, text);
    OBDUCK_CHECK_EQ(std::string(parse_status_name(status)), std::string("OK"));

    // Invariant 7. "Never interpret this index": a layout naming a retired signal finds
    // nothing, not a value, and the tombstone still occupies its index.
    const obduck::vectors::JsonValue& retired = vector.at("expected").at("retired_slots");
    OBDUCK_CHECK(retired.size() > 0);
    for (std::size_t index = 0; index < retired.size(); index++) {
        const uint8_t slot = static_cast<uint8_t>(retired.at(index).as_uint64());
        const SignalDescriptor* descriptor = dictionary.descriptor_for_slot(slot);
        OBDUCK_CHECK(descriptor != nullptr);
        OBDUCK_CHECK(descriptor->status == SignalStatus::RETIRED);
        OBDUCK_CHECK_EQ(static_cast<unsigned>(dictionary.slot_for_name(descriptor->name)),
                        static_cast<unsigned>(SLOT_INVALID));
    }

    // The identity the Python side computed for the same bytes.
    const std::vector<uint8_t> expected_identity =
        vector.at("expected").at("canonical_sha256_hex").as_bytes_from_hex();
    OBDUCK_CHECK(std::equal(expected_identity.begin(), expected_identity.end(),
                            dictionary.identity().begin()));

    // The other slots keep working.
    OBDUCK_CHECK_EQ(static_cast<unsigned>(dictionary.slot_for_name("engine_rpm")), 0u);
}

OBDUCK_TEST(every_tombstone_shape_the_vector_forbids_is_refused) {
    const obduck::vectors::JsonValue vector = tombstone_vector();
    const obduck::vectors::JsonValue& cases = vector.at("negative");
    OBDUCK_CHECK(cases.size() >= 5);
    for (std::size_t index = 0; index < cases.size(); index++) {
        const obduck::vectors::JsonValue& one = cases.at(index);
        if (one.at("expect").as_string() != "reject") {
            continue;
        }
        SignalDictionary dictionary;
        const ParseStatus status = parse_text(dictionary, one.at("canonical_text").as_string());
        if (status == ParseStatus::OK) {
            // Names the case that was wrongly accepted.
            OBDUCK_CHECK_EQ(one.at("name").as_string(), std::string("<refused>"));
        }
    }
}

OBDUCK_TEST(an_empty_or_null_dictionary_is_an_invalid_argument) {
    SignalDictionary dictionary;
    OBDUCK_CHECK(dictionary.parse(nullptr, 10) == ParseStatus::INVALID_ARGUMENT);
    const uint8_t byte = 'x';
    OBDUCK_CHECK(dictionary.parse(&byte, 0) == ParseStatus::INVALID_ARGUMENT);
    OBDUCK_CHECK(!dictionary.is_parsed());
}

OBDUCK_TEST(a_name_longer_than_this_build_can_hold_is_refused_rather_than_truncated) {
    std::string long_name(obduck::gauge_ui::MAX_SIGNAL_NAME_BYTES + 4, 'a');
    const std::string text = canonical_text_with_appended_signal(
        committed_canonical_text(), "008", long_name.c_str(), "kPa", "polled_obd", "2000");
    SignalDictionary dictionary;
    // A truncated name would resolve some other widget, silently.
    OBDUCK_CHECK(parse_text(dictionary, text) == ParseStatus::TOO_LARGE);
}

OBDUCK_TEST(reset_clears_the_binding_as_well_as_the_content) {
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text());
    OBDUCK_CHECK(dictionary.is_renderable());
    dictionary.reset();
    OBDUCK_CHECK(!dictionary.is_parsed());
    OBDUCK_CHECK(!dictionary.is_renderable());
    OBDUCK_CHECK_EQ(dictionary.signal_count(), static_cast<std::size_t>(0));
}

OBDUCK_TEST(a_failed_parse_leaves_no_usable_dictionary_behind) {
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text());
    OBDUCK_CHECK(dictionary.is_renderable());

    // A second, broken push over `ctl` must not leave the previous one half replaced.
    const std::string broken = with_replacement(committed_canonical_text(),
                                                "obduck/sigdict-canonical/v1",
                                                "obduck/sigdict-canonical/v9");
    OBDUCK_CHECK(parse_text(dictionary, broken) == ParseStatus::UNKNOWN_FORM);
    OBDUCK_CHECK(!dictionary.is_parsed());
    OBDUCK_CHECK(!dictionary.is_renderable());
    OBDUCK_CHECK_EQ(static_cast<unsigned>(dictionary.slot_for_name("engine_rpm")),
                    static_cast<unsigned>(SLOT_INVALID));
}
