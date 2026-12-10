// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/message.hpp"

#include <string>

namespace swp {

namespace {

#include "catalogs.inc"

std::string unescape(std::string_view s)
{
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '\\' || i + 1 == s.size()) {
            out.push_back(s[i]);
            continue;
        }
        char c = s[++i];
        out.push_back(c == 'n' ? '\n' : c == 't' ? '\t' : c);
    }
    return out;
}

std::optional<std::string_view> quoted(std::string_view line, std::string_view prefix)
{
    if (!line.starts_with(prefix) || line.size() < prefix.size() + 2 || line.back() != '"')
        return std::nullopt;
    line.remove_prefix(prefix.size());
    if (line.front() != '"')
        return std::nullopt;
    return line.substr(1, line.size() - 2);
}

} // namespace

Catalog Catalog::parse(std::string_view po)
{
    Catalog c;
    std::optional<std::string> id;
    std::size_t pos = 0;
    while (pos < po.size()) {
        auto end = po.find('\n', pos);
        if (end == std::string_view::npos)
            end = po.size();
        std::string_view line = po.substr(pos, end - pos);
        pos = end + 1;
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        if (auto v = quoted(line, "msgid ")) {
            id = unescape(*v);
        } else if (auto t = quoted(line, "msgstr ")) {
            if (id && !id->empty() && c.texts_.emplace(*id, unescape(*t)).second)
                c.ids_.push_back(*id);
            id.reset();
        }
    }
    return c;
}

std::optional<std::string> Catalog::lookup(std::string_view id) const
{
    auto it = texts_.find(id);
    if (it == texts_.end())
        return std::nullopt;
    return it->second;
}

const Catalog& english_catalog()
{
    static const Catalog c = Catalog::parse(
        std::string_view(reinterpret_cast<const char*>(catalog_en_us), sizeof(catalog_en_us)));
    return c;
}

const Catalog& german_catalog()
{
    static const Catalog c = Catalog::parse(
        std::string_view(reinterpret_cast<const char*>(catalog_de_de), sizeof(catalog_de_de)));
    return c;
}

bool is_german(std::string_view language_tag)
{
    return language_tag.size() >= 2 && (language_tag[0] == 'd' || language_tag[0] == 'D') &&
           (language_tag[1] == 'e' || language_tag[1] == 'E');
}

std::string format_text(std::string_view tmpl, const std::vector<std::string>& args)
{
    std::string out;
    for (std::size_t i = 0; i < tmpl.size(); ++i) {
        if (tmpl[i] == '{' && i + 2 < tmpl.size() && tmpl[i + 2] == '}' && tmpl[i + 1] >= '1' && tmpl[i + 1] <= '9') {
            auto n = static_cast<std::size_t>(tmpl[i + 1] - '1');
            if (n < args.size()) {
                out += args[n];
                i += 2;
                continue;
            }
        }
        out.push_back(tmpl[i]);
    }
    return out;
}

std::string Translator::text(std::string_view id, const std::vector<std::string>& args) const
{
    std::optional<std::string> tmpl;
    if (german_)
        tmpl = german_catalog().lookup(id);
    if (!tmpl)
        tmpl = english_catalog().lookup(id);
    return format_text(tmpl ? *tmpl : std::string(id), args);
}

} // namespace swp
