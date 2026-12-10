// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/config.hpp"

#include "core/crypto.hpp"
#include "core/ini.hpp"
#include "core/keys.hpp"

#include <algorithm>
#include <charconv>
#include <map>
#include <set>

namespace swp {

namespace {

constexpr std::size_t max_socket_path = 100;

struct Range {
    unsigned min;
    unsigned max;
};

const std::map<std::string, Range, std::less<>> general_numbers = {
    {"connect_timeout", {1, 3600}},   {"keepalive_interval", {1, 3600}}, {"keepalive_timeout", {1, 86400}},
    {"retry_attempts", {0, 1000000}}, {"max_connections", {1, 100000}},  {"listen_port", {1, 65535}},
    {"recover_timeout", {0, 86400}},  {"resume_buffer", {64, 1048576}},  {"shutdown_timeout", {1, 60}},
};

bool is_digits(std::string_view s)
{
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

std::optional<unsigned> to_unsigned(std::string_view s)
{
    unsigned v = 0;
    if (!is_digits(s) || s.size() > 9)
        return std::nullopt;
    std::from_chars(s.data(), s.data() + s.size(), v);
    return v;
}

class Checker {
public:
    Checker(ConfigResult& result) : r_(result) {}

    void error(int line, std::string_view section, std::string_view key, std::string rule, Error message)
    {
        r_.errors.push_back({line, std::string(section), std::string(key), std::move(rule), std::move(message)});
    }

    void warning(int line, std::string_view section, std::string_view key, Error message)
    {
        r_.warnings.push_back({line, std::string(section), std::string(key), {}, std::move(message)});
    }

    std::optional<unsigned> number(const IniSection& s, const IniEntry& e, Range range)
    {
        auto v = to_unsigned(e.value);
        if (!v || *v < range.min || *v > range.max) {
            error(e.line, s.name, e.key, "K-08",
                  make_error("err_cfg_out_of_range",
                             {e.key, e.value, std::to_string(range.min), std::to_string(range.max)}));
            return std::nullopt;
        }
        return v;
    }

    std::optional<Level> level(const IniSection& s, const IniEntry& e)
    {
        auto l = parse_level(e.value);
        if (!l)
            error(e.line, s.name, e.key, "K-08", make_error("err_cfg_bad_value", {e.key, e.value}));
        return l;
    }

private:
    ConfigResult& r_;
};

bool valid_user(std::string_view user, bool windows)
{
    if (!windows) {
        auto colon = user.find(':');
        return colon != std::string_view::npos && is_digits(user.substr(0, colon)) &&
               is_digits(user.substr(colon + 1)) && to_unsigned(user.substr(0, colon)) &&
               to_unsigned(user.substr(colon + 1));
    }
    return !user.empty() &&
           std::none_of(user.begin(), user.end(),
                        [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == '/' || c == ':'; });
}

struct PendingSection {
    Section section;
    bool has_private = false;
    bool has_pipe = false;
    bool has_public = false;
    bool explicit_mode = false;
    int mode_line = 0;
    bool own_recover = false;
    bool own_buffer = false;
};

void parse_section(const IniSection& s, SectionKind kind, const ConfigEnv& env, Checker& check,
                   std::vector<PendingSection>& out)
{
    PendingSection p;
    p.section.kind = kind;
    p.section.line = s.line;
    std::set<std::string, std::less<>> seen;
    bool server = kind == SectionKind::server;
    for (const auto& e : s.entries) {
        bool multi = e.key == "public_key" && server;
        if (!multi && !seen.insert(e.key).second) {
            check.error(e.line, s.name, e.key, "K-08", make_error("err_cfg_duplicate_key", {e.key}));
            continue;
        }
        if (e.key == "private_key") {
            auto key = parse_key_text(e.value);
            auto pub = key ? crypto::public_from_private(*key) : std::nullopt;
            if (!pub) {
                check.error(e.line, s.name, e.key, "K-08", make_error("err_cfg_bad_key", {e.key}));
                continue;
            }
            p.section.private_key = *key;
            p.section.own_public = *pub;
            p.has_private = true;
        } else if (e.key == "public_key") {
            p.has_public = true;
            auto key = parse_key_text(e.value);
            if (!key || !crypto::is_valid_public_key(*key)) {
                check.error(e.line, s.name, e.key, "K-08", make_error("err_cfg_bad_key", {e.key}));
                continue;
            }
            p.section.peers.push_back(*key);
        } else if (e.key == "pipe_name") {
            p.section.pipe_name = e.value;
            p.has_pipe = true;
        } else if (e.key == "mode") {
            if (e.value == "stream")
                p.section.mode = PipeMode::stream;
            else if (e.value == "datagram")
                p.section.mode = PipeMode::datagram;
            else {
                check.error(e.line, s.name, e.key, "K-08", make_error("err_cfg_bad_value", {e.key, e.value}));
                continue;
            }
            p.explicit_mode = true;
            p.mode_line = e.line;
        } else if (e.key == "pipe_mode" && !server) {
            bool octal = (e.value.size() == 3 || e.value.size() == 4) &&
                         std::all_of(e.value.begin(), e.value.end(), [](char c) { return c >= '0' && c <= '7'; });
            if (!octal) {
                check.error(e.line, s.name, e.key, "K-08", make_error("err_cfg_bad_value", {e.key, e.value}));
                continue;
            }
            unsigned v = 0;
            for (char c : e.value)
                v = v * 8 + static_cast<unsigned>(c - '0');
            p.section.pipe_mode = v;
        } else if ((e.key == "pipe_owner" || e.key == "pipe_group") && !server) {
            if (e.value.empty()) {
                check.error(e.line, s.name, e.key, "K-08", make_error("err_cfg_bad_value", {e.key, e.value}));
                continue;
            }
            (e.key == "pipe_owner" ? p.section.pipe_owner : p.section.pipe_group) = e.value;
        } else if (e.key == "impersonate_user" && server) {
            if (!valid_user(e.value, env.windows)) {
                check.error(e.line, s.name, e.key, "K-08", make_error("err_cfg_bad_value", {e.key, e.value}));
                continue;
            }
            if (env.impersonation_allowed && !env.impersonation_allowed(e.value)) {
                check.error(e.line, s.name, e.key, "K-08", make_error("err_cfg_impersonation_denied", {e.value}));
                continue;
            }
            p.section.impersonate_user = e.value;
        } else if (e.key == "host") {
            auto hp = parse_host_port(e.value);
            if (!hp) {
                check.error(e.line, s.name, e.key, "K-08", make_error("err_cfg_bad_host", {e.value}));
                continue;
            }
            p.section.host = *hp;
        } else if (e.key == "log_level") {
            p.section.log_level = check.level(s, e);
        } else if (e.key == "recover_timeout" || e.key == "resume_buffer") {
            auto v = check.number(s, e, general_numbers.find(e.key)->second);
            if (!v)
                continue;
            if (e.key == "recover_timeout") {
                p.section.recover_timeout = *v;
                p.own_recover = true;
            } else {
                p.section.resume_buffer_kib = *v;
                p.own_buffer = true;
            }
        } else if (general_numbers.contains(e.key) || e.key == "listen") {
            check.error(e.line, s.name, e.key, "K-08", make_error("err_cfg_general_only", {e.key}));
        } else {
            check.error(e.line, s.name, e.key, "K-08", make_error("err_cfg_unknown_key", {e.key}));
        }
    }
    if (!p.has_private)
        check.error(s.line, s.name, "private_key", "K-08", make_error("err_cfg_missing", {"private_key"}));
    if (!p.has_public)
        check.error(s.line, s.name, "public_key", "K-08", make_error("err_cfg_missing", {"public_key"}));
    if (!p.has_pipe)
        check.error(s.line, s.name, "pipe_name", "K-08", make_error("err_cfg_missing", {"pipe_name"}));
    out.push_back(std::move(p));
}

// PIPE-1, K-06, K-08 for one section; sets the pipe target and the default mode.
void resolve_pipe(PendingSection& p, const ConfigEnv& env, Checker& check)
{
    Section& s = p.section;
    std::string_view name = section_name(s.kind);
    bool path = s.pipe_name.find_first_of("/\\") != std::string::npos;
    if (!path) {
        if (!is_simple_name(s.pipe_name, 80)) {
            check.error(s.line, name, "pipe_name", "K-08", make_error("err_cfg_bad_pipe_name", {s.pipe_name}));
            return;
        }
        if (!env.windows && !env.socket_dir) {
            check.error(s.line, name, "pipe_name", "K-08", make_error("err_cfg_no_socket_dir", {s.pipe_name}));
            return;
        }
        s.pipe = env.windows ? PipeTarget{true, "\\\\.\\pipe\\" + s.pipe_name}
                             : PipeTarget{false, *env.socket_dir + "/" + s.pipe_name + ".sock"};
    } else {
        if (!env.unix_sockets) {
            check.error(s.line, name, "pipe_name", "K-08", make_error("err_cfg_no_unix_sockets", {s.pipe_name}));
            return;
        }
        s.pipe = {false, s.pipe_name};
    }
    if (!s.pipe.named_pipe && s.pipe.path.size() > max_socket_path)
        check.error(s.line, name, "pipe_name", "K-06", make_error("err_cfg_path_too_long", {s.pipe.path}));
    if (!p.explicit_mode)
        s.mode = s.pipe.named_pipe ? PipeMode::datagram : PipeMode::stream;
    else if (!s.pipe.named_pipe && s.mode == PipeMode::datagram)
        check.error(p.mode_line, name, "mode", "K-08", make_error("err_cfg_datagram_socket"));
}

} // namespace

std::string_view section_name(SectionKind kind)
{
    return kind == SectionKind::server ? "Server" : "Client";
}

std::string_view mode_name(PipeMode mode)
{
    return mode == PipeMode::stream ? "stream" : "datagram";
}

std::optional<HostPort> parse_host_port(std::string_view text)
{
    HostPort hp;
    hp.text = std::string(text);
    std::string_view port;
    if (text.starts_with('[')) {
        auto close = text.find(']');
        if (close == std::string_view::npos || close + 1 >= text.size() || text[close + 1] != ':')
            return std::nullopt;
        hp.host = std::string(text.substr(1, close - 1));
        port = text.substr(close + 2);
        if (hp.host.find(':') == std::string::npos)
            return std::nullopt;
    } else {
        auto colon = text.rfind(':');
        if (colon == std::string_view::npos)
            return std::nullopt;
        hp.host = std::string(text.substr(0, colon));
        port = text.substr(colon + 1);
        if (hp.host.find(':') != std::string::npos)
            return std::nullopt;
    }
    auto p = to_unsigned(port);
    if (hp.host.empty() || !p || *p < 1 || *p > 65535 ||
        hp.host.find_first_of(" \t/[]") != std::string::npos)
        return std::nullopt;
    hp.port = static_cast<std::uint16_t>(*p);
    return hp;
}

bool is_simple_name(std::string_view name, std::size_t max_length)
{
    if (name.empty() || name.size() > max_length)
        return false;
    return std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
               c == '-';
    });
}

