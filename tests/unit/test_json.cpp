// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/backoff.hpp"
#include "core/json.hpp"

#include <gtest/gtest.h>

using namespace swp;

TEST(Json, DumpAndParseRoundTrip)
{
    Json doc(Json::Object{{"a", Json(1)},
                          {"b", Json("x\"\\\n\x01")},
                          {"c", Json(Json::Array{Json(true), Json(false), Json(nullptr)})},
                          {"d", Json(Json::Object{})},
                          {"e", Json(Json::Array{})},
                          {"f", Json(std::int64_t{-5})},
                          {"g", Json(std::uint64_t{7})},
                          {"h", Json(3u)},
                          {"i", Json(std::string("s"))}});
    std::string text = doc.dump();
    EXPECT_EQ(text, "{\"a\":1,\"b\":\"x\\\"\\\\\\u000a\\u0001\",\"c\":[true,false,null],\"d\":{},\"e\":[],\"f\":-5,"
                    "\"g\":7,\"h\":3,\"i\":\"s\"}");
    auto back = Json::parse(text);
    ASSERT_TRUE(back);
    EXPECT_EQ(back->dump(), text);
    EXPECT_EQ(*back->get("a")->integer(), 1);
    EXPECT_EQ(*back->get("b")->string(), "x\"\\\n\x01");
    EXPECT_TRUE(back->get("c")->array()->at(2).is_null());
    EXPECT_TRUE(*back->get("c")->array()->at(0).boolean());
    EXPECT_EQ(back->get("zz"), nullptr);
    EXPECT_EQ(Json(1).get("a"), nullptr);
}

TEST(Json, ParseEscapesAndWhitespace)
{
    auto v = Json::parse(" { \"k\" : [ \"\\u00e4\\u20ac\\u0041\\n\\t\\r\\b\\f\\/\" , 12 ] } ");
    ASSERT_TRUE(v);
    EXPECT_EQ(*v->get("k")->array()->at(0).string(), "\xC3\xA4\xE2\x82\xAC"
                                                     "A\n\t\r\b\f/");
}

TEST(Json, ParseErrors)
{
    for (const char* bad : {"", "{", "[1,", "[1 2]", "{\"a\" 1}", "{\"a\":1,}", "{1:2}", "\"abc", "\"\\x\"",
                            "\"\\u12\"", "tru", "-", "1 2", "\"a\x01\"", "{\"a\":}", "[,]", "\"\\", "{\"a\":1]"}) {
        EXPECT_FALSE(Json::parse(bad)) << bad;
    }
    std::string deep(40, '[');
    EXPECT_FALSE(Json::parse(deep));
}

TEST(Backoff, Schedule)
{
    using std::chrono::milliseconds;
    EXPECT_EQ(backoff_delay(1, 0.0), milliseconds(0));
    EXPECT_EQ(backoff_delay(1, 0.5), milliseconds(2500));
    EXPECT_EQ(backoff_delay(2, 0.5), milliseconds(5000));
    EXPECT_EQ(backoff_delay(3, 0.0), milliseconds(8000));
    EXPECT_EQ(backoff_delay(4, 0.5), milliseconds(20000));
    EXPECT_EQ(backoff_delay(5, 0.5), milliseconds(40000));
    EXPECT_EQ(backoff_delay(6, 0.5), milliseconds(60000));
    EXPECT_EQ(backoff_delay(100, 0.999), milliseconds(71976));
    EXPECT_EQ(backoff_delay(0, 0.2), milliseconds(1000));
}
