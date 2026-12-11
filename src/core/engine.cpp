// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/engine.hpp"
#include "core/crypto.hpp"
#include "core/keys.hpp"
#include "core/link.hpp"
#include "core/protocol.hpp"

#include <algorithm>
#include <deque>
#include <map>
#include <set>

namespace swp {

namespace {

constexpr std::uint64_t ack_threshold = 64 * 1024;   // RES-2
constexpr Millis ack_delay{100};                     // RES-2
constexpr std::size_t pipe_high_water = 1024 * 1024; // DAT-11

using std::chrono::seconds;

std::string conn_text(const ConnId& id)
{
    return to_hex(ByteView(id.data(), 4));
}

std::uint64_t weight(std::size_t payload)
{
    return std::max<std::uint64_t>(payload, 1); // RES-2: an empty message counts as one byte
}

struct Ctx {
    const Section* section = nullptr;
    std::optional<Key32> peer_key;
    std::string peer;
    const ConnId* conn = nullptr;
    std::optional<std::uint16_t> reason;
};

} // namespace

struct Control;
struct DataConn;

struct Engine::Impl final : Link::Acceptor {
    Impl(const Config& c, EngineDeps d) : config(c), deps(std::move(d)), loop(deps.loop) {}

    Config config;
    EngineDeps deps;
    Loop& loop;
    std::map<Key32, TlsIdentity> identities; // by own public key
    std::map<Key32, const Section*> by_peer; // K-01
    std::vector<std::shared_ptr<Control>> controls;
    std::map<ConnId, std::shared_ptr<DataConn>> conns;
    // CTL-12: waiting for an ANNOUNCE
    std::vector<std::weak_ptr<DataConn>> unbound;
    std::set<std::shared_ptr<Link>> unauthenticated; // CON-5
    std::size_t active = 0;                          // DAT-8
    bool stopping = false;
    std::function<void()> stopped;
    Loop::TimerId stop_timer = 0;
    std::optional<TimePoint> limit_logged;

    ~Impl() override { loop.cancel_timer(stop_timer); }

    Link::Timing timing(TimePoint deadline) const
    {
        return {deadline, seconds(config.general.keepalive_interval), seconds(config.general.keepalive_timeout)};
    }
    TimePoint connect_deadline() const { return loop.now() + seconds(config.general.connect_timeout); }

    void emit(std::string_view name, Level level, const Ctx& c, std::vector<std::string> args = {},
              std::optional<Error> text = std::nullopt);

    Status start();
    Status listen_all();
    void accept(StreamPtr stream);
    void stop(std::function<void()> done);
    void force_stop();
    void check_stopped();
    Json::Object status() const;

    // Link::Acceptor
    bool link_authenticate(Link& link, std::string& reason) override;
    void link_preface(Link& link, const Preface& p) override;
    void link_failed(Link& link, Link::End end, const std::string& detail) override;
    void accept_control(const std::shared_ptr<Link>& link);
    void accept_data(const std::shared_ptr<Link>& link, const Preface& p);
    void auth_failed(Link& link, const std::string& detail);

    // Control channels
    void connect_control(const std::shared_ptr<Control>& c);
    void try_control(const std::shared_ptr<Control>& c);
    void control_failed(Control& c, const std::string& detail);
    void control_down(Control& c, const std::string& detail);
    void schedule_retry(Control& c);
    void remove_control(Control& c);
    void announce(Control& c);
    void on_announce(Control& c, const std::vector<Announcement>& list);
    std::shared_ptr<Control> bound_control(const Key32& peer) const;
    bool announce_pending() const;
    void retry_unbound();
    void on_request(Control& c, const Request& r);
    void tcp_connect(const HostPort& hp, TimePoint deadline, std::function<void(StreamPtr, const std::string&)> done);

    // Data connections
    void pipe_client(const Section& s, StreamPtr stream);
    void send_request(Control& c, DataConn& d);
    std::shared_ptr<DataConn> new_conn(const Section& s, const ConnId& id, bool client);
    void connect_data(const std::shared_ptr<DataConn>& d);
    void data_connect_failed(DataConn& d, const std::string& detail);
    void linked_new(DataConn& d);
    void open_pipe(const std::shared_ptr<DataConn>& d);
    void interrupted(DataConn& d, const std::string& detail);
    void schedule_resume(DataConn& d);
    void resumed(DataConn& d, std::uint64_t peer_received);
    void lost(DataConn& d, const std::string& detail);
    void close_conn(DataConn& d, bool abort_pipe);
    void forget(DataConn& d);
    void count(DataConn& d);
    const TlsIdentity& identity(const Key32& own) const { return identities.at(own); }
};

enum class CState : std::uint8_t { connecting, connected, waiting, given_up };

struct Control final : Link::Owner, std::enable_shared_from_this<Control> {
    explicit Control(Engine::Impl& engine) : e(engine) {}

    Engine::Impl& e;
    bool outbound = false;
    bool persistent = false;
    std::optional<HostPort> host;
    std::vector<const Section*> candidates; // CTL-3
    std::size_t candidate = 0;
    std::shared_ptr<Link> link;
    CState state = CState::connecting;
    unsigned attempt = 0;  // CTL-4
    unsigned failures = 0; // retry_attempts
    std::string address;
    std::string target; // IP of the outbound connection (DAT-2)
    Key32 own{};
    Key32 peer{};
    std::set<Key32> bound; // CTL-8
    // Inbound: first ANNOUNCE received.
    bool announced = false;
    TimePoint accepted{};
    std::vector<std::weak_ptr<DataConn>> waiting;
    std::size_t users = 0; // on-demand (CTL-2)

