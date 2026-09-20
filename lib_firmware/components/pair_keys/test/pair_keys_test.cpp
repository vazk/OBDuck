// Wire-format test vector class 7 - pair-root KDF.
//
// The expected values come from schema/testvectors/pair_root_kdf_v1.json, which is frozen
// by D-044 and was independently recomputed from the specification. This test reads that
// file rather than carrying a copy, so the vector and the implementation cannot drift.

#include "obduck/pair_keys/pair_keys.hpp"

#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"

#include <array>
#include <cstring>
#include <string>
#include <vector>

using obduck::pair_keys::CtlKey;
using obduck::pair_keys::DeriveStatus;
using obduck::pair_keys::DeviceId;
using obduck::pair_keys::EspnowLmk;
using obduck::pair_keys::JoinProofKey;
using obduck::pair_keys::PairContext;
using obduck::pair_keys::PairRoot;
using obduck::pair_keys::ProjectId;
using obduck::vectors::hex_from_bytes;
using obduck::vectors::JsonValue;
using obduck::vectors::load_vector;

namespace {

template <std::size_t Size>
std::array<uint8_t, Size> fixed_from_hex(const std::string& text) {
    const std::vector<uint8_t> bytes = obduck::vectors::require_bytes_from_hex(text);
    std::array<uint8_t, Size> value = {};
    for (std::size_t index = 0; index < Size && index < bytes.size(); index = index + 1) {
        value[index] = bytes[index];
    }
    return value;
}

DeviceId device_id_of(uint8_t fill) {
    DeviceId id = {};
    id.fill(fill);
    return id;
}

}  // namespace

OBDUCK_TEST(the_frozen_kdf_vector_reproduces_every_expected_value) {
    const JsonValue document = load_vector("pair_root_kdf_v1.json");
    const JsonValue& inputs = document.at("inputs");
    const JsonValue& expected = document.at("expected");

    const PairRoot pair_root = fixed_from_hex<32>(inputs.at("pair_root_hex").as_string());
    const ProjectId project_id = fixed_from_hex<16>(inputs.at("project_id_hex").as_string());
    const DeviceId low_id = fixed_from_hex<16>(inputs.at("low_id_hex").as_string());
    const DeviceId high_id = fixed_from_hex<16>(inputs.at("high_id_hex").as_string());

    PairContext context;
    OBDUCK_CHECK(context.begin(project_id, low_id, high_id, pair_root) == DeriveStatus::OK);

    OBDUCK_CHECK_EQ(hex_from_bytes(context.salt().data(), context.salt().size()),
                    expected.at("salt_hex").as_string());
    OBDUCK_CHECK_EQ(hex_from_bytes(context.prk().data(), context.prk().size()),
                    expected.at("prk_hex").as_string());

    CtlKey ctl_low_to_high = {};
    OBDUCK_CHECK(obduck::pair_keys::derive_ctl_key(context, low_id, high_id, ctl_low_to_high) ==
                 DeriveStatus::OK);
    OBDUCK_CHECK_EQ(hex_from_bytes(ctl_low_to_high.data(), ctl_low_to_high.size()),
                    expected.at("ctl_low_to_high_hex").as_string());

    CtlKey ctl_high_to_low = {};
    OBDUCK_CHECK(obduck::pair_keys::derive_ctl_key(context, high_id, low_id, ctl_high_to_low) ==
                 DeriveStatus::OK);
    OBDUCK_CHECK_EQ(hex_from_bytes(ctl_high_to_low.data(), ctl_high_to_low.size()),
                    expected.at("ctl_high_to_low_hex").as_string());

    EspnowLmk lmk = {};
    OBDUCK_CHECK(obduck::pair_keys::derive_espnow_lmk(context, lmk) == DeriveStatus::OK);
    OBDUCK_CHECK_EQ(hex_from_bytes(lmk.data(), lmk.size()),
                    expected.at("espnow_lmk_hex").as_string());

    JoinProofKey proof_low_to_high = {};
    OBDUCK_CHECK(obduck::pair_keys::derive_join_proof_key(context, low_id, high_id,
                                                          proof_low_to_high) == DeriveStatus::OK);
    OBDUCK_CHECK_EQ(hex_from_bytes(proof_low_to_high.data(), proof_low_to_high.size()),
                    expected.at("join_proof_low_to_high_hex").as_string());

    JoinProofKey proof_high_to_low = {};
    OBDUCK_CHECK(obduck::pair_keys::derive_join_proof_key(context, high_id, low_id,
                                                          proof_high_to_low) == DeriveStatus::OK);
    OBDUCK_CHECK_EQ(hex_from_bytes(proof_high_to_low.data(), proof_high_to_low.size()),
                    expected.at("join_proof_high_to_low_hex").as_string());
}

