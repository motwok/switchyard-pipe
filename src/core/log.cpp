// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/log.hpp"

#include <array>
#include <cstdio>
#include <utility>

namespace swp {

namespace {

constexpr std::array<std::string_view, 4> level_names = {"DEBUG", "INFO", "WARN", "ERROR"};

// LOG-5; GenMessageTable.cmake reads this table.
constexpr std::pair<std::string_view, std::uint32_t> event_ids[] = {
    {"started", 1000},
    {"stopped", 1001},
    {"shutdown_forced", 1002},
    {"config_invalid", 1100},
    {"config_warning", 1101},
    {"listen_failed", 1200},
    {"ipv6_unavailable", 1201},
    {"unauthenticated_limit", 1202},
    {"status_unavailable", 1203},
    {"auth_failed", 1300},
    {"protocol_error", 1301},
    {"control_connected", 1400},
    {"control_disconnected", 1401},
    {"control_retry", 1402},
    {"control_gave_up", 1403},
    {"control_replaced", 1404},
    {"no_control_channel", 1405},
    {"connection_requested", 1500},
    {"connection_opened", 1501},
    {"connection_rejected", 1502},
    {"connect_failed", 1503},
    {"pipe_open_failed", 1504},
    {"max_connections_reached", 1505},
    {"message_too_large", 1506},
    {"keepalive_timeout", 1507},
    {"connection_interrupted", 1600},
    {"connection_resumed", 1601},
    {"connection_lost", 1602},
    {"connection_closed", 1603},
};

bool needs_quotes(std::string_view v)
{
    if (v.empty())
        return true;
    for (char c : v)
        if (c == ' ' || c == '"' || c == '=' || c == '\t' || c == '\n')
            return true;
    return false;
}

} // namespace

std::string_view level_name(Level level)
{
    return level_names[static_cast<std::size_t>(level)];
}

std::optional<Level> parse_level(std::string_view text)
{
    for (std::size_t i = 0; i < level_names.size(); ++i)
        if (text == level_names[i])
            return static_cast<Level>(i);
    return std::nullopt;
}

LogEvent& LogEvent::add(std::string key, std::string value)
{
    fields.push_back({std::move(key), std::move(value)});
    return *this;
}

const std::string* LogEvent::find(std::string_view key) const
{
    for (const auto& f : fields)
        if (f.key == key)
            return &f.value;
    return nullptr;
}

std::uint32_t event_id(std::string_view name)
{
    for (const auto& [n, id] : event_ids)
        if (n == name)
            return id;
    return 0;
}

std::vector<std::string_view> event_names()
{
    std::vector<std::string_view> out;
    for (const auto& e : event_ids)
        out.push_back(e.first);
    return out;
}

std::string format_fields(const LogEvent& event)
{
    std::string out = event.name;
    for (const auto& f : event.fields) {
        out += ' ';
        out += f.key;
        out += '=';
        if (!needs_quotes(f.value)) {
            out += f.value;
            continue;
        }
        out += '"';
        for (char c : f.value) {
            if (c == '"' || c == '\\')
                out += '\\';
            out += c == '\n' ? ' ' : c;
        }
        out += '"';
    }
    return out;
}

std::string iso8601(std::int64_t seconds)
{
    // Days to civil date (H. Hinnant).
    std::int64_t days = seconds >= 0 ? seconds / 86400 : (seconds - 86399) / 86400;
    std::int64_t rest = seconds - days * 86400;
    days += 719468;
    std::int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    auto doe = static_cast<unsigned>(days - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    unsigned day = doy - (153 * mp + 2) / 5 + 1;
    unsigned month = mp < 10 ? mp + 3 : mp - 9;
    std::int64_t year = static_cast<std::int64_t>(yoe) + era * 400 + (month <= 2 ? 1 : 0);
    char buf[32];
    std::snprintf(buf, sizeof buf, "%04lld-%02u-%02uT%02lld:%02lld:%02lldZ", static_cast<long long>(year), month, day,
                  static_cast<long long>(rest / 3600), static_cast<long long>(rest / 60 % 60),
                  static_cast<long long>(rest % 60));
    return buf;
}

std::string format_console_line(std::string_view time, const LogEvent& event, const std::string& text)
{
    std::string out(time);
    out += ' ';
    out += level_name(event.level);
    out += ' ';
    out += format_fields(event);
    if (!text.empty()) {
        out += ' ';
        out += text;
    }
    return out;
}

Logger::Logger(LogSink& sink, const Translator& translator, Level level)
    : sink_(&sink), translator_(&translator), level_(level)
{
}

void Logger::set_level(Level level)
{
    std::lock_guard lock(mutex_);
    level_ = level;
}

Level Logger::level() const
{
    std::lock_guard lock(mutex_);
    return level_;
}

void Logger::log(const LogEvent& event, std::optional<Level> threshold)
{
    std::lock_guard lock(mutex_);
    if (event.level < threshold.value_or(level_))
        return;
    std::string text = event.text.id.empty() ? std::string{} : translator_->text(event.text);
    sink_->write(event, text);
}

} // namespace swp
