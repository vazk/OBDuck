#pragma once

// The receive-side dispatcher: who is allowed to ask for what, and the G2 message handlers.
//
// Two rules here are safety boundaries, not features:
//
//   * `SetCanMode`, `SetDiagnosticPoller` and `ExecuteCommand` are accepted only on a
//     directly attached Console product USB interface. A dispatcher constructed for a
//     radio-facing transport refuses them with PERMISSION_DENIED before decoding a payload
//     and without touching any state (docs/17-mvp-usb-protocol.md § Local-only safety
//     surfaces).
//   * A Gauge is refused every Hub mutation even when its transport authentication is valid
//     (D-048, invariant 6). Authority comes from the authenticated policy, never from having
//     completed a handshake.
//
// Both are checked before the payload is parsed, so a refusal cannot depend on the contents
// of a message the caller was not allowed to send.
//
// The dispatcher owns no crypto and no storage. The whole-object digest and the staging slot
// are injected, which keeps this component host-testable and stops a protocol object from
// growing a flash driver.

#include "obduck/boot_identity/boot_identity.hpp"
#include "obduck/usb_protocol/framing.hpp"
#include "obduck/usb_protocol/message_types.hpp"
#include "obduck/usb_protocol/messages.hpp"
#include "obduck/usb_protocol/object_messages.hpp"
#include "obduck/usb_protocol/object_service.hpp"
#include "obduck/usb_protocol/telemetry.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace usb_protocol {

enum class TransportOrigin : uint8_t {
    LOCAL_USB = 0,   // the directly attached Console product CDC interface
    RADIO = 1        // any dispatcher reachable over ESP-NOW, directly or through a Bridge
};

enum class PeerRole : uint8_t {
    UNKNOWN = 0,
    CONSOLE = 1,
    GAUGE = 2,
    BRIDGE = 3
};

// `detail_code` in the response preamble. docs/17-mvp-usb-protocol.md freezes the top-level
// status codes and says a detail code exists; it does not enumerate them, so this registry is
// ours. It is pinned by schema/testvectors/usb_authority_v1.json so the Console and the
// firmware cannot drift. Logic may branch on these; it never branches on `human_detail`.
enum class DetailCode : uint32_t {
    NONE = 0,
    LOCAL_USB_ONLY = 1,
    GAUGE_MAY_NOT_MUTATE = 2,
    HUB_ONLY = 3,
    NOT_IMPLEMENTED_IN_THIS_BUILD = 4,
    HELLO_REQUIRED = 5,
    MALFORMED_PAYLOAD = 6,
    WRONG_TARGET = 7,
    UNSUPPORTED_BUNDLE_FORMAT = 8,
    ROLLBACK_REVISION = 9,
    BUNDLE_TOO_LARGE = 10,
    TRANSACTION_BUSY = 11,
    NO_TRANSACTION = 12,
    TRANSACTION_MISMATCH = 13,
    NON_CONTIGUOUS_CHUNK = 14,
    OVERLAP_CONFLICT = 15,
    INCOMPLETE_BUNDLE = 16,
    DIGEST_MISMATCH = 17,
    DECLARED_SIZE_MISMATCH = 18,
    DICTIONARY_MISMATCH = 19,
    RATE_REQUIRED = 20,
    INVALID_IDENTIFIER = 21,
    UNKNOWN_MESSAGE_TYPE = 22,
    // D-068: the bundle arrived intact and one of its content rules refused it. The
    // response's human_detail names the rule, such as "CHANNEL_INVALID".
    BUNDLE_CONTENT_INVALID = 23,
    // The bundle was acceptable and could not be persisted. The previous configuration is still
    // active in this boot; a reconnecting Hello reports which revision the next boot runs.
    CONFIGURATION_STORE_FAILED = 24,
    // D-094, the object transfer. A device does not accept this object type at all.
    OBJECT_TYPE_UNSUPPORTED = 25,
    // An object needs an active, valid configuration: a FACTORY or FAULTED device takes none.
    NOT_PROVISIONED = 26,
    // A display bundle or IdentifyGauge on a Gauge whose panel did not identify.
    DISPLAY_UNAVAILABLE = 27,
    // D-097, V1's end-to-end envelopes and join proof. No MVP USB request answers these.
    ENVELOPE_AUTH_FAILED = 28,
    CHALLENGE_UNKNOWN = 29,
    CHALLENGE_EXPIRED = 30,
    DEADLINE_EXPIRED = 31,
    DEADLINE_TOO_FAR = 32,
    STATE_REVISION_MISMATCH = 33,
    REVISION_CONFLICT = 34,
    TRANSACTION_CONFLICT = 35,
    MEMBER_CONFLICT = 36,
    BASE_CONFIGURATION_MISMATCH = 37,
    // Registered and never sent: an already-applied answer is OK / NONE with a field (D-098).
    ALREADY_APPLIED = 38,
    JOIN_PROOF_INVALID = 39
};

