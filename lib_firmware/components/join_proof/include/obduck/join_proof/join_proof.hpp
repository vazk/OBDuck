#pragma once

// The V1 join proof: JOIN_PROOF from C, JOIN_ACCEPTED from A and PEER_CONFIRMED from B (D-097).
//
// Normative: docs/14-wire-format.md § "V1 join proof - frozen", with vector class 16,
// schema/testvectors/join_proof_v1.json. A JOIN body is the whole CtlEnvelope.body of
// msg_type 10 JOIN, critical, on the pairwise ctl session between C and the verifier, which
// encrypts and authenticates it under that edge's ctl keys. This file is the body; carrying it
// is ctl_dispatch's.
//
//   off  size  field
//     0  u8    kind                 1 JOIN_PROOF, 2 JOIN_ACCEPTED, 3 PEER_CONFIRMED
//     1  u8    version              1
//     2  u16   reserved             zero on transmit, covered by the tag
//     4  16 B  project_id
//    20  16 B  prover_id            C's stable ID
//    36  16 B  verifier_id          A's or B's stable ID
//    52  16 B  transaction_id       the transaction that staged C
//    68  u32   project_revision     the revision C activated, little-endian
//    72  16 B  verifier_boot_nonce
//    88  u32   active_revision      JOIN_ACCEPTED only
//    92  32 B  dictionary_sha256    JOIN_ACCEPTED only
//   124  32 B  broadcast_key        JOIN_ACCEPTED only
//   end-32     tag = HMAC-SHA256(key, "OBDuck/join/v1" || 0x00 || every byte before the tag)
//
// Keys are the frozen join_proof(sender, receiver) of the edge's pair root (pair_keys):
// join_proof(C, A) for C's proof to A, join_proof(A, C) for A's answer, and likewise on the
// B-to-C root. Every tag and echoed field is compared in constant time. No field is random, so
// a repeated proof draws the same answer byte for byte.
//
// Roles. JoinProver is C's. JoinVerifier is A's (it answers with the broadcast key) or B's (it
// answers PEER_CONFIRMED and holds no broadcast key); neither role takes or holds
// project_admin_key or device_management_root.
//
// Not decided here, because docs/14 and the vectors leave it open (D-097's recorded gaps, which
// are the owner's): what an active member's re-join is checked against beyond the transaction
// and revision it was staged with; when and how often C retries a proof; and B's rule for its
// pending peer across a reboot. Persisting a promotion is the caller's: handle() reports it.
//
// Nothing here allocates.

#include "obduck/pair_keys/pair_keys.hpp"

