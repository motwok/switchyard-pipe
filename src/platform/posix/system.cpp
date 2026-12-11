// SPDX-License-Identifier: AGPL-3.0-or-later
#include "platform/posix/system.hpp"

#include "platform/posix/api.hpp"
#include "platform/posix/pipes.hpp"

#include <fcntl.h>

#include <cerrno>
#include <csignal>
#include <ctime>

namespace swp::posix {

namespace {

int signal_write = -1;

extern "C" void on_signal(int)
{
    int saved = errno;
    char c = 1;
    [[maybe_unused]] auto n = ::write(signal_write, &c, 1);
    errno = saved;
}

void write_all(int fd, std::string_view text)
{
    while (!text.empty()) {
        auto n = ::write(fd, text.data(), text.size());
        if (n <= 0)
            return;
        text.remove_prefix(static_cast<std::size_t>(n));
    }
}

Expected<std::string> read_all(int fd)
{
    std::string out;
    char buffer[4096];
    ssize_t n = 0;
    while ((n = ::read(fd, buffer, sizeof buffer)) > 0)
        out.append(buffer, static_cast<std::size_t>(n));
    int e = errno;
    ::close(fd);
    if (n < 0)
        return system_error("read", e);
    return out;
}

class PosixHost : public InstanceHost {
public:
    PosixHost(PosixLoop& loop, LogSink& sink, std::string name, std::optional<std::string> dir)
        : loop_(loop), net_(loop), pipes_(loop), sink_(sink), name_(std::move(name)), dir_(std::move(dir))
    {
    }
    ~PosixHost() override { close_status(); }
    EventLoop& loop() override { return loop_; }
    Network& network() override { return net_; }
    PipeHost& pipes() override { return pipes_; }
    LogSink& sink() override { return sink_; }
    std::optional<Status> serve_status(std::function<void(StreamPtr)> on_client) override
    {
        if (!dir_)
            return std::nullopt;
        auto server = serve_unix(loop_, *dir_ + "/" + name_ + ".status.sock", 0600, std::nullopt, std::nullopt,
                                 std::move(on_client)); // STAT-1
        if (!server)
            return Status(server.error());
        status_ = *server;
        return ok_status();
    }
    void close_status() override
    {
        if (status_)
            status_->stop();
        status_.reset();
    }
    void on_stop(std::function<void()> fn) override
    {
        stop_ = std::move(fn);
        if (requested_)
            stop_();
    }
    void ready() override { notify_ready(); }
    std::int64_t pid() const override { return getpid(); }

