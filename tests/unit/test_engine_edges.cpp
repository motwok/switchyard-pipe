// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/fault.hpp"
#include "engine_harness.hpp"

using namespace swp;
using namespace swp::fake;
using std::chrono::seconds;

namespace {

Bytes bytes(std::string_view s)
{
    return Bytes(s.begin(), s.end());
}

struct Edge : ::testing::Test {
    FakeLoop loop;
    World world{loop};
    Keys s = new_keys();
    Keys c = new_keys();

    std::string server_conf(const std::string& extra = {}, const std::string& general = {})
    {
        return "[General]\nlisten_port = 7000\n" + general + "[Server]\nprivate_key = " + s.priv +
               "\npublic_key = " + c.pub + "\npipe_name = db1\n" + extra;
    }
    std::string client_conf(const std::string& extra = {}, const std::string& general = {})
    {
        return "[General]\n" + general + "[Client]\nprivate_key = " + c.priv + "\npublic_key = " + s.pub +
               "\npipe_name = app1\nhost = server.example:7000\n" + extra;
    }
    void SetUp() override { world.dns["server.example"] = {"10.0.0.2"}; }

    std::shared_ptr<Wire> wire(std::size_t i) { return world.wires.at(i).lock(); }
};

// A client instance talking to a hand-driven server at 10.0.0.2:7000.
struct RawServer : Edge {
    RawPeer raw{loop, world};
    std::unique_ptr<Node> client;
    std::unique_ptr<App> app;

    void open(const std::string& extra = {})
    {
        raw.identities.push_back(RawPeer::identity(s));
        raw.listen("10.0.0.2", 7000);
        client =
            std::make_unique<Node>(loop, world, client_conf(extra, "[ReverseClients]\nhost = server.example:7000\n"),
                                   std::vector<std::string>{"10.0.0.1"});
        ASSERT_TRUE(client->start());
        loop.run();
        app = client->pipes.connect(pipe_path("app1"));
        loop.run();
        ASSERT_TRUE(raw.got(FrameType::request));
    }
    ConnId request_id() const { return decode_request(raw.first(FrameType::request)->payload)->conn_id; }
    void control_send(FrameType t, const Bytes& p) { raw.accepted.at(0)->send(t, p); }
    void accept(std::uint32_t recover = 300)
    {
        control_send(FrameType::accept, encode(Accept{request_id(), recover}));
        loop.run();
    }
    // Control link, then the data link with OPENED.
    void connected()
    {
        open();
        accept();
        ASSERT_EQ(raw.accepted.size(), 2u);
        raw.send(FrameType::opened);
        loop.run();
        ASSERT_EQ(client->state(), "connected");
    }
};

// A server instance driven by a hand-made client that builds control and data links.
struct RawClient : Edge {
    RawPeer control{loop, world};
    RawPeer data{loop, world};
    std::unique_ptr<Node> server;
    ConnId id{};

    void start(const std::string& extra = {}, const std::string& general = {})
    {
        server = std::make_unique<Node>(loop, world, server_conf(extra, general), std::vector<std::string>{"10.0.0.2"});
        ASSERT_TRUE(server->start());
        control.connect("10.0.0.2", 7000, RawPeer::identity(c), s.key, Preface{});
        loop.run();
        ASSERT_TRUE(control.reply);
    }
    void request(PipeMode mode = PipeMode::stream)
    {
        id[0] = 42;
        control.send(FrameType::request, encode(Request{id, c.key, s.key, mode, 300}));
        loop.run();
    }
    void open_data()
    {
        Preface p;
        p.kind = ChannelKind::data;
        p.conn_id = id;
        data.connect("10.0.0.2", 7000, RawPeer::identity(c), s.key, p);
        loop.run();
    }
};

} // namespace

TEST_F(Edge, StartFailures)
{
    {
        Node server(loop, world, server_conf(), {"10.0.0.2"});
        test::set_fault("cert");
        auto r = server.start();
        test::set_fault({});
        ASSERT_FALSE(r);
        EXPECT_EQ(r.error().id, "err_tls_identity");
    }
    {
        Node server(loop, world, server_conf(), {"10.0.0.2"});
        server.pipes.fail_prepare.insert(pipe_path("db1"));
        EXPECT_FALSE(server.start());
        EXPECT_EQ(server.sink.last("listen_failed")->text.id, "err_impersonation");
    }
    {
        Node client(loop, world, client_conf(), {"10.0.0.1"});
        client.pipes.fail_serve.insert(pipe_path("app1"));
        EXPECT_FALSE(client.start());
        EXPECT_EQ(client.sink.count("listen_failed"), 1);
    }
    {
        Node server(loop, world, server_conf(), {"10.0.0.2"});
        server.net.unbindable.insert("0.0.0.0");
        EXPECT_FALSE(server.start());
        EXPECT_EQ(server.sink.count("listen_failed"), 1);
    }
    {
        Node server(loop, world, server_conf(), {"10.0.0.2"});
        server.net.ipv6 = false;
        EXPECT_TRUE(server.start());
        EXPECT_EQ(server.sink.count("ipv6_unavailable"), 1);
    }
    {
        Node server(loop, world, server_conf({}, "listen = 10.0.0.2\nlisten = fd00::2\n[ReverseClients]\nhost = x:1\n"),
                    {"10.0.0.2", "fd00::2"});
        server.net.unbindable.insert("::");
        EXPECT_TRUE(server.start());
        EXPECT_EQ(server.control_count(), 0u); // the reverse host is not used by a section
        EXPECT_TRUE(world.listeners.contains({"fd00::2", 7000}));
    }
}

