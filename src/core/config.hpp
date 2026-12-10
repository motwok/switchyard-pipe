// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "core/bytes.hpp"
#include "core/error.hpp"
#include "core/log.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace swp {

enum class SectionKind : std::uint8_t { server, client };
enum class PipeMode : std::uint8_t { stream = 0, datagram = 1 };

std::string_view section_name(SectionKind kind);
std::string_view mode_name(PipeMode mode);

// "host:port" or "[v6]:port" (CFG-5).
struct HostPort {
    std::string text; // as written; compared as text (CFG-6)
    std::string host;
    std::uint16_t port = 0;
};

std::optional<HostPort> parse_host_port(std::string_view text);

struct PipeTarget {
    bool named_pipe = false;
    std::string path; // Named Pipe: \\.\pipe\<name>; Unix socket: file path
};

struct Section {
    SectionKind kind = SectionKind::server;
    int line = 0;
    Key32 private_key{};
    Key32 own_public{};
    std::vector<Key32> peers; // [Client]: exactly one
    std::string pipe_name;
    PipeTarget pipe;
    PipeMode mode = PipeMode::stream;
    unsigned pipe_mode = 0600;
    std::string pipe_owner;
    std::string pipe_group;
    std::string impersonate_user;
    std::optional<HostPort> host;
    std::optional<Level> log_level;
    unsigned recover_timeout = 300;
    unsigned resume_buffer_kib = 1024;
};

struct General {
    Level log_level = Level::info;
    unsigned connect_timeout = 60;
    unsigned keepalive_interval = 15;
    unsigned keepalive_timeout = 60;
    unsigned retry_attempts = 0;
    unsigned max_connections = 100;
    std::optional<std::uint16_t> listen_port;
    std::vector<std::string> listen; // empty: all addresses
    unsigned recover_timeout = 300;
    unsigned resume_buffer_kib = 1024;
    unsigned shutdown_timeout = 5;
};

struct Config {
    General general;
    std::vector<Section> sections;
    std::vector<HostPort> reverse_clients;
};

// A violated rule (K-xx) or a warning (CFG-10) with its location.
struct ConfigIssue {
    int line = 0;
    std::string section; // "Server", "Client", "General", "ReverseClients" or empty
    std::string key;
    std::string rule;    // "K-01" .. "K-10"; empty for warnings
    Error message;
};

// What the checks need from the system.
struct ConfigEnv {
    bool windows = false;
    // Windows 10 1803 / Server 2019 and later; always true elsewhere.
    bool unix_sockets = true;
    // Socket directory of the instance (PIPE-5); none: names without a path are errors.
    std::optional<std::string> socket_dir;
    // IMP-3: may the process open pipes as this account?
    std::function<bool(const std::string& user)> impersonation_allowed;
    // K-04: addresses of a listen entry; empty if it does not resolve.
    std::function<std::vector<std::string>(const std::string& listen)> resolve;
};

struct ConfigResult {
    Config config;
    std::vector<ConfigIssue> errors;
    std::vector<ConfigIssue> warnings;
    bool ok() const { return errors.empty(); }
};

// CFG-1 .. CFG-10.
ConfigResult parse_config(std::string_view text, const ConfigEnv& env);

// Pipe and instance names without a path: A-Z a-z 0-9 . _ - (PIPE-1, SVC-8).
bool is_simple_name(std::string_view name, std::size_t max_length);

// "file:line: [Section] key: text (K-xx)" (CLI-3).
std::string format_issue(const ConfigIssue& issue, std::string_view file, const Translator& translator);

} // namespace swp
