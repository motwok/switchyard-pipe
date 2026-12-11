// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/app.hpp"

#include "core/fault.hpp"
#include "engine_harness.hpp"
#include "version.hpp"

#include <cstdlib>

using namespace swp;
using namespace swp::fake;

namespace {

// Drives the fake loop until quit().
class DrivenLoop : public EventLoop {
public:
    explicit DrivenLoop(FakeLoop& f) : f_(f) {}
    TimePoint now() const override { return f_.now(); }
    std::int64_t wall_time() const override { return f_.wall_time(); }
    TimerId add_timer(Millis d, std::function<void()> fn) override { return f_.add_timer(d, std::move(fn)); }
    void cancel_timer(TimerId id) override { f_.cancel_timer(id); }
    void post(std::function<void()> fn) override { f_.post(std::move(fn)); }
    void run() override
    {
        for (int i = 0; i < 100000 && !quit_; ++i)
            f_.advance(Millis(100));
    }
    void quit() override { quit_ = true; }

private:
    FakeLoop& f_;
    bool quit_ = false;
};

struct Host : InstanceHost {
    Host(FakeLoop& f, World& world) : loop_(f), net(world, {"10.0.0.2"}), fpipes(f) {}
    EventLoop& loop() override { return loop_; }
    Network& network() override { return net; }
    PipeHost& pipes() override { return fpipes; }
    LogSink& sink() override { return capture; }
    std::optional<Status> serve_status(std::function<void(StreamPtr)> on_client) override
    {
        if (status_mode == 1)
            return std::nullopt;
        if (status_mode == 2)
            return Status(make_error("err_pipe_busy", {"status"}));
        status_client = std::move(on_client);
        return ok_status();
    }
    void close_status() override { status_closed = true; }
    void on_stop(std::function<void()> fn) override { stop = std::move(fn); }
    void ready() override { is_ready = true; }
    std::int64_t pid() const override { return 4711; }

    DrivenLoop loop_;
    FakeNetwork net;
    FakePipes fpipes;
    Capture capture;
    int status_mode = 0; // 0 ok, 1 none, 2 busy
    std::function<void(StreamPtr)> status_client;
    bool status_closed = false;
    std::function<void()> stop;
    bool is_ready = false;
};

struct Sys : System {
    explicit Sys(bool win = false) : win_(win) {}
    bool windows() const override { return win_; }
    const Translator& translator() const override { return tr; }
    void out(std::string_view t) override { stdout_ += t; }
    void err(std::string_view t) override { stderr_ += t; }
    ConfigEnv config_env() override { return test_env(win_); }
    Expected<std::string> read_config(const std::string& path) override
    {
        auto it = files.find(path);
        if (it == files.end())
            return make_error("err_file_read", {path, "missing"});
        if (it->second == "bad-rights")
            return make_error("err_cfg_file_mode", {path});
        return it->second;
    }
    Expected<std::string> read_status(const std::string& name) override
    {
        status_name = name;
        if (!status_doc)
            return make_error("err_status_none", {name});
        return *status_doc;
    }
    std::string service_config(const std::string& name) override { return "C:/cfg/" + name + ".conf"; }
    Status register_service(const std::string& name, const std::string& config) override
    {
        registered = name + "=" + config;
        return service_result;
    }
    Status unregister_service(const std::string& name) override
    {
        registered = "-" + name;
        return service_result;
    }
    int run(const std::string& name, bool console, const std::function<int(InstanceHost&)>& body) override
    {
        run_name = name;
        run_console = console;
        return host ? body(*host) : 7;
    }

    bool win_;
    Translator tr{false};
    std::string stdout_, stderr_;
    std::map<std::string, std::string> files;
    std::optional<std::string> status_doc;
    std::string status_name;
    std::string registered;
    Status service_result = ok_status();
    std::string run_name;
    bool run_console = false;
    InstanceHost* host = nullptr;
};

Expected<Command> parse(std::vector<std::string> a, bool windows = false)
{
    return parse_command(a, windows);
}

std::string version_line()
{
    return std::string("switchyard-pipe ") + switchyard_pipe::version_string + "\n";
}

} // namespace