// The bundle format this build understands.
constexpr uint32_t SUPPORTED_BUNDLE_FORMAT_VERSION = 1;

struct PeerContext {
    PeerRole role = PeerRole::UNKNOWN;
    // True when the link layer proved the peer holds the pairwise key. It is deliberately
    // NOT an authorization input for a mutation: see D-048.
    bool transport_authenticated = false;
};

// A whole-object digest over the staged bundle. Production supplies SHA-256; the host tests
// supply a deterministic stand-in, because what is under test is that the dispatcher refuses
// a commit whose digest does not match, not the strength of the hash.
class Digest {
public:
    virtual ~Digest() = default;
    virtual void reset() = 0;
    virtual void update(const uint8_t* data, std::size_t length) = 0;
    virtual void finish(uint8_t* out_32) = 0;
};

// A transaction as the staging slot remembers it across a reboot (docs/17 transaction steps
// 3 and 4: "After disconnect or reboot, the Console resumes only if these match").
struct StagedTransaction {
    TransactionId transaction_id;
    BundleManifest manifest;
    uint32_t next_offset = 0;
};

// The inactive staging slot. Firmware backs this with flash; the host tests back it with
// memory. Either way the active configuration is untouched until commit succeeds
// (invariant 14).
//
// Whether a transaction outlives a power cut is this object's decision, not the
// dispatcher's. The three hooks below default to "nothing survives", which is exactly
// what a memory-backed slot is; a flash-backed slot persists the manifest and the progress
// and answers recover_transaction() after the next boot.
//
// open_transaction() must make the previous transaction gone before it reports success;
// a slot that cannot do that returns false and the dispatcher reports the failure.
class StagingStore {
public:
    virtual ~StagingStore() = default;
    virtual std::size_t capacity() const = 0;
    // Deletes the staged bytes and any persisted transaction. False when storage failed.
    virtual bool clear() = 0;
    virtual bool write(std::size_t offset, const uint8_t* data, std::size_t length) = 0;
    virtual bool read(std::size_t offset, uint8_t* out, std::size_t length) const = 0;

    // A new transaction replaces whatever is staged.
    virtual bool open_transaction(const TransactionId& transaction_id,
                                  const BundleManifest& manifest) {
        (void)transaction_id;
        (void)manifest;
        return clear();
    }

    // `next_offset` bytes are staged. Called after the bytes were written.
    virtual bool record_progress(uint32_t next_offset) {
        (void)next_offset;
        return true;
    }

    // A transaction a previous boot persisted, if one is pending.
    virtual bool recover_transaction(StagedTransaction& out) const {
        (void)out;
        return false;
    }
};

// A fixed-size in-memory staging slot for host tests and bring-up.
template <std::size_t CAPACITY>
class MemoryStagingStore : public StagingStore {
public:
    std::size_t capacity() const override {
        return CAPACITY;
    }

