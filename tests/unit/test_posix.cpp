// SPDX-License-Identifier: AGPL-3.0-or-later
#ifndef _WIN32
#include "platform/posix/api.hpp"
#include "platform/posix/net.hpp"
#include "platform/posix/pipes.hpp"
#include "platform/posix/stream.hpp"
#include "platform/posix/system.hpp"

#include <gtest/gtest.h>

#include <sys/un.h>

#include <csignal>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>
#include <utility>
#include <vector>

#include <sys/wait.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif

using namespace swp;
using namespace swp::posix;

namespace {

struct Peer : Stream::Handler {
    StreamPtr stream;
    std::string data;
    bool ended = false, error = false;
    int drained = 0;
    void on_data(ByteView d) override { data.append(reinterpret_cast<const char*>(d.data()), d.size()); }
    void on_end(bool e) override
    {
        ended = true;
        error = e;
    }
    void on_drained() override { ++drained; }
    void send(std::string_view s) { stream->write({reinterpret_cast<const std::uint8_t*>(s.data()), s.size()}); }
    void take(StreamPtr s)
    {
        stream = std::move(s);
        if (stream)
            stream->start(this);
    }
};

struct SavedApi {
    Api saved = api();
    ~SavedApi() { api() = saved; }
};

void until(PosixLoop& loop, const std::function<bool()>& pred)
{
    auto limit = loop.add_timer(Millis(5000), [&loop] { loop.quit(); });
    std::function<void()> check = [&] {
        if (pred())
            return loop.quit();
        loop.add_timer(Millis(5), check);
    };
    loop.post(check);
    loop.run();
    loop.cancel_timer(limit);
}

void spin(PosixLoop& loop, Millis d)
{
    loop.add_timer(d, [&loop] { loop.quit(); });
    loop.run();
}

std::uint16_t free_port()
{
    int s = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a);
    socklen_t len = sizeof a;
    getsockname(s, reinterpret_cast<sockaddr*>(&a), &len);
    close(s);
    return ntohs(a.sin_port);
}

std::filesystem::path temp_dir()
{
    static int n = 0;
    auto p =
        std::filesystem::temp_directory_path() / ("swp-ut-" + std::to_string(getpid()) + "-" + std::to_string(++n));
    std::filesystem::create_directories(p);
    return p;
}

class PosixNet : public ::testing::Test {
protected:
    PosixLoop loop;
    PosixNetwork net{loop};
    std::uint16_t port = free_port();
    Peer server, client;

    void connect_pair(const std::string& address = "127.0.0.1")
    {
        ASSERT_TRUE(net.listen(address, port, [this](StreamPtr s) { server.take(std::move(s)); }));
        net.connect(address, port, [this](StreamPtr s) { client.take(std::move(s)); });
        until(loop, [this] { return server.stream && client.stream; });
        ASSERT_TRUE(server.stream && client.stream);
    }
};

class PosixPipe : public ::testing::Test {
protected:
    PosixLoop loop;
    PosixPipes pipes{loop};
    std::filesystem::path dir = temp_dir();
    Peer server, client;

    void TearDown() override
    {
        pipes.close_all();
        std::filesystem::remove_all(dir);
    }
    Section section(const std::string& file = "a.sock")
    {
        Section s;
        s.kind = SectionKind::client;
        s.pipe = {false, (dir / file).string()};
        s.pipe_name = s.pipe.path;
        return s;
    }
    void pair(const Section& s)
    {
        ASSERT_TRUE(pipes.serve(s, [this](StreamPtr p) { server.take(std::move(p)); }));
        pipes.open(s, Millis(1000), [this](StreamPtr p) { client.take(std::move(p)); });
        until(loop, [this] { return server.stream && client.stream; });
        ASSERT_TRUE(server.stream && client.stream);
    }
    std::string open_result(const Section& s)
    {
        bool done = false, got = false;
        pipes.open(s, Millis(500), [&](StreamPtr p) {
            done = true;
            got = p != nullptr;
        });
        until(loop, [&] { return done; });
        return got ? "stream" : done ? "null" : "none";
    }
};

} // namespace

