// SPDX-License-Identifier: AGPL-3.0-or-later
#ifdef _WIN32
#include "platform/windows/net.hpp"
#include "platform/windows/stream.hpp"
#include "win_harness.hpp"

#include <gtest/gtest.h>

#include <thread>

using namespace swp;
using namespace swp::win;

namespace {

std::uint16_t free_port()
{
    init_winsock();
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a);
    int len = sizeof a;
    getsockname(s, reinterpret_cast<sockaddr*>(&a), &len);
    closesocket(s);
    return ntohs(a.sin_port);
}

using test::Peer;
using Api_ = test::SavedApi;

class WinNet : public ::testing::Test {
protected:
    IocpLoop loop;
    WinNetwork net{loop};
    std::uint16_t port = free_port();
    Peer server, client;

    // Runs the loop until pred holds or 5 s passed.
    void until(const std::function<bool()>& pred) { test::until(loop, pred); }

    void connect_pair(const std::string& address = "127.0.0.1")
    {
        ASSERT_TRUE(net.listen(address, port, [this](StreamPtr s) {
            server.stream = std::move(s);
            server.stream->start(&server);
        }));
        net.connect(address, port, [this](StreamPtr s) {
            client.stream = std::move(s);
            if (client.stream)
                client.stream->start(&client);
        });
        until([this] { return server.stream && client.stream; });
        ASSERT_TRUE(server.stream && client.stream);
    }
};

} // namespace

TEST(WinLoop, TimersPostAndQuit)
{
    IocpLoop loop;
    ASSERT_TRUE(loop.valid());
    std::vector<int> order;
    auto cancelled = loop.add_timer(Millis(5), [&] { order.push_back(99); });
    loop.add_timer(Millis(20), [&] {
        order.push_back(2);
        loop.quit();
    });
    loop.add_timer(Millis(10), [&] { order.push_back(1); });
    loop.cancel_timer(cancelled);
    loop.cancel_timer(cancelled);
    loop.cancel_timer(0);
    std::thread([&] { loop.post([&] { order.push_back(0); }); }).join();
    loop.run();
    EXPECT_EQ(order, (std::vector<int>{0, 1, 2}));
    EXPECT_GT(loop.wall_time(), 1700000000);
}

TEST(WinLoop, CreateFails)
{
    Api_ keep;
    api().CreateIoCompletionPort = [](HANDLE, HANDLE, ULONG_PTR, DWORD) -> HANDLE { return nullptr; };
    IocpLoop loop;
    EXPECT_FALSE(loop.valid());
}

TEST_F(WinNet, DataBothWaysAndClose)
{
    connect_pair();
    EXPECT_EQ(server.stream->peer().substr(0, 10), "127.0.0.1:");
    EXPECT_EQ(client.stream->peer(), "127.0.0.1:" + std::to_string(port));
    client.send("hello");
    server.send("world");
    until([this] { return server.data == "hello" && client.data == "world"; });
    EXPECT_EQ(server.data, "hello");
    EXPECT_GE(client.drained, 1);
    std::string big(1 << 20, 'x');
    client.send(big);
    EXPECT_GT(client.stream->queued(), 0u);
    client.stream->close();
    client.stream.reset();
    until([this] { return server.ended; });
    EXPECT_EQ(server.data.size(), 5 + big.size());
    EXPECT_FALSE(server.error);
}

TEST_F(WinNet, AbortAndPause)
{
    connect_pair();
    server.stream->pause(true);
    client.send("abc");
    until([this] { return client.drained > 0; });
    loop.add_timer(Millis(50), [this] { loop.quit(); });
    loop.run();
    EXPECT_EQ(server.data, "");
    server.stream->pause(false);
    until([this] { return server.data == "abc"; });
    server.stream->pause(true);
    server.stream->pause(false);
    client.stream.reset(); // aborts
    until([this] { return server.ended; });
    EXPECT_TRUE(server.error);
    server.send("ignored");
}

TEST_F(WinNet, Ipv6AndResolve)
{
    connect_pair("::1");
    EXPECT_EQ(client.stream->peer(), "[::1]:" + std::to_string(port));
    auto now = net.resolve_now("localhost");
    EXPECT_FALSE(now.empty());
    std::vector<std::string> later{"x"};
    net.resolve("127.0.0.1", [&](std::vector<std::string> a) { later = std::move(a); });
    until([&] { return later.size() == 1 && later[0] == "127.0.0.1"; });
    EXPECT_EQ(later, (std::vector<std::string>{"127.0.0.1"}));
    Api_ keep;
    api().GetAddrInfoW = [](PCWSTR, PCWSTR, const ADDRINFOW*, PADDRINFOW*) -> INT { return WSAHOST_NOT_FOUND; };
    EXPECT_TRUE(net.resolve_now("name.invalid").empty());
}

