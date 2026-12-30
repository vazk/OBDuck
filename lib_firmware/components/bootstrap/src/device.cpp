#include "obduck/bootstrap/device.hpp"

#include <cstring>

namespace obduck {
namespace bootstrap {
namespace {

bool all_zero(const SessionId& session_id) {
    for (uint8_t value : session_id) {
        if (value != 0) {
            return false;
        }
    }
    return true;
}

bool is_request_kind(uint8_t kind) {
    return kind == static_cast<uint8_t>(Kind::PAKE_START) ||
           kind == static_cast<uint8_t>(Kind::PAKE_PROOF) || kind == static_cast<uint8_t>(Kind::SEALED);
}

}  // namespace

const char* device_state_name(DeviceState state) {
    switch (state) {
        case DeviceState::CLOSED:
            return "CLOSED";
        case DeviceState::WINDOW_OPEN:
            return "WINDOW_OPEN";
        case DeviceState::CONFIRMED:
            return "CONFIRMED";
        case DeviceState::LOCKED_OUT:
            return "LOCKED_OUT";
    }
    return "?";
}

BootstrapDevice::~BootstrapDevice() {
    close();
}

bool BootstrapDevice::open_window(const WindowConfig& config, uint64_t now_ms) {
    close();
    uint8_t probe[Discovery::FIXED_BYTES + Discovery::MAX_HW_REV_BYTES];
    if (all_zero(config.session_id) || encode_discovery(config.discovery, probe, sizeof(probe)) == 0 ||
        !srp_.begin_window(config.code, config.salt)) {
        close();
        return false;
    }
    session_id_ = config.session_id;
    discovery_ = config.discovery;
    window_deadline_ms_ = now_ms + WINDOW_MS;
    next_discovery_ms_ = now_ms;
    state_ = DeviceState::WINDOW_OPEN;
    return true;
}

void BootstrapDevice::cancel() {
    close();
}

void BootstrapDevice::close() {
    srp_.wipe();
    keys_.wipe();
    crypto::secure_zero(answer_, sizeof(answer_));
    crypto::secure_zero(inner_, sizeof(inner_));
    crypto::secure_zero(response_inner_, sizeof(response_inner_));
    std::memset(a_, 0, sizeof(a_));
    std::memset(b_, 0, sizeof(b_));
    reassembler_.reset();
    session_id_.fill(0);
    confirmed_mac_.fill(0);
    state_ = DeviceState::CLOSED;
    window_deadline_ms_ = 0;
    transaction_deadline_ms_ = 0;
    next_discovery_ms_ = 0;
    starts_recorded_ = 0;
    failed_proofs_ = 0;
    last_seq_ = 0;
    answer_length_ = 0;
}

bool BootstrapDevice::expired(uint64_t now_ms) const {
    if (state_ == DeviceState::WINDOW_OPEN) {
        return now_ms >= window_deadline_ms_;
    }
    if (state_ == DeviceState::CONFIRMED) {
        return now_ms >= transaction_deadline_ms_;
    }
    return false;
}

void BootstrapDevice::poll(uint64_t now_ms, FrameSink& sink) {
    if (expired(now_ms)) {
        close();
        return;
    }
    if (state_ != DeviceState::WINDOW_OPEN || now_ms < next_discovery_ms_) {
        return;
    }
    Discovery discovery = discovery_;
    discovery.window_seconds_left = static_cast<uint8_t>((window_deadline_ms_ - now_ms) / 1000u);
    uint8_t body[Discovery::FIXED_BYTES + Discovery::MAX_HW_REV_BYTES];
    const std::size_t body_length = encode_discovery(discovery, body, sizeof(body));
    uint8_t frame[MAX_FRAME_BYTES];
    const std::size_t frame_length =
        write_fragment(frame, sizeof(frame), Kind::DISCOVERY, session_id_, 0, body, body_length, 0);
    if (frame_length > 0) {
        sink.send_frame(link::ADDRESS_BROADCAST, frame, frame_length);
    }
    while (next_discovery_ms_ <= now_ms) {
        next_discovery_ms_ += DISCOVERY_PERIOD_MS;
    }
}

void BootstrapDevice::receive(const uint8_t* frame, std::size_t length, const link::Address& from,
                              uint64_t now_ms, FrameSink& sink) {
    if (state_ == DeviceState::CLOSED || state_ == DeviceState::LOCKED_OUT) {
        return;
    }
    if (expired(now_ms)) {
        close();
        return;
    }

    FrameHeader header;
    if (parse_frame(frame, length, header) != FrameError::NONE || header.major != MAJOR ||
        header.session_id != session_id_) {
        return;
    }
    if (state_ == DeviceState::CONFIRMED && from != confirmed_mac_) {
        return;
    }
    if (reassembler_.accept(frame, length) != Reassembler::Result::COMPLETE) {
        return;
    }

    const uint8_t kind = reassembler_.kind();
    const uint16_t seq = reassembler_.seq();
    if (!is_request_kind(kind)) {
        return;
    }
    if (last_seq_ != 0 && seq == last_seq_) {
        send_answer(from, sink);
        return;
    }
    if (static_cast<uint32_t>(seq) != static_cast<uint32_t>(last_seq_) + 1u) {
        return;
    }

    switch (static_cast<Kind>(kind)) {
        case Kind::PAKE_START:
            handle_start(seq, from, now_ms, sink);
            break;
        case Kind::PAKE_PROOF:
            handle_proof(seq, from, now_ms, sink);
            break;
        case Kind::SEALED:
            handle_sealed(seq, from, sink);
            break;
        default:
            break;
    }
}

void BootstrapDevice::handle_start(uint16_t seq, const link::Address& from, uint64_t now_ms,
                                   FrameSink& sink) {
    if (state_ == DeviceState::CONFIRMED) {
        reject(RejectReason::BAD_STATE, seq, from, sink);
        return;
    }
    std::size_t recent = 0;
    for (std::size_t index = 0; index < starts_recorded_; ++index) {
        if (now_ms - start_times_ms_[index] < PAKE_START_RATE_WINDOW_MS) {
            recent = recent + 1;
        }
    }
    if (recent >= PAKE_STARTS_PER_RATE_WINDOW) {
        return;
    }

    srp_.end_attempt();
    const uint8_t* message = reassembler_.message();
    const std::size_t length = reassembler_.message_length();
    bool answered = false;
    if (message[0] != SUITE_SRP6A_3072_SHA512) {
        reject(RejectReason::UNSUPPORTED_SUITE, seq, from, sink);
        answered = true;
    } else {
        uint8_t b[GROUP_BYTES];
        const srp6a::StartResult result = srp_.start_attempt(message + 1, length - 1, b);
        if (result == srp6a::StartResult::BAD_PUBLIC_VALUE) {
            reject(RejectReason::BAD_PUBLIC_VALUE, seq, from, sink);
            answered = true;
        } else if (result == srp6a::StartResult::CHALLENGE) {
            std::memcpy(a_, message + 1, GROUP_BYTES);
            std::memcpy(b_, b, GROUP_BYTES);
            uint8_t challenge[PAKE_CHALLENGE_BYTES];
            std::memcpy(challenge, srp_.salt(), SALT_BYTES);
            std::memcpy(challenge + SALT_BYTES, b, GROUP_BYTES);
            answer(Kind::PAKE_CHALLENGE, seq, challenge, sizeof(challenge), from, sink);
            answered = true;
        }
        // INTERNAL_ERROR: esp_srp.c could not allocate. The request is dropped, L stays, and the
        // Console's retransmission tries again.
    }
    if (answered) {
        // Keep the newest PAKE_STARTS_PER_RATE_WINDOW times.
        if (starts_recorded_ < PAKE_STARTS_PER_RATE_WINDOW) {
            start_times_ms_[starts_recorded_] = now_ms;
            starts_recorded_ = starts_recorded_ + 1;
        } else {
            for (std::size_t index = 1; index < PAKE_STARTS_PER_RATE_WINDOW; ++index) {
                start_times_ms_[index - 1] = start_times_ms_[index];
            }
            start_times_ms_[PAKE_STARTS_PER_RATE_WINDOW - 1] = now_ms;
        }
    }
}

void BootstrapDevice::handle_proof(uint16_t seq, const link::Address& from, uint64_t now_ms,
                                   FrameSink& sink) {
    if (state_ == DeviceState::CONFIRMED || !srp_.attempt_open()) {
        reject(RejectReason::BAD_STATE, seq, from, sink);
        return;
    }

    const uint8_t* message = reassembler_.message();
    const std::size_t length = reassembler_.message_length();
    srp6a::ProofResult result = srp6a::ProofResult::WRONG_PROOF;
    uint8_t m2[PROOF_BYTES] = {};
    uint8_t srp_key[SRP_KEY_BYTES] = {};
    if (length >= PROOF_BYTES) {
        result = srp_.finish_attempt(message, m2, srp_key);
    } else {
        srp_.end_attempt();
    }

    if (result == srp6a::ProofResult::CONFIRMED) {
        Transcript transcript;
        transcript.session_id = session_id_;
        transcript.suite = SUITE_SRP6A_3072_SHA512;
        transcript.salt = srp_.salt();
        transcript.a = a_;
        transcript.b = b_;
        transcript.m1 = message;
        transcript.m2 = m2;
        crypto::Sha256Digest th;
        transcript_hash(transcript, th);
        const bool keyed = derive_session_keys(th, srp_key, keys_, nullptr);
        crypto::secure_zero(srp_key, sizeof(srp_key));
        // The code's verifier is no longer needed once the PAKE succeeds (docs/16).
        srp_.wipe();
        if (!keyed) {
            close();
            return;
        }
        state_ = DeviceState::CONFIRMED;
        confirmed_mac_ = from;
        transaction_deadline_ms_ = now_ms + TRANSACTION_MS;
        answer(Kind::PAKE_CONFIRM, seq, m2, sizeof(m2), from, sink);
        return;
    }
    crypto::secure_zero(srp_key, sizeof(srp_key));
    if (result == srp6a::ProofResult::INTERNAL_ERROR) {
        // The attempt has ended; the retransmission is answered BAD_STATE and the Console
        // starts again. No attempt is counted.
        return;
    }

    failed_proofs_ = static_cast<uint8_t>(failed_proofs_ + 1);
    if (failed_proofs_ >= MAX_FAILED_PROOFS) {
        reject(RejectReason::LOCKED_OUT, seq, from, sink);
        srp_.wipe();
        keys_.wipe();
        state_ = DeviceState::LOCKED_OUT;
        return;
    }
    reject(RejectReason::WRONG_PROOF, seq, from, sink);
}

void BootstrapDevice::handle_sealed(uint16_t seq, const link::Address& from, FrameSink& sink) {
    if (state_ != DeviceState::CONFIRMED) {
        reject(RejectReason::BAD_STATE, seq, from, sink);
        return;
    }

    std::size_t inner_length = 0;
    if (!open_record(keys_.console_to_device, Direction::CONSOLE_TO_DEVICE, seq, reassembler_.aad(),
                     reassembler_.message(), reassembler_.message_length(), inner_, inner_length)) {
        return;
    }

    std::size_t response_length = 0;
    if (inner_length == 0) {
        response_inner_[0] = static_cast<uint8_t>(InnerType::ERROR);
        response_inner_[1] = static_cast<uint8_t>(InnerError::EMPTY_INNER);
        response_inner_[2] = 0;
        response_length = 3;
    } else if (inner_[0] == static_cast<uint8_t>(InnerType::PRODUCT_RECORD) ||
               inner_[0] == static_cast<uint8_t>(InnerType::E2E_ENVELOPE)) {
        response_length = handler_.handle_inner(inner_, inner_length, response_inner_, MAX_INNER_BYTES);
        if (response_length > MAX_INNER_BYTES) {
            response_length = 0;
        }
    } else {
        response_inner_[0] = static_cast<uint8_t>(InnerType::ERROR);
        response_inner_[1] = static_cast<uint8_t>(InnerError::UNSUPPORTED_INNER_TYPE);
        response_inner_[2] = 0;
        response_length = 3;
    }
    crypto::secure_zero(inner_, inner_length);
    if (response_length == 0) {
        return;
    }

    // Sealed in place: the ciphertext overwrites the inner message, and the tag follows it.
    uint8_t aad[HEADER_BYTES];
    write_header(aad, Kind::SEALED, session_id_, seq, 0, 1);
    const std::size_t sealed_length =
        seal_record(keys_.device_to_console, Direction::DEVICE_TO_CONSOLE, seq, aad, response_inner_,
                    response_length, response_inner_, sizeof(response_inner_));
    if (sealed_length == 0) {
        crypto::secure_zero(response_inner_, sizeof(response_inner_));
        return;
    }
    answer(Kind::SEALED, seq, response_inner_, sealed_length, from, sink);
    crypto::secure_zero(response_inner_, sealed_length);
}

void BootstrapDevice::reject(RejectReason reason, uint16_t seq, const link::Address& to,
                             FrameSink& sink) {
    const uint8_t body[PAKE_REJECT_BYTES] = {static_cast<uint8_t>(reason),
                                             static_cast<uint8_t>(MAX_FAILED_PROOFS - failed_proofs_)};
    answer(Kind::PAKE_REJECT, seq, body, sizeof(body), to, sink);
}

void BootstrapDevice::answer(Kind kind, uint16_t seq, const uint8_t* message, std::size_t length,
                             const link::Address& to, FrameSink& sink) {
    std::memcpy(answer_, message, length);
    answer_length_ = length;
    answer_kind_ = kind;
    last_seq_ = seq;
    send_answer(to, sink);
}

void BootstrapDevice::send_answer(const link::Address& to, FrameSink& sink) {
    const std::size_t total = fragment_count(answer_length_);
    uint8_t frame[MAX_FRAME_BYTES];
    for (std::size_t index = 0; index < total; ++index) {
        const std::size_t frame_length = write_fragment(frame, sizeof(frame), answer_kind_, session_id_,
                                                        last_seq_, answer_, answer_length_, index);
        if (frame_length > 0) {
            sink.send_frame(to, frame, frame_length);
        }
    }
}

}  // namespace bootstrap
}  // namespace obduck
