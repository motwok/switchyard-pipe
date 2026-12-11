// SPDX-License-Identifier: AGPL-3.0-or-later
#include "platform/windows/net.hpp"

#include "platform/windows/stream.hpp"

#include <algorithm>
#include <mutex>
#include <thread>

namespace swp::win {

namespace {

constexpr DWORD address_space = sizeof(sockaddr_storage) + 16;

} // namespace

std::vector<std::string> lookup(const std::string& host)
{
    ADDRINFOW hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    ADDRINFOW* list = nullptr;
    std::vector<std::string> out;
    if (api().GetAddrInfoW(wide(host).c_str(), nullptr, &hints, &list) != 0)
        return out;
    for (auto* a = list; a; a = a->ai_next) {
        auto text = address_text(a->ai_addr);
        text = text.substr(0, text.rfind(':'));
        if (text.front() == '[')
            text = text.substr(1, text.size() - 2);
        if (std::find(out.begin(), out.end(), text) == out.end())
            out.push_back(text);
    }
    FreeAddrInfoW(list);
    return out;
}

SOCKET open_socket(int family, int protocol)
{
    SOCKET s = api().WSASocketW(family, SOCK_STREAM, protocol, nullptr, 0, WSA_FLAG_OVERLAPPED);
    if (s != INVALID_SOCKET)
        SetHandleInformation(reinterpret_cast<HANDLE>(s), HANDLE_FLAG_INHERIT, 0);
    return s;
}

bool make_address(const std::string& address, std::uint16_t port, sockaddr_storage& out, int& length)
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
    Acceptor(IocpLoop& loop, SOCKET listener, int family, std::function<void(StreamPtr)> on_accept)
        : loop_(loop), listener_(listener), family_(family), on_accept_(std::move(on_accept))
    {
    }

    void post()
    {
        next_ = open_socket(family_, family_ == AF_UNIX ? 0 : IPPROTO_TCP);
        auto self = shared_from_this();
        op_.done = [self](DWORD, DWORD e) { self->accepted(e); };
        DWORD n = 0;
        auto h = reinterpret_cast<HANDLE>(listener_);
        if (next_ == INVALID_SOCKET)
            return loop_.fail(op_, static_cast<DWORD>(WSAGetLastError()));
        if (!api().AcceptEx(listener_, next_, buffer_, 0, address_space, address_space, &n, op_.start(h)) &&
            WSAGetLastError() != ERROR_IO_PENDING)
            loop_.fail(op_, static_cast<DWORD>(WSAGetLastError()));
    }

    void stop() // once
    {
        stopped_ = true;
        closesocket(listener_);
    }

private:
    void accepted(DWORD e)
    {
        SOCKET s = std::exchange(next_, INVALID_SOCKET);
        bool ok = !stopped_ && e == 0 &&
                  setsockopt(s, SOL_SOCKET, SO_UPDATE_ACCEPT_CONTEXT, reinterpret_cast<const char*>(&listener_),
                             sizeof listener_) == 0 &&
                  loop_.associate(reinterpret_cast<HANDLE>(s));
        if (!ok && s != INVALID_SOCKET)
            closesocket(s);
        if (stopped_)
            return;
        if (ok) {
            std::string peer;
            sockaddr_storage a{};
            int len = sizeof a;
            if (family_ != AF_UNIX && getpeername(s, reinterpret_cast<sockaddr*>(&a), &len) == 0)
                peer = address_text(reinterpret_cast<sockaddr*>(&a));
            on_accept_(make_stream(loop_, reinterpret_cast<HANDLE>(s), HandleKind::socket, peer));
            if (!stopped_)
                post();
            return;
        }
        std::weak_ptr<Acceptor> weak = shared_from_this();
        loop_.add_timer(Millis(100), [weak] { // e.g. out of sockets
            if (auto self = weak.lock(); self && !self->stopped_)
                self->post();
        });
    }

    IocpLoop& loop_;
    SOCKET listener_;
    int family_;
    std::function<void(StreamPtr)> on_accept_;
    IoOp op_;
    SOCKET next_ = INVALID_SOCKET;
    char buffer_[2 * address_space] = {};
    bool stopped_ = false;
};

std::shared_ptr<Acceptor> start_accepting(IocpLoop& loop, SOCKET listener, int family,
                                          std::function<void(StreamPtr)> on_accept)
{
    auto a = std::make_shared<Acceptor>(loop, listener, family, std::move(on_accept));
    a->post();
    return a;
}

void stop_accepting(Acceptor& acceptor)
{
    acceptor.stop();
}

struct WinNetwork::Pending {
    IoOp op;
    SOCKET socket = INVALID_SOCKET;
    bool cancelled = false;
};

