// SPDX-License-Identifier: AGPL-3.0-or-later
#include "harness.hpp"

#include <fstream>
#include <iostream>
#include <sstream>
#include <thread>

#ifdef _WIN32
#include "platform/windows/loop.hpp"
#include "platform/windows/net.hpp"
#include "platform/windows/pipes.hpp"
#include "platform/windows/win.hpp"
#else
#include "platform/posix/loop.hpp"
#include "platform/posix/net.hpp"
#include "platform/posix/pipes.hpp"

#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;
#endif

namespace it {

namespace {

std::string read_file(const std::filesystem::path& file)
{
    std::ifstream in(file, std::ios::binary);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

#ifdef _WIN32
struct WinPlatform : Platform {
    WinPlatform() { swp::win::init_winsock(); }
    swp::win::IocpLoop l;
    swp::win::WinNetwork n{l};
    swp::win::WinPipes ps{l};
    swp::EventLoop& loop() override { return l; }
    swp::Network& net() override { return n; }
    swp::PipeHost& pipes() override { return ps; }
};
#else
struct PosixPlatform : Platform {
    swp::posix::PosixLoop l;
    swp::posix::PosixNetwork n{l};
    swp::posix::PosixPipes ps{l};
    swp::EventLoop& loop() override { return l; }
    swp::Network& net() override { return n; }
    swp::PipeHost& pipes() override { return ps; }
};
#endif

} // namespace

bool windows()
{
#ifdef _WIN32
    return true;
#else
    return false;
#endif
}

std::unique_ptr<Platform> make_platform()
{
#ifdef _WIN32
    return std::make_unique<WinPlatform>();
#else
    return std::make_unique<PosixPlatform>();
#endif
}

KeyPair genkey()
{
    std::string out;
    EXPECT_EQ(Instance::run({"--genkey"}, out), 0);
    KeyPair k;
    std::istringstream in(out);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.rfind("PrivateKey: ", 0) == 0)
            k.private_key = line.substr(12);
        if (line.rfind("PublicKey: ", 0) == 0)
            k.public_key = line.substr(11);
    }
    return k;
}

std::uint16_t free_port()
{
    auto p = make_platform();
    for (std::uint16_t port = static_cast<std::uint16_t>(20000 + std::rand() % 20000);; ++port) {
        if (p->net().listen("127.0.0.1", port, [](StreamPtr) {}) && p->net().listen("::1", port, [](StreamPtr) {})) {
            p->net().stop_listening();
            return port;
        }
        p->net().stop_listening();
    }
}

bool until(Platform& p, const std::function<bool()>& pred, Millis limit)
{
    auto deadline = std::chrono::steady_clock::now() + limit;
    std::function<void()> check = [&] {
        if (pred() || std::chrono::steady_clock::now() >= deadline)
            return p.loop().quit();
        p.loop().add_timer(Millis(20), check);
    };
    p.loop().post(check);
    p.loop().run();
    return pred();
}

void spin(Platform& p, Millis d)
{
    p.loop().add_timer(d, [&p] { p.loop().quit(); });
    p.loop().run();
}

// ---------------------------------------------------------------------------------------------------------------

void Peer::on_data(swp::ByteView d)
{
    data.append(reinterpret_cast<const char*>(d.data()), d.size());
    messages.push_back(d.size());
    if (echo)
        stream->write(d);
}

void Peer::on_end(bool e)
{
    ended = true;
    error = e;
}

void Peer::take(StreamPtr s)
{
    stream = std::move(s);
    if (stream)
        stream->start(this);
}

void Peer::send(const std::string& text)
{
    stream->write({reinterpret_cast<const std::uint8_t*>(text.data()), text.size()});
}

App::App(Platform& p, std::string pipe_name, swp::PipeMode mode) : p_(p), name_(std::move(pipe_name)), mode_(mode) {}

swp::Section App::section(swp::SectionKind kind) const
{
    swp::Section s;
    s.kind = kind;
    s.pipe_name = name_;
    bool named = windows() && name_.find_first_of("/\\") == std::string::npos;
    s.pipe = {named, named ? "\\\\.\\pipe\\" + name_ : name_};
    s.mode = mode_;
    return s;
}

