// SPDX-License-Identifier: AGPL-3.0-or-later
#include "platform/posix/stream.hpp"

#include "platform/posix/api.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>

#include <cerrno>

namespace swp::posix {

namespace {

constexpr std::size_t read_size = 65536;

struct Core : std::enable_shared_from_this<Core> {
    Core(PosixLoop& l, int f, std::string p) : loop(l), fd(f), peer(std::move(p)) {}

    PosixLoop& loop;
    int fd;
    std::string peer;
    Stream::Handler* handler = nullptr;
    bool started = false, paused = false, closing = false, closed = false;
    std::deque<Bytes> queue;
    std::size_t offset = 0; // of queue.front()
    std::size_t queued = 0;

    void update()
    {
        if (closed)
            return;
        bool read = handler && started && !paused;
        bool write = !queue.empty();
        auto self = shared_from_this();
        loop.watch(fd, read, write, [self](bool r, bool w) { self->ready(r, w); });
    }

    void ready(bool readable, bool writable)
    {
        auto self = shared_from_this();
        if (writable)
            flush();
        if (readable && handler && !paused)
            receive();
        update();
    }

    void receive()
    {
        std::uint8_t buffer[read_size];
        auto n = api().recv(fd, buffer, sizeof buffer, 0);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
            return;
        if (n <= 0)
            return end(n < 0);
        handler->on_data(ByteView(buffer, static_cast<std::size_t>(n)));
    }

    void flush()
    {
        while (!queue.empty()) {
            auto& b = queue.front();
            auto n = api().send(fd, b.data() + offset, b.size() - offset, send_flags());
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
                return;
            if (n < 0) {
                queue.clear();
                queued = 0;
                return handler ? end(true) : finish_close();
            }
            offset += static_cast<std::size_t>(n);
            queued -= static_cast<std::size_t>(n);
            if (offset < b.size())
                return;
            queue.pop_front();
            offset = 0;
        }
        if (closing)
            return finish_close();
        if (handler)
            handler->on_drained();
    }

    void end(bool error)
    {
        auto* h = handler;
        handler = nullptr;
        h->on_end(error);
    }

    void finish_close()
    {
        loop.watch(fd, false, false, nullptr);
        shutdown(fd, SHUT_WR);
        ::close(fd);
        closed = true;
    }

    void close()
    {
        handler = nullptr;
        if (closing)
            return;
        closing = true;
        if (queue.empty())
            return finish_close();
        update();
    }

    void abort()
    {
        handler = nullptr;
        if (closed)
            return;
        closing = true;
        queue.clear();
        linger l{1, 0};
        setsockopt(fd, SOL_SOCKET, SO_LINGER, &l, sizeof l);
        loop.watch(fd, false, false, nullptr);
        ::close(fd);
        closed = true;
    }
};

class PosixStream : public Stream {
public:
    explicit PosixStream(std::shared_ptr<Core> c) : c_(std::move(c)) {}
    ~PosixStream() override
    {
        if (!c_->closing)
            c_->abort();
    }
    void start(Handler* handler) override
    {
        c_->handler = handler;
        c_->started = true;
        c_->update();
    }
    void pause(bool paused) override
    {
        c_->paused = paused;
        c_->update();
    }
    void write(ByteView data) override
    {
        if (c_->closing)
            return;
        c_->queue.emplace_back(data.begin(), data.end());
        c_->queued += data.size();
        c_->update();
    }
    std::size_t queued() const override { return c_->queued; }
    void close() override { c_->close(); }
    void abort() override { c_->abort(); }
    std::string peer() const override { return c_->peer; }

private:
    std::shared_ptr<Core> c_;
};

} // namespace

StreamPtr make_stream(PosixLoop& loop, int fd, std::string peer)
{
    return std::make_unique<PosixStream>(std::make_shared<Core>(loop, fd, std::move(peer)));
}

std::string address_text(const sockaddr* address)
{
    char text[INET6_ADDRSTRLEN] = {};
    bool v6 = address->sa_family == AF_INET6;
    const auto* in4 = reinterpret_cast<const sockaddr_in*>(address);
    const auto* in6 = reinterpret_cast<const sockaddr_in6*>(address);
    inet_ntop(address->sa_family, v6 ? static_cast<const void*>(&in6->sin6_addr) : &in4->sin_addr, text, sizeof text);
    auto port = ntohs(v6 ? in6->sin6_port : in4->sin_port);
    return (v6 ? "[" + std::string(text) + "]" : std::string(text)) + ":" + std::to_string(port);
}

} // namespace swp::posix
