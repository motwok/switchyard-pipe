// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "core/error.hpp"

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace swp {

// Message templates of one language (L10N-1); placeholders {1} .. {9}.
class Catalog {
public:
    // Parses msgid/msgstr pairs of a .po file with C escapes.
    static Catalog parse(std::string_view po);
    std::optional<std::string> lookup(std::string_view id) const;
    std::size_t size() const { return texts_.size(); }
    // Ids in file order (Windows message ids, L10N-2).
    const std::vector<std::string>& ids() const { return ids_; }

private:
    std::map<std::string, std::string, std::less<>> texts_;
    std::vector<std::string> ids_;
};

// The embedded catalogs (L10N-2).
const Catalog& english_catalog();
const Catalog& german_catalog();

// "de" for languages starting with "de", else "en" (L10N-3).
bool is_german(std::string_view language_tag);

// Renders messages in one language with English as fallback (L10N-3).
class Translator {
public:
    explicit Translator(bool german = false) : german_(german) {}
    bool german() const { return german_; }
    std::string text(std::string_view id, const std::vector<std::string>& args = {}) const;
    std::string text(const Error& error) const { return text(error.id, error.args); }

private:
    bool german_;
};

// Replaces {1} .. {9} with the arguments; unknown placeholders stay.
std::string format_text(std::string_view tmpl, const std::vector<std::string>& args);

} // namespace swp
