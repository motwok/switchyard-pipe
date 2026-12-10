// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/tls.hpp"

#include <algorithm>

namespace swp {

namespace {

struct Tlv {
    std::uint8_t tag = 0;
    ByteView value;
};

// Reads one DER element from the front of in.
std::optional<Tlv> take(ByteView& in)
{
    if (in.size() < 2)
        return std::nullopt;
    Tlv t;
    t.tag = in[0];
    std::size_t len = in[1];
    std::size_t head = 2;
    if (len & 0x80) {
        std::size_t n = len & 0x7F;
        if (n == 0 || n > 3 || in.size() < 2 + n)
            return std::nullopt;
        len = 0;
        for (std::size_t i = 0; i < n; ++i)
            len = (len << 8) | in[2 + i];
        head += n;
    }
    if (in.size() - head < len)
        return std::nullopt;
    t.value = in.subspan(head, len);
    in = in.subspan(head + len);
    return t;
}

} // namespace

std::optional<Key32> ed25519_key_of_certificate(ByteView der)
{
    constexpr std::uint8_t sequence = 0x30;
    constexpr std::uint8_t ed25519_oid[] = {0x2B, 0x65, 0x70};
    auto cert = take(der);
    if (!cert || cert->tag != sequence)
        return std::nullopt;
    ByteView body = cert->value;
    auto tbs = take(body);
    if (!tbs || tbs->tag != sequence)
        return std::nullopt;
    ByteView fields = tbs->value;
    if (!fields.empty() && fields[0] == 0xA0 && !take(fields))
        return std::nullopt;
    // serial, signature, issuer, validity, subject
    for (int i = 0; i < 5; ++i)
        if (!take(fields))
            return std::nullopt;
    auto spki = take(fields);
    ByteView parts = spki && spki->tag == sequence ? spki->value : ByteView{};
    auto alg = take(parts);
    auto bits = take(parts);
    if (!alg || alg->tag != sequence || !bits || bits->tag != 0x03 || bits->value.size() != 33 ||
        bits->value[0] != 0)
        return std::nullopt;
    ByteView alg_parts = alg->value;
    auto oid = take(alg_parts);
    if (!oid || oid->tag != 0x06 || !alg_parts.empty() ||
        !std::equal(oid->value.begin(), oid->value.end(), std::begin(ed25519_oid), std::end(ed25519_oid)))
        return std::nullopt;
    Key32 key{};
    std::copy(bits->value.begin() + 1, bits->value.end(), key.begin());
    return key;
}

} // namespace swp
