#pragma once

// The bench's console commands: one line each, typed on a board's USB-Serial-JTAG port or
// sent by `bench.py send`. Parsing is here so it is host-tested; the firmware only acts.
//
//   rate <hz>                   A: RT rate, 1 to 100 (the bench runs 20, 50 and 60)
//   shape <name>                A: telemetry, zero, one, eight, sixteen, sixteen3, worst, max
//   stream on|off               A: RT on or off; beacons continue either way
//   fault <mode> [every]        A: none, drop, corrupt, duplicate, replay, stale, foreign
//   bench [iterations]          both: the codec and protected-packet microbenchmarks
//   vectors                     both: run the committed vector corpus again
//   heap [seconds]              both: trace every allocation for a window, 1 to 3600 s
//   scan                        both: a Wi-Fi scan, access points per channel
//   sweep                       both: the channel pre-screen (A hops and sends, B dwells)
//   reset-after-persist         both: restart; the next boot persists its epoch, then
//                               restarts again before sending anything
//   reboot                      both: restart now
//   status                      both: print a stat record now
//   mark <token>                both: echo the token in a `mark` record. bench.py's capture
//                               sends one on opening the port and keeps nothing before the
//                               echo: the port holds what the board printed while unread
//   ctl status <count> <hz>     both: GetStatus requests to the other board over ctl
//   ctl echo <bytes> <count>    both: Echo requests, payload 0 to 1024 bytes, at most 10 a
//                               second (D-079's bucket)
//   ctl mutate                  both: GetStatus for the nonce, then a well-formed SetStreaming
//                               that must be refused PERMISSION_DENIED with nothing changed
//   ctl lmk good|bad            both: re-add the peer with its own LMK or a wrong one
//   ctl pmk good|bad            both: restart ESP-NOW's PMK as ESPNOW_PMK or another value
//   ctl unpeer                  both: remove the native encrypted peer, keep the session's
//   ctl drop <ppm>              both: lose this share of received ctl frames, 0 to 1000000
//   help

#include "obduck/bench/bench.hpp"
#include "obduck/bench/fault_link.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace bench {

enum class CommandKind : uint8_t {
    RATE,
    SHAPE,
    STREAM,
    FAULT,
    BENCH,
    HEAP,
    VECTORS,
    SCAN,
    SWEEP,
    RESET_AFTER_PERSIST,
    REBOOT,
    STATUS,
    HELP,
    MARK,
    CTL_STATUS,
    CTL_ECHO,
    CTL_MUTATE,
    CTL_LMK,
    CTL_PMK,
    CTL_UNPEER,
    CTL_DROP
};

// `mark`'s token: 1 to 16 letters and digits, so its echo is one `token=` word.
constexpr std::size_t MAX_MARK_TOKEN_CHARS = 16;

struct Command {
    CommandKind kind = CommandKind::HELP;
    // RATE: hertz. FAULT: every Nth frame. BENCH: iterations. HEAP: seconds.
    // CTL_STATUS: requests. CTL_ECHO: payload bytes. CTL_DROP: parts per million.
    uint32_t number = 0;
    // CTL_STATUS: hertz. CTL_ECHO: requests.
    uint32_t second = 0;
    // STREAM: on. CTL_LMK and CTL_PMK: good.
    bool enabled = false;
    Shape shape = Shape::TELEMETRY;
    FaultMode fault = FaultMode::NONE;
    // FAULT foreign: another project's frames, from a second session.
    bool foreign = false;
    // MARK: the token, NUL-terminated.
    char token[MAX_MARK_TOKEN_CHARS + 1] = {};
};

enum class ParseResult : uint8_t { OK = 0, EMPTY = 1, UNKNOWN_COMMAND = 2, BAD_ARGUMENT = 3 };

const char* parse_result_name(ParseResult result);

constexpr uint32_t MIN_RATE_HZ = 1;
constexpr uint32_t MAX_RATE_HZ = 100;
constexpr uint32_t DEFAULT_FAULT_EVERY = 10;
constexpr uint32_t DEFAULT_BENCH_ITERATIONS = 1000;
constexpr uint32_t DEFAULT_HEAP_SECONDS = 10;
constexpr uint32_t MAX_HEAP_SECONDS = 3600;
constexpr uint32_t MAX_CTL_REQUESTS = 10000;
constexpr uint32_t MAX_CTL_STATUS_HZ = 20;
constexpr uint32_t MAX_ECHO_PAYLOAD_BYTES = 1024;
constexpr uint32_t MAX_CTL_DROP_PPM = 1000000;

ParseResult parse_command(const char* line, Command& command_out);

}  // namespace bench
}  // namespace obduck