OBDUCK_TEST(the_labels_in_the_vector_file_are_the_labels_the_code_uses) {
    // If a label string ever drifts, every derived key changes silently. Assert the exact
    // ASCII bytes, not only the digests they happen to produce today.
    const JsonValue document = load_vector("pair_root_kdf_v1.json");
    const JsonValue& labels = document.at("labels_ascii");

    OBDUCK_CHECK_EQ(std::string(obduck::pair_keys::SALT_LABEL), labels.at("salt").as_string());
    OBDUCK_CHECK_EQ(std::string(obduck::pair_keys::CTL_LABEL), labels.at("ctl").as_string());
    OBDUCK_CHECK_EQ(std::string(obduck::pair_keys::ESPNOW_LMK_LABEL),
                    labels.at("espnow_lmk").as_string());
    OBDUCK_CHECK_EQ(std::string(obduck::pair_keys::JOIN_PROOF_LABEL),
                    labels.at("join_proof").as_string());
}

OBDUCK_TEST(device_ids_are_sorted_by_unsigned_lexicographic_byte_order_not_signed) {
    // 0x80 must sort above 0x7f. A signed char comparison gets this backwards and would
    // give the two ends of an edge different canonical orderings - and therefore different
    // keys - for exactly the ID values a random generator produces half the time.
    DeviceId low = {};
    DeviceId high = {};
    low.fill(0x7f);
    high.fill(0x80);

    OBDUCK_CHECK(obduck::pair_keys::compare_device_ids(low, high) < 0);
    OBDUCK_CHECK(obduck::pair_keys::compare_device_ids(high, low) > 0);
    OBDUCK_CHECK(obduck::pair_keys::compare_device_ids(low, low) == 0);
}

