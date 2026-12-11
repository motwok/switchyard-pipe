// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "platform/windows/loop.hpp"

#include <vector>

namespace swp::win {

// Overlapped, not inheritable socket; INVALID_SOCKET on failure (error in WSAGetLastError).
SOCKET open_socket(int family, int protocol = IPPROTO_TCP);

// Addresses of a host name without duplicates (CON-1, CON-2).
std::vector<std::string> lookup(const std::string& host);

// Numeric address and port; false if address is not an IP address.
bool make_address(const std::string& address, std::uint16_t port, sockaddr_storage& out, int& length);

// Accepts connections on a listening socket (TCP or AF_UNIX) until stopped; owns the socket.
class Acceptor;
std::shared_ptr<Acceptor> start_accepting(IocpLoop& loop, SOCKET listener, int family,
                                          std::function<void(StreamPtr)> on_accept);
void stop_accepting(Acceptor& acceptor);

class WinNetwork : public Network {
public:
    explicit WinNetwork(IocpLoop& loop);
    ~WinNetwork() override;
    Status listen(const std::string& address, std::uint16_t port, std::function<void(StreamPtr)> on_accept) override;
    void stop_listening() override;
    std::vector<std::string> resolve_now(const std::string& host) override;
    void resolve(const std::string& host, std::function<void(std::vector<std::string>)> done) override;
    void connect(const std::string& address, std::uint16_t port, std::function<void(StreamPtr)> done) override;

    struct Pending;
    struct Shared;

private:
    IocpLoop& loop_;
    std::vector<std::shared_ptr<Acceptor>> listeners_;
    std::vector<std::weak_ptr<Pending>> pending_;
    std::shared_ptr<Shared> shared_;
};

} // namespace swp::win
