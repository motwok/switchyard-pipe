// SPDX-License-Identifier: AGPL-3.0-or-later
#ifdef _WIN32
#include "platform/windows/pipes.hpp"
#include "platform/windows/system.hpp"
#include "win_harness.hpp"

#include <filesystem>
#include <fstream>
#include <thread>

using namespace swp;
using namespace swp::win;
using namespace swp::win::test;

namespace {

PSECURITY_DESCRIPTOR fake_sd(const wchar_t* sddl)
{
    PSECURITY_DESCRIPTOR sd = nullptr;
    ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sd, nullptr);
    return sd;
}

const wchar_t* next_sddl = nullptr;

DWORD WINAPI fake_security(LPCWSTR, SE_OBJECT_TYPE, SECURITY_INFORMATION, PSID* owner, PSID*, PACL* dacl, PACL*,
                           PSECURITY_DESCRIPTOR* sd)
{
    *sd = fake_sd(next_sddl);
    BOOL present = FALSE, defaulted = FALSE;
    GetSecurityDescriptorOwner(*sd, owner, &defaulted);
    GetSecurityDescriptorDacl(*sd, &present, dacl, &defaulted);
    if (!present)
        *dacl = nullptr;
    return 0;
}

std::string temp_file(const std::string& name, const std::string& text)
{
    auto p = std::filesystem::temp_directory_path() / ("swp-ut-" + std::to_string(GetCurrentProcessId()) + name);
    std::ofstream(p, std::ios::binary) << text;
    return p.string();
}

// Records what the service control manager would get.
struct Scm {
    static inline std::vector<DWORD> states;
    static inline LPHANDLER_FUNCTION_EX handler = nullptr;
    static inline int fail = 0; // which call fails
    static inline int queries = 0;
    static inline std::vector<std::wstring> events;
    static inline PHANDLER_ROUTINE ctrl = nullptr;
};

SC_HANDLE sc_handle(int i)
{
    return reinterpret_cast<SC_HANDLE>(static_cast<std::intptr_t>(i));
}

void fake_scm()
{
    Scm::fail = 0;
    Scm::queries = 0;
    api().OpenSCManagerW = [](LPCWSTR, LPCWSTR, DWORD) -> SC_HANDLE {
        SetLastError(ERROR_ACCESS_DENIED);
        return Scm::fail == 1 ? nullptr : sc_handle(1);
    };
    api().CreateServiceW = [](SC_HANDLE, LPCWSTR, LPCWSTR, DWORD, DWORD, DWORD, DWORD, LPCWSTR, LPCWSTR, LPDWORD,
                              LPCWSTR, LPCWSTR, LPCWSTR) -> SC_HANDLE {
        SetLastError(Scm::fail == 2 ? ERROR_SERVICE_EXISTS : ERROR_INVALID_NAME);
        return Scm::fail == 2 || Scm::fail == 3 ? nullptr : sc_handle(2);
    };
    api().OpenServiceW = [](SC_HANDLE, LPCWSTR, DWORD) -> SC_HANDLE {
        SetLastError(Scm::fail == 2 ? ERROR_SERVICE_DOES_NOT_EXIST : ERROR_ACCESS_DENIED);
        return Scm::fail == 2 || Scm::fail == 3 ? nullptr : sc_handle(2);
    };
    api().ChangeServiceConfig2W = [](SC_HANDLE, DWORD, LPVOID) -> BOOL { return TRUE; };
    api().StartServiceW = [](SC_HANDLE, DWORD, LPCWSTR*) -> BOOL {
        SetLastError(ERROR_SERVICE_DISABLED);
        return Scm::fail != 4;
    };
    api().ControlService = [](SC_HANDLE, DWORD, LPSERVICE_STATUS) -> BOOL { return TRUE; };
    api().QueryServiceStatus = [](SC_HANDLE, LPSERVICE_STATUS s) -> BOOL {
        s->dwCurrentState = Scm::fail == 4 || ++Scm::queries < 3 ? SERVICE_STOP_PENDING : SERVICE_STOPPED;
        return TRUE;
    };
    api().Sleep = [](DWORD) {};
    api().DeleteService = [](SC_HANDLE) -> BOOL {
        SetLastError(ERROR_SERVICE_MARKED_FOR_DELETE);
        return Scm::fail != 5;
    };
    api().CloseServiceHandle = [](SC_HANDLE) -> BOOL { return TRUE; };
}

