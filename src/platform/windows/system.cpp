// SPDX-License-Identifier: AGPL-3.0-or-later
#include "platform/windows/system.hpp"

#include "platform/windows/net.hpp"
#include "platform/windows/pipes.hpp"

#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>

namespace swp::win {

namespace {

constexpr wchar_t source_name[] = L"switchyard-pipe";

struct ScCloser {
    void operator()(SC_HANDLE h) const
    {
        if (h)
            api().CloseServiceHandle(h);
    }
};
using ScHandle = std::unique_ptr<std::remove_pointer_t<SC_HANDLE>, ScCloser>;

std::wstring service_name(const std::string& name)
{
    return wide("switchyard-pipe@" + name);
}

void write_std(DWORD which, std::string_view text)
{
    HANDLE h = GetStdHandle(which);
    DWORD mode = 0, n = 0;
    if (api().GetConsoleMode(h, &mode)) {
        auto w = wide(std::string(text));
        api().WriteConsoleW(h, w.data(), static_cast<DWORD>(w.size()), &n, nullptr);
    } else {
        WriteFile(h, text.data(), static_cast<DWORD>(text.size()), &n, nullptr);
    }
}

class WinHost : public InstanceHost {
public:
    WinHost(IocpLoop& loop, LogSink& sink, std::string name, std::function<void()> ready)
        : loop_(loop), net_(loop), pipes_(loop), sink_(sink), name_(std::move(name)), ready_(std::move(ready))
    {
    }
    ~WinHost() override { close_status(); }
    EventLoop& loop() override { return loop_; }
    Network& network() override { return net_; }
    PipeHost& pipes() override { return pipes_; }
    LogSink& sink() override { return sink_; }
    std::optional<Status> serve_status(std::function<void(StreamPtr)> on_client) override
    {
        auto self = sid_text(process_sid().get());
        auto server = serve_named_pipe(loop_, status_pipe(name_), L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;" + self + L")",
                                       false, std::move(on_client));
        if (!server)
            return Status(server.error());
        status_ = *server;
        return ok_status();
    }
    void close_status() override
    {
        if (status_)
            stop_pipe_server(*status_);
        status_.reset();
    }
    void on_stop(std::function<void()> fn) override
    {
        stop_ = std::move(fn);
        if (requested_)
            stop_();
    }
    void ready() override { ready_(); }
    std::int64_t pid() const override { return GetCurrentProcessId(); }

    // On the loop thread.
    void request_stop()
    {
        requested_ = true;
        if (stop_)
            stop_();
    }

private:
    IocpLoop& loop_;
    WinNetwork net_;
    WinPipes pipes_;
    LogSink& sink_;
    std::string name_;
    std::function<void()> ready_;
    std::shared_ptr<PipeServer> status_;
    std::function<void()> stop_;
    bool requested_ = false;
};

std::mutex ctrl_mutex;
std::function<void()> ctrl_trigger;

BOOL WINAPI on_ctrl(DWORD)
{
    std::lock_guard lock(ctrl_mutex);
    if (ctrl_trigger)
        ctrl_trigger();
    return TRUE;
}

struct ServiceState {
    WinSystem* system = nullptr;
    std::string name;
    const std::function<int(InstanceHost&)>* body = nullptr;
    int result = 1;
    SERVICE_STATUS_HANDLE handle = nullptr;
    std::mutex mutex;
    std::function<void()> trigger;
};

ServiceState* service_state = nullptr;

void report(DWORD state, int exit_code = 0)
{
    SERVICE_STATUS s{};
    s.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    s.dwCurrentState = state;
    s.dwControlsAccepted = state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;
    s.dwWin32ExitCode = exit_code ? ERROR_SERVICE_SPECIFIC_ERROR : NO_ERROR;
    s.dwServiceSpecificExitCode = static_cast<DWORD>(exit_code);
    s.dwWaitHint = state == SERVICE_RUNNING || state == SERVICE_STOPPED ? 0 : 90000;
    api().SetServiceStatus(service_state->handle, &s);
}

DWORD WINAPI on_service_control(DWORD control, DWORD, LPVOID, LPVOID)
{
    if (control == SERVICE_CONTROL_INTERROGATE)
        return NO_ERROR;
    if (control != SERVICE_CONTROL_STOP && control != SERVICE_CONTROL_SHUTDOWN)
        return ERROR_CALL_NOT_IMPLEMENTED;
    report(SERVICE_STOP_PENDING); // SVC-4
    std::lock_guard lock(service_state->mutex);
    if (service_state->trigger)
        service_state->trigger();
    return NO_ERROR;
}

void WINAPI service_main(DWORD, LPWSTR*)
{
    auto& s = *service_state;
    s.handle = api().RegisterServiceCtrlHandlerExW(service_name(s.name).c_str(), on_service_control, nullptr);
    if (!s.handle)
        return;
    report(SERVICE_START_PENDING);
    EventLogSink sink;
    s.result = s.system->run_with(
        sink,
        [&s](std::function<void()> trigger) {
            std::lock_guard lock(s.mutex);
            s.trigger = std::move(trigger);
        },
        [] { report(SERVICE_RUNNING); }, s.name, *s.body); // SVC-2
    report(SERVICE_STOPPED, s.result);
}

} // namespace

