// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/config.hpp"
#include "core/crypto.hpp"
#include "core/keys.hpp"

#include <gtest/gtest.h>

#include <algorithm>

using namespace swp;

namespace {

struct Keys {
    std::string priv;
    std::string pub;
};

Keys new_keys()
{
    auto p = crypto::generate_key_pair();
    return {key_text(p->private_key), key_text(p->public_key)};
}

ConfigEnv posix_env()
{
    ConfigEnv env;
    env.socket_dir = "/run/switchyard-pipe";
    env.resolve = [](const std::string& l) {
        if (l == "both.example")
            return std::vector<std::string>{"10.0.0.1", "::1"};
        if (l == "bad.example")
            return std::vector<std::string>{};
        return std::vector<std::string>{l};
    };
    env.impersonation_allowed = [](const std::string& u) { return u != "5:5"; };
    return env;
}

ConfigEnv windows_env()
{
    ConfigEnv env;
    env.windows = true;
    env.unix_sockets = false;
    return env;
}

bool has_rule(const ConfigResult& r, const std::string& rule, const std::string& id)
{
    return std::any_of(r.errors.begin(), r.errors.end(),
                       [&](const ConfigIssue& i) { return i.rule == rule && i.message.id == id; });
}

std::string section(const std::string& kind, const Keys& own, const std::string& peer, const std::string& extra = {})
{
    return "[" + kind + "]\nprivate_key = " + own.priv + "\npublic_key = " + peer + "\npipe_name = db1\n" + extra;
}

} // namespace

TEST(Config, ValidDirectSetup)
{
    Keys s = new_keys(), c = new_keys();
    std::string text = "[General]\nlisten_port = 51820\nlog_level = DEBUG\nconnect_timeout = 10\n"
                       "keepalive_interval = 5\nkeepalive_timeout = 20\nretry_attempts = 3\nmax_connections = 7\n"
                       "listen = 127.0.0.1\nlisten = ::1\nrecover_timeout = 30\nresume_buffer = 64\n"
                       "shutdown_timeout = 60\n" +
                       section("Server", s, c.pub,
                               "mode = stream\nimpersonate_user = 1:2\nlog_level = WARN\nrecover_timeout = 0\n"
                               "resume_buffer = 128\n") +
                       section("Client", new_keys(), new_keys().pub,
                               "host = [::1]:51820\npipe_mode = 0660\npipe_owner = app\npipe_group = 7\n");
    auto r = parse_config(text, posix_env());
    ASSERT_TRUE(r.ok()) << r.errors[0].message.id << " " << r.errors[0].line;
    EXPECT_TRUE(r.warnings.empty());
    const auto& g = r.config.general;
    EXPECT_EQ(g.log_level, Level::debug);
    EXPECT_EQ(g.connect_timeout, 10u);
    EXPECT_EQ(g.keepalive_interval, 5u);
    EXPECT_EQ(g.keepalive_timeout, 20u);
    EXPECT_EQ(g.retry_attempts, 3u);
    EXPECT_EQ(g.max_connections, 7u);
    EXPECT_EQ(*g.listen_port, 51820);
    EXPECT_EQ(g.listen.size(), 2u);
    EXPECT_EQ(g.shutdown_timeout, 60u);
    ASSERT_EQ(r.config.sections.size(), 2u);
    const auto& srv = r.config.sections[0];
    EXPECT_EQ(srv.kind, SectionKind::server);
    EXPECT_EQ(srv.mode, PipeMode::stream);
    EXPECT_EQ(srv.pipe.path, "/run/switchyard-pipe/db1.sock");
    EXPECT_FALSE(srv.pipe.named_pipe);
    EXPECT_EQ(srv.impersonate_user, "1:2");
    EXPECT_EQ(*srv.log_level, Level::warn);
    EXPECT_EQ(srv.recover_timeout, 0u);
    EXPECT_EQ(srv.resume_buffer_kib, 128u);
    EXPECT_EQ(key_text(srv.own_public), key_text(*crypto::public_from_private(*parse_key_text(s.priv))));
    const auto& cli = r.config.sections[1];
    EXPECT_EQ(cli.kind, SectionKind::client);
    EXPECT_EQ(cli.host->host, "::1");
    EXPECT_EQ(cli.host->port, 51820);
    EXPECT_EQ(cli.pipe_mode, 0660u);
    EXPECT_EQ(cli.pipe_owner, "app");
    EXPECT_EQ(cli.pipe_group, "7");
    EXPECT_EQ(cli.recover_timeout, 30u);
    EXPECT_EQ(cli.resume_buffer_kib, 64u);
    EXPECT_FALSE(cli.log_level);
}

