// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/keys.hpp"

#include "core/base64.hpp"
#include "core/crypto.hpp"

#include <algorithm>

namespace swp {

std::optional<Key32> parse_key_text(std::string_view text)
{
    if (text.size() != 44)
        return std::nullopt;
    auto bytes = base64_decode(text);
    if (!bytes || bytes->size() != 32)
        return std::nullopt;
    Key32 key{};
    std::copy(bytes->begin(), bytes->end(), key.begin());
    return key;
}

std::string key_text(const Key32& key)
{
    return base64_encode(key);
}

std::string fingerprint(const Key32& public_key)
{
    auto digest = crypto::sha256(public_key);
    return "k" + base32_lower(ByteView(digest.data(), 15));
}

std::string short_key(const Key32& public_key)
{
    return key_text(public_key).substr(0, 8);
}

} // namespace swp