OBDUCK_TEST(the_argument_order_of_begin_does_not_change_any_derived_key) {
    const ProjectId project_id = fixed_from_hex<16>("00112233445566778899aabbccddeeff");
    const PairRoot pair_root =
        fixed_from_hex<32>("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    const DeviceId low_id = fixed_from_hex<16>("102132435465768798a9babcbddcedfe");
    const DeviceId high_id = fixed_from_hex<16>("2031425364758697a8b9cadbecfd0e1f");

    PairContext forward;
    PairContext reversed;
    OBDUCK_CHECK(forward.begin(project_id, low_id, high_id, pair_root) == DeriveStatus::OK);
    OBDUCK_CHECK(reversed.begin(project_id, high_id, low_id, pair_root) == DeriveStatus::OK);

    OBDUCK_CHECK(forward.salt() == reversed.salt());
    OBDUCK_CHECK(forward.prk() == reversed.prk());
    OBDUCK_CHECK(forward.low_id() == reversed.low_id());
    OBDUCK_CHECK(forward.high_id() == reversed.high_id());

    EspnowLmk forward_lmk = {};
    EspnowLmk reversed_lmk = {};
    OBDUCK_CHECK(obduck::pair_keys::derive_espnow_lmk(forward, forward_lmk) == DeriveStatus::OK);
    OBDUCK_CHECK(obduck::pair_keys::derive_espnow_lmk(reversed, reversed_lmk) == DeriveStatus::OK);
    OBDUCK_CHECK(forward_lmk == reversed_lmk);
}

OBDUCK_TEST(the_two_ctl_directions_and_the_two_join_proof_directions_differ) {
    const ProjectId project_id = fixed_from_hex<16>("00112233445566778899aabbccddeeff");
    const PairRoot pair_root =
        fixed_from_hex<32>("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    const DeviceId low_id = fixed_from_hex<16>("102132435465768798a9babcbddcedfe");
    const DeviceId high_id = fixed_from_hex<16>("2031425364758697a8b9cadbecfd0e1f");

    PairContext context;
    OBDUCK_CHECK(context.begin(project_id, low_id, high_id, pair_root) == DeriveStatus::OK);

    CtlKey forward_ctl = {};
    CtlKey reverse_ctl = {};
    JoinProofKey forward_proof = {};
    JoinProofKey reverse_proof = {};
    OBDUCK_CHECK(obduck::pair_keys::derive_ctl_key(context, low_id, high_id, forward_ctl) ==
                 DeriveStatus::OK);
    OBDUCK_CHECK(obduck::pair_keys::derive_ctl_key(context, high_id, low_id, reverse_ctl) ==
                 DeriveStatus::OK);
    OBDUCK_CHECK(obduck::pair_keys::derive_join_proof_key(context, low_id, high_id,
                                                          forward_proof) == DeriveStatus::OK);
    OBDUCK_CHECK(obduck::pair_keys::derive_join_proof_key(context, high_id, low_id,
                                                          reverse_proof) == DeriveStatus::OK);

    OBDUCK_CHECK(forward_ctl != reverse_ctl);
    OBDUCK_CHECK(forward_proof != reverse_proof);

    // And a CTL key is never a join-proof key, even in the same direction: the labels
    // separate them.
    OBDUCK_CHECK(std::memcmp(forward_ctl.data(), forward_proof.data(), forward_ctl.size()) != 0);
}

OBDUCK_TEST(a_different_project_or_edge_produces_completely_different_keys) {
    const PairRoot pair_root =
        fixed_from_hex<32>("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    const DeviceId low_id = fixed_from_hex<16>("102132435465768798a9babcbddcedfe");
    const DeviceId high_id = fixed_from_hex<16>("2031425364758697a8b9cadbecfd0e1f");

    PairContext project_a;
    PairContext project_b;
    PairContext other_edge;
    OBDUCK_CHECK(project_a.begin(fixed_from_hex<16>("00112233445566778899aabbccddeeff"), low_id,
                                 high_id, pair_root) == DeriveStatus::OK);
    OBDUCK_CHECK(project_b.begin(fixed_from_hex<16>("00112233445566778899aabbccddeef0"), low_id,
                                 high_id, pair_root) == DeriveStatus::OK);
    OBDUCK_CHECK(other_edge.begin(fixed_from_hex<16>("00112233445566778899aabbccddeeff"), low_id,
                                  device_id_of(0x5a), pair_root) == DeriveStatus::OK);

    OBDUCK_CHECK(project_a.prk() != project_b.prk());
    OBDUCK_CHECK(project_a.prk() != other_edge.prk());
    OBDUCK_CHECK(project_a.salt() != project_b.salt());
    OBDUCK_CHECK(project_a.salt() != other_edge.salt());
}

OBDUCK_TEST(equal_device_ids_are_refused_and_a_stranger_cannot_be_named_as_a_peer) {
    const ProjectId project_id = fixed_from_hex<16>("00112233445566778899aabbccddeeff");
    const PairRoot pair_root =
        fixed_from_hex<32>("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    const DeviceId low_id = fixed_from_hex<16>("102132435465768798a9babcbddcedfe");
    const DeviceId high_id = fixed_from_hex<16>("2031425364758697a8b9cadbecfd0e1f");
    const DeviceId stranger = device_id_of(0x99);

    PairContext self_pair;
    OBDUCK_CHECK(self_pair.begin(project_id, low_id, low_id, pair_root) ==
                 DeriveStatus::EQUAL_DEVICE_IDS);
    OBDUCK_CHECK(!self_pair.is_established());

    PairContext context;
    OBDUCK_CHECK(context.begin(project_id, low_id, high_id, pair_root) == DeriveStatus::OK);

    CtlKey key = {};
    OBDUCK_CHECK(obduck::pair_keys::derive_ctl_key(context, low_id, stranger, key) ==
                 DeriveStatus::PEER_NOT_IN_PAIR);
    OBDUCK_CHECK(obduck::pair_keys::derive_ctl_key(context, stranger, high_id, key) ==
                 DeriveStatus::PEER_NOT_IN_PAIR);
    OBDUCK_CHECK(obduck::pair_keys::derive_ctl_key(context, low_id, low_id, key) ==
                 DeriveStatus::EQUAL_DEVICE_IDS);

    JoinProofKey proof = {};
    OBDUCK_CHECK(obduck::pair_keys::derive_join_proof_key(context, stranger, high_id, proof) ==
                 DeriveStatus::PEER_NOT_IN_PAIR);
}

OBDUCK_TEST(an_unestablished_context_derives_nothing) {
    PairContext context;
    const DeviceId low_id = device_id_of(0x01);
    const DeviceId high_id = device_id_of(0x02);

    CtlKey ctl = {};
    EspnowLmk lmk = {};
    JoinProofKey proof = {};
    OBDUCK_CHECK(obduck::pair_keys::derive_ctl_key(context, low_id, high_id, ctl) ==
                 DeriveStatus::NOT_ESTABLISHED);
    OBDUCK_CHECK(obduck::pair_keys::derive_espnow_lmk(context, lmk) ==
                 DeriveStatus::NOT_ESTABLISHED);
    OBDUCK_CHECK(obduck::pair_keys::derive_join_proof_key(context, low_id, high_id, proof) ==
                 DeriveStatus::NOT_ESTABLISHED);
}

OBDUCK_TEST(wipe_clears_the_context_so_it_derives_nothing_afterwards) {
    const ProjectId project_id = fixed_from_hex<16>("00112233445566778899aabbccddeeff");
    const PairRoot pair_root =
        fixed_from_hex<32>("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    const DeviceId low_id = fixed_from_hex<16>("102132435465768798a9babcbddcedfe");
    const DeviceId high_id = fixed_from_hex<16>("2031425364758697a8b9cadbecfd0e1f");

    PairContext context;
    OBDUCK_CHECK(context.begin(project_id, low_id, high_id, pair_root) == DeriveStatus::OK);
    context.wipe();

    OBDUCK_CHECK(!context.is_established());
    for (std::size_t index = 0; index < context.prk().size(); index = index + 1) {
        OBDUCK_CHECK_EQ(static_cast<int>(context.prk()[index]), 0);
    }

    EspnowLmk lmk = {};
    OBDUCK_CHECK(obduck::pair_keys::derive_espnow_lmk(context, lmk) ==
                 DeriveStatus::NOT_ESTABLISHED);
}
