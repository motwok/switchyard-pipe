// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "core/app.hpp"

#include <memory>
#include <optional>
#include <string>

namespace swp::posix {

// OS-specific parts (system_linux.cpp, system_macos.cpp).
bool german_language();                                              // L10N-3
std::optional<std::string> socket_dir_base(bool root);               // PIPE-5
std::unique_ptr<LogSink> make_service_sink(const std::string& name); // LOG-1
void notify_ready();                                                 // SVC-2

// PIPE-5: creates the directory or checks owner and mode.
Status ensure_socket_dir(const std::string& path);
// CFG-9: regular file, mode 0600 or 0400, owner the effective user or root.
Expected<std::string> read_config_file(const std::string& path);

class PosixSystem : public System {
public:
    PosixSystem();
    bool windows() const override { return false; }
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

    int run_with(LogSink& sink, const std::string& name, const std::function<int(InstanceHost&)>& body);

private:
    Translator translator_;
};

} // namespace swp::posix
