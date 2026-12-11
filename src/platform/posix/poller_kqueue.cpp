// SPDX-License-Identifier: AGPL-3.0-or-later
#include "platform/posix/loop.hpp"

#include <sys/event.h>
#include <unistd.h>

namespace swp::posix {

namespace {

class KqueuePoller : public Poller {
public:
    KqueuePoller() : fd_(kqueue()) {}
    ~KqueuePoller() override
    {
        if (fd_ >= 0)
            close(fd_);
    }
    bool valid() const override { return fd_ >= 0; }
    void set(int fd, bool read, bool write, bool was_read, bool was_write) override
    {
        struct kevent changes[2];
        int n = 0;
        if (read != was_read)
            EV_SET(&changes[n++], fd, EVFILT_READ, read ? EV_ADD : EV_DELETE, 0, 0, nullptr);
        if (write != was_write)
            EV_SET(&changes[n++], fd, EVFILT_WRITE, write ? EV_ADD : EV_DELETE, 0, 0, nullptr);
        kevent(fd_, changes, n, nullptr, 0, nullptr);
    }
    void wait(int timeout_ms, std::vector<PollEvent>& out) override
    {
        struct kevent events[64];
        timespec ts{timeout_ms / 1000, (timeout_ms % 1000) * 1000000L};
        int n = kevent(fd_, nullptr, 0, events, 64, timeout_ms < 0 ? nullptr : &ts);
        for (int i = 0; i < n; ++i) {
            bool read = events[i].filter == EVFILT_READ;
            out.push_back({static_cast<int>(events[i].ident), read, !read});
        }
    }

private:
    int fd_;
};

} // namespace

std::unique_ptr<Poller> make_poller()
{
    return std::make_unique<KqueuePoller>();
}

} // namespace swp::posix