TEST(PosixLoopTest, TimersPostAndQuit)
{
    PosixLoop loop;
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
    std::thread([&] { loop.post([&] { order.push_back(0); }); }).join();
    loop.run();
    EXPECT_EQ(order, (std::vector<int>{0, 1, 2}));
    EXPECT_GT(loop.wall_time(), 1700000000);
    loop.quit();
    loop.run(); // returns at once
}

TEST(PosixLoopTest, CallbackForgetsAnotherReadyDescriptor)
{
    PosixLoop loop;
    int a[2], b[2];
    ASSERT_EQ(pipe(a), 0);
    ASSERT_EQ(pipe(b), 0);
    int calls = 0;
    auto forget = [&](int other) {
        return [&, other](bool, bool) {
            ++calls;
            loop.watch(other, false, false, nullptr);
            loop.quit();
        };
    };
    loop.watch(a[0], true, false, forget(b[0]));
    loop.watch(b[0], true, false, forget(a[0]));
    ASSERT_EQ(write(a[1], "x", 1), 1);
    ASSERT_EQ(write(b[1], "x", 1), 1);
    loop.run();
    EXPECT_EQ(calls, 1);
    for (int fd : {a[0], a[1], b[0], b[1]})
        close(fd);
}

TEST(PosixLoopTest, ForgettingAnUnknownDescriptor)
{
    PosixLoop loop;
    int fds[2];
    ASSERT_EQ(pipe(fds), 0);
    loop.watch(fds[0], false, false, nullptr);
    loop.watch(fds[0], true, false, nullptr);
    loop.watch(fds[0], true, false, [&](bool, bool) { loop.quit(); });
    ASSERT_EQ(write(fds[1], "x", 1), 1);
    auto limit = loop.add_timer(Millis(5000), [&] {
        ADD_FAILURE() << "not ready";
        loop.quit();
    });
    loop.run();
    loop.cancel_timer(limit);
    loop.watch(fds[0], false, false, nullptr);
    close(fds[0]);
    close(fds[1]);
}

TEST(PosixLoopTest, CreateFails)
{
    SavedApi keep;
    api().pipe = [](int*) { return -1; };
    PosixLoop loop;
    EXPECT_FALSE(loop.valid());
}

TEST_F(PosixNet, DataBothWaysAndClose)
{
    connect_pair();
    EXPECT_EQ(server.stream->peer().substr(0, 10), "127.0.0.1:");
    EXPECT_EQ(client.stream->peer(), "127.0.0.1:" + std::to_string(port));
    client.send("hello");
    server.send("world");
    until(loop, [this] { return server.data == "hello" && client.data == "world"; });
    EXPECT_GE(client.drained, 1);
    std::string big(8 << 20, 'x');
    client.send(big);
    EXPECT_GT(client.stream->queued(), 0u);
    client.stream->close();
    client.stream->close();
    client.send("after close");
    client.stream.reset();
    until(loop, [this] { return server.ended; });
    EXPECT_EQ(server.data.size(), 5 + big.size());
    EXPECT_FALSE(server.error);
}

TEST_F(PosixNet, AbortPauseAndIpv6)
{
    connect_pair("::1");
    EXPECT_EQ(client.stream->peer(), "[::1]:" + std::to_string(port));
    server.stream->pause(true);
    client.send("abc");
    spin(loop, Millis(30));
    EXPECT_EQ(server.data, "");
    server.stream->pause(false);
    until(loop, [this] { return server.data == "abc"; });
    client.stream->close(); // nothing queued: closes at once
    until(loop, [this] { return server.ended; });
    EXPECT_FALSE(server.error);
    server.send(std::string(8 << 20, 'z'));
    server.stream->abort();
    server.stream->abort();
}

TEST_F(PosixNet, ResetIsAnError)
{
    connect_pair();
    client.stream.reset(); // aborts
    until(loop, [this] { return server.ended; });
    EXPECT_TRUE(server.error);
}