#include "control.pb.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace obduck {
namespace join_proof {

constexpr uint8_t VERSION = 1;
constexpr std::size_t TAG_BYTES = 32;
constexpr std::size_t JOIN_PROOF_BYTES = 120;
constexpr std::size_t JOIN_ACCEPTED_BYTES = 188;
constexpr std::size_t PEER_CONFIRMED_BYTES = 120;
constexpr std::size_t MAX_BODY_BYTES = JOIN_ACCEPTED_BYTES;

// Bytes 4-87, which an answer echoes from the proof.
constexpr std::size_t ECHO_OFFSET = 4;
constexpr std::size_t ECHO_END = 88;

constexpr std::size_t TRANSACTION_ID_BYTES = 16;
constexpr std::size_t BOOT_NONCE_BYTES = 16;
constexpr std::size_t DICTIONARY_SHA256_BYTES = 32;
constexpr std::size_t BROADCAST_KEY_BYTES = 32;

extern const char TAG_LABEL[];  // "OBDuck/join/v1"

enum class BodyKind : uint8_t {
    JOIN_PROOF = 0x01,
    JOIN_ACCEPTED = 0x02,
    PEER_CONFIRMED = 0x03
};

using TransactionId = std::array<uint8_t, TRANSACTION_ID_BYTES>;
using BootNonce = std::array<uint8_t, BOOT_NONCE_BYTES>;
using DictionarySha256 = std::array<uint8_t, DICTIONARY_SHA256_BYTES>;
using BroadcastKey = std::array<uint8_t, BROADCAST_KEY_BYTES>;

// CommandResult.detail_code for a refused JOIN body. The numbers are usb_protocol::DetailCode's
// registry (docs/17), which schema/testvectors/usb_authority_v1.json pins; the class-16 runner
// checks each against its vector.
enum class JoinDetail : uint32_t {
    NONE = 0,
    MALFORMED_PAYLOAD = 6,
    WRONG_TARGET = 7,
    TRANSACTION_MISMATCH = 13,
    INVALID_IDENTIFIER = 21,
    JOIN_PROOF_INVALID = 39
};

// Bytes 4-87: what a proof binds and an answer echoes.
struct JoinFields {
    pair_keys::ProjectId project_id = {};
    pair_keys::DeviceId prover_id = {};
    pair_keys::DeviceId verifier_id = {};
    TransactionId transaction_id = {};
    uint32_t project_revision = 0;
    BootNonce verifier_boot_nonce = {};
};

// JOIN_ACCEPTED's own fields.
struct AcceptedFields {
    uint32_t active_revision = 0;
    DictionarySha256 dictionary_sha256 = {};
    BroadcastKey broadcast_key = {};
};

// The tag of `body`'s first `length` bytes, which are everything before the tag.
void compute_tag(const pair_keys::JoinProofKey& key, const uint8_t* body, std::size_t length,
                 uint8_t tag_out[TAG_BYTES]);

// True when the body's last TAG_BYTES are the tag of what precedes them, compared in constant
// time. False for a body no longer than a tag.
bool tag_verifies(const pair_keys::JoinProofKey& key, const uint8_t* body, std::size_t length);

void write_fields(const JoinFields& fields, uint8_t* body);
void read_fields(const uint8_t* body, JoinFields& fields_out);

// Each returns the body's length, JOIN_PROOF_BYTES or JOIN_ACCEPTED_BYTES or
// PEER_CONFIRMED_BYTES, or 0 when `capacity` is too small. `echo` is a proof's bytes 4-87.
std::size_t encode_join_proof(const pair_keys::JoinProofKey& key, const JoinFields& fields, uint8_t* out,
                              std::size_t capacity);
std::size_t encode_join_accepted(const pair_keys::JoinProofKey& key, const uint8_t* echo,
                                 const AcceptedFields& accepted, uint8_t* out, std::size_t capacity);
std::size_t encode_peer_confirmed(const pair_keys::JoinProofKey& key, const uint8_t* echo, uint8_t* out,
                                  std::size_t capacity);

void read_accepted(const uint8_t* body, AcceptedFields& accepted_out);

enum class VerifierRole : uint8_t {
    HUB = 0,     // A: promotes a pending roster member and answers JOIN_ACCEPTED
    BRIDGE = 1   // B: confirms its pending B-to-C peer and answers PEER_CONFIRMED
};

enum class MemberState : uint8_t {
    NONE = 0,
    PENDING = 1,
    ACTIVE = 2
};

// A verifier's answer to one JOIN body.
struct VerifierOutcome {
    enum class Answer : uint8_t {
        COMMAND_RESULT = 0,  // a refusal: CtlMessageType 4, CommandResult(status, detail)
        JOIN_ACCEPTED = 1,
        PEER_CONFIRMED = 2
    };

    Answer answer = Answer::COMMAND_RESULT;
    obduck_ctl_StatusCode status = obduck_ctl_StatusCode_STATUS_CODE_OK;
    JoinDetail detail = JoinDetail::NONE;
    // A pending member became active in this call: the caller persists the promotion, and on
    // A the new active revision, before it sends the answer.
    bool promoted = false;
    // The answer body's length, written to the caller's buffer; 0 for a refusal.
    std::size_t body_length = 0;
};

// The refusal as the CommandResult a verifier sends: request_id 0 and state_revision 0, since a
// JOIN body carries neither, and no human_detail.
void fill_command_result(const VerifierOutcome& outcome, obduck_ctl_CommandResult& result_out);

// One verifier, A's or B's, and its pending and active members. Holds each member's two join
// keys, derived from the edge's pair root when the member is added; the root is not kept.
class JoinVerifier {
public:
    // One per Gauge a project can hold.
    static constexpr std::size_t MAX_MEMBERS = 8;

    // A's verifier. Its answers carry these; a promotion makes the proof's revision active.
    JoinVerifier(const pair_keys::ProjectId& project_id, const pair_keys::DeviceId& hub_id,
                 const BootNonce& boot_nonce, uint32_t active_revision,
                 const DictionarySha256& dictionary_sha256, const BroadcastKey& broadcast_key);

