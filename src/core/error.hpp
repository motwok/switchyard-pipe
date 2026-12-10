// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace swp {

// A user-facing error: message id from the catalogs plus positional arguments ({1}, {2}, ...).
struct Error {
    std::string id;
    std::vector<std::string> args;
    bool operator==(const Error&) const = default;
};

inline Error make_error(std::string id, std::vector<std::string> args = {})
{
    return Error{std::move(id), std::move(args)};
}

struct Unit {
    bool operator==(const Unit&) const = default;
};

template <class T> class [[nodiscard]] Expected {
public:
    Expected(T value) : v_(std::move(value)) {}
    Expected(Error error) : v_(std::move(error)) {}
    bool ok() const { return v_.index() == 0; }
    explicit operator bool() const { return ok(); }
    T& value() { return std::get<0>(v_); }
    const T& value() const { return std::get<0>(v_); }
    T& operator*() { return value(); }
    const T& operator*() const { return value(); }
    T* operator->() { return &value(); }
    const T* operator->() const { return &value(); }
    const Error& error() const { return std::get<1>(v_); }

private:
    std::variant<T, Error> v_;
};

using Status = Expected<Unit>;

inline Status ok_status()
{
    return Unit{};
}

} // namespace swp
