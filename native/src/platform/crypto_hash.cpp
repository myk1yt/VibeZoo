// VibeZoo native -- zero-dependency SHA-256 / hex / Base64 / UUIDv4.
// Self-contained implementation; deliberately does NOT link crypt32 for hashing.
#include "crypto_hash.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <stdexcept>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#elif defined(__APPLE__)
#include <stdlib.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/random.h>
#endif
#endif

namespace vibezoo::crypto {

namespace {

constexpr std::uint32_t kRoundK[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u,
    0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u,
    0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
    0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au,
    0x5b9cca4fu, 0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

constexpr std::uint32_t rotr(std::uint32_t x, std::uint32_t n) {
    return (x >> n) | (x << (32u - n));
}

std::uint32_t read_be32(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24u) |
           (static_cast<std::uint32_t>(p[1]) << 16u) |
           (static_cast<std::uint32_t>(p[2]) << 8u) | static_cast<std::uint32_t>(p[3]);
}

void write_be64(std::uint8_t* p, std::uint64_t v) {
    for (int i = 7; i >= 0; --i) {
        p[i] = static_cast<std::uint8_t>(v & 0xFFu);
        v >>= 8u;
    }
}

void compress(std::uint32_t state[8], const std::uint8_t block[64]) {
    std::uint32_t w[64];
    for (int i = 0; i < 16; ++i) w[i] = read_be32(block + i * 4);
    for (int i = 16; i < 64; ++i) {
        const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3u);
        const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10u);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    std::uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    std::uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
    for (int i = 0; i < 64; ++i) {
        const std::uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        const std::uint32_t ch = (e & f) ^ (~e & g);
        const std::uint32_t t1 = h + s1 + ch + kRoundK[i] + w[i];
        const std::uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t t2 = s0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

std::uint64_t random_u64() {
    std::uint64_t v = 0;
    if (!random_bytes(reinterpret_cast<std::uint8_t*>(&v), sizeof(v))) {
        throw std::runtime_error("OS CSPRNG failure in random_u64");
    }
    return v;
}

}  // namespace

Sha256Ctx::Sha256Ctx()
    : state_{0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
             0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u} {}

void Sha256Ctx::update(const std::uint8_t* data, std::size_t len) {
    total_bytes_ += len;
    while (len > 0) {
        const std::size_t take = std::min(len, 64u - block_len_);
        std::memcpy(block_ + block_len_, data, take);
        block_len_ += take;
        data += take;
        len -= take;
        if (block_len_ == 64) {
            compress(state_, block_);
            block_len_ = 0;
        }
    }
}

std::vector<std::uint8_t> Sha256Ctx::finalize() {
    const std::uint64_t bit_len = total_bytes_ * 8u;
    const std::uint8_t pad0 = 0x80;
    update(&pad0, 1);
    const std::uint8_t pad = 0x00;
    while (block_len_ != 56) update(&pad, 1);
    std::uint8_t len_be[8];
    write_be64(len_be, bit_len);
    update(len_be, 8);  // ends exactly on a block boundary and compresses

    std::vector<std::uint8_t> digest(32);
    for (int i = 0; i < 8; ++i) {
        digest[i * 4 + 0] = static_cast<std::uint8_t>(state_[i] >> 24u);
        digest[i * 4 + 1] = static_cast<std::uint8_t>(state_[i] >> 16u);
        digest[i * 4 + 2] = static_cast<std::uint8_t>(state_[i] >> 8u);
        digest[i * 4 + 3] = static_cast<std::uint8_t>(state_[i]);
    }
    // reset for reuse
    *this = Sha256Ctx{};
    return digest;
}

std::vector<std::uint8_t> sha256(const std::uint8_t* data, std::size_t len) {
    Sha256Ctx ctx;
    ctx.update(data, len);
    return ctx.finalize();
}

std::vector<std::uint8_t> sha256(std::string_view data) {
    return sha256(reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
}

std::string hex_encode(const std::uint8_t* data, std::size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(len * 2, '0');
    for (std::size_t i = 0; i < len; ++i) {
        out[i * 2] = kHex[data[i] >> 4u];
        out[i * 2 + 1] = kHex[data[i] & 0x0Fu];
    }
    return out;
}

std::string hex_encode(std::string_view data) {
    return hex_encode(reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
}

std::string base64_encode(const std::uint8_t* data, std::size_t len) {
    static constexpr char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (std::size_t i = 0; i < len; i += 3) {
        const std::uint32_t b0 = data[i];
        const std::uint32_t b1 = i + 1 < len ? data[i + 1] : 0;
        const std::uint32_t b2 = i + 2 < len ? data[i + 2] : 0;
        const std::uint32_t triple = (b0 << 16u) | (b1 << 8u) | b2;
        out.push_back(kAlphabet[(triple >> 18u) & 0x3Fu]);
        out.push_back(kAlphabet[(triple >> 12u) & 0x3Fu]);
        out.push_back(i + 1 < len ? kAlphabet[(triple >> 6u) & 0x3Fu] : '=');
        out.push_back(i + 2 < len ? kAlphabet[triple & 0x3Fu] : '=');
    }
    return out;
}

std::string base64_encode(std::string_view data) {
    return base64_encode(reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
}

std::vector<std::uint8_t> base64_decode(std::string_view text) {
    static const std::int32_t kInvalid = -1;
    static const std::int32_t kPad = -2;
    std::int32_t table[256];
    for (int i = 0; i < 256; ++i) table[i] = kInvalid;
    const char* alphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (std::int32_t i = 0; i < 64; ++i) {
        table[static_cast<unsigned char>(alphabet[i])] = i;
    }
    table[static_cast<unsigned char>('=')] = kPad;

    std::vector<std::uint8_t> out;
    out.reserve(text.size() / 4 * 3 + 3);
    std::uint32_t accum = 0;
    int bits = 0;
    bool pad_seen = false;
    for (const char c : text) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') continue;
        const std::int32_t v = table[static_cast<unsigned char>(c)];
        if (v == kInvalid) return {};
        if (v == kPad) {
            pad_seen = true;
            continue;
        }
        if (pad_seen) return {};  // data after '=' run
        accum = (accum << 6u) | static_cast<std::uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<std::uint8_t>((accum >> bits) & 0xFFu));
        }
    }
    return out;
}

bool random_bytes(std::uint8_t* out, std::size_t len) {
    if (len == 0) return true;
    if (out == nullptr) return false;
#ifdef _WIN32
    constexpr std::size_t kMaxChunk = static_cast<std::size_t>(std::numeric_limits<ULONG>::max());
    std::size_t offset = 0;
    while (offset < len) {
        const ULONG chunk = static_cast<ULONG>(std::min(len - offset, kMaxChunk));
        if (::BCryptGenRandom(nullptr, out + offset, chunk, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
            return false;
        }
        offset += chunk;
    }
    return true;
#elif defined(__APPLE__)
    ::arc4random_buf(out, len);
    return true;
#else
    std::size_t offset = 0;
#if defined(__linux__)
    while (offset < len) {
        const ssize_t n = ::getrandom(out + offset, len - offset, 0);
        if (n > 0) {
            offset += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == ENOSYS) break;  // fall back to /dev/urandom
        return false;
    }
    if (offset == len) return true;
#endif
    const int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    while (offset < len) {
        const ssize_t n = ::read(fd, out + offset, len - offset);
        if (n > 0) {
            offset += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        ::close(fd);
        return false;
    }
    ::close(fd);
    return true;
#endif
}

std::string random_hex(std::size_t byte_len) {
    if (byte_len == 0) return {};
    std::vector<std::uint8_t> bytes(byte_len, 0);
    if (!random_bytes(bytes.data(), bytes.size())) {
        throw std::runtime_error("OS CSPRNG failure in random_hex");
    }
    return hex_encode(bytes.data(), bytes.size());
}

std::string uuid4() {
    std::array<std::uint8_t, 16> bytes{};
    if (!random_bytes(bytes.data(), bytes.size())) {
        throw std::runtime_error("OS CSPRNG failure in uuid4");
    }
    bytes[6] = static_cast<std::uint8_t>((bytes[6] & 0x0Fu) | 0x40u);  // version 4
    bytes[8] = static_cast<std::uint8_t>((bytes[8] & 0x3Fu) | 0x80u);  // variant 10

    const std::string hex = hex_encode(bytes.data(), bytes.size());
    std::string out;
    out.reserve(36);
    for (int i = 0; i < 32; ++i) {
        if (i == 8 || i == 12 || i == 16 || i == 20) out.push_back('-');
        out.push_back(hex[static_cast<std::size_t>(i)]);
    }
    return out;
}

std::string random_hex8() {
    const std::uint64_t r = random_u64();
    std::array<std::uint8_t, 4> bytes{};
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        bytes[i] = static_cast<std::uint8_t>((r >> (i * 8u)) & 0xFFu);
    }
    return hex_encode(bytes.data(), bytes.size());
}

}  // namespace vibezoo::crypto