    Ctx ctx() const { return {nullptr, peer, address, nullptr, std::nullopt}; }
    void link_reply(Link&, const PrefaceReply& r) override;
    void link_frame(Link&, const Frame& f) override;
    void link_end(Link&, Link::End end, const std::string& detail) override;
    void link_drained(Link&) override {}
};

enum class DState : std::uint8_t { requested, accepted, connecting, opening, connected, interrupted, closing };

struct Sent {
    std::uint64_t end = 0;
    Bytes payload;
};

struct DataConn final : Link::Owner, Stream::Handler, std::enable_shared_from_this<DataConn> {
    explicit DataConn(Engine::Impl& engine) : e(engine) {}

    Engine::Impl& e;
    ConnId id{};
    bool client = true;
    bool builder = false; // DAT-2
    const Section* section = nullptr;
    Key32 own{};
    Key32 peer{};
    std::uint32_t recover = 0;
    StreamPtr pipe;
    bool pipe_started = false;
    bool pipe_paused = false;
    bool link_paused = false;
    std::shared_ptr<Link> link;
    bool link_up = false;
    bool linked_once = false;
    std::weak_ptr<Control> via;
    bool on_demand = false;
    bool counted = false;
    DState state = DState::requested;
    bool opened = false;
    bool fin_sent = false;
    std::string address;
    std::uint16_t port = 0;
    std::uint64_t sent = 0;
    std::uint64_t received = 0;
    std::uint64_t acked = 0;
    std::uint64_t ack_sent = 0;
    std::uint64_t bytes_sent = 0;
    std::uint64_t bytes_received = 0;
    std::deque<Sent> unacked;
    std::uint64_t unacked_bytes = 0;
    Loop::TimerId open_timer = 0;
    Loop::TimerId recover_timer = 0;
    Loop::TimerId retry_timer = 0;
    Loop::TimerId ack_timer = 0;
    unsigned attempt = 0;
    unsigned resumptions = 0;
    std::int64_t tls_established = 0;
    std::string peer_address;

    Ctx ctx() const { return {section, peer, peer_address, &id, std::nullopt}; }
    bool linked() const { return link_up; }
    void push(ByteView payload);
    void begin_fin();
    void update_pipe_pause();
    void send_ack();
    void start_pipe();
    void protocol(const std::string& detail);
    void finished(const char* event, std::optional<std::uint16_t> reason, bool abort_pipe);

