// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/protocol.hpp"

#include <algorithm>
#include <array>

namespace swp {

namespace {

constexpr std::array<std::uint8_t, 4> magic = {'S', 'Y', 'P', '1'};
constexpr std::array<std::string_view, 10> reason_names = {"OK",
                                                           "PROTOCOL_VERSION",
                                                           "NO_SUCH_SECTION",
                                                           "MODE_MISMATCH",
                                                           "MAX_CONNECTIONS_REACHED",
                                                           "PIPE_UNAVAILABLE",
                                                           "UNKNOWN_CONNECTION",
                                                           "MESSAGE_TOO_LARGE",
                                                           "SHUTTING_DOWN",
                                                           "PROTOCOL_ERROR"};

constexpr std::size_t head_size = 9; // magic, ver_min, ver_max, kind

bool read_head(Reader& r, std::uint16_t& ver_min, std::uint16_t& ver_max, ChannelKind& kind)
{
    auto m = r.array<4>();
    ver_min = r.u16();
    ver_max = r.u16();
    auto k = r.u8();
    if (m != magic || (k != 'C' && k != 'D'))
        return false;
    kind = static_cast<ChannelKind>(k);
    return true;
}

void write_head(Bytes& out, std::uint16_t ver_min, std::uint16_t ver_max, ChannelKind kind)
{
    put_bytes(out, magic);
    put_u16(out, ver_min);
    put_u16(out, ver_max);
    put_u8(out, static_cast<std::uint8_t>(kind));
}

} // namespace

std::string reason_name(std::uint16_t code)
{
    if (code < reason_names.size())
        return std::string(reason_names[code]);
    return std::to_string(code);
}

Bytes encode_preface(const Preface& p)
{
    Bytes out;
    write_head(out, p.ver_min, p.ver_max, p.kind);
    if (p.kind == ChannelKind::data) {
        put_bytes(out, p.conn_id);
        put_u8(out, p.resume ? 1 : 0);
        put_u64(out, p.received);
    }
    return out;
}

Parse parse_preface(ByteView in, Preface& out, std::size_t& consumed)
{
    if (in.size() < head_size)
        return Parse::more;
    Reader r(in);
    if (!read_head(r, out.ver_min, out.ver_max, out.kind))
        return Parse::bad;
    if (out.kind == ChannelKind::control) {
        consumed = head_size;
        return Parse::ok;
    }
    if (in.size() < head_size + 25)
        return Parse::more;
    out.conn_id = r.array<16>();
    auto resume = r.u8();
    out.received = r.u64();
    if (resume > 1)
        return Parse::bad;
    out.resume = resume == 1;
    consumed = head_size + 25;
    return Parse::ok;
}

Bytes encode_reply(const PrefaceReply& r)
{
    Bytes out;
    write_head(out, r.ver_min, r.ver_max, r.kind);
    put_u16(out, r.status);
    if (r.received)
        put_u64(out, *r.received);
    return out;
}

Parse parse_reply(ByteView in, bool resume, PrefaceReply& out, std::size_t& consumed)
{
    if (in.size() < head_size + 2)
        return Parse::more;
    Reader r(in);
    if (!read_head(r, out.ver_min, out.ver_max, out.kind))
        return Parse::bad;
    out.status = r.u16();
    consumed = head_size + 2;
    if (out.kind == ChannelKind::data && resume && out.status == 0) {
        if (in.size() < consumed + 8)
            return Parse::more;
        out.received = r.u64();
        consumed += 8;
    }
    return Parse::ok;
}

std::optional<std::uint16_t> negotiate(std::uint16_t min_a, std::uint16_t max_a, std::uint16_t min_b,
                                       std::uint16_t max_b)
{
    auto v = std::min(max_a, max_b);
    if (v < std::max(min_a, min_b))
        return std::nullopt;
    return v;
}

bool frame_valid(const Frame& f, ChannelKind channel)
{
    struct Rule {
        FrameType type;
        bool control;
        bool data;
        std::size_t min;
        std::size_t max;
    };
    using T = FrameType;
    constexpr Rule rules[] = {
        {T::ping, true, true, 0, 8},      {T::pong, true, true, 0, 8},      {T::request, true, false, 85, 85},
        {T::accept, true, false, 20, 20}, {T::reject, true, false, 18, 18}, {T::announce, true, false, 97, max_payload},
        {T::opened, false, true, 0, 0},   {T::failed, false, true, 2, 2},   {T::data, false, true, 0, max_payload},
        {T::ack, false, true, 8, 8},      {T::fin, false, true, 0, 0},      {T::fin_ack, false, true, 0, 0},
        {T::abort, false, true, 2, 2},
    };
    auto n = f.payload.size();
    bool control = channel == ChannelKind::control;
    for (const auto& r : rules)
        if (r.type == f.type)
            return (control ? r.control : r.data) && n >= r.min && n <= r.max &&
                   (f.type != T::announce || (f.payload[0] >= 1 && n == 1 + 96 * std::size_t{f.payload[0]}));
    return false;
}

Bytes encode_frame(FrameType type, ByteView payload)
{
    Bytes out;
    out.reserve(3 + payload.size());
    put_u8(out, static_cast<std::uint8_t>(type));
    put_u16(out, static_cast<std::uint16_t>(payload.size()));
    put_bytes(out, payload);
    return out;
}

void FrameDecoder::feed(ByteView data)
{
    if (pos_ > 0 && pos_ == buffer_.size()) {
        buffer_.clear();
        pos_ = 0;
    }
    buffer_.insert(buffer_.end(), data.begin(), data.end());
}

std::optional<Frame> FrameDecoder::next()
{
    if (buffered() < 3)
        return std::nullopt;
    std::size_t len = (std::size_t{buffer_[pos_ + 1]} << 8) | buffer_[pos_ + 2];
    if (buffered() < 3 + len)
        return std::nullopt;
    Frame f;
    f.type = static_cast<FrameType>(buffer_[pos_]);
    f.payload.assign(buffer_.begin() + static_cast<std::ptrdiff_t>(pos_ + 3),
                     buffer_.begin() + static_cast<std::ptrdiff_t>(pos_ + 3 + len));
    pos_ += 3 + len;
    if (pos_ > 65536) {
        buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(pos_));
        pos_ = 0;
    }
    return f;
}