std::string status_pipe(const std::string& name)
{
    return "\\\\.\\pipe\\switchyard-pipe-" + name + "-status";
}

Status check_file_rights(const std::string& path)
{
    PSID owner = nullptr;
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    auto wpath = wide(path);
    DWORD e = api().GetNamedSecurityInfoW(wpath.c_str(), SE_FILE_OBJECT,
                                          OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner, nullptr,
                                          &dacl, nullptr, &sd);
    if (e != 0)
        return make_error("err_file_read", {path, error_text(e)});
    LocalPtr<void> owned(sd);
    auto self = process_sid();
    auto trusted = [&](PSID sid) {
        return EqualSid(sid, self.get()) || IsWellKnownSid(sid, WinLocalSystemSid) ||
               IsWellKnownSid(sid, WinBuiltinAdministratorsSid);
    };
    if (!trusted(owner))
        return make_error("err_cfg_file_owner", {path});
    if (!dacl)
        return make_error("err_cfg_file_acl", {path});
    for (DWORD i = 0; i < dacl->AceCount; ++i) {
        ACE_HEADER* h = nullptr;
        GetAce(dacl, i, reinterpret_cast<void**>(&h));
        if (h->AceType == ACCESS_DENIED_ACE_TYPE)
            continue;
        if (h->AceType != ACCESS_ALLOWED_ACE_TYPE || !trusted(&reinterpret_cast<ACCESS_ALLOWED_ACE*>(h)->SidStart))
            return make_error("err_cfg_file_acl", {path});
    }
    return ok_status();
}

bool german_ui(bool service)
{
    return PRIMARYLANGID(service ? GetSystemDefaultUILanguage() : GetUserDefaultUILanguage()) == LANG_GERMAN;
}

bool has_unix_sockets()
{
    using Fn = LONG(WINAPI*)(OSVERSIONINFOW*);
    auto fn = reinterpret_cast<Fn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
    OSVERSIONINFOW v{sizeof v};
    fn(&v);
    return v.dwMajorVersion > 10 || (v.dwMajorVersion == 10 && v.dwBuildNumber >= 17134);
}

EventLogSink::EventLogSink() : source_(api().RegisterEventSourceW(nullptr, source_name)) {}

EventLogSink::~EventLogSink()
{
    if (source_)
        api().DeregisterEventSource(source_);
}

void EventLogSink::write(const LogEvent& event, const std::string& text)
{
    WORD type = event.level == Level::error  ? EVENTLOG_ERROR_TYPE
                : event.level == Level::warn ? EVENTLOG_WARNING_TYPE
                                             : EVENTLOG_INFORMATION_TYPE;
    auto line = wide(format_fields(event) + (text.empty() ? "" : " " + text));
    const wchar_t* strings[] = {line.c_str()};
    if (source_)
        api().ReportEventW(source_, type, 0, event_id(event.name), nullptr, 1, 0, strings, nullptr);
}

WinSystem::WinSystem() : translator_(german_ui(false))
{
    init_winsock();
}

void WinSystem::out(std::string_view text)
{
    write_std(STD_OUTPUT_HANDLE, text);
}

void WinSystem::err(std::string_view text)
{
    write_std(STD_ERROR_HANDLE, text);
}

ConfigEnv WinSystem::config_env()
{
    ConfigEnv env;
    env.windows = true;
    env.unix_sockets = has_unix_sockets();
    env.impersonation_allowed = may_impersonate;
    env.resolve = lookup;
    return env;
}