TEST_F(Edge, UnauthenticatedLimitAndTimeout)
{
    Node server(loop, world, server_conf({}, "max_connections = 1\n"), {"10.0.0.2"});
    ASSERT_TRUE(server.start());
    FakeNetwork probe(world, {"10.0.0.7"});
    std::vector<StreamPtr> held;
    for (int i = 0; i < 3; ++i)
        probe.connect("10.0.0.2", 7000, [&](StreamPtr st) { held.push_back(std::move(st)); });
    loop.run();
    EXPECT_EQ(server.sink.count("unauthenticated_limit"), 1);
    loop.advance(seconds(61));
    EXPECT_EQ(server.sink.count("auth_failed"), 1);
    EXPECT_EQ(*server.sink.last("auth_failed")->text.args.begin(), "timeout");
    probe.connect("10.0.0.2", 7000, [&](StreamPtr st) { held.push_back(std::move(st)); });
    probe.connect("10.0.0.2", 7000, [&](StreamPtr st) { held.push_back(std::move(st)); });
    loop.run();
    EXPECT_EQ(server.sink.count("unauthenticated_limit"), 2);
}

TEST_F(Edge, InboundAuthFailures)
{
    Keys s2 = new_keys();
    Keys c2 = new_keys();
    Node server(loop, world,
                server_conf("[Server]\nprivate_key = " + s2.priv + "\npublic_key = " + c2.pub + "\npipe_name = db2\n"),
                {"10.0.0.2"});
    ASSERT_TRUE(server.start());
    RawPeer unknown(loop, world);
    unknown.connect("10.0.0.2", 7000, RawPeer::identity(new_keys()), s.key, Preface{});
    RawPeer crossed(loop, world); // key of the first section, SNI of the second
    crossed.connect("10.0.0.2", 7000, RawPeer::identity(c), s2.key, Preface{});
    RawPeer nosni(loop, world);
    nosni.connect("10.0.0.2", 7000, RawPeer::identity(c), new_keys().key, Preface{});
    loop.run();
    EXPECT_EQ(server.sink.count("auth_failed"), 3);
    EXPECT_TRUE(unknown.end && crossed.end && nosni.end);
}

TEST_F(Edge, PrefaceErrors)
{
    Node server(loop, world, server_conf(), {"10.0.0.2"});
    ASSERT_TRUE(server.start());
    RawPeer version(loop, world);
    Preface v2;
    v2.ver_min = v2.ver_max = 2;
    version.connect("10.0.0.2", 7000, RawPeer::identity(c), s.key, v2);
    RawPeer kind(loop, world);
    Preface bad;
    bad.kind = static_cast<ChannelKind>('X');
    kind.connect("10.0.0.2", 7000, RawPeer::identity(c), s.key, bad);
    loop.run();
    ASSERT_TRUE(version.reply);
    EXPECT_EQ(version.reply->status, static_cast<std::uint16_t>(Reason::protocol_version));
    EXPECT_EQ(server.sink.count("protocol_error"), 2);
}

TEST_F(Edge, UnknownDataConnection)
{
    Node server(loop, world, server_conf(), {"10.0.0.2"});
    ASSERT_TRUE(server.start());
    RawPeer fresh(loop, world);
    Preface p;
    p.kind = ChannelKind::data;
    p.conn_id[0] = 1;
    fresh.connect("10.0.0.2", 7000, RawPeer::identity(c), s.key, p);
    RawPeer resume(loop, world);
    p.resume = true;
    resume.connect("10.0.0.2", 7000, RawPeer::identity(c), s.key, p);
    loop.run();
    EXPECT_EQ(server.sink.count("auth_failed"), 1);
    ASSERT_TRUE(resume.reply);
    EXPECT_EQ(resume.reply->status, static_cast<std::uint16_t>(Reason::unknown_connection));
}

TEST_F(Edge, NextSectionAfterFailedHandshake)
{
    Keys other = new_keys();
    Node server(loop, world, server_conf(), {"10.0.0.2"});
    Node client(loop, world,
                "[Client]\nprivate_key = " + other.priv + "\npublic_key = " + new_keys().pub +
                    "\npipe_name = app0\nhost = server.example:7000\n" + client_conf().substr(10),
                {"10.0.0.1"});
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(client.start());
    auto app = client.pipes.connect(pipe_path("app1"));
    loop.run();
    EXPECT_EQ(client.sink.count("auth_failed"), 1) << client.dump() << server.dump();
    EXPECT_EQ(client.state(), "connected");
}

