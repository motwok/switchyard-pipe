// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/app.hpp"

#include "core/backoff.hpp"
#include "core/crypto.hpp"
#include "core/engine.hpp"
#include "core/keys.hpp"
#include "version.hpp"

#include <array>
#include <cstdlib>
#include <cstring>

namespace swp {

namespace {

Expected<Command> only(Command c, const std::vector<std::string>& args, std::size_t count)
{
    if (args.size() > count)
        return make_error("err_cli_unknown", {args[count]});
    return c;
}

ConfigResult load_config(const std::string& file, System& system)
{
    auto text = system.read_config(file);
    if (text)
        return parse_config(*text, system.config_env());
    ConfigResult r;
    bool rights = text.error().id.starts_with("err_cfg_file_");
    r.errors.push_back({0, {}, {}, rights ? "K-07" : "", text.error()});
    return r;
}

LogEvent event(std::string name, Level level, std::vector<std::string> args)
{
    LogEvent e{std::move(name), level, {}, {}};
    e.text = make_error("msg_" + e.name, std::move(args));
    return e;
}

std::function<Millis(unsigned)> make_backoff()
{
#ifdef SWITCHYARD_PIPE_TEST_HOOKS
    if (const char* fixed = std::getenv("SWITCHYARD_PIPE_TEST_BACKOFF_MS")) { // TST-3
        Millis wait(std::strtoul(fixed, nullptr, 10));
        return [wait](unsigned) { return wait; };
    }
#endif
    return [](unsigned attempt) {
        std::array<std::uint8_t, 4> b{};
        crypto::random_bytes(b);
        std::uint32_t v = 0;
        std::memcpy(&v, b.data(), b.size());
        return backoff_delay(attempt, v / 4294967296.0);
    };
}

const std::string* text_of(const Json& o, std::string_view key)
{
    auto* v = o.get(key);
    return v ? v->string() : nullptr;
}

const std::int64_t* number_of(const Json& o, std::string_view key)
{
    auto* v = o.get(key);
    return v ? v->integer() : nullptr;
}

const Json::Array* array_of(const Json& o, std::string_view key)
{
    auto* v = o.get(key);
    return v ? v->array() : nullptr;
}

int report(System& system, const Status& s, const std::string& done, const std::string& name)
{
    const auto& tr = system.translator();
    if (!s) {
        system.err(tr.text(s.error()) + "\n");
        return 1;
    }
    system.out(tr.text(done, {name}) + "\n");
    return 0;
}

} // namespace

Expected<Command> parse_command(const std::vector<std::string>& args, bool windows)
{
    Command c;
    if (args.empty())
        return make_error("err_cli_missing_file");
    const auto& first = args[0];
    if (first == "--version") {
        c.action = Action::version;
        return only(c, args, 1);
    }
    if (first == "--help" || first == "-h")
        return only(c, args, 1);
    if (first == "--genkey") {
        c.action = Action::genkey;
        return only(c, args, 1);
    }
    if (first == "--register-service" || first == "--unregister-service") {
        if (!windows)
            return make_error("err_cli_windows_only", {first});
        c.action = first == "--register-service" ? Action::register_service : Action::unregister_service;
        c.name = args.size() > 1 ? args[1] : "";
        if (!is_simple_name(c.name, 64)) // SVC-8
            return make_error("err_cli_bad_name", {c.name});
        return only(c, args, 2);
    }
    if (first.starts_with("-"))
        return make_error("err_cli_unknown", {first});
    c.file = first;
    c.action = Action::service;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a == "--json" && !c.json) {
            c.json = true;
            continue;
        }
        Action next = a == "-c" ? Action::console : a == "-t" ? Action::test : Action::status;
        if (a != "-c" && a != "-t" && a != "status")
            return make_error("err_cli_unknown", {a});
        if (c.action != Action::service)
            return make_error("err_cli_exclusive");
        c.action = next;
    }
    if (c.json && c.action != Action::status)
        return make_error("err_cli_unknown", {"--json"});
    return c;
}

std::string instance_name(std::string_view file)
{
    auto slash = file.find_last_of("/\\");
    if (slash != std::string_view::npos)
        file.remove_prefix(slash + 1);
    if (file.ends_with(".conf"))
        file.remove_suffix(5);
    return std::string(file);
}

std::string listen_text(const General& general)
{
    if (!general.listen_port)
        return "-";
    auto port = std::to_string(*general.listen_port);
    if (general.listen.empty())
        return "*:" + port;
    std::string out;
    for (const auto& a : general.listen) {
        if (!out.empty())
            out += ", ";
        out += (a.find(':') != std::string::npos ? "[" + a + "]" : a) + ":" + port;
    }
    return out;
}

