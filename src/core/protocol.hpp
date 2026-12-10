// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

// Preface and frames after the TLS handshake (spec FRM).

#include "core/bytes.hpp"
#include "core/config.hpp"

#include <array>
#include <cstdint>
#include <deque>
#include <optional>
#include <string_view>
#include <vector>

namespace swp {

inline constexpr std::uint16_t protocol_version = 1;
inline constexpr std::size_t max_payload = 65535;

using ConnId = std::array<std::uint8_t, 16>;

enum class ChannelKind : std::uint8_t { control = 'C', data = 'D' };

// FRM-6
enum class Reason : std::uint16_t {
    ok = 0,
    protocol_version = 1,
    no_such_section = 2,
    mode_mismatch = 3,
    max_connections_reached = 4,
    pipe_unavailable = 5,
    unknown_connection = 6,
    message_too_large = 7,
    shutting_down = 8,
    protocol_error = 9,
};

// "MAX_CONNECTIONS_REACHED", or the number for unknown codes.
std::string reason_name(std::uint16_t code);

struct Preface {
    std::uint16_t ver_min = protocol_version;
    std::uint16_t ver_max = protocol_version;
    ChannelKind kind = ChannelKind::control;
    ConnId conn_id{};
    bool resume = false;
    std::uint64_t received = 0;
};

struct PrefaceReply {
    std::uint16_t ver_min = protocol_version;
    std::uint16_t ver_max = protocol_version;
    ChannelKind kind = ChannelKind::control;
    std::uint16_t status = 0;
    std::optional<std::uint64_t> received; // data, resume, status 0
};

enum class Parse : std::uint8_t { more, ok, bad };

Bytes encode_preface(const Preface& p);
// FRM-1; consumed is set on ok.
Parse parse_preface(ByteView in, Preface& out, std::size_t& consumed);
Bytes encode_reply(const PrefaceReply& r);
// FRM-2; resume tells whether the request asked for a resumption.
Parse parse_reply(ByteView in, bool resume, PrefaceReply& out, std::size_t& consumed);
// Agreed version, or none (FRM-2).
std::optional<std::uint16_t> negotiate(std::uint16_t min_a, std::uint16_t max_a, std::uint16_t min_b,
                                       std::uint16_t max_b);

enum class FrameType : std::uint8_t {
    ping = 0x01,
    pong = 0x02,
    request = 0x10,
    accept = 0x11,
    reject = 0x12,
    announce = 0x20,
    opened = 0x30,
    failed = 0x31,
    data = 0x40,
    ack = 0x41,
    fin = 0x42,
    fin_ack = 0x43,
    abort = 0x44,
};

struct Frame {
    FrameType type = FrameType::ping;
    Bytes payload;
};

// Known type, right channel and valid payload length (FRM-3, FRM-4).
bool frame_valid(const Frame& f, ChannelKind channel);

Bytes encode_frame(FrameType type, ByteView payload = {});

// Splits a byte stream into frames.
class FrameDecoder {
public:
    void feed(ByteView data);
    std::optional<Frame> next();
    std::size_t buffered() const { return buffer_.size() - pos_; }

private:
    Bytes buffer_;
    std::size_t pos_ = 0;
};

struct Request {
    ConnId conn_id{};
    Key32 client_key{};
    Key32 server_key{};
    PipeMode mode = PipeMode::stream;
    std::uint32_t recover_timeout = 0;
};

struct Accept {
    ConnId conn_id{};
    std::uint32_t recover_timeout = 0;
};

struct Reject {
    ConnId conn_id{};
    std::uint16_t code = 0;
};

struct Announcement {
    Key32 key{};
    std::array<std::uint8_t, 64> signature{};
};

Bytes encode(const Request& r);
Bytes encode(const Accept& a);
Bytes encode(const Reject& r);
Bytes encode_announce(const std::vector<Announcement>& list);
Bytes encode_code(std::uint16_t code);
Bytes encode_counter(std::uint64_t value);

std::optional<Request> decode_request(ByteView p);
std::optional<Accept> decode_accept(ByteView p);
std::optional<Reject> decode_reject(ByteView p);
std::optional<std::vector<Announcement>> decode_announce(ByteView p);
std::optional<std::uint16_t> decode_code(ByteView p);
std::optional<std::uint64_t> decode_counter(ByteView p);

// Signed text of an announcement (CTL-8).
Bytes announce_message(ByteView exporter, const Key32& key);
inline constexpr std::string_view announce_label = "EXPORTER-switchyard-pipe-announce";

} // namespace swp
