// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "core/config.hpp"
#include "core/crypto.hpp"
#include "core/engine.hpp"
#include "core/keys.hpp"
#include "core/link.hpp"
#include "core/tls.hpp"
#include "fake_runtime.hpp"

#include <gtest/gtest.h>

#include <algorithm>

namespace swp::fake {

struct Keys {
    std::string priv;
    std::string pub;
    Key32 key{};
};

inline Keys new_keys()
{
    auto p = crypto::generate_key_pair();
    return {key_text(p->private_key), key_text(p->public_key), p->public_key};
}

struct Capture : LogSink {
    std::vector<LogEvent> events;
    void write(const LogEvent& e, const std::string&) override { events.push_back(e); }
    int count(std::string_view name) const
    {
        return static_cast<int>(
            std::count_if(events.begin(), events.end(), [&](const LogEvent& e) { return e.name == name; }));
    }
    const LogEvent* last(std::string_view name) const
    {
        for (auto it = events.rbegin(); it != events.rend(); ++it)
            if (it->name == name)
                return &*it;
        return nullptr;
    }
};

inline ConfigEnv test_env(bool windows = false)
{
    ConfigEnv env;
    env.windows = windows;
    env.socket_dir = "/run/switchyard-pipe";
    env.resolve = [](const std::string& l) { return std::vector<std::string>{l}; };
    env.impersonation_allowed = [](const std::string&) { return true; };
    return env;
}

struct Node {
    Node(FakeLoop& loop, World& world, const std::string& conf, std::vector<std::string> addresses,
         bool windows = false)
        : net(world, std::move(addresses)), pipes(loop), translator(false), logger(sink, translator, Level::debug)
    {
        auto r = parse_config(conf, test_env(windows));
        EXPECT_TRUE(r.ok()) << (r.errors.empty()
                                    ? ""
                                    : r.errors[0].message.id + " line " + std::to_string(r.errors[0].line));
        config = r.config;
        engine = std::make_unique<Engine>(config, EngineDeps{loop, net, pipes, logger, [this](unsigned n) {
                                                                 attempts.push_back(n);
                                                                 return Millis(1000);
                                                             }});
    }

    Status start() { return engine->start(); }

    std::string state(std::size_t i = 0) const
    {
        auto st = Json(engine->status());
        const auto* data = st.get("data")->array();
        return i < data->size() ? *data->at(i).get("state")->string() : "";
    }
    std::size_t data_count() const { return Json(engine->status()).get("data")->array()->size(); }
    std::string dump() const
    {
        std::string out;
        for (const auto& e : sink.events)
            out += format_fields(e) + " " + (e.text.args.empty() ? "" : e.text.args[0]) + "\n";
        return out;
    }
    std::size_t control_count() const { return Json(engine->status()).get("control")->array()->size(); }

    FakeNetwork net;
    FakePipes pipes;
    Capture sink;
    Translator translator;
    Logger logger;
    Config config;
    std::unique_ptr<Engine> engine;
    std::vector<unsigned> attempts;
};

// A hand-driven peer speaking the protocol through Link (protocol errors, odd answers).
struct RawPeer : Link::Owner, Link::Acceptor {
    RawPeer(FakeLoop& l, World& w) : loop(l), world(w) {}
    FakeLoop& loop;
    World& world;
    std::shared_ptr<Link> link;
    std::vector<std::shared_ptr<Link>> accepted;
    std::vector<Frame> frames;
    std::optional<PrefaceReply> reply;
    std::optional<Preface> preface;
    std::optional<Link::End> end;
    std::string detail;
    std::function<void(RawPeer&, Link&, const Preface&)> answer;
    std::vector<TlsIdentity> identities;
    bool any_identity = false;
    std::function<void(StreamPtr)> on_accept;

    static TlsIdentity identity(const Keys& k) { return *make_identity(*parse_key_text(k.priv)); }

    Link::Timing timing() const { return {loop.now() + std::chrono::seconds(60), Millis(15000), Millis(60000)}; }

    // Connects to an instance like an outbound peer.
    void connect(const std::string& address, std::uint16_t port, const TlsIdentity& own, const Key32& expected,
                 const Preface& p)
    {
        auto it = world.listeners.find({address, port});
        ASSERT_NE(it, world.listeners.end());
        auto pair = make_pair(loop, address + ":" + std::to_string(port), "10.9.9.9:40000");
        world.wires.push_back(pair.first->wire());
        auto* fn = it->second;
        loop.post([fn, s = std::shared_ptr<End>(std::move(pair.second))] { (*fn)(StreamPtr(new Share(s))); });
        link = Link::outbound(loop, std::move(pair.first), own, expected, p, timing(), this);
    }

    // Accepts connections of an instance at address:port.
    void listen(const std::string& address, std::uint16_t port)
    {
        on_accept = [this](StreamPtr s) {
            auto select = [this](const std::string& sni) -> const TlsIdentity* {
                if (any_identity)
                    return &identities[0];
                for (const auto& id : identities)
                    if (id.fingerprint == sni)
                        return &id;
                return nullptr;
            };
            accepted.push_back(Link::inbound(loop, std::move(s), select, timing(), this));
            link = accepted.back();
        };
        world.listeners[{address, port}] = &on_accept;
    }

    void send(FrameType t, const Bytes& payload = {}) { link->send(t, payload); }
    bool got(FrameType t) const
    {
        return std::any_of(frames.begin(), frames.end(), [t](const Frame& f) { return f.type == t; });
    }
    const Frame* first(FrameType t) const
    {
        for (const auto& f : frames)
            if (f.type == t)
                return &f;
        return nullptr;
    }

    bool link_authenticate(Link&, std::string&) override { return true; }
    void link_preface(Link& l, const Preface& p) override
    {
        preface = p;
        if (answer)
            return answer(*this, l, p);
        PrefaceReply r;
        r.kind = p.kind;
        if (p.kind == ChannelKind::data && p.resume)
            r.received = 0;
        l.reply(r, this);
    }
    void link_failed(Link&, Link::End e, const std::string& d) override
    {
        end = e;
        detail = d;
    }
    void link_reply(Link&, const PrefaceReply& r) override { reply = r; }
    void link_frame(Link&, const Frame& f) override { frames.push_back(f); }
    void link_end(Link&, Link::End e, const std::string& d) override
    {
        end = e;
        detail = d;
    }
    void link_drained(Link&) override {}

private:
    struct Share : Stream {
        explicit Share(std::shared_ptr<End> e) : end(std::move(e)) {}
        std::shared_ptr<End> end;
        void start(Handler* h) override { end->start(h); }
        void pause(bool p) override { end->pause(p); }
        void write(ByteView d) override { end->write(d); }
        std::size_t queued() const override { return end->queued(); }
        void close() override { end->close(); }
        void abort() override { end->abort(); }
        std::string peer() const override { return end->peer(); }
    };
};

inline std::string pipe_path(const std::string& name)
{
    return "/run/switchyard-pipe/" + name + ".sock";
}

} // namespace swp::fake