std::optional<std::string> status_text(const Json& d, const Translator& tr)
{
    auto* version = text_of(d, "version");
    auto* instance = text_of(d, "instance");
    auto* pid = number_of(d, "pid");
    auto* started = text_of(d, "started");
    auto* conns = d.get("connections");
    auto* active = conns ? number_of(*conns, "active") : nullptr;
    auto* max = conns ? number_of(*conns, "max") : nullptr;
    auto* data = array_of(d, "data");
    auto* control = array_of(d, "control");
    if (!version || !instance || !pid || !started || !active || !max || !data || !control)
        return std::nullopt;
    std::string out = tr.text("status_head", {*version, *instance, std::to_string(*pid), *started}) + "\n";
    out += tr.text("status_connections", {std::to_string(*active), std::to_string(*max)}) + "\n";
    out += tr.text("status_data") + "\n";
    for (const auto& c : *data) {
        std::vector<std::string> args;
        for (auto key : {"section", "pipe", "peer_key", "peer_address", "state"}) {
            auto* v = text_of(c, key);
            args.push_back(v ? *v : "-");
        }
        for (auto key : {"bytes_sent", "bytes_received", "resumptions"}) {
            auto* v = number_of(c, key);
            args.push_back(v ? std::to_string(*v) : "-");
        }
        out += "  " + tr.text("status_data_line", args) + "\n";
    }
    if (data->empty())
        out += "  " + tr.text("status_none") + "\n";
    out += tr.text("status_control") + "\n";
    for (const auto& c : *control) {
        std::vector<std::string> args;
        for (auto key : {"direction", "kind", "host", "peer_address", "state"}) {
            auto* v = text_of(c, key);
            args.push_back(v ? *v : "-");
        }
        out += "  " + tr.text("status_control_line", args) + "\n";
    }
    if (control->empty())
        out += "  " + tr.text("status_none") + "\n";
    return out;
}

int run_command(const Command& c, System& system)
{
    const auto& tr = system.translator();
    std::string head = std::string("switchyard-pipe ") + switchyard_pipe::version_string + "\n";
    if (c.action == Action::version) {
        system.out(head);
        return 0;
    }
    if (c.action == Action::help) {
        system.out(head + tr.text("cli_help") + "\n");
        return 0;
    }
    if (c.action == Action::genkey) { // KEY-3
        auto pair = crypto::generate_key_pair();
        if (!pair) {
            system.err(tr.text("err_genkey") + "\n");
            return 1;
        }
        system.out("PrivateKey: " + key_text(pair->private_key) + "\nPublicKey: " + key_text(pair->public_key) + "\n");
        return 0;
    }
    if (c.action == Action::unregister_service) // SVC-7
        return report(system, system.unregister_service(c.name), "cli_unregistered", c.name);
    auto file = c.action == Action::register_service ? system.service_config(c.name) : c.file;
    if (c.action == Action::service || c.action == Action::console)
        return system.run(instance_name(file), c.action == Action::console,
                          [&](InstanceHost& host) { return run_instance(file, system, host); });
    if (c.action == Action::status) {         // STAT-2, STAT-4
        auto read = system.read_config(file); // CFG-9
        auto doc = read ? system.read_status(instance_name(file)) : Expected<std::string>(read.error());
        auto json = doc ? Json::parse(*doc) : std::nullopt;
        auto text = json ? status_text(*json, tr) : std::nullopt;
        if (!text) {
            system.err((read ? tr.text("err_status_none", {instance_name(file)}) : tr.text(read.error())) + "\n");
            return 1;
        }
        system.out(c.json ? *doc + "\n" : *text);
        return 0;
    }
    auto r = load_config(file, system); // -t, SVC-6
    for (const auto& e : r.errors)
        system.err(format_issue(e, file, tr) + "\n");
    for (const auto& w : r.warnings)
        system.out(format_issue(w, file, tr) + "\n");
    if (!r.ok())
        return 1;
    if (c.action == Action::test) {
        system.out(tr.text("cli_config_valid", {file}) + "\n");
        return 0;
    }
    return report(system, system.register_service(c.name, file), "cli_registered", c.name);
}

int run_main(const std::vector<std::string>& args, System& system)
{
    auto c = parse_command(args, system.windows());
    if (c)
        return run_command(*c, system);
    const auto& tr = system.translator();
    system.err(tr.text(c.error()) + "\n" + tr.text("cli_hint") + "\n");
    return 1;
}

int run_instance(const std::string& file, System& system, InstanceHost& host)
{
    const auto& tr = system.translator();
    Logger log(host.sink(), tr);
    auto r = load_config(file, system);
    for (const auto& w : r.warnings)
        log.log(event("config_warning", Level::warn, {format_issue(w, file, tr)}));
    for (const auto& e : r.errors)
        log.log(event("config_invalid", Level::error, {format_issue(e, file, tr)}));
    if (!r.ok())
        return 1;
    log.set_level(r.config.general.log_level);
    Engine engine(r.config, {host.loop(), host.network(), host.pipes(), log, make_backoff()});
    auto started = host.loop().wall_time();
    auto name = instance_name(file);
    auto status = host.serve_status([&](StreamPtr client) { // STAT-2
        Json::Object doc{{"version", Json(switchyard_pipe::version_string)},
                         {"instance", Json(name)},
                         {"pid", Json(host.pid())},
                         {"started", Json(iso8601(started))}};
        for (auto& member : engine.status())
            doc.push_back(std::move(member));
        auto text = Json(std::move(doc)).dump();
        client->write({reinterpret_cast<const std::uint8_t*>(text.data()), text.size()});
        client->close();
    });
    if (!status)
        log.log(event("status_unavailable", Level::warn, {}));
    if (status && !*status) {
        LogEvent e = event("listen_failed", Level::error, {});
        e.text = status->error();
        log.log(e);
        return 1;
    }
    if (!engine.start()) { // logged by the engine
        host.close_status();
        host.pipes().close_all();
        host.network().stop_listening();
        return 1;
    }
    bool stopping = false;
    host.on_stop([&] {
        if (stopping)
            return;
        stopping = true;
        engine.stop([&] { host.loop().quit(); });
    });
    host.ready();
    log.log(event("started", Level::info,
                  {switchyard_pipe::version_string, file, std::to_string(r.config.sections.size()),
                   listen_text(r.config.general)}));
    host.loop().run();
    host.close_status();
    log.log(event("stopped", Level::info, {}));
    return 0;
}

} // namespace swp
