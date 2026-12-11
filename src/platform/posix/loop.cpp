// SPDX-License-Identifier: AGPL-3.0-or-later
#include "platform/posix/loop.hpp"

#include "platform/posix/api.hpp"

#include <algorithm>
#include <ctime>

namespace swp::posix {

PosixLoop::PosixLoop() : poller_(make_poller())
{
    valid_ = poller_->valid() && api().pipe(wake_) == 0;
    if (!valid_)
        return;
    prepare_fd(wake_[0]);
    prepare_fd(wake_[1]);
    watch(wake_[0], true, false, [this](bool, bool) { drain_wake(); });
}

PosixLoop::~PosixLoop()
{
    for (int fd : wake_)
        if (fd >= 0)
            close(fd);
}

TimePoint PosixLoop::now() const
{
    return std::chrono::steady_clock::now();
}

std::int64_t PosixLoop::wall_time() const
{
    return static_cast<std::int64_t>(std::time(nullptr));
}

Loop::TimerId PosixLoop::add_timer(Millis delay, std::function<void()> fn)
{
    auto id = next_++;
    auto at = now() + delay;
    timers_[id] = {at, std::move(fn)};
    order_.emplace(at, id);
    return id;
}

void PosixLoop::cancel_timer(TimerId id)
{
    auto it = timers_.find(id);
    if (it == timers_.end())
        return;
    auto range = order_.equal_range(it->second.at);
    order_.erase(std::find_if(range.first, range.second, [id](const auto& o) { return o.second == id; }));
    timers_.erase(it);
}

void PosixLoop::post(std::function<void()> fn)
{
    {
        std::lock_guard lock(mutex_);
        posted_.push_back(std::move(fn));
    }
    if (!woken_.exchange(true)) {
        char c = 0;
        [[maybe_unused]] auto n = ::write(wake_[1], &c, 1);
    }
}

void PosixLoop::quit()
{
    quit_ = true;
    post([] {});
}

void PosixLoop::drain_wake()
{
    char buffer[64];
    while (::read(wake_[0], buffer, sizeof buffer) > 0) {
    }
    woken_ = false;
    std::deque<std::function<void()>> work;
    {
        std::lock_guard lock(mutex_);
        work.swap(posted_);
    }
    for (auto& fn : work)
        fn();
}

void PosixLoop::watch(int fd, bool read, bool write, Ready ready)
{
    auto& w = watches_[fd];
    poller_->set(fd, read, write, w.read, w.write);
    if (!read && !write) {
        watches_.erase(fd);
        return;
    }
    w.read = read;
    w.write = write;
    w.ready = std::make_shared<Ready>(std::move(ready));
}

void PosixLoop::run_timers()
{
    while (!quit_ && !order_.empty() && order_.begin()->first <= now()) {
        auto id = order_.begin()->second;
        order_.erase(order_.begin());
        auto fn = std::move(timers_[id].fn);
        timers_.erase(id);
        fn();
    }
}

void PosixLoop::run()
{
    std::vector<PollEvent> events;
    while (!quit_) {
        run_timers();
        int wait = -1;
        if (!order_.empty()) {
            auto left = std::chrono::ceil<Millis>(order_.begin()->first - now()).count();
            wait = static_cast<int>(std::clamp<long long>(left, 0, 1 << 30));
        }
        if (quit_)
            break;
        events.clear();
        poller_->wait(wait, events);
        for (const auto& e : events) {
            auto it = watches_.find(e.fd);
            if (it == watches_.end())
                continue;                  // forgotten by an earlier callback
            auto ready = it->second.ready; // keeps the owner alive while it runs
            (*ready)(e.read, e.write);
        }
    }
    quit_ = false;
}

} // namespace swp::posix
