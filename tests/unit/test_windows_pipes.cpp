// SPDX-License-Identifier: AGPL-3.0-or-later
#ifdef _WIN32
#include "platform/windows/pipes.hpp"
#include "platform/windows/stream.hpp"
#include "win_harness.hpp"

#include <afunix.h>

#include <atomic>
#include <filesystem>
#include <fstream>

using namespace swp;
using namespace swp::win;
using namespace swp::win::test;

namespace {

std::string unique(const std::string& what)
{
    static int n = 0;
    return "swp-ut-" + std::to_string(GetCurrentProcessId()) + "-" + what + "-" + std::to_string(++n);
}

bool exists(const std::string& path)
{
    return GetFileAttributesW(wide(path).c_str()) != INVALID_FILE_ATTRIBUTES;
}

Section named(const std::string& name, PipeMode mode = PipeMode::stream)
{
    Section s;
    s.kind = SectionKind::client;
    s.pipe = {true, "\\\\.\\pipe\\" + name};
    s.pipe_name = name;
    s.mode = mode;
    return s;
}

class WinPipe : public ::testing::Test {
protected:
    IocpLoop loop;
    WinPipes pipes{loop};
    Peer server, client;
    std::filesystem::path dir = std::filesystem::temp_directory_path() / unique("dir");