TEST_F(PosixNet, Resolve)
{
    EXPECT_FALSE(net.resolve_now("localhost").empty());
    std::vector<std::string> later{"x"};
    net.resolve("127.0.0.1", [&](std::vector<std::string> a) { later = std::move(a); });
    until(loop, [&] { return later.size() == 1 && later[0] == "127.0.0.1"; });
    EXPECT_EQ(later, (std::vector<std::string>{"127.0.0.1"}));
    SavedApi keep;
    api().getaddrinfo = [](const char*, const char*, const addrinfo*, addrinfo**) { return EAI_NONAME; };
    EXPECT_TRUE(net.resolve_now("name.invalid").empty());
}

TEST_F(PosixNet, ListenAndConnectErrors)
{
    auto nothing = [](StreamPtr) {};
    EXPECT_EQ(net.listen("not an address", port, nothing).error().id, "err_net_bind");
    ASSERT_TRUE(net.listen("127.0.0.1", port, nothing));
    EXPECT_EQ(net.listen("127.0.0.1", port, nothing).error().id, "err_net_bind");
    net.stop_listening();
    int results = 0;
    {
        SavedApi keep;
        api().socket = [](int, int, int) {
            errno = EAFNOSUPPORT;
            return -1;
        };
        EXPECT_EQ(net.listen("::", port, nothing).error().id, "err_net_no_ipv6");
        api().socket = [](int, int, int) {
            errno = EMFILE;
            return -1;
        };
        EXPECT_EQ(net.listen("::", port, nothing).error().id, "err_net_bind");
        net.connect("127.0.0.1", port, [&](StreamPtr s) { results += !s; });
        api().socket = keep.saved.socket;
        api().connect = [](int, const sockaddr*, socklen_t) {
            errno = ENETUNREACH;
            return -1;
        };
        net.connect("127.0.0.1", port, [&](StreamPtr s) { results += !s; });
    }
    net.connect("bad", port, [&](StreamPtr s) { results += !s; });
    net.connect("127.0.0.1", port, [&](StreamPtr s) { results += !s; }); // refused
    until(loop, [&] { return results == 4; });
    EXPECT_EQ(results, 4);
}

TEST_F(PosixNet, AcceptErrorsPauseTheListener)
{
    SavedApi keep;
    static int calls;
    calls = 0;
    api().accept = [](int fd, sockaddr* a, socklen_t* l) {
        if (++calls == 1) {
            errno = EMFILE;
            return -1;
        }
        if (calls == 2) {
            errno = EAGAIN;
            return -1;
        }
        return ::accept(fd, a, l);
    };
    connect_pair();
    EXPECT_GE(calls, 3);
}

TEST_F(PosixNet, PendingConnectAtDestruction)
{
    auto other = std::make_unique<PosixNetwork>(loop);
    bool called = false;
    other->connect("192.0.2.1", 9, [&](StreamPtr) { called = true; }); // TEST-NET-1, never answers
    other->resolve("localhost", [&](std::vector<std::string>) { called = true; });
    other.reset();
    spin(loop, Millis(100));
    EXPECT_FALSE(called);
}

TEST_F(PosixNet, SendAndReceiveErrors)
{
    connect_pair();
    {
        SavedApi keep;
        static bool once;
        once = true;
        api().send = [](int fd, const void* d, size_t n, int f) -> ssize_t {
            if (std::exchange(once, false))
                return (errno = EAGAIN), -1;
            return ::send(fd, d, n, f);
        };
        client.send("again");
        until(loop, [this] { return server.data == "again"; });
    }
    server.data.clear();
    {
        SavedApi keep;
        api().send = [](int, const void*, size_t, int) -> ssize_t {
            errno = EPIPE;
            return -1;
        };
        client.send("x");
        until(loop, [this] { return client.ended; });
        EXPECT_TRUE(client.error);
        server.send("y");
        server.stream->close(); // the write fails while closing
        spin(loop, Millis(20));
    }
    Peer a, b;
    std::uint16_t other = free_port();
    ASSERT_TRUE(net.listen("127.0.0.1", other, [&](StreamPtr s) { a.take(std::move(s)); }));
    net.connect("127.0.0.1", other, [&](StreamPtr s) { b.take(std::move(s)); });
    until(loop, [&] { return a.stream && b.stream; });
    SavedApi keep;
    api().recv = [](int, void*, size_t, int) -> ssize_t {
        errno = ECONNRESET;
        return -1;
    };
    b.send("z");
    until(loop, [&] { return a.ended; });
    EXPECT_TRUE(a.error);
}