TEST_F(Edge, OnDemandChannelFailures)
{
    Node client(loop, world, client_conf(), {"10.0.0.1"});
    ASSERT_TRUE(client.start());
    world.refuse.insert("10.0.0.2");
    auto refused = client.pipes.connect(pipe_path("app1"));
    loop.run();
    EXPECT_TRUE(refused->ended);
    EXPECT_EQ(client.sink.count("connect_failed"), 1);
    world.refuse.clear();
    world.blackhole.insert("10.0.0.2");
    auto hanging = client.pipes.connect(pipe_path("app1"));
    loop.advance(seconds(61));
    EXPECT_TRUE(hanging->ended);
    EXPECT_EQ(client.sink.count("connect_failed"), 2);
    EXPECT_EQ(client.control_count(), 0u);
    // IPv6 refused and no IPv4 address.
    world.blackhole.clear();
    world.dns["server.example"] = {"fd00::2"};
    world.refuse.insert("fd00::2");
    auto six = client.pipes.connect(pipe_path("app1"));
    loop.run();
    EXPECT_TRUE(six->ended);
}

TEST_F(Edge, FallsBackToIpv4)
{
    world.dns["server.example"] = {"fd00::2", "10.0.0.2"};
    world.refuse.insert("fd00::2");
    Node server(loop, world, server_conf(), {"10.0.0.2", "fd00::2"});
    Node client(loop, world, client_conf(), {"10.0.0.1", "fd00::1"});
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(client.start());
    auto app = client.pipes.connect(pipe_path("app1"));
    loop.run();
    EXPECT_EQ(client.state(), "connected");
    EXPECT_EQ(client.net.connects, 3); // v6, v4, data
}

TEST_F(Edge, Rejections)
{
    {
        Node server(loop, world, server_conf({}, "max_connections = 1\n"), {"10.0.0.2"});
        Node client(loop, world, client_conf(), {"10.0.0.1"});
        ASSERT_TRUE(server.start());
        ASSERT_TRUE(client.start());
        auto a = client.pipes.connect(pipe_path("app1"));
        loop.run();
        auto b = client.pipes.connect(pipe_path("app1"));
        loop.run();
        EXPECT_TRUE(b->ended);
        EXPECT_EQ(server.sink.count("max_connections_reached"), 1);
        EXPECT_EQ(*client.sink.last("connection_rejected")->find("reason"), "MAX_CONNECTIONS_REACHED");
    }
    {
        Node server(loop, world, server_conf(), {"10.0.0.2"});
        Node client(loop, world, client_conf({}, "max_connections = 1\n"), {"10.0.0.1"});
        ASSERT_TRUE(server.start());
        ASSERT_TRUE(client.start());
        auto a = client.pipes.connect(pipe_path("app1"));
        auto b = client.pipes.connect(pipe_path("app1"));
        loop.run();
        EXPECT_TRUE(b->ended);
        EXPECT_EQ(client.sink.count("max_connections_reached"), 1);
    }
}

TEST_F(Edge, ModeMismatch)
{
    Node server(loop, world, server_conf(), {"10.0.0.2"}, true);
    Node client(loop, world, client_conf("mode = stream\n"), {"10.0.0.1"}, true);
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(client.start());
    auto app = client.pipes.connect("\\\\.\\pipe\\app1");
    loop.run();
    EXPECT_TRUE(app->ended);
    EXPECT_EQ(*client.sink.last("connection_rejected")->find("reason"), "MODE_MISMATCH");
}

TEST_F(Edge, ServerWithHostIsNotReachableDirectly)
{
    Node server(loop, world,
                "[General]\nlisten_port = 7000\n[ReverseClients]\nhost = hub:1\n[Server]\nprivate_key = " + s.priv +
                    "\npublic_key = " + c.pub + "\npipe_name = db1\nhost = hub:1\n",
                {"10.0.0.2"});
    Node client(loop, world, client_conf(), {"10.0.0.1"});
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(client.start());
    auto app = client.pipes.connect(pipe_path("app1"));
    loop.run();
    EXPECT_EQ(*client.sink.last("connection_rejected")->find("reason"), "NO_SUCH_SECTION");
}

TEST_F(Edge, DataConnectionRefused)
{
    Node server(loop, world, server_conf(), {"10.0.0.2"});
    Node client(loop, world, client_conf(), {"10.0.0.1"});
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(client.start());
    auto first = client.pipes.connect(pipe_path("app1"));
    loop.run();
    world.refuse.insert("10.0.0.2");
    auto app = client.pipes.connect(pipe_path("app1"));
    loop.run();
    EXPECT_TRUE(app->ended);
    EXPECT_EQ(*client.sink.last("connect_failed")->text.args.begin(), "connect");
    loop.advance(seconds(61)); // the accepted request expires (DAT-4)
    EXPECT_EQ(server.sink.count("connect_failed"), 1);
}

TEST_F(Edge, PipeOpenFails)
{
    Node server(loop, world, server_conf(), {"10.0.0.2"});
    Node client(loop, world, client_conf(), {"10.0.0.1"});
    server.pipes.fail_open.insert(pipe_path("db1"));
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(client.start());
    auto app = client.pipes.connect(pipe_path("app1"));
    loop.run();
    EXPECT_TRUE(app->ended);
    EXPECT_EQ(server.sink.count("pipe_open_failed"), 1);
    EXPECT_EQ(*client.sink.last("connect_failed")->find("reason"), "PIPE_UNAVAILABLE");
}

