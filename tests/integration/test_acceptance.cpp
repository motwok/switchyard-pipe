// SPDX-License-Identifier: AGPL-3.0-or-later
// Acceptance cases A-01 .. A-20 (spec TST-4) with real instances over loopback.
#include "harness.hpp"

#include <chrono>

#ifdef _WIN32
#include "platform/windows/win.hpp"
#else
#include <unistd.h>
#endif

using namespace it;
using swp::PipeMode;

namespace {

std::string pattern(std::size_t n, char seed)
{
    std::string s(n, '\0');
    for (std::size_t i = 0; i < n; ++i)
        s[i] = static_cast<char>(seed + (i * 7 + i / 251) % 61);
    return s;
}

std::map<std::string, std::string> fast_retry()
{
    return {{"SWITCHYARD_PIPE_TEST_BACKOFF_MS", "300"}};
}

class Acceptance : public it::Test {
protected:
    KeyPair a = genkey(), b = genkey();
    std::uint16_t port = free_port();

    // [Server] of key a for the peer b on this port; the client [Client] of key b dials it.
    std::string server_conf(const std::string& pipe, const std::string& extra_general = "",
                            const std::string& extra_section = "")
    {
        return "[General]\nlog_level = DEBUG\nlisten_port = " + std::to_string(port) + "\nlisten = 127.0.0.1\n" +
               extra_general + "[Server]\nprivate_key = " + a.private_key + "\npublic_key = " + b.public_key +
               "\npipe_name = " + pipe + "\n" + extra_section;
    }
    std::string client_conf(const std::string& pipe, std::uint16_t to, const std::string& extra_general = "",
                            const std::string& extra_section = "")
    {
        return "[General]\nlog_level = DEBUG\n" + extra_general + "[Client]\nprivate_key = " + b.private_key +
               "\npublic_key = " + a.public_key + "\npipe_name = " + pipe + "\nhost = 127.0.0.1:" + std::to_string(to) +
               "\n" + extra_section;
    }

    // Sends text through the client application and waits for the echo.
    bool round_trip(Peer& app, const std::string& text)
    {
        auto before = app.data.size();
        app.send(text);
        return until(*p, [&] { return app.data.size() >= before + text.size() || app.ended; }) &&
               app.data.substr(before) == text;
    }
};

} // namespace

// A-01: data in both directions, unchanged and in order.
TEST_F(Acceptance, A01_DirectBothDirections)
{
    App svc(*p, pipe("svc"), PipeMode::stream);
    svc.serve(true);
    Instance s(dir, "server", server_conf(svc.name()));
    Instance c(dir, "client", client_conf(pipe("app"), port));
    s.start();
    ASSERT_TRUE(wait_log(s, "started"));
    c.start();
    ASSERT_TRUE(wait_log(c, "started"));
    App app(*p, pipe("app"), PipeMode::stream);
    auto peer = app.open();
    ASSERT_TRUE(peer);
    EXPECT_TRUE(round_trip(*peer, "hello"));
    EXPECT_TRUE(round_trip(*peer, pattern(3 << 20, 'a')));
    peer->stream->close();
    EXPECT_TRUE(wait_log(s, "connection_closed"));
}

// A-02: three applications at the same pipe, three separate connections without mixed data.
TEST_F(Acceptance, A02_ThreeApplications)
{
    App svc(*p, pipe("svc"), PipeMode::stream);
    svc.serve(true);
    Instance s(dir, "server", server_conf(svc.name()));
    Instance c(dir, "client", client_conf(pipe("app"), port));
    s.start();
    ASSERT_TRUE(wait_log(s, "started"));
    c.start();
    App app(*p, pipe("app"), PipeMode::stream);
    std::vector<std::shared_ptr<Peer>> peers;
    for (int i = 0; i < 3; ++i) {
        peers.push_back(app.open());
        ASSERT_TRUE(peers.back());
    }
    for (int i = 0; i < 3; ++i)
        peers[i]->send(pattern(200000, static_cast<char>('a' + i)));
    EXPECT_TRUE(until(*p, [&] {
        for (auto& peer : peers)
            if (peer->data.size() < 200000)
                return false;
        return true;
    }));
    for (int i = 0; i < 3; ++i)
        EXPECT_EQ(peers[i]->data, pattern(200000, static_cast<char>('a' + i))) << i;
    EXPECT_EQ(svc.clients.size(), 3u);
    EXPECT_EQ(s.count("connection_opened"), 3u);
}

