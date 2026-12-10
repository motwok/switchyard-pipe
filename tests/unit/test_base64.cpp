// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/base64.hpp"

#include <gtest/gtest.h>

using namespace swp;

TEST(Base64, Rfc4648Vectors)
{
    const char* plain[] = {"", "f", "fo", "foo", "foob", "fooba", "foobar"};
    const char* coded[] = {"", "Zg==", "Zm8=", "Zm9v", "Zm9vYg==", "Zm9vYmE=", "Zm9vYmFy"};
    for (int i = 0; i < 7; ++i) {
        EXPECT_EQ(base64_encode(as_bytes(plain[i])), coded[i]);
        auto d = base64_decode(coded[i]);
        ASSERT_TRUE(d);
        EXPECT_EQ(std::string(d->begin(), d->end()), plain[i]);
    }
}

TEST(Base64, RejectsInvalid)
{
    EXPECT_FALSE(base64_decode("Zg="));
    EXPECT_FALSE(base64_decode("Z==="));
    EXPECT_FALSE(base64_decode("Zm9v!A=="));
    EXPECT_FALSE(base64_decode("Zh=="));
    EXPECT_FALSE(base64_decode("Zm9="));
    EXPECT_FALSE(base64_decode("Zg==Zg=="));
    EXPECT_FALSE(base64_decode("Z=g="));
}

TEST(Base64, Alphabet)
{
    auto d = base64_decode("+/09azAZ");
    ASSERT_TRUE(d);
    EXPECT_EQ(base64_encode(*d), "+/09azAZ");
}

TEST(Base32, Rfc4648VectorsLowerCaseUnpadded)
{
    EXPECT_EQ(base32_lower(as_bytes("")), "");
    EXPECT_EQ(base32_lower(as_bytes("f")), "my");
    EXPECT_EQ(base32_lower(as_bytes("fo")), "mzxq");
    EXPECT_EQ(base32_lower(as_bytes("foo")), "mzxw6");
    EXPECT_EQ(base32_lower(as_bytes("foob")), "mzxw6yq");
    EXPECT_EQ(base32_lower(as_bytes("fooba")), "mzxw6ytb");
    EXPECT_EQ(base32_lower(as_bytes("foobar")), "mzxw6ytboi");
}

TEST(Hex, Lower)
{
    Bytes b = {0x00, 0xAB, 0x7F};
    EXPECT_EQ(to_hex(b), "00ab7f");
}

TEST(Reader, ReadsAndFails)
{
    Bytes b = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    Reader r(b);
    EXPECT_EQ(r.u8(), 1);
    EXPECT_EQ(r.u16(), 0x0203);
    EXPECT_EQ(r.u32(), 0x04050607u);
    EXPECT_EQ(r.u64(), 0x08090A0B0C0D0E0Full);
    EXPECT_TRUE(r.done());
    EXPECT_EQ(r.u8(), 0);
    EXPECT_TRUE(r.failed());
    Reader s(b);
    auto a = s.array<16>();
    EXPECT_TRUE(s.failed());
    EXPECT_EQ(a[0], 0);
    Reader t(b);
    auto c = t.array<2>();
    EXPECT_EQ(c[1], 2);
    EXPECT_EQ(t.remaining(), 13u);
}

TEST(Bytes, Writers)
{
    Bytes out;
    put_u8(out, 1);
    put_u16(out, 0x0203);
    put_u32(out, 0x04050607);
    put_u64(out, 0x08090A0B0C0D0E0F);
    EXPECT_EQ(to_hex(out), "0102030405060708090a0b0c0d0e0f");
}