void App::serve(bool echo)
{
    auto st = p_.pipes().serve(section(swp::SectionKind::client), [this, echo](StreamPtr s) {
        auto peer = std::make_shared<Peer>();
        peer->echo = echo;
        peer->take(std::move(s));
        clients.push_back(peer);
    });
    ASSERT_TRUE(st) << st.error().id;
}

std::shared_ptr<Peer> App::open(Millis limit)
{
    auto peer = std::make_shared<Peer>();
    bool done = false;
    auto deadline = std::chrono::steady_clock::now() + limit;
    while (!peer->stream && std::chrono::steady_clock::now() < deadline) {
        done = false;
        p_.pipes().open(section(swp::SectionKind::server), Millis(1000), [&](StreamPtr s) {
            done = true;
            peer->take(std::move(s));
        });
        until(p_, [&] { return done; });
        if (!peer->stream)
            spin(p_, Millis(100)); // the instance may not have created the pipe yet
    }
    return peer->stream ? peer : nullptr;
}

// ---------------------------------------------------------------------------------------------------------------

struct TcpProxy::Pair {
    struct Side : swp::Stream::Handler {
        Pair* pair = nullptr;
        StreamPtr stream;
        Side* other = nullptr;
        std::string pending; // until the other side is connected
        void on_data(swp::ByteView d) override
        {
            if (other->stream)
                other->stream->write(d);
            else
                pending.append(reinterpret_cast<const char*>(d.data()), d.size());
        }
        void on_end(bool error) override
        {
            if (other->stream)
                error ? other->stream->abort() : other->stream->close();
            other->stream.reset();
            stream.reset();
        }
        void on_drained() override {}
    };
    Side in, out;
    Pair()
    {
        in.pair = out.pair = this;
        in.other = &out;
        out.other = &in;
    }
    ~Pair() { cut(); }
    void cut()
    {
        if (in.stream)
            in.stream->abort();
        if (out.stream)
            out.stream->abort();
        in.stream.reset();
        out.stream.reset();
    }
};

TcpProxy::TcpProxy(Platform& p, std::uint16_t target) : p_(p), port_(free_port()), target_(target)
{
    auto st = p_.net().listen("127.0.0.1", port_, [this](StreamPtr s) {
        auto index = accepted_++;
        if (refuse_)
            return s->abort();
        auto pair = std::make_shared<Pair>();
        pair->in.stream = std::move(s);
        pair->in.stream->start(&pair->in);
        pairs_[index] = pair;
        std::weak_ptr<Pair> weak = pair;
        p_.net().connect("127.0.0.1", target_, [weak](StreamPtr out) {
            auto pair = weak.lock();
            if (!pair)
                return;
            if (!out || !pair->in.stream)
                return pair->cut();
            pair->out.stream = std::move(out);
            pair->out.stream->start(&pair->out);
            if (!pair->in.pending.empty())
                pair->out.stream->write(
                    {reinterpret_cast<const std::uint8_t*>(pair->in.pending.data()), pair->in.pending.size()});
            pair->in.pending.clear();
        });
    });
    EXPECT_TRUE(st);
}

TcpProxy::~TcpProxy()
{
    p_.net().stop_listening();
    pairs_.clear();
}

void TcpProxy::cut(std::size_t index)
{
    auto it = pairs_.find(index);
    if (it != pairs_.end())
        it->second->cut();
}

void TcpProxy::cut_all()
{
    for (auto& [i, pair] : pairs_)
        pair->cut();
}

// ---------------------------------------------------------------------------------------------------------------