TEST(PosixPipeNames, CredentialsAndAccounts)
{
    EXPECT_EQ(parse_credentials("1000:100")->uid, 1000u);
    EXPECT_EQ(parse_credentials("1000:100")->gid, 100u);
    EXPECT_FALSE(parse_credentials("1000"));
    EXPECT_FALSE(parse_credentials("a:1"));
    EXPECT_FALSE(parse_credentials("1:"));
    EXPECT_EQ(*find_user("0"), 0u);
    EXPECT_EQ(*find_user("root"), 0u);
    EXPECT_FALSE(find_user("no-such-user-x"));
    EXPECT_EQ(*find_group("0"), 0u);
    EXPECT_TRUE(find_group(getgrgid(0)->gr_name));
    EXPECT_FALSE(find_group("no-such-group-x"));
    SavedApi keep;
    api().geteuid = [] { return uid_t{1000}; };
    api().getegid = [] { return gid_t{100}; };
    EXPECT_TRUE(may_impersonate("1000:100"));
    EXPECT_FALSE(may_impersonate("1001:100"));
    EXPECT_FALSE(may_impersonate("x"));
    api().geteuid = [] { return uid_t{0}; };
    EXPECT_TRUE(may_impersonate("1001:100"));
}

TEST_F(PosixPipe, UnixSockets)
{
    auto s = section();
    s.pipe_mode = 0660;
    pair(s);
    struct stat st{};
    ASSERT_EQ(lstat(s.pipe.path.c_str(), &st), 0);
    EXPECT_EQ(st.st_mode & 0777, 0660u);
    client.send("over unix");
    until(loop, [this] { return server.data == "over unix"; });
    EXPECT_EQ(pipes.serve(s, [](StreamPtr) {}).error().id, "err_pipe_busy");
    pipes.close_all(); // PIPE-7
    EXPECT_FALSE(std::filesystem::exists(s.pipe.path));
    EXPECT_EQ(open_result(s), "null");

    // a stale socket file is replaced (PIPE-2)
    int raw = socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    std::memcpy(a.sun_path, s.pipe.path.data(), s.pipe.path.size());
    ASSERT_EQ(bind(raw, reinterpret_cast<sockaddr*>(&a), sizeof a), 0);
    close(raw);
    EXPECT_TRUE(pipes.serve(s, [](StreamPtr) {}));
}

TEST_F(PosixPipe, Errors)
{
    auto file = section("plain.txt");
    std::ofstream(file.pipe.path) << "x";
    EXPECT_EQ(pipes.serve(file, [](StreamPtr) {}).error().id, "err_pipe_create");
    auto longer = section(std::string(120, 'l'));
    EXPECT_EQ(pipes.serve(longer, [](StreamPtr) {}).error().id, "err_pipe_create");
    EXPECT_EQ(open_result(longer), "null");
    auto owner = section("o.sock");
    owner.pipe_owner = "no-such-user-y";
    EXPECT_EQ(pipes.serve(owner, [](StreamPtr) {}).error().id, "err_pipe_owner");
    owner.pipe_owner.clear();
    owner.pipe_group = "no-such-group-y";
    EXPECT_EQ(pipes.serve(owner, [](StreamPtr) {}).error().id, "err_pipe_owner");
    owner.pipe_owner = std::to_string(geteuid());
    owner.pipe_group = std::to_string(getegid());
    EXPECT_TRUE(pipes.serve(owner, [](StreamPtr) {}));

    struct Case {
        const char* name;
        void (*setup)();
    };
    for (auto c :
         {Case{"socket", [] { api().socket = [](int, int, int) { return (errno = EMFILE), -1; }; }},
          Case{"bind", [] { api().bind = [](int, const sockaddr*, socklen_t) { return (errno = EACCES), -1; }; }},
          Case{"chmod", [] { api().chmod = [](const char*, mode_t) { return (errno = EPERM), -1; }; }},
          Case{"chown", [] { api().chown = [](const char*, uid_t, gid_t) { return (errno = EPERM), -1; }; }},
          Case{"listen", [] { api().listen = [](int, int) { return (errno = EINVAL), -1; }; }}}) {
        SavedApi keep;
        c.setup();
        auto s = section(std::string(c.name) + ".sock");
        s.pipe_owner = std::to_string(geteuid()); // possible without root
        EXPECT_EQ(pipes.serve(s, [](StreamPtr) {}).error().id, "err_pipe_create") << c.name;
        EXPECT_FALSE(std::filesystem::exists(s.pipe.path)) << c.name;
    }
}