struct WinNetwork::Shared {
    std::mutex mutex;
    IocpLoop* loop = nullptr;
};

WinNetwork::WinNetwork(IocpLoop& loop) : loop_(loop), shared_(std::make_shared<Shared>())
{
    init_winsock();
    shared_->loop = &loop;
}

WinNetwork::~WinNetwork()
{
    stop_listening();
    for (const auto& weak : pending_)
        if (auto p = weak.lock(); p && !p->cancelled) {
            p->cancelled = true;
            closesocket(p->socket);
        }
    std::lock_guard lock(shared_->mutex);
    shared_->loop = nullptr;
}

Status WinNetwork::listen(const std::string& address, std::uint16_t port, std::function<void(StreamPtr)> on_accept)
{
    sockaddr_storage a{};
    int len = 0;
    std::string where =
        (address.find(':') != std::string::npos ? "[" + address + "]" : address) + ":" + std::to_string(port);
    if (!make_address(address, port, a, len))
        return make_error("err_net_bind", {where, error_text(WSAEINVAL)});
    SOCKET s = open_socket(a.ss_family);
    if (s == INVALID_SOCKET && WSAGetLastError() == WSAEAFNOSUPPORT)
        return make_error("err_net_no_ipv6");
    if (s == INVALID_SOCKET)
        return make_error("err_net_bind", {where, error_text(static_cast<DWORD>(WSAGetLastError()))});
    BOOL on = TRUE;
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&on), sizeof on);
    if (a.ss_family == AF_INET6)
        setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&on), sizeof on);
    if (api().bind(s, reinterpret_cast<sockaddr*>(&a), len) != 0 || api().listen(s, SOMAXCONN) != 0) {
        auto e = static_cast<DWORD>(WSAGetLastError());
        closesocket(s);
        return make_error("err_net_bind", {where, error_text(e)});
    }
    if (auto st = loop_.associate(reinterpret_cast<HANDLE>(s)); !st) {
        closesocket(s);
        return st;
    }
    listeners_.push_back(start_accepting(loop_, s, a.ss_family, std::move(on_accept)));
    return ok_status();
}

void WinNetwork::stop_listening()
{
    for (const auto& l : listeners_)
        l->stop();
    listeners_.clear();
}

std::vector<std::string> WinNetwork::resolve_now(const std::string& host)
{
    return lookup(host);
}

void WinNetwork::resolve(const std::string& host, std::function<void(std::vector<std::string>)> done)
{
    std::thread([shared = shared_, host, done = std::move(done)] {
        auto addresses = lookup(host);
        std::lock_guard lock(shared->mutex);
        if (shared->loop)
            shared->loop->post([done, addresses] { done(addresses); });
    }).detach();
}

void WinNetwork::connect(const std::string& address, std::uint16_t port, std::function<void(StreamPtr)> done)
{
    auto fail = [this, done] { loop_.post([done] { done(nullptr); }); };
    sockaddr_storage a{};
    int len = 0;
    if (!make_address(address, port, a, len))
        return fail();
    SOCKET s = open_socket(a.ss_family);
    if (s == INVALID_SOCKET)
        return fail();
    sockaddr_storage any{};
    any.ss_family = a.ss_family;
    if (api().bind(s, reinterpret_cast<sockaddr*>(&any), len) != 0 || !loop_.associate(reinterpret_cast<HANDLE>(s))) {
        closesocket(s);
        return fail();
    }
    auto p = std::make_shared<Pending>();
    p->socket = s;
    std::erase_if(pending_, [](const std::weak_ptr<Pending>& w) { return w.expired(); });
    pending_.push_back(p);
    std::string peer = address.find(':') != std::string::npos ? "[" + address + "]:" + std::to_string(port)
                                                              : address + ":" + std::to_string(port);
    auto* loop = &loop_;
    p->op.done = [p, done, peer, loop](DWORD, DWORD e) {
        if (p->cancelled)
            return;
        p->cancelled = true;
        if (e == 0 && setsockopt(p->socket, SOL_SOCKET, SO_UPDATE_CONNECT_CONTEXT, nullptr, 0) == 0)
            return done(make_stream(*loop, reinterpret_cast<HANDLE>(p->socket), HandleKind::socket, peer));
        closesocket(p->socket);
        done(nullptr);
    };
    if (!api().ConnectEx(s, reinterpret_cast<sockaddr*>(&a), len, nullptr, 0, nullptr,
                         p->op.start(reinterpret_cast<HANDLE>(s))) &&
        WSAGetLastError() != ERROR_IO_PENDING)
        loop_.fail(p->op, static_cast<DWORD>(WSAGetLastError()));
}

} // namespace swp::win