void fake_service()
{
    Scm::states.clear();
    Scm::events.clear();
    api().StartServiceCtrlDispatcherW = [](const SERVICE_TABLE_ENTRYW* table) -> BOOL {
        table[0].lpServiceProc(0, nullptr);
        return TRUE;
    };
    api().RegisterServiceCtrlHandlerExW = [](LPCWSTR, LPHANDLER_FUNCTION_EX h, LPVOID) -> SERVICE_STATUS_HANDLE {
        Scm::handler = h;
        return Scm::fail == 6 ? nullptr : reinterpret_cast<SERVICE_STATUS_HANDLE>(1);
    };
    api().SetServiceStatus = [](SERVICE_STATUS_HANDLE, LPSERVICE_STATUS s) -> BOOL {
        Scm::states.push_back(s->dwCurrentState);
        return TRUE;
    };
    api().RegisterEventSourceW = [](LPCWSTR, LPCWSTR) -> HANDLE { return reinterpret_cast<HANDLE>(7); };
    api().DeregisterEventSource = [](HANDLE) -> BOOL { return TRUE; };
    api().ReportEventW = [](HANDLE, WORD, WORD, DWORD, PSID, WORD, DWORD, LPCWSTR* s, LPVOID) -> BOOL {
        Scm::events.emplace_back(s[0]);
        return TRUE;
    };
}

} // namespace

TEST(WinSystem, FileRights)
{
    auto good = temp_file("good.conf", "[General]\n");
    EXPECT_TRUE(check_file_rights(good));
    EXPECT_EQ(check_file_rights(good + ".missing").error().id, "err_file_read");
    WinSystem sys;
    EXPECT_EQ(*sys.read_config(good), "[General]\n");
    EXPECT_EQ(sys.read_config(good + ".missing").error().id, "err_file_read");
    auto dir = std::filesystem::temp_directory_path() / ("swp-ut-dir-" + std::to_string(GetCurrentProcessId()));
    std::filesystem::create_directories(dir);
    EXPECT_EQ(sys.read_config(dir.string()).error().id, "err_file_read"); // not readable as a file
    std::filesystem::remove(dir);

    SavedApi keep;
    api().GetNamedSecurityInfoW = fake_security;
    next_sddl = L"O:BUD:(A;;FA;;;SY)";
    EXPECT_EQ(check_file_rights(good).error().id, "err_cfg_file_owner");
    next_sddl = L"O:SY";
    EXPECT_EQ(check_file_rights(good).error().id, "err_cfg_file_acl");
    next_sddl = L"O:BAD:(A;;FA;;;SY)(A;;FR;;;WD)";
    EXPECT_EQ(check_file_rights(good).error().id, "err_cfg_file_acl");
    EXPECT_EQ(sys.read_config(good).error().id, "err_cfg_file_acl");
    next_sddl = L"O:SYD:(D;;FA;;;WD)(A;;FA;;;BA)(A;;FA;;;SY)";
    EXPECT_TRUE(check_file_rights(good));
    std::filesystem::remove(good);
}

TEST(WinSystem, Basics)
{
    WinSystem sys;
    EXPECT_TRUE(sys.windows());
    EXPECT_EQ(sys.translator().german(), german_ui(false));
    german_ui(true);
    auto env = sys.config_env();
    EXPECT_TRUE(env.windows);
    EXPECT_EQ(env.unix_sockets, has_unix_sockets());
    EXPECT_FALSE(env.resolve("127.0.0.1").empty());
    EXPECT_FALSE(env.impersonation_allowed("no such user 5"));
    EXPECT_TRUE(sys.service_config("site1").ends_with("\\switchyard-pipe\\Config\\site1.conf"));
    EXPECT_EQ(status_pipe("a"), "\\\\.\\pipe\\switchyard-pipe-a-status");
    EXPECT_FALSE(sys.read_status("no-such-instance-" + std::to_string(GetCurrentProcessId())));

    SavedApi keep;
    static std::wstring written;
    api().GetConsoleMode = [](HANDLE, LPDWORD) -> BOOL { return TRUE; };
    api().WriteConsoleW = [](HANDLE, const VOID* p, DWORD n, LPDWORD, LPVOID) -> BOOL {
        written.append(static_cast<const wchar_t*>(p), n);
        return TRUE;
    };
    sys.out("o");
    sys.err("e");
    EXPECT_EQ(written, L"oe");
    api().GetConsoleMode = [](HANDLE, LPDWORD) -> BOOL { return FALSE; };
    sys.out("");
    sys.err("");
}

TEST(WinSystem, RegisterAndUnregister)
{
    WinSystem sys;
    SavedApi keep;
    fake_scm();
    EXPECT_TRUE(sys.register_service("site1", "C:\\x\\site1.conf"));
    for (int f : {1, 2, 3, 4}) {
        Scm::fail = f;
        EXPECT_FALSE(sys.register_service("site1", "C:\\x\\site1.conf")) << f;
    }
    Scm::fail = 2;
    EXPECT_EQ(sys.register_service("site1", "c").error().id, "err_service_exists");
    Scm::fail = 0;
    EXPECT_TRUE(sys.unregister_service("site1"));
    EXPECT_EQ(Scm::queries, 3);
    Scm::fail = 2;
    EXPECT_EQ(sys.unregister_service("site1").error().id, "err_service_missing");
    for (int f : {1, 3, 5}) {
        Scm::fail = f;
        EXPECT_EQ(sys.unregister_service("site1").error().id, "err_system") << f;
    }
    Scm::fail = 4;
    EXPECT_EQ(sys.unregister_service("site1").error().id, "err_service_timeout");
}

