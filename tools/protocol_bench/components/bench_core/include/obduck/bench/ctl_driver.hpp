#pragma once

// What a `ctl` command does on the board that receives it: which requests go to the other
// board, when, and what each answer must say (rollout/execution/01-ctl-transport.md section
// 1.6). The responder's side is ctl_dispatch's; this is the asking side.
//
//   ctl status <count> <hz>   GetStatus at that rate, from this board's own device ID (rule 12),
//                             each with a fresh request ID, and the zero boot nonce until a
//                             StatusReport has given the current one.
//   ctl echo <bytes> <count>  Echo, at most ten a second, so the responder's bucket of ten
//                             tokens, one back per 100 ms (D-079), never runs dry. Byte i of
//                             echo n's payload is echo_byte(n, i), so the answer is checked
//                             without keeping what was sent.
//   ctl mutate                GetStatus for the boot nonce, the project revision, the streaming
//                             flag and state_revision; a well-formed SetStreaming asking for the
//                             opposite of what the Hub reported; then GetStatus again. A radio
//                             peer has no mutation authority (D-048): the answer must be exactly
//                             PERMISSION_DENIED and nothing may have moved.
//
// RECORDS. Every stream this side opens prints one CTL_OPEN when it opens and one CTL_END when
// it ends, with the drop and keys labels in force when it opened, so bench.py can prove that
// every stream ends exactly once. A CTL_END says:
//
//   GetStatus  app=OK and check=1 when a StatusReport names the expected project, Hub and boot
//              nonce; a CommandResult's status and check=0 when the Hub refused; app=- check=0
//              for an answer that does not read as one; app=- check=- for no answer.
//   Echo       check=1 when the sequence and every payload byte came back; app is always -.
//   Mutation   app=the CommandResult's status, check=1 when the GetStatus after it reports the
//              same streaming flag and state_revision as the one before. Its CTL_END waits for
//              that GetStatus, so it follows that stream's records; its `us` is still its own.
//
// ONE STREAM AT A TIME. A run opens its next request only once the last has ended, so a slow
// or failing stream delays the next rather than piling streams up behind it: the rate is a
// ceiling. The transport allows two per peer and direction; a bench run is not testing that.
// It also holds a peer to 8 streams in any 2 s, about 4 a second (D-109), so a faster run waits
// for it: `ctl status 600 20` takes about 150 s, and echo runs about 4 a second, not 10.
//
// THREADS. The task that owns the transport. Call poll() before RadioRunner::run_once() in each
// cycle, so a request opened here leaves in that cycle's CtlTransport::poll(). The completion
// handler runs inside the transport, on the same task.
//
// ALLOCATION. None: the request, the echo payload and the decoded answers live in this object.

#include "obduck/beacon/beacon.hpp"
#include "obduck/bench/command.hpp"
#include "obduck/bench/records.hpp"
#include "obduck/boot_identity/boot_identity.hpp"
#include "obduck/ctl_dispatch/client.hpp"
#include "obduck/ctl_transport/ctl_transport.hpp"
#include "obduck/pair_keys/pair_keys.hpp"

#include "control.pb.h"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace bench {

// D-079's echo bucket refills one token per 100 ms; opening no faster keeps it full.
constexpr uint64_t ECHO_INTERVAL_US = 100000;

// Byte `index` of echo `sequence`'s payload.
uint8_t echo_byte(uint32_t sequence, std::size_t index);

struct CtlDriverConfig {
    // This board's device ID: every CommandRequest's sender_id (rule 12).
    boot_identity::SenderId own_device_id = {};
    // The other board's logical address.
    uint8_t peer_address = 0;
    // What a StatusReport must name to pass its check. On the bench, the corpus identity and
    // IDENTITY_STATUS_BOOT_NONCE, the boot nonce role A's CommandTarget and StatusBeacon share.
    beacon::ProjectId expected_project_id = {};
    pair_keys::DeviceId expected_hub_device_id = {};
    boot_identity::BootNonce expected_boot_nonce = {};
    // The first request ID. A board starts from a random one, so a restart does not reuse IDs.
    uint32_t first_request_id = 1;
};

enum class StartStatus : uint8_t {
    STARTED = 0,
    // A run is already going.
    BUSY = 1,
    INVALID_ARGUMENT = 2
};

const char* start_status_name(StartStatus status);

