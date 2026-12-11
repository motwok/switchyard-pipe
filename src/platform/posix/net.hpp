// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "platform/posix/loop.hpp"

#include <sys/socket.h>

#include <vector>

namespace swp::posix {

// Addresses of a host name without duplicates (CON-1, CON-2).
std::vector<std::string> lookup(const std::string& host);

// Numeric address and port; false if address is not an IP address.
bool make_address(const std::string& address, std::uint16_t port, sockaddr_storage& out, socklen_t& length);

// Accepts connections on a listening socket until stopped; owns the socket.
class Acceptor;
std::shared_ptr<Acceptor> start_accepting(PosixLoop& loop, int fd, bool tcp, std::function<void(StreamPtr)> on_accept);
void stop_accepting(Acceptor& acceptor);

class PosixNetwork : public Network {
public:
    explicit PosixNetwork(PosixLoop& loop);
    ~PosixNetwork() override;
    Status listen(const std::string& address, std::uint16_t port, std::function<void(StreamPtr)> on_accept) override;
    void stop_listening() override;
    std::vector<std::string> resolve_now(const std::string& host) override;
    void resolve(const std::string& host, std::function<void(std::vector<std::string>)> done) override;
    void connect(const std::string& address, std::uint16_t port, std::function<void(StreamPtr)> done) override;

    struct Shared;

private:
    PosixLoop& loop_;
    std::vector<std::shared_ptr<Acceptor>> listeners_;
    std::shared_ptr<std::map<int, bool>> pending_; // connecting sockets
    std::shared_ptr<Shared> shared_;
};

} // namespace swp::posix