TEST(Config, WindowsNamedPipeDefaults)
{
    Keys s = new_keys();
    auto r = parse_config("[General]\nlisten_port=1\n" + section("Server", s, new_keys().pub,
                                                                 "impersonate_user = DOMAIN\\user\n"),
                          windows_env());
    ASSERT_TRUE(r.ok());
    const auto& srv = r.config.sections[0];
    EXPECT_TRUE(srv.pipe.named_pipe);
    EXPECT_EQ(srv.pipe.path, "\\\\.\\pipe\\db1");
    EXPECT_EQ(srv.mode, PipeMode::datagram);
    EXPECT_EQ(srv.recover_timeout, 300u);
}

TEST(Config, PipePaths)
{
    Keys s = new_keys();
    std::string head = "[General]\nlisten_port=1\n";
    auto r = parse_config(head + "[Server]\nprivate_key=" + s.priv + "\npublic_key=" + new_keys().pub +
                              "\npipe_name=/tmp/x.sock\n",
                          windows_env());
    EXPECT_TRUE(has_rule(r, "K-08", "err_cfg_no_unix_sockets"));
    auto env = windows_env();
    env.unix_sockets = true;
    r = parse_config(head + "[Server]\nprivate_key=" + s.priv + "\npublic_key=" + new_keys().pub +
                         "\npipe_name=C:\\p\\x.sock\nmode=datagram\n",
                     env);
    EXPECT_TRUE(has_rule(r, "K-08", "err_cfg_datagram_socket"));
    r = parse_config(head + "[Server]\nprivate_key=" + s.priv + "\npublic_key=" + new_keys().pub + "\npipe_name=" +
                         std::string(101, 'a') + "/\n",
                     posix_env());
    EXPECT_TRUE(has_rule(r, "K-06", "err_cfg_path_too_long"));
    auto noenv = posix_env();
    noenv.socket_dir.reset();
    r = parse_config(head + section("Server", s, new_keys().pub), noenv);
    EXPECT_TRUE(has_rule(r, "K-08", "err_cfg_no_socket_dir"));
    r = parse_config(head + "[Server]\nprivate_key=" + s.priv + "\npublic_key=" + new_keys().pub +
                         "\npipe_name=bad name\n",
                     posix_env());
    EXPECT_TRUE(has_rule(r, "K-08", "err_cfg_bad_pipe_name"));
    auto longdir = posix_env();
    longdir.socket_dir = std::string(95, 'd');
    r = parse_config(head + section("Server", s, new_keys().pub), longdir);
    EXPECT_TRUE(has_rule(r, "K-06", "err_cfg_path_too_long"));
}