    void request_stop()
    {
        requested_ = true;
        if (stop_)
            stop_();
    }

private:
    PosixLoop& loop_;
    PosixNetwork net_;
    PosixPipes pipes_;
    LogSink& sink_;
    std::string name_;
    std::optional<std::string> dir_;
    std::optional<UnixServer> status_;
    std::function<void()> stop_;
    bool requested_ = false;
};

} // namespace

Status ensure_socket_dir(const std::string& path)
{
    auto failed = [&](int error) { return make_error("err_socket_dir", {path, error_text(error)}); };
    mode_t mode = api().geteuid() == 0 ? 0755 : 0700;
    // Another instance may create it at the same time.
    if (api().mkdir(path.c_str(), mode) == 0) {
        if (api().chmod(path.c_str(), mode) != 0)
            return failed(errno);
    } else if (errno != EEXIST) {
        return failed(errno);
    }
    struct stat st{};
    if (api().lstat(path.c_str(), &st) != 0)
        return failed(errno);
    if (!S_ISDIR(st.st_mode) || (st.st_uid != api().geteuid() && st.st_uid != 0) || (st.st_mode & 022) != 0)
        return failed(EPERM);
    if (api().access(path.c_str(), W_OK | X_OK) != 0)
        return failed(errno);
    return ok_status();
}

Expected<std::string> read_config_file(const std::string& path)
{
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return make_error("err_file_read", {path, error_text(errno)});
    struct stat st{};
    api().fstat(fd, &st);
    auto mode = st.st_mode & 07777;
    Error e;
    if (!S_ISREG(st.st_mode))
        e = make_error("err_cfg_file_type", {path});
    else if (mode != 0600 && mode != 0400)
        e = make_error("err_cfg_file_mode", {path});
    else if (st.st_uid != api().geteuid() && st.st_uid != 0)
        e = make_error("err_cfg_file_owner", {path});
    if (!e.id.empty()) {
        ::close(fd);
        return e;
    }
    auto text = read_all(fd);
    if (!text)
        return make_error("err_file_read", {path, text.error().args.at(1)});
    return text;
}

PosixSystem::PosixSystem() : translator_(german_language()) {}

void PosixSystem::out(std::string_view text)
{
    write_all(STDOUT_FILENO, text);
}

void PosixSystem::err(std::string_view text)
{
    write_all(STDERR_FILENO, text);
}

ConfigEnv PosixSystem::config_env()
{
    ConfigEnv env;
    env.windows = false;
    env.unix_sockets = true;
    env.socket_dir = socket_dir_base(api().geteuid() == 0);
    env.impersonation_allowed = may_impersonate;
    env.resolve = lookup;
    return env;
}

Expected<std::string> PosixSystem::read_config(const std::string& path)
{
    return read_config_file(path);
}

Expected<std::string> PosixSystem::read_status(const std::string& name)
{
    auto dir = socket_dir_base(api().geteuid() == 0);
    if (!dir)
        return make_error("err_status_none", {name});
    int fd = connect_unix(*dir + "/" + name + ".status.sock");
    if (fd < 0)
        return system_error("connect", errno);
    return read_all(fd);
}

std::string PosixSystem::service_config(const std::string& name)
{
    return "/etc/switchyard-pipe/" + name + ".conf";
}

Status PosixSystem::register_service(const std::string&, const std::string&)
{
    return make_error("err_cli_windows_only", {"--register-service"});
}

Status PosixSystem::unregister_service(const std::string&)
{
    return make_error("err_cli_windows_only", {"--unregister-service"});
}

int PosixSystem::run(const std::string& name, bool console, const std::function<int(InstanceHost&)>& body)
{
    if (!console)
        return run_with(*make_service_sink(name), name, body);
    ConsoleSink sink([this](std::string_view text) { err(text); },
                     [] { return static_cast<std::int64_t>(std::time(nullptr)); });
    return run_with(sink, name, body);
}

int PosixSystem::run_with(LogSink& sink, const std::string& name, const std::function<int(InstanceHost&)>& body)
{
    auto fail = [&](const Error& error) {
        LogEvent e{"listen_failed", Level::error, {}, error};
        sink.write(e, translator_.text(error));
        return 1;
    };
    PosixLoop loop;
    int signals[2] = {-1, -1};
    if (!loop.valid() || api().pipe(signals) != 0)
        return fail(system_error("pipe", errno));
    prepare_fd(signals[0]);
    prepare_fd(signals[1]);
    auto dir = socket_dir_base(api().geteuid() == 0);
    if (dir) {
        if (auto st = ensure_socket_dir(*dir); !st) { // PIPE-5
            ::close(signals[0]);
            ::close(signals[1]);
            return fail(st.error());
        }
    }
    PosixHost host(loop, sink, name, dir);
    signal_write = signals[1];
    struct sigaction action{}, old_term{}, old_int{}, old_pipe{};
    action.sa_handler = on_signal;
    sigemptyset(&action.sa_mask);
    sigaction(SIGTERM, &action, &old_term); // SVC-4
    sigaction(SIGINT, &action, &old_int);
    action.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &action, &old_pipe);
    loop.watch(signals[0], true, false, [&](bool, bool) {
        char buffer[16];
        while (::read(signals[0], buffer, sizeof buffer) > 0) {
        }
        host.request_stop();
    });
    int result = body(host);
    loop.watch(signals[0], false, false, nullptr);
    sigaction(SIGTERM, &old_term, nullptr);
    sigaction(SIGINT, &old_int, nullptr);
    sigaction(SIGPIPE, &old_pipe, nullptr);
    signal_write = -1;
    ::close(signals[0]);
    ::close(signals[1]);
    return result;
}

} // namespace swp::posix
