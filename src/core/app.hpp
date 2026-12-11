// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

// Command line (CLI) and the life of an instance (SVC-2 .. SVC-4) on top of the system interfaces.

#include "core/config.hpp"
#include "core/error.hpp"
#include "core/json.hpp"
#include "core/log.hpp"
#include "core/message.hpp"
#include "core/runtime.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace swp {

enum class Action : std::uint8_t {
    service,
    console,
    test,
    status,
    genkey,
    register_service,
    unregister_service,
    version,
    help
};

struct Command {
    Action action = Action::help;
    std::string file;
    bool json = false;
    std::string name; // --register-service, --unregister-service
};

// CLI-1, CLI-2; args without the program name.
Expected<Command> parse_command(const std::vector<std::string>& args, bool windows);

// File name without directory and ".conf" (D-01).
std::string instance_name(std::string_view file);

// "started" arguments: listen addresses with port, or "-" without listen_port.
std::string listen_text(const General& general);

// Human-readable status (STAT-2); nullopt if the document is not a status document.
std::optional<std::string> status_text(const Json& document, const Translator& translator);

// The platform objects of a running instance.
class InstanceHost {
public:
    virtual ~InstanceHost() = default;
    virtual EventLoop& loop() = 0;
    virtual Network& network() = 0;
    virtual PipeHost& pipes() = 0;
    virtual LogSink& sink() = 0;
    // STAT-1: every client gets one document. nullopt: there is no socket directory (status_unavailable).
    virtual std::optional<Status> serve_status(std::function<void(StreamPtr)> on_client) = 0;
    virtual void close_status() = 0;
    // fn runs on the loop thread on SIGTERM, SIGINT, Ctrl+C or service stop (SVC-4).
    virtual void on_stop(std::function<void()> fn) = 0;
    // SVC-2.
    virtual void ready() = 0;
    virtual std::int64_t pid() const = 0;
};

class System {
public:
    virtual ~System() = default;
    virtual bool windows() const = 0;
    virtual const Translator& translator() const = 0;
    virtual void out(std::string_view text) = 0;
    virtual void err(std::string_view text) = 0;
    virtual ConfigEnv config_env() = 0;
    // Reads the file after the check of CFG-9; errors are K-07 issues or err_file_read.
    virtual Expected<std::string> read_config(const std::string& path) = 0;
    // The document of the running instance (STAT-2).
    virtual Expected<std::string> read_status(const std::string& name) = 0;
    // %ProgramData%\switchyard-pipe\Config\<name>.conf (SVC-1).
    virtual std::string service_config(const std::string& name) = 0;
    virtual Status register_service(const std::string& name, const std::string& config) = 0;
    virtual Status unregister_service(const std::string& name) = 0;
    // Runs body with the platform objects: as a service (CLI-4) or in the foreground (console).
    virtual int run(const std::string& name, bool console, const std::function<int(InstanceHost&)>& body) = 0;
};

// Main entry after the arguments are split.
int run_command(const Command& command, System& system);
// Parses args (without the program name) and runs them; CLI-2 errors end with a hint to --help.
int run_main(const std::vector<std::string>& args, System& system);

// The instance itself (SVC-2 .. SVC-4): config, engine, status endpoint and shutdown.
int run_instance(const std::string& file, System& system, InstanceHost& host);

} // namespace swp