    bool clear() override {
        for (std::size_t index = 0; index < CAPACITY; ++index) {
            bytes_[index] = 0;
        }
        return true;
    }

    bool write(std::size_t offset, const uint8_t* data, std::size_t length) override {
        if (offset > CAPACITY || length > CAPACITY - offset) {
            return false;
        }
        for (std::size_t index = 0; index < length; ++index) {
            bytes_[offset + index] = data[index];
        }
        return true;
    }

    bool read(std::size_t offset, uint8_t* out, std::size_t length) const override {
        if (offset > CAPACITY || length > CAPACITY - offset) {
            return false;
        }
        for (std::size_t index = 0; index < length; ++index) {
            out[index] = bytes_[offset + index];
        }
        return true;
    }

private:
    uint8_t bytes_[CAPACITY] = {};
};

// What this device is and what it currently holds.
struct DeviceState {
    uint32_t kind = DEVICE_ROLE_HUB;
    HardwareRevision hardware_revision;
    VersionString firmware_version;
    MacAddress factory_wifi_mac;
    DeviceId device_id;
    ProjectId project_id;
    uint32_t project_revision = 0;
    Sha256 dictionary_sha256;
    BootNonce boot_nonce;
    uint32_t max_telemetry_hz = 50;
    bool streaming = false;
    bool logging = false;
    bool configuration_fault = false;
    bool storage_fault = false;
    uint32_t state_revision = 0;
    uint64_t uptime_us = 0;
    // Simulates the device running out of room for a bundle larger than its slot. Set from
    // the staging store's capacity at construction.
    uint32_t max_bundle_bytes = 0;
    // The active bundle's SHA-256 and length, empty on a factory device. They are how a repeat
    // commit of it is recognised as already active after a reboot, when the transaction that
    // activated it is no longer known (docs/17).
    Sha256 active_bundle_sha256;
    uint64_t active_bundle_bytes = 0;
};

// The one decision the commit path does not make itself: whether a staged bundle whose length
// and SHA-256 have verified is an acceptable configuration, and making it active if so. The
// provisioning component implements this and this component only calls it, so a protocol
// component never needs to know what a configuration is (D-068).
struct ActivationResult {
    bool activated = false;
    // A refusal made before the activator examined the staged bytes - a staging read that
    // failed - keeps staging; every other refusal drops it (D-085, D-099). True unless the
    // activator says so, so a refusal that forgets to say drops staging rather than keeping
    // bytes no retry can make acceptable. The detail code never decides it.
    bool bytes_examined = true;
    StatusCode status = StatusCode::OK;
    uint32_t detail_code = 0;
    // Shown to the operator: a rule name, never a secret or a value from the bundle.
    const char* reason = "";
};

class ConfigurationActivator {
public:
    virtual ~ConfigurationActivator() = default;
    // `staging` holds exactly `length` verified bytes. Must leave the active configuration
    // untouched unless it returns activated.
    virtual ActivationResult activate(const StagingStore& staging, std::size_t length,
                                      const BundleManifest& manifest) = 0;
};

// The half of GetStatus only the running application knows: whether RT is flowing, a fault
// found after boot, and the uptime. The Hub's radio decides `streaming` once its publisher
// runs; a receive-only Bridge sets it while the Hub's RT is arriving under its bound
// dictionary (D-069).
struct LiveStatus {
    bool streaming = false;
    // ORed with the boot-time configuration fault, never replacing it.
    bool configuration_fault = false;
    uint64_t uptime_us = 0;
};

// Read on the product task while other tasks update it, so an implementation keeps each field
// safe to read concurrently: single words, or a snapshot taken under its own lock.
class StatusSource {
public:
    virtual ~StatusSource() = default;
    virtual LiveStatus live_status() const = 0;
};

