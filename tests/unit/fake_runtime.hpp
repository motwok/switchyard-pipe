// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

// In-memory loop, network and pipes for the engine tests (BLD-6).

#include "core/runtime.hpp"

#include <deque>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace swp::fake {

class FakeLoop : public Loop {
public:
    TimePoint now() const override { return now_; }
    std::int64_t wall_time() const override
    {
        return 1796810462 + std::chrono::duration_cast<std::chrono::seconds>(now_ - TimePoint{}).count();
    }
    TimerId add_timer(Millis delay, std::function<void()> fn) override
    {
        auto id = next_++;
        timers_[id] = {now_ + delay, std::move(fn)};
        return id;
    }
    void cancel_timer(TimerId id) override { timers_.erase(id); }
    void post(std::function<void()> fn) override { posted_.push_back(std::move(fn)); }

    // Runs posted work and due timers.
    void run()
    {
        for (;;) {
            if (!posted_.empty()) {
                auto fn = std::move(posted_.front());
                posted_.pop_front();
                fn();
                continue;
            }
            auto due = earliest();
            if (due == timers_.end() || due->second.at > now_)
                return;
            auto fn = std::move(due->second.fn);
            timers_.erase(due);
            fn();
        }
    }

    // Moves the clock forward, firing timers on the way.
    void advance(Millis d)
    {
        auto target = now_ + d;
        for (;;) {
            run();
            auto due = earliest();
            if (due == timers_.end() || due->second.at > target)
                break;
            now_ = due->second.at;
        }
        now_ = target;
        run();
    }

    std::size_t timers() const { return timers_.size(); }

private:
    struct Timer {
        TimePoint at;
        std::function<void()> fn;
    };
    std::map<TimerId, Timer>::iterator earliest()
    {
        auto best = timers_.end();
        for (auto it = timers_.begin(); it != timers_.end(); ++it)
            if (best == timers_.end() || it->second.at < best->second.at)
                best = it;
        return best;
    }

    TimePoint now_{std::chrono::hours(1)};
    TimerId next_ = 1;
    std::map<TimerId, Timer> timers_;
    std::deque<std::function<void()>> posted_;
};

// Both ends of a connection; each write is one on_data on the other side.
struct Wire {
    struct Side {
        Stream::Handler* handler = nullptr;
        bool started = false;
        bool paused = false;
        bool done = false; // closed, aborted or destroyed: no more callbacks
        std::deque<Bytes> inbox;
        bool eof = false;
        bool error = false;
        bool ended = false;
        bool scheduled = false;
        std::string peer;
    };
    FakeLoop& loop;
    Side side[2];
    bool stalled = false; // nothing is delivered (keepalive tests)
    explicit Wire(FakeLoop& l) : loop(l) {}

    std::size_t queued_to(int i) const
    {
        std::size_t n = 0;
        for (const auto& b : side[i].inbox)
            n += b.size();
        return n;
    }

    static void schedule(const std::shared_ptr<Wire>& w, int i)
    {
        if (w->side[i].scheduled)
            return;
        w->side[i].scheduled = true;
        w->loop.post([w, i] { deliver(w, i); });
    }

    static void deliver(const std::shared_ptr<Wire>& w, int i)
    {
        auto& s = w->side[i];
        s.scheduled = false;
        bool delivered = false;
        while (!w->stalled && !s.done && s.started && !s.paused && !s.inbox.empty()) {
            auto b = std::move(s.inbox.front());
            s.inbox.pop_front();
            delivered = true;
            s.handler->on_data(b);
        }
        auto& o = w->side[1 - i];
        if (delivered && s.inbox.empty() && !o.done && o.started)
            o.handler->on_drained();
        if (!w->stalled && !s.done && s.started && s.inbox.empty() && s.eof && !s.ended) {
            s.ended = true;
            s.handler->on_end(s.error);
        }
    }

    // Only side i notices the break.
    static void half_cut(const std::shared_ptr<Wire>& w, int i)
    {
        w->side[i].inbox.clear();
        w->side[i].eof = true;
        w->side[i].error = true;
        w->side[1 - i].done = true;
        schedule(w, i);
    }

    // Breaks the connection: both sides get on_end(true).
    static void cut(const std::shared_ptr<Wire>& w)
    {
        for (int i = 0; i < 2; ++i) {
            w->side[i].inbox.clear();
            w->side[i].eof = true;
            w->side[i].error = true;
            schedule(w, i);
        }
    }
};