struct CtlDriverCounters {
    uint32_t runs = 0;
    uint32_t opened = 0;
    uint32_t ended = 0;
    uint32_t completed = 0;
    // The transport had no free slot, or held the peer to its open bound: the request waits
    // for the next cycle.
    uint32_t open_waits = 0;
    // The transport refused a request outright, or it would not build: the run stops.
    uint32_t runs_abandoned = 0;
    // A mutation whose first GetStatus brought no StatusReport, so nothing was sent to mutate.
    uint32_t mutations_skipped = 0;
};

class CtlDriver {
public:
    CtlDriver(ctl_transport::CtlTransport& transport, ctl_dispatch::CtlClient& client,
              RecordSink& sink);

    CtlDriver(const CtlDriver& other) = delete;
    CtlDriver& operator=(const CtlDriver& other) = delete;

    // Identity and expectations. Forgets the boot nonce a StatusReport gave.
    void configure(const CtlDriverConfig& config);

    // The labels a stream's records carry, as they stand when it opens.
    void set_drop_ppm(uint32_t ppm) {
        drop_ppm_ = ppm;
    }

    void set_keys(KeysLabel keys) {
        keys_ = keys;
    }

    StartStatus start_status(uint32_t count, uint32_t hz, uint64_t now_us);
    StartStatus start_echo(uint32_t bytes, uint32_t count, uint64_t now_us);
    StartStatus start_mutate(uint64_t now_us);

    // Opens the run's next request when it is due. Sends nothing: CtlTransport::poll() does.
    void poll(uint64_t now_us);

    bool busy() const {
        return run_ != Run::IDLE;
    }

    // True once a StatusReport has given the boot nonce GetStatus now presents.
    bool knows_boot_nonce() const {
        return have_nonce_;
    }

    const CtlDriverCounters& counters() const {
        return counters_;
    }

private:
    enum class Run : uint8_t { IDLE = 0, STATUS = 1, ECHO = 2, MUTATE = 3 };
    enum class Step : uint8_t { STATUS_BEFORE = 0, COMMAND = 1, STATUS_AFTER = 2 };

    // What the Hub reported, for the mutation's before and after.
    struct Reported {
        bool valid = false;
        bool streaming = false;
        uint32_t state_revision = 0;
        uint32_t project_revision = 0;
    };

    static void on_complete(void* context, const ctl_transport::Completion& completion);
    void complete(const ctl_transport::Completion& completion);

    void open_next(uint64_t now_us);
    std::size_t build_request(CtlKind& kind_out, uint32_t& id_out, uint16_t& bytes_out);
    uint32_t next_request_id();
    void judge_status(const ctl_transport::Completion& completion, CtlFields& fields);
    void judge_echo(const ctl_transport::Completion& completion, CtlFields& fields);
    void judge_mutation(const ctl_transport::Completion& completion, CtlFields& fields);
    void advance_mutation(int64_t now_us);
    void emit(RecordKind kind, int64_t time_us, const CtlFields& fields);
    void stop_run();

    ctl_transport::CtlTransport& transport_;
    ctl_dispatch::CtlClient& client_;
    RecordSink& sink_;
    CtlDriverConfig config_;
    uint32_t drop_ppm_ = 0;
    KeysLabel keys_ = KeysLabel::GOOD;

    Run run_ = Run::IDLE;
    uint32_t remaining_ = 0;
    uint64_t interval_us_ = 0;
    uint64_t next_open_us_ = 0;
    uint16_t echo_bytes_ = 0;
    uint32_t next_request_id_ = 1;
    uint32_t next_sequence_ = 1;

    // The stream in flight: its records' fields, and the ID its answer must carry.
    bool in_flight_ = false;
    CtlFields stream_;
    uint32_t stream_request_id_ = 0;

    bool have_nonce_ = false;
    boot_identity::BootNonce nonce_ = {};
    Reported last_report_;

    Step step_ = Step::STATUS_BEFORE;
    Reported before_;
    boot_identity::BootNonce mutation_nonce_ = {};
    CtlFields mutation_end_;
    bool mutation_answer_bad_ = false;

    CtlDriverCounters counters_;

    uint8_t message_[ctl_transport::MAX_MESSAGE_BYTES] = {};
    uint8_t payload_[MAX_ECHO_PAYLOAD_BYTES] = {};
    obduck_ctl_CommandRequest command_ = obduck_ctl_CommandRequest_init_zero;
    ctl_dispatch::CommandAnswer answer_;
    obduck_ctl_EchoResponse echo_ = obduck_ctl_EchoResponse_init_zero;
};

}  // namespace bench
}  // namespace obduck