TEST_F(PosixPipe, Impersonation)
{
    auto s = section("imp.sock");
    ASSERT_TRUE(pipes.serve(s, [this](StreamPtr p) { server.take(std::move(p)); }));
    s.kind = SectionKind::server;
    EXPECT_TRUE(pipes.prepare(s));
    s.impersonate_user = "bad";
    EXPECT_EQ(pipes.prepare(s).error().id, "err_impersonation");
    s.impersonate_user = std::to_string(geteuid()) + ":" + std::to_string(getegid());
    ASSERT_TRUE(pipes.prepare(s));
    EXPECT_EQ(open_result(s), "stream"); // the own account: nothing changes
    SavedApi keep;
    static std::atomic<int> calls;
    calls = 0;
    api().become = [](uid_t, gid_t) {
        ++calls;
        return true;
    };
    api().restore = [] { ++calls; };
    EXPECT_EQ(open_result(s), "stream");
    EXPECT_EQ(calls.load(), 2);
    api().become = [](uid_t, gid_t) { return false; };
    EXPECT_EQ(open_result(s), "null");
}

TEST(PosixCredentials, ThreadIdentity)
{
    // Changing to another account needs root; the own account is always possible.
    EXPECT_TRUE(thread_become(geteuid(), getegid()));
    thread_restore();
    if (geteuid() == 0) {
        std::thread([] {
            EXPECT_TRUE(thread_become(65534, 65534));
            EXPECT_EQ(geteuid(), 65534u);
            thread_restore();
            EXPECT_EQ(geteuid(), 0u);
        }).join();
#ifdef __linux__
        pid_t child = fork(); // without root rights; the saved user id allows the way back
        if (child == 0) {
            bool ok = setresuid(-1, 65534, -1) == 0 && !thread_become(0, 0) && geteuid() == 0;
            exit(ok ? 0 : 1);
        }
        int status = 0;
        waitpid(child, &status, 0);
        EXPECT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
#endif
    } else {
        EXPECT_FALSE(thread_become(0, 0));
    }
}

#ifdef __linux__
namespace {
long fail_at;
std::vector<long> calls;
long fake_syscall(long n, ...)
{
    calls.push_back(n);
    return n == fail_at ? ((errno = EPERM), -1L) : 0L;
}
} // namespace
#endif

// The calls without root rights: the system calls are replaced.
TEST(PosixCredentials, ThreadIdentityCalls)
{
    SavedApi keep;
#ifdef __linux__
    api().syscall = fake_syscall;
    fail_at = SYS_setresuid;
    calls.clear();
    EXPECT_FALSE(thread_become(geteuid() + 1, getegid()));
    EXPECT_EQ(calls.size(), 6u); // setgroups, setresgid, setresuid and the way back
    fail_at = -1;
    calls.clear();
    EXPECT_TRUE(thread_become(geteuid() + 1, getegid()));
    thread_restore();
    EXPECT_EQ(calls.size(), 6u);
#else
    static int calls;
    calls = 0;
    api().setugid = [](uid_t, gid_t) { return ++calls, 0; };
    EXPECT_TRUE(thread_become(geteuid() + 1, getegid()));
    thread_restore();
    EXPECT_EQ(calls, 2);
#endif
}