TEST(WinSystem, ConsoleRun)
{
    WinSystem sys;
    SavedApi keep;
    api().SetConsoleCtrlHandler = [](PHANDLER_ROUTINE r, BOOL add) -> BOOL {
        Scm::ctrl = add ? r : nullptr;
        return TRUE;
    };
    std::string doc;
    int r = sys.run("ut-" + std::to_string(GetCurrentProcessId()), true, [&](InstanceHost& host) {
        EXPECT_GT(host.pid(), 0);
        EXPECT_GT(host.loop().wall_time(), 0);
        auto served = host.serve_status([](StreamPtr p) {
            p->write({reinterpret_cast<const std::uint8_t*>("{}"), 2});
            p->close();
        });
        EXPECT_TRUE(served && *served);
        EXPECT_FALSE(*host.serve_status([](StreamPtr) {})); // occupied (P-02)
        std::thread([&] {
            auto got = sys.read_status("ut-" + std::to_string(GetCurrentProcessId()));
            doc = got ? *got : "";
            Scm::ctrl(CTRL_C_EVENT);
        }).detach();
        host.on_stop([&] { host.loop().quit(); });
        host.ready();
        host.network().stop_listening();
        host.pipes().close_all();
        LogEvent e{"stopped", Level::info, {}, {}};
        host.sink().write(e, "");
        host.loop().run();
        host.close_status();
        return 5;
    });
    EXPECT_EQ(r, 5);
    EXPECT_EQ(doc, "{}");
    EXPECT_EQ(Scm::ctrl, nullptr);
}

TEST(WinSystem, StopBeforeTheHandlerIsSet)
{
    WinSystem sys;
    SavedApi keep;
    api().SetConsoleCtrlHandler = [](PHANDLER_ROUTINE r, BOOL add) -> BOOL {
        Scm::ctrl = add ? r : nullptr;
        return TRUE;
    };
    int r = sys.run("ut2", true, [&](InstanceHost& host) {
        Scm::ctrl(CTRL_BREAK_EVENT);
        host.loop().add_timer(Millis(20), [&] {
            host.on_stop([&] { host.loop().quit(); }); // the request is already there
        });
        host.loop().run();
        return 0;
    });
    EXPECT_EQ(r, 0);
}

TEST(WinSystem, ServiceRun)
{
    WinSystem sys;
    SavedApi keep;
    fake_service();
    int r = sys.run("svc", false, [&](InstanceHost& host) {
        host.on_stop([&] { host.loop().quit(); });
        LogEvent warn{"control_retry", Level::warn, {}, {}};
        host.sink().write(warn, "text");
        host.sink().write(LogEvent{"connection_lost", Level::error, {}, {}}, "");
        host.sink().write(LogEvent{"started", Level::info, {}, {}}, "");
        host.ready();
        EXPECT_EQ(Scm::handler(SERVICE_CONTROL_INTERROGATE, 0, nullptr, nullptr), static_cast<DWORD>(NO_ERROR));
        EXPECT_EQ(Scm::handler(SERVICE_CONTROL_PAUSE, 0, nullptr, nullptr),
                  static_cast<DWORD>(ERROR_CALL_NOT_IMPLEMENTED));
        Scm::handler(SERVICE_CONTROL_STOP, 0, nullptr, nullptr);
        host.loop().run();
        return 3;
    });
    EXPECT_EQ(r, 3);
    EXPECT_EQ(Scm::states,
              (std::vector<DWORD>{SERVICE_START_PENDING, SERVICE_RUNNING, SERVICE_STOP_PENDING, SERVICE_STOPPED}));
    ASSERT_EQ(Scm::events.size(), 3u);
    EXPECT_EQ(Scm::events[0], L"control_retry text");

    Scm::fail = 6;
    EXPECT_EQ(sys.run("svc", false, [](InstanceHost&) { return 0; }), 1);
    Scm::fail = 0;
    api().RegisterEventSourceW = [](LPCWSTR, LPCWSTR) -> HANDLE { return nullptr; };
    api().CreateIoCompletionPort = [](HANDLE, HANDLE, ULONG_PTR, DWORD) -> HANDLE { return nullptr; };
    EXPECT_EQ(sys.run("svc", false, [](InstanceHost&) { return 0; }), 1);
    api().StartServiceCtrlDispatcherW = [](const SERVICE_TABLE_ENTRYW*) -> BOOL {
        SetLastError(ERROR_INVALID_DATA);
        return FALSE;
    };
    EXPECT_EQ(sys.run("svc", false, [](InstanceHost&) { return 0; }), 1);
}

TEST(WinSystem, NotStartedAsService)
{
    WinSystem sys;
    SavedApi keep;
    api().GetConsoleMode = [](HANDLE, LPDWORD) -> BOOL { return FALSE; };
    EXPECT_EQ(sys.run("svc", false, [](InstanceHost&) { return 0; }), 1); // CLI-4
}
#endif