TEST_F(WinNet, ListenAndConnectErrors)
{
    auto nothing = [](StreamPtr) {};
    EXPECT_EQ(net.listen("not an address", port, nothing).error().id, "err_net_bind");
    ASSERT_TRUE(net.listen("127.0.0.1", port, nothing));
    EXPECT_EQ(net.listen("127.0.0.1", port, nothing).error().id, "err_net_bind");
    net.stop_listening();
    {
        Api_ keep;
        api().WSASocketW = [](int, int, int, LPWSAPROTOCOL_INFOW, GROUP, DWORD) -> SOCKET {
            WSASetLastError(WSAEAFNOSUPPORT);
            return INVALID_SOCKET;
        };
        EXPECT_EQ(net.listen("::", port, nothing).error().id, "err_net_no_ipv6");
        api().WSASocketW = [](int, int, int, LPWSAPROTOCOL_INFOW, GROUP, DWORD) -> SOCKET {
            WSASetLastError(WSAEMFILE);
            return INVALID_SOCKET;
        };
        EXPECT_EQ(net.listen("::", port, nothing).error().id, "err_net_bind");
        bool failed = false;
        net.connect("127.0.0.1", port, [&](StreamPtr s) { failed = !s; });
        until([&] { return failed; });
        EXPECT_TRUE(failed);
    }
    {
        Api_ keep;
        api().CreateIoCompletionPort = [](HANDLE, HANDLE, ULONG_PTR, DWORD) -> HANDLE { return nullptr; };
        EXPECT_EQ(net.listen("127.0.0.1", port, nothing).error().id, "err_system");
        bool failed = false;
        net.connect("127.0.0.1", port, [&](StreamPtr s) { failed = !s; });
        until([&] { return failed; });
        EXPECT_TRUE(failed);
    }
    int results = 0;
    net.connect("bad", port, [&](StreamPtr s) { results += !s; });
    net.connect("127.0.0.1", port, [&](StreamPtr s) { results += !s; }); // refused
    until([&] { return results == 2; });
    EXPECT_EQ(results, 2);
    {
        Api_ keep;
        api().ConnectEx = [](SOCKET, const sockaddr*, int, PVOID, DWORD, LPDWORD, LPOVERLAPPED) -> BOOL {
            WSASetLastError(WSAENETUNREACH);
            return FALSE;
        };
        bool failed = false;
        net.connect("127.0.0.1", port, [&](StreamPtr s) { failed = !s; });
        until([&] { return failed; });
        EXPECT_TRUE(failed);
    }
}

TEST_F(WinNet, AcceptRetriesAfterErrors)
{
    Api_ keep;
    static int calls;
    calls = 0;
    api().AcceptEx = [](SOCKET, SOCKET, PVOID, DWORD, DWORD, DWORD, LPDWORD, LPOVERLAPPED) -> BOOL {
        ++calls;
        WSASetLastError(WSAENOBUFS);
        return FALSE;
    };
    ASSERT_TRUE(net.listen("127.0.0.1", port, [](StreamPtr) {}));
    until([] { return calls >= 2; });
    EXPECT_GE(calls, 2);
    api() = keep.saved;
    net.connect("127.0.0.1", port, [this](StreamPtr s) { client.stream = std::move(s); });
    until([this] { return client.stream != nullptr; });
    EXPECT_TRUE(client.stream);
}

TEST_F(WinNet, PendingConnectAtDestruction)
{
    auto other = std::make_unique<WinNetwork>(loop);
    bool called = false;
    other->connect("192.0.2.1", 9, [&](StreamPtr) { called = true; }); // TEST-NET-1, never answers
    other->resolve("localhost", [&](std::vector<std::string>) { called = true; });
    other.reset();
    loop.add_timer(Millis(100), [this] { loop.quit(); });
    loop.run();
    EXPECT_FALSE(called);
}
#endif
#ifdef _WIN32
TEST_F(WinNet, CloseAbortAndWriteOrder)
{
    connect_pair();
    client.stream->close(); // nothing queued: closes at once
    client.stream->close();
    client.send("after close");
    client.stream->abort();
    until([this] { return server.ended; });
    EXPECT_EQ(server.data, "");
    server.send(std::string(4 << 20, 'z'));
    server.stream->abort(); // the pending write completes aborted
    test::spin(loop, Millis(50));
}

TEST_F(WinNet, StoppedListenerAndFailedAcceptSocket)
{
    ASSERT_TRUE(net.listen("127.0.0.1", port, [](StreamPtr) {}));
    net.stop_listening();
    test::spin(loop, Millis(30)); // the aborted accept arrives

    Api_ keep;
    static int sockets;
    sockets = 0;
    static decltype(api().WSASocketW) real;
    real = keep.saved.WSASocketW;
    api().WSASocketW = [](int a, int b, int c, LPWSAPROTOCOL_INFOW d, GROUP e, DWORD f) -> SOCKET {
        if (++sockets == 2) { // the socket for the first accept
            WSASetLastError(WSAEMFILE);
            return INVALID_SOCKET;
        }
        return real(a, b, c, d, e, f);
    };
    connect_pair();
    EXPECT_GE(sockets, 3);
}
#endif
