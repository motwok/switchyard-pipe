// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "core/bytes.hpp"

#include <optional>
#include <string>
#include <string_view>

namespace swp {

// Standard alphabet with padding (RFC 4648, section 4).
std::string base64_encode(ByteView data);
// Strict: padding required, no whitespace, unused bits zero.
std::optional<Bytes> base64_decode(std::string_view text);

// Base32 (RFC 4648, section 6) in lower case without padding (KEY-4).
std::string base32_lower(ByteView data);

} // namespace swp