TEST_F(Edge, Datagrams)
{
    Node server(loop, world, server_conf(), {"10.0.0.2"}, true);
    Node client(loop, world, client_conf(), {"10.0.0.1"}, true);
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(client.start());
    auto app = client.pipes.connect("\\\\.\\pipe\\app1");
    loop.run();
    auto& service = *server.pipes.services.at(0);
    app->send("a");
    app->send("");
    app->send("bc");
    loop.run();
    EXPECT_EQ(service.messages, (std::vector<Bytes>{bytes("a"), bytes(""), bytes("bc")}));
    loop.advance(Millis(200));
    auto st = Json(client.engine->status());
    EXPECT_EQ(*st.get("data")->array()->at(0).get("bytes_sent")->integer(), 3);
    app->stream->write(Bytes(70000, 1)); // DAT-7
    loop.run();
    EXPECT_TRUE(app->ended);
    EXPECT_TRUE(service.ended);
    EXPECT_EQ(client.sink.count("message_too_large"), 1);
    EXPECT_EQ(*server.sink.last("connection_closed")->find("reason"), "MESSAGE_TOO_LARGE");
}

TEST_F(Edge, LargeTransferAcksAndBackPressure)
{
    Node server(loop, world, server_conf(), {"10.0.0.2"});
    Node client(loop, world, client_conf("resume_buffer = 64\n"), {"10.0.0.1"});
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(client.start());
    auto app = client.pipes.connect(pipe_path("app1"));
    loop.run();
    auto& service = *server.pipes.services.at(0);
    service.stream->pause(true);
    for (int i = 0; i < 20; ++i)
        app->stream->write(Bytes(100000, static_cast<std::uint8_t>(i)));
    loop.run();
    EXPECT_GT(app->stream->queued(), 0u); // the resume buffer is full (RES-3)
    service.stream->pause(false);
    loop.run();
    loop.advance(Millis(200));
    loop.run();
    EXPECT_EQ(service.data.size(), 2000000u);
    EXPECT_EQ(app->stream->queued(), 0u);
}

TEST_F(Edge, ResumeBufferFullWhileInterrupted)
{
    Node server(loop, world, server_conf(), {"10.0.0.2"});
    Node client(loop, world, client_conf("resume_buffer = 64\n"), {"10.0.0.1"});
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(client.start());
    auto app = client.pipes.connect(pipe_path("app1"));
    loop.run();
    world.cut_all();
    loop.run();
    app->stream->write(Bytes(70000, 7));
    app->stream->write(Bytes(10, 8));
    loop.run();
    EXPECT_EQ(app->stream->queued(), 10u);
    loop.advance(seconds(1));
    loop.advance(Millis(200));
    EXPECT_EQ(server.pipes.services.at(0)->data.size(), 70010u);
}

TEST_F(Edge, DataKeepaliveAndUnnoticedBreak)
{
    Node server(loop, world, server_conf(), {"10.0.0.2"});
    Node client(loop, world, client_conf({}, "keepalive_interval = 5\nkeepalive_timeout = 10\n"), {"10.0.0.1"});
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(client.start());
    auto app = client.pipes.connect(pipe_path("app1"));
    loop.run();
    Wire::half_cut(wire(1), 0); // only the client notices
    loop.run();
    EXPECT_EQ(server.state(), "connected");
    loop.advance(seconds(1));
    EXPECT_EQ(client.state(), "connected");
    EXPECT_EQ(server.sink.count("connection_resumed"), 1);
    wire(2)->stalled = true;
    loop.advance(seconds(11));
    EXPECT_GE(client.sink.count("keepalive_timeout"), 1);
}

TEST_F(Edge, FinIsRepeatedAfterResume)
{
    Node server(loop, world, server_conf(), {"10.0.0.2"});
    Node client(loop, world, client_conf(), {"10.0.0.1"});
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(client.start());
    auto app = client.pipes.connect(pipe_path("app1"));
    loop.run();
    world.cut_all();
    loop.run();
    app->stream->close();
    loop.run();
    EXPECT_EQ(client.state(), "closing");
    loop.advance(seconds(1));
    EXPECT_EQ(client.data_count(), 0u);
    EXPECT_TRUE(server.pipes.services.at(0)->ended);
}

TEST_F(Edge, LostFinAckEndsQuietly)
{
    auto server = std::make_unique<Node>(loop, world, server_conf(), std::vector<std::string>{"10.0.0.2"});
    Node client(loop, world, client_conf(), {"10.0.0.1"});
    ASSERT_TRUE(server->start());
    ASSERT_TRUE(client.start());
    auto app = client.pipes.connect(pipe_path("app1"));
    loop.run();
    world.cut_all();
    loop.run();
    app->stream->close();
    server = std::make_unique<Node>(loop, world, server_conf(), std::vector<std::string>{"10.0.0.2"});
    ASSERT_TRUE(server->start());
    loop.advance(seconds(1));
    EXPECT_EQ(client.sink.count("connection_closed"), 1);
    EXPECT_EQ(client.sink.count("connection_lost"), 0);
}

