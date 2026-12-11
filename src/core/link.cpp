// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/link.hpp"
#include "core/keys.hpp"

namespace swp {

std::string_view end_name(Link::End end)
{
    constexpr std::string_view names[] = {"closed", "error", "timeout", "keepalive", "protocol", "auth"};
    return names[static_cast<std::size_t>(end)];
}

std::shared_ptr<Link> Link::outbound(Loop& loop, StreamPtr stream, const TlsIdentity& own, const Key32& expected,
                                     const Preface& preface, const Timing& timing, Owner* owner)
{
    std::shared_ptr<Link> link(
        new Link(loop, std::move(stream), make_client_session(own, fingerprint(expected)), true, timing));
    link->owner_ = owner;
    link->expected_ = expected;
    link->preface_ = preface;
    link->kind_ = preface.kind;
    link->start();
    return link;
}

std::shared_ptr<Link> Link::inbound(Loop& loop, StreamPtr stream, IdentitySelector select, const Timing& timing,
                                    Acceptor* acceptor)
{
    std::shared_ptr<Link> link(
        new Link(loop, std::move(stream), make_server_session(std::move(select)), false, timing));
    link->acceptor_ = acceptor;
    link->start();
    return link;
}

Link::Link(Loop& loop, StreamPtr stream, std::unique_ptr<TlsSession> tls, bool outbound, const Timing& timing)
    : loop_(loop), stream_(std::move(stream)), tls_(std::move(tls)), outbound_(outbound), timing_(timing),
      peer_(stream_->peer())
{
}

Link::~Link()
{
    stop_timers();
}

void Link::start()
{
    auto now = loop_.now();
    auto delay = timing_.deadline > now ? std::chrono::duration_cast<Millis>(timing_.deadline - now) : Millis(0);
    std::weak_ptr<Link> weak = weak_from_this();
    deadline_timer_ = loop_.add_timer(delay, [weak] {
        if (auto self = weak.lock()) {
            self->deadline_timer_ = 0;
            self->finish(End::timeout, "no preface");
        }
    });
    stream_->start(this);
    flush();
}

void Link::stop_timers()
{
    for (auto* t : {&deadline_timer_, &ping_timer_, &silence_timer_}) {
        if (*t)
            loop_.cancel_timer(*t);
        *t = 0;
    }
}

void Link::flush()
{
    auto out = tls_->take_output();
    if (!out.empty())
        stream_->write(out);
}

void Link::on_data(ByteView data)
{
    auto self = shared_from_this();
    tls_->receive(data);
    flush();
    if (stage_ == Stage::tls) {
        if (tls_->state() == TlsSession::State::handshaking)
            return;
        if (tls_->state() != TlsSession::State::established)
            return finish(End::auth, tls_->failure().empty() ? "handshake" : tls_->failure());
        if (outbound_) {
            if (tls_->peer_key() != expected_)
                return finish(End::auth, "unexpected key");
            tls_->write(encode_preface(preface_));
            flush();
            stage_ = Stage::reply;
        } else {
            std::string reason;
            if (!acceptor_->link_authenticate(*this, reason))
                return finish(End::auth, reason);
            stage_ = Stage::preface;
        }
    }
    auto plain = tls_->read();
    input_.insert(input_.end(), plain.begin(), plain.end());
    process();
    if (ended_)
        return;
    if (tls_->state() == TlsSession::State::closed)
        finish(End::closed, "");
    else if (tls_->state() == TlsSession::State::failed)
        finish(End::error, tls_->failure());
}

void Link::on_end(bool error)
{
    auto self = shared_from_this();
    // During the handshake any end is a failed handshake (CTL-3).
    finish(stage_ == Stage::tls ? End::auth : End::error, error ? "connection error" : "connection closed");
}

void Link::on_drained()
{
    if (owner_)
        owner_->link_drained(*this);
}

void Link::process()
{
    while (!ended_ && step()) {
    }
}

bool Link::step()
{
    if (stage_ == Stage::preface)
        return step_preface();
    if (stage_ == Stage::reply)
        return step_reply();
    return stage_ == Stage::frames && step_frame();
}

bool Link::step_preface()
{
    Preface p;
    std::size_t used = 0;
    auto r = parse_preface(input_, p, used);
    if (r == Parse::more)
        return false;
    if (r == Parse::bad) {
        finish(End::protocol, "preface");
        return false;
    }
    input_.erase(input_.begin(), input_.begin() + static_cast<std::ptrdiff_t>(used));
    preface_ = p;
    kind_ = p.kind;
    if (!negotiate(p.ver_min, p.ver_max, protocol_version, protocol_version)) {
        PrefaceReply no;
        no.kind = p.kind;
        no.status = static_cast<std::uint16_t>(Reason::protocol_version);
        tls_->write(encode_reply(no));
        finish(End::protocol, "version");
        return false;
    }
    stage_ = Stage::answer;
    acceptor_->link_preface(*this, p);
    return true;
}

bool Link::step_reply()
{
    PrefaceReply r;
    std::size_t used = 0;
    auto parsed = parse_reply(input_, preface_.resume, r, used);
    if (parsed == Parse::more)
        return false;
    if (parsed == Parse::bad || r.kind != preface_.kind) {
        finish(End::protocol, "reply");
        return false;
    }
    input_.erase(input_.begin(), input_.begin() + static_cast<std::ptrdiff_t>(used));
    if (r.status == 0)
        begin_frames();
    owner_->link_reply(*this, r);
    if (r.status != 0)
        abort();
    return true;
}

bool Link::step_frame()
{
    if (paused_)
        return false;
    decoder_.feed(input_);
    input_.clear();
    auto f = decoder_.next();
    if (!f)
        return false;
    last_rx_ = loop_.now();
    if (!frame_valid(*f, kind_)) {
        finish(End::protocol, "frame");
        return false;
    }
    if (f->type == FrameType::ping)
        send(FrameType::pong, f->payload);
    else
        owner_->link_frame(*this, *f);
    return true;
}

void Link::reply(const PrefaceReply& reply, Owner* owner)
{
    acceptor_ = nullptr;
    owner_ = owner;
    tls_->write(encode_reply(reply));
    if (reply.status != 0) {
        close();
        return;
    }
    flush();
    begin_frames();
    process();
}

void Link::begin_frames()
{
    stage_ = Stage::frames;
    loop_.cancel_timer(deadline_timer_);
    deadline_timer_ = 0;
    last_rx_ = loop_.now();
    schedule_ping();
    arm_silence(timing_.keepalive_timeout);
}

void Link::schedule_ping()
{
    std::weak_ptr<Link> weak = weak_from_this();
    ping_timer_ = loop_.add_timer(timing_.keepalive_interval, [weak] {
        if (auto self = weak.lock()) {
            self->send(FrameType::ping);
            self->schedule_ping();
        }
    });
}

void Link::arm_silence(Millis delay)
{
    std::weak_ptr<Link> weak = weak_from_this();
    silence_timer_ = loop_.add_timer(delay, [weak] {
        auto self = weak.lock(); // timers end with the link
        self->silence_timer_ = 0;
        if (self->paused_)
            return;
        auto quiet = std::chrono::duration_cast<Millis>(self->loop_.now() - self->last_rx_);
        if (quiet >= self->timing_.keepalive_timeout)
            self->finish(End::keepalive, "");
        else
            self->arm_silence(self->timing_.keepalive_timeout - quiet);
    });
}

void Link::send(FrameType type, ByteView payload)
{
    if (ended_)
        return;
    tls_->write(encode_frame(type, payload));
    flush();
}

void Link::pause(bool paused)
{
    paused_ = paused;
    stream_->pause(paused);
    if (paused)
        return;
    last_rx_ = loop_.now();
    if (!silence_timer_)
        arm_silence(timing_.keepalive_timeout);
    auto self = shared_from_this();
    process();
}

std::optional<Bytes> Link::exporter(std::string_view label, std::size_t length)
{
    return tls_->export_keying_material(label, length);
}

bool Link::stop()
{
    if (ended_)
        return false;
    ended_ = true;
    owner_ = nullptr;
    acceptor_ = nullptr;
    stop_timers();
    return true;
}

void Link::close()
{
    if (!stop())
        return;
    tls_->shutdown();
    flush();
    stream_->close();
}

void Link::abort()
{
    if (stop())
        stream_->abort();
}

void Link::finish(End end, const std::string& detail)
{
    auto* owner = owner_;
    auto* acceptor = acceptor_;
    close();
    if (owner)
        owner->link_end(*this, end, detail);
    else
        acceptor->link_failed(*this, end, detail);
}

} // namespace swp
