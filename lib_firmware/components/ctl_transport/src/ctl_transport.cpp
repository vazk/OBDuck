#include "obduck/ctl_transport/ctl_transport.hpp"

#include <cstring>

namespace obduck {
namespace ctl_transport {
namespace {

constexpr uint16_t INITIATOR_HIGH_BIT = 0x8000;
constexpr uint16_t STREAM_ID_LOW_MASK = 0x7FFF;
constexpr int STREAM_ID_TRIES = 32;

// 60 ms after the first transmission, doubling, capped at 240 ms: sends fall at 0, 60, 180,
// 420 and 660 ms (docs/14 section "Bounds").
uint64_t retransmit_interval(uint8_t sends) {
    uint64_t interval = RETRANSMIT_FIRST_US;
    for (uint8_t count = 1; count < sends && interval < RETRANSMIT_CAP_US; ++count) {
        interval = interval * 2;
    }
    return interval > RETRANSMIT_CAP_US ? RETRANSMIT_CAP_US : interval;
}

// 2 s + 100 ms per fragment from `start`, never past 60 s from `opened`.
uint64_t multi_fragment_deadline(uint64_t start, uint64_t opened, uint32_t total) {
    const uint64_t deadline = start + MULTI_FRAGMENT_BASE_US + PER_FRAGMENT_US * total;
    const uint64_t cap = opened + MAX_STREAM_US;
    return deadline < cap ? deadline : cap;
}

}  // namespace

// 500 ms for a single-fragment response, 2 s + 100 ms per fragment for a longer one, from
// `start` (D-077 rule 8, D-079 rules 1 and 5).
uint64_t CtlTransport::response_deadline(const StreamSlot& slot, uint64_t start) const {
    return slot.outgoing_total == 1
               ? start + SINGLE_FRAGMENT_DEADLINE_US
               : multi_fragment_deadline(start, slot.opened_at_us, slot.outgoing_total);
}

namespace {

std::size_t counter_index(uint16_t code) {
    return code < CLOSE_CODE_COUNT ? code : CLOSE_CODE_COUNT;
}

uint32_t all_fragments(uint32_t total) {
    return total >= 32 ? 0xFFFFFFFFu : ((1u << total) - 1u);
}

}  // namespace

void Reply::respond(std::size_t length) {
    if (answered_) {
        return;
    }
    answered_ = true;
    if (length > capacity_) {
        refused_ = true;
        code_ = CloseCode::INTERNAL_ERROR;
        return;
    }
    length_ = length;
}

void Reply::refuse(CloseCode code) {
    if (answered_) {
        return;
    }
    answered_ = true;
    refused_ = true;
    code_ = code;
}

const char* open_status_name(OpenStatus status) {
    switch (status) {
        case OpenStatus::OK:
            return "OK";
        case OpenStatus::BUSY:
            return "BUSY";
        case OpenStatus::TOO_LARGE:
            return "TOO_LARGE";
        case OpenStatus::UNKNOWN_PEER:
            return "UNKNOWN_PEER";
        case OpenStatus::INVALID_ARGUMENT:
            return "INVALID_ARGUMENT";
        case OpenStatus::RATE_LIMITED:
            return "RATE_LIMITED";
    }
    return "UNKNOWN";
}

CtlTransport::CtlTransport(radio_session::RadioSession& session, StreamSlot* slots,
                           std::size_t slot_count)
    : session_(session), slots_(slots), slot_count_(slots == nullptr ? 0 : slot_count) {
    for (std::size_t index = 0; index < slot_count_; ++index) {
        slots_[index].phase = StreamPhase::FREE;
    }
}

void CtlTransport::set_random(RandomSource source, void* context) {
    random_ = source;
    random_context_ = context;
}

std::size_t CtlTransport::open_streams() const {
    std::size_t count = 0;
    for (std::size_t index = 0; index < slot_count_; ++index) {
        if (slots_[index].phase != StreamPhase::FREE) {
            count = count + 1;
        }
    }
    return count;
}

// --- Peers, slots and stream IDs -------------------------------------------------------------

CtlTransport::PeerState* CtlTransport::peer_state(uint8_t address, uint64_t now_us) {
    PeerState* unused = nullptr;
    for (PeerState& state : peers_) {
        if (state.in_use && state.address == address) {
            return &state;
        }
        if (!state.in_use && unused == nullptr) {
            unused = &state;
        }
    }
    if (unused == nullptr) {
        // A full table: the entry of a peer the session no longer holds is free to take, should
        // whoever removed it not have called forget_peer().
        for (PeerState& state : peers_) {
            if (session_.find_peer(state.address) == nullptr) {
                forget_peer(state.address, now_us);
                unused = &state;
                break;
            }
        }
    }
    if (unused != nullptr) {
        *unused = PeerState();
        unused->in_use = true;
        unused->address = address;
    }
    return unused;
}

StreamSlot* CtlTransport::find_stream(uint8_t peer_address, uint16_t stream_id) {
    for (std::size_t index = 0; index < slot_count_; ++index) {
        StreamSlot& slot = slots_[index];
        if (slot.phase != StreamPhase::FREE && slot.peer_address == peer_address &&
            slot.stream_id == stream_id) {
            return &slot;
        }
    }
    return nullptr;
}

StreamSlot* CtlTransport::free_slot() {
    for (std::size_t index = 0; index < slot_count_; ++index) {
        if (slots_[index].phase == StreamPhase::FREE) {
            return &slots_[index];
        }
    }
    return nullptr;
}

uint32_t CtlTransport::streams_with(uint8_t peer_address, StreamRole role) const {
    uint32_t count = 0;
    for (std::size_t index = 0; index < slot_count_; ++index) {
        const StreamSlot& slot = slots_[index];
        if (slot.phase != StreamPhase::FREE && slot.peer_address == peer_address &&
            slot.role == role) {
            count = count + 1;
        }
    }
    return count;
}

// D-109: a peer may open streams no faster than its closed-stream memory covers. A stream with
// it opens only while the streams with it closed within `window_us` and those open together
// number fewer than the memory holds. Each stream then finds an entry free, or older than the
// window, when it closes, so a frame repeated late still meets the memory.
bool CtlTransport::room_to_open(uint8_t peer_address, uint64_t now_us, uint64_t window_us) const {
    std::size_t held = streams_with(peer_address, StreamRole::INITIATOR) +
                       streams_with(peer_address, StreamRole::RESPONDER);
    const PeerState* state = find_peer_state(peer_address);
    if (state != nullptr) {
        for (const ClosedStream& closed : state->closed) {
            if (closed.stream_id != 0 && now_us - closed.closed_at_us < window_us) {
                held = held + 1;
            }
        }
    }
    return held < CLOSED_MEMORY_PER_PEER;
}

CtlTransport::ClosedStream* CtlTransport::remembered(uint8_t peer_address, uint16_t stream_id,
                                                     uint64_t now_us) {
    for (PeerState& state : peers_) {
        if (!state.in_use || state.address != peer_address) {
            continue;
        }
        for (ClosedStream& closed : state.closed) {
            if (closed.stream_id == stream_id && now_us - closed.closed_at_us < CLOSED_MEMORY_US) {
                return &closed;
            }
        }
    }
    return nullptr;
}

void CtlTransport::remember(uint8_t peer_address, uint16_t stream_id, uint16_t code,
                            bool close_sent, uint64_t now_us) {
    PeerState* state = peer_state(peer_address, now_us);
    if (state == nullptr) {
        return;
    }
    // The entry for this ID if there is one; else an empty or expired one; else the oldest,
    // which the open bound (room_to_open()) keeps at least 1.5 s old.
    ClosedStream* entry = nullptr;
    for (ClosedStream& closed : state->closed) {
        if (closed.stream_id == stream_id) {
            entry = &closed;
        }
    }
    for (ClosedStream& closed : state->closed) {
        if (entry != nullptr) {
            break;
        }
        if (closed.stream_id == 0 || now_us - closed.closed_at_us >= CLOSED_MEMORY_US) {
            entry = &closed;
        }
    }
    if (entry == nullptr) {
        entry = &state->closed[0];
        for (ClosedStream& closed : state->closed) {
            if (closed.closed_at_us < entry->closed_at_us) {
                entry = &closed;
            }
        }
    }
    entry->stream_id = stream_id;
    entry->code = code;
    entry->closed_at_us = now_us;
    entry->close_sent = close_sent;
}

// D-077 rule 5: 0 when the initiator has the lower logical address of the two.
uint16_t CtlTransport::initiator_bit(uint8_t initiator, uint8_t other) const {
    return initiator < other ? 0 : INITIATOR_HIGH_BIT;
}

bool CtlTransport::pick_stream_id(uint8_t peer_address, uint64_t now_us,
                                  uint16_t& stream_id_out) {
    const uint16_t high = initiator_bit(session_.config().own_address, peer_address);
    for (int attempt = 0; attempt < STREAM_ID_TRIES; ++attempt) {
        const uint16_t stream_id =
            static_cast<uint16_t>(high | (random_(random_context_) & STREAM_ID_LOW_MASK));
        if (stream_id == 0 || find_stream(peer_address, stream_id) != nullptr ||
            remembered(peer_address, stream_id, now_us) != nullptr) {
            continue;
        }
        stream_id_out = stream_id;
        return true;
    }
    return false;
}

void CtlTransport::queue_close(uint8_t peer_address, uint16_t stream_id, uint16_t code) {
    // The same CLOSE already waiting goes once: several repeated frames arriving together
    // draw one answer, as pending ACKs and NACKs coalesce (D-079 rule 4).
    for (const PendingClose& pending : pending_) {
        if (pending.in_use && pending.peer_address == peer_address &&
            pending.stream_id == stream_id && pending.code == code) {
            return;
        }
    }
    for (PendingClose& pending : pending_) {
        if (!pending.in_use) {
            pending.in_use = true;
            pending.peer_address = peer_address;
            pending.stream_id = stream_id;
            pending.code = code;
            return;
        }
    }
    counters_.pending_close_drops = counters_.pending_close_drops + 1;
}

// --- Outgoing messages -----------------------------------------------------------------------

void CtlTransport::prepare_outgoing(StreamSlot& slot, const uint8_t* message, std::size_t length,
                                    bool final_message) {
    if (length != 0 && message != slot.outgoing) {
        std::memcpy(slot.outgoing, message, length);
    }
    slot.outgoing_length = length;
    slot.outgoing_final = final_message;
    slot.outgoing_empty_close = false;
    if (!final_message) {
        // A request ends with plain DATA: whole fragments, the last one shorter.
        slot.outgoing_total = static_cast<uint32_t>(
            length == 0 ? 1 : (length + FRAGMENT_PAYLOAD_BYTES - 1) / FRAGMENT_PAYLOAD_BYTES);
    } else {
        // A final message ends DATA|CLOSE, with room for 207. A remainder of 208 to 210 goes
        // in a plain DATA and an empty DATA|CLOSE follows (D-078).
        const std::size_t whole = length / FRAGMENT_PAYLOAD_BYTES;
        const std::size_t remainder = length % FRAGMENT_PAYLOAD_BYTES;
        if (remainder <= CLOSING_PAYLOAD_BYTES) {
            slot.outgoing_total = static_cast<uint32_t>(whole + 1);
        } else {
            slot.outgoing_total = static_cast<uint32_t>(whole + 2);
            slot.outgoing_empty_close = true;
        }
    }
    for (OutgoingFragment& fragment : slot.fragments) {
        fragment = OutgoingFragment();
    }
    slot.attempts = 0;
    slot.attempt_limit = 2 * slot.outgoing_total + 8;
}

// Message bytes in outgoing fragment `index`: 211 at 211 x index, or what is left.
std::size_t CtlTransport::fragment_length(const StreamSlot& slot, uint32_t index) const {
    const std::size_t offset = static_cast<std::size_t>(index) * FRAGMENT_PAYLOAD_BYTES;
    if (offset >= slot.outgoing_length) {
        return 0;
    }
    const std::size_t remaining = slot.outgoing_length - offset;
    return remaining < FRAGMENT_PAYLOAD_BYTES ? remaining : FRAGMENT_PAYLOAD_BYTES;
}

// --- Opening -----------------------------------------------------------------------------------

OpenStatus CtlTransport::request(uint8_t peer_address, const uint8_t* message, std::size_t length,
                                 bool critical, CompletionHandler handler, void* context,
                                 uint64_t now_us, uint16_t* stream_id_out) {
    if ((message == nullptr && length != 0) || random_ == nullptr) {
        return OpenStatus::INVALID_ARGUMENT;
    }
    if (length > MAX_MESSAGE_BYTES) {
        return OpenStatus::TOO_LARGE;
    }
    if (session_.find_peer(peer_address) == nullptr) {
        return OpenStatus::UNKNOWN_PEER;
    }
    if (streams_with(peer_address, StreamRole::INITIATOR) >= STREAMS_PER_PEER_PER_DIRECTION) {
        return OpenStatus::BUSY;
    }
    StreamSlot* slot = free_slot();
    uint16_t stream_id = 0;
    if (slot == nullptr || peer_state(peer_address, now_us) == nullptr ||
        !pick_stream_id(peer_address, now_us, stream_id)) {
        return OpenStatus::BUSY;
    }
    if (!room_to_open(peer_address, now_us, CLOSED_MEMORY_US)) {
        counters_.requests_rate_limited = counters_.requests_rate_limited + 1;
        return OpenStatus::RATE_LIMITED;
    }

    slot->phase = StreamPhase::REQUESTING;
    slot->role = StreamRole::INITIATOR;
    slot->peer_address = peer_address;
    slot->stream_id = stream_id;
    slot->critical = critical;
    slot->opened_at_us = now_us;
    slot->incoming_total = 0;
    slot->incoming_have = 0;
    slot->incoming_last_length = 0;
    slot->incoming_last_closes = false;
    slot->incoming_short_length = 0;
    slot->ack_due = false;
    slot->nack_due = false;
    slot->retransmissions = 0;
    slot->handler = handler;
    slot->handler_context = context;
    prepare_outgoing(*slot, message, length, false);
    slot->window_open = slot->outgoing_total == 1;
    // From the request, when it is queued, not from the first send (D-109): a request that
    // waits for budget gets no more time.
    slot->deadline_us = slot->outgoing_total == 1
                            ? now_us + SINGLE_FRAGMENT_DEADLINE_US
                            : multi_fragment_deadline(now_us, now_us, slot->outgoing_total);

    counters_.streams_opened = counters_.streams_opened + 1;
    if (stream_id_out != nullptr) {
        *stream_id_out = stream_id;
    }
    return OpenStatus::OK;
}

bool CtlTransport::cancel(uint8_t peer_address, uint16_t stream_id, uint64_t now_us) {
    StreamSlot* slot = find_stream(peer_address, stream_id);
    if (slot == nullptr || slot->role != StreamRole::INITIATOR) {
        return false;
    }
    finish(*slot, static_cast<uint16_t>(CloseCode::CANCELLED),
           static_cast<int32_t>(CloseCode::CANCELLED), now_us);
    return true;
}

void CtlTransport::open_responder_stream(const radio_session::Peer& peer, const Fragment& fragment,
                                         uint64_t now_us) {
    const uint8_t address = peer.logical_address;
    if ((fragment.stream_id & INITIATOR_HIGH_BIT) !=
        initiator_bit(address, session_.config().own_address)) {
        // An ID from this side's half of the space cannot be the peer's to open (rule 5).
        counters_.frames_malformed = counters_.frames_malformed + 1;
        queue_close(address, fragment.stream_id, static_cast<uint16_t>(CloseCode::MALFORMED));
        return;
    }
    if (fragment.frag_total > MAX_MESSAGE_FRAGMENTS) {
        counters_.closed[counter_index(static_cast<uint16_t>(CloseCode::TOO_LARGE))] += 1;
        queue_close(address, fragment.stream_id, static_cast<uint16_t>(CloseCode::TOO_LARGE));
        return;
    }
    if (!room_to_open(address, now_us, OPEN_BOUND_RESPONDER_US)) {
        // Not remembered, as BUSY is not: the peer learns it at once and asks again later.
        counters_.opens_rate_limited = counters_.opens_rate_limited + 1;
        counters_.closed[counter_index(static_cast<uint16_t>(CloseCode::RATE_LIMITED))] += 1;
        queue_close(address, fragment.stream_id, static_cast<uint16_t>(CloseCode::RATE_LIMITED));
        return;
    }
    StreamSlot* slot = nullptr;
    if (streams_with(address, StreamRole::RESPONDER) < STREAMS_PER_PEER_PER_DIRECTION) {
        slot = free_slot();
    }
    if (slot == nullptr) {
        // Not remembered: the same OPEN repeated later may find room.
        counters_.closed[counter_index(static_cast<uint16_t>(CloseCode::BUSY))] += 1;
        queue_close(address, fragment.stream_id, static_cast<uint16_t>(CloseCode::BUSY));
        return;
    }

    slot->phase = StreamPhase::COLLECTING;
    slot->role = StreamRole::RESPONDER;
    slot->peer_address = address;
    slot->stream_id = fragment.stream_id;
    slot->critical = fragment.critical;
    slot->opened_at_us = now_us;
    slot->deadline_us = fragment.frag_total == 1
                            ? now_us + SINGLE_FRAGMENT_DEADLINE_US
                            : multi_fragment_deadline(now_us, now_us, fragment.frag_total);
    slot->outgoing_length = 0;
    slot->outgoing_total = 0;
    slot->outgoing_final = false;
    slot->outgoing_empty_close = false;
    slot->window_open = true;
    slot->incoming_total = 0;
    slot->incoming_have = 0;
    slot->incoming_last_length = 0;
    slot->incoming_last_closes = false;
    slot->incoming_short_length = 0;
    slot->ack_due = false;
    slot->nack_due = false;
    slot->retransmissions = 0;
    slot->handler = nullptr;
    slot->handler_context = nullptr;
    counters_.streams_accepted = counters_.streams_accepted + 1;
    on_stream_frame(*slot, peer, fragment, now_us);
}

// --- Receiving ---------------------------------------------------------------------------------

void CtlTransport::on_frame(const radio_session::RxMeta& meta, const radio_session::Peer& peer,
                            const uint8_t* body, std::size_t length, uint64_t now_us) {
    // The header's epoch says nothing about a restart here: the peer's boot nonce does
    // (on_peer_boot_nonce(), D-109).
    (void)meta;
    counters_.frames_received = counters_.frames_received + 1;
    const uint8_t address = peer.logical_address;

    Fragment fragment;
    if (!parse_fragment(body, length, fragment)) {
        counters_.frames_malformed = counters_.frames_malformed + 1;
        // MALFORMED closes the stream the frame names, when it names one; a CLOSE is never
        // answered, even a malformed one.
        if (body != nullptr && length >= FRAGMENT_HEADER_BYTES) {
            const uint16_t stream_id = static_cast<uint16_t>(body[0] | (body[1] << 8));
            const bool is_close = (body[10] & FLAG_CLOSE) != 0;
            StreamSlot* slot = stream_id == 0 ? nullptr : find_stream(address, stream_id);
            if (slot != nullptr) {
                finish(*slot, static_cast<uint16_t>(CloseCode::MALFORMED),
                       is_close ? -1 : static_cast<int32_t>(CloseCode::MALFORMED), now_us);
            } else if (stream_id != 0 && !is_close) {
                queue_close(address, stream_id, static_cast<uint16_t>(CloseCode::MALFORMED));
            }
        }
        return;
    }

    StreamSlot* slot = find_stream(address, fragment.stream_id);
    if (slot != nullptr) {
        on_stream_frame(*slot, peer, fragment, now_us);
        return;
    }

    const ClosedStream* closed = remembered(address, fragment.stream_id, now_us);
    if (closed != nullptr) {
        // D-079 rule 2: a stream this side closed with a bare CLOSE answers a repeated data
        // frame with that CLOSE again, since it may have been lost. Nothing runs twice.
        const bool carries_data = fragment.kind == FrameKind::OPEN_DATA ||
                                  fragment.kind == FrameKind::DATA ||
                                  fragment.kind == FrameKind::DATA_CLOSE;
        if (closed->close_sent && carries_data) {
            counters_.closes_redrawn = counters_.closes_redrawn + 1;
            queue_close(address, fragment.stream_id, closed->code);
        } else {
            counters_.closed_stream_frames = counters_.closed_stream_frames + 1;
        }
        return;
    }

    if (fragment.kind == FrameKind::OPEN_DATA) {
        open_responder_stream(peer, fragment, now_us);
    } else {
        counters_.unknown_stream_frames = counters_.unknown_stream_frames + 1;
        if (fragment.kind != FrameKind::CLOSE) {
            queue_close(address, fragment.stream_id,
                        static_cast<uint16_t>(CloseCode::UNKNOWN_STREAM));
        }
    }
}

void CtlTransport::on_stream_frame(StreamSlot& slot, const radio_session::Peer& peer,
                                   const Fragment& fragment, uint64_t now_us) {
    switch (fragment.kind) {
        case FrameKind::ACK:
            on_ack(slot, fragment.ack, now_us);
            return;
        case FrameKind::NACK:
            on_nack(slot, fragment.nack);
            return;
        case FrameKind::CLOSE: {
            // A bare CLOSE ends the stream and is never answered. With a failure code it is a
            // refusal or a peer giving up. COMPLETE acknowledges a response, and is never an
            // answer to a request (D-079 rule 3).
            const bool acknowledges = slot.role == StreamRole::RESPONDER &&
                                      slot.phase == StreamPhase::RESPONDING;
            if (fragment.close.code == static_cast<uint16_t>(CloseCode::COMPLETE) &&
                !acknowledges) {
                finish(slot, static_cast<uint16_t>(CloseCode::MALFORMED), -1, now_us);
            } else {
                finish(slot, fragment.close.code, -1, now_us);
            }
            return;
        }
        default:
            break;
    }

    if (slot.role == StreamRole::RESPONDER) {
        if (slot.phase != StreamPhase::COLLECTING) {
            // A request fragment repeated while the response goes out: the response's own
            // frames acknowledge it.
            return;
        }
        if (fragment.kind == FrameKind::DATA_CLOSE) {
            // A one-way message, an object: V1's staging sink, not this build.
            finish(slot, static_cast<uint16_t>(CloseCode::UNSUPPORTED),
                   static_cast<int32_t>(CloseCode::UNSUPPORTED), now_us);
            return;
        }
        if (fragment.kind == FrameKind::DATA && fragment.frag_index == 0) {
            // Fragment 0 of a request is its OPEN.
            finish(slot, static_cast<uint16_t>(CloseCode::MALFORMED),
                   static_cast<int32_t>(CloseCode::MALFORMED), now_us);
            return;
        }
    } else {
        if (fragment.kind == FrameKind::OPEN_DATA ||
            (fragment.frag_index + 1 == fragment.frag_total &&
             fragment.kind != FrameKind::DATA_CLOSE)) {
            // A response never opens, and its last fragment closes it.
            finish(slot, static_cast<uint16_t>(CloseCode::MALFORMED),
                   static_cast<int32_t>(CloseCode::MALFORMED), now_us);
            return;
        }
        if (slot.phase == StreamPhase::REQUESTING) {
            // The first response fragment acknowledges the whole request.
            for (OutgoingFragment& outgoing : slot.fragments) {
                outgoing.acknowledged = true;
                outgoing.due = false;
            }
            slot.phase = StreamPhase::RECEIVING_RESPONSE;
            if (fragment.frag_total > 1) {
                slot.deadline_us =
                    multi_fragment_deadline(now_us, slot.opened_at_us, fragment.frag_total);
            }
        }
    }

    bool duplicate = false;
    const CloseCode stored = store_fragment(slot, fragment, duplicate);
    if (stored != CloseCode::COMPLETE) {
        finish(slot, static_cast<uint16_t>(stored), static_cast<int32_t>(stored), now_us);
        return;
    }
    if (incoming_complete(slot)) {
        if (slot.role == StreamRole::RESPONDER) {
            request_arrived(slot, peer, now_us);
        } else {
            response_arrived(slot, now_us);
        }
        return;
    }
    // D-079 rule 4: each DATA frame, new or repeated, schedules an ACK, but a message's last
    // fragment, which the response or the bare CLOSE acknowledges. Each frame that shows a gap,
    // new or repeated, schedules a NACK. Pending ones coalesce: these are flags, not counts.
    (void)duplicate;
    if (fragment.frag_index + 1 != fragment.frag_total) {
        slot.ack_due = true;
    }
    if (fragment.frag_index > lowest_missing(slot)) {
        slot.nack_due = true;
    }
}

CloseCode CtlTransport::store_fragment(StreamSlot& slot, const Fragment& fragment,
                                       bool& duplicate_out) {
    if (slot.incoming_total == 0) {
        if (fragment.frag_total > MAX_MESSAGE_FRAGMENTS) {
            return CloseCode::TOO_LARGE;
        }
        slot.incoming_total = fragment.frag_total;
    } else if (fragment.frag_total != slot.incoming_total) {
        return CloseCode::MALFORMED;
    }
    const uint32_t bit = 1u << fragment.frag_index;
    if ((slot.incoming_have & bit) != 0) {
        duplicate_out = true;
        return CloseCode::COMPLETE;
    }
    if (fragment.data_length != 0) {
        std::memcpy(slot.incoming + static_cast<std::size_t>(fragment.frag_index) *
                                        FRAGMENT_PAYLOAD_BYTES,
                    fragment.data, fragment.data_length);
    }
    if (fragment.frag_index + 1 == fragment.frag_total) {
        slot.incoming_last_length = fragment.data_length;
        slot.incoming_last_closes = fragment.kind == FrameKind::DATA_CLOSE;
        slot.incoming_close = fragment.close;
    } else if (fragment.data_length != FRAGMENT_PAYLOAD_BYTES) {
        // parse_fragment() allows this only at frag_total - 2 (D-078).
        slot.incoming_short_length = fragment.data_length;
    }
    slot.incoming_have = slot.incoming_have | bit;
    return CloseCode::COMPLETE;
}

bool CtlTransport::incoming_complete(const StreamSlot& slot) const {
    return slot.incoming_total != 0 && slot.incoming_have == all_fragments(slot.incoming_total);
}

bool CtlTransport::incoming_length(const StreamSlot& slot, std::size_t& length_out) const {
    const std::size_t total = slot.incoming_total;
    if (slot.incoming_short_length != 0) {
        // D-078: the short fragment stands only before an empty DATA|CLOSE.
        if (!slot.incoming_last_closes || slot.incoming_last_length != 0) {
            return false;
        }
        length_out = (total - 2) * FRAGMENT_PAYLOAD_BYTES + slot.incoming_short_length;
        return true;
    }
    length_out = (total - 1) * FRAGMENT_PAYLOAD_BYTES + slot.incoming_last_length;
    return true;
}

uint32_t CtlTransport::lowest_missing(const StreamSlot& slot) const {
    for (uint32_t index = 0; index < slot.incoming_total; ++index) {
        if ((slot.incoming_have & (1u << index)) == 0) {
            return index;
        }
    }
    return slot.incoming_total;
}

uint32_t CtlTransport::highest_received(const StreamSlot& slot) const {
    uint32_t highest = 0;
    for (uint32_t index = 0; index < slot.incoming_total; ++index) {
        if ((slot.incoming_have & (1u << index)) != 0) {
            highest = index;
        }
    }
    return highest;
}

void CtlTransport::on_ack(StreamSlot& slot, const AckRecord& ack, uint64_t now_us) {
    if (slot.outgoing_total == 0) {
        return;
    }
    for (uint32_t index = 0; index < slot.outgoing_total; ++index) {
        bool covered = index < ack.contiguous;
        if (index > ack.contiguous) {
            const uint32_t bit = index - ack.contiguous - 1;
            covered = bit < 32 && ((ack.selective >> bit) & 1u) != 0;
        }
        // A response's last fragment is acknowledged by the bare CLOSE alone, so it keeps
        // being resent, and keeps drawing that CLOSE, until the CLOSE arrives.
        if (covered && !(slot.outgoing_final && index + 1 == slot.outgoing_total)) {
            slot.fragments[index].acknowledged = true;
            slot.fragments[index].due = false;
        }
    }
    if (slot.fragments[0].acknowledged) {
        slot.window_open = true;
    }
    (void)now_us;
}

void CtlTransport::on_nack(StreamSlot& slot, const NackRecord& nack) {
    for (uint8_t entry = 0; entry < nack.count; ++entry) {
        const uint32_t index = nack.indices[entry];
        if (index < slot.outgoing_total && !slot.fragments[index].acknowledged &&
            slot.fragments[index].sends != 0) {
            slot.fragments[index].due = true;
        }
    }
}

void CtlTransport::request_arrived(StreamSlot& slot, const radio_session::Peer& peer,
                                   uint64_t now_us) {
    std::size_t length = 0;
    if (!slot.incoming_last_closes && slot.incoming_short_length != 0) {
        // A request ends with plain DATA, so it never needs D-078's short fragment.
        finish(slot, static_cast<uint16_t>(CloseCode::MALFORMED),
               static_cast<int32_t>(CloseCode::MALFORMED), now_us);
        return;
    }
    incoming_length(slot, length);

    Reply reply(slot.outgoing, MAX_MESSAGE_BYTES);
    if (responder_ == nullptr) {
        reply.refuse(CloseCode::UNSUPPORTED);
    } else {
        Request request;
        request.peer = &peer;
        request.stream_id = slot.stream_id;
        request.critical = slot.critical;
        request.message = slot.incoming;
        request.length = length;
        request.now_us = now_us;
        responder_->on_request(request, reply);
    }
    if (!reply.answered()) {
        reply.refuse(CloseCode::INTERNAL_ERROR);
    }
    if (reply.refused()) {
        finish(slot, static_cast<uint16_t>(reply.code()), static_cast<int32_t>(reply.code()),
               now_us);
        return;
    }

    prepare_outgoing(slot, slot.outgoing, reply.length(), true);
    slot.phase = StreamPhase::RESPONDING;
    slot.window_open = true;
    slot.ack_due = false;
    slot.nack_due = false;
    // Provisional; the first send of fragment 0 sets the deadline (D-079 rule 5).
    slot.deadline_us = response_deadline(slot, now_us);
}

void CtlTransport::response_arrived(StreamSlot& slot, uint64_t now_us) {
    std::size_t length = 0;
    if (!incoming_length(slot, length)) {
        finish(slot, static_cast<uint16_t>(CloseCode::MALFORMED),
               static_cast<int32_t>(CloseCode::MALFORMED), now_us);
        return;
    }
    // Every response is acknowledged by a bare CLOSE COMPLETE (D-079 rule 1). parse_fragment()
    // has already refused a DATA|CLOSE carrying anything but COMPLETE.
    finish(slot, static_cast<uint16_t>(CloseCode::COMPLETE),
           static_cast<int32_t>(CloseCode::COMPLETE), now_us, slot.incoming, length);
}

// --- Ending ------------------------------------------------------------------------------------

void CtlTransport::finish(StreamSlot& slot, uint16_t code, int32_t close_to_send, uint64_t now_us,
                          const uint8_t* response, std::size_t response_length) {
    const uint8_t peer_address = slot.peer_address;
    const uint16_t stream_id = slot.stream_id;
    counters_.closed[counter_index(code)] += 1;
    if (close_to_send >= 0) {
        queue_close(peer_address, stream_id, static_cast<uint16_t>(close_to_send));
    }
    remember(peer_address, stream_id,
             close_to_send >= 0 ? static_cast<uint16_t>(close_to_send) : code, close_to_send >= 0,
             now_us);

    const CompletionHandler handler = slot.role == StreamRole::INITIATOR ? slot.handler : nullptr;
    void* const context = slot.handler_context;
    Completion completion;
    completion.peer_address = peer_address;
    completion.stream_id = stream_id;
    completion.code = code;
    completion.response = response;
    completion.response_length = response_length;
    completion.retransmissions = slot.retransmissions;
    completion.opened_at_us = slot.opened_at_us;
    completion.closed_at_us = now_us;

    // Free before the handler runs, so a handler may open the next request at once. That
    // touches the slot's outgoing buffer and never its incoming one, where the response is.
    slot.phase = StreamPhase::FREE;
    slot.handler = nullptr;
    slot.handler_context = nullptr;
    if (handler != nullptr) {
        handler(context, completion);
    }
}

// --- Peer restarts ---------------------------------------------------------------------------

const CtlTransport::PeerState* CtlTransport::find_peer_state(uint8_t address) const {
    for (const PeerState& state : peers_) {
        if (state.in_use && state.address == address) {
            return &state;
        }
    }
    return nullptr;
}

bool CtlTransport::on_peer_boot_nonce(uint8_t peer_address, const PeerBootNonce& nonce,
                                      uint64_t now_us, uint16_t answered_stream_id) {
    bool zero = true;
    for (const uint8_t byte : nonce) {
        zero = zero && byte == 0;
    }
    PeerState* state = zero ? nullptr : peer_state(peer_address, now_us);
    if (state == nullptr) {
        return false;
    }
    const bool restarted = state->boot_known && state->boot_nonce != nonce;
    state->boot_known = true;
    state->boot_nonce = nonce;
    if (restarted) {
        peer_restarted(*state, answered_stream_id, now_us);
    }
    return restarted;
}

bool CtlTransport::peer_boot_nonce(uint8_t peer_address, PeerBootNonce& nonce_out) const {
    const PeerState* state = find_peer_state(peer_address);
    if (state == nullptr || !state->boot_known) {
        return false;
    }
    nonce_out = state->boot_nonce;
    return true;
}

void CtlTransport::peer_restarted(PeerState& state, uint16_t keep_stream_id, uint64_t now_us) {
    counters_.peer_restarts = counters_.peer_restarts + 1;
    const uint8_t peer_address = state.address;
    for (std::size_t index = 0; index < slot_count_; ++index) {
        StreamSlot& slot = slots_[index];
        if (slot.phase != StreamPhase::FREE && slot.peer_address == peer_address) {
            finish(slot, static_cast<uint16_t>(CloseCode::PEER_RESTARTED), -1, now_us);
        }
    }
    // The new boot may reuse any ID: forget the old one's, those just closed included, but for
    // the stream whose answer the new boot sent.
    for (ClosedStream& closed : state.closed) {
        if (keep_stream_id == 0 || closed.stream_id != keep_stream_id) {
            closed = ClosedStream();
        }
    }
}

void CtlTransport::forget_peer(uint8_t peer_address, uint64_t now_us) {
    for (std::size_t index = 0; index < slot_count_; ++index) {
        StreamSlot& slot = slots_[index];
        if (slot.phase != StreamPhase::FREE && slot.peer_address == peer_address) {
            // Nothing is sent: the peer's keys are going.
            finish(slot, static_cast<uint16_t>(CloseCode::CANCELLED), -1, now_us);
        }
    }
    for (PendingClose& pending : pending_) {
        if (pending.in_use && pending.peer_address == peer_address) {
            pending = PendingClose();
        }
    }
    // Last, since closing a stream remembers it.
    for (PeerState& state : peers_) {
        if (state.in_use && state.address == peer_address) {
            state = PeerState();
        }
    }
}

std::size_t CtlTransport::peers_known() const {
    std::size_t count = 0;
    for (const PeerState& state : peers_) {
        count = count + (state.in_use ? 1 : 0);
    }
    return count;
}

// --- Time and sending --------------------------------------------------------------------------

void CtlTransport::poll(uint64_t now_us) {
    // While RT runs, only on_rt_sent() refills (D-109). The timer refills once RT has been
    // quiet for RT_RUNNING_US, or when the device sends none at all.
    const bool rt_running = rt_sent_ && now_us - last_rt_us_ < RT_RUNNING_US;
    if (!refill_started_) {
        refill_started_ = true;
        last_refill_us_ = now_us;
    } else if (!rt_running && now_us - last_refill_us_ >= BUDGET_REFILL_US) {
        budget_ = BUDGET_FRAMES;
        last_refill_us_ = now_us;
    }
    run_timers(now_us);
    service(now_us);
}

void CtlTransport::on_rt_sent(uint64_t now_us) {
    if (budget_ < BUDGET_FRAMES) {
        budget_ = budget_ + 1;
    }
    rt_sent_ = true;
    last_rt_us_ = now_us;
    refill_started_ = true;
    last_refill_us_ = now_us;
}

void CtlTransport::run_timers(uint64_t now_us) {
    for (std::size_t index = 0; index < slot_count_; ++index) {
        StreamSlot& slot = slots_[index];
        if (slot.phase == StreamPhase::FREE) {
            continue;
        }
        if (now_us >= slot.deadline_us) {
            finish(slot, static_cast<uint16_t>(CloseCode::TIMEOUT),
                   static_cast<int32_t>(CloseCode::TIMEOUT), now_us);
            continue;
        }
        for (uint32_t fragment_index = 0; fragment_index < slot.outgoing_total; ++fragment_index) {
            OutgoingFragment& fragment = slot.fragments[fragment_index];
            if (fragment.sends == 0 || fragment.acknowledged || fragment.due ||
                now_us < fragment.retransmit_at_us) {
                continue;
            }
            if (fragment.sends > MAX_RETRANSMISSIONS) {
                finish(slot, static_cast<uint16_t>(CloseCode::RETRY_EXHAUSTED),
                       static_cast<int32_t>(CloseCode::RETRY_EXHAUSTED), now_us);
                break;
            }
            fragment.due = true;
        }
    }
}

bool CtlTransport::send_frame(uint8_t peer_address, std::size_t length) {
    if (length == 0) {
        return true;
    }
    if (session_.send_ctl_frame(peer_address, frame_, length) != radio_session::SendStatus::OK) {
        counters_.send_failures = counters_.send_failures + 1;
        return false;
    }
    counters_.frames_sent = counters_.frames_sent + 1;
    budget_ = budget_ - 1;
    return true;
}

bool CtlTransport::send_control(StreamSlot& slot) {
    if (slot.ack_due) {
        AckRecord ack;
        ack.contiguous = lowest_missing(slot);
        for (uint32_t bit = 0; bit < 32; ++bit) {
            const uint32_t index = ack.contiguous + 1 + bit;
            if (index < slot.incoming_total && (slot.incoming_have & (1u << index)) != 0) {
                ack.selective = ack.selective | (1u << bit);
            }
        }
        if (!send_frame(slot.peer_address,
                        encode_ack(frame_, sizeof(frame_), slot.stream_id, ack))) {
            return false;
        }
        slot.ack_due = false;
        counters_.acks_sent = counters_.acks_sent + 1;
        return true;
    }
    uint32_t missing[MAX_NACK_ENTRIES] = {};
    uint8_t count = 0;
    const uint32_t highest = highest_received(slot);
    for (uint32_t index = 0; index < highest && count < MAX_NACK_ENTRIES; ++index) {
        if ((slot.incoming_have & (1u << index)) == 0) {
            missing[count] = index;
            count = static_cast<uint8_t>(count + 1);
        }
    }
    slot.nack_due = false;
    if (count == 0) {
        return true;
    }
    if (!send_frame(slot.peer_address,
                    encode_nack(frame_, sizeof(frame_), slot.stream_id, missing, count))) {
        slot.nack_due = true;
        return false;
    }
    counters_.nacks_sent = counters_.nacks_sent + 1;
    return true;
}

bool CtlTransport::send_due_fragment(StreamSlot& slot, uint64_t now_us, bool& sent_out) {
    sent_out = false;
    if (slot.phase != StreamPhase::REQUESTING && slot.phase != StreamPhase::RESPONDING) {
        return true;
    }
    uint32_t in_flight = 0;
    for (uint32_t index = 0; index < slot.outgoing_total; ++index) {
        const OutgoingFragment& fragment = slot.fragments[index];
        if (fragment.sends != 0 && !fragment.acknowledged) {
            in_flight = in_flight + 1;
        }
    }

    for (uint32_t index = 0; index < slot.outgoing_total; ++index) {
        OutgoingFragment& fragment = slot.fragments[index];
        if (fragment.acknowledged) {
            continue;
        }
        if (fragment.sends == 0) {
            // A first transmission waits for the window, and for the OPEN's acknowledgement.
            if (in_flight >= WINDOW_FRAGMENTS || (!slot.window_open && index != 0)) {
                return true;
            }
        } else if (!fragment.due) {
            continue;
        } else if (fragment.sends > MAX_RETRANSMISSIONS) {
            // However the resend was prompted, a timer or a NACK (D-079 rule 5).
            finish(slot, static_cast<uint16_t>(CloseCode::RETRY_EXHAUSTED),
                   static_cast<int32_t>(CloseCode::RETRY_EXHAUSTED), now_us);
            return true;
        }
        if (slot.attempts >= slot.attempt_limit) {
            finish(slot, static_cast<uint16_t>(CloseCode::RETRY_EXHAUSTED),
                   static_cast<int32_t>(CloseCode::RETRY_EXHAUSTED), now_us);
            return true;
        }

        const std::size_t offset = static_cast<std::size_t>(index) * FRAGMENT_PAYLOAD_BYTES;
        const std::size_t length = fragment_length(slot, index);
        const uint8_t* data = length == 0 ? nullptr : slot.outgoing + offset;
        std::size_t frame_length = 0;
        if (slot.outgoing_final && index + 1 == slot.outgoing_total) {
            CloseRecord close;
            close.code = static_cast<uint16_t>(CloseCode::COMPLETE);
            frame_length = encode_data_close(frame_, sizeof(frame_), slot.stream_id, index,
                                             slot.outgoing_total, close, data, length);
        } else {
            const bool open = slot.role == StreamRole::INITIATOR && index == 0;
            frame_length = encode_data(frame_, sizeof(frame_), slot.stream_id, index,
                                       slot.outgoing_total, open, open && slot.critical, data,
                                       length);
        }
        if (frame_length == 0) {
            finish(slot, static_cast<uint16_t>(CloseCode::INTERNAL_ERROR),
                   static_cast<int32_t>(CloseCode::INTERNAL_ERROR), now_us);
            return true;
        }
        if (!send_frame(slot.peer_address, frame_length)) {
            return false;
        }
        sent_out = true;
        fragment.sends = static_cast<uint8_t>(fragment.sends + 1);
        fragment.due = false;
        fragment.retransmit_at_us = now_us + retransmit_interval(fragment.sends);
        slot.attempts = slot.attempts + 1;
        if (fragment.sends > 1) {
            slot.retransmissions = slot.retransmissions + 1;
            counters_.retransmissions = counters_.retransmissions + 1;
        }
        if (slot.role == StreamRole::RESPONDER && index == 0 && fragment.sends == 1) {
            slot.deadline_us = response_deadline(slot, now_us);
        }
        return true;
    }
    return true;
}

bool CtlTransport::link_free(uint64_t now_us) {
    if (session_.link_frames_in_flight() == 0) {
        link_busy_ = false;
        return true;
    }
    if (!link_busy_) {
        link_busy_ = true;
        link_busy_since_us_ = now_us;
        return false;
    }
    if (now_us - link_busy_since_us_ < SEND_REPORT_WAIT_US) {
        return false;
    }
    // The report never came. The frame is counted a send failure; if it was a ctl frame, its
    // stream's retransmission and deadline deal with it as with any lost frame.
    session_.forget_link_frame_in_flight();
    counters_.send_reports_lost = counters_.send_reports_lost + 1;
    counters_.send_failures = counters_.send_failures + 1;
    link_busy_since_us_ = now_us;
    if (session_.link_frames_in_flight() != 0) {
        return false;
    }
    link_busy_ = false;
    return true;
}

void CtlTransport::service(uint64_t now_us) {
    // One frame in flight per link (D-109): each pass sends at most one, and the next waits
    // for the link's report of it. The link is looked at first, budget or not, so the wait for
    // a report is timed from the send and never from a look long past.
    while (link_free(now_us) && budget_ > 0) {
        bool sent = false;

        for (PendingClose& pending : pending_) {
            if (!pending.in_use) {
                continue;
            }
            CloseRecord close;
            close.code = pending.code;
            if (!send_frame(pending.peer_address,
                            encode_close(frame_, sizeof(frame_), pending.stream_id, close))) {
                return;
            }
            pending.in_use = false;
            counters_.closes_sent = counters_.closes_sent + 1;
            sent = true;
            break;
        }
        if (sent) {
            continue;
        }

        for (std::size_t step = 0; step < slot_count_ && !sent; ++step) {
            const std::size_t index = (next_slot_ + step) % slot_count_;
            StreamSlot& slot = slots_[index];
            if (slot.phase == StreamPhase::FREE) {
                continue;
            }
            if (slot.ack_due || slot.nack_due) {
                const uint32_t before = counters_.frames_sent;
                if (!send_control(slot)) {
                    return;
                }
                sent = counters_.frames_sent != before;
            }
            if (!sent) {
                if (!send_due_fragment(slot, now_us, sent)) {
                    return;
                }
            }
            if (sent) {
                next_slot_ = (index + 1) % slot_count_;
            }
        }
        if (!sent) {
            return;
        }
    }

    // The budget ran out, or the link is busy. Count it only when something was still waiting.
    if (!work_waiting()) {
        return;
    }
    if (budget_ == 0) {
        counters_.budget_waits = counters_.budget_waits + 1;
    } else {
        counters_.link_waits = counters_.link_waits + 1;
    }
}

bool CtlTransport::work_waiting() const {
    for (const PendingClose& pending : pending_) {
        if (pending.in_use) {
            return true;
        }
    }
    for (std::size_t index = 0; index < slot_count_; ++index) {
        const StreamSlot& slot = slots_[index];
        if (slot.phase == StreamPhase::FREE) {
            continue;
        }
        bool waiting = slot.ack_due || slot.nack_due;
        for (uint32_t fragment = 0; fragment < slot.outgoing_total && !waiting; ++fragment) {
            const OutgoingFragment& outgoing = slot.fragments[fragment];
            waiting = !outgoing.acknowledged && (outgoing.sends == 0 || outgoing.due) &&
                      (slot.phase == StreamPhase::REQUESTING ||
                       slot.phase == StreamPhase::RESPONDING);
        }
        if (waiting) {
            return true;
        }
    }
    return false;
}

}  // namespace ctl_transport
}  // namespace obduck
