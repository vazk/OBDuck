#pragma once

// The Hub's end of vector class 10: the Console's roster and runtime envelopes (D-097, D-098).
// Normative: docs/14-wire-format.md section "V1 end-to-end envelopes - frozen", Class 10. The
// envelope itself, its gate and the challenges are e2e_envelope's; this is what the Hub does
// with an envelope once it is for the Hub.
//
// KEYS. Four, from project_admin_key by D-044-style HKDF, one per purpose and direction
// (derive_admin_keys). The Hub opens a roster request with roster_c2h and a runtime command
// with runtime_c2h, and seals each answer under the purpose's hub -> Console key. Only the
// Console and the Hub hold project_admin_key: the Bridge relays these envelopes and cannot
// open one (invariant 6: authority is the key, never the peer's role).
//
// ROSTER (purpose 0x01). An AdminChallengeRequest draws a one-use AdminChallenge. A
// RosterRequest, once its envelope opens, is checked in this order, every answer sealed:
//
//    1. challenge_id outstanding                        WRONG_STATE  CHALLENGE_UNKNOWN
//       consumed from here, whatever the outcome
//    2. boot_nonce the Hub's current one                WRONG_STATE  NONE
//    3. uptime at most the challenge's expiry           WRONG_STATE  CHALLENGE_EXPIRED
//    4. current_revision the active revision            WRONG_STATE  REVISION_CONFLICT
//       next_revision above it                          WRONG_STATE  ROLLBACK_REVISION
//    5. expires_uptime_us in the future                 INVALID_ARGUMENT DEADLINE_EXPIRED
//       and at most 600 s ahead                         INVALID_ARGUMENT DEADLINE_TOO_FAR
//    6. transaction_id 16 nonzero bytes, an op set      INVALID_ARGUMENT MALFORMED_PAYLOAD
//    7. AbortTransaction: deletes the pending record of its transaction, OK; with none, OK
//       with already_applied
//    8. the pending record's own transaction: same content (revisions and op) is OK with
//       already_applied and only its expiry refreshed; other content INVALID_ARGUMENT
//       TRANSACTION_CONFLICT. A pending record of another transaction is replaced, below,
//       without asking (D-088)
//    9. StageMember's content                           INVALID_ARGUMENT BUNDLE_CONTENT_INVALID
//       an ID, MAC or address an active member holds    INVALID_ARGUMENT MEMBER_CONFLICT
//   10. the pending record is written, OK
//
// A body that does not decode is INVALID_ARGUMENT / MALFORMED_PAYLOAD, sealed, and consumes
// nothing. A pending record holds only within the boot that staged it: boot() deletes it,
// because its expiry could not be judged after a reboot without a trusted clock. The record
// lives in this object; promoting it follows the join proof (class 16), which is not here.
//
// RUNTIME (purpose 0x02). A RuntimeCommand carries the existing CommandRequest, a deadline on
// the Hub's uptime and the state revision it was composed against. In this order:
//
//    1. sender_id 16 bytes, not zero                    PERMISSION_DENIED INVALID_IDENTIFIER
//       The key authenticates the Console; the ID scopes the result cache and is not compared
//       with the relaying peer (D-077 rule 12 leaves it to the envelope).
//    2. a command set                                   UNSUPPORTED  UNKNOWN_MESSAGE_TYPE
//       request ID not zero                             INVALID_ARGUMENT MALFORMED_PAYLOAD
//       boot_nonce 16 bytes                             INVALID_ARGUMENT INVALID_IDENTIFIER
//    3. boot_nonce the current one, or zero for         WRONG_STATE  NONE
//       GetStatus only (D-045). First, so an old envelope's deadline cannot look current on
//       a new boot's uptime clock.
//    4. GetStatus: answered now with the StatusReport, neither deadline-checked nor recorded.
//       GetLogStatus: answered now by the domain, likewise (D-112); step 3 holds it to this boot
//    5. uptime at most the deadline                     WRONG_STATE  DEADLINE_EXPIRED
//       the deadline at most 30 s ahead                 INVALID_ARGUMENT DEADLINE_TOO_FAR
//    6. the result cache, keyed (sender_id, boot_nonce, request_id): a replay gets the
//       recorded result, sealed afresh (D-064, D-082)
//    7. expected_state_revision the state revision      WRONG_STATE  STATE_REVISION_MISMATCH
//       After the cache, so a lost answer is still recovered from it; before execution, so a
//       replay whose cache entry was evicted cannot undo a newer command (D-097).
//    8. the project revision                            WRONG_STATE  NONE
//       then execution, whose result is recorded and sealed
//
// A refusal reports state revision 0 (D-083) and is not recorded. The domain - what a command
// does to streaming, the plan and logging - is the RuntimeDomain the caller supplies; in the
// firmware it is the Hub's HubCommands (Phase C).
//
// The result cache is boot_identity's CommandTarget, owned here and begun at every boot().
//
// No allocation. The decoded request, the answer's message and the body scratch live in this
// object.

