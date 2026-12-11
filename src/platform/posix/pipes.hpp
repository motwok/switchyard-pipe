// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "platform/posix/net.hpp"

#include <map>
#include <optional>
#include <vector>

namespace swp::posix {

struct Credentials {
    uid_t uid;
    gid_t gid;
};

// "UID:GID" (IMP-1).
std::optional<Credentials> parse_credentials(const std::string& text);
// IMP-3: root may use any account, others only their own.
bool may_impersonate(const std::string& user);

// A user or group by name or number (PIPE-3).
std::optional<uid_t> find_user(const std::string& name);
std::optional<gid_t> find_group(const std::string& name);

// A listening Unix socket (PIPE-2, PIPE-3, STAT-1); the file is removed by stop.
struct UnixServer {
    std::shared_ptr<Acceptor> acceptor;
    std::string path;
    void stop();
};
Expected<UnixServer> serve_unix(PosixLoop& loop, const std::string& path, mode_t mode, std::optional<uid_t> owner,
                                std::optional<gid_t> group, std::function<void(StreamPtr)> on_client);

// Blocking connect to a Unix socket; -1 on failure.
int connect_unix(const std::string& path);

class PosixPipes : public PipeHost {
public:
    explicit PosixPipes(PosixLoop& loop);
    ~PosixPipes() override;
    Status prepare(const Section& section) override;
    Status serve(const Section& section, std::function<void(StreamPtr)> on_client) override;
    void open(const Section& section, Millis timeout, std::function<void(StreamPtr)> done) override;
    void close_all() override;

    struct Shared;

private:
    PosixLoop& loop_;
    std::shared_ptr<Shared> shared_;
    std::vector<UnixServer> servers_;
    std::map<std::string, Credentials> accounts_;
};

} // namespace swp::posix