// What a command did, as the Hub's domain reports it to the dispatcher (MVP-PLAN.md step 7).
struct CommandOutcome {
    StatusCode status = StatusCode::OK;
    uint32_t detail_code = 0;
    // For the operator, never a value from the request. A retry answered from the result cache
    // carries the first MAX_RECORDED_REASON_CHARS characters of it.
    const char* reason = "";
    // The domain state moved. Only then does the state revision advance: a command that asks
    // for the state the Hub is already in changes nothing, the revision included (D-064).
    bool changed = false;
};

// How much of a reason a recorded result keeps: what is left of boot_identity's 32-byte
// result once the fingerprint, status, detail and state revision are in it (D-082).
constexpr std::size_t MAX_RECORDED_REASON_CHARS = 16;

// The Hub's runtime state behind ExecuteCommand. The dispatcher has refused anyone but the
// directly attached Console, checked the boot nonce and the result cache through
// boot_identity::CommandTarget, and checked the project revision before it calls this; it
// answers GetStatus itself. Called on the product task only.
class CommandExecutor {
public:
    virtual ~CommandExecutor() = default;
    // `state_revision` is the revision the Hub reports if this command changes something,
    // for the executor to publish with the change (the StatusBeacon carries it).
    virtual CommandOutcome execute(const CommandRequest& command, uint32_t state_revision) = 0;
};

struct DispatcherConfig {
    TransportOrigin origin = TransportOrigin::LOCAL_USB;
    DeviceState device;
    StagingStore* staging = nullptr;
    Digest* digest = nullptr;
    // Required for CommitProvision to succeed. A build without one refuses commits rather than
    // reporting an activation that persists nothing.
    ConfigurationActivator* activator = nullptr;
    // Optional. Without one, GetStatus reports the boot-time state.
    const StatusSource* status_source = nullptr;
    // Both, or ExecuteCommand is answered UNSUPPORTED as not implemented (MVP-PLAN.md step 7,
    // D-082). The target holds this boot's nonce, the same one `device.boot_nonce` reports,
    // and the boot-scoped result cache; it outlives every connection. A Hub has one, which
    // the radio's ctl dispatch may share; whoever shares it serialises the calls.
    boot_identity::CommandTarget* command_target = nullptr;
    CommandExecutor* command_executor = nullptr;
    // The typed object transfer, 0x0060 to 0x0065, and IdentifyGauge (D-094). Without one -
    // the Hub's and the Bridge's dispatchers in MVP - all seven are answered UNSUPPORTED /
    // NOT_IMPLEMENTED_IN_THIS_BUILD. Its staging slot is its own, never `staging` above.
    ObjectService objects;
    // The chunk size BeginObjectTransfer advertises, 1 to MAX_OBJECT_CHUNK_BYTES. A larger
    // chunk is refused MALFORMED_PAYLOAD, as one over 1024 is.
    uint32_t max_object_chunk_bytes = static_cast<uint32_t>(MAX_OBJECT_CHUNK_BYTES);
};

// Bounded idempotency cache. docs/17-mvp-usb-protocol.md: during one USB connection the
// device caches the bounded most-recent result for state-changing requests and returns it
// without applying the operation again; a reused request ID with a different payload returns
// REQUEST_ID_CONFLICT. Every state-changing request but ExecuteCommand: that one is answered
// from the CommandTarget's boot-scoped cache and never takes a slot here (D-082).
constexpr std::size_t REQUEST_CACHE_ENTRIES = 4;
constexpr std::size_t MAX_CACHED_RESPONSE_BYTES = 256;

class Dispatcher {
public:
    struct Reply {
        bool has_record = false;
        const uint8_t* record = nullptr;   // complete wire record including the delimiter
        std::size_t record_length = 0;
        // Diagnostics for tests and logs; never sent on the wire.
        uint32_t status = 0;
        uint16_t message_type = 0;
        // True for the response to a CommitProvision that just activated a new configuration,
        // or a CommitObjectTransfer that just activated a new object (not an idempotent repeat
        // of either). The transport must queue this record, and may restart the device only
        // after it has (docs/17 transaction step 6; § Object transfer, sequence step 6). The
        // name predates the object transfer; it means "restart once this is queued".
        bool configuration_activated = false;
        // Diagnostics: the activation above was an object's, not a configuration's.
        bool object_activated = false;
    };