// A-03: server behind NAT, then client behind NAT: one persistent control channel, three data connections.
TEST_F(Acceptance, A03_BehindNat)
{
    for (bool server_behind : {true, false}) {
        SCOPED_TRACE(server_behind ? "server behind NAT" : "client behind NAT");
        auto other = free_port();
        App svc(*p, pipe(server_behind ? "svc1" : "svc2"), PipeMode::stream);
        svc.serve(true);
        std::string server, client;
        if (server_behind) {
            // The server has no listen_port and keeps a channel to the client.
            server = "[General]\nlog_level = DEBUG\n[ReverseClients]\nhost = 127.0.0.1:" + std::to_string(other) +
                     "\n[Server]\nprivate_key = " + a.private_key + "\npublic_key = " + b.public_key +
                     "\npipe_name = " + svc.name() + "\nhost = 127.0.0.1:" + std::to_string(other) + "\n";
            client = "[General]\nlog_level = DEBUG\nlisten_port = " + std::to_string(other) +
                     "\nlisten = 127.0.0.1\n[Client]\nprivate_key = " + b.private_key +
                     "\npublic_key = " + a.public_key + "\npipe_name = " + pipe("app1") + "\n";
        } else {
            server = server_conf(svc.name());
            client =
                client_conf(pipe("app2"), port) + "[ReverseClients]\nhost = 127.0.0.1:" + std::to_string(port) + "\n";
        }
        Instance s(dir, server_behind ? "s1" : "s2", server);
        Instance c(dir, server_behind ? "c1" : "c2", client);
        s.start();
        c.start();
        auto& nat = server_behind ? s : c;
        ASSERT_TRUE(wait_log(nat, "control_connected"));
        ASSERT_TRUE(wait_log(server_behind ? c : s, "control_connected")); // both ends have the channel
        App app(*p, pipe(server_behind ? "app1" : "app2"), PipeMode::stream);
        std::vector<std::shared_ptr<Peer>> peers;
        for (int i = 0; i < 3; ++i) {
            // Until the ANNOUNCE has arrived the listening end has no channel for the client (CTL-8, CTL-9).
            for (int attempt = 0; attempt < 50; ++attempt) {
                peers.push_back(app.open());
                ASSERT_TRUE(peers.back());
                if (i > 0 || round_trip(*peers.back(), "nat 0"))
                    break;
                peers.pop_back();
            }
            if (i > 0) {
                EXPECT_TRUE(round_trip(*peers.back(), "nat " + std::to_string(i)));
            }
        }
        ASSERT_EQ(peers.size(), 3u);
        EXPECT_EQ(svc.clients.size(), 3u);
        EXPECT_EQ(nat.count("control_connected"), 1u);
        EXPECT_EQ((server_behind ? c : s).count("control_connected"), 1u);
    }
}

// A-04: the persistent control channel breaks and comes back; the data connection keeps running.
TEST_F(Acceptance, A04_ControlChannelReconnects)
{
    auto listen = free_port();
    TcpProxy proxy(*p, listen);
    App svc(*p, pipe("svc"), PipeMode::stream);
    svc.serve(true);
    auto hop = "127.0.0.1:" + std::to_string(proxy.port());
    Instance s(dir, "server",
               "[General]\nlog_level = DEBUG\n[ReverseClients]\nhost = " + hop +
                   "\n[Server]\nprivate_key = " + a.private_key + "\npublic_key = " + b.public_key +
                   "\npipe_name = " + svc.name() + "\nhost = " + hop + "\n",
               fast_retry());
    Instance c(dir, "client",
               "[General]\nlog_level = DEBUG\nlisten_port = " + std::to_string(listen) +
                   "\nlisten = 127.0.0.1\n[Client]\nprivate_key = " + b.private_key + "\npublic_key = " + a.public_key +
                   "\npipe_name = " + pipe("app") + "\n");
    c.start();
    ASSERT_TRUE(wait_log(c, "started"));
    s.start();
    ASSERT_TRUE(wait_log(s, "control_connected"));
    App app(*p, pipe("app"), PipeMode::stream);
    auto peer = app.open();
    ASSERT_TRUE(peer);
    ASSERT_TRUE(round_trip(*peer, "before"));
    proxy.cut(0); // the control channel was the first connection
    ASSERT_TRUE(wait_log(s, "control_connected", 2));
    EXPECT_TRUE(round_trip(*peer, "after"));
    EXPECT_EQ(s.count("connection_closed"), 0u);
}

