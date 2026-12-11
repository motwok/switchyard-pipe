// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "core/error.hpp"
#include "core/message.hpp"

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace swp {

enum class Level : std::uint8_t { debug, info, warn, error };

std::string_view level_name(Level level);
std::optional<Level> parse_level(std::string_view text);

struct Field {
    std::string key;
    std::string value;
    bool operator==(const Field&) const = default;
};

// One protocol event (LOG-4, LOG-5); text is the human message.
struct LogEvent {
    std::string name;
    Level level = Level::info;
    std::vector<Field> fields;
    Error text;
    LogEvent& add(std::string key, std::string value);
    const std::string* find(std::string_view key) const;
};

// Windows event ID (LOG-5); 0 for unknown names.
std::uint32_t event_id(std::string_view name);
// Event names in ID order (message table, L10N-2).
std::vector<std::string_view> event_names();

// "<event> key=value ..."; values with spaces, quotes or '=' are quoted.
std::string format_fields(const LogEvent& event);
// UTC seconds since 1970 as "2026-12-09T10:00:00Z" (LOG-2, STAT-3).
std::string iso8601(std::int64_t seconds);

// "<time> <LEVEL> <event> key=value ... <text>" (LOG-2).
std::string format_console_line(std::string_view time, const LogEvent& event, const std::string& text);

class LogSink {
public:
    virtual ~LogSink() = default;
    virtual void write(const LogEvent& event, const std::string& text) = 0;
};

// One line per event for -c (LOG-2).
class ConsoleSink : public LogSink {
public:
    ConsoleSink(std::function<void(std::string_view)> out, std::function<std::int64_t()> clock)
        : out_(std::move(out)), clock_(std::move(clock))
    {
    }
    void write(const LogEvent& event, const std::string& text) override
    {
        out_(format_console_line(iso8601(clock_()), event, text) + "\n");
    }

private:
    std::function<void(std::string_view)> out_;
    std::function<std::int64_t()> clock_;
};

// Filters by level (LOG-3) and serializes writes from several threads.
class Logger {
public:
    Logger(LogSink& sink, const Translator& translator, Level level = Level::info);
    void set_level(Level level);
    Level level() const;
    // Writes if event.level >= threshold (the section's or the global log_level).
    void log(const LogEvent& event, std::optional<Level> threshold = std::nullopt);

private:
    LogSink* sink_;
    const Translator* translator_;
    Level level_;
    mutable std::mutex mutex_;
};

} // namespace swp