    explicit Dispatcher(const DispatcherConfig& config);

    // The single entry point. Takes the receiver's outcome so the one case the specification
    // singles out — a valid Hello request under an unsupported major — is handled where the
    // record was rejected rather than by a caller that has to remember to.
    Reply handle(const ReceiveOutcome& outcome, const PeerContext& peer);

    // A new USB connection. Clears the negotiation gate, the idempotency cache and any
    // telemetry subscription. Staging is NOT cleared: provisioning transaction IDs are what
    // provide persistence across reconnects.
    void connection_reset();

    bool hello_completed() const {
        return hello_completed_;
    }

    bool telemetry_subscribed() const {
        return telemetry_subscribed_;
    }

    uint32_t granted_hz() const {
        return granted_hz_;
    }

    bool staging_active() const {
        return staging_active_;
    }

    uint32_t staged_next_offset() const {
        return staged_next_offset_;
    }

    // The object transfer's staging, separate from provisioning's.
    bool object_staging_active() const {
        return object_staging_active_;
    }

    uint32_t object_staged_next_offset() const {
        return object_next_offset_;
    }

    const TransactionId& object_staged_transaction_id() const {
        return object_transaction_id_;
    }

    const DeviceState& device() const {
        return device_;
    }

    TelemetryPublisher& telemetry() {
        return telemetry_;
    }

    // Builds an event record for the next pending telemetry event. Returns 0 when nothing is
    // pending or no subscription is active.
    std::size_t build_telemetry_event_record(uint8_t* out, std::size_t capacity);

private:
    Reply make_reply(uint16_t message_type, uint32_t request_id, const uint8_t* payload,
                     std::size_t payload_length);
    Reply make_status_reply(uint16_t message_type, uint32_t request_id, StatusCode status,
                            uint32_t detail_code);
    // A status reply that also names the rule that refused, for the operator to read.
    Reply make_refusal_reply(uint16_t message_type, uint32_t request_id, StatusCode status,
                             uint32_t detail_code, const char* reason);
    Reply version_mismatch_reply(uint32_t request_id);

    Reply handle_hello(const ValidationResult& validation);
    Reply handle_get_status(const ValidationResult& validation);
    Reply handle_begin_provision(const ValidationResult& validation);
    Reply handle_write_chunk(const ValidationResult& validation);
    Reply handle_provision_status(const ValidationResult& validation);
    Reply handle_commit_provision(const ValidationResult& validation);
    Reply handle_abort_provision(const ValidationResult& validation);
    Reply handle_subscribe(const ValidationResult& validation);
    Reply handle_unsubscribe(const ValidationResult& validation);
    Reply handle_execute_command(const ValidationResult& validation);

    // The object transfer and IdentifyGauge (D-094). Called only when the family is served.
    Reply handle_begin_object(const ValidationResult& validation);
    Reply handle_write_object_chunk(const ValidationResult& validation);
    Reply handle_object_transfer_status(const ValidationResult& validation);
    Reply handle_commit_object(const ValidationResult& validation);
    Reply handle_abort_object(const ValidationResult& validation);
    Reply handle_object_status(const ValidationResult& validation);
    Reply handle_identify(const ValidationResult& validation);

