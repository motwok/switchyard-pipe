// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

// Cryptography from the TLS library (SEC-5); implemented in tls/crypto_wolfssl.cpp.

#include "core/bytes.hpp"

#include <array>
#include <optional>

namespace swp::crypto {

using Signature = std::array<std::uint8_t, 64>;
using Digest = std::array<std::uint8_t, 32>;

struct KeyPair {
    Key32 private_key; // RFC 8032 seed
    Key32 public_key;
};

// Cryptographically secure random bytes; false only if the generator failed.
bool random_bytes(std::span<std::uint8_t> out);
Digest sha256(ByteView data);
std::optional<KeyPair> generate_key_pair();
std::optional<Key32> public_from_private(const Key32& private_key);
// True if the key decodes to a valid curve point (KEY-1).
bool is_valid_public_key(const Key32& public_key);
std::optional<Signature> sign(const Key32& private_key, ByteView message);
bool verify(const Key32& public_key, ByteView message, const Signature& signature);

} // namespace swp::crypto