TEST_F(Edge, StopGracefullyAndForced)
{
    Node server(loop, world, server_conf(), {"10.0.0.2"});
    Node client(loop, world, client_conf(), {"10.0.0.1"});
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(client.start());
    auto a = client.pipes.connect(pipe_path("app1"));
    auto b = client.pipes.connect(pipe_path("app1"));
    loop.run();
    a->stream->close(); // FIN already on its way when the stop begins
    bool done = false;
    client.engine->stop([&] { done = true; });
    auto late = client.pipes.connect(pipe_path("app1"));
    EXPECT_FALSE(late);
    loop.run();
    EXPECT_TRUE(done);
    EXPECT_TRUE(b->ended);
    EXPECT_EQ(client.pipes.close_all_calls, 1);

    Node server2(loop, world, server_conf({}, "shutdown_timeout = 2\n"), {"10.0.0.3"});
    world.dns["server.example"] = {"10.0.0.3"};
    Node client2(loop, world, client_conf(), {"10.0.0.4"});
    ASSERT_TRUE(server2.start());
    ASSERT_TRUE(client2.start());
    auto x = client2.pipes.connect(pipe_path("app1"));
    loop.run();
    for (const auto& w : world.wires)
        if (auto p = w.lock())
            p->stalled = true;
    bool done2 = false;
    server2.engine->stop([&] { done2 = true; });
    loop.advance(seconds(3));
    EXPECT_TRUE(done2);
    EXPECT_EQ(server2.sink.count("shutdown_forced"), 1);
    EXPECT_TRUE(server2.pipes.services.at(0)->ended);
}

TEST_F(Edge, StopDuringSetup)
{
    // Pending pipe client, control connect, data connect and pipe open all find their owner gone.
    Node server(loop, world, server_conf(), {"10.0.0.2"});
    Node client(loop, world, client_conf(), {"10.0.0.1"});
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(client.start());
    auto early = client.pipes.connect(pipe_path("app1"));
    bool done = false;
    client.engine->stop([&] { done = true; });
    loop.run();
    EXPECT_TRUE(done);
    EXPECT_TRUE(early->ended);

    Node client2(loop, world, client_conf(), {"10.0.0.5"});
    ASSERT_TRUE(client2.start());
    auto app = client2.pipes.connect(pipe_path("app1"));
    loop.run(); // the request is out
    // Stop before the posted data connect and the pipe open complete.
    auto other = client2.pipes.connect(pipe_path("app1"));
    for (int i = 0; i < 6; ++i)
        loop.post([] {});
    client2.engine->stop([] {});
    server.engine->stop([] {});
    loop.run();
    EXPECT_EQ(server.data_count(), 0u);
}

TEST_F(Edge, BreakWhileStopping)
{
    Node server(loop, world, server_conf(), {"10.0.0.2"});
    Node client(loop, world, client_conf(), {"10.0.0.1"});
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(client.start());
    auto app = client.pipes.connect(pipe_path("app1"));
    loop.run();
    client.engine->stop([] {});
    world.cut_all();
    loop.run();
    EXPECT_EQ(client.sink.count("connection_lost"), 1);
}

TEST_F(RawServer, ControlReplyWithError)
{
    raw.identities.push_back(RawPeer::identity(s));
    raw.listen("10.0.0.2", 7000);
    raw.answer = [](RawPeer&, Link& l, const Preface&) {
        PrefaceReply r;
        r.status = 9;
        l.reply(r);
    };
    Node node(loop, world, client_conf(), {"10.0.0.1"});
    ASSERT_TRUE(node.start());
    auto a = node.pipes.connect(pipe_path("app1"));
    loop.run();
    EXPECT_TRUE(a->ended);
    EXPECT_EQ(*node.sink.last("connect_failed")->text.args.begin(), "PROTOCOL_ERROR");
}

TEST_F(RawServer, ReplyOfTheWrongKind)
{
    raw.identities.push_back(RawPeer::identity(s));
    raw.listen("10.0.0.2", 7000);
    raw.answer = [](RawPeer& self, Link& l, const Preface&) {
        PrefaceReply r;
        r.kind = ChannelKind::data;
        l.reply(r, &self);
    };
    Node node(loop, world, client_conf(), {"10.0.0.1"});
    ASSERT_TRUE(node.start());
    auto a = node.pipes.connect(pipe_path("app1"));
    loop.run();
    EXPECT_TRUE(a->ended);
}

TEST_F(RawServer, UnexpectedServerKey)
{
    raw.identities.push_back(RawPeer::identity(new_keys()));
    raw.any_identity = true;
    raw.listen("10.0.0.2", 7000);
    Node node(loop, world, client_conf(), {"10.0.0.1"});
    ASSERT_TRUE(node.start());
    auto a = node.pipes.connect(pipe_path("app1"));
    loop.run();
    EXPECT_TRUE(a->ended);
    EXPECT_EQ(*node.sink.last("auth_failed")->text.args.begin(), "unexpected key");
}