    // At construction: a transaction the object staging slot kept across a reboot is pending
    // again, as a provisioning one is.
    void recover_object_transaction();
    // Whether this build serves the type: an object-transfer type with an ObjectService,
    // IdentifyGauge with an identify target.
    bool serves_object_family(uint16_t message_type) const;
    // The one type this build's activator keeps, for a commit answered with nothing staged.
    uint32_t accepted_object_type() const;
    // What hashing the staged bytes against the manifest's SHA-256 found. A staging read that
    // failed examined nothing, so it is not a mismatch: the commit keeps staging (D-085) and
    // answers INTERNAL_ERROR / NONE, STAGING_READ_FAILED (D-090).
    enum class StagedDigest { MATCH, MISMATCH, READ_FAILED };
    StagedDigest check_staged_object_digest(const Sha256& expected, std::size_t length);
    // Ends the staged object transaction, whether it committed, was aborted or was refused.
    void drop_object_staging();

    // An ExecuteCommandResponse whose preamble and CommandResult say the same thing, with the
    // StatusReport for GetStatus. A refusal reports state revision 0.
    Reply command_reply(uint32_t request_id, StatusCode status, uint32_t detail_code,
                        uint32_t state_revision, const char* reason, std::size_t reason_length,
                        const StatusReport* report);
    // What GetStatus reports, over 0x0002 and inside ExecuteCommand alike.
    void fill_status_report(StatusReport& report) const;
    uint32_t provisioning_state() const;

    bool commands_available() const {
        return command_target_ != nullptr && command_executor_ != nullptr;
    }

    bool cache_lookup(uint32_t request_id, uint16_t message_type, uint64_t fingerprint,
                      bool& conflict_out, Reply& reply_out);
    void cache_store(uint32_t request_id, uint16_t message_type, uint64_t fingerprint,
                     const uint8_t* record, std::size_t record_length);

    StagedDigest check_staged_digest(const Sha256& expected, std::size_t length);
    // Ends the staged transaction, whether it committed, was aborted or was refused.
    void drop_staging();

    struct CacheEntry {
        bool used = false;
        uint32_t request_id = 0;
        uint16_t message_type = 0;
        uint64_t fingerprint = 0;
        uint8_t record[MAX_CACHED_RESPONSE_BYTES] = {};
        std::size_t record_length = 0;
    };

    TransportOrigin origin_;
    DeviceState device_;
    StagingStore* staging_ = nullptr;
    Digest* digest_ = nullptr;
    ConfigurationActivator* activator_ = nullptr;
    const StatusSource* status_source_ = nullptr;
    boot_identity::CommandTarget* command_target_ = nullptr;
    CommandExecutor* command_executor_ = nullptr;

    bool hello_completed_ = false;
    bool telemetry_subscribed_ = false;
    uint32_t granted_hz_ = 0;

    bool staging_active_ = false;
    TransactionId staged_transaction_id_;
    BundleManifest staged_manifest_;
    uint32_t staged_next_offset_ = 0;
    uint32_t last_chunk_offset_ = 0;
    uint32_t last_chunk_length_ = 0;
    // The last drop_staging() could not erase the slot.
    bool staging_fault_ = false;

    ObjectService objects_;
    uint32_t max_object_chunk_bytes_ = static_cast<uint32_t>(MAX_OBJECT_CHUNK_BYTES);
    bool object_staging_active_ = false;
    TransactionId object_transaction_id_;
    ObjectManifest object_manifest_;
    uint32_t object_next_offset_ = 0;
    uint32_t object_last_chunk_offset_ = 0;
    uint32_t object_last_chunk_length_ = 0;
    // The last drop_object_staging() could not erase the slot.
    bool object_staging_fault_ = false;

    TelemetryPublisher telemetry_;
    uint32_t telemetry_sequence_ = 0;
    // Where connection_reset() puts the event the previous connection never collected. A
    // member rather than a local: an event is several hundred bytes of task stack.
    TelemetryEvent discarded_event_;

    CacheEntry cache_[REQUEST_CACHE_ENTRIES];
    std::size_t cache_next_ = 0;

    uint8_t reply_record_[MAX_WIRE_RECORD_SIZE] = {};
};

}  // namespace usb_protocol
}  // namespace obduck
