// SPDX-License-Identifier: AGPL-3.0-or-later
#include "platform/posix/loop.hpp"

#include <sys/epoll.h>
#include <unistd.h>

namespace swp::posix {

namespace {

class EpollPoller : public Poller {
public:
    EpollPoller() : fd_(epoll_create1(EPOLL_CLOEXEC)) {}
    ~EpollPoller() override
    {
        if (fd_ >= 0)
            close(fd_);
    }
    bool valid() const override { return fd_ >= 0; }
    void set(int fd, bool read, bool write, bool was_read, bool was_write) override
    {
        if (read == was_read && write == was_write)
            return; // also: forgetting an unknown descriptor must not add it
        epoll_event e{};
        e.events = (read ? EPOLLIN : 0u) | (write ? EPOLLOUT : 0u);
        e.data.fd = fd;
        int op = !was_read && !was_write ? EPOLL_CTL_ADD : !read && !write ? EPOLL_CTL_DEL : EPOLL_CTL_MOD;
        epoll_ctl(fd_, op, fd, &e);
    }
    void wait(int timeout_ms, std::vector<PollEvent>& out) override
    {
        epoll_event events[64];
        int n = epoll_wait(fd_, events, 64, timeout_ms);
        for (int i = 0; i < n; ++i) {
            auto ev = events[i].events;
            bool failed = (ev & (EPOLLERR | EPOLLHUP)) != 0;
            out.push_back({events[i].data.fd, failed || (ev & EPOLLIN) != 0, failed || (ev & EPOLLOUT) != 0});
        }
    }

private:
    int fd_;
};

} // namespace

std::unique_ptr<Poller> make_poller()
{
    return std::make_unique<EpollPoller>();
}

} // namespace swp::posix