TEST(Cli, Parse)
{
    EXPECT_EQ(parse({"--version"})->action, Action::version);
    EXPECT_EQ(parse({"--help"})->action, Action::help);
    EXPECT_EQ(parse({"-h"})->action, Action::help);
    EXPECT_EQ(parse({"--genkey"})->action, Action::genkey);
    EXPECT_EQ(parse({"a.conf"})->action, Action::service);
    EXPECT_EQ(parse({"a.conf"})->file, "a.conf");
    EXPECT_EQ(parse({"a.conf", "-c"})->action, Action::console);
    EXPECT_EQ(parse({"a.conf", "-t"})->action, Action::test);
    auto s = parse({"a.conf", "--json", "status"});
    EXPECT_EQ(s->action, Action::status);
    EXPECT_TRUE(s->json);
    auto r = parse({"--register-service", "site1"}, true);
    EXPECT_EQ(r->action, Action::register_service);
    EXPECT_EQ(r->name, "site1");
    EXPECT_EQ(parse({"--unregister-service", "site1"}, true)->action, Action::unregister_service);

    EXPECT_EQ(parse({}).error().id, "err_cli_missing_file");
    EXPECT_EQ(parse({"--version", "x"}).error(), make_error("err_cli_unknown", {"x"}));
    EXPECT_EQ(parse({"--register-service", "a"}).error().id, "err_cli_windows_only");
    EXPECT_EQ(parse({"--register-service"}, true).error().id, "err_cli_bad_name");
    EXPECT_EQ(parse({"--register-service", "a/b"}, true).error().id, "err_cli_bad_name");
    EXPECT_EQ(parse({"--register-service", "a", "b"}, true).error(), make_error("err_cli_unknown", {"b"}));
    EXPECT_EQ(parse({"-x"}).error().id, "err_cli_unknown");
    EXPECT_EQ(parse({"a.conf", "-x"}).error().id, "err_cli_unknown");
    EXPECT_EQ(parse({"a.conf", "-c", "-t"}).error().id, "err_cli_exclusive");
    EXPECT_EQ(parse({"a.conf", "-c", "-c"}).error().id, "err_cli_exclusive");
    EXPECT_EQ(parse({"a.conf", "--json"}).error(), make_error("err_cli_unknown", {"--json"}));
    EXPECT_EQ(parse({"a.conf", "status", "--json", "--json"}).error(), make_error("err_cli_unknown", {"--json"}));
}

TEST(Cli, Names)
{
    EXPECT_EQ(instance_name("/etc/switchyard-pipe/site1.conf"), "site1");
    EXPECT_EQ(instance_name("C:\\x\\site2.conf"), "site2");
    EXPECT_EQ(instance_name("plain"), "plain");
    General g;
    EXPECT_EQ(listen_text(g), "-");
    g.listen_port = 7000;
    EXPECT_EQ(listen_text(g), "*:7000");
    g.listen = {"10.0.0.1", "::1"};
    EXPECT_EQ(listen_text(g), "10.0.0.1:7000, [::1]:7000");
}

TEST(Cli, SimpleCommands)
{
    Sys sys;
    EXPECT_EQ(run_main({"--version"}, sys), 0);
    EXPECT_EQ(sys.stdout_, version_line());
    sys.stdout_.clear();
    EXPECT_EQ(run_main({"--help"}, sys), 0);
    EXPECT_TRUE(sys.stdout_.starts_with(version_line()));
    EXPECT_NE(sys.stdout_.find("--genkey"), std::string::npos);
    EXPECT_EQ(run_main({"-x"}, sys), 1);
    EXPECT_NE(sys.stderr_.find("--help"), std::string::npos);

    sys.stdout_.clear();
    EXPECT_EQ(run_main({"--genkey"}, sys), 0);
    auto priv = sys.stdout_.substr(12, 44);
    auto pub = sys.stdout_.substr(57 + 11, 44);
    EXPECT_TRUE(sys.stdout_.starts_with("PrivateKey: "));
    EXPECT_EQ(key_text(*crypto::public_from_private(*parse_key_text(priv))), pub);
    test::set_fault("rng");
    EXPECT_EQ(run_main({"--genkey"}, sys), 1);
    test::set_fault("");
}

TEST(Cli, ServiceRegistration)
{
    Keys s = new_keys(), c = new_keys();
    Sys sys(true);
    sys.files["C:/cfg/site1.conf"] = "[General]\nlisten_port = 7000\n[Server]\nprivate_key = " + s.priv +
                                     "\npublic_key = " + c.pub + "\npipe_name = db1\n";
    EXPECT_EQ(run_main({"--register-service", "site1"}, sys), 0);
    EXPECT_EQ(sys.registered, "site1=C:/cfg/site1.conf");
    EXPECT_NE(sys.stdout_.find("registered"), std::string::npos);
    EXPECT_EQ(run_main({"--register-service", "other"}, sys), 1); // no file
    EXPECT_NE(sys.stderr_.find("C:/cfg/other.conf"), std::string::npos);
    EXPECT_EQ(run_main({"--unregister-service", "site1"}, sys), 0);
    EXPECT_EQ(sys.registered, "-site1");
    sys.service_result = make_error("err_service_missing", {"site1"});
    EXPECT_EQ(run_main({"--unregister-service", "site1"}, sys), 1);
    EXPECT_NE(sys.stderr_.find("does not exist"), std::string::npos);
}

