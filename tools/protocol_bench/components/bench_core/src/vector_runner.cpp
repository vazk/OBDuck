// Runs the generated corpus through the real codecs. Every check compares bytes or bit
// patterns, never floats: NaN does not equal itself, and -0.0 equals +0.0.

#include "obduck/bench/vector_corpus.hpp"

#include "obduck/beacon/beacon.hpp"
#include "obduck/crypto/crypto.hpp"
#include "obduck/ctl_transport/fragment.hpp"
#include "obduck/pair_keys/pair_keys.hpp"
#include "obduck/wire/frame.hpp"
#include "obduck/wire/net_header.hpp"
#include "obduck/wire/nonce.hpp"
#include "obduck/wire/replay.hpp"
#include "obduck/wire/rt.hpp"

#include <cstring>

namespace obduck {
namespace bench {
namespace corpus {

namespace {

// Large enough for any frame this system carries; static so a board's boot task does not
// need the stack for them.
uint8_t g_frame[wire::MAX_FRAME_BYTES + 8];
uint8_t g_plain[wire::MAX_FRAME_BYTES + 8];
uint8_t g_body[wire::MAX_FRAME_BYTES + 8];

bool same(const uint8_t* left, const uint8_t* right, std::size_t length) {
    return length == 0 || std::memcmp(left, right, length) == 0;
}

bool same(const Bytes& expected, const uint8_t* actual, std::size_t length) {
    return expected.length == length && same(expected.data, actual, length);
}

void record(ClassResult& result, bool ok, const char* name) {
    if (ok) {
        result.passed = result.passed + 1;
        return;
    }
    result.failed = result.failed + 1;
    if (result.first_failure == nullptr) {
        result.first_failure = name;
    }
}

template <std::size_t N>
std::array<uint8_t, N> to_array(const uint8_t (&bytes)[N]) {
    std::array<uint8_t, N> out = {};
    std::memcpy(out.data(), bytes, N);
    return out;
}

uint32_t float_bits(float value) {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

float bits_float(uint32_t bits) {
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

void run_nonces(ClassResult& result) {
    for (std::size_t index = 0; index < NONCE_CASES_COUNT; index = index + 1) {
        const NonceCase& item = NONCE_CASES[index];
        crypto::AeadNonce nonce = {};
        wire::build_nonce(item.src, item.epoch, item.counter, nonce);
        record(result, same(item.nonce, nonce.data(), nonce.size()), item.name);
    }
}

void run_aead(ClassResult& result) {
    for (std::size_t index = 0; index < AEAD_FRAME_CASES_COUNT; index = index + 1) {
        const AeadFrameCase& item = AEAD_FRAME_CASES[index];
        const crypto::AeadKey key = to_array(item.key);
        wire::NetHeader header;
        bool ok = wire::parse_net_header(item.header, sizeof(item.header), header) ==
                  wire::HeaderStatus::OK;

        std::size_t frame_length = 0;
        ok = ok && wire::protect_frame(key, header, item.plaintext.data, item.plaintext.length,
                                       g_frame, sizeof(g_frame), frame_length) ==
                       wire::ProtectStatus::OK;
        ok = ok && same(item.frame, g_frame, frame_length);

        wire::NetHeader opened;
        std::size_t plain_length = 0;
        ok = ok && wire::open_frame(key, item.frame.data, item.frame.length, opened, g_plain,
                                    sizeof(g_plain), plain_length) == wire::OpenStatus::OK;
        ok = ok && same(item.plaintext, g_plain, plain_length);
        record(result, ok, item.name);
    }

    for (std::size_t index = 0; index < AEAD_REFERENCE_CASES_COUNT; index = index + 1) {
        const AeadReferenceCase& item = AEAD_REFERENCE_CASES[index];
        const crypto::AeadKey key = to_array(item.key);
        const crypto::AeadNonce nonce = to_array(item.nonce);
        uint8_t tag[crypto::AEAD_TAG_BYTES] = {};
        bool ok = item.plaintext.length <= sizeof(g_body) &&
                  crypto::aead_seal(key, nonce, item.aad.data, item.aad.length,
                                    item.plaintext.data, item.plaintext.length, g_body, tag);
        ok = ok && same(item.ciphertext, g_body, item.plaintext.length) &&
             same(item.tag, tag, sizeof(tag));
        record(result, ok, item.name);
    }

    for (std::size_t index = 0; index < AEAD_NEGATIVE_CASES_COUNT; index = index + 1) {
        const AeadNegativeCase& item = AEAD_NEGATIVE_CASES[index];
        const crypto::AeadKey key = to_array(item.key);
        wire::NetHeader opened;
        std::size_t plain_length = 0;
        // A sentinel the open must leave alone when it fails: "writes nothing".
        std::memset(g_plain, 0x5a, sizeof(g_plain));
        const wire::OpenStatus status = wire::open_frame(key, item.frame.data, item.frame.length,
                                                         opened, g_plain, sizeof(g_plain),
                                                         plain_length);
        bool untouched = true;
        for (std::size_t byte = 0; byte < sizeof(g_plain); byte = byte + 1) {
            if (g_plain[byte] != 0x5a) {
                untouched = false;
            }
        }
        record(result, status == item.expected && untouched && plain_length == 0, item.name);
    }
}

void run_rt(ClassResult& body_result, ClassResult& float_result, ClassResult& time_result) {
    for (std::size_t index = 0; index < RT_ENCODE_CASES_COUNT; index = index + 1) {
        const RtEncodeCase& item = RT_ENCODE_CASES[index];

        ClassResult* result = &body_result;
        if (item.wire_class == 4) {
            result = &float_result;
        } else if (item.wire_class == 5) {
            result = &time_result;
        }

        wire::RtGroup groups[8];
        bool ok = item.group_count <= 8;
        for (std::size_t group = 0; ok && group < item.group_count; group = group + 1) {
            groups[group] = wire::RtGroup();
            groups[group].age_ms = item.groups[group].age_ms;
            groups[group].present = item.groups[group].present;
            for (std::size_t slot = 0; slot < wire::MAX_SLOTS_PER_TOPIC; slot = slot + 1) {
                groups[group].values[slot] = bits_float(item.groups[group].value_bits[slot]);
            }
        }

        wire::RtBodyHeader header;
        header.dict_id = item.dict_id;
        header.topic_id = item.topic_id;
        header.t_us = item.t_us;

        std::size_t body_length = 0;
        ok = ok && wire::encode_rt_body(header, groups, item.group_count, g_body, sizeof(g_body),
                                        body_length) == wire::RtEncodeStatus::OK;
        ok = ok && same(item.body, g_body, body_length);

        wire::RtReader reader;
        ok = ok && reader.parse(item.body.data, item.body.length) == wire::RtDecodeStatus::OK;
        ok = ok && reader.header().dict_id == item.dict_id &&
             reader.header().topic_id == item.topic_id && reader.header().t_us == item.t_us &&
             reader.group_count() == item.group_count && reader.trailing_bytes() == 0;
        for (std::size_t group = 0; ok && group < item.group_count; group = group + 1) {
            wire::RtGroup decoded;
            ok = reader.group_at(group, decoded) && decoded.age_ms == item.groups[group].age_ms &&
                 decoded.present == item.groups[group].present;
            for (std::size_t slot = 0; ok && slot < wire::MAX_SLOTS_PER_TOPIC; slot = slot + 1) {
                if (wire::rt_slot_present(decoded.present, slot)) {
                    ok = float_bits(decoded.values[slot]) == item.groups[group].value_bits[slot];
                }
            }
        }
        record(*result, ok, item.name);
    }

    for (std::size_t index = 0; index < RT_REJECT_CASES_COUNT; index = index + 1) {
        const RtRejectCase& item = RT_REJECT_CASES[index];
        wire::RtReader reader;
        const wire::RtDecodeStatus status = reader.parse(item.body.data, item.body.length);
        record(body_result, status != wire::RtDecodeStatus::OK && !reader.is_parsed(), item.name);
    }

    for (std::size_t index = 0; index < RT_TOLERATE_CASES_COUNT; index = index + 1) {
        const RtTolerateCase& item = RT_TOLERATE_CASES[index];
        wire::RtReader reader;
        const bool ok = reader.parse(item.body.data, item.body.length) == wire::RtDecodeStatus::OK &&
                        reader.consumed_bytes() == item.consumed &&
                        reader.trailing_bytes() == item.body.length - item.consumed;
        record(body_result, ok, item.name);
    }

    for (std::size_t index = 0; index < RT_TIME_REJECT_CASES_COUNT; index = index + 1) {
        const RtTimeRejectCase& item = RT_TIME_REJECT_CASES[index];
        wire::RtBodyHeader header;
        header.t_us = item.t_us;
        std::size_t body_length = 0;
        const wire::RtEncodeStatus status =
            wire::encode_rt_body(header, nullptr, 0, g_body, sizeof(g_body), body_length);
        record(time_result, status == wire::RtEncodeStatus::TIME_OUT_OF_RANGE && body_length == 0,
               item.name);
    }
}

void run_replay(ClassResult& result) {
    for (std::size_t index = 0; index < REPLAY_SEQUENCES_COUNT; index = index + 1) {
        const ReplaySequence& item = REPLAY_SEQUENCES[index];
        // 256 windows: static, not on the stack.
        static wire::ReplayTable table;
        table.reset();
        bool ok = true;
        for (std::size_t step = 0; step < item.step_count; step = step + 1) {
            const ReplayStep& expected = item.steps[step];
            if (table.check_and_update(expected.src, expected.epoch, expected.counter) !=
                expected.expected) {
                ok = false;
            }
        }
        record(result, ok, item.name);
    }
}

void run_kdf(ClassResult& result) {
    for (std::size_t index = 0; index < KDF_CASES_COUNT; index = index + 1) {
        const KdfCase& item = KDF_CASES[index];
        const pair_keys::ProjectId project = to_array(item.project_id);
        const pair_keys::DeviceId low = to_array(item.low_id);
        const pair_keys::DeviceId high = to_array(item.high_id);
        const pair_keys::PairRoot root = to_array(item.pair_root);

        // Given in reverse order: the context sorts them.
        pair_keys::PairContext context;
        bool ok = context.begin(project, high, low, root) == pair_keys::DeriveStatus::OK;
        ok = ok && same(item.salt, context.salt().data(), 32) && same(item.prk, context.prk().data(), 32);

        pair_keys::CtlKey ctl = {};
        ok = ok && pair_keys::derive_ctl_key(context, low, high, ctl) == pair_keys::DeriveStatus::OK &&
             same(item.ctl_low_to_high, ctl.data(), ctl.size());
        ok = ok && pair_keys::derive_ctl_key(context, high, low, ctl) == pair_keys::DeriveStatus::OK &&
             same(item.ctl_high_to_low, ctl.data(), ctl.size());

        pair_keys::EspnowLmk lmk = {};
        ok = ok && pair_keys::derive_espnow_lmk(context, lmk) == pair_keys::DeriveStatus::OK &&
             same(item.espnow_lmk, lmk.data(), lmk.size());

        pair_keys::JoinProofKey proof = {};
        ok = ok &&
             pair_keys::derive_join_proof_key(context, low, high, proof) == pair_keys::DeriveStatus::OK &&
             same(item.join_low_to_high, proof.data(), proof.size());
        ok = ok &&
             pair_keys::derive_join_proof_key(context, high, low, proof) == pair_keys::DeriveStatus::OK &&
             same(item.join_high_to_low, proof.data(), proof.size());

        crypto::secure_zero(ctl.data(), ctl.size());
        crypto::secure_zero(proof.data(), proof.size());
        context.wipe();
        record(result, ok, "pair_root_kdf_v1");
    }
}

void run_beacons(ClassResult& result) {
    const crypto::AeadKey key = to_array(IDENTITY_BROADCAST_KEY);

    for (std::size_t index = 0; index < BEACON_CASES_COUNT; index = index + 1) {
        const BeaconCase& item = BEACON_CASES[index];
        std::size_t length = 0;
        bool ok = false;
        if (item.kind == beacon::KIND_PROJECT_BEACON) {
            beacon::ProjectBeacon decoded;
            ok = beacon::decode_project_beacon(item.body.data, item.body.length, decoded) ==
                     beacon::DecodeStatus::OK &&
                 beacon::encode_project_beacon(decoded, g_body, sizeof(g_body), length) &&
                 same(item.body, g_body, length);
        } else {
            beacon::StatusBeacon decoded;
            ok = beacon::decode_status_beacon(item.body.data, item.body.length, decoded) ==
                     beacon::DecodeStatus::OK &&
                 beacon::encode_status_beacon(decoded, g_body, sizeof(g_body), length) &&
                 same(item.body, g_body, length);
        }

        // The protected packet: it opens to the body, and re-protecting the body under the
        // same header reproduces it byte for byte.
        wire::NetHeader header;
        std::size_t plain_length = 0;
        ok = ok && wire::open_frame(key, item.frame.data, item.frame.length, header, g_plain,
                                    sizeof(g_plain), plain_length) == wire::OpenStatus::OK;
        ok = ok && same(item.body, g_plain, plain_length) &&
             header.plane == static_cast<uint8_t>(wire::Plane::BEACON) &&
             header.dst == wire::ADDRESS_BROADCAST;
        std::size_t frame_length = 0;
        ok = ok && wire::protect_frame(key, header, item.body.data, item.body.length, g_frame,
                                       sizeof(g_frame), frame_length) == wire::ProtectStatus::OK &&
             same(item.frame, g_frame, frame_length);
        record(result, ok, item.name);
    }

    for (std::size_t index = 0; index < BEACON_DECODE_FAILURES_COUNT; index = index + 1) {
        const BeaconDecodeFailure& item = BEACON_DECODE_FAILURES[index];
        beacon::DecodeStatus status = beacon::DecodeStatus::OK;
        if (item.kind == beacon::KIND_PROJECT_BEACON) {
            beacon::ProjectBeacon decoded;
            status = beacon::decode_project_beacon(item.body.data, item.body.length, decoded);
        } else {
            beacon::StatusBeacon decoded;
            status = beacon::decode_status_beacon(item.body.data, item.body.length, decoded);
        }
        record(result, status == item.expected, item.name);
    }

    beacon::ProjectExpectation expectation;
    expectation.project_id = to_array(IDENTITY_PROJECT_ID);
    expectation.hub_device_id = to_array(IDENTITY_HUB_DEVICE_ID);
    expectation.project_revision = IDENTITY_PROJECT_REVISION;
    expectation.signal_dictionary_sha256 = to_array(IDENTITY_DICTIONARY_SHA256);
    expectation.espnow_channel = IDENTITY_CHANNEL;
    for (std::size_t index = 0; index < BEACON_VERDICT_CASES_COUNT; index = index + 1) {
        const BeaconVerdictCase& item = BEACON_VERDICT_CASES[index];
        beacon::ProjectBeacon decoded;
        const bool ok = beacon::decode_project_beacon(item.body.data, item.body.length, decoded) ==
                            beacon::DecodeStatus::OK &&
                        beacon::evaluate_project_beacon(expectation, decoded) == item.expected;
        record(result, ok, item.name);
    }
}

}  // namespace

namespace {

// Class 13 through ctl_transport's codec: each frame parses and re-encodes to its canonical
// bytes, and each refusal is refused.
std::size_t reencode(const ctl_transport::Fragment& fragment, uint8_t* out, std::size_t capacity) {
    switch (fragment.kind) {
        case ctl_transport::FrameKind::OPEN_DATA:
        case ctl_transport::FrameKind::DATA:
            return ctl_transport::encode_data(
                out, capacity, fragment.stream_id, fragment.frag_index, fragment.frag_total,
                fragment.kind == ctl_transport::FrameKind::OPEN_DATA, fragment.critical,
                fragment.data, fragment.data_length);
        case ctl_transport::FrameKind::DATA_CLOSE:
            return ctl_transport::encode_data_close(out, capacity, fragment.stream_id,
                                                    fragment.frag_index, fragment.frag_total,
                                                    fragment.close, fragment.data,
                                                    fragment.data_length);
        case ctl_transport::FrameKind::ACK:
            return ctl_transport::encode_ack(out, capacity, fragment.stream_id, fragment.ack);
        case ctl_transport::FrameKind::NACK:
            return ctl_transport::encode_nack(out, capacity, fragment.stream_id,
                                              fragment.nack.indices, fragment.nack.count);
        case ctl_transport::FrameKind::CLOSE:
            return ctl_transport::encode_close(out, capacity, fragment.stream_id, fragment.close);
    }
    return 0;
}

void run_ctl_fragments(ClassResult& result) {
    for (std::size_t index = 0; index < CTL_FRAME_CASES_COUNT; index = index + 1) {
        const CtlFrameCase& entry = CTL_FRAME_CASES[index];
        ctl_transport::Fragment fragment;
        uint8_t out[ctl_transport::MAX_FRAGMENT_BYTES] = {};
        const bool parsed = ctl_transport::parse_fragment(entry.raw.data, entry.raw.length, fragment);
        const std::size_t length = parsed ? reencode(fragment, out, sizeof(out)) : 0;
        record(result, parsed && length == entry.canonical.length && same(entry.canonical, out, length),
               entry.name);
    }
    for (std::size_t index = 0; index < CTL_REFUSAL_CASES_COUNT; index = index + 1) {
        const CtlRefusalCase& entry = CTL_REFUSAL_CASES[index];
        ctl_transport::Fragment fragment;
        record(result, !ctl_transport::parse_fragment(entry.raw.data, entry.raw.length, fragment),
               entry.name);
    }
}

}  // namespace

uint32_t CorpusReport::total_passed() const {
    uint32_t total = 0;
    for (const ClassResult& result : classes) {
        total = total + result.passed;
    }
    return total;
}

uint32_t CorpusReport::total_failed() const {
    uint32_t total = 0;
    for (const ClassResult& result : classes) {
        total = total + result.failed;
    }
    return total;
}

CorpusReport run_corpus() {
    CorpusReport report;
    const char* const labels[CORPUS_CLASS_COUNT] = {"nonce", "aead", "rt_body", "rt_float",
                                                    "rt_time", "replay", "pair_root_kdf",
                                                    "beacon", "ctl_fragment"};
    const uint8_t numbers[CORPUS_CLASS_COUNT] = {1, 2, 3, 4, 5, 6, 7, 8, 13};
    for (std::size_t index = 0; index < CORPUS_CLASS_COUNT; index = index + 1) {
        report.classes[index].wire_class = numbers[index];
        report.classes[index].label = labels[index];
    }

    run_nonces(report.classes[0]);
    run_aead(report.classes[1]);
    run_rt(report.classes[2], report.classes[3], report.classes[4]);
    run_replay(report.classes[5]);
    run_kdf(report.classes[6]);
    run_beacons(report.classes[7]);
    run_ctl_fragments(report.classes[8]);
    return report;
}

}  // namespace corpus
}  // namespace bench
}  // namespace obduck
