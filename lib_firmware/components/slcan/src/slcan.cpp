#include "obduck/slcan/slcan.hpp"

namespace obduck {
namespace slcan {

namespace {

constexpr uint8_t SLCAN_LF = 0x0A;
constexpr std::size_t STANDARD_ID_DIGITS = 3;
constexpr std::size_t EXTENDED_ID_DIGITS = 8;

const char HEX_DIGITS[] = "0123456789ABCDEF";

bool hex_value(uint8_t character, uint8_t& value_out) {
    if (character >= '0' && character <= '9') {
        value_out = static_cast<uint8_t>(character - '0');
        return true;
    }
    if (character >= 'A' && character <= 'F') {
        value_out = static_cast<uint8_t>(character - 'A' + 10);
        return true;
    }
    if (character >= 'a' && character <= 'f') {
        value_out = static_cast<uint8_t>(character - 'a' + 10);
        return true;
    }
    return false;
}

bool parse_hex(const uint8_t* digits, std::size_t count, uint32_t& value_out) {
    uint32_t value = 0;
    for (std::size_t index = 0; index < count; index = index + 1) {
        uint8_t nibble = 0;
        if (!hex_value(digits[index], nibble)) {
            return false;
        }
        value = (value << 4) | nibble;
    }
    value_out = value;
    return true;
}

std::size_t put_hex(uint32_t value, std::size_t digits, uint8_t* out) {
    for (std::size_t index = 0; index < digits; index = index + 1) {
        const std::size_t shift = (digits - 1 - index) * 4;
        out[index] = static_cast<uint8_t>(HEX_DIGITS[(value >> shift) & 0x0F]);
    }
    return digits;
}

// Parses `t`, `T`, `r` and `R`. The whole command must be consumed: trailing characters are
// a malformed command, not padding.
bool parse_transmit(const uint8_t* command, std::size_t length, can::Frame& frame_out) {
    const uint8_t kind = command[0];
    can::Frame frame;
    frame.extended = (kind == 'T' || kind == 'R');
    frame.remote = (kind == 'r' || kind == 'R');

    const std::size_t id_digits = frame.extended ? EXTENDED_ID_DIGITS : STANDARD_ID_DIGITS;
    if (length < 1 + id_digits + 1) {
        return false;
    }
    if (!parse_hex(command + 1, id_digits, frame.id)) {
        return false;
    }
    uint8_t dlc = 0;
    if (!hex_value(command[1 + id_digits], dlc) || dlc > can::CAN_MAX_DATA_BYTES) {
        return false;
    }
    frame.dlc = dlc;

    const std::size_t data_digits = frame.remote ? 0 : static_cast<std::size_t>(dlc) * 2;
    if (length != 1 + id_digits + 1 + data_digits) {
        return false;
    }
    const uint8_t* data = command + 1 + id_digits + 1;
    for (std::size_t index = 0; index < data_digits / 2; index = index + 1) {
        uint32_t byte = 0;
        if (!parse_hex(data + (index * 2), 2, byte)) {
            return false;
        }
        frame.data[index] = static_cast<uint8_t>(byte);
    }
    if (!can::is_valid_frame(frame)) {
        return false;
    }
    frame_out = frame;
    return true;
}

}  // namespace

Session::Session(can::Bus& bus, const Identity& identity, WriteHandler write, void* write_context)
    : bus_(bus), identity_(identity), write_(write), write_context_(write_context) {
}

void Session::receive_bytes(const uint8_t* bytes, std::size_t length) {
    for (std::size_t index = 0; index < length; index = index + 1) {
        const uint8_t byte = bytes[index];
        if (byte == SLCAN_LF) {
            continue;
        }
        if (byte == SLCAN_CR) {
            if (discarding_) {
                discarding_ = false;
                write_bell();
            } else if (command_length_ > 0) {
                execute(command_, command_length_);
            }
            command_length_ = 0;
            continue;
        }
        if (discarding_) {
            continue;
        }
        if (command_length_ == MAX_COMMAND_BYTES) {
            discarding_ = true;
            command_length_ = 0;
            continue;
        }
        command_[command_length_] = byte;
        command_length_ = command_length_ + 1;
    }
}

void Session::deliver_frame(const can::Frame& frame, uint32_t timestamp_ms) {
    if (!bus_.is_open()) {
        return;
    }
    uint8_t line[MAX_LINE_BYTES] = {};
    const std::size_t length = format_frame(frame, timestamps_enabled_, timestamp_ms, line);
    if (length > 0) {
        write_line(line, length);
    }
}

void Session::note_receive_overrun() {
    overrun_pending_ = true;
}

void Session::execute(const uint8_t* command, std::size_t length) {
    switch (command[0]) {
        case 'S': {
            can::Bitrate bitrate = can::Bitrate::KBIT_500;
            if (length != 2 || command[1] < '0' ||
                !can::bitrate_from_index(static_cast<uint8_t>(command[1] - '0'), bitrate) ||
                !bus_.set_bitrate(bitrate)) {
                write_bell();
                return;
            }
            write_cr();
            return;
        }
        case 'O':
        case 'L': {
            if (length != 1 || bus_.open(command[0] == 'L') != can::OpenResult::OPENED) {
                write_bell();
                return;
            }
            write_cr();
            return;
        }
        case 'C': {
            if (length != 1) {
                write_bell();
                return;
            }
            bus_.close();
            write_cr();
            return;
        }
        case 't':
        case 'T':
        case 'r':
        case 'R':
            execute_transmit(command, length);
            return;
        case 'F': {
            if (length != 1 || !bus_.is_open()) {
                write_bell();
                return;
            }
            const can::ControllerStatus status = bus_.controller_status();
            uint8_t flags = 0;
            if (status.error_warning) {
                flags = static_cast<uint8_t>(flags | STATUS_ERROR_WARNING);
            }
            if (status.error_passive) {
                flags = static_cast<uint8_t>(flags | STATUS_ERROR_PASSIVE);
            }
            if (status.bus_off) {
                flags = static_cast<uint8_t>(flags | STATUS_BUS_ERROR);
            }
            if (overrun_pending_) {
                flags = static_cast<uint8_t>(flags | STATUS_DATA_OVERRUN);
                overrun_pending_ = false;
            }
            uint8_t line[4] = {'F', 0, 0, SLCAN_CR};
            put_hex(flags, 2, line + 1);
            write_line(line, sizeof(line));
            return;
        }
        case 'V': {
            if (length != 1) {
                write_bell();
                return;
            }
            uint8_t line[6] = {'V', 0, 0, 0, 0, SLCAN_CR};
            put_hex(identity_.hardware_version, 2, line + 1);
            put_hex(identity_.software_version, 2, line + 3);
            write_line(line, sizeof(line));
            return;
        }
        case 'N': {
            if (length != 1) {
                write_bell();
                return;
            }
            uint8_t line[6] = {'N', 0, 0, 0, 0, SLCAN_CR};
            put_hex(identity_.serial_number, 4, line + 1);
            write_line(line, sizeof(line));
            return;
        }
        case 'Z': {
            if (length != 2 || (command[1] != '0' && command[1] != '1')) {
                write_bell();
                return;
            }
            timestamps_enabled_ = (command[1] == '1');
            write_cr();
            return;
        }
        default:
            write_bell();
            return;
    }
}

void Session::execute_transmit(const uint8_t* command, std::size_t length) {
    can::Frame frame;
    if (!parse_transmit(command, length, frame)) {
        write_bell();
        return;
    }
    if (bus_.transmit(frame) != can::TransmitResult::QUEUED) {
        refused_transmit_count_ = refused_transmit_count_ + 1;
        write_bell();
        return;
    }
    const uint8_t line[2] = {static_cast<uint8_t>(frame.extended ? 'Z' : 'z'), SLCAN_CR};
    write_line(line, sizeof(line));
}

void Session::write_bell() {
    const uint8_t bell = SLCAN_BELL;
    write_line(&bell, 1);
}

void Session::write_cr() {
    const uint8_t cr = SLCAN_CR;
    write_line(&cr, 1);
}

void Session::write_line(const uint8_t* bytes, std::size_t length) {
    if (write_ != nullptr) {
        write_(write_context_, bytes, length);
    }
}

std::size_t format_frame(const can::Frame& frame, bool with_timestamp, uint32_t timestamp_ms,
                         uint8_t* out) {
    if (!can::is_valid_frame(frame)) {
        return 0;
    }
    std::size_t length = 0;
    if (frame.extended) {
        out[length] = static_cast<uint8_t>(frame.remote ? 'R' : 'T');
        length = length + 1;
        length = length + put_hex(frame.id, EXTENDED_ID_DIGITS, out + length);
    } else {
        out[length] = static_cast<uint8_t>(frame.remote ? 'r' : 't');
        length = length + 1;
        length = length + put_hex(frame.id, STANDARD_ID_DIGITS, out + length);
    }
    length = length + put_hex(frame.dlc, 1, out + length);
    if (!frame.remote) {
        for (std::size_t index = 0; index < frame.dlc; index = index + 1) {
            length = length + put_hex(frame.data[index], 2, out + length);
        }
    }
    if (with_timestamp) {
        length = length + put_hex(timestamp_ms % TIMESTAMP_WRAP_MS, 4, out + length);
    }
    out[length] = SLCAN_CR;
    return length + 1;
}

}  // namespace slcan
}  // namespace obduck
