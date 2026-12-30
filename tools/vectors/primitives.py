"""Standard-library primitives shared by the V1 vector generators.

Nothing here imports a third-party package. The generators build every vector byte from the
specification with these functions, and `tools/tests/test_v1_vectors.py` recomputes the same
bytes with `cryptography` and `hashlib`, so a vector is checked by two implementations that share
no code. ChaCha20-Poly1305 is written out from RFC 8439 for that reason, and `self_test()`
anchors it on the RFC's own section 2.8.2 example before any vector is written.

SRP6a follows ESP-IDF v5.5.5 `esp_srp.c`, byte for byte, including the two quirks
`14-wire-format.md` makes normative: M1 hashes B without leading zero bytes, and K hashes S
without them.
"""

import hashlib
import hmac
import json
import os
import struct
import sys

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TESTVECTORS_DIR = os.path.join(REPO_ROOT, "schema", "testvectors")


# ---------------------------------------------------------------------------------------------
# Hashes, HMAC and HKDF (RFC 5869)
# ---------------------------------------------------------------------------------------------

def sha256(data):
    return hashlib.sha256(data).digest()


def sha512(data):
    return hashlib.sha512(data).digest()


def hmac_sha256(key, data):
    return hmac.new(key, data, hashlib.sha256).digest()


def hkdf_extract(salt, ikm):
    return hmac_sha256(salt, ikm)


def hkdf_expand(prk, info, length):
    output = b""
    block = b""
    counter = 1
    while len(output) < length:
        block = hmac_sha256(prk, block + info + bytes([counter]))
        output += block
        counter += 1
    return output[:length]


def label(text):
    """An OBDuck KDF label: the exact ASCII bytes followed by one 0x00 delimiter."""
    return text.encode("ascii") + b"\x00"


# ---------------------------------------------------------------------------------------------
# ChaCha20-Poly1305 (RFC 8439), written out so the generator shares nothing with the checker
# ---------------------------------------------------------------------------------------------

def _rotl32(value, count):
    return ((value << count) & 0xFFFFFFFF) | (value >> (32 - count))


def _quarter_round(state, a, b, c, d):
    state[a] = (state[a] + state[b]) & 0xFFFFFFFF
    state[d] = _rotl32(state[d] ^ state[a], 16)
    state[c] = (state[c] + state[d]) & 0xFFFFFFFF
    state[b] = _rotl32(state[b] ^ state[c], 12)
    state[a] = (state[a] + state[b]) & 0xFFFFFFFF
    state[d] = _rotl32(state[d] ^ state[a], 8)
    state[c] = (state[c] + state[d]) & 0xFFFFFFFF
    state[b] = _rotl32(state[b] ^ state[c], 7)


def chacha20_block(key, counter, nonce):
    constants = (0x61707865, 0x3320646E, 0x79622D32, 0x6B206574)
    state = list(constants) + list(struct.unpack("<8I", key)) + [counter] + list(struct.unpack("<3I", nonce))
    working = list(state)
    for _ in range(10):
        _quarter_round(working, 0, 4, 8, 12)
        _quarter_round(working, 1, 5, 9, 13)
        _quarter_round(working, 2, 6, 10, 14)
        _quarter_round(working, 3, 7, 11, 15)
        _quarter_round(working, 0, 5, 10, 15)
        _quarter_round(working, 1, 6, 11, 12)
        _quarter_round(working, 2, 7, 8, 13)
        _quarter_round(working, 3, 4, 9, 14)
    return struct.pack("<16I", *[(working[i] + state[i]) & 0xFFFFFFFF for i in range(16)])


