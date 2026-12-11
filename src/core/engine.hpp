// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

// The instance: control channels (CTL), data connections (DAT), resumption (RES), status (STAT) and
// shutdown (SVC-4) on top of the runtime interfaces.

#include "core/config.hpp"
#include "core/json.hpp"
#include "core/log.hpp"
#include "core/runtime.hpp"

#include <functional>
#include <memory>

namespace swp {

struct EngineDeps {
    Loop& loop;
    Network& network;
    PipeHost& pipes;
    Logger& log;
    // Wait before attempt n (CTL-4, RES-4).
    std::function<Millis(unsigned attempt)> backoff;
};

class Engine {
public:
    Engine(const Config& config, EngineDeps deps);
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // Certificates, pipes, listeners and persistent control channels (SVC-2); logs what fails.
    Status start();
    // SVC-4; done runs once everything is closed, at the latest after shutdown_timeout.
    void stop(std::function<void()> done);
    // "connections", "data" and "control" of STAT-3.
    Json::Object status() const;

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

} // namespace swp
