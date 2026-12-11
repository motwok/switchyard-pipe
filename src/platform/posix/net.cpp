// SPDX-License-Identifier: AGPL-3.0-or-later
#include "platform/posix/net.hpp"

#include "platform/posix/api.hpp"
#include "platform/posix/stream.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>

#include <algorithm>
#include <cerrno>
#include <thread>

namespace swp::posix {

std::vector<std::string> lookup(const std::string& host)
{
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* list = nullptr;
    std::vector<std::string> out;
    if (api().getaddrinfo(host.c_str(), nullptr, &hints, &list) != 0)
        return out;
    for (auto* a = list; a; a = a->ai_next) {
        auto text = address_text(a->ai_addr);
        text = text.substr(0, text.rfind(':'));
        if (text.front() == '[')
            text = text.substr(1, text.size() - 2);
        if (std::find(out.begin(), out.end(), text) == out.end())
            out.push_back(text);
    }
    freeaddrinfo(list);
    return out;
}

bool make_address(const std::string& address, std::uint16_t port, sockaddr_storage& out, socklen_t& length)
{
    out = {};
    auto* v4 = reinterpret_cast<sockaddr_in*>(&out);
    auto* v6 = reinterpret_cast<sockaddr_in6*>(&out);
    if (inet_pton(AF_INET, address.c_str(), &v4->sin_addr) == 1) {
        v4->sin_family = AF_INET;
        v4->sin_port = htons(port);
        length = sizeof(sockaddr_in);
        return true;
    }
    if (inet_pton(AF_INET6, address.c_str(), &v6->sin6_addr) == 1) {
        v6->sin6_family = AF_INET6;
        v6->sin6_port = htons(port);
        length = sizeof(sockaddr_in6);
        return true;
    }
    return false;
}

class Acceptor : public std::enable_shared_from_this<Acceptor> {
public:
    Acceptor(PosixLoop& loop, int fd, bool tcp, std::function<void(StreamPtr)> on_accept)
        : loop_(loop), fd_(fd), tcp_(tcp), on_accept_(std::move(on_accept))
    {
    }

    void arm()
    {
        auto self = shared_from_this();
        loop_.watch(fd_, true, false, [self](bool, bool) { self->accept(); });
    }

    void stop() // once
    {
        stopped_ = true;
        loop_.watch(fd_, false, false, nullptr);
        ::close(fd_);
    }

private:
    void accept()
    {
        sockaddr_storage a{};
        socklen_t len = sizeof a;
        int s = api().accept(fd_, reinterpret_cast<sockaddr*>(&a), &len);
        if (s < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR || errno == ECONNABORTED))
            return;
        if (s < 0) { // e.g. out of descriptors: wait a moment
            loop_.watch(fd_, false, false, nullptr);
            std::weak_ptr<Acceptor> weak = shared_from_this();
            loop_.add_timer(Millis(100), [weak] {
                if (auto self = weak.lock(); self && !self->stopped_)
                    self->arm();
            });
            return;
        }
        prepare_fd(s);
        on_accept_(make_stream(loop_, s, tcp_ ? address_text(reinterpret_cast<sockaddr*>(&a)) : ""));
    }

    PosixLoop& loop_;
    int fd_;
    bool tcp_;
    std::function<void(StreamPtr)> on_accept_;
    bool stopped_ = false;
};

std::shared_ptr<Acceptor> start_accepting(PosixLoop& loop, int fd, bool tcp, std::function<void(StreamPtr)> on_accept)
{
    auto a = std::make_shared<Acceptor>(loop, fd, tcp, std::move(on_accept));
    a->arm();
    return a;
}

void stop_accepting(Acceptor& acceptor)
{
    acceptor.stop();
}

struct PosixNetwork::Shared {
    std::mutex mutex;
    PosixLoop* loop = nullptr;
};

PosixNetwork::PosixNetwork(PosixLoop& loop)
    : loop_(loop), pending_(std::make_shared<std::map<int, bool>>()), shared_(std::make_shared<Shared>())
{
    shared_->loop = &loop;
}

PosixNetwork::~PosixNetwork()
{
    stop_listening();
    for (const auto& [fd, unused] : *pending_) {
        loop_.watch(fd, false, false, nullptr);
        ::close(fd);
    }
    std::lock_guard lock(shared_->mutex);
    shared_->loop = nullptr;
}

Status PosixNetwork::listen(const std::string& address, std::uint16_t port, std::function<void(StreamPtr)> on_accept)
{
    sockaddr_storage a{};
    socklen_t len = 0;
    std::string where =
        (address.find(':') != std::string::npos ? "[" + address + "]" : address) + ":" + std::to_string(port);
    if (!make_address(address, port, a, len))
        return make_error("err_net_bind", {where, error_text(EINVAL)});
    int s = api().socket(a.ss_family, SOCK_STREAM, 0);
    if (s < 0 && errno == EAFNOSUPPORT)
        return make_error("err_net_no_ipv6");
    if (s < 0)
        return make_error("err_net_bind", {where, error_text(errno)});
    prepare_fd(s);
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    if (a.ss_family == AF_INET6)
        setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, &on, sizeof on);
    if (api().bind(s, reinterpret_cast<sockaddr*>(&a), len) != 0 || api().listen(s, SOMAXCONN) != 0) {
        int e = errno;
        ::close(s);
        return make_error("err_net_bind", {where, error_text(e)});
    }
    listeners_.push_back(start_accepting(loop_, s, true, std::move(on_accept)));
    return ok_status();
}

void PosixNetwork::stop_listening()
{
    for (const auto& l : listeners_)
        l->stop();
    listeners_.clear();
}

std::vector<std::string> PosixNetwork::resolve_now(const std::string& host)
{
    return lookup(host);
}

void PosixNetwork::resolve(const std::string& host, std::function<void(std::vector<std::string>)> done)
{
    std::thread([shared = shared_, host, done = std::move(done)] {
        auto addresses = lookup(host);
        std::lock_guard lock(shared->mutex);
        if (shared->loop)
            shared->loop->post([done, addresses] { done(addresses); });
    }).detach();
}

void PosixNetwork::connect(const std::string& address, std::uint16_t port, std::function<void(StreamPtr)> done)
{
    auto fail = [this, done] { loop_.post([done] { done(nullptr); }); };
    sockaddr_storage a{};
    socklen_t len = 0;
    if (!make_address(address, port, a, len))
        return fail();
    int s = api().socket(a.ss_family, SOCK_STREAM, 0);
    if (s < 0)
        return fail();
    prepare_fd(s);
    if (api().connect(s, reinterpret_cast<sockaddr*>(&a), len) != 0 && errno != EINPROGRESS) {
        ::close(s);
        return fail();
    }
    std::string peer = address.find(':') != std::string::npos ? "[" + address + "]:" + std::to_string(port)
                                                              : address + ":" + std::to_string(port);
    (*pending_)[s] = true;
    auto* loop = &loop_;
    auto pending = pending_;
    loop_.watch(s, false, true, [loop, pending, s, peer, done](bool, bool) {
        loop->watch(s, false, false, nullptr);
        pending->erase(s);
        int error = 0;
        socklen_t n = sizeof error;
        getsockopt(s, SOL_SOCKET, SO_ERROR, &error, &n);
        if (error == 0)
            return done(make_stream(*loop, s, peer));
        ::close(s);
        done(nullptr);
    });
}

} // namespace swp::posix
