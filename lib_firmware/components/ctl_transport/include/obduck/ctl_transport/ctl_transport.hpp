#pragma once

// The ctl transport: streams of fragments over radio_session's one protected ctl frame.
//
// Normative: docs/14-wire-format.md section "CTL plane" (D-074, D-077 to D-079). A stream either
// completes and verifies, or fails explicitly with a close code. Nothing here retries forever
// or fails silently.
//
// WHAT A STREAM IS. The initiator opens it with a request; the responder answers with the
// final message, its response. The request ends with plain DATA, and the response ends with
// DATA|CLOSE. The response acknowledges the request, and the initiator's bare CLOSE COMPLETE
// acknowledges every response (D-079), so a single-fragment exchange is three frames. Longer
// messages travel as 211-byte fragments, up to 4 in flight; the receiver acknowledges DATA
// frames and NACKs a gap. A stream closed with a bare CLOSE sends it again when the peer
// repeats a data frame, so a lost answer is recovered and nothing runs twice.
//
// WHAT IS NOT HERE. The meaning of a message: CtlEnvelope, the critical rule, permissions and
// rate limits are ctl_dispatch's, which answers through Responder. A one-way message, an
// object, needs V1's staging sink, so this build closes one UNSUPPORTED. ESP-NOW is not here
// either: the transport knows radio_session and nothing below it (invariant 9).
//
// TIME AND CHANCE ARE INJECTED. Every call takes `now_us` from the caller's monotonic clock,
// and stream IDs come from an injected random source. A host test therefore drives every
// timer and every ID, and a failure replays exactly.
//
// RT FIRST (invariant 4). Only poll() sends. Everything else changes state and queues work, so
// the task that owns the radio decides the order once: received frames, then RT, then poll().
// Frames leave through a bucket of 4 (D-109). While the device sends RT, each RT frame,
// reported by on_rt_sent(), adds one, so ctl is held to RT's own frame rate after a burst of 4;
// while it sends none, the bucket refills to 4 every 1/60 s (D-077 rule 10). And one frame
// is in flight on the link at a time: the next ctl frame goes only once the link reports the
// last frame of any plane done (D-109). RT is never held for the link, so a due RT frame waits
// behind one ctl frame at most, and ctl never queues behind RT.
//
// ALLOCATION. None. Stream state lives in slots the caller provides, so the Hub can afford
// more than a Gauge; the peer table and the queue of bare CLOSEs are fixed.
//
// THREADS. One task owns the transport and calls every method. radio_session hands frames
// up in its receive task; the device glue copies them into a queue that task drains.