TEST_F(PosixPipe, OpenFinishingAfterDestruction)
{
    auto s = section("late.sock");
    ASSERT_TRUE(pipes.serve(s, [](StreamPtr) {}));
    auto other = std::make_unique<PosixPipes>(loop);
    SavedApi keep;
    api().connect = [](int fd, const sockaddr* a, socklen_t l) {
        usleep(200000);
        return ::connect(fd, a, l);
    };
    bool called = false;
    other->open(s, Millis(1000), [&](StreamPtr) { called = true; });
    other.reset();
    usleep(400000);
    spin(loop, Millis(50));
    EXPECT_FALSE(called);
}

TEST(PosixSystemTest, ConfigFileRights)
{
    auto dir = temp_dir();
    auto file = (dir / "a.conf").string();
    std::ofstream(file) << "[General]\n";
    chmod(file.c_str(), 0600);
    EXPECT_EQ(*read_config_file(file), "[General]\n");
    chmod(file.c_str(), 0400);
    EXPECT_TRUE(read_config_file(file));
    chmod(file.c_str(), 0644);
    EXPECT_EQ(read_config_file(file).error().id, "err_cfg_file_mode");
    EXPECT_EQ(read_config_file(dir.string()).error().id, "err_cfg_file_type");
    EXPECT_EQ(read_config_file(file + ".missing").error().id, "err_file_read");
    chmod(file.c_str(), 0600);
    {
        SavedApi keep;
        api().geteuid = [] { return uid_t{4242}; };
        api().fstat = [](int fd, struct stat* st) {
            int r = ::fstat(fd, st);
            st->st_uid = 4243;
            return r;
        };
        EXPECT_EQ(read_config_file(file).error().id, "err_cfg_file_owner");
    }
    {
        SavedApi keep;
        api().fstat = [](int fd, struct stat* st) {
            int r = ::fstat(fd, st);
            st->st_mode = S_IFREG | 0600;
            st->st_uid = geteuid();
            return r;
        };
        EXPECT_EQ(read_config_file(dir.string()).error().id, "err_file_read"); // reading a directory fails
    }
    PosixSystem sys;
    EXPECT_TRUE(sys.read_config(file));
    std::filesystem::remove_all(dir);
}

TEST(PosixSystemTest, SocketDirectory)
{
    auto base = temp_dir();
    auto dir = (base / "switchyard-pipe").string();
    ASSERT_TRUE(ensure_socket_dir(dir));
    struct stat st{};
    lstat(dir.c_str(), &st);
    EXPECT_EQ(st.st_mode & 0777, geteuid() == 0 ? 0755u : 0700u);
    EXPECT_TRUE(ensure_socket_dir(dir)); // exists and is safe
    chmod(dir.c_str(), 0777);
    EXPECT_EQ(ensure_socket_dir(dir).error().id, "err_socket_dir");
    chmod(dir.c_str(), 0700);
    {
        SavedApi keep;
        api().access = [](const char*, int) { return (errno = EACCES), -1; };
        EXPECT_EQ(ensure_socket_dir(dir).error().id, "err_socket_dir");
        api().geteuid = [] { return uid_t{4242}; };
        api().lstat = [](const char* p, struct stat* s) {
            int r = ::lstat(p, s);
            s->st_uid = 4243;
            return r;
        };
        EXPECT_EQ(ensure_socket_dir(dir).error().id, "err_socket_dir");
    }
    EXPECT_EQ(ensure_socket_dir((base / "missing" / "x").string()).error().id, "err_socket_dir");
    {
        SavedApi keep;
        api().lstat = [](const char*, struct stat*) { return (errno = EIO), -1; };
        EXPECT_EQ(ensure_socket_dir(dir).error().id, "err_socket_dir"); // exists, but cannot be checked
        api().chmod = [](const char*, mode_t) { return (errno = EPERM), -1; };
        EXPECT_EQ(ensure_socket_dir((base / "new").string()).error().id, "err_socket_dir");
    }
    std::filesystem::remove_all(base);
}

