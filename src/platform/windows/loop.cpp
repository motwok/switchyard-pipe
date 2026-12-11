// SPDX-License-Identifier: AGPL-3.0-or-later
#include "platform/windows/loop.hpp"

#include <algorithm>
#include <ctime>

namespace swp::win {

namespace {

constexpr ULONG_PTR key_wake = 1;
constexpr ULONG_PTR key_io = 2;

} // namespace

IocpLoop::IocpLoop() : port_(api().CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 1)) {}

IocpLoop::~IocpLoop()
{
    if (port_)
        CloseHandle(port_);
}

TimePoint IocpLoop::now() const
{
    return std::chrono::steady_clock::now();
}

std::int64_t IocpLoop::wall_time() const
{
    return static_cast<std::int64_t>(std::time(nullptr));
}

Loop::TimerId IocpLoop::add_timer(Millis delay, std::function<void()> fn)
{
    auto id = next_++;
    auto at = now() + delay;
    timers_[id] = {at, std::move(fn)};
    order_.emplace(at, id);
    return id;
}

void IocpLoop::cancel_timer(TimerId id)
{
    auto it = timers_.find(id);
    if (it == timers_.end())
        return;
    auto range = order_.equal_range(it->second.at);
    order_.erase(std::find_if(range.first, range.second, [id](const auto& o) { return o.second == id; }));
    timers_.erase(it);
}

void IocpLoop::post(std::function<void()> fn)
{
    {
        std::lock_guard lock(mutex_);
        posted_.push_back(std::move(fn));
    }
    PostQueuedCompletionStatus(port_, 0, key_wake, nullptr);
}

void IocpLoop::quit()
{
    quit_ = true;
    PostQueuedCompletionStatus(port_, 0, key_wake, nullptr);
}

Status IocpLoop::associate(HANDLE handle)
{
    if (!api().CreateIoCompletionPort(handle, port_, key_io, 0))
        return system_error("CreateIoCompletionPort", GetLastError());
    return ok_status();
}

void IocpLoop::fail(IoOp& op, DWORD error)
{
    auto done = std::move(op.done);
    post([done, error] { done(0, error); });
}

void IocpLoop::run_timers()
{
    while (!quit_ && !order_.empty() && order_.begin()->first <= now()) {
        auto id = order_.begin()->second;
        order_.erase(order_.begin());
        auto fn = std::move(timers_[id].fn);
        timers_.erase(id);
        fn();
    }
}

void IocpLoop::dispatch(const OVERLAPPED_ENTRY& e)
{
    if (e.lpCompletionKey == key_io) {
        auto* op = CONTAINING_RECORD(e.lpOverlapped, IoOp, ov);
        DWORD bytes = 0;
        DWORD error = GetOverlappedResult(op->handle, &op->ov, &bytes, FALSE) ? 0 : GetLastError();
        auto done = std::move(op->done); // keeps the owner alive while it runs
        done(bytes, error);
        return;
    }
    std::deque<std::function<void()>> work;
    {
        std::lock_guard lock(mutex_);
        work.swap(posted_);
    }
    for (auto& fn : work)
        fn();
}

void IocpLoop::run()
{
    OVERLAPPED_ENTRY entries[64];
    while (!quit_) {
        run_timers();
        DWORD wait = INFINITE;
        if (!order_.empty()) {
            auto left = std::chrono::ceil<Millis>(order_.begin()->first - now()).count();
            wait = static_cast<DWORD>(std::max<long long>(left, 0));
        }
        ULONG n = 0;
        if (quit_ || !api().GetQueuedCompletionStatusEx(port_, entries, 64, &n, wait, FALSE))
            continue; // timeout
        for (ULONG i = 0; i < n; ++i)
            dispatch(entries[i]);
    }
    quit_ = false;
}

} // namespace swp::win