    void SetUp() override { std::filesystem::create_directories(dir); }
    void TearDown() override
    {
        pipes.close_all();
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
    void pair(const Section& s)
    {
        ASSERT_TRUE(pipes.serve(s, [this](StreamPtr p) { server.take(std::move(p)); }));
        pipes.open(s, Millis(2000), [this](StreamPtr p) { client.take(std::move(p)); });
        until(loop, [this] { return server.stream && client.stream; });
        ASSERT_TRUE(server.stream && client.stream);
    }
    Section unix_socket(const std::string& file = "a.sock")
    {
        Section s;
        s.kind = SectionKind::client;
        s.pipe = {false, (dir / file).string()};
        s.pipe_name = s.pipe.path;
        return s;
    }
    std::string open_result(const Section& s, Millis timeout = Millis(500))
    {
        bool done = false;
        bool got = false;
        pipes.open(s, timeout, [&](StreamPtr p) {
            done = true;
            got = p != nullptr;
        });
        until(loop, [&] { return done; });
        return got ? "stream" : done ? "null" : "none";
    }
};

} // namespace

TEST(WinSddl, Variants)
{
    auto plain = pipe_sddl(0600, "", "", true);
    ASSERT_TRUE(plain);
    EXPECT_TRUE(plain->starts_with(L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;0x4;;;S-1-"));
    EXPECT_EQ(plain->find(L"WD"), std::wstring::npos);
    auto all = pipe_sddl(0764, "S-1-5-18", "S-1-5-32-545", false);
    ASSERT_TRUE(all);
    EXPECT_TRUE(all->starts_with(L"O:S-1-5-18G:S-1-5-32-545D:P(A;;0x10000;;;S-1-")) << utf8(*all);
    EXPECT_NE(all->find(L"(A;;0x12019F;;;S-1-5-18)(A;;0x12019F;;;S-1-5-32-545)(A;;0x120089;;;WD)"), std::wstring::npos)
        << utf8(*all);
    EXPECT_EQ(pipe_sddl(0600, "no such user 1", "", true).error(), make_error("err_pipe_owner", {"no such user 1"}));
    EXPECT_EQ(pipe_sddl(0600, "", "no such group 1", true).error().id, "err_pipe_owner");
}

TEST_F(WinPipe, NamedStream)
{
    auto s = named(unique("stream"));
    pair(s);
    client.send("ping");
    until(loop, [this] { return server.data == "ping"; });
    server.send("pong");
    server.stream->close();
    until(loop, [this] { return client.ended; });
    EXPECT_EQ(client.data, "pong");
    EXPECT_FALSE(client.error);
    EXPECT_EQ(pipes.serve(s, [](StreamPtr) {}).error().id, "err_pipe_busy");
    // a second application gets its own instance (PIPE-8)
    Peer second;
    pipes.open(s, Millis(1000), [&](StreamPtr p) { second.take(std::move(p)); });
    until(loop, [&] { return second.stream != nullptr; });
    EXPECT_TRUE(second.stream);
    second.stream->abort();
}

TEST_F(WinPipe, NamedMessages)
{
    auto s = named(unique("msg"), PipeMode::datagram);
    pair(s);
    client.send("one");
    client.send("");
    client.send(std::string(100000, 'x')); // larger than the read buffer
    until(loop, [this] { return server.messages.size() == 3; });
    ASSERT_EQ(server.messages.size(), 3u);
    EXPECT_EQ(server.messages[0], "one");
    EXPECT_EQ(server.messages[1], "");
    EXPECT_EQ(server.messages[2].size(), 100000u);
    client.stream.reset(); // aborts
    until(loop, [this] { return server.ended; });
    EXPECT_FALSE(server.error); // a closed pipe is a normal end
}

TEST_F(WinPipe, OpenFailures)
{
    auto s = named(unique("none"));
    EXPECT_EQ(open_result(s), "null");
    auto busy = named(unique("busy"));
    ASSERT_TRUE(pipes.serve(busy, [](StreamPtr) {}));
    {
        SavedApi keep;
        static std::atomic<int> calls;
        calls = 0;
        api().CreateFileW = [](LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE) -> HANDLE {
            ++calls;
            SetLastError(ERROR_PIPE_BUSY);
            return INVALID_HANDLE_VALUE;
        };
        api().WaitNamedPipeW = [](LPCWSTR, DWORD) -> BOOL {
            Sleep(60);
            return TRUE;
        };
        EXPECT_EQ(open_result(busy, Millis(100)), "null");
        EXPECT_GE(calls.load(), 2);
    }
    {
        SavedApi keep;
        api().SetNamedPipeHandleState = [](HANDLE, LPDWORD, LPDWORD, LPDWORD) -> BOOL { return FALSE; };
        auto m = named(unique("mode"), PipeMode::datagram);
        ASSERT_TRUE(pipes.serve(m, [](StreamPtr) {}));
        EXPECT_EQ(open_result(m), "null");
    }
    {
        SavedApi keep;
        api().CreateIoCompletionPort = [](HANDLE, HANDLE, ULONG_PTR, DWORD) -> HANDLE { return nullptr; };
        EXPECT_EQ(open_result(busy), "null");
    }
}

TEST_F(WinPipe, ServerErrors)
{
    {
        SavedApi keep;
        api().CreateNamedPipeW = [](LPCWSTR, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD,
                                    LPSECURITY_ATTRIBUTES) -> HANDLE {
            SetLastError(ERROR_INVALID_PARAMETER);
            return INVALID_HANDLE_VALUE;
        };
        EXPECT_EQ(pipes.serve(named(unique("bad")), [](StreamPtr) {}).error().id, "err_pipe_create");
    }
    {
        SavedApi keep;
        api().CreateIoCompletionPort = [](HANDLE, HANDLE, ULONG_PTR, DWORD) -> HANDLE { return nullptr; };
        EXPECT_EQ(pipes.serve(named(unique("assoc")), [](StreamPtr) {}).error().id, "err_pipe_create");
    }
    EXPECT_EQ(serve_named_pipe(loop, "\\\\.\\pipe\\" + unique("sddl"), L"nonsense", false, [](StreamPtr) {}).error().id,
              "err_pipe_create");
    auto owner = named(unique("owner"));
    owner.pipe_owner = "no such user 2";
    EXPECT_EQ(pipes.serve(owner, [](StreamPtr) {}).error().id, "err_pipe_owner");
}

TEST_F(WinPipe, ServerRecoversFromFailedInstances)
{
    auto s = named(unique("retry"));
    SavedApi keep;
    static std::atomic<int> creates;
    creates = 0;
    static decltype(api().CreateNamedPipeW) real;
    real = keep.saved.CreateNamedPipeW;
    api().CreateNamedPipeW = [](LPCWSTR n, DWORD a, DWORD b, DWORD c, DWORD d, DWORD e, DWORD f,
                                LPSECURITY_ATTRIBUTES g) -> HANDLE {
        if (++creates == 2) { // the instance after the first client
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            return INVALID_HANDLE_VALUE;
        }
        return real(n, a, b, c, d, e, f, g);
    };
    static std::atomic<int> connects;
    connects = 0;
    static decltype(api().ConnectNamedPipe) real_connect;
    real_connect = keep.saved.ConnectNamedPipe;
    api().ConnectNamedPipe = [](HANDLE h, LPOVERLAPPED o) -> BOOL {
        if (++connects == 2) {
            SetLastError(ERROR_NO_DATA);
            return FALSE;
        }
        return real_connect(h, o);
    };
    pair(s);
    until(loop, [] { return creates >= 4; });
    Peer second;
    pipes.open(s, Millis(1000), [&](StreamPtr p) { second.take(std::move(p)); });
    until(loop, [&] { return second.stream != nullptr; });
    EXPECT_TRUE(second.stream);
}

TEST_F(WinPipe, UnixSockets)
{
    auto s = unix_socket();
    pair(s);
    EXPECT_TRUE(exists(s.pipe.path));
    client.send("over af_unix");
    until(loop, [this] { return server.data == "over af_unix"; });
    EXPECT_EQ(pipes.serve(s, [](StreamPtr) {}).error().id, "err_pipe_busy");
    pipes.close_all(); // PIPE-7
    EXPECT_FALSE(exists(s.pipe.path));
    EXPECT_EQ(open_result(s), "null");

    // a stale socket file is replaced (PIPE-2)
    SOCKET raw = socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    std::memcpy(a.sun_path, s.pipe.path.data(), s.pipe.path.size());
    ASSERT_EQ(bind(raw, reinterpret_cast<sockaddr*>(&a), sizeof a), 0);
    closesocket(raw);
    ASSERT_TRUE(exists(s.pipe.path));
    EXPECT_TRUE(pipes.serve(s, [](StreamPtr) {}));
}

TEST_F(WinPipe, UnixSocketErrors)
{
    auto file = unix_socket("plain.txt");
    std::ofstream(file.pipe.path) << "x";
    EXPECT_EQ(pipes.serve(file, [](StreamPtr) {}).error().id, "err_pipe_create");
    auto longer = unix_socket(std::string(120, 'l'));
    EXPECT_EQ(pipes.serve(longer, [](StreamPtr) {}).error().id, "err_pipe_create");
    EXPECT_EQ(open_result(longer), "null");
    {
        SavedApi keep;
        api().bind = [](SOCKET, const sockaddr*, int) -> int {
            WSASetLastError(WSAEACCES);
            return SOCKET_ERROR;
        };
        EXPECT_EQ(pipes.serve(unix_socket("b.sock"), [](StreamPtr) {}).error().id, "err_pipe_create");
    }
    {
        SavedApi keep;
        api().SetNamedSecurityInfoW = [](LPWSTR, SE_OBJECT_TYPE, SECURITY_INFORMATION, PSID, PSID, PACL,
                                         PACL) -> DWORD { return ERROR_ACCESS_DENIED; };
        EXPECT_EQ(pipes.serve(unix_socket("c.sock"), [](StreamPtr) {}).error().id, "err_pipe_create");
    }
    {
        SavedApi keep;
        api().CreateIoCompletionPort = [](HANDLE, HANDLE, ULONG_PTR, DWORD) -> HANDLE { return nullptr; };
        EXPECT_EQ(pipes.serve(unix_socket("d.sock"), [](StreamPtr) {}).error().id, "err_pipe_create");
    }
    auto owned = unix_socket("e.sock");
    owned.pipe_owner = "S-1-5-18";
    owned.pipe_group = "S-1-5-32-545";
    auto r = pipes.serve(owned, [](StreamPtr) {}); // needs administrator rights for another owner (P-01)
    EXPECT_TRUE(r || r.error().id == "err_pipe_create");
}

namespace {

NTSTATUS NTAPI fake_connect(PHANDLE h)
{
    *h = reinterpret_cast<HANDLE>(1);
    return 0;
}

NTSTATUS NTAPI fake_package(HANDLE, PLSA_STRING, PULONG id)
{
    *id = 1;
    return 0;
}

NTSTATUS NTAPI fake_logon(HANDLE, PLSA_STRING, SECURITY_LOGON_TYPE, ULONG, PVOID, ULONG, PTOKEN_GROUPS, PTOKEN_SOURCE,
                          PVOID* profile, PULONG, PLUID, PHANDLE token, PQUOTA_LIMITS, PNTSTATUS)
{
    HANDLE own = nullptr;
    OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY, &own);
    DuplicateTokenEx(own, TOKEN_ALL_ACCESS, nullptr, SecurityImpersonation, TokenImpersonation, token);
    CloseHandle(own);
    *profile = nullptr;
    return 0;
}

} // namespace

TEST_F(WinPipe, Impersonation)
{
    Section sec = named(unique("imp"));
    ASSERT_TRUE(pipes.serve(sec, [this](StreamPtr p) { server.take(std::move(p)); }));
    sec.kind = SectionKind::server;
    EXPECT_TRUE(pipes.prepare(sec));
    sec.impersonate_user = utf8(sid_text(process_sid().get())); // the own account needs no token (IMP-2)
    EXPECT_TRUE(pipes.prepare(sec));
    EXPECT_TRUE(may_impersonate(sec.impersonate_user));
    EXPECT_FALSE(may_impersonate("no such user 3"));
    EXPECT_FALSE(may_impersonate("S-1-5-32-545"));
    sec.impersonate_user = "no such user 4";
    EXPECT_EQ(pipes.prepare(sec).error().id, "err_impersonation");

    sec.impersonate_user = "S-1-5-32-545"; // Users: another account
    SavedApi keep;
    api().LsaConnectUntrusted = [](PHANDLE) -> NTSTATUS { return static_cast<NTSTATUS>(0xC0000022L); };
    EXPECT_EQ(pipes.prepare(sec).error().id, "err_impersonation");
    api().LsaConnectUntrusted = fake_connect;
    api().LsaLookupAuthenticationPackage = fake_package;
    api().LsaLogonUser = [](HANDLE, PLSA_STRING, SECURITY_LOGON_TYPE, ULONG, PVOID, ULONG, PTOKEN_GROUPS, PTOKEN_SOURCE,
                            PVOID*, PULONG, PLUID, PHANDLE, PQUOTA_LIMITS,
                            PNTSTATUS) -> NTSTATUS { return static_cast<NTSTATUS>(0xC000006DL); };
    EXPECT_EQ(pipes.prepare(sec).error().id, "err_impersonation");
    api().LookupAccountSidW = [](LPCWSTR, PSID, LPWSTR, LPDWORD, LPWSTR, LPDWORD, PSID_NAME_USE) -> BOOL {
        SetLastError(ERROR_NONE_MAPPED);
        return FALSE;
    };
    EXPECT_EQ(pipes.prepare(sec).error().id, "err_impersonation");
    api().LookupAccountSidW = keep.saved.LookupAccountSidW;
    api().LsaLogonUser = fake_logon;
    ASSERT_TRUE(pipes.prepare(sec)); // IMP-4
    Peer opened;
    pipes.open(sec, Millis(1000), [&](StreamPtr p) { opened.take(std::move(p)); });
    until(loop, [&] { return opened.stream != nullptr; });
    EXPECT_TRUE(opened.stream);
    api().ImpersonateLoggedOnUser = [](HANDLE) -> BOOL { return FALSE; };
    EXPECT_EQ(open_result(sec), "null");
}

TEST_F(WinPipe, StatusDocument)
{
    auto path = "\\\\.\\pipe\\" + unique("status");
    EXPECT_FALSE(read_status_pipe(path));
    auto status = serve_named_pipe(loop, path, L"D:P(A;;FA;;;WD)", false, [](StreamPtr p) {
        std::string doc = "{\"a\":1}";
        p->write({reinterpret_cast<const std::uint8_t*>(doc.data()), doc.size()});
        p->close();
    });
    ASSERT_TRUE(status);
    std::optional<Expected<std::string>> got;
    std::thread reader([&] { got = read_status_pipe(path); });
    until(loop, [&] { return got.has_value(); });
    reader.join();
    ASSERT_TRUE(got && *got);
    EXPECT_EQ(**got, "{\"a\":1}");
    stop_pipe_server(**status);
    SavedApi keep;
    api().CreateFileW = [](LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE) -> HANDLE {
        SetLastError(ERROR_PIPE_BUSY);
        return INVALID_HANDLE_VALUE;
    };
    api().WaitNamedPipeW = [](LPCWSTR, DWORD) -> BOOL { return TRUE; };
    EXPECT_FALSE(read_status_pipe(path));
}

TEST_F(WinPipe, OpenFinishingAfterDestruction)
{
    auto s = named(unique("late"));
    ASSERT_TRUE(pipes.serve(s, [](StreamPtr) {}));
    auto other = std::make_unique<WinPipes>(loop);
    SavedApi keep;
    static decltype(api().CreateFileW) real;
    real = keep.saved.CreateFileW;
    api().CreateFileW = [](LPCWSTR a, DWORD b, DWORD c, LPSECURITY_ATTRIBUTES d, DWORD e, DWORD f, HANDLE g) -> HANDLE {
        Sleep(200);
        return real(a, b, c, d, e, f, g);
    };
    bool called = false;
    other->open(s, Millis(1000), [&](StreamPtr) { called = true; });
    other.reset();
    Sleep(400);
    spin(loop, Millis(50));
    EXPECT_FALSE(called);
}

TEST_F(WinPipe, StreamErrors)
{
    auto s = named(unique("errors"));
    pair(s);
    {
        SavedApi keep;
        api().WriteFile = [](HANDLE, LPCVOID, DWORD, LPDWORD, LPOVERLAPPED) -> BOOL {
            SetLastError(ERROR_NO_DATA);
            return FALSE;
        };
        client.send("x");
        until(loop, [this] { return client.ended; });
        EXPECT_TRUE(client.error);
        server.send("y");
        server.stream->close(); // the write fails while closing
    }
    Peer a, b;
    auto t = named(unique("errors2"));
    ASSERT_TRUE(pipes.serve(t, [&](StreamPtr p) { a.take(std::move(p)); }));
    {
        SavedApi keep;
        api().ReadFile = [](HANDLE, LPVOID, DWORD, LPDWORD, LPOVERLAPPED) -> BOOL {
            SetLastError(ERROR_INVALID_FUNCTION);
            return FALSE;
        };
        pipes.open(t, Millis(1000), [&](StreamPtr p) { b.take(std::move(p)); });
        until(loop, [&] { return a.ended && b.ended; });
    }
    EXPECT_TRUE(a.error);
    EXPECT_TRUE(b.error);
}

TEST_F(WinPipe, PausedDataWaits)
{
    auto s = named(unique("pause"));
    pair(s);
    server.stream->pause(true);
    client.send("held");
    spin(loop, Millis(50));
    EXPECT_EQ(server.data, "");
    server.stream->pause(false);
    server.stream->pause(true); // the posted delivery sees the pause
    spin(loop, Millis(20));
    EXPECT_EQ(server.data, "");
    server.stream->pause(false);
    until(loop, [this] { return server.data == "held"; });
    EXPECT_EQ(server.data, "held");
}
#endif
#ifdef _WIN32
TEST_F(WinPipe, StopWithWaitingInstanceAndUnixAssociateFailure)
{
    ASSERT_TRUE(pipes.serve(named(unique("stop")), [](StreamPtr) {}));
    pipes.close_all();
    spin(loop, Millis(30)); // the aborted ConnectNamedPipe arrives
    auto s = unix_socket("f.sock");
    ASSERT_TRUE(pipes.serve(s, [](StreamPtr) {}));
    SavedApi keep;
    static decltype(api().CreateIoCompletionPort) real;
    real = keep.saved.CreateIoCompletionPort;
    static DWORD loop_thread;
    loop_thread = GetCurrentThreadId();
    api().CreateIoCompletionPort = [](HANDLE h, HANDLE p, ULONG_PTR k, DWORD n) -> HANDLE {
        return GetCurrentThreadId() == loop_thread && k == 2 ? nullptr : real(h, p, k, n);
    };
    EXPECT_EQ(open_result(s), "null");
}

TEST(WinImpersonation, TcbPrivilegeAllowsOtherAccounts)
{
    SavedApi keep;
    api().GetTokenInformation = [](HANDLE, TOKEN_INFORMATION_CLASS, LPVOID info, DWORD size, PDWORD needed) -> BOOL {
        *needed = sizeof(TOKEN_PRIVILEGES);
        if (size < sizeof(TOKEN_PRIVILEGES))
            return FALSE;
        auto* p = static_cast<TOKEN_PRIVILEGES*>(info);
        p->PrivilegeCount = 1;
        LookupPrivilegeValueW(nullptr, SE_TCB_NAME, &p->Privileges[0].Luid);
        return TRUE;
    };
    EXPECT_TRUE(may_impersonate("S-1-5-32-545"));
    EXPECT_TRUE(lookup_sid("SYSTEM"));
}
#endif