TEST(PosixSystemTest, Environment)
{
    SavedApi keep;
    static std::map<std::string, std::string> env;
    env.clear();
    api().getenv = [](const char* n) -> const char* {
        auto it = env.find(n);
        return it == env.end() ? nullptr : it->second.c_str();
    };
#ifdef __APPLE__
    EXPECT_EQ(german_language(), german_language()); // from the preferred languages, not the environment
#else
    EXPECT_FALSE(german_language());
    env["LANG"] = "de_DE.UTF-8";
    EXPECT_TRUE(german_language());
    env["LC_MESSAGES"] = "en_US.UTF-8";
    EXPECT_FALSE(german_language());
    env["LC_ALL"] = "";
    EXPECT_FALSE(german_language());
#endif

    EXPECT_FALSE(socket_dir_base(false));
#ifdef __APPLE__
    EXPECT_EQ(*socket_dir_base(true), "/tmp/switchyard-pipe");
    env["TMPDIR"] = "/var/folders/x/T/";
    EXPECT_EQ(*socket_dir_base(false), "/var/folders/x/T/switchyard-pipe");
#else
    EXPECT_EQ(*socket_dir_base(true), "/run/switchyard-pipe");
    env["XDG_RUNTIME_DIR"] = "/run/user/1000";
    EXPECT_EQ(*socket_dir_base(false), "/run/user/1000/switchyard-pipe");
#endif
    api().geteuid = [] { return uid_t{1000}; };
    PosixSystem sys;
    EXPECT_FALSE(sys.windows());
    auto e = sys.config_env();
    EXPECT_FALSE(e.windows);
    ASSERT_TRUE(e.socket_dir);
    EXPECT_FALSE(e.resolve("127.0.0.1").empty());
    EXPECT_FALSE(e.impersonation_allowed("0:0"));
    EXPECT_EQ(sys.service_config("a"), "/etc/switchyard-pipe/a.conf");
    EXPECT_EQ(sys.register_service("a", "b").error().id, "err_cli_windows_only");
    EXPECT_EQ(sys.unregister_service("a").error().id, "err_cli_windows_only");
    sys.out("");
    sys.err("");
    int saved = dup(STDOUT_FILENO), broken[2];
    ASSERT_EQ(pipe(broken), 0);
    close(broken[0]);
    dup2(broken[1], STDOUT_FILENO);
    auto old = signal(SIGPIPE, SIG_IGN);
    sys.out("lost");
    signal(SIGPIPE, old);
    dup2(saved, STDOUT_FILENO);
    close(saved);
    close(broken[1]);
    EXPECT_FALSE(sys.read_status("no-such-instance"));
    env.erase("XDG_RUNTIME_DIR");
    env.erase("TMPDIR");
    EXPECT_EQ(sys.read_status("x").error().id, "err_status_none");
}

namespace {

struct EnvDir {
    std::filesystem::path base = temp_dir();
    SavedApi keep;
    static inline std::string runtime;
    EnvDir()
    {
        runtime = base.string();
        api().getenv = [](const char* n) -> const char* {
            std::string name = n;
            if (name == "XDG_RUNTIME_DIR" || name == "TMPDIR")
                return runtime.c_str();
            return nullptr;
        };
        api().geteuid = [] { return ::geteuid() == 0 ? uid_t{1000} : ::geteuid(); }; // never root
    }
    ~EnvDir() { std::filesystem::remove_all(base); }
};

} // namespace

TEST(PosixSystemTest, ConsoleRunWithStatusAndSignal)
{
    EnvDir env;
    PosixSystem sys;
    std::string doc;
    int r = sys.run("ut", true, [&](InstanceHost& host) {
        EXPECT_GT(host.pid(), 0);
        EXPECT_EQ(&host.sink(), &host.sink());
        auto served = host.serve_status([](StreamPtr p) {
            p->write({reinterpret_cast<const std::uint8_t*>("{}"), 2});
            p->close();
        });
        EXPECT_TRUE(served && *served);
        EXPECT_FALSE(*host.serve_status([](StreamPtr) {})); // occupied (P-02)
        std::thread([&] {
            auto got = sys.read_status("ut");
            doc = got ? *got : "";
            kill(getpid(), SIGTERM);
        }).detach();
        host.on_stop([&] { host.loop().quit(); });
        host.ready();
        host.network().stop_listening();
        host.pipes().close_all();
        host.loop().run();
        host.close_status();
        return 5;
    });
    EXPECT_EQ(r, 5);
    EXPECT_EQ(doc, "{}");
}