class End : public Stream {
public:
    End(std::shared_ptr<Wire> w, int i) : w_(std::move(w)), i_(i) {}
    ~End() override
    {
        if (!me().done)
            abort();
    }
    void start(Handler* h) override
    {
        me().handler = h;
        me().started = true;
        Wire::schedule(w_, i_);
    }
    void pause(bool p) override
    {
        me().paused = p;
        if (!p)
            Wire::schedule(w_, i_);
    }
    void write(ByteView data) override
    {
        if (me().done || other().eof)
            return;
        other().inbox.emplace_back(data.begin(), data.end());
        Wire::schedule(w_, 1 - i_);
    }
    std::size_t queued() const override { return w_->queued_to(1 - i_); }
    void close() override
    {
        if (me().done)
            return;
        me().done = true;
        other().eof = true;
        Wire::schedule(w_, 1 - i_);
    }
    void abort() override
    {
        if (me().done)
            return;
        me().done = true;
        other().inbox.clear();
        other().eof = true;
        other().error = true;
        Wire::schedule(w_, 1 - i_);
    }
    std::string peer() const override { return me().peer; }
    const std::shared_ptr<Wire>& wire() const { return w_; }

private:
    Wire::Side& me() const { return w_->side[i_]; }
    Wire::Side& other() const { return w_->side[1 - i_]; }
    std::shared_ptr<Wire> w_;
    int i_;
};

inline std::pair<std::unique_ptr<End>, std::unique_ptr<End>> make_pair(FakeLoop& loop, std::string peer_of_a = {},
                                                                       std::string peer_of_b = {})
{
    auto w = std::make_shared<Wire>(loop);
    w->side[0].peer = std::move(peer_of_a);
    w->side[1].peer = std::move(peer_of_b);
    return {std::make_unique<End>(w, 0), std::make_unique<End>(w, 1)};
}

// Shared by all instances of a test: listeners, DNS and all connections.
struct World {
    explicit World(FakeLoop& l) : loop(l) {}
    FakeLoop& loop;
    std::map<std::pair<std::string, std::uint16_t>, std::function<void(StreamPtr)>*> listeners;
    std::map<std::string, std::vector<std::string>> dns;
    std::set<std::string> blackhole;    // connects never finish
    std::set<std::string> refuse;       // connects fail
    std::map<std::string, Millis> slow; // connects finish late
    std::vector<std::weak_ptr<Wire>> wires;

    void cut_all()
    {
        for (const auto& w : wires)
            if (auto p = w.lock())
                Wire::cut(p);
    }
};

class FakeNetwork : public Network {
public:
    FakeNetwork(World& world, std::vector<std::string> addresses) : world_(world), addresses_(std::move(addresses)) {}
    ~FakeNetwork() override { stop_listening(); }

    bool ipv6 = true;
    std::set<std::string> unbindable;

    Status listen(const std::string& address, std::uint16_t port, std::function<void(StreamPtr)> on_accept) override
    {
        if (address == "::" && !ipv6)
            return make_error("err_net_no_ipv6");
        if (unbindable.contains(address))
            return make_error("err_net_bind", {address});
        auto fn = std::make_unique<std::function<void(StreamPtr)>>(std::move(on_accept));
        for (const auto& a : addresses_) {
            bool v6 = a.find(':') != std::string::npos;
            if (address == a || (address == "0.0.0.0" && !v6) || (address == "::" && v6))
                world_.listeners[{a, port}] = fn.get();
        }
        handlers_.push_back(std::move(fn));
        return ok_status();
    }
    void stop_listening() override
    {
        for (auto it = world_.listeners.begin(); it != world_.listeners.end();) {
            bool mine = false;
            for (const auto& h : handlers_)
                mine = mine || it->second == h.get();
            it = mine ? world_.listeners.erase(it) : std::next(it);
        }
        handlers_.clear();
    }
    std::vector<std::string> resolve_now(const std::string& host) override { return lookup(host); }
    void resolve(const std::string& host, std::function<void(std::vector<std::string>)> done) override
    {
        world_.loop.post([done, addresses = lookup(host)] { done(addresses); });
    }
    void connect(const std::string& address, std::uint16_t port, std::function<void(StreamPtr)> done) override
    {
        ++connects;
        if (world_.blackhole.contains(address))
            return;
        auto it = world_.listeners.find({address, port});
        if (it == world_.listeners.end() || world_.refuse.contains(address)) {
            world_.loop.post([done] { done(nullptr); });
            return;
        }
        bool v6 = address.find(':') != std::string::npos;
        std::string local;
        for (const auto& a : addresses_)
            if ((a.find(':') != std::string::npos) == v6 && local.empty())
                local = a;
        auto pair = make_pair(world_.loop, address + ":" + std::to_string(port), local + ":40000");
        world_.wires.push_back(pair.first->wire());
        auto* accept = it->second;
        world_.loop.post([accept, server = std::shared_ptr<End>(std::move(pair.second))]() mutable {
            (*accept)(std::make_unique<Forward>(server));
        });
        auto finish = [done, client = std::shared_ptr<End>(std::move(pair.first))]() mutable {
            done(std::make_unique<Forward>(client));
        };
        auto late = world_.slow.find(address);
        if (late == world_.slow.end())
            world_.loop.post(finish);
        else
            world_.loop.add_timer(late->second, finish);
    }

