// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace swp {

using Bytes = std::vector<std::uint8_t>;
using ByteView = std::span<const std::uint8_t>;
using Key32 = std::array<std::uint8_t, 32>;

inline ByteView as_bytes(std::string_view s)
{
    return {reinterpret_cast<const std::uint8_t*>(s.data()), s.size()};
}

inline void put_u8(Bytes& out, std::uint8_t v)
{
    out.push_back(v);
}

inline void put_u16(Bytes& out, std::uint16_t v)
{
    out.push_back(static_cast<std::uint8_t>(v >> 8));
    out.push_back(static_cast<std::uint8_t>(v));
}

inline void put_u32(Bytes& out, std::uint32_t v)
{
    for (int shift = 24; shift >= 0; shift -= 8)
        out.push_back(static_cast<std::uint8_t>(v >> shift));
}

inline void put_u64(Bytes& out, std::uint64_t v)
{
    for (int shift = 56; shift >= 0; shift -= 8)
        out.push_back(static_cast<std::uint8_t>(v >> shift));
}

inline void put_bytes(Bytes& out, ByteView v)
{
    out.insert(out.end(), v.begin(), v.end());
}

// Sequential big-endian reader; any read past the end sets failed() and returns zeros.
class Reader {
public:
    explicit Reader(ByteView data) : data_(data) {}
    std::uint8_t u8() { return static_cast<std::uint8_t>(take(1)); }
    std::uint16_t u16() { return static_cast<std::uint16_t>(take(2)); }
    std::uint32_t u32() { return static_cast<std::uint32_t>(take(4)); }
    std::uint64_t u64() { return take(8); }
    template <std::size_t N> std::array<std::uint8_t, N> array()
    {
        std::array<std::uint8_t, N> out{};
        if (remaining() < N) {
            failed_ = true;
            pos_ = data_.size();
            return out;
        }
        for (std::size_t i = 0; i < N; ++i)
            out[i] = data_[pos_ + i];
        pos_ += N;
        return out;
    }
    std::size_t remaining() const { return data_.size() - pos_; }
    bool failed() const { return failed_; }
    // True if everything was read without running past the end.
    bool done() const { return !failed_ && pos_ == data_.size(); }

private:
    std::uint64_t take(std::size_t n)
    {
        if (remaining() < n) {
            failed_ = true;
            pos_ = data_.size();
            return 0;
        }
        std::uint64_t v = 0;
        for (std::size_t i = 0; i < n; ++i)
            v = (v << 8) | data_[pos_ + i];
        pos_ += n;
        return v;
    }

    ByteView data_;
    std::size_t pos_ = 0;
    bool failed_ = false;
};

std::string to_hex(ByteView data);

} // namespace swp
