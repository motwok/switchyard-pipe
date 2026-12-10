// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/ini.hpp"

namespace swp {

namespace {

std::string_view trim(std::string_view s)
{
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
        s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r'))
        s.remove_suffix(1);
    return s;
}

} // namespace

IniDocument parse_ini(std::string_view text)
{
    IniDocument doc;
    if (text.starts_with("\xEF\xBB\xBF"))
        text.remove_prefix(3);
    std::size_t pos = 0;
    int number = 0;
    while (pos <= text.size()) {
        auto end = text.find('\n', pos);
        if (end == std::string_view::npos)
            end = text.size();
        ++number;
        std::string_view line = trim(text.substr(pos, end - pos));
        pos = end + 1;
        if (line.empty() || line.front() == ';' || line.front() == '#')
            continue;
        if (line.front() == '[') {
            if (line.back() != ']' || line.size() < 3)
                doc.errors.push_back({number, make_error("err_ini_bad_section")});
            else
                doc.sections.push_back({std::string(trim(line.substr(1, line.size() - 2))), number, {}});
            continue;
        }
        auto eq = line.find('=');
        std::string_view key = eq == std::string_view::npos ? std::string_view{} : trim(line.substr(0, eq));
        if (key.empty())
            doc.errors.push_back({number, make_error("err_ini_bad_line")});
        else if (doc.sections.empty())
            doc.errors.push_back({number, make_error("err_ini_outside_section")});
        else
            doc.sections.back().entries.push_back({std::string(key), std::string(trim(line.substr(eq + 1))), number});
    }
    return doc;
}

} // namespace swp