    int connects = 0;

private:
    // std::function needs copyable captures; this hands the End over.
    struct Forward : Stream {
        explicit Forward(std::shared_ptr<End> e) : end(std::move(e)) {}
        std::shared_ptr<End> end;
        void start(Handler* h) override { end->start(h); }
        void pause(bool p) override { end->pause(p); }
        void write(ByteView d) override { end->write(d); }
        std::size_t queued() const override { return end->queued(); }
        void close() override { end->close(); }
        void abort() override { end->abort(); }
        std::string peer() const override { return end->peer(); }
    };
    std::vector<std::string> lookup(const std::string& host)
    {
        auto it = world_.dns.find(host);
        return it == world_.dns.end() ? std::vector<std::string>{host} : it->second;
    }

    World& world_;
    std::vector<std::string> addresses_;
    std::vector<std::unique_ptr<std::function<void(StreamPtr)>>> handlers_;
};

// Collects what an application or local service receives.
struct App : Stream::Handler {
    StreamPtr stream;
    Bytes data;
    std::vector<Bytes> messages;
    bool ended = false;
    bool error = false;
    int drained = 0;
    void on_data(ByteView d) override
    {
        data.insert(data.end(), d.begin(), d.end());
        messages.emplace_back(d.begin(), d.end());
    }
    void on_end(bool e) override
    {
        ended = true;
        error = e;
    }
    void on_drained() override { ++drained; }
    std::string text() const { return std::string(data.begin(), data.end()); }
    void send(std::string_view s)
    {
        stream->write(ByteView(reinterpret_cast<const std::uint8_t*>(s.data()), s.size()));
    }
};

class FakePipes : public PipeHost {
public:
    explicit FakePipes(FakeLoop& loop) : loop_(loop) {}

    std::set<std::string> fail_serve;
    std::set<std::string> fail_open;
    bool hold = false; // opens wait for release()
    std::vector<std::function<void()>> held;
    // Local services opened by the engine ([Server]).
    std::vector<std::unique_ptr<App>> services;
    int close_all_calls = 0;

    std::set<std::string> fail_prepare;
    Status prepare(const Section& section) override
    {
        if (fail_prepare.contains(section.pipe.path))
            return make_error("err_impersonation", {section.impersonate_user, "denied"});
        return ok_status();
    }
    Status serve(const Section& section, std::function<void(StreamPtr)> on_client) override
    {
        if (fail_serve.contains(section.pipe.path))
            return make_error("err_pipe_busy", {section.pipe.path});
        served_[section.pipe.path] = std::move(on_client);
        return ok_status();
    }
    void open(const Section& section, Millis, std::function<void(StreamPtr)> done) override
    {
        if (fail_open.contains(section.pipe.path)) {
            loop_.post([done] { done(nullptr); });
            return;
        }
        auto pair = make_pair(loop_);
        auto app = std::make_unique<App>();
        app->stream = std::move(pair.second);
        app->stream->start(app.get());
        services.push_back(std::move(app));
        auto finish = [done, s = std::shared_ptr<End>(std::move(pair.first))]() mutable {
            done(StreamPtr(new Hand(s)));
        };
        if (hold)
            held.push_back(finish);
        else
            loop_.post(finish);
    }
    void release()
    {
        for (auto& f : std::exchange(held, {}))
            loop_.post(f);
    }
    void close_all() override
    {
        ++close_all_calls;
        served_.clear();
    }

    // An application connects to the pipe of a [Client].
    std::unique_ptr<App> connect(const std::string& path)
    {
        auto it = served_.find(path);
        if (it == served_.end())
            return nullptr;
        auto pair = make_pair(loop_);
        auto app = std::make_unique<App>();
        app->stream = std::move(pair.second);
        app->stream->start(app.get());
        auto fn = it->second;
        loop_.post([fn, s = std::shared_ptr<End>(std::move(pair.first))]() mutable { fn(StreamPtr(new Hand(s))); });
        return app;
    }

private:
    struct Hand : Stream {
        explicit Hand(std::shared_ptr<End> e) : end(std::move(e)) {}
        std::shared_ptr<End> end;
        void start(Handler* h) override { end->start(h); }
        void pause(bool p) override { end->pause(p); }
        void write(ByteView d) override { end->write(d); }
        std::size_t queued() const override { return end->queued(); }
        void close() override { end->close(); }
        void abort() override { end->abort(); }
        std::string peer() const override { return end->peer(); }
    };
    FakeLoop& loop_;
    std::map<std::string, std::function<void(StreamPtr)>> served_;
};

} // namespace swp::fake
