// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/json.hpp"

#include <charconv>

namespace swp {

namespace {

void dump_string(std::string& out, const std::string& s)
{
    constexpr char hex[] = "0123456789abcdef";
    out += '"';
    for (char ch : s) {
        auto c = static_cast<unsigned char>(ch);
        if (c == '"' || c == '\\') {
            out += '\\';
            out += ch;
        } else if (c < 0x20) {
            out += "\\u00";
            out += hex[c >> 4];
            out += hex[c & 15];
        } else {
            out += ch;
        }
    }
    out += '"';
}

class Parser {
public:
    explicit Parser(std::string_view t) : t_(t) {}

    std::optional<Json> document()
    {
        auto v = value(0);
        skip();
        if (!v || i_ != t_.size())
            return std::nullopt;
        return v;
    }

private:
    void skip()
    {
        while (i_ < t_.size() && (t_[i_] == ' ' || t_[i_] == '\n' || t_[i_] == '\r' || t_[i_] == '\t'))
            ++i_;
    }

    bool take(char c)
    {
        if (i_ >= t_.size() || t_[i_] != c)
            return false;
        ++i_;
        return true;
    }

    bool literal(std::string_view word)
    {
        if (t_.substr(i_, word.size()) != word)
            return false;
        i_ += word.size();
        return true;
    }

    std::optional<std::string> string()
    {
        if (i_ >= t_.size() || t_[i_] != '"')
            return std::nullopt;
        ++i_;
        std::string out;
        while (i_ < t_.size() && t_[i_] != '"') {
            char c = t_[i_++];
            if (static_cast<unsigned char>(c) < 0x20)
                return std::nullopt;
            if (c != '\\') {
                out += c;
                continue;
            }
            if (i_ >= t_.size())
                return std::nullopt;
            char e = t_[i_++];
            if (e == 'u') {
                unsigned v = 0;
                if (i_ + 4 > t_.size() || std::from_chars(t_.data() + i_, t_.data() + i_ + 4, v, 16).ptr !=
                                              t_.data() + i_ + 4)
                    return std::nullopt;
                i_ += 4;
                if (v < 0x80) {
                    out += static_cast<char>(v);
                } else if (v < 0x800) {
                    out += static_cast<char>(0xC0 | (v >> 6));
                    out += static_cast<char>(0x80 | (v & 0x3F));
                } else {
                    out += static_cast<char>(0xE0 | (v >> 12));
                    out += static_cast<char>(0x80 | ((v >> 6) & 0x3F));
                    out += static_cast<char>(0x80 | (v & 0x3F));
                }
                continue;
            }
            constexpr std::string_view escapes = "ntrbf\"\\/";
            constexpr std::string_view chars = "\n\t\r\b\f\"\\/";
            auto k = escapes.find(e);
            if (k == std::string_view::npos)
                return std::nullopt;
            out += chars[k];
        }
        if (i_ >= t_.size())
            return std::nullopt;
        ++i_;
        return out;
    }

    std::optional<Json> value(int depth)
    {
        if (depth > 32)
            return std::nullopt;
        skip();
        if (i_ >= t_.size())
            return std::nullopt;
        char c = t_[i_];
        if (c == '{') {
            ++i_;
            Json::Object obj;
            skip();
            if (i_ < t_.size() && t_[i_] == '}') {
                ++i_;
                return Json(std::move(obj));
            }
            do {
                skip();
                auto key = string();
                skip();
                if (!key || !take(':'))
                    return std::nullopt;
                auto v = value(depth + 1);
                if (!v)
                    return std::nullopt;
                obj.emplace_back(std::move(*key), std::move(*v));
                skip();
            } while (take(','));
            if (!take('}'))
                return std::nullopt;
            return Json(std::move(obj));
        }
        if (c == '[') {
            ++i_;
            Json::Array arr;
            skip();
            if (i_ < t_.size() && t_[i_] == ']') {
                ++i_;
                return Json(std::move(arr));
            }
            do {
                auto v = value(depth + 1);
                if (!v)
                    return std::nullopt;
                arr.push_back(std::move(*v));
                skip();
            } while (take(','));
            if (!take(']'))
                return std::nullopt;
            return Json(std::move(arr));
        }
        if (c == '"') {
            auto s = string();
            if (!s)
                return std::nullopt;
            return Json(std::move(*s));
        }
        if (literal("true"))
            return Json(true);
        if (literal("false"))
            return Json(false);
        if (literal("null"))
            return Json(nullptr);
        std::int64_t n = 0;
        auto [ptr, ec] = std::from_chars(t_.data() + i_, t_.data() + t_.size(), n);
        if (ec != std::errc() || ptr == t_.data() + i_)
            return std::nullopt;
        i_ = static_cast<std::size_t>(ptr - t_.data());
        return Json(n);
    }

    std::string_view t_;
    std::size_t i_ = 0;
};

} // namespace

const Json* Json::get(std::string_view key) const
{
    const auto* obj = object();
    if (!obj)
        return nullptr;
    for (const auto& [k, v] : *obj)
        if (k == key)
            return &v;
    return nullptr;
}

std::string Json::dump() const
{
    std::string out;
    if (is_null())
        return "null";
    if (const bool* b = std::get_if<bool>(&v_))
        return *b ? "true" : "false";
    if (const std::int64_t* i = std::get_if<std::int64_t>(&v_))
        return std::to_string(*i);
    if (const std::string* s = std::get_if<std::string>(&v_)) {
        dump_string(out, *s);
        return out;
    }
    if (const Array* a = std::get_if<Array>(&v_)) {
        out += '[';
        for (const auto& v : *a) {
            if (out.size() > 1)
                out += ',';
            out += v.dump();
        }
        out += ']';
        return out;
    }
    out += '{';
    for (const auto& [k, v] : std::get<Object>(v_)) {
        if (out.size() > 1)
            out += ',';
        dump_string(out, k);
        out += ':';
        out += v.dump();
    }
    out += '}';
    return out;
}

std::optional<Json> Json::parse(std::string_view text)
{
    return Parser(text).document();
}

} // namespace swp
