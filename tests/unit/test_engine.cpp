// SPDX-License-Identifier: AGPL-3.0-or-later
#include "engine_harness.hpp"

using namespace swp;
using namespace swp::fake;
using std::chrono::seconds;

namespace {

struct Direct : ::testing::Test {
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
};

} // namespace

TEST_F(Direct, OnDemandConnectionCarriesDataAndCloses)
{
    Node server(loop, world, server_conf(), {"10.0.0.2"});
    Node client(loop, world, client_conf(), {"10.0.0.1"});
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(client.start());
    auto app = client.pipes.connect(pipe_path("app1"));
    ASSERT_TRUE(app);
    loop.run();
    ASSERT_EQ(server.pipes.services.size(), 1u) << client.dump() << "---\n" << server.dump();
    auto& service = *server.pipes.services[0];
    EXPECT_EQ(client.state(), "connected");
    EXPECT_EQ(server.state(), "connected");
    EXPECT_EQ(client.sink.count("connection_opened"), 1);
    EXPECT_EQ(server.sink.count("control_connected"), 1);

    app->send("hello");
    loop.run();
    EXPECT_EQ(service.text(), "hello");
    service.send("world");
    loop.run();
    EXPECT_EQ(app->text(), "world");
    loop.advance(Millis(200)); // ACKs

    auto st = Json(client.engine->status());
    EXPECT_EQ(*st.get("connections")->get("active")->integer(), 1);
    const auto& d = st.get("data")->array()->at(0);
    EXPECT_EQ(*d.get("bytes_sent")->integer(), 5);
    EXPECT_EQ(*d.get("bytes_received")->integer(), 5);
    EXPECT_EQ(*d.get("peer_address")->string(), "10.0.0.2:7000");
    EXPECT_EQ(*d.get("section")->string(), "Client");
    EXPECT_EQ(*d.get("pipe")->string(), "app1");
    const auto& ctl = st.get("control")->array()->at(0);
    EXPECT_EQ(*ctl.get("kind")->string(), "on_demand");
    EXPECT_EQ(*ctl.get("direction")->string(), "outbound");
    auto sst = Json(server.engine->status());
    EXPECT_EQ(*sst.get("control")->array()->at(0).get("direction")->string(), "inbound");

    app->stream->close();
    loop.run();
    EXPECT_TRUE(service.ended);
    EXPECT_EQ(client.sink.count("connection_closed"), 1);
    EXPECT_EQ(server.sink.count("connection_closed"), 1);
    EXPECT_EQ(client.data_count(), 0u);
    EXPECT_EQ(server.data_count(), 0u);
    EXPECT_EQ(client.control_count(), 0u); // CTL-2
    EXPECT_EQ(server.control_count(), 0u);
}

TEST_F(Direct, ServiceClosesFirst)
{
    Node server(loop, world, server_conf(), {"10.0.0.2"});
    Node client(loop, world, client_conf(), {"10.0.0.1"});
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(client.start());
    auto app = client.pipes.connect(pipe_path("app1"));
    loop.run();
    auto& service = *server.pipes.services[0];
    service.send("bye");
    service.stream->close();
    loop.run();
    EXPECT_EQ(app->text(), "bye");
    EXPECT_TRUE(app->ended);
    EXPECT_EQ(client.data_count(), 0u);
    EXPECT_EQ(server.data_count(), 0u);
}

TEST_F(Direct, ResumesAfterBreakWithoutLossOrDuplicates)
{
    Node server(loop, world, server_conf(), {"10.0.0.2"});
    Node client(loop, world, client_conf(), {"10.0.0.1"});
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(client.start());
    auto app = client.pipes.connect(pipe_path("app1"));
    loop.run();
    auto& service = *server.pipes.services[0];
    app->send("one ");
    loop.run();
    world.cut_all();
    app->send("two ");
    service.send("back");
    loop.run();
    EXPECT_EQ(client.state(), "interrupted");
    EXPECT_EQ(server.state(), "interrupted");
    EXPECT_EQ(client.sink.count("connection_interrupted"), 1);
    loop.advance(seconds(1)); // backoff
    EXPECT_EQ(client.sink.count("connection_resumed"), 1);
    EXPECT_EQ(server.sink.count("connection_resumed"), 1);
    EXPECT_EQ(client.state(), "connected");
    EXPECT_EQ(service.text(), "one two ");
    EXPECT_EQ(app->text(), "back");
    auto st = Json(client.engine->status());
    EXPECT_EQ(*st.get("data")->array()->at(0).get("resumptions")->integer(), 1);
}

