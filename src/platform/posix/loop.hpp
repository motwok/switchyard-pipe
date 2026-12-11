// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "core/runtime.hpp"

#include <atomic>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

namespace swp::posix {

struct PollEvent {
    int fd;
    bool read;
    bool write;
};

// epoll (Linux) or kqueue (macOS), level-triggered (BLD-5).
class Poller {
public:
    virtual ~Poller() = default;
    virtual bool valid() const = 0;
    // Sets the interest of fd; before: the previous interest (both false: not registered).
    virtual void set(int fd, bool read, bool write, bool was_read, bool was_write) = 0;
    // Waits up to timeout_ms (-1: no limit).
    virtual void wait(int timeout_ms, std::vector<PollEvent>& out) = 0;
};

std::unique_ptr<Poller> make_poller();

class PosixLoop : public EventLoop {
public:
    using Ready = std::function<void(bool readable, bool writable)>;

    PosixLoop();
    ~PosixLoop() override;
    bool valid() const { return valid_; }

    TimePoint now() const override;
    std::int64_t wall_time() const override;
    TimerId add_timer(Millis delay, std::function<void()> fn) override;
    void cancel_timer(TimerId id) override;
    void post(std::function<void()> fn) override;
    void run() override;
    void quit() override;

    // Calls ready while fd is readable (read) or writable (write); both false: forgets fd.
    void watch(int fd, bool read, bool write, Ready ready);

private:
    void run_timers();
    void drain_wake();

    std::unique_ptr<Poller> poller_;
    bool valid_ = false;
    int wake_[2] = {-1, -1};
    std::atomic<bool> quit_{false};
    std::atomic<bool> woken_{false};
    std::mutex mutex_;
    std::deque<std::function<void()>> posted_;
    struct Watch {
        bool read = false;
        bool write = false;
        std::shared_ptr<Ready> ready;
    };
    std::map<int, Watch> watches_;
    struct Timer {
        TimePoint at;
        std::function<void()> fn;
    };
    std::map<TimerId, Timer> timers_;
    std::multimap<TimePoint, TimerId> order_;
    TimerId next_ = 1;
};

} // namespace swp::posix
