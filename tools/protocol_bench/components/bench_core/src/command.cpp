#include "obduck/bench/command.hpp"

#include <cstddef>
#include <cstring>

namespace obduck {
namespace bench {

namespace {

constexpr std::size_t MAX_WORDS = 4;
constexpr std::size_t MAX_WORD = 24;

// Splits on spaces and tabs, stopping at a line ending. A word longer than MAX_WORD is an
// error rather than a truncated word that might mean something else.
bool split(const char* line, char words[MAX_WORDS][MAX_WORD], std::size_t& count_out) {
    count_out = 0;
    std::size_t length = 0;
    bool in_word = false;
    for (const char* cursor = line;; cursor = cursor + 1) {
        const char ch = *cursor;
        const bool end = (ch == '\0' || ch == '\n' || ch == '\r');
        const bool space = (ch == ' ' || ch == '\t');
        if (end || space) {
            if (in_word) {
                words[count_out][length] = '\0';
                count_out = count_out + 1;
                in_word = false;
            }
            if (end) {
                return true;
            }
            continue;
        }
        if (!in_word) {
            if (count_out == MAX_WORDS) {
                return false;
            }
            in_word = true;
            length = 0;
        }
        if (length + 1 >= MAX_WORD) {
            return false;
        }
        words[count_out][length] = ch;
        length = length + 1;
    }
}

bool parse_number(const char* text, uint32_t& value_out) {
    if (text == nullptr || *text == '\0') {
        return false;
    }
    uint64_t value = 0;
    for (const char* cursor = text; *cursor != '\0'; cursor = cursor + 1) {
        if (*cursor < '0' || *cursor > '9') {
            return false;
        }
        value = value * 10 + static_cast<uint64_t>(*cursor - '0');
        if (value > 0xFFFFFFFFull) {
            return false;
        }
    }
    value_out = static_cast<uint32_t>(value);
    return true;
}

bool valid_token(const char* text) {
    const std::size_t length = std::strlen(text);
    if (length == 0 || length > MAX_MARK_TOKEN_CHARS) {
        return false;
    }
    for (const char* cursor = text; *cursor != '\0'; cursor = cursor + 1) {
        const char ch = *cursor;
        const bool letter = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
        if (!letter && (ch < '0' || ch > '9')) {
            return false;
        }
    }
    return true;
}

}  // namespace

const char* parse_result_name(ParseResult result) {
    switch (result) {
        case ParseResult::OK:
            return "OK";
        case ParseResult::EMPTY:
            return "EMPTY";
        case ParseResult::UNKNOWN_COMMAND:
            return "UNKNOWN_COMMAND";
        case ParseResult::BAD_ARGUMENT:
            return "BAD_ARGUMENT";
    }
    return "UNKNOWN";
}

namespace {

// `ctl <what> ...`: the pairwise commands of rollout/execution/01-ctl-transport.md section 1.6.
ParseResult parse_ctl(char words[][MAX_WORD], std::size_t count, Command& command_out) {
    if (count < 2) {
        return ParseResult::BAD_ARGUMENT;
    }
    const char* what = words[1];
    if (std::strcmp(what, "status") == 0) {
        uint32_t requests = 0;
        uint32_t hz = 0;
        if (count != 4 || !parse_number(words[2], requests) || requests == 0 ||
            requests > MAX_CTL_REQUESTS || !parse_number(words[3], hz) || hz == 0 ||
            hz > MAX_CTL_STATUS_HZ) {
            return ParseResult::BAD_ARGUMENT;
        }
        command_out.kind = CommandKind::CTL_STATUS;
        command_out.number = requests;
        command_out.second = hz;
        return ParseResult::OK;
    }
    if (std::strcmp(what, "echo") == 0) {
        uint32_t bytes = 0;
        uint32_t requests = 0;
        if (count != 4 || !parse_number(words[2], bytes) || bytes > MAX_ECHO_PAYLOAD_BYTES ||
            !parse_number(words[3], requests) || requests == 0 || requests > MAX_CTL_REQUESTS) {
            return ParseResult::BAD_ARGUMENT;
        }
        command_out.kind = CommandKind::CTL_ECHO;
        command_out.number = bytes;
        command_out.second = requests;
        return ParseResult::OK;
    }
    if (std::strcmp(what, "mutate") == 0 || std::strcmp(what, "unpeer") == 0) {
        if (count != 2) {
            return ParseResult::BAD_ARGUMENT;
        }
        command_out.kind = std::strcmp(what, "mutate") == 0 ? CommandKind::CTL_MUTATE
                                                            : CommandKind::CTL_UNPEER;
        return ParseResult::OK;
    }
    if (std::strcmp(what, "lmk") == 0 || std::strcmp(what, "pmk") == 0) {
        if (count != 3) {
            return ParseResult::BAD_ARGUMENT;
        }
        if (std::strcmp(words[2], "good") == 0) {
            command_out.enabled = true;
        } else if (std::strcmp(words[2], "bad") == 0) {
            command_out.enabled = false;
        } else {
            return ParseResult::BAD_ARGUMENT;
        }
        command_out.kind = std::strcmp(what, "lmk") == 0 ? CommandKind::CTL_LMK
                                                         : CommandKind::CTL_PMK;
        return ParseResult::OK;
    }
    if (std::strcmp(what, "drop") == 0) {
        uint32_t ppm = 0;
        if (count != 3 || !parse_number(words[2], ppm) || ppm > MAX_CTL_DROP_PPM) {
            return ParseResult::BAD_ARGUMENT;
        }
        command_out.kind = CommandKind::CTL_DROP;
        command_out.number = ppm;
        return ParseResult::OK;
    }
    return ParseResult::UNKNOWN_COMMAND;
}

}  // namespace

ParseResult parse_command(const char* line, Command& command_out) {
    command_out = Command();
    if (line == nullptr) {
        return ParseResult::EMPTY;
    }
    char words[MAX_WORDS][MAX_WORD] = {};
    std::size_t count = 0;
    if (!split(line, words, count)) {
        return ParseResult::BAD_ARGUMENT;
    }
    if (count == 0) {
        return ParseResult::EMPTY;
    }

    const char* verb = words[0];
    const char* first = (count > 1) ? words[1] : nullptr;

    struct Bare {
        const char* name;
        CommandKind kind;
    };
    const Bare bare[] = {
        {"vectors", CommandKind::VECTORS},
        {"scan", CommandKind::SCAN},
        {"sweep", CommandKind::SWEEP},
        {"reset-after-persist", CommandKind::RESET_AFTER_PERSIST},
        {"reboot", CommandKind::REBOOT},
        {"status", CommandKind::STATUS},
        {"help", CommandKind::HELP},
    };
    for (const Bare& entry : bare) {
        if (std::strcmp(verb, entry.name) == 0) {
            if (count != 1) {
                return ParseResult::BAD_ARGUMENT;
            }
            command_out.kind = entry.kind;
            return ParseResult::OK;
        }
    }

    if (std::strcmp(verb, "rate") == 0) {
        uint32_t hz = 0;
        if (count != 2 || !parse_number(first, hz) || hz < MIN_RATE_HZ || hz > MAX_RATE_HZ) {
            return ParseResult::BAD_ARGUMENT;
        }
        command_out.kind = CommandKind::RATE;
        command_out.number = hz;
        return ParseResult::OK;
    }

    if (std::strcmp(verb, "shape") == 0) {
        if (count != 2 || !shape_from_name(first, command_out.shape)) {
            return ParseResult::BAD_ARGUMENT;
        }
        command_out.kind = CommandKind::SHAPE;
        return ParseResult::OK;
    }

    if (std::strcmp(verb, "stream") == 0) {
        if (count != 2) {
            return ParseResult::BAD_ARGUMENT;
        }
        if (std::strcmp(first, "on") == 0) {
            command_out.enabled = true;
        } else if (std::strcmp(first, "off") == 0) {
            command_out.enabled = false;
        } else {
            return ParseResult::BAD_ARGUMENT;
        }
        command_out.kind = CommandKind::STREAM;
        return ParseResult::OK;
    }

    if (std::strcmp(verb, "fault") == 0) {
        if (count < 2 || count > 3) {
            return ParseResult::BAD_ARGUMENT;
        }
        if (std::strcmp(first, "foreign") == 0) {
            command_out.foreign = true;
            command_out.fault = FaultMode::NONE;
        } else if (!fault_mode_from_name(first, command_out.fault)) {
            return ParseResult::BAD_ARGUMENT;
        }
        command_out.number = DEFAULT_FAULT_EVERY;
        if (count == 3 && (!parse_number(words[2], command_out.number) || command_out.number == 0)) {
            return ParseResult::BAD_ARGUMENT;
        }
        command_out.kind = CommandKind::FAULT;
        return ParseResult::OK;
    }

    if (std::strcmp(verb, "bench") == 0) {
        command_out.number = DEFAULT_BENCH_ITERATIONS;
        if (count > 2) {
            return ParseResult::BAD_ARGUMENT;
        }
        if (count == 2 && (!parse_number(first, command_out.number) || command_out.number == 0 ||
                           command_out.number > 1000)) {
            return ParseResult::BAD_ARGUMENT;
        }
        command_out.kind = CommandKind::BENCH;
        return ParseResult::OK;
    }

    if (std::strcmp(verb, "heap") == 0) {
        command_out.number = DEFAULT_HEAP_SECONDS;
        if (count > 2) {
            return ParseResult::BAD_ARGUMENT;
        }
        if (count == 2 && (!parse_number(first, command_out.number) || command_out.number == 0 ||
                           command_out.number > MAX_HEAP_SECONDS)) {
            return ParseResult::BAD_ARGUMENT;
        }
        command_out.kind = CommandKind::HEAP;
        return ParseResult::OK;
    }

    if (std::strcmp(verb, "mark") == 0) {
        if (count != 2 || !valid_token(first)) {
            return ParseResult::BAD_ARGUMENT;
        }
        std::memcpy(command_out.token, first, std::strlen(first) + 1);
        command_out.kind = CommandKind::MARK;
        return ParseResult::OK;
    }

    if (std::strcmp(verb, "ctl") == 0) {
        return parse_ctl(words, count, command_out);
    }

    return ParseResult::UNKNOWN_COMMAND;
}

}  // namespace bench
}  // namespace obduck