TEST_F(Direct, RecoverTimeoutZeroClosesAtOnce)
{
    Node server(loop, world, server_conf("recover_timeout = 0\n"), {"10.0.0.2"});
    Node client(loop, world, client_conf(), {"10.0.0.1"});
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(client.start());
    auto app = client.pipes.connect(pipe_path("app1"));
    loop.run();
    world.cut_all();
    loop.run();
    EXPECT_TRUE(app->ended);
    EXPECT_EQ(client.sink.count("connection_lost"), 1);
    EXPECT_EQ(server.sink.count("connection_lost"), 1);
}

TEST_F(Direct, RecoverTimeoutExpires)
{
    Node server(loop, world, server_conf("recover_timeout = 5\n"), {"10.0.0.2"});
    Node client(loop, world, client_conf(), {"10.0.0.1"});
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(client.start());
    auto app = client.pipes.connect(pipe_path("app1"));
    loop.run();
    world.refuse.insert("10.0.0.2");
    world.cut_all();
    loop.advance(seconds(6));
    EXPECT_TRUE(app->ended);
    EXPECT_EQ(client.sink.count("connection_lost"), 1);
    EXPECT_EQ(server.sink.count("connection_lost"), 1);
    EXPECT_GE(client.attempts.size(), 4u);
}

TEST_F(Direct, ResumeAfterRestartIsUnknown)
{
    auto server = std::make_unique<Node>(loop, world, server_conf(), std::vector<std::string>{"10.0.0.2"});
    Node client(loop, world, client_conf(), {"10.0.0.1"});
    ASSERT_TRUE(server->start());
    ASSERT_TRUE(client.start());
    auto app = client.pipes.connect(pipe_path("app1"));
    loop.run();
    server.reset();
    loop.run();
    server = std::make_unique<Node>(loop, world, server_conf(), std::vector<std::string>{"10.0.0.2"});
    ASSERT_TRUE(server->start());
    loop.advance(seconds(1));
    EXPECT_TRUE(app->ended);
    EXPECT_EQ(client.sink.count("connection_lost"), 1);
    EXPECT_EQ(*client.sink.last("connection_lost")->find("conn"), *client.sink.last("connection_opened")->find("conn"));
}

namespace {

struct Nat : ::testing::Test {
    FakeLoop loop;
    World world{loop};
    Keys s = new_keys();
    Keys c = new_keys();

    std::string nat_conf(const std::string& extra = {}, const std::string& general = {})
    {
        return "[General]\n" + general +
               "[ReverseClients]\nhost = hub.example:7000\n[Server]\nprivate_key = " + s.priv +
               "\npublic_key = " + c.pub + "\npipe_name = db1\nhost = hub.example:7000\n" + extra;
    }
    std::string hub_conf(const std::string& extra = {}, const std::string& general = {})
    {
        return "[General]\nlisten_port = 7000\n" + general + "[Client]\nprivate_key = " + c.priv +
               "\npublic_key = " + s.pub + "\npipe_name = app1\n" + extra;
    }
    void SetUp() override { world.dns["hub.example"] = {"fd00::9", "10.0.0.9"}; }
};

} // namespace

TEST_F(Nat, ServerBehindNatAnnouncesAndBuildsTheDataConnection)
{
    Node hub(loop, world, hub_conf(), {"10.0.0.9", "fd00::9"});
    Node nat(loop, world, nat_conf(), {"10.0.0.5", "fd00::5"});
    ASSERT_TRUE(hub.start());
    ASSERT_TRUE(nat.start());
    loop.run();
    EXPECT_EQ(nat.sink.count("control_connected"), 1);
    auto st = Json(hub.engine->status());
    EXPECT_EQ(*st.get("control")->array()->at(0).get("kind")->string(), "persistent");
    auto nst = Json(nat.engine->status());
    EXPECT_EQ(*nst.get("control")->array()->at(0).get("host")->string(), "hub.example:7000");
    EXPECT_EQ(*nst.get("control")->array()->at(0).get("peer_address")->string(), "fd00::9:7000");

    auto app = hub.pipes.connect(pipe_path("app1"));
    loop.run();
    ASSERT_EQ(nat.pipes.services.size(), 1u) << hub.dump() << "---\n" << nat.dump();
    app->send("ping");
    loop.run();
    EXPECT_EQ(nat.pipes.services[0]->text(), "ping");

    // The data connection is built by the NAT side and resumed by it.
    world.cut_all();
    loop.run();
    EXPECT_EQ(hub.state(), "interrupted");
    loop.advance(seconds(1));
    EXPECT_EQ(hub.state(), "connected") << hub.dump() << "---\n" << nat.dump();
    EXPECT_EQ(nat.sink.count("control_retry"), 1);
    EXPECT_EQ(nat.sink.count("control_connected"), 2);

    // PONG resets the backoff (CTL-4).
    loop.advance(seconds(16));
    world.cut_all();
    loop.advance(seconds(1));
    EXPECT_EQ(nat.attempts, (std::vector<unsigned>{1, 1, 1, 1})); // control and data each start at 1 again
}

