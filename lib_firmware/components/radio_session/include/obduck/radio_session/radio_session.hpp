#pragma once

// The radio session: the layer between `link` and everything that reads a payload.
//
// docs/12-system-overview.md section 3 draws it as `secure (AEAD)` under `transport`. It is
// the frozen rules of docs/14-wire-format.md assembled into one send path and one receive
// path, and it is written against `link::Link` only, so it runs on the host over
// link_loopback exactly as it runs on a board over ESP-NOW (invariant 9).
//
// TRANSMIT. RT bodies and both beacons are protected under the project broadcast key; a ctl
// frame is protected under the pairwise key for the direction own -> peer (D-044). Every
// protected frame takes its (epoch, counter) from the one NonceSequencer the device owns, so
// the counter is a single sequence across RT, CTL and beacon (D-045, D-046).
//
// RECEIVE, in this order, each step counted when it refuses:
//
//   1. bounds, then the version gate on bytes 0-2, then the rest of the NetHeader;
//   2. the key, chosen by plane and source: the broadcast key for RT and beacon, which are
//      always addressed to 0x00; the pairwise key of the sending peer for ctl, which is
//      addressed to this device;
//   3. authentication - nothing after the header is trusted, or even parsed, before the tag
//      verifies;
//   4. replay, which records the frame only once it has authenticated, so a forged frame
//      cannot move a window;
//   5. the body: RtReader for RT, the fixed beacon bodies for plane 0x03, and the opaque
//      authenticated bytes for ctl.
//
// TWO REPLAY TABLES, NOT ONE. A sender's counter is one sequence across planes, but the keys
// are not one domain. Every enrolled device holds the broadcast key, so any of them can
// forge an RT frame carrying the Hub's source address and a very high epoch. If that frame
// moved the same window ctl uses, an insider could deafen the pairwise channel, which
// docs/14 relies on being held "only by the two endpoints". So frames authenticated under the
// broadcast key are tracked in one table and frames authenticated under a pair key in
// another; a ctl window sees gaps where RT frames went by, which the window tolerates.
//
// WHAT IS NOT HERE. The ctl transport - fragment header, flags, ACK/NACK, retry and deadline
// - is the ctl_transport component, to docs/14-wire-format.md (D-074, D-077 to D-079). This
// layer protects and authenticates one ctl frame and hands its plaintext up; the transport sits
// above `Receiver::on_ctl()` and `send_ctl_frame()`. Permissions are not here either:
// authenticating a peer is not authorising it (invariant 6).
//
// ALLOCATION. Every pairwise key is derived in add_peer(), which is configuration, because
// mbedTLS's HKDF allocates. After that, sending and receiving touch only this object's fixed
// buffers and the caller's stack: no allocation in steady state.
//
// THREADS. One task sends and one task receives. send_* share one transmit buffer and the
// sequencer, and receive() shares one plaintext buffer, so neither side is reentrant. The two
// sides touch disjoint state apart from the counters, which are plain words read for
// statistics.

#include "obduck/beacon/beacon.hpp"
#include "obduck/crypto/crypto.hpp"
#include "obduck/link/lane_queues.hpp"
#include "obduck/link/link.hpp"
#include "obduck/pair_keys/pair_keys.hpp"
#include "obduck/wire/frame.hpp"
#include "obduck/wire/net_header.hpp"
#include "obduck/wire/nonce.hpp"
#include "obduck/wire/replay.hpp"
#include "obduck/wire/rt.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace radio_session {

// Nine: a project has up to eight Gauges (PROJECT.md: 2-8 around the dash), and in V1 the Hub
// pairs with the Bridge and each Gauge, and the Bridge with the Hub and each Gauge (D-032,
// V1-B1). The table is fixed so the receive path never allocates or evicts.
constexpr std::size_t MAX_CTL_PEERS = 9;

// D-080: the lanes a radio link files received frames into before this session sees them. RT
// and beacons are latest wins, because a newer frame makes an older one worthless; ctl is
// first in, first out, and no other lane takes its room.
constexpr int LANE_RT = 0;
constexpr int LANE_CTL = 1;
constexpr int LANE_BEACON = 2;
constexpr std::size_t RECEIVE_LANE_COUNT = 3;
extern const link::LaneSpec RECEIVE_LANES[RECEIVE_LANE_COUNT];

