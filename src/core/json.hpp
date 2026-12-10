// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace swp {

// Minimal JSON value for the status document (STAT-2, STAT-3).
class Json {
public:
    using Array = std::vector<Json>;
    using Object = std::vector<std::pair<std::string, Json>>;

    Json() = default;
    Json(std::nullptr_t) {}
    Json(bool v) : v_(v) {}
    Json(int v) : v_(static_cast<std::int64_t>(v)) {}
    Json(unsigned v) : v_(static_cast<std::int64_t>(v)) {}
    Json(std::int64_t v) : v_(v) {}
    Json(std::uint64_t v) : v_(static_cast<std::int64_t>(v)) {}
    Json(const char* v) : v_(std::string(v)) {}
    Json(std::string v) : v_(std::move(v)) {}
    Json(Array v) : v_(std::move(v)) {}
    Json(Object v) : v_(std::move(v)) {}

    bool is_null() const { return v_.index() == 0; }
    const bool* boolean() const { return std::get_if<bool>(&v_); }
    const std::int64_t* integer() const { return std::get_if<std::int64_t>(&v_); }
    const std::string* string() const { return std::get_if<std::string>(&v_); }
    const Array* array() const { return std::get_if<Array>(&v_); }
    const Object* object() const { return std::get_if<Object>(&v_); }
    // Member of an object, or nullptr.
    const Json* get(std::string_view key) const;

    std::string dump() const;
    static std::optional<Json> parse(std::string_view text);

private:
    std::variant<std::monostate, bool, std::int64_t, std::string, Array, Object> v_;
};

} // namespace swp
