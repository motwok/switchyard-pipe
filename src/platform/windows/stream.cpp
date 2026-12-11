// SPDX-License-Identifier: AGPL-3.0-or-later
#include "platform/windows/stream.hpp"

#include <optional>
#include <vector>

namespace swp::win {

namespace {

constexpr DWORD read_size = 65536;

bool clean_end(DWORD error)
{
    return error == ERROR_BROKEN_PIPE || error == ERROR_HANDLE_EOF || error == ERROR_PIPE_NOT_CONNECTED;
}

struct Core : std::enable_shared_from_this<Core> {
    Core(IocpLoop& l, HANDLE h, HandleKind k, std::string p) : loop(l), handle(h), kind(k), peer(std::move(p)) {}

    IocpLoop& loop;
    HANDLE handle;
    HandleKind kind;
    std::string peer;
    Stream::Handler* handler = nullptr;
    IoOp rd, wr;
    std::vector<std::uint8_t> buf = std::vector<std::uint8_t>(read_size);
    Bytes partial;             // message larger than the buffer (ERROR_MORE_DATA)
    std::optional<Bytes> held; // read while paused
    bool started = false, paused = false, reading = false, writing = false, closing = false, closed = false;
    std::deque<Bytes> queue;
    std::size_t queued = 0;

    DWORD issue(IoOp& op, bool write, std::uint8_t* data, DWORD size)
    {
        if (kind == HandleKind::socket) {
            WSABUF b{size, reinterpret_cast<char*>(data)};
            DWORD flags = 0;
            auto s = reinterpret_cast<SOCKET>(handle);
            int r = write ? api().WSASend(s, &b, 1, nullptr, 0, op.start(handle), nullptr)
                          : api().WSARecv(s, &b, 1, nullptr, &flags, op.start(handle), nullptr);
            return r == 0 ? 0 : static_cast<DWORD>(WSAGetLastError());
        }
        BOOL ok = write ? api().WriteFile(handle, data, size, nullptr, op.start(handle))
                        : api().ReadFile(handle, data, size, nullptr, op.start(handle));
        return ok ? 0 : GetLastError();
    }

    void read()
    {
        if (!handler || !started || paused || reading)
            return;
        reading = true;
        auto self = shared_from_this();
        rd.done = [self](DWORD n, DWORD e) { self->on_read(n, e); };
        auto e = issue(rd, false, buf.data(), read_size);
        if (e != 0 && e != ERROR_IO_PENDING && e != ERROR_MORE_DATA)
            loop.fail(rd, e);
    }

    void on_read(DWORD n, DWORD e)
    {
        reading = false;
        if (!handler)
            return;
        if (e == ERROR_MORE_DATA) {
            partial.insert(partial.end(), buf.begin(), buf.begin() + n);
            return read();
        }
        if (e != 0 || (n == 0 && kind != HandleKind::message_pipe))
            return end(e != 0 && !clean_end(e));
        Bytes data(partial.begin(), partial.end());
        data.insert(data.end(), buf.begin(), buf.begin() + n);
        partial.clear();
        if (paused) {
            held = std::move(data);
            return;
        }
        handler->on_data(data);
        read();
    }

    void deliver_held()
    {
        if (!handler || paused || !held)
            return;
        auto data = std::move(*held);
        held.reset();
        handler->on_data(data);
        read();
    }

    void end(bool error)
    {
        auto* h = handler;
        handler = nullptr;
        h->on_end(error);
    }

    void flush()
    {
        if (writing || queue.empty() || closed)
            return;
        writing = true;
        auto self = shared_from_this();
        wr.done = [self](DWORD n, DWORD e) { self->on_write(n, e); };
        auto& b = queue.front();
        auto e = issue(wr, true, b.data(), static_cast<DWORD>(b.size()));
        if (e != 0 && e != ERROR_IO_PENDING)
            loop.fail(wr, e);
    }

    void on_write(DWORD n, DWORD e)
    {
        writing = false;
        if (closed)
            return;
        if (e != 0) {
            queue.clear();
            queued = 0;
            if (handler)
                return end(true);
            return finish_close();
        }
        queued -= n;
        queue.pop_front(); // overlapped writes complete in full
        if (!queue.empty())
            return flush();
        if (closing)
            return finish_close();
        if (handler)
            handler->on_drained();
    }

    void finish_close()
    {
        closed = true;
        if (kind == HandleKind::socket) {
            auto s = reinterpret_cast<SOCKET>(handle);
            shutdown(s, SD_SEND);
            closesocket(s);
        } else {
            CloseHandle(handle);
        }
    }

    void close()
    {
        handler = nullptr;
        if (closing)
            return;
        closing = true;
        if (!writing && queue.empty())
            finish_close();
    }

    void abort()
    {
        handler = nullptr;
        if (closed)
            return;
        closing = true;
        closed = true;
        queue.clear();
        if (kind == HandleKind::socket) {
            auto s = reinterpret_cast<SOCKET>(handle);
            linger l{1, 0};
            setsockopt(s, SOL_SOCKET, SO_LINGER, reinterpret_cast<const char*>(&l), sizeof l);
            closesocket(s);
        } else {
            DisconnectNamedPipe(handle);
            CloseHandle(handle);
        }
    }
};

class WinStream : public Stream {
public:
    explicit WinStream(std::shared_ptr<Core> c) : c_(std::move(c)) {}
    ~WinStream() override
    {
        if (!c_->closing)
            c_->abort();
    }
    void start(Handler* handler) override
    {
        c_->handler = handler;
        c_->started = true;
        c_->read();
    }
    void pause(bool paused) override
    {
        c_->paused = paused;
        if (paused)
            return;
        if (!c_->held)
            return c_->read();
        auto core = c_;
        c_->loop.post([core] { core->deliver_held(); });
    }
    void write(ByteView data) override
    {
        if (c_->closing)
            return;
        c_->queue.emplace_back(data.begin(), data.end());
        c_->queued += data.size();
        c_->flush();
    }
    std::size_t queued() const override { return c_->queued; }
    void close() override { c_->close(); }
    void abort() override { c_->abort(); }
    std::string peer() const override { return c_->peer; }

private:
    std::shared_ptr<Core> c_;
};

} // namespace

StreamPtr make_stream(IocpLoop& loop, HANDLE handle, HandleKind kind, std::string peer)
{
    return std::make_unique<WinStream>(std::make_shared<Core>(loop, handle, kind, std::move(peer)));
}

std::string address_text(const sockaddr* address)
{
    char text[INET6_ADDRSTRLEN] = {};
    bool v6 = address->sa_family == AF_INET6;
    const void* raw = v6 ? static_cast<const void*>(&reinterpret_cast<const sockaddr_in6*>(address)->sin6_addr)
                         : static_cast<const void*>(&reinterpret_cast<const sockaddr_in*>(address)->sin_addr);
    inet_ntop(address->sa_family, raw, text, sizeof text);
    auto port = ntohs(v6 ? reinterpret_cast<const sockaddr_in6*>(address)->sin6_port
                         : reinterpret_cast<const sockaddr_in*>(address)->sin_port);
    return (v6 ? "[" + std::string(text) + "]" : std::string(text)) + ":" + std::to_string(port);
}

} // namespace swp::win