#include "obduck/ctl_transport/fragment.hpp"
#include "obduck/radio_session/radio_session.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace obduck {
namespace ctl_transport {

// The largest message this build sends or receives: five fragments. A CtlEnvelope carrying a
// 1024-byte echo is 1045 bytes. 1051 is the most a five-fragment final message holds: four
// full fragments and 207 bytes after the close record.
constexpr std::size_t MAX_MESSAGE_FRAGMENTS = 5;
constexpr std::size_t MAX_MESSAGE_BYTES =
    (MAX_MESSAGE_FRAGMENTS - 1) * FRAGMENT_PAYLOAD_BYTES + CLOSING_PAYLOAD_BYTES;

// A received message lands at 211 x k, so its buffer holds five whole fragments.
constexpr std::size_t RECEIVE_BUFFER_BYTES = MAX_MESSAGE_FRAGMENTS * FRAGMENT_PAYLOAD_BYTES;

// docs/14 section "Bounds".
constexpr uint32_t STREAMS_PER_PEER_PER_DIRECTION = 2;
constexpr uint32_t WINDOW_FRAGMENTS = 4;
constexpr uint32_t MAX_RETRANSMISSIONS = 4;
constexpr uint64_t RETRANSMIT_FIRST_US = 60000;
constexpr uint64_t RETRANSMIT_CAP_US = 240000;
constexpr uint64_t SINGLE_FRAGMENT_DEADLINE_US = 500000;
constexpr uint64_t MULTI_FRAGMENT_BASE_US = 2000000;
constexpr uint64_t PER_FRAGMENT_US = 100000;
constexpr uint64_t MAX_STREAM_US = 60000000;

// D-109 and D-077 rule 10: a bucket of 4. While RT runs, one frame more per RT frame sent;
// while none is sent, back to 4 every 1/60 s. RT counts as running while its last frame left
// less than RT_RUNNING_US ago: fifteen 60 Hz periods, so a late or slow RT frame does not
// open the full rate between two others, and a stopped RT gives it back within a quarter
// second.
constexpr uint32_t BUDGET_FRAMES = 4;
constexpr uint64_t BUDGET_REFILL_US = 16667;
constexpr uint64_t RT_RUNNING_US = 250000;

// D-109: how long the link may report a frame in flight, at every look, before the transport
// stops waiting for its report, forgets it and counts a send failure. Longer than ESP-NOW's MAC
// retries of one frame and shorter than the first retransmission, so a lost report costs the
// stream nothing its own timers would not.
constexpr uint64_t SEND_REPORT_WAIT_US = 50000;

// D-077 rule 6.
constexpr std::size_t CLOSED_MEMORY_PER_PEER = 8;
constexpr uint64_t CLOSED_MEMORY_US = 2000000;

// D-109: how fast a peer may open streams. request() opens a stream with a peer only while the
// streams with it closed in the last CLOSED_MEMORY_US and those open number fewer than
// CLOSED_MEMORY_PER_PEER: 8 streams in any 2 s, 4 a second sustained. A responder refuses an
// OPEN, with a bare CLOSE RATE_LIMITED, only when it counts 8 closed in the last
// OPEN_BOUND_RESPONDER_US and open: it closes the same streams a little after their initiator
// does, and the half second keeps a peer that holds the bound from being refused. So every
// closed stream is remembered for at least 1.5 s, more than twice as long as any frame of it
// can still arrive: a fragment's last resend is 660 ms after its first send.
constexpr uint64_t OPEN_BOUND_RESPONDER_US = 1500000;

// A peer's 16-byte boot nonce (docs/14 § "epoch and boot_nonce are independent"):
// boot_identity's BootNonce, which this component does not depend on.
using PeerBootNonce = std::array<uint8_t, 16>;

// Bare CLOSEs waiting for budget. One that cannot be queued is dropped and counted: the peer
// then times out, which is explicit, and a repeated final fragment draws the CLOSE again.
constexpr std::size_t PENDING_CLOSE_CAPACITY = 8;

// What happened to a stream this side initiated.
struct Completion {
    uint8_t peer_address = 0;
    uint16_t stream_id = 0;
    // A CloseCode, or a code from a later minor this build does not know.
    uint16_t code = 0;
    // On COMPLETE: the response. Valid only for the duration of the handler.
    const uint8_t* response = nullptr;
    std::size_t response_length = 0;
    uint32_t retransmissions = 0;
    uint64_t opened_at_us = 0;
    uint64_t closed_at_us = 0;
};

// A raw function pointer and a context, not std::function, which may allocate.
using CompletionHandler = void (*)(void* context, const Completion& completion);

// Returns a uniformly random 32-bit value. On a device, esp_random().
using RandomSource = uint32_t (*)(void* context);

// A complete request, as the responder sees it. Valid only for the duration of the call.
struct Request {
    // The peer the frames authenticated as: its keys, so its identity, are proven. Its
    // permissions are not (invariant 6); deciding them is the responder's job.
    const radio_session::Peer* peer = nullptr;
    uint16_t stream_id = 0;
    // The CRITICAL flag on the stream's OPEN.
    bool critical = false;
    const uint8_t* message = nullptr;
    std::size_t length = 0;
    uint64_t now_us = 0;
};

// How a responder answers. Exactly one of respond() and refuse(); neither is INTERNAL_ERROR.
class Reply {
public:
    Reply(uint8_t* buffer, std::size_t capacity) : buffer_(buffer), capacity_(capacity) {
    }

    // Where the response is written, up to capacity() bytes.
    uint8_t* buffer() {
        return buffer_;
    }

    std::size_t capacity() const {
        return capacity_;
    }

    // The response is the first `length` bytes of buffer().
    void respond(std::size_t length);

    // No response: the stream closes with `code`, a transport outcome such as UNSUPPORTED or
    // RATE_LIMITED. An application refusal is a response, not this.
    void refuse(CloseCode code);

    bool answered() const {
        return answered_;
    }

    bool refused() const {
        return refused_;
    }

    std::size_t length() const {
        return length_;
    }

    CloseCode code() const {
        return code_;
    }

private:
    uint8_t* buffer_ = nullptr;
    std::size_t capacity_ = 0;
    bool answered_ = false;
    bool refused_ = false;
    std::size_t length_ = 0;
    CloseCode code_ = CloseCode::COMPLETE;
};

class Responder {
public:
    Responder() = default;
    virtual ~Responder() = default;