// A link::Classifier: the lane for a frame, from byte 0, the magic, and byte 5, the plane, of
// the cleartext NetHeader, and nothing else. -1 for a frame too short to carry them, with
// another magic, or of an unknown plane. It authenticates nothing; receive() does that.
int lane_for(const uint8_t* payload, std::size_t length);

// Why a received frame went no further. Every frame the link hands in either reaches an
// upcall, is ignored as an unknown beacon kind, or is counted against exactly one of these.
enum class RejectReason : uint8_t {
    // Longer than any link in this system carries, so it cannot be one of ours.
    OVERSIZED = 0,
    // Too short to be a frame, or an authenticated body that does not decode.
    MALFORMED = 1,
    // magic is not 0xA7. Not ours: dropped without a report.
    NOT_OURS = 2,
    // magic right, major differs. Nothing after byte 2 was read.
    INCOMPATIBLE_MAJOR = 3,
    // A plane this build has no key for.
    UNKNOWN_PLANE = 4,
    // ctl addressed to another device, or RT/beacon addressed to anything but broadcast.
    NOT_ADDRESSED = 5,
    // ctl from a logical address that holds no pair key with this device.
    UNKNOWN_SENDER = 6,
    // The tag did not verify: a wrong key, a tampered header or body, or noise.
    BAD_TAG = 7,
    // Authenticated as another project's: a ProjectBeacon naming another project ID, or,
    // only when a diagnostic key is installed, a frame that opens under that key.
    FOREIGN_PROJECT = 8,
    // Authenticated, but older than the epoch already seen from this sender.
    STALE_EPOCH = 9,
    // Authenticated, but already seen or below the 64-frame window.
    REPLAY = 10
};

constexpr std::size_t REJECT_REASON_COUNT = 11;

const char* reject_reason_name(RejectReason reason);

enum class SendStatus : uint8_t {
    OK = 0,
    // configure() has not run.
    NOT_CONFIGURED = 1,
    // The body could not be encoded, or does not fit a frame.
    ENCODE_FAILED = 2,
    // The sequencer issued no nonce: not started, halted, or exhausted. Nothing was sent.
    SEQUENCER_REFUSED = 3,
    PROTECT_FAILED = 4,
    // The link refused the frame; `last_link_status()` says why. The nonce was spent.
    LINK_REFUSED = 5,
    // ctl to a logical address with no pair key.
    UNKNOWN_PEER = 6,
    INVALID_ARGUMENT = 7
};

const char* send_status_name(SendStatus status);

enum class PeerStatus : uint8_t {
    OK = 0,
    NOT_CONFIGURED = 1,
    // Broadcast, invalid, or this device's own logical address.
    INVALID_ADDRESS = 2,
    // A peer with this logical address already exists.
    DUPLICATE = 3,
    TABLE_FULL = 4,
    // pair_keys refused the derivation: equal device IDs, most likely.
    DERIVATION_FAILED = 5
};

const char* peer_status_name(PeerStatus status);

// Identity and the group key. Fixed at configure() time.
struct SessionConfig {
    // This device's logical address (docs/11-addressing-and-roles.md): the header `src` on
    // transmit and the `dst` a ctl frame must carry to be for this device.
    uint8_t own_address = 0;
    // The project's 16-byte identity: a ProjectBeacon naming another is refused, and the
    // pair-root KDF binds it.
    beacon::ProjectId project_id = {};
    // This device's stable 16-byte ID, which the pair-root KDF binds.
    pair_keys::DeviceId own_device_id = {};
    // The project broadcast key, for RT and beacons.
    crypto::AeadKey broadcast_key = {};
};

// One pairwise peer: its addresses and the keys derived from the edge's pair root.
struct Peer {
    bool in_use = false;
    uint8_t logical_address = 0;
    link::Address mac = {};
    pair_keys::DeviceId device_id = {};
    // ctl(own, peer) and ctl(peer, own). Directional, so a reflected frame does not open.
    crypto::AeadKey tx_key = {};
    crypto::AeadKey rx_key = {};
    // The native ESP-NOW LMK for this edge. The session never uses it: it is here for the
    // device glue to install in the link, which is the only layer that knows ESP-NOW exists.
    pair_keys::EspnowLmk lmk = {};
};