def chacha20_xor(key, counter, nonce, data):
    output = bytearray()
    for offset in range(0, len(data), 64):
        stream = chacha20_block(key, counter + offset // 64, nonce)
        chunk = data[offset:offset + 64]
        output.extend(byte ^ stream[index] for index, byte in enumerate(chunk))
    return bytes(output)


def poly1305_mac(key, message):
    r = int.from_bytes(key[:16], "little") & 0x0FFFFFFC0FFFFFFC0FFFFFFC0FFFFFFF
    s = int.from_bytes(key[16:32], "little")
    prime = (1 << 130) - 5
    accumulator = 0
    for offset in range(0, len(message), 16):
        block = message[offset:offset + 16] + b"\x01"
        accumulator = ((accumulator + int.from_bytes(block, "little")) * r) % prime
    return ((accumulator + s) & ((1 << 128) - 1)).to_bytes(16, "little")


def _pad16(data):
    return b"\x00" * ((16 - len(data) % 16) % 16)


def aead_seal(key, nonce, aad, plaintext):
    """ChaCha20-Poly1305: returns ciphertext || 16-byte tag."""
    one_time_key = chacha20_block(key, 0, nonce)[:32]
    ciphertext = chacha20_xor(key, 1, nonce, plaintext)
    mac_data = aad + _pad16(aad) + ciphertext + _pad16(ciphertext)
    mac_data += struct.pack("<QQ", len(aad), len(ciphertext))
    return ciphertext + poly1305_mac(one_time_key, mac_data)


def aead_open(key, nonce, aad, sealed):
    """Returns the plaintext, or None when the tag does not verify."""
    if len(sealed) < 16:
        return None
    ciphertext, tag = sealed[:-16], sealed[-16:]
    one_time_key = chacha20_block(key, 0, nonce)[:32]
    mac_data = aad + _pad16(aad) + ciphertext + _pad16(ciphertext)
    mac_data += struct.pack("<QQ", len(aad), len(ciphertext))
    if not hmac.compare_digest(poly1305_mac(one_time_key, mac_data), tag):
        return None
    return chacha20_xor(key, 1, nonce, ciphertext)


RFC8439_2_8_2 = {
    "key": bytes(range(0x80, 0xA0)),
    "nonce": bytes.fromhex("070000004041424344454647"),
    "aad": bytes.fromhex("50515253c0c1c2c3c4c5c6c7"),
    "plaintext": (b"Ladies and Gentlemen of the class of '99: If I could offer you only one tip for "
                  b"the future, sunscreen would be it."),
    "tag": bytes.fromhex("1ae10b594f09e26a7e902ecbd0600691"),
}


def self_test():
    """Refuse to write any vector unless the hand-written AEAD reproduces RFC 8439 2.8.2."""
    case = RFC8439_2_8_2
    sealed = aead_seal(case["key"], case["nonce"], case["aad"], case["plaintext"])
    if sealed[-16:] != case["tag"]:
        raise SystemExit("primitives.py: ChaCha20-Poly1305 does not reproduce RFC 8439 section 2.8.2")
    if aead_open(case["key"], case["nonce"], case["aad"], sealed) != case["plaintext"]:
        raise SystemExit("primitives.py: ChaCha20-Poly1305 does not open its own RFC 8439 output")


# ---------------------------------------------------------------------------------------------
# SRP6a as ESP-IDF v5.5.5 esp_srp.c computes it
# ---------------------------------------------------------------------------------------------

# RFC 5054 Appendix A, the 3072-bit group. esp_srp.c's N_3072 holds the same bytes.
SRP_N_HEX = (
    "FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD129024E088A67CC74020BBEA63B139B22514A08798E34"
    "04DDEF9519B3CD3A431B302B0A6DF25F14374FE1356D6D51C245E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6"
    "F406B7EDEE386BFB5A899FA5AE9F24117C4B1FE649286651ECE45B3DC2007CB8A163BF0598DA48361C55D39A6916"
    "3FA8FD24CF5F83655D23DCA3AD961C62F356208552BB9ED529077096966D670C354E4ABC9804F1746C08CA18217C"
    "32905E462E36CE3BE39E772C180E86039B2783A2EC07A28FB5C55DF06F4C52C9DE2BCBF6955817183995497CEA95"
    "6AE515D2261898FA051015728E5A8AAAC42DAD33170D04507A33A85521ABDF1CBA64ECFB850458DBEF0A8AEA7157"
    "5D060C7DB3970F85A6E1E4C7ABF5AE8CDB0933D71E8C94E04A25619DCEE3D2261AD2EE6BF12FFA06D98A0864D876"
    "02733EC86A64521F2B18177B200CBBE117577A615D6C770988C0BAD946E208E24FA074E5AB3143DB5BFCE0FD108E"
    "4B82D120A93AD2CAFFFFFFFFFFFFFFFF"
)
SRP_N = int(SRP_N_HEX, 16)
SRP_G = 5
SRP_LEN = 384


def i2b(value, length=None):
    """Big-endian bytes; minimal length when `length` is None (zero encodes as no bytes)."""
    if length is None:
        length = (value.bit_length() + 7) // 8
    return value.to_bytes(length, "big")


def b2i(data):
    return int.from_bytes(data, "big")


def pad(data):
    return b"\x00" * (SRP_LEN - len(data)) + data


def srp_k():
    return b2i(sha512(i2b(SRP_N) + pad(i2b(SRP_G))))


def srp_x(identity, password, salt):
    inner = sha512(identity + b":" + password)
    return b2i(sha512(salt + inner))


def srp_verifier(identity, password, salt):
    return pow(SRP_G, srp_x(identity, password, salt), SRP_N)


def srp_server_public(verifier, b):
    return (srp_k() * verifier + pow(SRP_G, b, SRP_N)) % SRP_N


def srp_client_public(a):
    return pow(SRP_G, a, SRP_N)


def srp_u(a_bytes, b_bytes):
    return b2i(sha512(pad(a_bytes) + pad(b_bytes)))


def srp_server_secret(a_value, verifier, u, b):
    return pow(a_value * pow(verifier, u, SRP_N) % SRP_N, b, SRP_N)


def srp_client_secret(b_value, x, a, u):
    base = (b_value - srp_k() * pow(SRP_G, x, SRP_N)) % SRP_N
    return pow(base, a + u * x, SRP_N)


def srp_session_key(secret):
    """K = H(S_min): esp_srp.c hashes S at its minimal big-endian length."""
    return sha512(i2b(secret))


def srp_m1(identity, salt, a_bytes, b_min, session_key):
    """M1 = H((H(N) xor H(PAD(g))) || H(I) || salt || A || B_min || K)."""
    hash_n = sha512(i2b(SRP_N))
    hash_g = sha512(pad(i2b(SRP_G)))
    xor = bytes(x ^ y for x, y in zip(hash_n, hash_g))
    return sha512(xor + sha512(identity) + salt + a_bytes + b_min + session_key)


def srp_m2(a_bytes, m1, session_key):
    return sha512(a_bytes + m1 + session_key)


# ---------------------------------------------------------------------------------------------
# Protocol Buffers, encoded by hand in the canonical form 14-wire-format.md requires: fields
# in ascending number order, each once, default values omitted, and a set message field (an
# oneof member included) always emitted, even when empty.
# ---------------------------------------------------------------------------------------------

def pb_varint(value):
    if value < 0:
        raise ValueError("negative varint")
    out = bytearray()
    while True:
        byte = value & 0x7F
        value >>= 7
        if value:
            out.append(byte | 0x80)
        else:
            out.append(byte)
            return bytes(out)


def pb_uint(number, value):
    return b"" if value == 0 else pb_varint(number << 3) + pb_varint(value)


def pb_bool(number, value):
    return pb_uint(number, 1 if value else 0)


def pb_bytes(number, value):
    if not value:
        return b""
    return pb_varint((number << 3) | 2) + pb_varint(len(value)) + value


def pb_message(number, encoded):
    """A set message field: emitted even when its encoding is empty."""
    return pb_varint((number << 3) | 2) + pb_varint(len(encoded)) + encoded


def text_bytes(value):
    """protoc text-format string literal for raw bytes, octal escapes as protoc prints them."""
    out = []
    for byte in value:
        if byte in (0x22, 0x27, 0x5C) or byte < 0x20 or byte > 0x7E:
            out.append("\\{0:03o}".format(byte))
        else:
            out.append(chr(byte))
    return '"' + "".join(out) + '"'


# ---------------------------------------------------------------------------------------------
# Writing and checking vector files
# ---------------------------------------------------------------------------------------------

def render(document):
    return json.dumps(document, indent=2, ensure_ascii=False) + "\n"


def write_or_check(file_name, document, check):
    """Write `document` to schema/testvectors/<file_name>, or with `check` compare only.

    Returns 0 on success, 1 when `check` finds the committed file different or missing.
    """
    path = os.path.join(TESTVECTORS_DIR, file_name)
    text = render(document)
    if check:
        try:
            with open(path, "r", encoding="utf-8") as handle:
                committed = handle.read()
        except OSError:
            print("FAIL: {0} is missing; run the generator without --check".format(path))
            return 1
        if committed != text:
            committed_lines = committed.splitlines()
            generated_lines = text.splitlines()
            for index, (left, right) in enumerate(zip(committed_lines, generated_lines)):
                if left != right:
                    print("FAIL: {0} line {1} differs from the generator".format(file_name, index + 1))
                    print("  committed: {0}".format(left[:160]))
                    print("  generated: {0}".format(right[:160]))
                    break
            else:
                print("FAIL: {0} differs from the generator in length".format(file_name))
            return 1
        print("OK: {0} matches its generator".format(file_name))
        return 0
    with open(path, "w", encoding="utf-8") as handle:
        handle.write(text)
    print("wrote {0}".format(os.path.relpath(path, REPO_ROOT)))
    return 0


def main_for(build, file_names, argv):
    """Shared command line: `build()` returns {file_name: document}."""
    import argparse

    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true", help="compare with the committed files; write nothing")
    arguments = parser.parse_args(argv)
    self_test()
    documents = build()
    if sorted(documents) != sorted(file_names):
        raise SystemExit("generator built {0}, expected {1}".format(sorted(documents), sorted(file_names)))
    status = 0
    for name in file_names:
        status |= write_or_check(name, documents[name], arguments.check)
    return status


def hexs(data):
    return data.hex()


def die(message):
    sys.stderr.write(message + "\n")
    raise SystemExit(2)


# ---------------------------------------------------------------------------------------------
# Detail codes: docs/17's registry numbers for the names the V1 vectors use. Codes 28 to 39
# are D-097's twelve names in the order it lists them; 38 is registered and never sent (D-098).
# tools/tests/test_v1_vectors.py checks these against docs/17's table and usb_authority_v1.json.
# ---------------------------------------------------------------------------------------------

V1_DETAIL_CODES = {
    "NONE": 0,
    "NOT_IMPLEMENTED_IN_THIS_BUILD": 4,
    "MALFORMED_PAYLOAD": 6,
    "WRONG_TARGET": 7,
    "ROLLBACK_REVISION": 9,
    "TRANSACTION_MISMATCH": 13,
    "INVALID_IDENTIFIER": 21,
    "UNKNOWN_MESSAGE_TYPE": 22,
    "BUNDLE_CONTENT_INVALID": 23,
    "ENVELOPE_AUTH_FAILED": 28,
    "CHALLENGE_UNKNOWN": 29,
    "CHALLENGE_EXPIRED": 30,
    "DEADLINE_EXPIRED": 31,
    "DEADLINE_TOO_FAR": 32,
    "STATE_REVISION_MISMATCH": 33,
    "REVISION_CONFLICT": 34,
    "TRANSACTION_CONFLICT": 35,
    "MEMBER_CONFLICT": 36,
    "BASE_CONFIGURATION_MISMATCH": 37,
    "ALREADY_APPLIED": 38,
    "JOIN_PROOF_INVALID": 39,
}

# D-097's twelve names, appended to the registry as codes 28 to 39.
V1_APPENDED_DETAILS = [name for name, code in V1_DETAIL_CODES.items() if code >= 28]


def detail_code(name):
    """The registry number of a detail name. ALREADY_APPLIED is never sent (D-098)."""
    if name == "ALREADY_APPLIED":
        die("ALREADY_APPLIED is registered and never sent: an already-applied answer is OK / NONE (D-098)")
    return V1_DETAIL_CODES[name]