// A-05: a peer with an unknown key is refused and logged; no pipe is opened.
TEST_F(Acceptance, A05_UnknownKey)
{
    App svc(*p, pipe("svc"), PipeMode::stream);
    svc.serve(true);
    auto stranger = genkey();
    Instance s(dir, "server", server_conf(svc.name()));
    Instance c(dir, "client",
               "[General]\nlog_level = DEBUG\n[Client]\nprivate_key = " + stranger.private_key + "\npublic_key = " +
                   a.public_key + "\npipe_name = " + pipe("app") + "\nhost = 127.0.0.1:" + std::to_string(port) + "\n");
    s.start();
    ASSERT_TRUE(wait_log(s, "started"));
    c.start();
    App app(*p, pipe("app"), PipeMode::stream);
    auto peer = app.open();
    ASSERT_TRUE(peer);
    EXPECT_TRUE(until(*p, [&] { return peer->ended; }));
    EXPECT_TRUE(wait_log(s, "auth_failed"));
    EXPECT_TRUE(svc.clients.empty());
}

// A-07: two [Server] with different private keys at the same port; each client reaches its server.
TEST_F(Acceptance, A07_TwoServersOnePort)
{
    auto a2 = genkey(), b2 = genkey();
    App svc1(*p, pipe("svc1"), PipeMode::stream), svc2(*p, pipe("svc2"), PipeMode::stream);
    svc1.serve(false);
    svc2.serve(false);
    Instance s(dir, "server",
               server_conf(svc1.name()) + "[Server]\nprivate_key = " + a2.private_key +
                   "\npublic_key = " + b2.public_key + "\npipe_name = " + svc2.name() + "\n");
    Instance c1(dir, "client1", client_conf(pipe("app1"), port));
    Instance c2(dir, "client2",
                "[General]\nlog_level = DEBUG\n[Client]\nprivate_key = " + b2.private_key +
                    "\npublic_key = " + a2.public_key + "\npipe_name = " + pipe("app2") +
                    "\nhost = 127.0.0.1:" + std::to_string(port) + "\n");
    s.start();
    ASSERT_TRUE(wait_log(s, "started"));
    c1.start();
    c2.start();
    App app1(*p, pipe("app1"), PipeMode::stream), app2(*p, pipe("app2"), PipeMode::stream);
    auto p1 = app1.open(), p2 = app2.open();
    ASSERT_TRUE(p1 && p2);
    p1->send("one");
    p2->send("two");
    EXPECT_TRUE(until(*p, [&] {
        return svc1.clients.size() == 1 && svc2.clients.size() == 1 && svc1.clients[0]->data == "one" &&
               svc2.clients[0]->data == "two";
    }));
}

// A-08: one connection over max_connections is refused and logged; the others keep running.
TEST_F(Acceptance, A08_MaxConnections)
{
    App svc(*p, pipe("svc"), PipeMode::stream);
    svc.serve(true);
    Instance s(dir, "server", server_conf(svc.name(), "max_connections = 2\n"));
    Instance c(dir, "client", client_conf(pipe("app"), port));
    s.start();
    ASSERT_TRUE(wait_log(s, "started"));
    c.start();
    App app(*p, pipe("app"), PipeMode::stream);
    auto p1 = app.open(), p2 = app.open();
    ASSERT_TRUE(p1 && p2);
    ASSERT_TRUE(round_trip(*p1, "1") && round_trip(*p2, "2"));
    auto p3 = app.open();
    ASSERT_TRUE(p3);
    EXPECT_TRUE(until(*p, [&] { return p3->ended; }));
    EXPECT_TRUE(wait_log(s, "max_connections_reached"));
    EXPECT_TRUE(round_trip(*p1, "still 1"));
    EXPECT_TRUE(round_trip(*p2, "still 2"));
}

