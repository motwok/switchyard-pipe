// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/log.hpp"
#include "core/message.hpp"

#include <gtest/gtest.h>

using namespace swp;

TEST(Message, ParseCatalog)
{
    auto c =
        Catalog::parse("msgid \"\"\nmsgstr \"header\"\r\n\nmsgid \"a\"\nmsgstr \"x\\ty\\n\\\"q\\\\\"\nmsgid \"b\"\n"
                       "msgstr \"1\"\nmsgid \"b\"\nmsgstr \"2\"\nmsgstr \"orphan\"\nmsgid noquote\nmsgid \"c\"\n"
                       "msgstr x\"\nmsgid \"e\"\nmsgstr \"trailing\\\"");
    EXPECT_EQ(c.size(), 3u);
    EXPECT_EQ(*c.lookup("a"), "x\ty\n\"q\\");
    EXPECT_EQ(*c.lookup("b"), "1");
    EXPECT_EQ(*c.lookup("e"), "trailing\\");
    EXPECT_FALSE(c.lookup("c"));
    ASSERT_EQ(c.ids().size(), 3u);
    EXPECT_EQ(c.ids()[0], "a");
}

TEST(Message, Format)
{
    EXPECT_EQ(format_text("{1} and {2} {3} {x} {", {"a", "b"}), "a and b {3} {x} {");
}

TEST(Message, EmbeddedCatalogsAndFallback)
{
    EXPECT_GT(english_catalog().size(), 0u);
    EXPECT_EQ(english_catalog().size(), german_catalog().size());
    Translator en;
    Translator de(true);
    EXPECT_FALSE(en.german());
    EXPECT_TRUE(de.german());
    EXPECT_EQ(en.text("err_ini_bad_section"), *english_catalog().lookup("err_ini_bad_section"));
    EXPECT_EQ(de.text(make_error("err_ini_bad_section")), *german_catalog().lookup("err_ini_bad_section"));
    EXPECT_EQ(de.text("no_such_id", {"x"}), "no_such_id");
}

TEST(Message, Language)
{
    EXPECT_TRUE(is_german("de"));
    EXPECT_TRUE(is_german("de_AT.UTF-8"));
    EXPECT_TRUE(is_german("DE-de"));
    EXPECT_FALSE(is_german("en-US"));
    EXPECT_FALSE(is_german("d"));
    EXPECT_FALSE(is_german("dk"));
    EXPECT_FALSE(is_german("fr"));
}

namespace {

struct Capture : LogSink {
    std::vector<std::pair<LogEvent, std::string>> lines;
    void write(const LogEvent& e, const std::string& text) override { lines.emplace_back(e, text); }
};

} // namespace

TEST(Log, Levels)
{
    EXPECT_EQ(level_name(Level::warn), "WARN");
    EXPECT_EQ(parse_level("ERROR"), Level::error);
    EXPECT_FALSE(parse_level("error"));
}

TEST(Log, EventIds)
{
    EXPECT_EQ(event_id("started"), 1000u);
    EXPECT_EQ(event_id("connection_closed"), 1603u);
    EXPECT_EQ(event_id("nope"), 0u);
    auto names = event_names();
    EXPECT_EQ(names.front(), "started");
    EXPECT_EQ(names.size(), 29u);
}

TEST(Log, FormatAndFilter)
{
    LogEvent e{"connect_failed", Level::warn, {}, make_error("err_ini_bad_section")};
    e.add("peer", "1.2.3.4:5").add("reason", "a b").add("q", "x\"y\\z\nw").add("empty", "");
    EXPECT_EQ(*e.find("peer"), "1.2.3.4:5");
    EXPECT_EQ(e.find("none"), nullptr);
    EXPECT_EQ(format_fields(e), "connect_failed peer=1.2.3.4:5 reason=\"a b\" q=\"x\\\"y\\\\z w\" empty=\"\"");
    EXPECT_EQ(format_console_line("T", e, "text"), "T WARN " + format_fields(e) + " text");
    LogEvent plain{"started", Level::info, {}, {}};
    EXPECT_EQ(format_console_line("T", plain, ""), "T INFO started");
    std::string line;
    ConsoleSink console([&](std::string_view s) { line += s; }, [] { return std::int64_t{0}; });
    console.write(plain, "");
    EXPECT_EQ(line, "1970-01-01T00:00:00Z INFO started\n");

    Capture sink;
    Translator en;
    Logger log(sink, en, Level::warn);
    EXPECT_EQ(log.level(), Level::warn);
    log.log(plain);
    log.log(e);
    log.log(plain, Level::debug);
    log.set_level(Level::error);
    log.log(e);
    ASSERT_EQ(sink.lines.size(), 2u);
    EXPECT_EQ(sink.lines[0].second, en.text("err_ini_bad_section"));
    EXPECT_EQ(sink.lines[1].second, "");
}

TEST(Log, Iso8601)
{
    EXPECT_EQ(iso8601(0), "1970-01-01T00:00:00Z");
    EXPECT_EQ(iso8601(1796810462), "2026-12-09T10:01:02Z");
    EXPECT_EQ(iso8601(951782400), "2000-02-29T00:00:00Z");
    EXPECT_EQ(iso8601(-1), "1969-12-31T23:59:59Z");
    EXPECT_EQ(iso8601(-62135596800), "0001-01-01T00:00:00Z");
}
