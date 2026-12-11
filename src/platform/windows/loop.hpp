// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "core/runtime.hpp"
#include "platform/windows/win.hpp"

#include <atomic>
#include <deque>
#include <map>
#include <mutex>

namespace swp::win {

// One overlapped operation; done runs on the loop thread with the bytes and the Win32 error (0: success).
struct IoOp {
    OVERLAPPED ov{};
    HANDLE handle = nullptr;
    std::function<void(DWORD bytes, DWORD error)> done;
    // Ready for the next call; the caller sets done before.
    OVERLAPPED* start(HANDLE h)
    {
        ov = {};
        handle = h;
        return &ov;
    }
};

// Event loop on an I/O completion port (BLD-5).
class IocpLoop : public EventLoop {
public:
    IocpLoop();
    ~IocpLoop() override;
    // False if the port could not be created.
    bool valid() const { return port_ != nullptr; }

    TimePoint now() const override;
    std::int64_t wall_time() const override;
    TimerId add_timer(Millis delay, std::function<void()> fn) override;
    void cancel_timer(TimerId id) override;
    void post(std::function<void()> fn) override;
    void run() override;
    void quit() override;

    Status associate(HANDLE handle);
    // A failed call that will not complete through the port: done runs from the loop.
    void fail(IoOp& op, DWORD error);

private:
    void run_timers();
    void dispatch(const OVERLAPPED_ENTRY& e);

    HANDLE port_ = nullptr;
    std::atomic<bool> quit_{false};
    std::mutex mutex_;
    std::deque<std::function<void()>> posted_;
    struct Timer {
        TimePoint at;
        std::function<void()> fn;
    };
    std::map<TimerId, Timer> timers_;
    std::multimap<TimePoint, TimerId> order_;
    TimerId next_ = 1;
};

} // namespace swp::win