// A-09: TCP connections without TLS are closed after connect_timeout; pipe connections keep running.
TEST_F(Acceptance, A09_IdleTcpConnections)
{
    App svc(*p, pipe("svc"), PipeMode::stream);
    svc.serve(true);
    Instance s(dir, "server", server_conf(svc.name(), "connect_timeout = 2\n"));
    Instance c(dir, "client", client_conf(pipe("app"), port));
    s.start();
    ASSERT_TRUE(wait_log(s, "started"));
    c.start();
    App app(*p, pipe("app"), PipeMode::stream);
    auto peer = app.open();
    ASSERT_TRUE(peer && round_trip(*peer, "first"));
    std::vector<std::shared_ptr<Peer>> idle;
    for (int i = 0; i < 20; ++i) {
        auto raw = std::make_shared<Peer>();
        p->net().connect("127.0.0.1", port, [raw](StreamPtr st) { raw->take(std::move(st)); });
        idle.push_back(raw);
    }
    auto start = std::chrono::steady_clock::now();
    EXPECT_TRUE(until(*p, [&] {
        for (auto& r : idle)
            if (!r->ended)
                return false;
        return true;
    }));
    auto took = std::chrono::steady_clock::now() - start;
    EXPECT_GE(took, std::chrono::milliseconds(1500));
    EXPECT_LT(took, std::chrono::seconds(10));
    EXPECT_TRUE(round_trip(*peer, "second"));
}

// A-10: a large amount of data, then the pipe closes at once: everything arrives, then the other side closes.
TEST_F(Acceptance, A10_LargeTransferThenClose)
{
    App svc(*p, pipe("svc"), PipeMode::stream);
    svc.serve(false);
    Instance s(dir, "server", server_conf(svc.name()));
    Instance c(dir, "client", client_conf(pipe("app"), port));
    s.start();
    ASSERT_TRUE(wait_log(s, "started"));
    c.start();
    App app(*p, pipe("app"), PipeMode::stream);
    auto peer = app.open();
    ASSERT_TRUE(peer);
    auto big = pattern(16 << 20, 'x');
    peer->send(big);
    peer->stream->close();
    ASSERT_TRUE(until(
        *p, [&] { return svc.clients.size() == 1 && svc.clients[0]->ended; }, Millis(60000)))
        << "received " << (svc.clients.empty() ? 0 : svc.clients[0]->data.size()) << ", queued "
        << peer->stream->queued();
    EXPECT_EQ(svc.clients[0]->data.size(), big.size());
    EXPECT_TRUE(svc.clients[0]->data == big);
    EXPECT_FALSE(svc.clients[0]->error);
}

// A-11: two messages right after each other over Named Pipes stay two messages (Windows).
TEST_F(Acceptance, A11_DatagramsStaySeparate)
{
    if (!windows())
        GTEST_SKIP() << "Named Pipes";
    App svc(*p, pipe("svc", true), PipeMode::datagram);
    svc.serve(false);
    Instance s(dir, "server", server_conf(svc.name()));
    Instance c(dir, "client", client_conf(pipe("app", true), port));
    s.start();
    ASSERT_TRUE(wait_log(s, "started"));
    c.start();
    App app(*p, pipe("app", true), PipeMode::datagram);
    auto peer = app.open();
    ASSERT_TRUE(peer);
    peer->send("first message");
    peer->send("second");
    ASSERT_TRUE(until(*p, [&] { return svc.clients.size() == 1 && svc.clients[0]->messages.size() >= 2; }));
    EXPECT_EQ(svc.clients[0]->messages, (std::vector<std::size_t>{13, 6}));
    EXPECT_EQ(svc.clients[0]->data, "first messagesecond");
}

// A-12: 65535 bytes arrive as one message, 65536 bytes end the connection (Windows).
TEST_F(Acceptance, A12_DatagramSizeLimit)
{
    if (!windows())
        GTEST_SKIP() << "Named Pipes";
    App svc(*p, pipe("svc", true), PipeMode::datagram);
    svc.serve(false);
    Instance s(dir, "server", server_conf(svc.name()));
    Instance c(dir, "client", client_conf(pipe("app", true), port));
    s.start();
    ASSERT_TRUE(wait_log(s, "started"));
    c.start();
    App app(*p, pipe("app", true), PipeMode::datagram);
    auto peer = app.open();
    ASSERT_TRUE(peer);
    peer->send(pattern(65535, 'm'));
    ASSERT_TRUE(until(*p, [&] { return svc.clients.size() == 1 && !svc.clients[0]->messages.empty(); }));
    EXPECT_EQ(svc.clients[0]->messages, (std::vector<std::size_t>{65535}));
    peer->send(pattern(65536, 'n'));
    EXPECT_TRUE(until(*p, [&] { return peer->ended && svc.clients[0]->ended; }));
    EXPECT_TRUE(wait_log(c, "message_too_large"));
    EXPECT_EQ(svc.clients[0]->messages.size(), 1u);
}

