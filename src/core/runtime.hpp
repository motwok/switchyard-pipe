// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

// What the engine needs from the system (BLD-6): event loop, streams, network and pipes. The OS
// implementations live in platform/, tests use fakes. Callbacks always run on the loop thread and never
// from inside a call into these interfaces. Objects may be destroyed inside their own callbacks.

#include "core/bytes.hpp"
#include "core/config.hpp"
#include "core/error.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace swp {

using Millis = std::chrono::milliseconds;
using TimePoint = std::chrono::steady_clock::time_point;

class Loop {
public:
    using TimerId = std::uint64_t;
    virtual ~Loop() = default;
    virtual TimePoint now() const = 0;
    // UTC seconds since 1970 (status, LOG-2).
    virtual std::int64_t wall_time() const = 0;
    virtual TimerId add_timer(Millis delay, std::function<void()> fn) = 0;
    // Ignores 0 and expired timers.
    virtual void cancel_timer(TimerId id) = 0;
    // Thread-safe.
    virtual void post(std::function<void()> fn) = 0;
};

// The loop of the process.
class EventLoop : public Loop {
public:
    // Runs until quit().
    virtual void run() = 0;
    // Thread-safe.
    virtual void quit() = 0;
};

// A connected byte stream: TCP, Unix socket or Named Pipe. In message mode (Named Pipes, datagram) every
// on_data is one message and every write one message.
class Stream {
public:
    class Handler {
    public:
        virtual ~Handler() = default;
        virtual void on_data(ByteView data) = 0;
        // End of stream or error; no further callbacks.
        virtual void on_end(bool error) = 0;
        // All queued writes are done.
        virtual void on_drained() = 0;
    };

    virtual ~Stream() = default;
    // Starts delivering data to the handler.
    virtual void start(Handler* handler) = 0;
    // Stops or resumes reading (back pressure).
    virtual void pause(bool paused) = 0;
    virtual void write(ByteView data) = 0;
    // Bytes not yet written.
    virtual std::size_t queued() const = 0;
    // Writes what is queued, then closes, also if the object is destroyed; no further callbacks.
    virtual void close() = 0;
    // Closes at once; no further callbacks.
    virtual void abort() = 0;
    // "address:port" of TCP peers, empty otherwise.
    virtual std::string peer() const = 0;
};

using StreamPtr = std::unique_ptr<Stream>;

class Network {
public:
    virtual ~Network() = default;
    // Binds and listens (CON-1); accepted streams go to on_accept. Error err_net_no_ipv6 if the system
    // has no IPv6.
    virtual Status listen(const std::string& address, std::uint16_t port, std::function<void(StreamPtr)> on_accept) = 0;
    // Stops all listeners.
    virtual void stop_listening() = 0;
    // At start: all addresses of a listen entry (CON-1).
    virtual std::vector<std::string> resolve_now(const std::string& host) = 0;
    // Addresses of a host name (CON-2); empty on failure.
    virtual void resolve(const std::string& host, std::function<void(std::vector<std::string>)> done) = 0;
    // TCP connection to one address; nullptr on failure.
    virtual void connect(const std::string& address, std::uint16_t port, std::function<void(StreamPtr)> done) = 0;
};

// The local pipes of the sections (PIPE).
class PipeHost {
public:
    virtual ~PipeHost() = default;
    // [Server]: what open needs, e.g. the account for IMP-4; an error stops the start.
    virtual Status prepare(const Section& section) = 0;
    // [Client]: creates the pipe (PIPE-2 .. PIPE-4); new application connections go to on_client.
    virtual Status serve(const Section& section, std::function<void(StreamPtr)> on_client) = 0;
    // [Server]: opens the pipe for one data connection (PIPE-6, IMP); nullptr on failure.
    virtual void open(const Section& section, Millis timeout, std::function<void(StreamPtr)> done) = 0;
    // Removes the pipes (PIPE-7).
    virtual void close_all() = 0;
};

} // namespace swp