TEST_F(RawServer, AnnounceOnOutboundChannelIsAnError)
{
    open();
    Bytes ann(97);
    ann[0] = 1;
    raw.send(FrameType::announce, ann);
    loop.run();
    EXPECT_EQ(*client->sink.last("protocol_error")->text.args.begin(), "ANNOUNCE");
    EXPECT_TRUE(app->ended); // its request died with the channel
}

TEST_F(RawServer, ChannelLostWithOpenRequest)
{
    open();
    raw.link->close();
    raw.link->send(FrameType::ping); // ignored after the end
    raw.link->close();
    raw.link->abort();
    loop.run();
    EXPECT_TRUE(app->ended);
    EXPECT_EQ(client->sink.count("control_retry"), 1);
}

TEST_F(RawServer, AnswersForUnknownRequestsAreIgnored)
{
    open();
    ConnId other{};
    raw.send(FrameType::accept, encode(Accept{other, 1}));
    raw.send(FrameType::reject, encode(Reject{other, 4}));
    raw.send(FrameType::reject, encode(Reject{request_id(), 77}));
    loop.run();
    EXPECT_TRUE(app->ended);
    EXPECT_EQ(*client->sink.last("connection_rejected")->find("reason"), "77");
}

TEST_F(RawServer, DataLinkErrors)
{
    open();
    raw.answer = [](RawPeer&, Link& l, const Preface& p) {
        PrefaceReply r;
        r.kind = p.kind;
        r.status = 8;
        l.reply(r);
    };
    accept();
    EXPECT_TRUE(app->ended);
    EXPECT_EQ(*client->sink.last("connect_failed")->find("reason"), "SHUTTING_DOWN");

    auto second = client->pipes.connect(pipe_path("app1"));
    loop.run();
    raw.answer = nullptr;
    raw.identities[0] = RawPeer::identity(new_keys());
    raw.any_identity = true;
    control_send(FrameType::accept, encode(Accept{decode_request(raw.frames.back().payload)->conn_id, 300}));
    loop.run();
    EXPECT_TRUE(second->ended);
    EXPECT_EQ(*client->sink.last("auth_failed")->text.args.begin(), "unexpected key");
}

TEST_F(RawServer, FrameErrorsInterrupt)
{
    struct Case {
        FrameType type;
        Bytes payload;
        bool after_opened;
    };
    std::vector<Case> cases = {
        {FrameType::data, bytes("x"), false},
        {FrameType::fin, {}, false},
        {FrameType::fin_ack, {}, true},
        {FrameType::failed, encode_code(5), true},
        {FrameType::ack, encode_counter(999), true},
    };
    for (const auto& k : cases) {
        RawPeer peer(loop, world);
        peer.identities.push_back(RawPeer::identity(s));
        peer.listen("10.0.0.2", 7000);
        Node node(loop, world, client_conf(), {"10.0.0.1"});
        ASSERT_TRUE(node.start());
        auto a = node.pipes.connect(pipe_path("app1"));
        loop.run();
        auto id = decode_request(peer.first(FrameType::request)->payload)->conn_id;
        peer.send(FrameType::accept, encode(Accept{id, 300}));
        loop.run();
        if (k.after_opened)
            peer.send(FrameType::opened);
        peer.send(FrameType::pong);
        peer.send(k.type, k.payload);
        loop.run();
        EXPECT_EQ(node.sink.count("protocol_error"), 1) << static_cast<int>(k.type);
        EXPECT_EQ(node.state(), "interrupted");
    }
}

TEST_F(RawServer, AbortAndFailed)
{
    open();
    accept();
    raw.send(FrameType::failed, encode_code(5));
    loop.run();
    EXPECT_TRUE(app->ended);
    EXPECT_EQ(*client->sink.last("connect_failed")->find("reason"), "PIPE_UNAVAILABLE");

    auto second = client->pipes.connect(pipe_path("app1"));
    loop.run();
    control_send(FrameType::accept, encode(Accept{decode_request(raw.frames.back().payload)->conn_id, 300}));
    loop.run();
    raw.send(FrameType::opened);
    raw.send(FrameType::opened);
    loop.run();
    raw.send(FrameType::abort, encode_code(9));
    loop.run();
    EXPECT_TRUE(second->ended);
    EXPECT_TRUE(second->error) << client->dump();
}

TEST_F(RawServer, ResumeBeforeOpenedAndBadCounter)
{
    open();
    accept();
    Wire::cut(wire(1));
    loop.advance(seconds(1));
    EXPECT_EQ(client->state(), "connecting"); // resumed, still waiting for OPENED
    raw.send(FrameType::opened);
    loop.run();
    app->send("abc");
    loop.run();
    raw.answer = [](RawPeer& self, Link& l, const Preface& p) {
        PrefaceReply r;
        r.kind = p.kind;
        r.received = 999;
        l.reply(r, &self);
    };
    Wire::cut(wire(2));
    loop.advance(seconds(1));
    EXPECT_EQ(*client->sink.last("connection_lost")->text.args.begin(), "resume counter");
}