TEST(PosixSystemTest, StopBeforeTheHandlerIsSet)
{
    EnvDir env;
    PosixSystem sys;
    int r = sys.run("ut2", false, [&](InstanceHost& host) {
        kill(getpid(), SIGINT);
        host.loop().add_timer(Millis(50), [&] { host.on_stop([&] { host.loop().quit(); }); });
        host.loop().run();
        EXPECT_FALSE(host.serve_status([](StreamPtr) {}) == std::nullopt);
        return 0;
    });
    EXPECT_EQ(r, 0);
}

TEST(PosixSystemTest, RunFailures)
{
    PosixSystem sys;
    {
        EnvDir env;
        chmod(env.base.c_str(), 0700);
        std::filesystem::create_directories(env.base / "switchyard-pipe");
        chmod((env.base / "switchyard-pipe").c_str(), 0777);
        EXPECT_EQ(sys.run("x", true, [](InstanceHost&) { return 0; }), 1);
    }
    {
        SavedApi keep;
        api().pipe = [](int*) { return (errno = EMFILE), -1; };
        EXPECT_EQ(sys.run("x", true, [](InstanceHost&) { return 0; }), 1);
    }
    {
        SavedApi keep;
        api().getenv = [](const char*) -> const char* { return nullptr; };
        api().geteuid = [] { return ::geteuid() == 0 ? uid_t{1000} : ::geteuid(); }; // never root
        EXPECT_EQ(sys.run("x", true, [](InstanceHost& host) { return host.serve_status([](StreamPtr) {}) ? 1 : 0; }),
                  0); // no socket directory: no status endpoint
    }
}

#ifndef __APPLE__
TEST(PosixSystemTest, JournalAndReadiness)
{
    auto dir = temp_dir();
    auto path = (dir / "notify").string();
    int s = socket(AF_UNIX, SOCK_DGRAM, 0);
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    std::memcpy(a.sun_path, path.data(), path.size());
    ASSERT_EQ(bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a), 0);
    SavedApi keep;
    static std::string notify;
    notify = path;
    api().getenv = [](const char* n) -> const char* {
        return std::string(n) == "NOTIFY_SOCKET" ? notify.c_str() : nullptr;
    };
    notify_ready();
    char buffer[64] = {};
    EXPECT_EQ(recv(s, buffer, sizeof buffer, MSG_DONTWAIT), 7);
    EXPECT_STREQ(buffer, "READY=1");
    notify = "@swp-ut-abstract-" + std::to_string(getpid());
    notify_ready(); // abstract name without a listener
    notify = std::string(200, 'p');
    notify_ready();
    api().socket = [](int, int, int) { return (errno = EMFILE), -1; };
    notify = path;
    notify_ready();
    api().getenv = [](const char*) -> const char* { return nullptr; };
    notify_ready();
    close(s);

    api().socket = keep.saved.socket;
    auto sink = make_service_sink("ut");
    LogEvent e{"connection_lost", Level::error, {}, make_error("msg_connection_lost", {"x"})};
    e.add("peer_key", "abc");
    for (auto level : {Level::error, Level::warn, Level::info, Level::debug}) {
        e.level = level;
        sink->write(e, level == Level::debug ? "" : "text");
    }
    api().socket = [](int, int, int) { return (errno = EMFILE), -1; };
    sink->write(e, "no journal: syslog");
    api().socket = keep.saved.socket;
    std::filesystem::remove_all(dir);
}
#endif
#ifdef __APPLE__
TEST(PosixSystemTest, UnifiedLog)
{
    auto sink = make_service_sink("ut");
    LogEvent e{"connection_lost", Level::error, {}, make_error("msg_connection_lost", {"x"})};
    for (auto level : {Level::error, Level::warn, Level::info, Level::debug}) {
        e.level = level;
        sink->write(e, level == Level::debug ? "" : "text");
    }
}
#endif

TEST(PosixSystemTest, RunMainWithRealSystem)
{
    PosixSystem sys;
    EXPECT_EQ(run_main({"--version"}, sys), 0);
}
#endif