// What a receiver is told about a frame that authenticated.
struct RxMeta {
    // The link-level sender, from receive metadata. This is where a candidate Hub MAC comes
    // from; no body field is ever trusted for it (D-046).
    link::Address source_mac = {};
    wire::NetHeader header;
    std::size_t frame_bytes = 0;
    // Cycles spent authenticating and decrypting, and decoding the body, when a cycle clock
    // is installed; zero otherwise.
    uint32_t open_cycles = 0;
    uint32_t decode_cycles = 0;
};

// What the session reports about a frame it refused.
struct RejectInfo {
    RejectReason reason = RejectReason::MALFORMED;
    link::Address source_mac = {};
    // True once bytes 0-11 were parsed; `header` is meaningful only then.
    bool header_parsed = false;
    wire::NetHeader header;
    std::size_t frame_bytes = 0;
};

// The layer above. Every method has an empty default so a receiver implements only what it
// consumes. References handed in are valid only for the duration of the call: the RT reader
// and ctl bytes point into the session's single plaintext buffer.
class Receiver {
public:
    Receiver() = default;
    virtual ~Receiver() = default;

    Receiver(const Receiver& other) = delete;
    Receiver& operator=(const Receiver& other) = delete;

    virtual void on_rt(const RxMeta& meta, const wire::RtReader& body);
    virtual void on_project_beacon(const RxMeta& meta, const beacon::ProjectBeacon& body);
    virtual void on_status_beacon(const RxMeta& meta, const beacon::StatusBeacon& body);
    // One authenticated ctl frame from a known peer. The bytes are the plaintext after the
    // NetHeader; their structure is the ctl transport's business.
    virtual void on_ctl(const RxMeta& meta, const Peer& peer, const uint8_t* body,
                        std::size_t length);
    virtual void on_reject(const RejectInfo& info);
};

struct Counters {
    // Every frame the link handed in.
    uint32_t link_frames = 0;
    uint32_t accepted_rt = 0;
    uint32_t accepted_project_beacons = 0;
    uint32_t accepted_status_beacons = 0;
    uint32_t accepted_ctl = 0;
    // Authenticated beacons of a kind this build does not know. docs/14: ignored after
    // successful authentication, which is not a refusal.
    uint32_t ignored_beacon_kinds = 0;
    uint32_t rejected[REJECT_REASON_COUNT] = {};

    uint32_t sent_rt = 0;
    uint32_t sent_beacons = 0;
    uint32_t sent_ctl = 0;
    // A send that spent a nonce and still did not reach the link.
    uint32_t send_failures = 0;

    uint32_t rejected_total() const;
    uint32_t rejected_for(RejectReason reason) const {
        return rejected[static_cast<std::size_t>(reason)];
    }
};

// Reads a free-running cycle counter. Injected so the timing hooks stay host-testable; on
// the device it is the CPU cycle counter.
using CycleClock = uint32_t (*)();

// What the last successful send cost, in cycles, when a clock is installed.
struct TxTiming {
    uint32_t encode_cycles = 0;
    uint32_t protect_cycles = 0;
    uint32_t link_cycles = 0;
};

class RadioSession {
public:
    // The sequencer is the device's one sequencer, shared with nothing else that transmits.
    // The caller runs its begin_boot() before the first send; until then every send is
    // refused with SEQUENCER_REFUSED, which is D-045's "persisted before the first protected
    // transmission" seen from this side.
    RadioSession(link::Link& link, wire::NonceSequencer& sequencer);
    ~RadioSession();

    RadioSession(const RadioSession& other) = delete;
    RadioSession& operator=(const RadioSession& other) = delete;

    // Stores identity and the broadcast key and installs the link receive handler. Clears
    // the peer table, the replay state and the counters.
    bool configure(const SessionConfig& config);

    bool is_configured() const {
        return configured_;
    }

    const SessionConfig& config() const {
        return config_;
    }

    void set_receiver(Receiver* receiver) {
        receiver_ = receiver;
    }

    void set_cycle_clock(CycleClock clock) {
        clock_ = clock;
    }

    // Derives the edge's directional ctl keys and LMK from its pair root (D-044) and adds
    // the peer. Configuration, not steady state: the derivation allocates inside mbedTLS.
    // derive_peer() then install_peer().
    PeerStatus add_peer(uint8_t logical_address, const link::Address& mac,
                        const pair_keys::DeviceId& peer_device_id,
                        const pair_keys::PairRoot& pair_root);