TEST(Config, SyntaxAndValueErrors)
{
    Keys s = new_keys();
    std::string text = "stray = 1\n[General]\nlog_level = loud\nconnect_timeout = 0\nkeepalive_interval = x\n"
                       "listen_port = 70000\nlisten =\nlisten = a b\nlog_level = INFO\nnope = 1\n"
                       "[General]\n[Foo]\n[ReverseClients]\nhost = nohost\nhost = a:1\nhost = a:1\nother = 1\n"
                       "[ReverseClients]\n"
                       "[Server]\nprivate_key = short\npublic_key = short\npublic_key = " +
                       std::string(43, 'A') + "=\npipe_name = p\nmode = fast\npipe_mode = 0600\nhost = ::1\n"
                       "listen_port = 1\nlog_level = x\nrecover_timeout = -1\nunknown = 1\n"
                       "impersonate_user = abc\n"
                       "[Client]\nprivate_key = " +
                       s.priv + "\nprivate_key = " + s.priv + "\npipe_mode = 0800\npipe_owner =\n"
                       "impersonate_user = 1:1\n";
    auto r = parse_config(text, posix_env());
    auto ids = [&] {
        std::vector<std::string> v;
        for (const auto& e : r.errors)
            v.push_back(e.message.id);
        return v;
    }();
    auto count = [&](const std::string& id) { return std::count(ids.begin(), ids.end(), id); };
    EXPECT_EQ(count("err_ini_outside_section"), 1);
    EXPECT_EQ(count("err_cfg_bad_value"), 8); // log_level x2, listen x2, mode, impersonate, pipe_mode, pipe_owner
    EXPECT_EQ(count("err_cfg_out_of_range"), 4); // connect_timeout, keepalive_interval, listen_port, recover
    EXPECT_EQ(count("err_cfg_duplicate_key"), 2); // log_level, private_key
    EXPECT_EQ(count("err_cfg_unknown_key"), 5); // nope, other, pipe_mode and unknown in Server, impersonate in Client
    EXPECT_EQ(count("err_cfg_duplicate_section"), 2);
    EXPECT_EQ(count("err_cfg_unknown_section"), 1);
    EXPECT_EQ(count("err_cfg_bad_host"), 2);
    EXPECT_EQ(count("err_cfg_duplicate_value"), 1);
    EXPECT_EQ(count("err_cfg_bad_key"), 3);
    EXPECT_EQ(count("err_cfg_general_only"), 1);
    EXPECT_EQ(count("err_cfg_missing"), 3); // Server private_key, Client public_key, Client pipe_name
    EXPECT_EQ(count("err_cfg_unknown_key") + count("err_cfg_bad_value"), 13);
    EXPECT_TRUE(std::is_sorted(r.errors.begin(), r.errors.end(),
                               [](const ConfigIssue& a, const ConfigIssue& b) { return a.line < b.line; }));
}

TEST(Config, ImpersonationChecks)
{
    Keys s = new_keys();
    std::string head = "[General]\nlisten_port=1\n";
    auto r = parse_config(head + section("Server", s, new_keys().pub, "impersonate_user = 5:5\n"), posix_env());
    EXPECT_TRUE(has_rule(r, "K-08", "err_cfg_impersonation_denied"));
    for (const char* bad : {"1", "a:1", "1:", ":1", "1:1x", "9999999999:1"}) {
        r = parse_config(head + section("Server", s, new_keys().pub, std::string("impersonate_user = ") + bad + "\n"),
                         posix_env());
        EXPECT_TRUE(has_rule(r, "K-08", "err_cfg_bad_value")) << bad;
    }
    for (const char* bad : {"a/b", "x:y", "a\x01", ""}) {
        r = parse_config(head + section("Server", s, new_keys().pub, std::string("impersonate_user = ") + bad + "\n"),
                         windows_env());
        EXPECT_TRUE(has_rule(r, "K-08", "err_cfg_bad_value")) << bad;
    }
    r = parse_config(head + section("Server", s, new_keys().pub, "impersonate_user = S-1-5-18\n"), windows_env());
    EXPECT_TRUE(r.ok());
}

TEST(Config, K01DuplicatePeer)
{
    Keys a = new_keys(), b = new_keys(), p = new_keys();
    auto r = parse_config("[General]\nlisten_port=1\n" + section("Server", a, p.pub) + section("Server", b, p.pub),
                          posix_env());
    EXPECT_TRUE(has_rule(r, "K-01", "err_cfg_duplicate_peer"));
}

TEST(Config, K02ServerBehindNat)
{
    Keys a = new_keys();
    auto r = parse_config(section("Server", a, new_keys().pub, "host = gw:1\npublic_key = " + new_keys().pub + "\n"),
                          posix_env());
    EXPECT_TRUE(has_rule(r, "K-02", "err_cfg_host_not_reverse"));
    EXPECT_TRUE(has_rule(r, "K-02", "err_cfg_reverse_server_keys"));
    r = parse_config("[ReverseClients]\nhost = gw:1\n" + section("Server", a, new_keys().pub, "host = gw:1\n"),
                     posix_env());
    EXPECT_TRUE(r.ok());
    EXPECT_TRUE(r.warnings.empty());
}

TEST(Config, K03ListenPort)
{
    Keys a = new_keys();
    auto r = parse_config(section("Client", a, new_keys().pub), posix_env());
    EXPECT_TRUE(has_rule(r, "K-03", "err_cfg_listen_port_required"));
    r = parse_config("[General]\nlisten = 127.0.0.1\n", posix_env());
    EXPECT_TRUE(has_rule(r, "K-03", "err_cfg_listen_port_required"));
    r = parse_config(section("Client", a, new_keys().pub, "host = h:1\n"), posix_env());
    EXPECT_TRUE(r.ok());
}