    Responder(const Responder& other) = delete;
    Responder& operator=(const Responder& other) = delete;

    virtual void on_request(const Request& request, Reply& reply) = 0;
};

enum class OpenStatus : uint8_t {
    OK = 0,
    // No free slot, or this peer already has its two streams open in this direction.
    BUSY = 1,
    TOO_LARGE = 2,
    // No pair key with that logical address.
    UNKNOWN_PEER = 3,
    INVALID_ARGUMENT = 4,
    // This peer's closed-stream memory could not cover another stream yet (D-109): ask again
    // once an earlier stream with it is 2 s closed.
    RATE_LIMITED = 5
};

const char* open_status_name(OpenStatus status);

enum class StreamRole : uint8_t { INITIATOR = 0, RESPONDER = 1 };

enum class StreamPhase : uint8_t {
    FREE = 0,
    // Initiator: sending the request; no response yet.
    REQUESTING = 1,
    // Initiator: a multi-fragment response is arriving.
    RECEIVING_RESPONSE = 2,
    // Responder: a multi-fragment request is arriving.
    COLLECTING = 3,
    // Responder: sending the response until the initiator's bare CLOSE acknowledges it.
    RESPONDING = 4
};

// One outgoing fragment's retransmission state.
struct OutgoingFragment {
    uint8_t sends = 0;
    bool acknowledged = false;
    // Send at the next chance the window and the budget allow.
    bool due = false;
    uint64_t retransmit_at_us = 0;
};

// One stream's state. The caller provides the storage and the transport owns the contents.
// About 2.2 KB each: one outgoing and one incoming message buffer.
struct StreamSlot {
    StreamPhase phase = StreamPhase::FREE;
    StreamRole role = StreamRole::INITIATOR;
    uint8_t peer_address = 0;
    uint16_t stream_id = 0;
    bool critical = false;
    uint64_t opened_at_us = 0;
    uint64_t deadline_us = 0;

    // The message this side sends.
    uint8_t outgoing[MAX_MESSAGE_BYTES] = {};
    std::size_t outgoing_length = 0;
    uint32_t outgoing_total = 0;
    // True for a response, which ends DATA|CLOSE; false for a request, which ends DATA.
    bool outgoing_final = false;
    // A response that ends with an empty DATA|CLOSE after a short DATA (D-078).
    bool outgoing_empty_close = false;
    OutgoingFragment fragments[MAX_MESSAGE_FRAGMENTS];
    uint32_t attempts = 0;
    uint32_t attempt_limit = 0;
    // An initiator sends only its OPEN until that is acknowledged (D-077 rule 6).
    bool window_open = false;
    uint32_t retransmissions = 0;

    // The message this side receives, each fragment at 211 x k.
    uint8_t incoming[RECEIVE_BUFFER_BYTES] = {};
    uint32_t incoming_total = 0;
    uint32_t incoming_have = 0;
    std::size_t incoming_last_length = 0;
    bool incoming_last_closes = false;
    CloseRecord incoming_close;
    // The data length of a short fragment at frag_total - 2, or 0 (D-078).
    std::size_t incoming_short_length = 0;

    bool ack_due = false;
    bool nack_due = false;

    CompletionHandler handler = nullptr;
    void* handler_context = nullptr;
};

struct TransportCounters {
    uint32_t frames_received = 0;
    uint32_t frames_malformed = 0;
    uint32_t frames_sent = 0;
    // A send radio_session refused; the frame stays due.
    uint32_t send_failures = 0;
    uint32_t streams_opened = 0;
    uint32_t streams_accepted = 0;
    // Every stream this side closed, by code; codes past the registry land in the last cell.
    uint32_t closed[CLOSE_CODE_COUNT + 1] = {};
    uint32_t retransmissions = 0;
    uint32_t acks_sent = 0;
    uint32_t nacks_sent = 0;
    uint32_t closes_sent = 0;
    uint32_t unknown_stream_frames = 0;
    // Frames for a remembered closed stream that drew nothing.
    uint32_t closed_stream_frames = 0;
    // Bare CLOSEs sent again for a closed stream whose peer repeated a data frame.
    uint32_t closes_redrawn = 0;
    uint32_t pending_close_drops = 0;
    // Opens refused because the peer's closed-stream memory could not cover them (D-109): this
    // side's own request()s, and the peer's OPENs, each closed RATE_LIMITED.
    uint32_t requests_rate_limited = 0;
    uint32_t opens_rate_limited = 0;
    // A frame was due and the budget was empty.
    uint32_t budget_waits = 0;
    // A frame was due and the link still had one in flight.
    uint32_t link_waits = 0;
    // The link's send report never came within SEND_REPORT_WAIT_US, so the frame was forgotten
    // and counted in send_failures too.
    uint32_t send_reports_lost = 0;
    uint32_t peer_restarts = 0;

