#pragma once

// The 12-byte cleartext NetHeader and the permanently stable bootstrap prefix.
//
// Normative: docs/14-wire-format.md section "NetHeader (12 bytes, cleartext,
// authenticated)". Every offset below is frozen.
//
//   Off  Size  Field
//   0    u8    magic     0xA7  - frozen forever
//   1    u8    major     protocol major - frozen forever
//   2    u8    minor     protocol minor
//   3    u8    dst       logical address; 0x00 = broadcast
//   4    u8    src       logical address of sender
//   5    u8    plane     0x01 RT, 0x02 CTL, 0x03 beacon
//   6    u16   epoch     sender's boot/key epoch, little-endian
//   8    u32   counter   monotonic per (src, epoch), little-endian
//
// All integers are little-endian; the specification says no byte swapping anywhere.
//
// The header travels in the clear because receivers filter on it before doing any crypto,
// and it is fully covered as AEAD associated data - authenticated, not encrypted.
//
// Bytes 0-2 are why this header is split out of the rest of the wire code. Their meaning
// never changes across any protocol version, ever, because a receiver must be able to
// decide "incompatible" without parsing anything whose format may be exactly what differs
// between the two majors. check_version_prefix() reads three bytes and nothing else; that
// is the whole point, and it is why it takes a raw pointer and length rather than a parsed
// structure.

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace wire {

constexpr uint8_t NET_MAGIC = 0xA7;

// The protocol major and minor this build speaks. Frozen by D-053 and stated normatively
// in docs/14-wire-format.md: major 1, minor 0.
//
// The two numbers are compared by different rules, and that difference is the whole point
// of having two:
//
//   major differs  -> incompatible. Refuse and report; parse nothing after byte 2.
//   minor differs  -> accept, IN EITHER DIRECTION, ignoring what is not understood.
//
// A higher minor means the sender added something backward-compatible; a lower one means
// it omits a later addition. Refusing on an unknown minor would turn every compatible
// addition into a fleet-wide flag day and collapse the two numbers back into one, so
// check_version_prefix() never looks at the minor for a verdict - it only reports it.
constexpr uint8_t PROTOCOL_MAJOR = 1;
constexpr uint8_t PROTOCOL_MINOR = 0;

constexpr std::size_t NET_HEADER_BYTES = 12;

// Bytes 0-2. A receiver reads exactly this many before deciding whether to continue.
constexpr std::size_t VERSION_PREFIX_BYTES = 3;

// Field offsets, named so nothing recomputes them.
constexpr std::size_t OFFSET_MAGIC = 0;
constexpr std::size_t OFFSET_MAJOR = 1;
constexpr std::size_t OFFSET_MINOR = 2;
constexpr std::size_t OFFSET_DST = 3;
constexpr std::size_t OFFSET_SRC = 4;
constexpr std::size_t OFFSET_PLANE = 5;
constexpr std::size_t OFFSET_EPOCH = 6;
constexpr std::size_t OFFSET_COUNTER = 8;

// Logical addresses (docs/11-addressing-and-roles.md). 0x00 is broadcast/any and 0xFF is
// reserved-invalid; the rest of the plan is roster policy, not a wire rule.
constexpr uint8_t ADDRESS_BROADCAST = 0x00;
constexpr uint8_t ADDRESS_INVALID = 0xFF;

enum class Plane : uint8_t { RT = 0x01, CTL = 0x02, BEACON = 0x03 };

bool is_known_plane(uint8_t plane);

const char* plane_name(uint8_t plane);

struct NetHeader {
    uint8_t magic = NET_MAGIC;
    uint8_t major = PROTOCOL_MAJOR;
    uint8_t minor = PROTOCOL_MINOR;
    uint8_t dst = ADDRESS_BROADCAST;
    uint8_t src = 0;
    uint8_t plane = 0;
    uint16_t epoch = 0;
    uint32_t counter = 0;
};

// What check_version_prefix() found. Each value maps to one receiver action.
//
// There is deliberately no minor-related verdict. D-053 makes a minor difference never a
// reason to refuse, so an enumerator for it would be a refusal path waiting to be wired up.
enum class VersionVerdict : uint8_t {
    // magic and major both match, whatever the minor. The rest of this specification
    // applies for that major.
    OK = 0,
    // Fewer than three bytes arrived. Not ours; drop silently.
    TOO_SHORT = 1,
    // magic wrong. Not ours; drop silently, no report.
    NOT_OURS = 2,
    // magic right, major differs. Incompatible: report which versions, refuse, and PARSE
    // NOTHING FURTHER. No handshake is attempted, because no handshake format can be
    // assumed across majors.
    INCOMPATIBLE_MAJOR = 3
};

const char* version_verdict_name(VersionVerdict verdict);

// The three bootstrap bytes, filled in whenever at least three bytes were available -
// including for INCOMPATIBLE_MAJOR, because "report which versions" needs the peer's.
struct VersionPrefix {
    uint8_t magic = 0;
    uint8_t major = 0;
    uint8_t minor = 0;
};

// Reads bytes 0, 1 and 2 and touches nothing else, ever, for any verdict.
VersionVerdict check_version_prefix(const uint8_t* data, std::size_t length,
                                    VersionPrefix& prefix_out);

enum class HeaderStatus : uint8_t {
    OK = 0,
    TOO_SHORT = 1,
    NOT_OURS = 2,
    INCOMPATIBLE_MAJOR = 3
};

const char* header_status_name(HeaderStatus status);

// Writes NET_HEADER_BYTES. The caller guarantees the space; there is no length to get
// wrong because the header is fixed width.
void serialize_net_header(const NetHeader& header, uint8_t* out);

// Runs the version gate first and returns without touching bytes 3-11 unless it passes.
// A buffer of at least NET_HEADER_BYTES is required even once the gate passes.
HeaderStatus parse_net_header(const uint8_t* data, std::size_t length, NetHeader& header_out);

}  // namespace wire
}  // namespace obduck