Bytes encode(const Request& r)
{
    Bytes out;
    put_bytes(out, r.conn_id);
    put_bytes(out, r.client_key);
    put_bytes(out, r.server_key);
    put_u8(out, static_cast<std::uint8_t>(r.mode));
    put_u32(out, r.recover_timeout);
    return out;
}

Bytes encode(const Accept& a)
{
    Bytes out;
    put_bytes(out, a.conn_id);
    put_u32(out, a.recover_timeout);
    return out;
}

Bytes encode(const Reject& r)
{
    Bytes out;
    put_bytes(out, r.conn_id);
    put_u16(out, r.code);
    return out;
}

Bytes encode_announce(const std::vector<Announcement>& list)
{
    Bytes out;
    put_u8(out, static_cast<std::uint8_t>(list.size()));
    for (const auto& a : list) {
        put_bytes(out, a.key);
        put_bytes(out, a.signature);
    }
    return out;
}

Bytes encode_code(std::uint16_t code)
{
    Bytes out;
    put_u16(out, code);
    return out;
}

Bytes encode_counter(std::uint64_t value)
{
    Bytes out;
    put_u64(out, value);
    return out;
}

std::optional<Request> decode_request(ByteView p)
{
    Reader r(p);
    Request q;
    q.conn_id = r.array<16>();
    q.client_key = r.array<32>();
    q.server_key = r.array<32>();
    auto mode = r.u8();
    q.recover_timeout = r.u32();
    if (!r.done() || mode > 1)
        return std::nullopt;
    q.mode = static_cast<PipeMode>(mode);
    return q;
}

std::optional<Accept> decode_accept(ByteView p)
{
    Reader r(p);
    Accept a;
    a.conn_id = r.array<16>();
    a.recover_timeout = r.u32();
    if (!r.done())
        return std::nullopt;
    return a;
}

std::optional<Reject> decode_reject(ByteView p)
{
    Reader r(p);
    Reject j;
    j.conn_id = r.array<16>();
    j.code = r.u16();
    if (!r.done())
        return std::nullopt;
    return j;
}

std::optional<std::vector<Announcement>> decode_announce(ByteView p)
{
    Reader r(p);
    auto count = r.u8();
    std::vector<Announcement> list;
    for (unsigned i = 0; i < count; ++i) {
        Announcement a;
        a.key = r.array<32>();
        a.signature = r.array<64>();
        list.push_back(a);
    }
    if (!r.done() || count == 0)
        return std::nullopt;
    return list;
}

std::optional<std::uint16_t> decode_code(ByteView p)
{
    Reader r(p);
    auto v = r.u16();
    if (!r.done())
        return std::nullopt;
    return v;
}

std::optional<std::uint64_t> decode_counter(ByteView p)
{
    Reader r(p);
    auto v = r.u64();
    if (!r.done())
        return std::nullopt;
    return v;
}

Bytes announce_message(ByteView exporter, const Key32& key)
{
    constexpr std::string_view prefix = "switchyard-pipe announce v1";
    Bytes out(prefix.begin(), prefix.end());
    out.push_back(0);
    put_bytes(out, exporter);
    put_bytes(out, key);
    return out;
}

} // namespace swp