    // Pipe
    void on_data(ByteView data) override;
    void on_end(bool error) override;
    void on_drained() override;
    // Link
    void link_reply(Link&, const PrefaceReply& r) override;
    void link_frame(Link&, const Frame& f) override;
    void link_end(Link&, Link::End end, const std::string& detail) override;
    void link_drained(Link&) override {}
};

// ---------------------------------------------------------------------------------------------------------------
// Logging (LOG-4, LOG-5)

void Engine::Impl::emit(std::string_view name, Level level, const Ctx& c, std::vector<std::string> args,
                        std::optional<Error> text)
{
    LogEvent ev{std::string(name), level, {}, text ? *text : make_error("msg_" + std::string(name), std::move(args))};
    if (c.section)
        ev.add("section", std::string(section_name(c.section->kind)));
    if (c.peer_key)
        ev.add("peer_key", short_key(*c.peer_key));
    if (!c.peer.empty())
        ev.add("peer", c.peer);
    if (c.conn)
        ev.add("conn", conn_text(*c.conn));
    if (c.reason)
        ev.add("reason", reason_name(*c.reason));
    deps.log.log(ev, c.section ? c.section->log_level : std::nullopt);
}

// ---------------------------------------------------------------------------------------------------------------
// Start and stop

Status Engine::Impl::start()
{
    for (const auto& s : config.sections) {
        if (!identities.contains(s.own_public)) {
            auto id = make_identity(s.private_key);
            if (!id) {
                emit("listen_failed", Level::error, {}, {}, make_error("err_tls_identity"));
                return make_error("err_tls_identity");
            }
            identities.emplace(s.own_public, std::move(*id));
        }
        for (const auto& k : s.peers)
            by_peer[k] = &s;
    }
    for (const auto& s : config.sections) {
        auto served = s.kind == SectionKind::client
                          ? deps.pipes.serve(s, [this, &s](StreamPtr stream) { pipe_client(s, std::move(stream)); })
                          : deps.pipes.prepare(s);
        if (!served) {
            emit("listen_failed", Level::error, {&s, {}, {}, nullptr, {}}, {}, served.error());
            return served.error();
        }
    }
    auto listening = listen_all();
    if (!listening)
        return listening;
    for (const auto& r : config.reverse_clients) {
        auto c = std::make_shared<Control>(*this);
        c->outbound = true;
        c->persistent = true;
        c->host = r;
        for (const auto& s : config.sections)
            if (s.host && s.host->text == r.text)
                c->candidates.push_back(&s);
        if (c->candidates.empty())
            continue;
        controls.push_back(c);
        connect_control(c);
    }
    return ok_status();
}

Status Engine::Impl::listen_all()
{
    if (!config.general.listen_port)
        return ok_status();
    auto port = *config.general.listen_port;
    auto on_accept = [this](StreamPtr s) { accept(std::move(s)); };
    std::vector<std::string> addresses;
    bool any = config.general.listen.empty() || config.general.listen[0] == "*";
    if (any) {
        addresses = {"0.0.0.0", "::"};
    } else {
        for (const auto& l : config.general.listen)
            for (auto& a : deps.network.resolve_now(l))
                addresses.push_back(std::move(a));
    }
    for (const auto& a : addresses) {
        auto r = deps.network.listen(a, port, on_accept);
        bool no_ipv6 = !r && any && a == "::" && r.error().id == "err_net_no_ipv6"; // K-05
        if (!r && !no_ipv6) {
            emit("listen_failed", Level::error, {}, {}, r.error());
            return r.error();
        }
        if (no_ipv6)
            emit("ipv6_unavailable", Level::info, {});
    }
    return ok_status();
}

void Engine::Impl::stop(std::function<void()> done)
{
    stopping = true;
    stopped = std::move(done);
    deps.network.stop_listening();
    deps.pipes.close_all();
    for (const auto& l : unauthenticated)
        l->abort();
    unauthenticated.clear();
    for (auto c : std::vector(controls)) {
        if (c->link)
            c->link->close();
        c->link.reset();
    }
    controls.clear();
    for (const auto& [id, d] : std::map(conns)) {
        if (d->opened && d->linked())
            d->begin_fin(); // DAT-9; an unacknowledged FIN is already on its way
        else
            close_conn(*d, false);
    }
    stop_timer = loop.add_timer(seconds(config.general.shutdown_timeout), [this] { force_stop(); });
    check_stopped();
}

void Engine::Impl::force_stop()
{
    stop_timer = 0;
    emit("shutdown_forced", Level::warn, {});
    for (const auto& [id, d] : std::map(conns))
        close_conn(*d, true);
}

void Engine::Impl::check_stopped()
{
    if (!stopping || !conns.empty() || !stopped)
        return;
    loop.cancel_timer(stop_timer);
    stop_timer = 0;
    auto done = std::move(stopped);
    stopped = nullptr;
    done();
}

// ---------------------------------------------------------------------------------------------------------------
// Inbound links (CON-5, TLS-5, TLS-6, DAT-4)

void Engine::Impl::accept(StreamPtr stream)
{
    if (unauthenticated.size() >= config.general.max_connections) {
        auto now = loop.now();
        if (!limit_logged || now - *limit_logged >= seconds(1)) {
            limit_logged = now;
            emit("unauthenticated_limit", Level::warn, {nullptr, {}, stream->peer(), nullptr, {}});
        }
        stream->abort();
        return;
    }
    auto select = [this](const std::string& sni) -> const TlsIdentity* {
        for (const auto& [key, id] : identities)
            if (id.fingerprint == sni)
                return &id;
        return nullptr;
    };
    unauthenticated.insert(Link::inbound(loop, std::move(stream), select, timing(connect_deadline()), this));
}

bool Engine::Impl::link_authenticate(Link& link, std::string& reason)
{
    auto it = by_peer.find(*link.peer_key());
    if (it == by_peer.end()) {
        reason = "unknown key";
        return false;
    }
    if (link.identity()->public_key != it->second->own_public) {
        reason = "server name does not match the key";
        return false;
    }
    return true;
}

void Engine::Impl::link_failed(Link& link, Link::End end, const std::string& detail)
{
    auto self = link.shared_from_this();
    unauthenticated.erase(self);
    if (end == Link::End::protocol)
        emit("protocol_error", Level::warn, {nullptr, link.peer_key(), link.peer(), nullptr, {}}, {detail});
    else if (end == Link::End::auth || end == Link::End::timeout)
        auth_failed(link, end == Link::End::timeout ? "timeout" : detail);
}

void Engine::Impl::auth_failed(Link& link, const std::string& detail)
{
    emit("auth_failed", Level::warn, {nullptr, link.peer_key(), link.peer(), nullptr, {}}, {detail});
}

void Engine::Impl::link_preface(Link& link, const Preface& p)
{
    auto self = link.shared_from_this();
    unauthenticated.erase(self);
    if (p.kind == ChannelKind::control)
        accept_control(self);
    else
        accept_data(self, p);
}

void Engine::Impl::accept_control(const std::shared_ptr<Link>& link)
{
    auto c = std::make_shared<Control>(*this);
    c->peer = *link->peer_key();
    c->own = link->identity()->public_key;
    c->address = link->peer();
    c->state = CState::connected;
    c->link = link;
    c->accepted = loop.now();
    for (auto old : std::vector(controls)) {
        if (!old->outbound && old->own == c->own && old->peer == c->peer) { // CTL-10
            emit("control_replaced", Level::info, old->ctx());
            old->link->close();
            remove_control(*old);
        }
    }
    controls.push_back(c);
    link->reply(PrefaceReply{}, c.get());
    emit("control_connected", Level::info, c->ctx(), {c->address});
}

void Engine::Impl::accept_data(const std::shared_ptr<Link>& link, const Preface& p)
{
    Key32 own = link->identity()->public_key;
    Key32 peer = *link->peer_key();
    auto it = conns.find(p.conn_id);
    std::shared_ptr<DataConn> d = it == conns.end() ? nullptr : it->second;
    PrefaceReply reply;
    reply.kind = ChannelKind::data;
    if (p.resume && !d) { // RES-8
        reply.status = static_cast<std::uint16_t>(Reason::unknown_connection);
        link->reply(reply);
        return;
    }
    if (!d || d->builder || d->own != own || d->peer != peer || p.resume != d->linked_once ||
        (!p.resume && d->state != DState::accepted)) { // DAT-4, RES-7
        auth_failed(*link, "unknown connection");
        link->abort();
        return;
    }
    if (d->link)
        d->link->abort(); // RES-7: replaces a connection whose break went unnoticed
    d->link = link;
    d->link_up = true;
    d->peer_address = link->peer();
    d->tls_established = loop.wall_time();
    if (p.resume)
        reply.received = d->received;
    link->reply(reply, d.get());
    if (p.resume) {
        resumed(*d, p.received);
    } else {
        d->linked_once = true;
        linked_new(*d);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Control channels (CTL)

void Engine::Impl::tcp_connect(const HostPort& hp, TimePoint deadline,
                               std::function<void(StreamPtr, const std::string&)> done)
{
    // CON-2: the first IPv6 address, then the first IPv4 address; CON-4 limits the time.
    struct Attempt {
        bool over = false;
        Loop::TimerId timer = 0;
        std::function<void(StreamPtr, const std::string&)> done;
        void finish(Loop& loop, StreamPtr s, const std::string& address)
        {
            if (over)
                return; // s is aborted
            over = true;
            loop.cancel_timer(timer);
            done(std::move(s), address);
        }
    };
    auto a = std::make_shared<Attempt>();
    a->done = std::move(done);
    Loop& lp = loop;
    Network& net = deps.network;
    auto port = hp.port;
    a->timer = lp.add_timer(std::chrono::duration_cast<Millis>(deadline - lp.now()), [a, &lp] {
        a->timer = 0;
        a->finish(lp, nullptr, "");
    });
    net.resolve(hp.host, [a, &lp, &net, port](std::vector<std::string> addresses) {
        auto v6 = std::find_if(addresses.begin(), addresses.end(),
                               [](const std::string& s) { return s.find(':') != std::string::npos; });
        auto v4 = std::find_if(addresses.begin(), addresses.end(),
                               [](const std::string& s) { return s.find(':') == std::string::npos; });
        std::optional<std::string> six = v6 == addresses.end() ? std::nullopt : std::optional(*v6);
        std::optional<std::string> four = v4 == addresses.end() ? std::nullopt : std::optional(*v4);
        auto try4 = [a, &lp, &net, port, four] {
            if (!four)
                return a->finish(lp, nullptr, "");
            net.connect(*four, port, [a, &lp, four](StreamPtr s) { a->finish(lp, std::move(s), *four); });
        };
        if (!six)
            return try4();
        net.connect(*six, port, [a, &lp, six, try4](StreamPtr s) {
            if (s || a->over)
                return a->finish(lp, std::move(s), *six);
            try4();
        });
    });
}

void Engine::Impl::connect_control(const std::shared_ptr<Control>& c)
{
    c->state = CState::connecting;
    c->candidate = 0;
    try_control(c);
}

void Engine::Impl::try_control(const std::shared_ptr<Control>& c)
{
    auto deadline = connect_deadline();
    std::weak_ptr<Control> weak = c;
    tcp_connect(*c->host, deadline, [weak, deadline](StreamPtr s, const std::string& address) {
        auto c = weak.lock();
        if (!c)
            return;
        if (!s)
            return c->e.control_failed(*c, "connect");
        const Section* sec = c->candidates[c->candidate];
        c->target = address;
        c->own = sec->own_public;
        c->peer = sec->peers[0];
        c->link = Link::outbound(c->e.loop, std::move(s), c->e.identity(c->own), c->peer, Preface{},
                                 c->e.timing(deadline), c.get());
    });
}

void Control::link_reply(Link&, const PrefaceReply& r)
{
    auto self = shared_from_this();
    if (r.status != 0)
        return e.control_failed(*this, reason_name(r.status));
    state = CState::connected;
    address = link->peer();
    e.emit("control_connected", Level::info, ctx(), {host->text});
    e.announce(*this);
    for (const auto& w : std::exchange(waiting, {}))
        if (auto d = w.lock())
            e.send_request(*this, *d);
}

void Control::link_frame(Link&, const Frame& f)
{
    auto self = shared_from_this();
    if (f.type == FrameType::pong) {
        attempt = 0; // CTL-4
        failures = 0;
        return;
    }
    auto request = f.type == FrameType::request ? decode_request(f.payload) : std::nullopt;
    if (request)
        return e.on_request(*this, *request);
    if (f.type == FrameType::request || (f.type == FrameType::announce && outbound)) { // FRM-4, CTL-8
        e.emit("protocol_error", Level::warn, ctx(), {f.type == FrameType::request ? "REQUEST" : "ANNOUNCE"});
        link->close();
        return e.control_down(*this, "protocol");
    }
    if (f.type == FrameType::announce)
        return e.on_announce(*this, *decode_announce(f.payload));
    ConnId id{};
    std::copy_n(f.payload.begin(), id.size(), id.begin());
    auto it = e.conns.find(id);
    if (it == e.conns.end() || it->second->via.lock() != self || it->second->state != DState::requested)
        return; // expired meanwhile
    auto d = it->second;
    if (f.type == FrameType::reject) {
        auto code = decode_reject(f.payload)->code;
        e.emit("connection_rejected", Level::warn, {d->section, d->peer, address, &d->id, code});
        return e.close_conn(*d, false);
    }
    d->recover = std::min(d->recover, decode_accept(f.payload)->recover_timeout); // RES-5
    e.count(*d);
    d->state = DState::accepted;
    if (outbound) {
        d->builder = true;
        d->address = target;
        e.connect_data(d);
    }
}

void Control::link_end(Link&, Link::End end, const std::string& detail)
{
    auto self = shared_from_this();
    if (end == Link::End::keepalive)
        e.emit("keepalive_timeout", Level::info, ctx());
    if (state == CState::connected)
        return e.control_down(*this, std::string(end_name(end)));
    if (end == Link::End::auth) {
        e.emit("auth_failed", Level::warn, ctx(), {detail});
        if (++candidate < candidates.size())
            return e.try_control(self);
    }
    e.control_failed(*this, detail.empty() ? std::string(end_name(end)) : detail);
}

void Engine::Impl::control_failed(Control& c, const std::string& detail)
{
    c.link.reset();
    if (!c.persistent) { // CTL-2: not repeated
        for (const auto& w : std::exchange(c.waiting, {}))
            if (auto d = w.lock()) {
                emit("connect_failed", Level::warn, d->ctx(), {detail});
                close_conn(*d, false);
            }
        remove_control(c);
        return;
    }
    ++c.failures;
    if (config.general.retry_attempts && c.failures >= config.general.retry_attempts) {
        c.state = CState::given_up;
        emit("control_gave_up", Level::error, {nullptr, c.peer, c.host->text, nullptr, {}},
             {std::to_string(c.failures)});
        return;
    }
    schedule_retry(c);
}

void Engine::Impl::control_down(Control& c, const std::string& detail)
{
    auto self = c.shared_from_this();
    c.link.reset();
    c.state = CState::waiting;
    c.bound.clear();
    emit("control_disconnected", c.persistent ? Level::warn : Level::debug, c.ctx(), {detail});
    for (const auto& [id, d] : std::map(conns)) // requests without an answer
        if (d->state == DState::requested && d->via.lock() == self) {
            emit("connect_failed", Level::warn, d->ctx(), {detail});
            close_conn(*d, false);
        }
    if (c.persistent)
        schedule_retry(c);
    else
        remove_control(c);
    retry_unbound();
}

void Engine::Impl::schedule_retry(Control& c)
{
    ++c.attempt;
    auto delay = deps.backoff(c.attempt);
    c.state = CState::waiting;
    emit("control_retry", Level::debug, {nullptr, {}, c.host->text, nullptr, {}},
         {std::to_string(c.attempt), std::to_string(delay.count() / 1000)});
    std::weak_ptr<Control> weak = c.shared_from_this();
    loop.add_timer(delay, [weak] {
        if (auto c = weak.lock())
            c->e.connect_control(c);
    });
}

void Engine::Impl::remove_control(Control& c)
{
    auto it = std::find_if(controls.begin(), controls.end(), [&](const auto& p) { return p.get() == &c; });
    if (it != controls.end())
        controls.erase(it);
}

void Engine::Impl::announce(Control& c)
{
    // CTL-8
    auto exporter = c.link->exporter(announce_label, 32).value_or(Bytes(32));
    std::vector<Announcement> list;
    for (const auto& s : config.sections) {
        if (s.kind != SectionKind::server || !s.host || s.host->text != c.host->text)
            continue;
        Announcement a;
        a.key = s.own_public;
        a.signature =
            crypto::sign(s.private_key, announce_message(exporter, s.own_public)).value_or(crypto::Signature{});
        list.push_back(a);
    }
    for (std::size_t i = 0; i < list.size(); i += 255) {
        std::vector<Announcement> part(list.begin() + static_cast<std::ptrdiff_t>(i),
                                       list.begin() + static_cast<std::ptrdiff_t>(std::min(list.size(), i + 255)));
        c.link->send(FrameType::announce, encode_announce(part));
    }
}

void Engine::Impl::on_announce(Control& c, const std::vector<Announcement>& list)
{
    auto exporter = c.link->exporter(announce_label, 32).value_or(Bytes(32));
    for (const auto& a : list) {
        if (!crypto::verify(a.key, announce_message(exporter, a.key), a.signature)) {
            emit("protocol_error", Level::warn, c.ctx(), {"announce signature"});
            c.link->close();
            return control_down(c, "protocol");
        }
        auto it = by_peer.find(a.key);
        if (it == by_peer.end() || it->second->kind != SectionKind::client || it->second->host)
            continue;
        for (auto old : std::vector(controls)) {
            if (old.get() != &c && old->bound.contains(a.key)) { // CTL-10
                emit("control_replaced", Level::info, old->ctx());
                old->link->close();
                remove_control(*old);
            }
        }
        c.bound.insert(a.key);
    }
    c.announced = true;
    retry_unbound();
}

std::shared_ptr<Control> Engine::Impl::bound_control(const Key32& peer) const
{
    for (const auto& x : controls)
        if (x->bound.contains(peer))
            return x;
    return nullptr;
}

// CTL-12: an inbound channel announces right after it is established.
bool Engine::Impl::announce_pending() const
{
    return std::any_of(controls.begin(), controls.end(), [&](const auto& x) {
        return !x->outbound && !x->announced && loop.now() - x->accepted < seconds(config.general.connect_timeout);
    });
}

void Engine::Impl::retry_unbound()
{
    for (const auto& w : std::exchange(unbound, {})) {
        auto d = w.lock();
        if (!d)
            continue;
        if (auto c = bound_control(d->peer))
            send_request(*c, *d);
        else if (announce_pending())
            unbound.push_back(d);
        else {
            emit("no_control_channel", Level::warn, d->ctx());
            close_conn(*d, false);
        }
    }
}

void Engine::Impl::on_request(Control& c, const Request& r)
{
    // CTL-7
    auto reject = [&](Reason code, const Section* s) {
        c.link->send(FrameType::reject, encode(Reject{r.conn_id, static_cast<std::uint16_t>(code)}));
        emit("connection_rejected", Level::warn,
             {s, r.client_key, c.address, &r.conn_id, static_cast<std::uint16_t>(code)});
    };
    auto it = std::find_if(config.sections.begin(), config.sections.end(), [&](const Section& s) {
        return s.kind == SectionKind::server && s.own_public == r.server_key &&
               std::find(s.peers.begin(), s.peers.end(), r.client_key) != s.peers.end();
    });
    const Section* s = it == config.sections.end() ? nullptr : &*it;
    if (!s || (c.outbound ? !s->host || s->host->text != c.host->text : s->host.has_value()))
        return reject(Reason::no_such_section, s);
    if (s->mode != r.mode)
        return reject(Reason::mode_mismatch, s);
    if (conns.contains(r.conn_id))
        return reject(Reason::protocol_error, s);
    if (active >= config.general.max_connections) {
        emit("max_connections_reached", Level::warn, {s, r.client_key, c.address, &r.conn_id, {}},
             {std::to_string(config.general.max_connections)});
        return reject(Reason::max_connections_reached, s);
    }
    auto d = new_conn(*s, r.conn_id, false);
    d->peer = r.client_key;
    d->peer_address = c.address;
    d->recover = std::min(r.recover_timeout, static_cast<std::uint32_t>(s->recover_timeout));
    count(*d);
    c.link->send(FrameType::accept, encode(Accept{r.conn_id, s->recover_timeout}));
    emit("connection_requested", Level::debug, d->ctx());
    if (c.outbound) {
        d->builder = true;
        d->address = c.target;
        connect_data(d);
    } else {
        d->state = DState::accepted;
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Data connections (DAT)

std::shared_ptr<DataConn> Engine::Impl::new_conn(const Section& s, const ConnId& id, bool client)
{
    auto d = std::make_shared<DataConn>(*this);
    d->id = id;
    d->client = client;
    d->section = &s;
    d->own = s.own_public;
    d->peer = s.peers[0];
    d->recover = s.recover_timeout;
    conns[id] = d;
    // DAT-3, DAT-4: until OPENED or the data connection.
    std::weak_ptr<DataConn> weak = d;
    d->open_timer = loop.add_timer(seconds(config.general.connect_timeout), [weak] {
        auto d = weak.lock();
        d->open_timer = 0;
        if (d->opened || (!d->client && d->linked_once))
            return;
        d->e.emit("connect_failed", Level::warn, d->ctx(), {"timeout"});
        d->e.close_conn(*d, false);
    });
    return d;
}

void Engine::Impl::pipe_client(const Section& s, StreamPtr stream)
{
    if (stopping) {
        stream->abort();
        return;
    }
    if (conns.size() >= config.general.max_connections) { // DAT-8
        emit("max_connections_reached", Level::warn, {&s, s.peers[0], {}, nullptr, {}},
             {std::to_string(config.general.max_connections)});
        stream->abort();
        return;
    }
    ConnId id{};
    (void)crypto::random_bytes(id);
    auto d = new_conn(s, id, true);
    d->pipe = std::move(stream);
    std::shared_ptr<Control> c;
    if (!s.host) { // CTL-9
        c = bound_control(s.peers[0]);
        if (!c && announce_pending()) { // CTL-12
            unbound.push_back(d);
            return;
        }
    } else {
        bool reverse = std::any_of(config.reverse_clients.begin(), config.reverse_clients.end(),
                                   [&](const HostPort& h) { return h.text == s.host->text; });
        for (const auto& x : controls)
            if (x->outbound && x->host->text == s.host->text)
                c = x;
        if (!reverse && !c) { // CTL-2
            c = std::make_shared<Control>(*this);
            c->outbound = true;
            c->host = s.host;
            for (const auto& x : config.sections)
                if (x.kind == SectionKind::client && x.host && x.host->text == s.host->text)
                    c->candidates.push_back(&x);
            controls.push_back(c);
            connect_control(c);
        }
        if (c && !c->persistent) {
            d->via = c;
            d->on_demand = true;
            ++c->users;
            if (c->state != CState::connected) {
                c->waiting.push_back(d);
                return;
            }
        }
    }
    if (!c || c->state != CState::connected) { // CTL-5, CTL-9
        emit("no_control_channel", Level::warn, d->ctx());
        close_conn(*d, false);
        return;
    }
    send_request(*c, *d);
}

void Engine::Impl::send_request(Control& c, DataConn& d)
{
    d.via = c.shared_from_this();
    d.peer_address = c.address;
    Request r{d.id, d.own, d.peer, d.section->mode, d.recover};
    c.link->send(FrameType::request, encode(r));
    emit("connection_requested", Level::debug, d.ctx());
}

void Engine::Impl::count(DataConn& d)
{
    d.counted = true;
    ++active;
}

void Engine::Impl::connect_data(const std::shared_ptr<DataConn>& d)
{
    if (!d->linked_once)
        d->state = DState::connecting;
    auto deadline = connect_deadline();
    std::weak_ptr<DataConn> weak = d;
    deps.network.connect(d->address, d->section->host ? d->section->host->port : 0, [weak, deadline](StreamPtr s) {
        auto d = weak.lock();
        if (!d)
            return;
        if (!s)
            return d->e.data_connect_failed(*d, "connect");
        Preface p;
        p.kind = ChannelKind::data;
        p.conn_id = d->id;
        p.resume = d->linked_once;
        p.received = d->linked_once ? d->received : 0;
        d->link =
            Link::outbound(d->e.loop, std::move(s), d->e.identity(d->own), d->peer, p, d->e.timing(deadline), d.get());
    });
}

void Engine::Impl::data_connect_failed(DataConn& d, const std::string& detail)
{
    d.link.reset();
    if (d.linked_once)
        return schedule_resume(d);
    emit("connect_failed", Level::warn, d.ctx(), {detail});
    close_conn(d, false);
}

void DataConn::link_reply(Link& l, const PrefaceReply& r)
{
    auto self = shared_from_this();
    if (r.status == 0) {
        link_up = true;
        peer_address = l.peer();
        tls_established = e.loop.wall_time();
        if (!linked_once) {
            linked_once = true;
            return e.linked_new(*this);
        }
        return e.resumed(*this, *r.received);
    }
    link.reset();
    if (r.status == static_cast<std::uint16_t>(Reason::unknown_connection) && fin_sent) // FIN_ACK was lost
        return finished("connection_closed", std::nullopt, false);
    if (!linked_once) {
        e.emit("connect_failed", Level::warn, {section, peer, peer_address, &id, r.status}, {reason_name(r.status)});
        return e.close_conn(*this, false);
    }
    e.lost(*this, reason_name(r.status));
}

void Engine::Impl::linked_new(DataConn& d)
{
    if (d.client) {
        d.state = DState::connecting; // until OPENED
        return;
    }
    open_pipe(d.shared_from_this());
}

void Engine::Impl::open_pipe(const std::shared_ptr<DataConn>& d)
{
    // DAT-5
    d->state = DState::opening;
    std::weak_ptr<DataConn> weak = d;
    deps.pipes.open(*d->section, seconds(config.general.connect_timeout), [weak](StreamPtr s) {
        auto d = weak.lock();
        if (!d)
            return;
        auto& e = d->e;
        if (!s) {
            e.emit("pipe_open_failed", Level::error, d->ctx(), {d->section->pipe.path});
            if (d->link)
                d->link->send(FrameType::failed, encode_code(static_cast<std::uint16_t>(Reason::pipe_unavailable)));
            return e.close_conn(*d, false);
        }
        d->pipe = std::move(s);
        d->opened = true;
        e.emit("connection_opened", Level::info, d->ctx());
        if (d->linked()) {
            d->state = DState::connected;
            d->link->send(FrameType::opened);
        }
        d->start_pipe();
    });
}

void DataConn::start_pipe()
{
    pipe_started = true;
    pipe->start(this);
    update_pipe_pause();
}

void DataConn::on_data(ByteView data)
{
    auto self = shared_from_this();
    if (section->mode == PipeMode::datagram) {
        if (data.size() > max_payload) { // DAT-7
            e.emit("message_too_large", Level::warn, ctx(), {std::to_string(data.size())});
            if (linked())
                link->send(FrameType::abort, encode_code(static_cast<std::uint16_t>(Reason::message_too_large)));
            return e.close_conn(*this, false);
        }
        return push(data);
    }
    for (std::size_t i = 0; i < data.size(); i += max_payload)
        push(data.subspan(i, std::min(max_payload, data.size() - i)));
}

void DataConn::push(ByteView payload)
{
    auto n = weight(payload.size());
    sent += n;
    bytes_sent += payload.size();
    unacked.push_back({sent, Bytes(payload.begin(), payload.end())});
    unacked_bytes += n;
    if (linked())
        link->send(FrameType::data, payload);
    update_pipe_pause();
}

void DataConn::update_pipe_pause()
{
    // RES-3, T-12; after FIN nothing more is read.
    bool want = fin_sent || unacked_bytes >= std::uint64_t{section->resume_buffer_kib} * 1024;
    if (!pipe_started || want == pipe_paused)
        return;
    pipe_paused = want;
    pipe->pause(want);
}

void DataConn::on_end(bool)
{
    auto self = shared_from_this();
    begin_fin();
}

void DataConn::begin_fin()
{
    // DAT-9
    if (fin_sent)
        return;
    fin_sent = true;
    state = DState::closing;
    if (linked())
        link->send(FrameType::fin);
    update_pipe_pause();
}

void DataConn::on_drained()
{
    if (link_paused && linked()) {
        link_paused = false;
        link->pause(false);
    }
}

void DataConn::send_ack()
{
    e.loop.cancel_timer(ack_timer);
    ack_timer = 0;
    if (!linked() || ack_sent == received)
        return;
    link->send(FrameType::ack, encode_counter(received));
    ack_sent = received;
}

void DataConn::link_frame(Link&, const Frame& f)
{
    auto self = shared_from_this();
    if (f.type == FrameType::opened) {
        if (!client)
            return protocol("OPENED");
        if (opened)
            return; // repeated after a resumption
        opened = true;
        state = fin_sent ? DState::closing : DState::connected;
        e.emit("connection_opened", Level::info, ctx());
        return start_pipe();
    }
    if (f.type == FrameType::failed) {
        if (!client || opened)
            return protocol("FAILED");
        auto code = *decode_code(f.payload);
        e.emit("connect_failed", Level::warn, {section, peer, peer_address, &id, code}, {reason_name(code)});
        return e.close_conn(*this, false);
    }
    if (f.type == FrameType::data) {
        if (!opened)
            return protocol("DATA");
        auto n = weight(f.payload.size());
        received += n;
        bytes_received += f.payload.size();
        pipe->write(f.payload);
        if (received - ack_sent >= ack_threshold) {
            send_ack();
        } else if (!ack_timer) {
            std::weak_ptr<DataConn> weak = self;
            ack_timer = e.loop.add_timer(ack_delay, [weak] {
                if (auto d = weak.lock()) {
                    d->ack_timer = 0;
                    d->send_ack();
                }
            });
        }
        if (pipe->queued() >= pipe_high_water) { // DAT-11
            link_paused = true;
            link->pause(true);
        }
        return;
    }
    if (f.type == FrameType::ack) {
        auto v = *decode_counter(f.payload);
        if (v < acked || v > sent)
            return protocol("ACK");
        acked = v;
        while (!unacked.empty() && unacked.front().end <= v) {
            unacked_bytes -= weight(unacked.front().payload.size());
            unacked.pop_front();
        }
        return update_pipe_pause();
    }
    if (f.type == FrameType::fin) {
        if (!opened)
            return protocol("FIN");
        link->send(FrameType::fin_ack);
        return finished("connection_closed", std::nullopt, false);
    }
    if (f.type == FrameType::fin_ack) {
        if (!fin_sent)
            return protocol("FIN_ACK");
        return finished("connection_closed", std::nullopt, false);
    }
    if (f.type == FrameType::abort)
        finished("connection_closed", decode_code(f.payload), true); // DAT-10
}

void DataConn::finished(const char* event, std::optional<std::uint16_t> reason, bool abort_pipe)
{
    e.emit(event, Level::info, {section, peer, peer_address, &id, reason},
           {std::to_string(bytes_sent), std::to_string(bytes_received)});
    e.close_conn(*this, abort_pipe);
}

void DataConn::protocol(const std::string& detail)
{
    // FRM-4: a data connection counts as broken.
    e.emit("protocol_error", Level::warn, ctx(), {detail});
    link->close();
    e.interrupted(*this, "protocol");
}

void DataConn::link_end(Link&, Link::End end, const std::string& detail)
{
    auto self = shared_from_this();
    if (end == Link::End::keepalive)
        e.emit("keepalive_timeout", Level::info, ctx());
    if (end == Link::End::auth)
        e.emit("auth_failed", Level::warn, ctx(), {detail});
    if (!link_up)
        return e.data_connect_failed(*this, detail.empty() ? std::string(end_name(end)) : detail);
    e.interrupted(*this, std::string(end_name(end)));
}

void Engine::Impl::interrupted(DataConn& d, const std::string& detail)
{
    // RES-1, RES-5, RES-6
    d.link.reset();
    d.link_up = false;
    d.link_paused = false;
    if (d.recover == 0 || stopping) {
        emit("connection_lost", Level::error, d.ctx(), {detail});
        return close_conn(d, false);
    }
    d.state = DState::interrupted;
    emit("connection_interrupted", Level::warn, d.ctx(), {detail});
    std::weak_ptr<DataConn> weak = d.shared_from_this();
    loop.cancel_timer(d.recover_timer);
    d.recover_timer = loop.add_timer(seconds(d.recover), [weak] {
        if (auto d = weak.lock()) {
            d->recover_timer = 0;
            d->e.lost(*d, "recover_timeout");
        }
    });
    d.attempt = 0;
    if (d.builder)
        schedule_resume(d);
}

void Engine::Impl::schedule_resume(DataConn& d)
{
    // RES-4
    ++d.attempt;
    std::weak_ptr<DataConn> weak = d.shared_from_this();
    d.retry_timer = loop.add_timer(deps.backoff(d.attempt), [weak] {
        if (auto d = weak.lock()) {
            d->retry_timer = 0;
            d->e.connect_data(d);
        }
    });
}

void Engine::Impl::resumed(DataConn& d, std::uint64_t peer_received)
{
    // RES-4, RES-7
    loop.cancel_timer(d.recover_timer);
    loop.cancel_timer(d.retry_timer);
    d.recover_timer = 0;
    d.retry_timer = 0;
    d.link_up = true;
    if (peer_received < d.acked || peer_received > d.sent) {
        d.link->close();
        return lost(d, "resume counter");
    }
    ++d.resumptions;
    emit("connection_resumed", Level::info, d.ctx());
    d.acked = peer_received;
    while (!d.unacked.empty() && d.unacked.front().end <= peer_received) {
        d.unacked_bytes -= weight(d.unacked.front().payload.size());
        d.unacked.pop_front();
    }
    if (!d.client && d.opened)
        d.link->send(FrameType::opened);
    for (const auto& s : d.unacked)
        d.link->send(FrameType::data, s.payload);
    if (d.fin_sent)
        d.link->send(FrameType::fin);
    d.ack_sent = d.received;
    if (d.fin_sent)
        d.state = DState::closing;
    else if (d.opened)
        d.state = DState::connected;
    else
        d.state = d.client ? DState::connecting : DState::opening;
    d.update_pipe_pause();
}

void Engine::Impl::lost(DataConn& d, const std::string& detail)
{
    emit("connection_lost", Level::error, d.ctx(), {detail});
    close_conn(d, false);
}

void Engine::Impl::close_conn(DataConn& d, bool abort_pipe)
{
    auto self = d.shared_from_this();
    if (d.pipe) {
        if (abort_pipe)
            d.pipe->abort();
        else
            d.pipe->close();
    }
    d.pipe.reset();
    if (d.link)
        d.link->close();
    d.link.reset();
    d.link_up = false;
    forget(d);
}

void Engine::Impl::forget(DataConn& d)
{
    for (auto* t : {&d.open_timer, &d.recover_timer, &d.retry_timer, &d.ack_timer})
        loop.cancel_timer(std::exchange(*t, 0));
    conns.erase(d.id);
    if (d.counted)
        --active;
    d.counted = false;
    if (auto c = d.via.lock(); c && d.on_demand && --c->users == 0 && c->state == CState::connected) {
        c->link->close(); // CTL-2
        c->link.reset();
        remove_control(*c);
    }
    d.on_demand = false;
    check_stopped();
}

// ---------------------------------------------------------------------------------------------------------------
// Status (STAT-3)

Json::Object Engine::Impl::status() const
{
    constexpr const char* dstates[] = {"connecting", "connecting",  "connecting", "connecting",
                                       "connected",  "interrupted", "closing"};
    constexpr const char* cstates[] = {"connecting", "connected", "waiting", "given_up"};
    Json::Array data;
    for (const auto& [id, d] : conns) {
        Json::Object o{{"section", Json(std::string(section_name(d->section->kind)))},
                       {"pipe", Json(d->section->pipe_name)},
                       {"peer_key", Json(key_text(d->peer))},
                       {"peer_address", Json(d->peer_address)},
                       {"state", Json(dstates[static_cast<std::size_t>(d->state)])}};
        if (d->tls_established)
            o.emplace_back("tls_established", Json(iso8601(d->tls_established)));
        o.emplace_back("bytes_sent", Json(d->bytes_sent));
        o.emplace_back("bytes_received", Json(d->bytes_received));
        o.emplace_back("resumptions", Json(d->resumptions));
        data.emplace_back(std::move(o));
    }
    Json::Array control;
    for (const auto& c : controls) {
        Json::Object o;
        if (c->outbound)
            o.emplace_back("host", Json(c->host->text));
        o.emplace_back("peer_address", Json(c->address));
        o.emplace_back("kind", Json(c->persistent || !c->bound.empty() ? "persistent" : "on_demand"));
        o.emplace_back("direction", Json(c->outbound ? "outbound" : "inbound"));
        o.emplace_back("state", Json(cstates[static_cast<std::size_t>(c->state)]));
        control.emplace_back(std::move(o));
    }
    return {{"connections", Json(Json::Object{{"active", Json(std::uint64_t{active})},
                                              {"max", Json(config.general.max_connections)}})},
            {"data", Json(std::move(data))},
            {"control", Json(std::move(control))}};
}

// ---------------------------------------------------------------------------------------------------------------

Engine::Engine(const Config& config, EngineDeps deps) : impl_(std::make_unique<Impl>(config, std::move(deps))) {}

Engine::~Engine() = default;

Status Engine::start()
{
    return impl_->start();
}

void Engine::stop(std::function<void()> done)
{
    impl_->stop(std::move(done));
}

Json::Object Engine::status() const
{
    return impl_->status();
}

} // namespace swp