// A-13: client datagram, server stream: refused with MODE_MISMATCH.
TEST_F(Acceptance, A13_ModeMismatch)
{
    if (!windows())
        GTEST_SKIP() << "datagram needs Named Pipes";
    App svc(*p, pipe("svc", true), PipeMode::stream);
    svc.serve(true);
    Instance s(dir, "server", server_conf(svc.name(), "", "mode = stream\n"));
    Instance c(dir, "client", client_conf(pipe("app", true), port));
    s.start();
    ASSERT_TRUE(wait_log(s, "started"));
    c.start();
    App app(*p, pipe("app", true), PipeMode::datagram);
    auto peer = app.open();
    ASSERT_TRUE(peer);
    EXPECT_TRUE(until(*p, [&] { return peer->ended; }));
    EXPECT_TRUE(wait_log(c, "connection_rejected"));
    EXPECT_NE(c.log().find("MODE_MISMATCH"), std::string::npos);
    EXPECT_TRUE(svc.clients.empty());
}

// A-15: one faulty file per rule; -t reports it and returns 1.
TEST_F(Acceptance, A15_CheckRules)
{
    auto c = genkey();
    std::string sv = "[Server]\nprivate_key = " + a.private_key + "\npublic_key = " + b.public_key +
                     "\npipe_name = " + pipe("x") + "\n";
    std::map<std::string, std::string> files{
        {"K-01", "[General]\nlisten_port = 7000\n" + sv + "[Server]\nprivate_key = " + c.private_key +
                     "\npublic_key = " + b.public_key + "\npipe_name = " + pipe("y") + "\n"},
        {"K-02", "[General]\n" + sv + "host = h.example:1\n"},
        {"K-03", "[General]\n" + sv},
        {"K-04", "[General]\nlisten_port = 7000\nlisten = *\nlisten = 127.0.0.1\n" + sv},
        {"K-06", "[General]\nlisten_port = 7000\n[Server]\nprivate_key = " + a.private_key +
                     "\npublic_key = " + b.public_key + "\npipe_name = /" + std::string(120, 'p') + "\n"},
        {"K-08", "[General]\nlisten_port = 7000\nunknown = 1\n" + sv},
        {"K-10", "[General]\nlisten_port = 7000\n[Server]\nprivate_key = " + a.private_key +
                     "\npublic_key = " + a.public_key + "\npipe_name = " + pipe("x") + "\n"},
    };
    for (const auto& [rule, text] : files) {
        Instance i(dir, rule, text);
        std::string out;
        EXPECT_EQ(Instance::run({i.config_path().string(), "-t"}, out), 1) << rule;
        EXPECT_NE(out.find(rule), std::string::npos) << rule << ": " << out;
    }
#ifndef _WIN32
    Instance k07(dir, "K-07", "[General]\nlisten_port = 7000\n" + sv);
    std::filesystem::permissions(k07.config_path(), std::filesystem::perms::others_read,
                                 std::filesystem::perm_options::add);
    std::string out;
    EXPECT_EQ(Instance::run({k07.config_path().string(), "-t"}, out), 1);
    EXPECT_NE(out.find("K-07"), std::string::npos) << out;
#endif
}

// A-16: stopping with open connections ends after at most shutdown_timeout seconds.
TEST_F(Acceptance, A16_StopWithOpenConnections)
{
    App svc(*p, pipe("svc"), PipeMode::stream);
    svc.serve(false); // never answers, never closes
    Instance s(dir, "server", server_conf(svc.name(), "shutdown_timeout = 2\n"));
    Instance c(dir, "client", client_conf(pipe("app"), port));
    s.start();
    ASSERT_TRUE(wait_log(s, "started"));
    c.start();
    App app(*p, pipe("app"), PipeMode::stream);
    auto peer = app.open();
    ASSERT_TRUE(peer);
    peer->send("open");
    ASSERT_TRUE(until(*p, [&] { return svc.clients.size() == 1 && !svc.clients[0]->data.empty(); }));
    auto start = std::chrono::steady_clock::now();
    EXPECT_EQ(s.stop(Millis(10000)), 0);
    EXPECT_LE(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(3500));
    EXPECT_EQ(s.count("stopped"), 1u);
}