TEST_F(RawClient, ProtocolErrorsOnTheServerSide)
{
    start();
    request();
    ASSERT_TRUE(control.got(FrameType::accept));
    request(); // the same ID again
    ASSERT_TRUE(control.got(FrameType::reject));
    EXPECT_EQ(decode_reject(control.first(FrameType::reject)->payload)->code,
              static_cast<std::uint16_t>(Reason::protocol_error));
    open_data();
    ASSERT_TRUE(data.got(FrameType::opened));
    data.send(FrameType::opened);
    loop.run();
    EXPECT_EQ(*server->sink.last("protocol_error")->text.args.begin(), "OPENED");
}

TEST_F(RawClient, WrongFrameOnTheControlChannel)
{
    start();
    control.send(FrameType::data, bytes("x"));
    loop.run();
    EXPECT_EQ(server->sink.count("control_disconnected"), 1);
}

TEST_F(RawClient, SignedAnnouncements)
{
    // The hub's view: c is its [Client] without host for s; x is an unrelated key.
    Keys x = new_keys();
    Keys h2 = new_keys();
    Node hub(loop, world,
             "[General]\nlisten_port = 7000\n[Client]\nprivate_key = " + c.priv + "\npublic_key = " + s.pub +
                 "\npipe_name = app1\n[Server]\nprivate_key = " + h2.priv + "\npublic_key = " + x.pub +
                 "\npipe_name = db9\n",
             {"10.0.0.2"});
    ASSERT_TRUE(hub.start());
    auto announce = [&](RawPeer& p, const Keys& signer, bool good) {
        auto exp = *p.link->exporter(announce_label, 32);
        Announcement a;
        a.key = signer.key;
        a.signature = *crypto::sign(*parse_key_text(signer.priv), announce_message(exp, signer.key));
        if (!good)
            a.signature[0] ^= 1;
        p.send(FrameType::announce, encode_announce({a}));
        loop.run();
    };
    RawPeer first(loop, world);
    first.connect("10.0.0.2", 7000, RawPeer::identity(s), c.key, Preface{});
    loop.run();
    announce(first, x, true); // not a client without host: ignored
    announce(first, s, true);
    RawPeer second(loop, world); // another pair announces the same server key (CTL-10)
    second.connect("10.0.0.2", 7000, RawPeer::identity(x), h2.key, Preface{});
    loop.run();
    announce(second, s, true);
    EXPECT_EQ(hub.sink.count("control_replaced"), 1);
    announce(second, s, false);
    EXPECT_EQ(*hub.sink.last("protocol_error")->text.args.begin(), "announce signature");
}

TEST_F(RawClient, ConnectionWaitsForTheAnnouncement)
{
    // CTL-12: a client without host waits while an inbound channel has not announced yet.
    Keys x = new_keys();
    Keys c2 = new_keys();
    Node hub(loop, world,
             "[General]\nlisten_port = 7000\nconnect_timeout = 5\n[Client]\nprivate_key = " + c.priv +
                 "\npublic_key = " + s.pub + "\npipe_name = app1\n[Client]\nprivate_key = " + c2.priv +
                 "\npublic_key = " + x.pub + "\npipe_name = app2\n",
             {"10.0.0.2"});
    ASSERT_TRUE(hub.start());
    auto announce = [&](RawPeer& p, const Keys& signer) {
        auto exp = *p.link->exporter(announce_label, 32);
        Announcement a;
        a.key = signer.key;
        a.signature = *crypto::sign(*parse_key_text(signer.priv), announce_message(exp, signer.key));
        p.send(FrameType::announce, encode_announce({a}));
        loop.run();
    };
    RawPeer first(loop, world);
    first.connect("10.0.0.2", 7000, RawPeer::identity(s), c.key, Preface{});
    loop.run();
    auto waiting = hub.pipes.connect(pipe_path("app1"));
    loop.run();
    EXPECT_FALSE(waiting->ended);
    announce(first, s);
    EXPECT_TRUE(first.got(FrameType::request));
    first.link->close();
    loop.run();

    // Still waiting for another channel after an unrelated announcement, then that channel ends.
    RawPeer second(loop, world);
    second.connect("10.0.0.2", 7000, RawPeer::identity(s), c.key, Preface{});
    RawPeer third(loop, world);
    third.connect("10.0.0.2", 7000, RawPeer::identity(x), c2.key, Preface{});
    loop.run();
    auto late = hub.pipes.connect(pipe_path("app1"));
    loop.run();
    announce(second, x);
    EXPECT_FALSE(late->ended);
    third.link->close();
    loop.run();
    EXPECT_TRUE(late->ended);
    EXPECT_EQ(hub.sink.count("no_control_channel"), 1);

    // Gone while waiting (DAT-3); a channel that never announced holds nothing after connect_timeout.
    RawPeer silent(loop, world);
    silent.connect("10.0.0.2", 7000, RawPeer::identity(x), c2.key, Preface{});
    loop.run();
    auto expired = hub.pipes.connect(pipe_path("app1"));
    loop.advance(seconds(5));
    EXPECT_TRUE(expired->ended);
    auto direct = hub.pipes.connect(pipe_path("app1"));
    loop.run();
    EXPECT_TRUE(direct->ended);
    EXPECT_EQ(hub.sink.count("no_control_channel"), 2);
    silent.link->close();
    loop.run();
    EXPECT_EQ(hub.sink.count("no_control_channel"), 2);
}