TEST(Cli, TestConfiguration)
{
    Keys s = new_keys(), c = new_keys();
    Sys sys;
    std::string good = "[General]\nlisten_port = 7000\nkeepalive_interval = 40\n[Server]\nprivate_key = " + s.priv +
                       "\npublic_key = " + c.pub + "\npipe_name = db1\n";
    sys.files["good.conf"] = good;
    sys.files["bad.conf"] = "[Nope]\n";
    sys.files["rights.conf"] = "bad-rights";
    EXPECT_EQ(run_main({"good.conf", "-t"}, sys), 0);
    EXPECT_NE(sys.stdout_.find("good.conf: the configuration is valid"), std::string::npos);
    EXPECT_NE(sys.stdout_.find("keepalive"), std::string::npos); // CFG-10 warning
    EXPECT_EQ(run_main({"bad.conf", "-t"}, sys), 1);
    EXPECT_NE(sys.stderr_.find("bad.conf:1: [Nope]:"), std::string::npos);
    EXPECT_EQ(run_main({"rights.conf", "-t"}, sys), 1);
    EXPECT_NE(sys.stderr_.find("(K-07)"), std::string::npos);
    EXPECT_EQ(run_main({"none.conf", "-t"}, sys), 1);
    EXPECT_NE(sys.stderr_.find("cannot read none.conf: missing\n"), std::string::npos);
}

TEST(Cli, Status)
{
    Sys sys;
    sys.files["/etc/x/site1.conf"] = "anything";
    std::string doc = R"({"version":"1.0.0","instance":"site1","pid":4711,"started":"2026-12-09T10:00:00Z",)"
                      R"("connections":{"active":1,"max":100},)"
                      R"("data":[{"section":"Client","pipe":"db1","peer_key":"K","peer_address":"203.0.113.5:1",)"
                      R"("state":"connected","bytes_sent":1,"bytes_received":2,"resumptions":0},{}],)"
                      R"("control":[{"host":"h:1","peer_address":"198.51.100.7:1","kind":"persistent",)"
                      R"("direction":"outbound","state":"connected"}]})";
    sys.status_doc = doc;
    EXPECT_EQ(run_main({"/etc/x/site1.conf", "status"}, sys), 0);
    EXPECT_EQ(sys.status_name, "site1");
    EXPECT_NE(sys.stdout_.find("instance site1, process 4711"), std::string::npos);
    EXPECT_NE(sys.stdout_.find("[Client] db1 with K at 203.0.113.5:1: connected, 1 bytes sent"), std::string::npos);
    EXPECT_NE(sys.stdout_.find("[-] - with - at -: -, - bytes sent"), std::string::npos);
    EXPECT_NE(sys.stdout_.find("outbound persistent h:1 at 198.51.100.7:1: connected"), std::string::npos);
    sys.stdout_.clear();
    EXPECT_EQ(run_main({"/etc/x/site1.conf", "status", "--json"}, sys), 0);
    EXPECT_EQ(sys.stdout_, doc + "\n");

    sys.stdout_.clear();
    sys.status_doc = R"({"version":"1","instance":"a","pid":1,"started":"s","connections":{"active":0,"max":1},)"
                     R"("data":[],"control":[]})";
    EXPECT_EQ(run_main({"/etc/x/site1.conf", "status"}, sys), 0);
    EXPECT_NE(sys.stdout_.find("Data connections:\n  none\nControl channels:\n  none\n"), std::string::npos);

    for (std::string bad : {"{", "{}",
                            R"({"version":"1","instance":"a","pid":1,"started":"s","connections":1,)"
                            R"("data":[],"control":[]})"}) {
        sys.status_doc = bad;
        EXPECT_EQ(run_main({"/etc/x/site1.conf", "status"}, sys), 1);
    }
    sys.status_doc.reset();
    sys.stderr_.clear();
    EXPECT_EQ(run_main({"/etc/x/site1.conf", "status"}, sys), 1);
    EXPECT_EQ(sys.stderr_, "no instance site1 answers\n");
    sys.stderr_.clear();
    EXPECT_EQ(run_main({"/etc/x/other.conf", "status"}, sys), 1);
    EXPECT_EQ(sys.stderr_, "cannot read /etc/x/other.conf: missing\n");
}

class Instance : public ::testing::Test {
protected:
    FakeLoop loop;
    World world{loop};
    Keys s = new_keys(), c = new_keys();
    Sys sys;
    Host host{loop, world};
    std::string conf = "[General]\nlisten_port = 7000\nlog_level = DEBUG\n[Server]\nprivate_key = " + s.priv +
                       "\npublic_key = " + c.pub + "\npipe_name = db1\n";
    void SetUp() override
    {
        sys.files["/etc/site1.conf"] = conf;
        sys.host = &host;
    }
    int run(const std::string& mode = "-c") { return run_main({"/etc/site1.conf", mode}, sys); }
};

