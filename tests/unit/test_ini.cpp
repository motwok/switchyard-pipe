// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/ini.hpp"

#include <gtest/gtest.h>

using namespace swp;

TEST(Ini, SectionsEntriesAndComments)
{
    auto doc =
        parse_ini("\xEF\xBB\xBF; comment\r\n  # also\n[General]\nlog_level = DEBUG \r\n\n[ Server ]\nkey=a = b\n");
    EXPECT_TRUE(doc.errors.empty());
    ASSERT_EQ(doc.sections.size(), 2u);
    EXPECT_EQ(doc.sections[0].name, "General");
    EXPECT_EQ(doc.sections[0].line, 3);
    ASSERT_EQ(doc.sections[0].entries.size(), 1u);
    EXPECT_EQ(doc.sections[0].entries[0].key, "log_level");
    EXPECT_EQ(doc.sections[0].entries[0].value, "DEBUG");
    EXPECT_EQ(doc.sections[0].entries[0].line, 4);
    EXPECT_EQ(doc.sections[1].name, "Server");
    EXPECT_EQ(doc.sections[1].entries[0].value, "a = b");
}

TEST(Ini, Errors)
{
    auto doc = parse_ini("x = 1\n[General\n[]\n[General]\nnovalue\n= 3\nempty =\n");
    ASSERT_EQ(doc.errors.size(), 5u);
    EXPECT_EQ(doc.errors[0].message.id, "err_ini_outside_section");
    EXPECT_EQ(doc.errors[0].line, 1);
    EXPECT_EQ(doc.errors[1].message.id, "err_ini_bad_section");
    EXPECT_EQ(doc.errors[2].message.id, "err_ini_bad_section");
    EXPECT_EQ(doc.errors[3].message.id, "err_ini_bad_line");
    EXPECT_EQ(doc.errors[4].message.id, "err_ini_bad_line");
    ASSERT_EQ(doc.sections.size(), 1u);
    EXPECT_EQ(doc.sections[0].entries[0].value, "");
}

TEST(Ini, Empty)
{
    auto doc = parse_ini("");
    EXPECT_TRUE(doc.sections.empty());
    EXPECT_TRUE(doc.errors.empty());
}