TEST_F(Edge, StopReleasesEverything)
{
    Node server(loop, world, server_conf(), {"10.0.0.2"});
    ASSERT_TRUE(server.start());
    FakeNetwork probe(world, {"10.0.0.7"});
    StreamPtr held;
    probe.connect("10.0.0.2", 7000, [&](StreamPtr st) { held = std::move(st); });
    loop.run();
    bool done = false;
    server.engine->stop([&] { done = true; }); // aborts the unauthenticated link
    loop.run();
    EXPECT_TRUE(done);

    Node persistent(loop, world, client_conf({}, "[ReverseClients]\nhost = server.example:7000\n"), {"10.0.0.1"});
    ASSERT_TRUE(persistent.start());
    persistent.engine->stop([] {}); // before the name is resolved
    loop.run();
    EXPECT_EQ(persistent.sink.count("control_connected"), 0);
}

TEST_F(Edge, SlowConnectAfterTheDeadline)
{
    world.slow["10.0.0.2"] = seconds(70);
    Node server(loop, world, server_conf(), {"10.0.0.2"});
    Node client(loop, world, client_conf(), {"10.0.0.1"});
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(client.start());
    auto app = client.pipes.connect(pipe_path("app1"));
    loop.advance(seconds(80));
    EXPECT_TRUE(app->ended);
    EXPECT_EQ(client.control_count(), 0u);
}

TEST_F(Edge, CorruptTlsRecordInterrupts)
{
    Node server(loop, world, server_conf(), {"10.0.0.2"});
    Node client(loop, world, client_conf(), {"10.0.0.1"});
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(client.start());
    auto app = client.pipes.connect(pipe_path("app1"));
    loop.run();
    auto w = wire(1);
    w->side[1].inbox.push_back(Bytes{0x17, 0x03, 0x03, 0x00, 0x20, 1,  2,  3,  4,  5,  6,  7,  8,
                                     9,    10,   11,   12,   13,   14, 15, 16, 17, 18, 19, 20, 21,
                                     22,   23,   24,   25,   26,   27, 28, 29, 30, 31, 32});
    Wire::schedule(w, 1);
    loop.run();
    EXPECT_EQ(server.sink.count("connection_interrupted"), 1);
}

TEST_F(Edge, KeepaliveIsSuspendedWhilePaused)
{
    Node server(loop, world, server_conf({}, "keepalive_interval = 1\nkeepalive_timeout = 2\n"), {"10.0.0.2"});
    Node client(loop, world, client_conf(), {"10.0.0.1"});
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(client.start());
    auto app = client.pipes.connect(pipe_path("app1"));
    loop.run();
    auto& service = *server.pipes.services.at(0);
    service.stream->pause(true);
    for (int i = 0; i < 12; ++i)
        app->stream->write(Bytes(100000, 1));
    loop.run();
    loop.advance(seconds(5));
    EXPECT_EQ(server.sink.count("keepalive_timeout"), 0);
    service.stream->pause(false);
    loop.run();
    loop.advance(seconds(1));
    EXPECT_EQ(service.data.size(), 1200000u);
    EXPECT_EQ(server.state(), "connected");
}

TEST_F(RawServer, StopWhileRequestedAndConnecting)
{
    open();
    client->engine->stop([] {}); // requested: closed at once
    loop.run();
    EXPECT_TRUE(app->ended);

    RawPeer peer(loop, world);
    world.listeners.clear();
    peer.identities.push_back(RawPeer::identity(s));
    peer.listen("10.0.0.2", 7000);
    Node node(loop, world, client_conf(), {"10.0.0.1"});
    ASSERT_TRUE(node.start());
    auto a = node.pipes.connect(pipe_path("app1"));
    loop.run();
    world.slow["10.0.0.2"] = seconds(5);
    peer.accepted.at(0)->send(FrameType::accept,
                              encode(Accept{decode_request(peer.first(FrameType::request)->payload)->conn_id, 300}));
    loop.run();
    node.engine->stop([] {}); // the data connect is still pending
    loop.advance(seconds(6));
    EXPECT_TRUE(a->ended);
}

TEST_F(RawClient, InvalidRequestClosesTheChannel)
{
    start();
    auto r = encode(Request{id, c.key, s.key, PipeMode::stream, 300});
    r[80] = 2;
    control.send(FrameType::request, r);
    loop.run();
    EXPECT_EQ(*server->sink.last("protocol_error")->text.args.begin(), "REQUEST");
}

TEST_F(RawClient, StopWhilePipeOpens)
{
    start();
    server->pipes.hold = true;
    request();
    open_data();
    bool done = false;
    server->engine->stop([&] { done = true; });
    server->pipes.release();
    loop.run();
    EXPECT_TRUE(done);
}