// A-17: status --json while a connection runs.
TEST_F(Acceptance, A17_StatusJson)
{
    App svc(*p, pipe("svc"), PipeMode::stream);
    svc.serve(true);
    Instance s(dir, "server", server_conf(svc.name()));
    Instance c(dir, "client", client_conf(pipe("app"), port));
    s.start();
    ASSERT_TRUE(wait_log(s, "started"));
    c.start();
    App app(*p, pipe("app"), PipeMode::stream);
    auto peer = app.open();
    ASSERT_TRUE(peer && round_trip(*peer, "status"));
    std::string out;
    int code = Instance::run({c.config_path().string(), "status", "--json"}, out);
    ASSERT_EQ(code, 0) << out;
    for (auto field :
         {"\"version\"", "\"instance\":\"client\"", "\"pid\"", "\"started\"", "\"connections\"", "\"active\":1",
          "\"data\"", "\"section\":\"Client\"", "\"state\":\"connected\"", "\"bytes_sent\":6", "\"bytes_received\":6",
          "\"control\"", "\"kind\":\"on_demand\"", "\"direction\":\"outbound\""})
        EXPECT_NE(out.find(field), std::string::npos) << field << " in " << out;
}

// A-18: without NAT, one control channel opened on demand and closed with the last connection.
TEST_F(Acceptance, A18_OnDemandControlChannel)
{
    App svc(*p, pipe("svc"), PipeMode::stream);
    svc.serve(true);
    Instance s(dir, "server", server_conf(svc.name()));
    Instance c(dir, "client", client_conf(pipe("app"), port));
    s.start();
    ASSERT_TRUE(wait_log(s, "started"));
    c.start();
    ASSERT_TRUE(wait_log(c, "started"));
    spin(*p, Millis(300));
    EXPECT_EQ(c.count("control_connected"), 0u); // not before it is needed
    App app(*p, pipe("app"), PipeMode::stream);
    auto p1 = app.open(), p2 = app.open();
    ASSERT_TRUE(p1 && p2);
    ASSERT_TRUE(round_trip(*p1, "1") && round_trip(*p2, "2"));
    EXPECT_EQ(c.count("control_connected"), 1u);
    p1->stream->close();
    ASSERT_TRUE(wait_log(s, "connection_closed", 1));
    spin(*p, Millis(300));
    EXPECT_EQ(s.count("control_disconnected"), 0u);
    p2->stream->close();
    EXPECT_TRUE(wait_log(s, "control_disconnected"));
}

// A-19: the data connection breaks during a large transfer for less than recover_timeout: the transfer goes
// on, complete and without duplicates, the pipes stay open.
TEST_F(Acceptance, A19_ResumeAfterShortBreak)
{
    App svc(*p, pipe("svc"), PipeMode::stream);
    svc.serve(true);
    TcpProxy proxy(*p, port);
    Instance s(dir, "server", server_conf(svc.name(), "recover_timeout = 30\n"));
    Instance c(dir, "client", client_conf(pipe("app"), proxy.port(), "recover_timeout = 30\n"));
    s.start();
    ASSERT_TRUE(wait_log(s, "started"));
    c.start();
    App app(*p, pipe("app"), PipeMode::stream);
    auto peer = app.open();
    ASSERT_TRUE(peer && round_trip(*peer, "start"));
    auto big = pattern(32 << 20, 'r');
    peer->send(big);
    ASSERT_TRUE(until(*p, [&] { return peer->data.size() > 5 + (4u << 20); }, Millis(60000)));
    proxy.refuse(true);
    proxy.cut(1); // the data connection; 0 is the control channel
    spin(*p, Millis(1500));
    proxy.refuse(false);
    ASSERT_TRUE(until(*p, [&] { return peer->data.size() >= 5 + big.size() || peer->ended; }, Millis(120000)));
    EXPECT_FALSE(peer->ended);
    EXPECT_EQ(peer->data.size(), 5 + big.size());
    EXPECT_TRUE(peer->data.substr(5) == big);
    EXPECT_GE(c.count("connection_resumed") + s.count("connection_resumed"), 1u);
    EXPECT_TRUE(round_trip(*peer, "still open"));
}

