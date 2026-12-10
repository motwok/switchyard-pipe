// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "core/bytes.hpp"

#include <optional>
#include <string>
#include <string_view>

namespace swp {

// 44 characters of standard Base64 for 32 bytes (KEY-1); no curve check.
std::optional<Key32> parse_key_text(std::string_view text);
std::string key_text(const Key32& key);
// "k" + Base32 of the first 15 bytes of SHA-256 over the public key (S-07, KEY-4).
std::string fingerprint(const Key32& public_key);
// The first 8 characters of the Base64 text (LOG-4).
std::string short_key(const Key32& public_key);

} // namespace swp
