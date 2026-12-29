// VibeZoo native -- zero-dependency hashing/encoding helpers.
// Self-contained SHA-256 (no crypt32), hex, Base64, UUIDv4.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace vibezoo::crypto {

// SHA-256 digest (32 bytes) of a byte buffer, streamed via Sha256Ctx or one-shot.
class Sha256Ctx {
public:
    Sha256Ctx();
    void update(const std::uint8_t* data, std::size_t len);
    // Finalizes and returns the 32-byte digest. Resets the context.
    std::vector<std::uint8_t> finalize();

private:
    std::uint32_t state_[8];
    std::uint64_t total_bytes_ = 0;
    std::uint8_t block_[64];
    std::size_t block_len_ = 0;
};

std::vector<std::uint8_t> sha256(const std::uint8_t* data, std::size_t len);
std::vector<std::uint8_t> sha256(std::string_view data);

// Lowercase hex encoding (digest -> 64-char string etc.).
std::string hex_encode(const std::uint8_t* data, std::size_t len);
std::string hex_encode(std::string_view data);

// Standard Base64 with '=' padding.
std::string base64_encode(const std::uint8_t* data, std::size_t len);
std::string base64_encode(std::string_view data);

// Decodes standard Base64 (whitespace-tolerant, with or without '=' padding;
// any non-alphabet character or data after the padding run fails the decode).
// Returns an empty vector on invalid input.
std::vector<std::uint8_t> base64_decode(std::string_view text);

// Cryptographically secure random bytes from the OS CSPRNG
// (BCryptGenRandom on Windows, arc4random_buf/getrandom/urandom on POSIX).
// Returns true on success.
bool random_bytes(std::uint8_t* out, std::size_t len);

// Lowercase hex string representing `byte_len` CSPRNG bytes (2 * byte_len chars).
std::string random_hex(std::size_t byte_len);

// RFC 4122 UUIDv4 (random, version 4 + variant bits set), 36 chars with dashes.
std::string uuid4();

// 8 lowercase hex chars, used for ErrorRegistry entry ids.
std::string random_hex8();

}  // namespace vibezoo::crypto