    // Derives a peer into `peer_out` and installs nothing, refusing whatever add_peer() would.
    // A caller that must also install the native ESP-NOW peer does that next and commits here
    // last, so a failure below leaves both tables as they were. The caller wipes `peer_out`.
    PeerStatus derive_peer(uint8_t logical_address, const link::Address& mac,
                           const pair_keys::DeviceId& peer_device_id,
                           const pair_keys::PairRoot& pair_root, Peer& peer_out) const;

    // Installs a peer derive_peer() made. Its replay history starts empty.
    PeerStatus install_peer(const Peer& peer);

    // Forgets a peer, wipes its keys and its replay history. False when there is none.
    bool remove_peer(uint8_t logical_address);

    // The peer with this logical address, or nullptr.
    const Peer* find_peer(uint8_t logical_address) const;

    // TEST EQUIPMENT ONLY. A key a receiver should recognise as another project's, so a
    // bench can tell a foreign-project frame from a corrupted one. The frame is refused
    // either way; this only changes which counter it lands in, at the cost of a second
    // decryption per failed frame. Product firmware never knows another project's key.
    void set_diagnostic_foreign_key(const crypto::AeadKey& key);
    void clear_diagnostic_foreign_key();

    // Encodes and sends one RT frame to broadcast.
    SendStatus send_rt(const wire::RtBodyHeader& header, const wire::RtGroup* groups,
                       std::size_t group_count);

    // Sends an RT body the caller already encoded. For a corpus vector, or a body with
    // trailing bytes a later minor might add (D-053).
    SendStatus send_rt_body(const uint8_t* body, std::size_t length);

    SendStatus send_project_beacon(const beacon::ProjectBeacon& body);
    SendStatus send_status_beacon(const beacon::StatusBeacon& body);

    // One protected ctl frame to a peer, under ctl(own, peer). The body is opaque here.
    SendStatus send_ctl_frame(uint8_t peer_address, const uint8_t* body, std::size_t length);

    // The link's frames sent and not yet reported done, every plane together, and forgetting
    // one whose report never came (link::Link, D-109). The ctl transport sends its next frame
    // only when none is in flight.
    uint32_t link_frames_in_flight() const {
        return link_.frames_in_flight();
    }

    void forget_link_frame_in_flight() {
        link_.forget_frame_in_flight();
    }

    // The receive path. The link handler calls it; a test may call it directly.
    void receive(const link::Frame& frame);

    const Counters& counters() const {
        return counters_;
    }

    void reset_counters();

    // Forgets every sender's replay state, as a receiver's reboot does.
    void reset_replay();

    link::Status last_link_status() const {
        return last_link_status_;
    }

    wire::SequencerStatus last_sequencer_status() const {
        return last_sequencer_status_;
    }

    const TxTiming& last_tx_timing() const {
        return last_tx_timing_;
    }

    // The frame most recently handed to the link, for a bench that measures its size.
    std::size_t last_frame_bytes() const {
        return last_frame_bytes_;
    }

private:
    static void on_link_frame(void* context, const link::Frame& frame);

    SendStatus send_protected(uint8_t plane, uint8_t dst, const link::Address& link_destination,
                              const crypto::AeadKey& key, std::size_t body_length,
                              uint32_t encode_cycles);
    void reject(RejectReason reason, const link::Frame& frame, bool header_parsed,
                const wire::NetHeader& header);
    uint32_t now_cycles() const;

    link::Link& link_;
    wire::NonceSequencer& sequencer_;
    Receiver* receiver_ = nullptr;
    CycleClock clock_ = nullptr;

    bool configured_ = false;
    SessionConfig config_;
    Peer peers_[MAX_CTL_PEERS];

    bool has_foreign_key_ = false;
    crypto::AeadKey foreign_key_ = {};

    wire::ReplayTable group_replay_;
    wire::ReplayTable pairwise_replay_;

    Counters counters_;
    link::Status last_link_status_ = link::Status::OK;
    wire::SequencerStatus last_sequencer_status_ = wire::SequencerStatus::OK;
    TxTiming last_tx_timing_;
    std::size_t last_frame_bytes_ = 0;

    // Transmit: the body is built in place after the header room, then sealed into the
    // frame buffer. Receive: one plaintext buffer, which every upcall points into.
    uint8_t tx_body_[wire::MAX_PLAINTEXT_BYTES] = {};
    uint8_t tx_frame_[wire::MAX_FRAME_BYTES] = {};
    uint8_t rx_plaintext_[wire::MAX_PLAINTEXT_BYTES] = {};
};

}  // namespace radio_session
}  // namespace obduck