    // B's verifier. It holds no broadcast key.
    JoinVerifier(const pair_keys::ProjectId& project_id, const pair_keys::DeviceId& bridge_id,
                 const BootNonce& boot_nonce);

    ~JoinVerifier();

    JoinVerifier(const JoinVerifier& other) = delete;
    JoinVerifier& operator=(const JoinVerifier& other) = delete;

    // A member staged in this boot (pending) or loaded from the persisted roster (active), with
    // the transaction and revision it was staged under. False when the table is full, the ID is
    // already a member, or the keys cannot be derived (the device ID is the verifier's own).
    bool add_member(MemberState state, const pair_keys::DeviceId& device_id,
                    const TransactionId& transaction_id, uint32_t project_revision,
                    const pair_keys::PairRoot& pair_root);

    // A's boot: the new boot nonce, and every pending member deleted, since a pending roster
    // record holds only within the boot that staged it (D-097); active members stay. False, and
    // nothing changes, for B: what its pending peer does across a reboot is not yet specified.
    bool reboot(const BootNonce& boot_nonce);

    // One JOIN body from `authenticated_peer`, the device the pairwise ctl session proved. The
    // answer body, if any, is written to `answer_out`, which holds MAX_BODY_BYTES.
    VerifierOutcome handle(const pair_keys::DeviceId& authenticated_peer, const uint8_t* body,
                           std::size_t length, uint8_t* answer_out, std::size_t capacity);

    VerifierRole role() const {
        return role_;
    }

    uint32_t active_revision() const {
        return active_revision_;
    }

    // The member's state, and its transaction when it is one.
    MemberState member_state(const pair_keys::DeviceId& device_id, TransactionId* transaction_out) const;

private:
    struct Member {
        MemberState state = MemberState::NONE;
        pair_keys::DeviceId device_id = {};
        TransactionId transaction_id = {};
        uint32_t project_revision = 0;
        pair_keys::JoinProofKey proof_key = {};   // join_proof(C, verifier)
        pair_keys::JoinProofKey answer_key = {};  // join_proof(verifier, C)
    };

    Member* find(const pair_keys::DeviceId& device_id);
    const Member* find(const pair_keys::DeviceId& device_id) const;
    static void wipe(Member& member);

    VerifierRole role_;
    pair_keys::ProjectId project_id_ = {};
    pair_keys::DeviceId own_id_ = {};
    BootNonce boot_nonce_ = {};
    uint32_t active_revision_ = 0;
    DictionarySha256 dictionary_sha256_ = {};
    BroadcastKey broadcast_key_ = {};
    Member members_[MAX_MEMBERS];
};

enum class ProverVerdict : uint8_t {
    ACCEPT = 0,       // verified; on A's edge the broadcast key is written
    IGNORE = 1,       // anything else: C keeps proving from LINK_REPAIR
    OUT_OF_SYNC = 2   // a verified JOIN_ACCEPTED of another dictionary: no key kept
};

const char* prover_verdict_name(ProverVerdict verdict);

// C's proof to one verifier, and its verdict on that verifier's answer.
class JoinProver {
public:
    JoinProver() = default;
    ~JoinProver();

    JoinProver(const JoinProver& other) = delete;
    JoinProver& operator=(const JoinProver& other) = delete;

    // Derives the edge's two join keys from its pair root and builds the proof. On A's edge,
    // `own_dictionary_sha256` is C's dictionary hash; on B's it is ignored and may be null.
    // False when the keys cannot be derived.
    bool begin(VerifierRole verifier_role, const JoinFields& fields, const pair_keys::PairRoot& pair_root,
               const DictionarySha256* own_dictionary_sha256);

    const uint8_t* proof() const {
        return proof_;
    }

    std::size_t proof_length() const {
        return ready_ ? JOIN_PROOF_BYTES : 0;
    }

    // An answer from the verifier. `broadcast_key_out` is written only on ACCEPT from A.
    ProverVerdict judge(const uint8_t* answer, std::size_t length, BroadcastKey& broadcast_key_out) const;

    void wipe();

private:
    bool ready_ = false;
    VerifierRole verifier_role_ = VerifierRole::HUB;
    uint32_t own_revision_ = 0;
    DictionarySha256 own_dictionary_sha256_ = {};
    pair_keys::JoinProofKey answer_key_ = {};  // join_proof(verifier, C)
    uint8_t proof_[JOIN_PROOF_BYTES] = {};
};

}  // namespace join_proof
}  // namespace obduck