TEST_F(Nat, PersistentChannelGivesUp)
{
    Node nat(loop, world, nat_conf({}, "retry_attempts = 3\n"), {"10.0.0.5"});
    ASSERT_TRUE(nat.start());
    loop.advance(seconds(10));
    EXPECT_EQ(nat.sink.count("control_gave_up"), 1);
    EXPECT_EQ(nat.attempts, (std::vector<unsigned>{1, 2}));
    auto st = Json(nat.engine->status());
    EXPECT_EQ(*st.get("control")->array()->at(0).get("state")->string(), "given_up");
}

TEST_F(Nat, ClientWithoutChannelFails)
{
    Node hub(loop, world, hub_conf(), {"10.0.0.9"});
    ASSERT_TRUE(hub.start());
    auto app = hub.pipes.connect(pipe_path("app1"));
    loop.run();
    EXPECT_TRUE(app->ended);
    EXPECT_EQ(hub.sink.count("no_control_channel"), 1);
}

TEST_F(Nat, KeepaliveTimeoutClosesTheChannel)
{
    Node hub(loop, world, hub_conf(), {"10.0.0.9"});
    Node nat(loop, world, nat_conf({}, "keepalive_interval = 5\nkeepalive_timeout = 10\n"), {"10.0.0.5"});
    ASSERT_TRUE(hub.start());
    ASSERT_TRUE(nat.start());
    loop.run();
    for (const auto& w : world.wires)
        if (auto p = w.lock())
            p->stalled = true;
    loop.advance(seconds(11));
    EXPECT_EQ(nat.sink.count("keepalive_timeout"), 1);
    EXPECT_EQ(nat.sink.count("control_disconnected"), 1);
    EXPECT_EQ(nat.sink.last("control_disconnected")->level, Level::warn);
}

TEST_F(Nat, NewChannelReplacesTheOldOne)
{
    Node hub(loop, world, hub_conf(), {"10.0.0.9"});
    Node nat(loop, world, nat_conf(), {"10.0.0.5"});
    Node twin(loop, world, nat_conf(), {"10.0.0.6"});
    ASSERT_TRUE(hub.start());
    ASSERT_TRUE(nat.start());
    loop.run();
    ASSERT_TRUE(twin.start());
    loop.run();
    EXPECT_EQ(hub.sink.count("control_replaced"), 1);
    EXPECT_EQ(hub.control_count(), 1u);
}

TEST_F(Nat, PersistentClientChannel)
{
    // The client side keeps a channel to the server (B-08) and requests over it.
    Node server(loop, world,
                "[General]\nlisten_port = 7000\n[Server]\nprivate_key = " + s.priv + "\npublic_key = " + c.pub +
                    "\npipe_name = db1\n",
                {"10.0.0.9"});
    Node client(loop, world,
                "[ReverseClients]\nhost = hub.example:7000\n[Client]\nprivate_key = " + c.priv +
                    "\npublic_key = " + s.pub + "\npipe_name = app1\nhost = hub.example:7000\n",
                {"10.0.0.5"});
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(client.start());
    auto early = client.pipes.connect(pipe_path("app1"));
    loop.run();
    EXPECT_TRUE(early->ended); // CTL-5: not up yet
    auto app = client.pipes.connect(pipe_path("app1"));
    loop.run();
    EXPECT_EQ(server.pipes.services.size(), 1u);
    EXPECT_EQ(client.state(), "connected");
    app->stream->close();
    loop.run();
    EXPECT_EQ(client.control_count(), 1u); // persistent
}
