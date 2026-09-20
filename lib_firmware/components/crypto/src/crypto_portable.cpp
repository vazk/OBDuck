// Portable backend for obduck::crypto.
//
// Self-contained SHA-256 (FIPS 180-4), HMAC-SHA256 (RFC 2104), HKDF (RFC 5869) and
// ChaCha20-Poly1305 (RFC 8439), with no third-party dependency.
//
// D-057 selects mbedTLS, so this is NOT what ships and not the default backend. It is kept
// selectable, and kept passing, as the cross-check: two independent implementations agreeing
// on the same published known-answer vectors is the only check here that can catch a vector
// and an implementation being wrong together. Build it with
// -DOBDUCK_CRYPTO_BACKEND=portable.
//
// This is standard-algorithm code, not new cryptography, and it is anchored externally: the
// component's tests run the published RFC 8439 section 2.8.2 AEAD vector, the RFC 4231
// HMAC vectors and the RFC 5869 HKDF vectors before any OBDuck-specific vector. If those
// fail, this file is wrong. See the component README for what this backend is and is not.
//
// Nothing here allocates. Every state structure is a fixed struct on the caller's stack.

#include "obduck/crypto/crypto.hpp"

#include <cstring>

namespace obduck {
namespace crypto {
namespace {

uint32_t load_be32(const uint8_t* source) {
    return (static_cast<uint32_t>(source[0]) << 24) | (static_cast<uint32_t>(source[1]) << 16) |
           (static_cast<uint32_t>(source[2]) << 8) | static_cast<uint32_t>(source[3]);
}

void store_be32(uint8_t* destination, uint32_t value) {
    destination[0] = static_cast<uint8_t>(value >> 24);
    destination[1] = static_cast<uint8_t>(value >> 16);
    destination[2] = static_cast<uint8_t>(value >> 8);
    destination[3] = static_cast<uint8_t>(value);
}

uint32_t load_le32(const uint8_t* source) {
    return static_cast<uint32_t>(source[0]) | (static_cast<uint32_t>(source[1]) << 8) |
           (static_cast<uint32_t>(source[2]) << 16) | (static_cast<uint32_t>(source[3]) << 24);
}

void store_le32(uint8_t* destination, uint32_t value) {
    destination[0] = static_cast<uint8_t>(value);
    destination[1] = static_cast<uint8_t>(value >> 8);
    destination[2] = static_cast<uint8_t>(value >> 16);
    destination[3] = static_cast<uint8_t>(value >> 24);
}

void store_le64(uint8_t* destination, uint64_t value) {
    for (std::size_t index = 0; index < 8; index = index + 1) {
        destination[index] = static_cast<uint8_t>(value >> (8 * index));
    }
}

uint32_t rotate_right32(uint32_t value, unsigned int bits) {
    return (value >> bits) | (value << (32 - bits));
}

uint32_t rotate_left32(uint32_t value, unsigned int bits) {
    return (value << bits) | (value >> (32 - bits));
}

// ---------------------------------------------------------------------------------------
// SHA-256 (FIPS 180-4)
// ---------------------------------------------------------------------------------------

const uint32_t SHA256_ROUND_CONSTANTS[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u,
    0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu,
    0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu,
    0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
    0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u,
    0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u,
    0xc67178f2u};

struct Sha256State {
    uint32_t state[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                         0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    uint64_t total_length = 0;
    std::size_t buffered = 0;
    uint8_t buffer[SHA256_BLOCK_BYTES] = {};
};

void sha256_compress(Sha256State& state, const uint8_t* block) {
    uint32_t schedule[64] = {};

    for (std::size_t index = 0; index < 16; index = index + 1) {
        schedule[index] = load_be32(block + (index * 4));
    }
    for (std::size_t index = 16; index < 64; index = index + 1) {
        const uint32_t previous_15 = schedule[index - 15];
        const uint32_t previous_2 = schedule[index - 2];
        const uint32_t sigma0 = rotate_right32(previous_15, 7) ^ rotate_right32(previous_15, 18) ^
                                (previous_15 >> 3);
        const uint32_t sigma1 = rotate_right32(previous_2, 17) ^ rotate_right32(previous_2, 19) ^
                                (previous_2 >> 10);
        schedule[index] = schedule[index - 16] + sigma0 + schedule[index - 7] + sigma1;
    }

    uint32_t a = state.state[0];
    uint32_t b = state.state[1];
    uint32_t c = state.state[2];
    uint32_t d = state.state[3];
    uint32_t e = state.state[4];
    uint32_t f = state.state[5];
    uint32_t g = state.state[6];
    uint32_t h = state.state[7];

    for (std::size_t index = 0; index < 64; index = index + 1) {
        const uint32_t big_sigma1 =
            rotate_right32(e, 6) ^ rotate_right32(e, 11) ^ rotate_right32(e, 25);
        const uint32_t choose = (e & f) ^ ((~e) & g);
        const uint32_t temp1 = h + big_sigma1 + choose + SHA256_ROUND_CONSTANTS[index] +
                               schedule[index];
        const uint32_t big_sigma0 =
            rotate_right32(a, 2) ^ rotate_right32(a, 13) ^ rotate_right32(a, 22);
        const uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t temp2 = big_sigma0 + majority;

        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    state.state[0] = state.state[0] + a;
    state.state[1] = state.state[1] + b;
    state.state[2] = state.state[2] + c;
    state.state[3] = state.state[3] + d;
    state.state[4] = state.state[4] + e;
    state.state[5] = state.state[5] + f;
    state.state[6] = state.state[6] + g;
    state.state[7] = state.state[7] + h;
}

void sha256_update(Sha256State& state, const uint8_t* data, std::size_t length) {
    state.total_length = state.total_length + static_cast<uint64_t>(length);

    std::size_t offset = 0;
    if (state.buffered > 0) {
        const std::size_t wanted = SHA256_BLOCK_BYTES - state.buffered;
        const std::size_t taken = (length < wanted) ? length : wanted;
        std::memcpy(state.buffer + state.buffered, data, taken);
        state.buffered = state.buffered + taken;
        offset = taken;

        if (state.buffered < SHA256_BLOCK_BYTES) {
            return;
        }
        sha256_compress(state, state.buffer);
        state.buffered = 0;
    }

    while ((length - offset) >= SHA256_BLOCK_BYTES) {
        sha256_compress(state, data + offset);
        offset = offset + SHA256_BLOCK_BYTES;
    }

    const std::size_t remaining = length - offset;
    if (remaining > 0) {
        std::memcpy(state.buffer, data + offset, remaining);
        state.buffered = remaining;
    }
}

void sha256_finish(Sha256State& state, Sha256Digest& digest_out) {
    const uint64_t bit_length = state.total_length * 8;

    uint8_t padding[SHA256_BLOCK_BYTES * 2] = {};
    padding[0] = 0x80;

    const std::size_t remainder = static_cast<std::size_t>(state.total_length % SHA256_BLOCK_BYTES);
    const std::size_t pad_length = (remainder < 56) ? (56 - remainder) : (120 - remainder);
    sha256_update(state, padding, pad_length);

    uint8_t length_block[8] = {};
    for (std::size_t index = 0; index < 8; index = index + 1) {
        length_block[index] = static_cast<uint8_t>(bit_length >> (56 - (8 * index)));
    }
    sha256_update(state, length_block, sizeof(length_block));

    for (std::size_t index = 0; index < 8; index = index + 1) {
        store_be32(digest_out.data() + (index * 4), state.state[index]);
    }
}

// ---------------------------------------------------------------------------------------
// HMAC-SHA256 (RFC 2104), streaming so HKDF-Expand needs no scratch buffer
// ---------------------------------------------------------------------------------------

struct HmacSha256State {
    Sha256State inner;
    uint8_t outer_pad[SHA256_BLOCK_BYTES] = {};
};

void hmac_init(HmacSha256State& state, const uint8_t* key, std::size_t key_length) {
    uint8_t padded_key[SHA256_BLOCK_BYTES] = {};

    if (key_length > SHA256_BLOCK_BYTES) {
        Sha256State shortening_state;
        if (key_length > 0) {
            sha256_update(shortening_state, key, key_length);
        }
        Sha256Digest shortened = {};
        sha256_finish(shortening_state, shortened);
        std::memcpy(padded_key, shortened.data(), shortened.size());
        secure_zero(shortened.data(), shortened.size());
        secure_zero(&shortening_state, sizeof(shortening_state));
    } else if (key_length > 0) {
        std::memcpy(padded_key, key, key_length);
    }

    uint8_t inner_pad[SHA256_BLOCK_BYTES] = {};
    for (std::size_t index = 0; index < SHA256_BLOCK_BYTES; index = index + 1) {
        inner_pad[index] = static_cast<uint8_t>(padded_key[index] ^ 0x36);
        state.outer_pad[index] = static_cast<uint8_t>(padded_key[index] ^ 0x5c);
    }

    state.inner = Sha256State();
    sha256_update(state.inner, inner_pad, sizeof(inner_pad));

    secure_zero(padded_key, sizeof(padded_key));
    secure_zero(inner_pad, sizeof(inner_pad));
}

void hmac_update(HmacSha256State& state, const uint8_t* data, std::size_t length) {
    if (length > 0) {
        sha256_update(state.inner, data, length);
    }
}

void hmac_finish(HmacSha256State& state, Sha256Digest& mac_out) {
    Sha256Digest inner_digest = {};
    sha256_finish(state.inner, inner_digest);

    Sha256State outer_state;
    sha256_update(outer_state, state.outer_pad, sizeof(state.outer_pad));
    sha256_update(outer_state, inner_digest.data(), inner_digest.size());
    sha256_finish(outer_state, mac_out);

    secure_zero(inner_digest.data(), inner_digest.size());
    secure_zero(&outer_state, sizeof(outer_state));
}

// ---------------------------------------------------------------------------------------
// ChaCha20 (RFC 8439 section 2.3)
// ---------------------------------------------------------------------------------------

void chacha20_quarter_round(uint32_t& a, uint32_t& b, uint32_t& c, uint32_t& d) {
    a = a + b;
    d = rotate_left32(d ^ a, 16);
    c = c + d;
    b = rotate_left32(b ^ c, 12);
    a = a + b;
    d = rotate_left32(d ^ a, 8);
    c = c + d;
    b = rotate_left32(b ^ c, 7);
}

void chacha20_block(const AeadKey& key, uint32_t counter, const AeadNonce& nonce,
                    uint8_t block_out[64]) {
    uint32_t initial[16] = {};
    initial[0] = 0x61707865u;
    initial[1] = 0x3320646eu;
    initial[2] = 0x79622d32u;
    initial[3] = 0x6b206574u;
    for (std::size_t index = 0; index < 8; index = index + 1) {
        initial[4 + index] = load_le32(key.data() + (index * 4));
    }
    initial[12] = counter;
    for (std::size_t index = 0; index < 3; index = index + 1) {
        initial[13 + index] = load_le32(nonce.data() + (index * 4));
    }

    uint32_t working[16] = {};
    std::memcpy(working, initial, sizeof(working));

    for (std::size_t round = 0; round < 10; round = round + 1) {
        chacha20_quarter_round(working[0], working[4], working[8], working[12]);
        chacha20_quarter_round(working[1], working[5], working[9], working[13]);
        chacha20_quarter_round(working[2], working[6], working[10], working[14]);
        chacha20_quarter_round(working[3], working[7], working[11], working[15]);
        chacha20_quarter_round(working[0], working[5], working[10], working[15]);
        chacha20_quarter_round(working[1], working[6], working[11], working[12]);
        chacha20_quarter_round(working[2], working[7], working[8], working[13]);
        chacha20_quarter_round(working[3], working[4], working[9], working[14]);
    }

    for (std::size_t index = 0; index < 16; index = index + 1) {
        store_le32(block_out + (index * 4), working[index] + initial[index]);
    }
}

void chacha20_xor(const AeadKey& key, uint32_t initial_counter, const AeadNonce& nonce,
                  const uint8_t* input, std::size_t length, uint8_t* output) {
    uint8_t keystream[64] = {};
    std::size_t offset = 0;
    uint32_t counter = initial_counter;

    while (offset < length) {
        chacha20_block(key, counter, nonce, keystream);
        counter = counter + 1;

        const std::size_t remaining = length - offset;
        const std::size_t chunk = (remaining < 64) ? remaining : 64;
        for (std::size_t index = 0; index < chunk; index = index + 1) {
            output[offset + index] = static_cast<uint8_t>(input[offset + index] ^ keystream[index]);
        }
        offset = offset + chunk;
    }

    secure_zero(keystream, sizeof(keystream));
}

// ---------------------------------------------------------------------------------------
// Poly1305 (RFC 8439 section 2.5), 26-bit limb form so it stays 32-bit friendly
// ---------------------------------------------------------------------------------------

struct Poly1305State {
    uint32_t r[5] = {};
    uint32_t h[5] = {};
    uint32_t pad[4] = {};
    std::size_t buffered = 0;
    uint8_t buffer[16] = {};
};

void poly1305_init(Poly1305State& state, const uint8_t one_time_key[32]) {
    state.r[0] = load_le32(one_time_key + 0) & 0x03ffffffu;
    state.r[1] = (load_le32(one_time_key + 3) >> 2) & 0x03ffff03u;
    state.r[2] = (load_le32(one_time_key + 6) >> 4) & 0x03ffc0ffu;
    state.r[3] = (load_le32(one_time_key + 9) >> 6) & 0x03f03fffu;
    state.r[4] = (load_le32(one_time_key + 12) >> 8) & 0x000fffffu;

    for (std::size_t index = 0; index < 4; index = index + 1) {
        state.pad[index] = load_le32(one_time_key + 16 + (index * 4));
    }
}

void poly1305_blocks(Poly1305State& state, const uint8_t* data, std::size_t length,
                     bool is_final_block) {
    const uint32_t high_bit = is_final_block ? 0u : (1u << 24);

    const uint32_t r0 = state.r[0];
    const uint32_t r1 = state.r[1];
    const uint32_t r2 = state.r[2];
    const uint32_t r3 = state.r[3];
    const uint32_t r4 = state.r[4];

    const uint32_t s1 = r1 * 5;
    const uint32_t s2 = r2 * 5;
    const uint32_t s3 = r3 * 5;
    const uint32_t s4 = r4 * 5;

    uint32_t h0 = state.h[0];
    uint32_t h1 = state.h[1];
    uint32_t h2 = state.h[2];
    uint32_t h3 = state.h[3];
    uint32_t h4 = state.h[4];

    std::size_t offset = 0;
    while ((length - offset) >= 16) {
        const uint32_t t0 = load_le32(data + offset + 0);
        const uint32_t t1 = load_le32(data + offset + 4);
        const uint32_t t2 = load_le32(data + offset + 8);
        const uint32_t t3 = load_le32(data + offset + 12);

        h0 = h0 + (t0 & 0x03ffffffu);
        h1 = h1 + (((t0 >> 26) | (t1 << 6)) & 0x03ffffffu);
        h2 = h2 + (((t1 >> 20) | (t2 << 12)) & 0x03ffffffu);
        h3 = h3 + (((t2 >> 14) | (t3 << 18)) & 0x03ffffffu);
        h4 = h4 + ((t3 >> 8) | high_bit);

        uint64_t d0 = (static_cast<uint64_t>(h0) * r0) + (static_cast<uint64_t>(h1) * s4) +
                      (static_cast<uint64_t>(h2) * s3) + (static_cast<uint64_t>(h3) * s2) +
                      (static_cast<uint64_t>(h4) * s1);
        uint64_t d1 = (static_cast<uint64_t>(h0) * r1) + (static_cast<uint64_t>(h1) * r0) +
                      (static_cast<uint64_t>(h2) * s4) + (static_cast<uint64_t>(h3) * s3) +
                      (static_cast<uint64_t>(h4) * s2);
        uint64_t d2 = (static_cast<uint64_t>(h0) * r2) + (static_cast<uint64_t>(h1) * r1) +
                      (static_cast<uint64_t>(h2) * r0) + (static_cast<uint64_t>(h3) * s4) +
                      (static_cast<uint64_t>(h4) * s3);
        uint64_t d3 = (static_cast<uint64_t>(h0) * r3) + (static_cast<uint64_t>(h1) * r2) +
                      (static_cast<uint64_t>(h2) * r1) + (static_cast<uint64_t>(h3) * r0) +
                      (static_cast<uint64_t>(h4) * s4);
        uint64_t d4 = (static_cast<uint64_t>(h0) * r4) + (static_cast<uint64_t>(h1) * r3) +
                      (static_cast<uint64_t>(h2) * r2) + (static_cast<uint64_t>(h3) * r1) +
                      (static_cast<uint64_t>(h4) * r0);

        uint32_t carry = static_cast<uint32_t>(d0 >> 26);
        h0 = static_cast<uint32_t>(d0) & 0x03ffffffu;
        d1 = d1 + carry;
        carry = static_cast<uint32_t>(d1 >> 26);
        h1 = static_cast<uint32_t>(d1) & 0x03ffffffu;
        d2 = d2 + carry;
        carry = static_cast<uint32_t>(d2 >> 26);
        h2 = static_cast<uint32_t>(d2) & 0x03ffffffu;
        d3 = d3 + carry;
        carry = static_cast<uint32_t>(d3 >> 26);
        h3 = static_cast<uint32_t>(d3) & 0x03ffffffu;
        d4 = d4 + carry;
        carry = static_cast<uint32_t>(d4 >> 26);
        h4 = static_cast<uint32_t>(d4) & 0x03ffffffu;
        h0 = h0 + (carry * 5);
        carry = h0 >> 26;
        h0 = h0 & 0x03ffffffu;
        h1 = h1 + carry;

        offset = offset + 16;
    }

    state.h[0] = h0;
    state.h[1] = h1;
    state.h[2] = h2;
    state.h[3] = h3;
    state.h[4] = h4;
}

void poly1305_update(Poly1305State& state, const uint8_t* data, std::size_t length) {
    std::size_t offset = 0;

    if (state.buffered > 0) {
        const std::size_t wanted = 16 - state.buffered;
        const std::size_t taken = (length < wanted) ? length : wanted;
        std::memcpy(state.buffer + state.buffered, data, taken);
        state.buffered = state.buffered + taken;
        offset = taken;

        if (state.buffered < 16) {
            return;
        }
        poly1305_blocks(state, state.buffer, 16, false);
        state.buffered = 0;
    }

    const std::size_t whole = ((length - offset) / 16) * 16;
    if (whole > 0) {
        poly1305_blocks(state, data + offset, whole, false);
        offset = offset + whole;
    }

    const std::size_t remaining = length - offset;
    if (remaining > 0) {
        std::memcpy(state.buffer, data + offset, remaining);
        state.buffered = remaining;
    }
}

void poly1305_finish(Poly1305State& state, uint8_t tag_out[16]) {
    if (state.buffered > 0) {
        state.buffer[state.buffered] = 1;
        for (std::size_t index = state.buffered + 1; index < 16; index = index + 1) {
            state.buffer[index] = 0;
        }
        poly1305_blocks(state, state.buffer, 16, true);
    }

    uint32_t h0 = state.h[0];
    uint32_t h1 = state.h[1];
    uint32_t h2 = state.h[2];
    uint32_t h3 = state.h[3];
    uint32_t h4 = state.h[4];

    uint32_t carry = h1 >> 26;
    h1 = h1 & 0x03ffffffu;
    h2 = h2 + carry;
    carry = h2 >> 26;
    h2 = h2 & 0x03ffffffu;
    h3 = h3 + carry;
    carry = h3 >> 26;
    h3 = h3 & 0x03ffffffu;
    h4 = h4 + carry;
    carry = h4 >> 26;
    h4 = h4 & 0x03ffffffu;
    h0 = h0 + (carry * 5);
    carry = h0 >> 26;
    h0 = h0 & 0x03ffffffu;
    h1 = h1 + carry;

    // g = h + 5, and the top carry tells us whether h >= 2^130 - 5.
    uint32_t g0 = h0 + 5;
    carry = g0 >> 26;
    g0 = g0 & 0x03ffffffu;
    uint32_t g1 = h1 + carry;
    carry = g1 >> 26;
    g1 = g1 & 0x03ffffffu;
    uint32_t g2 = h2 + carry;
    carry = g2 >> 26;
    g2 = g2 & 0x03ffffffu;
    uint32_t g3 = h3 + carry;
    carry = g3 >> 26;
    g3 = g3 & 0x03ffffffu;
    const uint32_t g4 = h4 + carry - (1u << 26);

    uint32_t mask = (g4 >> 31) - 1;  // all ones when g4 did not borrow, so select g
    g0 = g0 & mask;
    g1 = g1 & mask;
    g2 = g2 & mask;
    g3 = g3 & mask;
    const uint32_t masked_g4 = g4 & mask;
    mask = ~mask;
    h0 = (h0 & mask) | g0;
    h1 = (h1 & mask) | g1;
    h2 = (h2 & mask) | g2;
    h3 = (h3 & mask) | g3;
    h4 = (h4 & mask) | masked_g4;

    // Collapse the 26-bit limbs into four 32-bit words, then add the saved pad.
    const uint32_t f0 = (h0 | (h1 << 26)) & 0xffffffffu;
    const uint32_t f1 = ((h1 >> 6) | (h2 << 20)) & 0xffffffffu;
    const uint32_t f2 = ((h2 >> 12) | (h3 << 14)) & 0xffffffffu;
    const uint32_t f3 = ((h3 >> 18) | (h4 << 8)) & 0xffffffffu;

    uint64_t sum = static_cast<uint64_t>(f0) + state.pad[0];
    store_le32(tag_out + 0, static_cast<uint32_t>(sum));
    sum = static_cast<uint64_t>(f1) + state.pad[1] + (sum >> 32);
    store_le32(tag_out + 4, static_cast<uint32_t>(sum));
    sum = static_cast<uint64_t>(f2) + state.pad[2] + (sum >> 32);
    store_le32(tag_out + 8, static_cast<uint32_t>(sum));
    sum = static_cast<uint64_t>(f3) + state.pad[3] + (sum >> 32);
    store_le32(tag_out + 12, static_cast<uint32_t>(sum));
}

// RFC 8439 section 2.8.1: the MAC covers aad || pad16 || ciphertext || pad16 || lengths.
void aead_compute_tag(const AeadKey& key, const AeadNonce& nonce, const uint8_t* aad,
                      std::size_t aad_length, const uint8_t* ciphertext,
                      std::size_t ciphertext_length, uint8_t tag_out[AEAD_TAG_BYTES]) {
    uint8_t one_time_key_block[64] = {};
    chacha20_block(key, 0, nonce, one_time_key_block);

    Poly1305State state;
    poly1305_init(state, one_time_key_block);

    const uint8_t zero_padding[16] = {};

    if (aad_length > 0) {
        poly1305_update(state, aad, aad_length);
        const std::size_t remainder = aad_length % 16;
        if (remainder != 0) {
            poly1305_update(state, zero_padding, 16 - remainder);
        }
    }

    if (ciphertext_length > 0) {
        poly1305_update(state, ciphertext, ciphertext_length);
        const std::size_t remainder = ciphertext_length % 16;
        if (remainder != 0) {
            poly1305_update(state, zero_padding, 16 - remainder);
        }
    }

    uint8_t lengths[16] = {};
    store_le64(lengths + 0, static_cast<uint64_t>(aad_length));
    store_le64(lengths + 8, static_cast<uint64_t>(ciphertext_length));
    poly1305_update(state, lengths, sizeof(lengths));

    poly1305_finish(state, tag_out);

    secure_zero(one_time_key_block, sizeof(one_time_key_block));
    secure_zero(&state, sizeof(state));
}

}  // namespace

const char* backend_name() {
    return "portable";
}

void sha256(const uint8_t* data, std::size_t length, Sha256Digest& digest_out) {
    Sha256State state;
    if (length > 0) {
        sha256_update(state, data, length);
    }
    sha256_finish(state, digest_out);
    secure_zero(&state, sizeof(state));
}

void hmac_sha256(const uint8_t* key, std::size_t key_length, const uint8_t* data,
                 std::size_t data_length, Sha256Digest& mac_out) {
    HmacSha256State state;
    hmac_init(state, key, key_length);
    hmac_update(state, data, data_length);
    hmac_finish(state, mac_out);
    secure_zero(&state, sizeof(state));
}

void hkdf_extract(const uint8_t* salt, std::size_t salt_length, const uint8_t* ikm,
                  std::size_t ikm_length, Sha256Digest& prk_out) {
    hmac_sha256(salt, salt_length, ikm, ikm_length, prk_out);
}

bool hkdf_expand(const Sha256Digest& prk, const uint8_t* info, std::size_t info_length,
                 uint8_t* output, std::size_t output_length) {
    if (output == nullptr || output_length == 0 || output_length > HKDF_MAX_OUTPUT_BYTES) {
        return false;
    }
    if (info == nullptr && info_length > 0) {
        return false;
    }

    Sha256Digest block = {};
    std::size_t produced = 0;
    uint8_t counter = 1;

    while (produced < output_length) {
        // T(n) = HMAC(PRK, T(n-1) || info || n). T(0) is the empty string.
        HmacSha256State mac_state;
        hmac_init(mac_state, prk.data(), prk.size());
        if (counter > 1) {
            hmac_update(mac_state, block.data(), block.size());
        }
        hmac_update(mac_state, info, info_length);
        hmac_update(mac_state, &counter, 1);
        hmac_finish(mac_state, block);
        secure_zero(&mac_state, sizeof(mac_state));

        const std::size_t remaining = output_length - produced;
        const std::size_t chunk = (remaining < block.size()) ? remaining : block.size();
        std::memcpy(output + produced, block.data(), chunk);
        produced = produced + chunk;
        counter = static_cast<uint8_t>(counter + 1);
    }

    secure_zero(block.data(), block.size());
    return true;
}

bool aead_seal(const AeadKey& key, const AeadNonce& nonce, const uint8_t* aad,
               std::size_t aad_length, const uint8_t* plaintext, std::size_t plaintext_length,
               uint8_t* ciphertext_out, uint8_t* tag_out) {
    if (tag_out == nullptr) {
        return false;
    }
    if (aad == nullptr && aad_length > 0) {
        return false;
    }
    if (plaintext_length > 0 && (plaintext == nullptr || ciphertext_out == nullptr)) {
        return false;
    }

    if (plaintext_length > 0) {
        chacha20_xor(key, 1, nonce, plaintext, plaintext_length, ciphertext_out);
    }
    aead_compute_tag(key, nonce, aad, aad_length, ciphertext_out, plaintext_length, tag_out);
    return true;
}

bool aead_open(const AeadKey& key, const AeadNonce& nonce, const uint8_t* aad,
               std::size_t aad_length, const uint8_t* ciphertext, std::size_t ciphertext_length,
               const uint8_t* tag, uint8_t* plaintext_out) {
    if (tag == nullptr) {
        return false;
    }
    if (aad == nullptr && aad_length > 0) {
        return false;
    }
    if (ciphertext_length > 0 && (ciphertext == nullptr || plaintext_out == nullptr)) {
        return false;
    }

    uint8_t expected_tag[AEAD_TAG_BYTES] = {};
    aead_compute_tag(key, nonce, aad, aad_length, ciphertext, ciphertext_length, expected_tag);

    if (!constant_time_equal(expected_tag, tag, AEAD_TAG_BYTES)) {
        secure_zero(expected_tag, sizeof(expected_tag));
        return false;
    }
    secure_zero(expected_tag, sizeof(expected_tag));

    // Only after the tag verifies. A caller must never see unauthenticated plaintext.
    if (ciphertext_length > 0) {
        chacha20_xor(key, 1, nonce, ciphertext, ciphertext_length, plaintext_out);
    }
    return true;
}

bool constant_time_equal(const uint8_t* left, const uint8_t* right, std::size_t length) {
    if (left == nullptr || right == nullptr) {
        return false;
    }

    uint8_t difference = 0;
    for (std::size_t index = 0; index < length; index = index + 1) {
        difference = static_cast<uint8_t>(difference | (left[index] ^ right[index]));
    }
    return difference == 0;
}

void secure_zero(void* data, std::size_t length) {
    if (data == nullptr || length == 0) {
        return;
    }

    // volatile so the store is an observable side effect the optimiser may not remove.
    volatile uint8_t* cursor = static_cast<volatile uint8_t*>(data);
    for (std::size_t index = 0; index < length; index = index + 1) {
        cursor[index] = 0;
    }
}

}  // namespace crypto
}  // namespace obduck