#include "obduck/boot_identity/boot_identity.hpp"
#include "obduck/crypto/crypto.hpp"
#include "obduck/e2e_envelope/challenges.hpp"
#include "obduck/e2e_envelope/envelope.hpp"

#include "admin.pb.h"
#include "control.pb.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace obduck {
namespace hub_admin {

using e2e_envelope::Id;
using e2e_envelope::RootKey;

// Exact case-sensitive ASCII labels, each used with one 0x00 delimiter.
extern const char ADMIN_SALT_LABEL[];
extern const char ROSTER_C2H_LABEL[];
extern const char ROSTER_H2C_LABEL[];
extern const char RUNTIME_C2H_LABEL[];
extern const char RUNTIME_H2C_LABEL[];

struct AdminKeys {
    crypto::AeadKey roster_c2h = {};
    crypto::AeadKey roster_h2c = {};
    crypto::AeadKey runtime_c2h = {};
    crypto::AeadKey runtime_h2c = {};

    void wipe();
};

// docs/14's Keys: admin_salt from project_id and hub_id, then the four expands.
bool derive_admin_keys(const RootKey& project_admin_key, const Id& project_id, const Id& hub_id,
                       AdminKeys& keys_out);

constexpr uint64_t ROSTER_EXPIRY_MAX_US = 600000000;
constexpr uint64_t RUNTIME_DEADLINE_MAX_US = 30000000;
constexpr uint32_t GAUGE_ADDRESS_FIRST = 0x20;
constexpr uint32_t GAUGE_ADDRESS_LAST = 0x3F;

// The active roster a StageMember must not collide with. Eight Gauges and, in V1, the Bridge.
constexpr std::size_t MAX_ACTIVE_MEMBERS = 9;

constexpr std::size_t MAC_BYTES = 6;
using Mac = std::array<uint8_t, MAC_BYTES>;

struct RosterMember {
    Id device_id = {};
    Mac factory_mac = {};
    uint32_t logical_address = 0;
};

// The one pending roster record, as step 10 wrote it.
struct PendingRecord {
    bool present = false;
    Id transaction_id = {};
    uint32_t current_revision = 0;
    uint32_t next_revision = 0;
    uint64_t expires_uptime_us = 0;
    obduck_admin_StageMember member = obduck_admin_StageMember_init_zero;
};

// What a runtime command does to the Hub. The firmware's implementation is the Hub's runtime
// (HubCommands, D-064: idempotent by domain state); a test supplies a model.
struct RuntimeOutcome {
    obduck_ctl_StatusCode status = obduck_ctl_StatusCode_STATUS_CODE_OK;
    uint32_t detail_code = 0;
};

class RuntimeDomain {
public:
    RuntimeDomain() = default;
    virtual ~RuntimeDomain() = default;

    RuntimeDomain(const RuntimeDomain& other) = delete;
    RuntimeDomain& operator=(const RuntimeDomain& other) = delete;

    // The revision of the runtime state, which moves only when a command changes it.
    virtual uint32_t state_revision() const = 0;

    // Fills `report`, which arrives zeroed. HubAdmin then writes the fields it owns: the
    // project and Hub IDs, the active project revision, the state revision, the boot nonce
    // and the uptime the request arrived at, which is the clock its deadlines run on.
    virtual void fill_status(obduck_ctl_StatusReport& report) = 0;