Expected<std::string> WinSystem::read_config(const std::string& path)
{
    auto rights = check_file_rights(path); // CFG-9
    if (!rights)
        return rights.error();
    std::ifstream in(std::filesystem::path(wide(path)), std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    if (!in)
        return make_error("err_file_read", {path, error_text(ERROR_READ_FAULT)});
    return text.str();
}

Expected<std::string> WinSystem::read_status(const std::string& name)
{
    return read_status_pipe(status_pipe(name));
}

std::string WinSystem::service_config(const std::string& name)
{
    wchar_t data[MAX_PATH] = L"C:\\ProgramData";
    GetEnvironmentVariableW(L"ProgramData", data, MAX_PATH);
    return utf8(data) + "\\switchyard-pipe\\Config\\" + name + ".conf";
}

Status WinSystem::register_service(const std::string& name, const std::string& config)
{
    ScHandle sc(api().OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE));
    if (!sc)
        return system_error("OpenSCManager", GetLastError());
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    auto command = L"\"" + std::wstring(exe) + L"\" \"" + wide(config) + L"\"";
    auto service = service_name(name);
    ScHandle svc(api().CreateServiceW(sc.get(), service.c_str(), service.c_str(), SERVICE_ALL_ACCESS,
                                      SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
                                      command.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr)); // LocalSystem
    if (!svc && GetLastError() == ERROR_SERVICE_EXISTS)
        return make_error("err_service_exists", {name});
    if (!svc)
        return system_error("CreateService", GetLastError());
    auto text = wide(translator_.text("service_description", {config}));
    SERVICE_DESCRIPTIONW description{text.data()};
    api().ChangeServiceConfig2W(svc.get(), SERVICE_CONFIG_DESCRIPTION, &description);
    SC_ACTION actions[3] = {{SC_ACTION_RESTART, 60000}, {SC_ACTION_RESTART, 60000}, {SC_ACTION_RESTART, 60000}};
    SERVICE_FAILURE_ACTIONSW failure{86400, nullptr, nullptr, 3, actions};
    api().ChangeServiceConfig2W(svc.get(), SERVICE_CONFIG_FAILURE_ACTIONS, &failure);
    if (!api().StartServiceW(svc.get(), 0, nullptr))
        return system_error("StartService", GetLastError());
    return ok_status();
}

Status WinSystem::unregister_service(const std::string& name)
{
    ScHandle sc(api().OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
    if (!sc)
        return system_error("OpenSCManager", GetLastError());
    ScHandle svc(
        api().OpenServiceW(sc.get(), service_name(name).c_str(), SERVICE_STOP | SERVICE_QUERY_STATUS | DELETE));
    if (!svc && GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST)
        return make_error("err_service_missing", {name});
    if (!svc)
        return system_error("OpenService", GetLastError());
    SERVICE_STATUS status{};
    api().ControlService(svc.get(), SERVICE_CONTROL_STOP, &status);
    bool stopped = false;
    for (int i = 0; i < 360 && !stopped; ++i) { // SVC-7: 90 s
        stopped = api().QueryServiceStatus(svc.get(), &status) && status.dwCurrentState == SERVICE_STOPPED;
        if (!stopped)
            api().Sleep(250);
    }
    if (!stopped)
        return make_error("err_service_timeout", {name});
    if (!api().DeleteService(svc.get()))
        return system_error("DeleteService", GetLastError());
    return ok_status();
}

int WinSystem::run_with(LogSink& sink, const std::function<void(std::function<void()>)>& install_stop,
                        const std::function<void()>& ready, const std::string& name,
                        const std::function<int(InstanceHost&)>& body)
{
    IocpLoop loop;
    if (!loop.valid()) {
        LogEvent e{"listen_failed", Level::error, {}, system_error("CreateIoCompletionPort", GetLastError())};
        sink.write(e, translator_.text(e.text));
        return 1;
    }
    WinHost host(loop, sink, name, ready);
    install_stop([&loop, &host] { loop.post([&host] { host.request_stop(); }); });
    int result = body(host);
    install_stop(nullptr);
    return result;
}

int WinSystem::run(const std::string& name, bool console, const std::function<int(InstanceHost&)>& body)
{
    if (console) {
        ConsoleSink sink([this](std::string_view text) { err(text); },
                         [] { return static_cast<std::int64_t>(std::time(nullptr)); });
        return run_with(
            sink,
            [](std::function<void()> trigger) {
                std::lock_guard lock(ctrl_mutex);
                ctrl_trigger = std::move(trigger);
                api().SetConsoleCtrlHandler(on_ctrl, ctrl_trigger ? TRUE : FALSE);
            },
            [] {}, name, body);
    }
    translator_ = Translator(german_ui(true));
    ServiceState state;
    state.system = this;
    state.name = name;
    state.body = &body;
    service_state = &state;
    SERVICE_TABLE_ENTRYW table[] = {{const_cast<wchar_t*>(L""), service_main}, {nullptr, nullptr}};
    BOOL dispatched = api().StartServiceCtrlDispatcherW(table);
    DWORD e = GetLastError();
    service_state = nullptr;
    if (dispatched)
        return state.result;
    err(translator_.text(e == ERROR_FAILED_SERVICE_CONTROLLER_CONNECT ? make_error("err_not_service")
                                                                      : system_error("StartServiceCtrlDispatcher", e)) +
        "\n"); // CLI-4
    return 1;
}

} // namespace swp::win