    uint32_t closed_with(CloseCode code) const {
        return closed[static_cast<std::size_t>(code)];
    }
};

class CtlTransport {
public:
    // `slots` is the caller's storage for `slot_count` concurrent streams, both directions and
    // all peers together.
    CtlTransport(radio_session::RadioSession& session, StreamSlot* slots, std::size_t slot_count);

    CtlTransport(const CtlTransport& other) = delete;
    CtlTransport& operator=(const CtlTransport& other) = delete;

    void set_random(RandomSource source, void* context);

    void set_responder(Responder* responder) {
        responder_ = responder;
    }

    // Opens a stream to a peer and queues its request. The handler runs exactly once, when
    // the stream closes for any reason. Nothing is sent until poll().
    OpenStatus request(uint8_t peer_address, const uint8_t* message, std::size_t length,
                       bool critical, CompletionHandler handler, void* context, uint64_t now_us,
                       uint16_t* stream_id_out = nullptr);

    // Abandons a stream this side opened: the handler runs, and poll() tells the peer
    // CANCELLED.
    bool cancel(uint8_t peer_address, uint16_t stream_id, uint64_t now_us);

    // One authenticated ctl frame, from Receiver::on_ctl().
    void on_frame(const radio_session::RxMeta& meta, const radio_session::Peer& peer,
                  const uint8_t* body, std::size_t length, uint64_t now_us);

    // Timers, the budget refill, and the only place anything is sent.
    void poll(uint64_t now_us);

    // A peer's boot nonce, as an authenticated answer on this pairwise session reported it: a
    // StatusReport from the Hub; in V1 also the Bridge's GetStatus answer and a Gauge's
    // ManagementChallenge. The first one recorded for a peer is learned. Another one later
    // means the peer restarted (D-109): every open stream with it closes PEER_RESTARTED, without
    // sending anything, and its closed-stream memory is forgotten, because a new boot may reuse
    // any ID. The memory of `answered_stream_id`, the stream whose answer carried the nonce,
    // is kept: the new boot sent that answer. An all-zero nonce names no boot and is ignored.
    // True when it was a restart.
    //
    // The peer's epoch is not used for this. It also advances within one boot, and after this
    // side reboots a replayed old frame can carry an older one.
    bool on_peer_boot_nonce(uint8_t peer_address, const PeerBootNonce& nonce, uint64_t now_us,
                            uint16_t answered_stream_id);

    // The boot nonce last recorded for a peer. False when none is.
    bool peer_boot_nonce(uint8_t peer_address, PeerBootNonce& nonce_out) const;

    // The peer has left the roster, or is about to be replaced at its address: every open
    // stream with it closes CANCELLED, its handler run, without telling the peer, whose keys
    // go with it; its queued CLOSEs are dropped; and its state, closed-stream memory and boot
    // nonce included, is freed. radio_runner::remove_peer() calls this with the session's and
    // the link's removal. Should a caller forget, a full peer table also reclaims the entry of
    // a peer the session no longer holds.
    void forget_peer(uint8_t peer_address, uint64_t now_us);

    // Peers the transport holds state for: at most radio_session::MAX_CTL_PEERS.
    std::size_t peers_known() const;

    // RT just left: one frame more in the bucket, up to 4 (D-109). Sends nothing.
    void on_rt_sent(uint64_t now_us);

    std::size_t open_streams() const;

    const TransportCounters& counters() const {
        return counters_;
    }

    void reset_counters() {
        counters_ = TransportCounters();
    }

private:
    struct ClosedStream {
        uint16_t stream_id = 0;
        uint16_t code = 0;
        uint64_t closed_at_us = 0;
        // This side ended the stream with a bare CLOSE, which a repeated data frame draws
        // again (D-079 rule 2).
        bool close_sent = false;
    };

    struct PeerState {
        bool in_use = false;
        uint8_t address = 0;
        bool boot_known = false;
        PeerBootNonce boot_nonce = {};
        ClosedStream closed[CLOSED_MEMORY_PER_PEER];
    };

    struct PendingClose {
        bool in_use = false;
        uint8_t peer_address = 0;
        uint16_t stream_id = 0;
        uint16_t code = 0;
    };

