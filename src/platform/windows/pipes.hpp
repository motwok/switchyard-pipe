// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "platform/windows/loop.hpp"
#include "platform/windows/net.hpp"

#include <map>
#include <vector>

namespace swp::win {

// Security descriptor in SDDL for a [Client] pipe (PIPE-3, PIPE-4); named_pipe adds SYSTEM, the
// Administrators and FILE_CREATE_PIPE_INSTANCE for the process account.
Expected<std::wstring> pipe_sddl(unsigned mode, const std::string& owner, const std::string& group, bool named_pipe);

// Waiting instances of one Named Pipe (PIPE-2, PIPE-4); every connected client goes to on_client.
class PipeServer;
Expected<std::shared_ptr<PipeServer>> serve_named_pipe(IocpLoop& loop, const std::string& path,
                                                       const std::wstring& sddl, bool message,
                                                       std::function<void(StreamPtr)> on_client);
void stop_pipe_server(PipeServer& server);

// S4U logon without a password (IMP-4); nullptr for the own account.
Expected<std::shared_ptr<void>> logon_token(const std::string& user);
// IMP-3.
bool may_impersonate(const std::string& user);

class WinPipes : public PipeHost {
public:
    explicit WinPipes(IocpLoop& loop);
    ~WinPipes() override;
    Status prepare(const Section& section) override;
    Status serve(const Section& section, std::function<void(StreamPtr)> on_client) override;
    void open(const Section& section, Millis timeout, std::function<void(StreamPtr)> done) override;
    void close_all() override;

    struct Shared;

private:
    IocpLoop& loop_;
    std::shared_ptr<Shared> shared_;
    std::vector<std::shared_ptr<PipeServer>> servers_;
    std::vector<std::shared_ptr<Acceptor>> sockets_;
    std::vector<std::string> files_;
    std::map<std::string, std::shared_ptr<void>> tokens_;
};

// Reads the status document of a running instance (STAT-2).
Expected<std::string> read_status_pipe(const std::string& path);

} // namespace swp::win
