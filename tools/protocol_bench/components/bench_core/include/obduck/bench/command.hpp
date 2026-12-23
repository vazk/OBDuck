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
    MARK
};

// `mark`'s token: 1 to 16 letters and digits, so its echo is one `token=` word.
constexpr std::size_t MAX_MARK_TOKEN_CHARS = 16;

struct Command {
    CommandKind kind = CommandKind::HELP;
    // RATE: hertz. FAULT: every Nth frame. BENCH: iterations. HEAP: seconds.
    uint32_t number = 0;
    // STREAM: on.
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

ParseResult parse_command(const char* line, Command& command_out);

}  // namespace bench
}  // namespace obduck