TEST_F(Instance, RunsAndStops)
{
    App status;
    loop.add_timer(Millis(1000), [&] {
        auto pair = make_pair(loop);
        status.stream = std::move(pair.second);
        status.stream->start(&status);
        host.status_client(std::move(pair.first));
    });
    loop.add_timer(Millis(2000), [&] {
        host.stop();
        host.stop(); // repeated signals are ignored
    });
    EXPECT_EQ(run(), 0) << (host.capture.events.empty() ? "" : sys.tr.text(host.capture.events[0].text)) << sys.stderr_;
    EXPECT_EQ(sys.run_name, "site1");
    EXPECT_TRUE(sys.run_console);
    EXPECT_TRUE(host.is_ready);
    EXPECT_TRUE(host.status_closed);
    EXPECT_TRUE(status.ended);
    auto doc = Json::parse(status.text());
    ASSERT_TRUE(doc);
    EXPECT_EQ(*doc->get("instance")->string(), "site1");
    EXPECT_EQ(*doc->get("pid")->integer(), 4711);
    EXPECT_EQ(*doc->get("started")->string(), "2026-12-09T11:01:02Z");
    EXPECT_TRUE(status_text(*doc, sys.tr));
    auto* started = host.capture.last("started");
    ASSERT_TRUE(started);
    EXPECT_EQ(started->text.args,
              (std::vector<std::string>{switchyard_pipe::version_string, "/etc/site1.conf", "1", "*:7000"}));
    EXPECT_EQ(host.capture.count("stopped"), 1);
}

TEST_F(Instance, ServiceModeAndWarnings)
{
    sys.files["/etc/site1.conf"] = conf + "[ReverseClients]\nhost = unused.example:1\n";
    host.status_mode = 1;
    loop.add_timer(Millis(10), [&] { host.stop(); });
    EXPECT_EQ(run_main({"/etc/site1.conf"}, sys), 0);
    EXPECT_FALSE(sys.run_console);
    EXPECT_EQ(host.capture.count("config_warning"), 1);
    EXPECT_EQ(host.capture.count("status_unavailable"), 1);
}

TEST_F(Instance, StartFailures)
{
    sys.files["/etc/site1.conf"] = "[Nope]\n";
    EXPECT_EQ(run(), 1);
    EXPECT_EQ(host.capture.count("config_invalid"), 1);

    sys.files["/etc/site1.conf"] = conf;
    host.status_mode = 2;
    EXPECT_EQ(run(), 1);
    EXPECT_EQ(host.capture.last("listen_failed")->text.id, "err_pipe_busy");

    host.status_mode = 0;
    host.net.unbindable = {"0.0.0.0"};
    EXPECT_EQ(run(), 1);
    EXPECT_TRUE(host.status_closed);
    EXPECT_EQ(host.fpipes.close_all_calls, 1);

    sys.host = nullptr;
    EXPECT_EQ(run(), 7);
}

TEST_F(Instance, FixedBackoffForTests)
{
#ifdef _WIN32
    _putenv_s("SWITCHYARD_PIPE_TEST_BACKOFF_MS", "250");
#else
    setenv("SWITCHYARD_PIPE_TEST_BACKOFF_MS", "250", 1);
#endif
    sys.files["/etc/site1.conf"] = "[General]\nlog_level = DEBUG\n[Client]\nprivate_key = " + c.priv +
                                   "\npublic_key = " + s.pub +
                                   "\npipe_name = app1\nhost = srv.example:7000\n"
                                   "[ReverseClients]\nhost = srv.example:7000\n";
    loop.add_timer(Millis(5000), [&] { host.stop(); });
    EXPECT_EQ(run(), 0);
    auto* retry = host.capture.last("control_retry");
    ASSERT_TRUE(retry);
    EXPECT_EQ(retry->text.args.at(1), "0");
    EXPECT_GT(std::stoi(retry->text.args.at(0)), 3); // 250 ms each
#ifdef _WIN32
    _putenv_s("SWITCHYARD_PIPE_TEST_BACKOFF_MS", "");
#else
    unsetenv("SWITCHYARD_PIPE_TEST_BACKOFF_MS");
#endif
    Host second(loop, world);
    sys.host = &second;
    second.status_mode = 1;
    loop.add_timer(Millis(30000), [&] { second.stop(); });
    EXPECT_EQ(run(), 0);
    EXPECT_GE(second.capture.count("control_retry"), 1);
}