// A-20: the break lasts longer than recover_timeout, different on both sides: the pipes close after the
// smaller value, logged.
TEST_F(Acceptance, A20_BreakLongerThanRecoverTimeout)
{
    App svc(*p, pipe("svc"), PipeMode::stream);
    svc.serve(true);
    TcpProxy proxy(*p, port);
    Instance s(dir, "server", server_conf(svc.name(), "recover_timeout = 2\n"));
    Instance c(dir, "client", client_conf(pipe("app"), proxy.port(), "recover_timeout = 30\n"));
    s.start();
    ASSERT_TRUE(wait_log(s, "started"));
    c.start();
    App app(*p, pipe("app"), PipeMode::stream);
    auto peer = app.open();
    ASSERT_TRUE(peer && round_trip(*peer, "start"));
    proxy.refuse(true);
    proxy.cut_all();
    auto start = std::chrono::steady_clock::now();
    ASSERT_TRUE(until(*p, [&] { return peer->ended && svc.clients[0]->ended; }, Millis(20000)));
    auto took = std::chrono::steady_clock::now() - start;
    EXPECT_GE(took, std::chrono::milliseconds(1500));
    EXPECT_LT(took, std::chrono::seconds(15));
    EXPECT_TRUE(wait_log(s, "connection_lost"));
    EXPECT_TRUE(wait_log(c, "connection_lost"));
}

// A-14: impersonate_user opens the pipe as that account; without the rights the instance does not start.
TEST_F(Acceptance, A14_Impersonation)
{
#ifdef _WIN32
    std::string own = swp::win::utf8(swp::win::sid_text(swp::win::process_sid().get()));
    std::string other = "S-1-5-19"; // LOCAL SERVICE
    bool privileged = false;        // LocalSystem only runs in CI as a service
#else
    std::string own = std::to_string(geteuid()) + ":" + std::to_string(getegid());
    bool privileged = geteuid() == 0;
    std::string other = privileged ? "65534:65534" : "0:0";
#endif
    auto conf = [&](const std::string& user, const std::string& svc) {
        return server_conf(svc, "", "impersonate_user = " + user + "\n");
    };
    std::string out;
    Instance mine(dir, "own", conf(own, pipe("x")));
    EXPECT_EQ(Instance::run({mine.config_path().string(), "-t"}, out), 0) << out;
    if (!privileged) {
        Instance foreign(dir, "other", conf(other, pipe("x")));
        EXPECT_EQ(Instance::run({foreign.config_path().string(), "-t"}, out), 1);
        EXPECT_NE(out.find("K-08"), std::string::npos) << out;
        foreign.start();
        EXPECT_TRUE(until(*p, [&] { return !foreign.running(); }));
        EXPECT_TRUE(wait_log(foreign, "config_invalid"));
        return;
    }
#ifndef _WIN32
    // As root: a socket only for root is closed to the account, a socket for everyone is open.
    for (unsigned mode : {0600u, 0666u}) {
        SCOPED_TRACE(mode);
        auto name = pipe(mode == 0600u ? "closed" : "open");
        swp::Section target;
        target.kind = swp::SectionKind::client;
        target.pipe = {false, name};
        target.pipe_mode = mode;
        std::vector<std::shared_ptr<Peer>> clients;
        ASSERT_TRUE(p->pipes().serve(target, [&](StreamPtr st) {
            auto peer = std::make_shared<Peer>();
            peer->echo = true;
            peer->take(std::move(st));
            clients.push_back(peer);
        }));
        Instance s(dir, mode == 0600u ? "server1" : "server2", conf(other, name));
        Instance c(dir, mode == 0600u ? "client1" : "client2",
                   client_conf(pipe(mode == 0600u ? "app1" : "app2"), port));
        s.start();
        ASSERT_TRUE(wait_log(s, "started"));
        c.start();
        App app(*p, pipe(mode == 0600u ? "app1" : "app2"), PipeMode::stream);
        auto peer = app.open();
        ASSERT_TRUE(peer);
        if (mode == 0600u) {
            EXPECT_TRUE(until(*p, [&] { return peer->ended; }));
            EXPECT_TRUE(wait_log(s, "pipe_open_failed"));
            EXPECT_TRUE(clients.empty());
        } else {
            EXPECT_TRUE(round_trip(*peer, "as nobody"));
        }
        s.kill();
        c.kill();
        port = free_port();
    }
#endif
}
