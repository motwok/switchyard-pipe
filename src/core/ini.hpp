// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "core/error.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace swp {

struct IniEntry {
    std::string key;
    std::string value;
    int line = 0;
};

struct IniSection {
    std::string name;
    int line = 0;
    std::vector<IniEntry> entries;
};

struct IniError {
    int line = 0;
    Error message;
};

struct IniDocument {
    std::vector<IniSection> sections;
    std::vector<IniError> errors;
};

// CFG-1, CFG-2 syntax: UTF-8 with optional BOM, LF or CRLF, comments with ';' or '#' at the line start.
IniDocument parse_ini(std::string_view text);

} // namespace swp