    // Runs a command HubAdmin accepted: every check passed and the cache had no record of it.
    // The domain moves its state revision when the state changed. GetLogStatus is a read, run
    // at step 4 and never recorded (D-112): the domain answers it and changes nothing.
    virtual RuntimeOutcome execute(const obduck_ctl_CommandRequest& request) = 0;
};

struct HubAdminCounters {
    uint32_t envelopes = 0;
    uint32_t refused_before_open = 0;
    uint32_t challenges_issued = 0;
    uint32_t challenges_dropped = 0;
    uint32_t roster_results = 0;
    uint32_t runtime_results = 0;
    uint32_t runtime_replays = 0;
    // A random draw failed, or an answer would not encode or seal: nothing was sent.
    uint32_t unanswered = 0;
};

class HubAdmin {
public:
    // `nonces` draws every answer's envelope nonce and `challenge_ids` every challenge ID; on
    // the device both are the hardware RNG. `keys` is copied.
    HubAdmin(const Id& project_id, const Id& hub_id, const AdminKeys& keys,
             RuntimeDomain& runtime, e2e_envelope::RandomSource& nonces,
             e2e_envelope::RandomSource& challenge_ids);
    ~HubAdmin();

    HubAdmin(const HubAdmin& other) = delete;
    HubAdmin& operator=(const HubAdmin& other) = delete;

    // The active configuration's revision and roster. False when there are more members than
    // MAX_ACTIVE_MEMBERS, which leaves the roster as it was.
    bool set_roster(uint32_t active_revision, const RosterMember* members, std::size_t count);

    // A new boot: challenges, the result cache and the pending record are gone. False for an
    // all-zero nonce, which leaves the Hub with no boot identity: it then issues no challenge
    // and runs no command.
    bool boot(const e2e_envelope::BootNonce& boot_nonce);

    // One envelope, as it arrived, at the Hub's uptime `now_us`.
    void receive(const uint8_t* envelope, std::size_t length, uint64_t now_us,
                 e2e_envelope::Answer& answer_out);

    uint32_t active_revision() const {
        return active_revision_;
    }

    const PendingRecord& pending() const {
        return pending_;
    }

    const HubAdminCounters& counters() const {
        return counters_;
    }

private:
    static bool serves(uint8_t purpose, uint8_t kind);

    void answer_challenge(uint64_t now_us, e2e_envelope::Answer& answer_out);
    void answer_roster(const uint8_t* body, std::size_t length, uint64_t now_us,
                       e2e_envelope::Answer& answer_out);
    void answer_runtime(const uint8_t* body, std::size_t length, uint64_t now_us,
                        e2e_envelope::Answer& answer_out);

    e2e_envelope::Outcome check_roster(const obduck_admin_RosterRequest& request, uint64_t now_us,
                                       bool& already_applied_out);
    e2e_envelope::Outcome check_stage_member(const obduck_admin_StageMember& member) const;
    bool pending_has_same_content(const obduck_admin_RosterRequest& request) const;

    void roster_result(const obduck_admin_RosterRequest* request,
                       const e2e_envelope::Outcome& outcome, bool already_applied,
                       e2e_envelope::Answer& answer_out);
    void runtime_result(uint32_t request_id, obduck_ctl_StatusCode status, uint32_t detail_code,
                        uint32_t state_revision, const obduck_ctl_StatusReport* report,
                        e2e_envelope::Answer& answer_out);
    void runtime_refusal(uint32_t request_id, obduck_ctl_StatusCode status,
                         e2e_envelope::DetailCode detail, e2e_envelope::Answer& answer_out);

    Id project_id_;
    Id hub_id_;
    AdminKeys keys_;
    RuntimeDomain& runtime_;
    e2e_envelope::RandomSource& nonces_;
    e2e_envelope::ChallengeTable challenges_;
    boot_identity::CommandTarget command_target_;

    uint32_t active_revision_ = 0;
    RosterMember members_[MAX_ACTIVE_MEMBERS];
    std::size_t member_count_ = 0;
    PendingRecord pending_;
    HubAdminCounters counters_;

    // One envelope at a time: the opened body, the decoded request and the answer's message.
    uint8_t body_[e2e_envelope::MAX_BODY_BYTES] = {};
    uint8_t scratch_[e2e_envelope::MAX_BODY_BYTES] = {};
    union Incoming {
        obduck_admin_RosterRequest roster;
        obduck_admin_RuntimeCommand runtime;
    } incoming_ = {};
    union Outgoing {
        obduck_admin_AdminChallenge challenge;
        obduck_admin_RosterResult roster;
        obduck_admin_RuntimeResult runtime;
    } outgoing_ = {};
};

}  // namespace hub_admin
}  // namespace obduck