ConfigResult parse_config(std::string_view text, const ConfigEnv& env)
{
    ConfigResult result;
    Checker check(result);
    Config& cfg = result.config;
    IniDocument ini = parse_ini(text);
    for (const auto& e : ini.errors)
        check.error(e.line, {}, {}, "K-08", e.message);

    bool have_general = false;
    bool have_reverse = false;
    std::vector<PendingSection> pending;
    int keepalive_timeout_line = 0;
    std::optional<unsigned> keepalive_timeout;
    std::map<std::string, int, std::less<>> reverse_lines;

    for (const auto& s : ini.sections) {
        if (s.name == "General" || s.name == "ReverseClients") {
            bool& have = s.name == "General" ? have_general : have_reverse;
            if (have) {
                check.error(s.line, s.name, {}, "K-08", make_error("err_cfg_duplicate_section", {s.name}));
                continue;
            }
            have = true;
        }
        if (s.name == "General") {
            std::set<std::string, std::less<>> seen;
            for (const auto& e : s.entries) {
                if (e.key != "listen" && !seen.insert(e.key).second) {
                    check.error(e.line, s.name, e.key, "K-08", make_error("err_cfg_duplicate_key", {e.key}));
                    continue;
                }
                auto range = general_numbers.find(e.key);
                if (e.key == "log_level") {
                    if (auto l = check.level(s, e))
                        cfg.general.log_level = *l;
                } else if (e.key == "listen") {
                    if (e.value.empty() || e.value.find(' ') != std::string::npos)
                        check.error(e.line, s.name, e.key, "K-08", make_error("err_cfg_bad_value", {e.key, e.value}));
                    else
                        cfg.general.listen.push_back(e.value);
                } else if (range != general_numbers.end()) {
                    auto v = check.number(s, e, range->second);
                    if (!v)
                        continue;
                    if (e.key == "connect_timeout")
                        cfg.general.connect_timeout = *v;
                    else if (e.key == "keepalive_interval")
                        cfg.general.keepalive_interval = *v;
                    else if (e.key == "keepalive_timeout") {
                        keepalive_timeout = *v;
                        keepalive_timeout_line = e.line;
                    } else if (e.key == "retry_attempts")
                        cfg.general.retry_attempts = *v;
                    else if (e.key == "max_connections")
                        cfg.general.max_connections = *v;
                    else if (e.key == "listen_port") {
                        cfg.general.listen_port = static_cast<std::uint16_t>(*v);
                    } else if (e.key == "recover_timeout")
                        cfg.general.recover_timeout = *v;
                    else if (e.key == "resume_buffer")
                        cfg.general.resume_buffer_kib = *v;
                    else
                        cfg.general.shutdown_timeout = *v;
                } else {
                    check.error(e.line, s.name, e.key, "K-08", make_error("err_cfg_unknown_key", {e.key}));
                }
            }
        } else if (s.name == "ReverseClients") {
            for (const auto& e : s.entries) {
                if (e.key != "host") {
                    check.error(e.line, s.name, e.key, "K-08", make_error("err_cfg_unknown_key", {e.key}));
                    continue;
                }
                auto hp = parse_host_port(e.value);
                if (!hp) {
                    check.error(e.line, s.name, e.key, "K-08", make_error("err_cfg_bad_host", {e.value}));
                    continue;
                }
                if (!reverse_lines.emplace(hp->text, e.line).second) {
                    check.error(e.line, s.name, e.key, "K-08", make_error("err_cfg_duplicate_value", {e.key, e.value}));
                    continue;
                }
                cfg.reverse_clients.push_back(*hp);
            }
            if (s.entries.empty())
                check.error(s.line, s.name, "host", "K-08", make_error("err_cfg_missing", {"host"}));
        } else if (s.name == "Server" || s.name == "Client") {
            parse_section(s, s.name == "Server" ? SectionKind::server : SectionKind::client, env, check, pending);
        } else {
            check.error(s.line, s.name, {}, "K-08", make_error("err_cfg_unknown_section", {s.name}));
        }
    }

    if (keepalive_timeout) {
        if (*keepalive_timeout < cfg.general.keepalive_interval)
            check.error(keepalive_timeout_line, "General", "keepalive_timeout", "K-08",
                        make_error("err_cfg_out_of_range",
                                   {"keepalive_timeout", std::to_string(*keepalive_timeout),
                                    std::to_string(cfg.general.keepalive_interval), "86400"}));
        else
            cfg.general.keepalive_timeout = *keepalive_timeout;
    }
    if (cfg.general.keepalive_timeout < 2 * cfg.general.keepalive_interval)
        check.warning(keepalive_timeout_line, "General", "keepalive_timeout", make_error("warn_cfg_keepalive"));

    // Section defaults from [General] (CFG-4).
    for (auto& p : pending) {
        if (!p.own_recover)
            p.section.recover_timeout = cfg.general.recover_timeout;
        if (!p.own_buffer)
            p.section.resume_buffer_kib = cfg.general.resume_buffer_kib;
        if (p.has_pipe)
            resolve_pipe(p, env, check);
    }

    // K-01: every public_key once in the file.
    std::map<Key32, int> peer_lines;
    for (const auto& p : pending)
        for (const auto& k : p.section.peers)
            if (!peer_lines.emplace(k, p.section.line).second)
                check.error(p.section.line, section_name(p.section.kind), "public_key", "K-01",
                            make_error("err_cfg_duplicate_peer", {short_key(k)}));

    // K-10: no section has itself as peer.
    for (const auto& p : pending)
        if (p.has_private && peer_lines.contains(p.section.own_public))
            check.error(p.section.line, section_name(p.section.kind), "private_key", "K-10",
                        make_error("err_cfg_self_peer", {short_key(p.section.own_public)}));

    // K-02: a [Server] with host is behind NAT: host in [ReverseClients], exactly one peer.
    for (const auto& p : pending) {
        const Section& s = p.section;
        if (s.kind != SectionKind::server || !s.host)
            continue;
        if (!reverse_lines.contains(s.host->text))
            check.error(s.line, "Server", "host", "K-02", make_error("err_cfg_host_not_reverse", {s.host->text}));
        if (s.peers.size() > 1)
            check.error(s.line, "Server", "public_key", "K-02", make_error("err_cfg_reverse_server_keys"));
    }

    // K-03: accepting needs listen_port.
    if (!cfg.general.listen_port) {
        bool needs = !cfg.general.listen.empty();
        int line = 0;
        for (const auto& p : pending)
            if (!p.section.host && !needs) {
                needs = true;
                line = p.section.line;
            }
        if (needs)
            check.error(line, "General", "listen_port", "K-03", make_error("err_cfg_listen_port_required"));
    }

    // K-04: listen addresses unique after resolution; '*' alone.
    bool star = std::find(cfg.general.listen.begin(), cfg.general.listen.end(), "*") != cfg.general.listen.end();
    if (star && cfg.general.listen.size() > 1)
        check.error(0, "General", "listen", "K-04", make_error("err_cfg_listen_star"));
    else if (!star) {
        std::set<std::string> addresses;
        for (const auto& l : cfg.general.listen) {
            auto resolved = env.resolve ? env.resolve(l) : std::vector<std::string>{l};
            if (resolved.empty())
                check.error(0, "General", "listen", "K-04", make_error("err_cfg_listen_unresolved", {l}));
            for (const auto& a : resolved)
                if (!addresses.insert(a).second)
                    check.error(0, "General", "listen", "K-04", make_error("err_cfg_listen_duplicate", {l, a}));
        }
    }

    // CFG-10: [ReverseClients] host used by no section.
    for (const auto& hp : cfg.reverse_clients) {
        bool used = std::any_of(pending.begin(), pending.end(), [&](const PendingSection& p) {
            return p.section.host && p.section.host->text == hp.text;
        });
        if (!used)
            check.warning(reverse_lines[hp.text], "ReverseClients", "host",
                          make_error("warn_cfg_reverse_unused", {hp.text}));
    }

    for (auto& p : pending)
        cfg.sections.push_back(std::move(p.section));
    std::stable_sort(result.errors.begin(), result.errors.end(),
                     [](const ConfigIssue& a, const ConfigIssue& b) { return a.line < b.line; });
    return result;
}

std::string format_issue(const ConfigIssue& issue, std::string_view file, const Translator& translator)
{
    std::string out(file);
    if (issue.line > 0)
        out += ":" + std::to_string(issue.line);
    out += ":";
    if (!issue.section.empty())
        out += " [" + issue.section + "]";
    if (!issue.key.empty())
        out += " " + issue.key;
    if (!issue.section.empty() || !issue.key.empty())
        out += ":";
    out += " " + translator.text(issue.message);
    if (!issue.rule.empty())
        out += " (" + issue.rule + ")";
    return out;
}

} // namespace swp
