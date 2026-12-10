// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/base64.hpp"
#include "core/crypto.hpp"
#include "core/keys.hpp"
#include "core/tls.hpp"

#include <gtest/gtest.h>

using namespace swp;

namespace {

Key32 rfc8032_seed()
{
    // RFC 8032, 7.1, test 1
    auto b = base64_decode("nWGxne/9WmC6hEr0kuwsxERJxWl7MmkZcDusAxyuf2A=");
    Key32 k{};
    std::copy(b->begin(), b->end(), k.begin());
    return k;
}

} // namespace

TEST(Keys, ParseText)
{
    auto k = parse_key_text("nWGxne/9WmC6hEr0kuwsxERJxWl7MmkZcDusAxyuf2A=");
    ASSERT_TRUE(k);
    EXPECT_EQ((*k)[0], 0x9d);
    EXPECT_FALSE(parse_key_text("nWGxne/9WmC6hEr0kuwsxERJxWl7MmkZcDusAxyuf2A"));
    EXPECT_FALSE(parse_key_text("nWGxne/9WmC6hEr0kuwsxERJxWl7MmkZcDusAxyuf2==")); // 31 bytes
    EXPECT_FALSE(parse_key_text("nWGxne/9WmC6hEr0kuwsxERJxWl7MmkZcDusAxyuf2A!"));
    EXPECT_EQ(key_text(*k), "nWGxne/9WmC6hEr0kuwsxERJxWl7MmkZcDusAxyuf2A=");
}

TEST(Crypto, Rfc8032PublicKeyAndSignature)
{
    auto pub = crypto::public_from_private(rfc8032_seed());
    ASSERT_TRUE(pub);
    EXPECT_EQ(to_hex(*pub), "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a");
    auto sig = crypto::sign(rfc8032_seed(), {});
    ASSERT_TRUE(sig);
    EXPECT_EQ(to_hex(*sig), "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
                            "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b");
    EXPECT_TRUE(crypto::verify(*pub, {}, *sig));
    auto bad = *sig;
    bad[0] ^= 1;
    EXPECT_FALSE(crypto::verify(*pub, {}, bad));
    EXPECT_FALSE(crypto::verify(*pub, as_bytes("x"), *sig));
}

TEST(Crypto, ValidPublicKeys)
{
    auto pub = crypto::public_from_private(rfc8032_seed());
    EXPECT_TRUE(crypto::is_valid_public_key(*pub));
    Key32 invalid{};
    invalid.fill(0xFF);
    EXPECT_FALSE(crypto::is_valid_public_key(invalid));
    Key32 small_order{};
    small_order[0] = 1; // identity point
    EXPECT_FALSE(crypto::is_valid_public_key(small_order));
    Key32 garbage{};
    garbage[0] = 2;
    EXPECT_FALSE(crypto::verify(garbage, {}, crypto::Signature{}));
}

TEST(Crypto, GeneratedPairsMatch)
{
    auto a = crypto::generate_key_pair();
    auto b = crypto::generate_key_pair();
    ASSERT_TRUE(a && b);
    EXPECT_NE(a->private_key, b->private_key);
    EXPECT_EQ(*crypto::public_from_private(a->private_key), a->public_key);
}

TEST(Crypto, Sha256)
{
    EXPECT_EQ(to_hex(crypto::sha256(as_bytes("abc"))),
              "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

TEST(Keys, FingerprintIsShortDnsLabel)
{
    auto pub = *crypto::public_from_private(rfc8032_seed());
    auto fp = fingerprint(pub);
    EXPECT_EQ(fp.size(), 25u);
    EXPECT_EQ(fp[0], 'k');
    auto digest = crypto::sha256(pub);
    EXPECT_EQ(fp, "k" + base32_lower(ByteView(digest.data(), 15)));
    EXPECT_EQ(short_key(pub), key_text(pub).substr(0, 8));
}
