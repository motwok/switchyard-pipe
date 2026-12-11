// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "core/app.hpp"
#include "platform/windows/win.hpp"

namespace swp::win {

// CFG-9 for Windows: owner and DACL only for SYSTEM, the Administrators and the process account.
Status check_file_rights(const std::string& path);

// L10N-3.
bool german_ui(bool service);

// Windows 10 1803 / Server 2019 (build 17134) and later have AF_UNIX (K-08).
bool has_unix_sockets();

// LOG-1: Windows event log, source switchyard-pipe.
class EventLogSink : public LogSink {
public:
    EventLogSink();
    ~EventLogSink() override;
    void write(const LogEvent& event, const std::string& text) override;

private:
    HANDLE source_;
};

class WinSystem : public System {
public:
    WinSystem();
    bool windows() const override { return true; }
    const Translator& translator() const override { return translator_; }
    void out(std::string_view text) override;
    void err(std::string_view text) override;
    ConfigEnv config_env() override;
    Expected<std::string> read_config(const std::string& path) override;
    Expected<std::string> read_status(const std::string& name) override;
    std::string service_config(const std::string& name) override;
    Status register_service(const std::string& name, const std::string& config) override;
    Status unregister_service(const std::string& name) override;
    int run(const std::string& name, bool console, const std::function<int(InstanceHost&)>& body) override;

    // Runs an instance with the given sink; stop requests come through the returned trigger.
    int run_with(LogSink& sink, const std::function<void(std::function<void()>)>& install_stop,
                 const std::function<void()>& ready, const std::string& name,
                 const std::function<int(InstanceHost&)>& body);

private:
    Translator translator_;
};

// \\.\pipe\switchyard-pipe-<name>-status (STAT-1).
std::string status_pipe(const std::string& name);

} // namespace swp::win
