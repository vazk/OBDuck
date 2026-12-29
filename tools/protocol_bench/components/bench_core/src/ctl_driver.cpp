#include "obduck/bench/ctl_driver.hpp"

#include <cstring>

namespace obduck {
namespace bench {

namespace {

constexpr uint64_t US_PER_SECOND = 1000000;

bool same_bytes(const uint8_t* bytes, pb_size_t size, const uint8_t* expected,
                std::size_t expected_size) {
    return size == expected_size && std::memcmp(bytes, expected, expected_size) == 0;
}

// A StatusCode is a u32 on the wire, and a peer may send any value; one past int32's range is
// kept as the largest, so it never prints as `-`.
int32_t app_from(obduck_ctl_StatusCode status) {
    const uint32_t raw = static_cast<uint32_t>(status);
    return raw > 0x7FFFFFFFu ? 0x7FFFFFFF : static_cast<int32_t>(raw);
}

}  // namespace

uint8_t echo_byte(uint32_t sequence, std::size_t index) {
    return static_cast<uint8_t>((sequence + 31u * static_cast<uint32_t>(index)) & 0xFFu);
}

const char* start_status_name(StartStatus status) {
    switch (status) {
        case StartStatus::STARTED:
            return "STARTED";
        case StartStatus::BUSY:
            return "BUSY";
        case StartStatus::INVALID_ARGUMENT:
            return "INVALID_ARGUMENT";
    }
    return "UNKNOWN";
}

CtlDriver::CtlDriver(ctl_transport::CtlTransport& transport, ctl_dispatch::CtlClient& client,
                     RecordSink& sink)
    : transport_(transport), client_(client), sink_(sink) {
}

void CtlDriver::configure(const CtlDriverConfig& config) {
    config_ = config;
    next_request_id_ = config.first_request_id == 0 ? 1 : config.first_request_id;
    have_nonce_ = false;
    nonce_ = boot_identity::ZERO_BOOT_NONCE;
    last_report_ = Reported();
}

StartStatus CtlDriver::start_status(uint32_t count, uint32_t hz, uint64_t now_us) {
    if (run_ != Run::IDLE) {
        return StartStatus::BUSY;
    }
    if (count == 0 || hz == 0) {
        return StartStatus::INVALID_ARGUMENT;
    }
    run_ = Run::STATUS;
    remaining_ = count;
    interval_us_ = US_PER_SECOND / hz;
    next_open_us_ = now_us;
    counters_.runs = counters_.runs + 1;
    return StartStatus::STARTED;
}

StartStatus CtlDriver::start_echo(uint32_t bytes, uint32_t count, uint64_t now_us) {
    if (run_ != Run::IDLE) {
        return StartStatus::BUSY;
    }
    if (count == 0 || bytes > MAX_ECHO_PAYLOAD_BYTES) {
        return StartStatus::INVALID_ARGUMENT;
    }
    run_ = Run::ECHO;
    remaining_ = count;
    echo_bytes_ = static_cast<uint16_t>(bytes);
    interval_us_ = ECHO_INTERVAL_US;
    next_open_us_ = now_us;
    counters_.runs = counters_.runs + 1;
    return StartStatus::STARTED;
}

StartStatus CtlDriver::start_mutate(uint64_t now_us) {
    if (run_ != Run::IDLE) {
        return StartStatus::BUSY;
    }
    run_ = Run::MUTATE;
    step_ = Step::STATUS_BEFORE;
    remaining_ = 1;
    interval_us_ = 0;
    next_open_us_ = now_us;
    before_ = Reported();
    mutation_answer_bad_ = false;
    counters_.runs = counters_.runs + 1;
    return StartStatus::STARTED;
}

void CtlDriver::poll(uint64_t now_us) {
    if (run_ == Run::IDLE || in_flight_) {
        return;
    }
    if (run_ != Run::MUTATE && remaining_ == 0) {
        stop_run();
        return;
    }
    if (now_us < next_open_us_) {
        return;
    }
    open_next(now_us);
}

uint32_t CtlDriver::next_request_id() {
    // Zero is refused (D-077), so the count steps over it when it wraps.
    const uint32_t id = next_request_id_;
    next_request_id_ = next_request_id_ + 1;
    if (next_request_id_ == 0) {
        next_request_id_ = 1;
    }
    return id;
}

std::size_t CtlDriver::build_request(CtlKind& kind_out, uint32_t& id_out, uint16_t& bytes_out) {
    bytes_out = 0;
    if (run_ == Run::ECHO) {
        kind_out = CtlKind::ECHO;
        id_out = next_sequence_;
        next_sequence_ = next_sequence_ + 1;
        for (std::size_t index = 0; index < echo_bytes_; index = index + 1) {
            payload_[index] = echo_byte(id_out, index);
        }
        bytes_out = echo_bytes_;
        return client_.build_echo(id_out, payload_, echo_bytes_, message_, sizeof(message_));
    }
    id_out = next_request_id();
    if (run_ == Run::MUTATE && step_ == Step::COMMAND) {
        // Well formed in every field a mutation needs: this board's own sender ID, a fresh
        // request ID, the boot nonce and project revision GetStatus just reported, and the
        // opposite of the streaming state it reported, so a Hub that applied it would show.
        kind_out = CtlKind::MUTATE;
        command_ = obduck_ctl_CommandRequest_init_zero;
        command_.sender_id.size = static_cast<pb_size_t>(config_.own_device_id.size());
        std::memcpy(command_.sender_id.bytes, config_.own_device_id.data(),
                    config_.own_device_id.size());
        command_.request_id = id_out;
        command_.project_revision = before_.project_revision;
        command_.boot_nonce.size = static_cast<pb_size_t>(mutation_nonce_.size());
        std::memcpy(command_.boot_nonce.bytes, mutation_nonce_.data(), mutation_nonce_.size());
        command_.which_command = obduck_ctl_CommandRequest_set_streaming_tag;
        command_.command.set_streaming.enabled = !before_.streaming;
        return client_.build_command(command_, message_, sizeof(message_));
    }
    kind_out = CtlKind::STATUS;
    return client_.build_get_status(config_.own_device_id, id_out,
                                    have_nonce_ ? nonce_ : boot_identity::ZERO_BOOT_NONCE,
                                    message_, sizeof(message_));
}

void CtlDriver::open_next(uint64_t now_us) {
    CtlKind kind = CtlKind::STATUS;
    uint32_t id = 0;
    uint16_t bytes = 0;
    const std::size_t length = build_request(kind, id, bytes);
    if (length == 0) {
        counters_.runs_abandoned = counters_.runs_abandoned + 1;
        stop_run();
        return;
    }
    uint16_t stream_id = 0;
    const ctl_transport::OpenStatus status =
        transport_.request(config_.peer_address, message_, length, false, &CtlDriver::on_complete,
                           this, now_us, &stream_id);
    if (status == ctl_transport::OpenStatus::BUSY ||
        status == ctl_transport::OpenStatus::RATE_LIMITED) {
        // Every slot is taken, by streams the other board opened, or the transport holds this
        // peer to 8 streams in 2 s (D-109): try again next cycle.
        counters_.open_waits = counters_.open_waits + 1;
        return;
    }
    if (status != ctl_transport::OpenStatus::OK) {
        counters_.runs_abandoned = counters_.runs_abandoned + 1;
        stop_run();
        return;
    }

    stream_ = CtlFields();
    stream_.peer = config_.peer_address;
    stream_.stream_id = stream_id;
    stream_.kind = kind;
    stream_.bytes = bytes;
    stream_.drop_ppm = drop_ppm_;
    stream_.keys = keys_;
    stream_request_id_ = id;
    in_flight_ = true;
    counters_.opened = counters_.opened + 1;
    if (run_ != Run::MUTATE) {
        remaining_ = remaining_ - 1;
    }
    // The rate is a ceiling: the next opens one interval after this one at the earliest.
    next_open_us_ = now_us + interval_us_;
    emit(RecordKind::CTL_OPEN, static_cast<int64_t>(now_us), stream_);
}

void CtlDriver::on_complete(void* context, const ctl_transport::Completion& completion) {
    static_cast<CtlDriver*>(context)->complete(completion);
}

void CtlDriver::complete(const ctl_transport::Completion& completion) {
    in_flight_ = false;
    CtlFields fields = stream_;
    fields.close = completion.code;
    fields.latency_us = static_cast<uint32_t>(completion.closed_at_us - completion.opened_at_us);
    fields.retransmissions = completion.retransmissions;
    counters_.ended = counters_.ended + 1;
    if (completion.code == static_cast<uint16_t>(ctl_transport::CloseCode::COMPLETE)) {
        counters_.completed = counters_.completed + 1;
    }

    const int64_t now_us = static_cast<int64_t>(completion.closed_at_us);
    switch (fields.kind) {
        case CtlKind::STATUS:
            judge_status(completion, fields);
            emit(RecordKind::CTL_END, now_us, fields);
            break;
        case CtlKind::ECHO:
            judge_echo(completion, fields);
            emit(RecordKind::CTL_END, now_us, fields);
            break;
        case CtlKind::MUTATE:
            // Its end record waits for the GetStatus that shows whether anything moved.
            judge_mutation(completion, fields);
            mutation_end_ = fields;
            break;
    }
    if (run_ == Run::MUTATE) {
        advance_mutation(now_us);
    }
}

void CtlDriver::judge_status(const ctl_transport::Completion& completion, CtlFields& fields) {
    last_report_ = Reported();
    if (completion.code != static_cast<uint16_t>(ctl_transport::CloseCode::COMPLETE)) {
        fields.app = APP_NONE;
        fields.check = CtlCheck::NONE;
        return;
    }
    if (client_.read_get_status_answer(completion.response, completion.response_length,
                                       stream_request_id_, answer_) !=
        ctl_dispatch::AnswerStatus::OK) {
        fields.app = APP_NONE;
        fields.check = CtlCheck::FAILED;
        return;
    }
    if (answer_.is_result()) {
        // A refusal answers, but it is not the StatusReport the check asks for.
        fields.app = app_from(answer_.result.status);
        fields.check = CtlCheck::FAILED;
        if (answer_.result.status == obduck_ctl_StatusCode_STATUS_CODE_WRONG_STATE) {
            // The nonce this side holds is from a boot the Hub has left; the zero nonce asks
            // for the current one.
            have_nonce_ = false;
            nonce_ = boot_identity::ZERO_BOOT_NONCE;
        }
        return;
    }

    const obduck_ctl_StatusReport& report = answer_.report;
    fields.app = app_from(obduck_ctl_StatusCode_STATUS_CODE_OK);
    const bool nonce_whole = report.boot_nonce.size == nonce_.size();
    if (nonce_whole) {
        std::memcpy(nonce_.data(), report.boot_nonce.bytes, nonce_.size());
        have_nonce_ = true;
        // The other board's boot, under the pair key: a different one is how the transport
        // learns it restarted (D-109).
        transport_.on_peer_boot_nonce(config_.peer_address, nonce_, completion.closed_at_us,
                                      completion.stream_id);
    }
    const bool matches =
        nonce_whole &&
        same_bytes(report.project_id.bytes, report.project_id.size,
                   config_.expected_project_id.data(), config_.expected_project_id.size()) &&
        same_bytes(report.hub_device_id.bytes, report.hub_device_id.size,
                   config_.expected_hub_device_id.data(), config_.expected_hub_device_id.size()) &&
        same_bytes(report.boot_nonce.bytes, report.boot_nonce.size,
                   config_.expected_boot_nonce.data(), config_.expected_boot_nonce.size());
    fields.check = matches ? CtlCheck::PASSED : CtlCheck::FAILED;
    last_report_.valid = nonce_whole;
    last_report_.streaming = report.streaming;
    last_report_.state_revision = report.state_revision;
    last_report_.project_revision = report.project_revision;
}

void CtlDriver::judge_echo(const ctl_transport::Completion& completion, CtlFields& fields) {
    fields.app = APP_NONE;
    if (completion.code != static_cast<uint16_t>(ctl_transport::CloseCode::COMPLETE)) {
        fields.check = CtlCheck::NONE;
        return;
    }
    // The sequence is the stream's: read_echo_answer() refuses another.
    bool right = client_.read_echo_answer(completion.response, completion.response_length,
                                          stream_request_id_, echo_) ==
                     ctl_dispatch::AnswerStatus::OK &&
                 echo_.payload.size == fields.bytes;
    for (std::size_t index = 0; right && index < fields.bytes; index = index + 1) {
        right = echo_.payload.bytes[index] == echo_byte(stream_request_id_, index);
    }
    fields.check = right ? CtlCheck::PASSED : CtlCheck::FAILED;
}

void CtlDriver::judge_mutation(const ctl_transport::Completion& completion, CtlFields& fields) {
    fields.app = APP_NONE;
    fields.check = CtlCheck::NONE;
    mutation_answer_bad_ = false;
    if (completion.code != static_cast<uint16_t>(ctl_transport::CloseCode::COMPLETE)) {
        return;
    }
    if (client_.read_command_answer(completion.response, completion.response_length,
                                    obduck_ctl_CommandRequest_set_streaming_tag,
                                    stream_request_id_, answer_) !=
            ctl_dispatch::AnswerStatus::OK ||
        !answer_.is_result()) {
        // An answer that is not this request's CommandResult is wrong whatever the state.
        mutation_answer_bad_ = true;
        return;
    }
    fields.app = app_from(answer_.result.status);
}

void CtlDriver::advance_mutation(int64_t now_us) {
    switch (step_) {
        case Step::STATUS_BEFORE:
            if (!last_report_.valid) {
                // No StatusReport, so no nonce or state to mutate against: nothing is sent.
                counters_.mutations_skipped = counters_.mutations_skipped + 1;
                stop_run();
                return;
            }
            before_ = last_report_;
            mutation_nonce_ = nonce_;
            step_ = Step::COMMAND;
            return;
        case Step::COMMAND:
            step_ = Step::STATUS_AFTER;
            return;
        case Step::STATUS_AFTER: {
            const bool unchanged = last_report_.valid &&
                                   last_report_.streaming == before_.streaming &&
                                   last_report_.state_revision == before_.state_revision;
            if (mutation_answer_bad_) {
                mutation_end_.check = CtlCheck::FAILED;
            } else if (!last_report_.valid) {
                // Nothing came back to compare with.
                mutation_end_.check = CtlCheck::NONE;
            } else {
                mutation_end_.check = unchanged ? CtlCheck::PASSED : CtlCheck::FAILED;
            }
            emit(RecordKind::CTL_END, now_us, mutation_end_);
            stop_run();
            return;
        }
    }
}

void CtlDriver::emit(RecordKind kind, int64_t time_us, const CtlFields& fields) {
    Record record;
    record.kind = kind;
    record.time_us = time_us;
    record.ctl = fields;
    sink_.emit(record);
}

void CtlDriver::stop_run() {
    run_ = Run::IDLE;
    remaining_ = 0;
}

}  // namespace bench
}  // namespace obduck