Instance::Instance(const std::filesystem::path& dir, const std::string& name, const std::string& config,
                   std::map<std::string, std::string> env)
    : config_(dir / (name + ".conf")), log_(dir / (name + ".log")), env_(std::move(env))
{
    {
        std::ofstream(config_, std::ios::binary) << config;
    }
#ifndef _WIN32
    std::filesystem::permissions(config_, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
#endif
}

Instance::~Instance()
{
    if (running_)
        kill();
}

#ifdef _WIN32

namespace {

std::wstring quote(const std::wstring& arg)
{
    return L"\"" + arg + L"\"";
}

std::wstring environment(const std::map<std::string, std::string>& extra)
{
    std::wstring block;
    wchar_t* env = GetEnvironmentStringsW();
    for (auto* p = env; *p; p += wcslen(p) + 1)
        block += std::wstring(p) + L'\0';
    FreeEnvironmentStringsW(env);
    for (const auto& [k, v] : extra)
        block += swp::win::wide(k + "=" + v) + L'\0';
    return block + L'\0';
}

HANDLE spawn(const std::vector<std::string>& args, const std::filesystem::path& output,
             const std::map<std::string, std::string>& env)
{
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE file = CreateFileW(output.wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    std::wstring line = quote(swp::win::wide(SWITCHYARD_PIPE_EXE));
    for (const auto& a : args)
        line += L" " + quote(swp::win::wide(a));
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = file;
    si.hStdError = file;
    PROCESS_INFORMATION pi{};
    auto block = environment(env);
    BOOL ok = CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE,
                             CREATE_NEW_PROCESS_GROUP | CREATE_UNICODE_ENVIRONMENT, block.data(), nullptr, &si, &pi);
    CloseHandle(file);
    EXPECT_TRUE(ok) << GetLastError();
    if (!ok)
        return nullptr;
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

int wait_for(HANDLE h, Millis limit)
{
    if (WaitForSingleObject(h, static_cast<DWORD>(limit.count())) != WAIT_OBJECT_0)
        return -1;
    DWORD code = 0;
    GetExitCodeProcess(h, &code);
    return static_cast<int>(code);
}

// Console events reach only processes of this console; tests without one get one.
const bool console = [] {
    if (!GetConsoleWindow()) {
        AllocConsole();
        ShowWindow(GetConsoleWindow(), SW_HIDE);
    }
    SetConsoleCtrlHandler(nullptr, TRUE);
    return true;
}();

} // namespace

void Instance::start()
{
    (void)console;
    process_ = reinterpret_cast<std::intptr_t>(spawn({config_.string(), "-c"}, log_, env_));
    running_ = process_ != 0;
}

int Instance::stop(Millis limit)
{
    auto h = reinterpret_cast<HANDLE>(process_);
    GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, GetProcessId(h));
    int code = wait_for(h, limit);
    if (code == -1)
        kill();
    else {
        CloseHandle(h);
        running_ = false;
    }
    return code;
}

void Instance::kill()
{
    auto h = reinterpret_cast<HANDLE>(process_);
    TerminateProcess(h, 9);
    WaitForSingleObject(h, INFINITE);
    CloseHandle(h);
    running_ = false;
}

bool Instance::running()
{
    return running_ && WaitForSingleObject(reinterpret_cast<HANDLE>(process_), 0) == WAIT_TIMEOUT;
}

int Instance::run(const std::vector<std::string>& args, std::string& out)
{
    auto file = std::filesystem::temp_directory_path() / ("swp-it-run-" + std::to_string(GetCurrentProcessId()));
    HANDLE h = spawn(args, file, {});
    int code = h ? wait_for(h, Millis(60000)) : -1;
    if (h)
        CloseHandle(h);
    out = read_file(file);
    std::filesystem::remove(file);
    return code;
}

#else

namespace {

pid_t spawn(const std::vector<std::string>& args, const std::filesystem::path& output,
            const std::map<std::string, std::string>& env)
{
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, 1, output.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    posix_spawn_file_actions_adddup2(&actions, 1, 2);
    std::vector<std::string> strings{SWITCHYARD_PIPE_EXE};
    strings.insert(strings.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (auto& s : strings)
        argv.push_back(s.data());
    argv.push_back(nullptr);
    std::vector<std::string> envs;
    for (char** e = environ; *e; ++e)
        envs.emplace_back(*e);
    for (const auto& [k, v] : env)
        envs.push_back(k + "=" + v);
    std::vector<char*> envp;
    for (auto& s : envs)
        envp.push_back(s.data());
    envp.push_back(nullptr);
    pid_t pid = 0;
    int r = posix_spawn(&pid, SWITCHYARD_PIPE_EXE, &actions, nullptr, argv.data(), envp.data());
    posix_spawn_file_actions_destroy(&actions);
    EXPECT_EQ(r, 0);
    return r == 0 ? pid : 0;
}

int wait_for(pid_t pid, Millis limit)
{
    auto deadline = std::chrono::steady_clock::now() + limit;
    int status = 0;
    while (waitpid(pid, &status, WNOHANG) == 0) {
        if (std::chrono::steady_clock::now() >= deadline)
            return -1;
        std::this_thread::sleep_for(Millis(10));
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

} // namespace

void Instance::start()
{
    process_ = spawn({config_.string(), "-c"}, log_, env_);
    running_ = process_ != 0;
}

int Instance::stop(Millis limit)
{
    ::kill(static_cast<pid_t>(process_), SIGTERM);
    int code = wait_for(static_cast<pid_t>(process_), limit);
    if (code == -1)
        kill();
    else
        running_ = false;
    return code;
}

void Instance::kill()
{
    ::kill(static_cast<pid_t>(process_), SIGKILL);
    waitpid(static_cast<pid_t>(process_), nullptr, 0);
    running_ = false;
}

bool Instance::running()
{
    return running_ && waitpid(static_cast<pid_t>(process_), nullptr, WNOHANG) == 0;
}

int Instance::run(const std::vector<std::string>& args, std::string& out)
{
    auto file = std::filesystem::temp_directory_path() / ("swp-it-run-" + std::to_string(getpid()));
    pid_t pid = spawn(args, file, {});
    int code = pid ? wait_for(pid, Millis(60000)) : -1;
    out = read_file(file);
    std::filesystem::remove(file);
    return code;
}

#endif

std::string Instance::log() const
{
    return read_file(log_);
}

std::size_t Instance::count(const std::string& event) const
{
    auto text = log();
    std::size_t n = 0;
    for (auto pos = text.find(" " + event + " "); pos != std::string::npos; pos = text.find(" " + event + " ", pos + 1))
        ++n;
    return n;
}

// ---------------------------------------------------------------------------------------------------------------

void Test::SetUp()
{
    static int n = 0;
#ifdef _WIN32
    auto pid = GetCurrentProcessId();
#else
    auto pid = getpid();
#endif
    // Short: Unix socket paths have at most 100 characters (K-06).
    dir = std::filesystem::temp_directory_path() / ("swp-" + std::to_string(pid) + "-" + std::to_string(++n));
    std::filesystem::create_directories(dir);
#ifndef _WIN32
    // Socket directory of the instances (PIPE-5) inside the test directory (TST-8).
    static const std::string tmpdir = std::getenv("TMPDIR") ? std::getenv("TMPDIR") : "";
    saved_tmpdir_ = tmpdir;
    setenv("XDG_RUNTIME_DIR", dir.c_str(), 1);
    setenv("TMPDIR", dir.c_str(), 1);
#endif
    p = make_platform();
}

void Test::TearDown()
{
    p.reset();
#ifndef _WIN32
    if (saved_tmpdir_.empty())
        unsetenv("TMPDIR");
    else
        setenv("TMPDIR", saved_tmpdir_.c_str(), 1);
#endif
    if (HasFailure()) {
        // Keep the logs and show them (CI keeps no files).
        std::error_code none;
        for (const auto& entry : std::filesystem::directory_iterator(dir, none))
            if (entry.path().extension() == ".log") {
                std::ifstream in(entry.path());
                std::cout << "--- " << entry.path().filename().string() << "\n" << in.rdbuf() << "\n";
            }
        return;
    }
    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);
}

std::string Test::path(const std::string& file) const
{
    return (dir / file).string();
}

std::string Test::pipe(const std::string& name, bool named) const
{
    if (named && windows())
        return "swp-it-" + name + "-" + dir.filename().string();
    return path(name + ".sock");
}

bool Test::wait_log(Instance& i, const std::string& event, std::size_t n, Millis limit)
{
    bool ok = until(*p, [&] { return i.count(event) >= n; }, limit);
    if (!ok)
        ADD_FAILURE() << "no " << event << " in\n" << i.log();
    return ok;
}

} // namespace it
