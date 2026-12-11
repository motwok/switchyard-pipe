// SPDX-License-Identifier: AGPL-3.0-or-later
// Integration tests (spec TST-2): real instances of the program, real pipes, loopback only.
#pragma once

#include "core/config.hpp"
#include "core/runtime.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace it {

using swp::Millis;
using swp::StreamPtr;

struct KeyPair {
    std::string private_key;
    std::string public_key;
};

KeyPair genkey();
std::uint16_t free_port();
bool windows();

// Event loop, network and pipes of this platform for the test side (applications and the proxy).
struct Platform {
    virtual ~Platform() = default;
    virtual swp::EventLoop& loop() = 0;
    virtual swp::Network& net() = 0;
    virtual swp::PipeHost& pipes() = 0;
};
std::unique_ptr<Platform> make_platform();

// Runs the loop until pred is true or the time is up; returns pred().
bool until(Platform& p, const std::function<bool()>& pred, Millis limit = Millis(20000));
void spin(Platform& p, Millis d);

// Collects what a stream delivers.
struct Peer : swp::Stream::Handler {
    StreamPtr stream;
    std::string data;
    std::vector<std::size_t> messages; // sizes of the deliveries (datagram)
    bool ended = false;
    bool error = false;
    bool echo = false;
    void on_data(swp::ByteView d) override;
    void on_end(bool e) override;
    void on_drained() override {}
    void take(StreamPtr s);
    void send(const std::string& text);
};

// A local application: serves a pipe (the target of a [Server]) or opens one (created by a [Client]).
class App {
public:
    App(Platform& p, std::string pipe_name, swp::PipeMode mode);
    std::string name() const { return name_; }
    void serve(bool echo);
    std::vector<std::shared_ptr<Peer>> clients; // accepted by serve
    std::shared_ptr<Peer> open(Millis limit = Millis(20000));

private:
    swp::Section section(swp::SectionKind kind) const;
    Platform& p_;
    std::string name_;
    swp::PipeMode mode_;
};

// TCP proxy between an instance and the port of another one; it can cut connections and refuse new ones.
class TcpProxy {
public:
    TcpProxy(Platform& p, std::uint16_t target);
    ~TcpProxy();
    std::uint16_t port() const { return port_; }
    std::size_t accepted() const { return accepted_; }
    void cut(std::size_t index); // in accept order
    void cut_all();
    void refuse(bool on) { refuse_ = on; }

    struct Pair;

private:
    Platform& p_;
    std::uint16_t port_;
    std::uint16_t target_;
    std::size_t accepted_ = 0;
    bool refuse_ = false;
    std::map<std::size_t, std::shared_ptr<Pair>> pairs_;
};

// A running instance in the foreground (-c), stderr in a log file.
class Instance {
public:
    Instance(const std::filesystem::path& dir, const std::string& name, const std::string& config,
             std::map<std::string, std::string> env = {});
    ~Instance();
    void start();
    // Graceful stop (SIGTERM, CTRL_BREAK); returns the exit code, -1 if it did not end in time.
    int stop(Millis limit = Millis(20000));
    void kill();
    bool running();
    std::string log() const;
    std::size_t count(const std::string& event) const;
    std::filesystem::path config_path() const { return config_; }
    // Runs the program with these arguments; output (stdout and stderr) in out.
    static int run(const std::vector<std::string>& args, std::string& out);

private:
    std::filesystem::path config_;
    std::filesystem::path log_;
    std::map<std::string, std::string> env_;
    std::intptr_t process_ = 0;
    bool running_ = false;
};

// One directory per test; removed at the end.
class Test : public ::testing::Test {
protected:
    void SetUp() override;
    void TearDown() override;
    std::string path(const std::string& file) const;
    // A pipe name for a Unix socket in the test directory or a Named Pipe (Windows, named = true).
    std::string pipe(const std::string& name, bool named = false) const;
    bool wait_log(Instance& i, const std::string& event, std::size_t n = 1, Millis limit = Millis(20000));

    std::filesystem::path dir;
    std::unique_ptr<Platform> p;

private:
    std::string saved_tmpdir_;
};

} // namespace it