TEST(Config, K04ListenAddresses)
{
    auto r = parse_config("[General]\nlisten_port=1\nlisten = *\nlisten = ::1\n", posix_env());
    EXPECT_TRUE(has_rule(r, "K-04", "err_cfg_listen_star"));
    r = parse_config("[General]\nlisten_port=1\nlisten = both.example\nlisten = ::1\nlisten = bad.example\n",
                     posix_env());
    EXPECT_TRUE(has_rule(r, "K-04", "err_cfg_listen_duplicate"));
    EXPECT_TRUE(has_rule(r, "K-04", "err_cfg_listen_unresolved"));
    ConfigEnv plain;
    plain.socket_dir = "/s";
    r = parse_config("[General]\nlisten_port=1\nlisten = *\n", plain);
    EXPECT_TRUE(r.ok());
    r = parse_config("[General]\nlisten_port=1\nlisten = a\nlisten = a\n", plain);
    EXPECT_TRUE(has_rule(r, "K-04", "err_cfg_listen_duplicate"));
}

TEST(Config, K10SelfPeer)
{
    Keys a = new_keys();
    auto r = parse_config("[General]\nlisten_port=1\n" + section("Server", a, a.pub), posix_env());
    EXPECT_TRUE(has_rule(r, "K-10", "err_cfg_self_peer"));
}

TEST(Config, KeepaliveAndWarnings)
{
    auto r = parse_config("[General]\nkeepalive_interval = 30\nkeepalive_timeout = 20\n", posix_env());
    EXPECT_TRUE(has_rule(r, "K-08", "err_cfg_out_of_range"));
    r = parse_config("[General]\nkeepalive_interval = 30\nkeepalive_timeout = 40\n[ReverseClients]\nhost = x:1\n",
                     posix_env());
    EXPECT_TRUE(r.ok());
    ASSERT_EQ(r.warnings.size(), 2u);
    EXPECT_EQ(r.warnings[0].message.id, "warn_cfg_keepalive");
    EXPECT_EQ(r.warnings[1].message.id, "warn_cfg_reverse_unused");
    r = parse_config("[ReverseClients]\n", posix_env());
    EXPECT_TRUE(has_rule(r, "K-08", "err_cfg_missing"));
}

TEST(Config, HostPort)
{
    auto a = parse_host_port("example.com:443");
    ASSERT_TRUE(a);
    EXPECT_EQ(a->host, "example.com");
    EXPECT_EQ(a->port, 443);
    auto b = parse_host_port("[fe80::1]:1");
    ASSERT_TRUE(b);
    EXPECT_EQ(b->host, "fe80::1");
    for (const char* bad : {"x", "x:", ":1", "x:0", "x:65536", "::1:5", "[::1]", "[::1]5", "[x]:1", "[::1:1",
                            "a b:1", "x:1a"})
        EXPECT_FALSE(parse_host_port(bad)) << bad;
}

TEST(Config, Names)
{
    EXPECT_EQ(section_name(SectionKind::client), "Client");
    EXPECT_EQ(section_name(SectionKind::server), "Server");
    EXPECT_EQ(mode_name(PipeMode::datagram), "datagram");
    EXPECT_EQ(mode_name(PipeMode::stream), "stream");
    EXPECT_TRUE(is_simple_name("a.B_c-9", 80));
    EXPECT_FALSE(is_simple_name("", 80));
    EXPECT_FALSE(is_simple_name("abc", 2));
    EXPECT_FALSE(is_simple_name("a b", 80));
}

TEST(Config, FormatIssue)
{
    Translator en;
    ConfigIssue i{12, "Server", "host", "K-02", make_error("err_cfg_host_not_reverse", {"gw:1"})};
    EXPECT_EQ(format_issue(i, "a.conf", en),
              "a.conf:12: [Server] host: " + en.text(i.message) + " (K-02)");
    ConfigIssue w{0, "", "", "", make_error("warn_cfg_keepalive")};
    EXPECT_EQ(format_issue(w, "a.conf", en), "a.conf: " + en.text(w.message));
}