    // The peer's state, made on first use. nullptr when the table is full.
    PeerState* peer_state(uint8_t address, uint64_t now_us);
    StreamSlot* find_stream(uint8_t peer_address, uint16_t stream_id);
    StreamSlot* free_slot();
    uint32_t streams_with(uint8_t peer_address, StreamRole role) const;
    // Fewer than CLOSED_MEMORY_PER_PEER streams with the peer closed in the last `window_us`,
    // with those open.
    bool room_to_open(uint8_t peer_address, uint64_t now_us, uint64_t window_us) const;
    ClosedStream* remembered(uint8_t peer_address, uint16_t stream_id, uint64_t now_us);
    void remember(uint8_t peer_address, uint16_t stream_id, uint16_t code, bool close_sent,
                  uint64_t now_us);
    bool pick_stream_id(uint8_t peer_address, uint64_t now_us, uint16_t& stream_id_out);
    uint16_t initiator_bit(uint8_t initiator, uint8_t other) const;

    void queue_close(uint8_t peer_address, uint16_t stream_id, uint16_t code);
    void prepare_outgoing(StreamSlot& slot, const uint8_t* message, std::size_t length,
                          bool final_message);
    std::size_t fragment_length(const StreamSlot& slot, uint32_t index) const;
    uint64_t response_deadline(const StreamSlot& slot, uint64_t start) const;

    void open_responder_stream(const radio_session::Peer& peer, const Fragment& fragment,
                               uint64_t now_us);
    void on_stream_frame(StreamSlot& slot, const radio_session::Peer& peer,
                         const Fragment& fragment, uint64_t now_us);
    // Stores one DATA fragment. Returns COMPLETE when it was new or repeated and fits, or the
    // close code that ends the stream.
    CloseCode store_fragment(StreamSlot& slot, const Fragment& fragment, bool& duplicate_out);
    bool incoming_complete(const StreamSlot& slot) const;
    // The received message's length, or false when D-078's short fragment has no empty close.
    bool incoming_length(const StreamSlot& slot, std::size_t& length_out) const;
    uint32_t lowest_missing(const StreamSlot& slot) const;
    uint32_t highest_received(const StreamSlot& slot) const;
    void on_ack(StreamSlot& slot, const AckRecord& ack, uint64_t now_us);
    void on_nack(StreamSlot& slot, const NackRecord& nack);
    void request_arrived(StreamSlot& slot, const radio_session::Peer& peer, uint64_t now_us);
    void response_arrived(StreamSlot& slot, uint64_t now_us);

    // Ends a stream with `code`: tells the peer with a bare CLOSE carrying `close_to_send`
    // unless it is negative, remembers the ID, frees the slot, and runs an initiator's handler.
    void finish(StreamSlot& slot, uint16_t code, int32_t close_to_send, uint64_t now_us,
                const uint8_t* response = nullptr, std::size_t response_length = 0);
    void peer_restarted(PeerState& state, uint16_t keep_stream_id, uint64_t now_us);
    const PeerState* find_peer_state(uint8_t address) const;

    void run_timers(uint64_t now_us);
    void service(uint64_t now_us);
    // True when the link has no frame in flight, after forgetting one whose report is overdue.
    bool link_free(uint64_t now_us);
    bool work_waiting() const;
    bool send_frame(uint8_t peer_address, std::size_t length);
    bool send_control(StreamSlot& slot);
    bool send_due_fragment(StreamSlot& slot, uint64_t now_us, bool& sent_out);

    radio_session::RadioSession& session_;
    StreamSlot* slots_ = nullptr;
    std::size_t slot_count_ = 0;
    Responder* responder_ = nullptr;
    RandomSource random_ = nullptr;
    void* random_context_ = nullptr;

    PeerState peers_[radio_session::MAX_CTL_PEERS];
    PendingClose pending_[PENDING_CLOSE_CAPACITY];

    uint32_t budget_ = BUDGET_FRAMES;
    bool refill_started_ = false;
    uint64_t last_refill_us_ = 0;
    bool rt_sent_ = false;
    uint64_t last_rt_us_ = 0;
    // Since when every look has found a frame in flight.
    bool link_busy_ = false;
    uint64_t link_busy_since_us_ = 0;
    std::size_t next_slot_ = 0;

    TransportCounters counters_;
    uint8_t frame_[MAX_FRAGMENT_BYTES] = {};
};

}  // namespace ctl_transport
}  // namespace obduck
