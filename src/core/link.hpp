// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

// One TCP+TLS connection: handshake, preface (FRM-1, FRM-2), frames (FRM-3, FRM-4) and keepalive (FRM-5).

#include "core/protocol.hpp"
#include "core/runtime.hpp"
#include "core/tls.hpp"

#include <memory>
#include <optional>
#include <string>

namespace swp {

class Link : public std::enable_shared_from_this<Link>, private Stream::Handler {
public:
    enum class End : std::uint8_t {
        closed,    // close_notify of the peer
        error,     // TCP or TLS error
        timeout,   // no preface or reply within connect_timeout (CON-4, CON-5)
        keepalive, // FRM-5
        protocol,  // FRM-2, FRM-4
        auth,      // TLS-7
    };

    // Inbound links until reply().
    class Acceptor {
    public:
        virtual ~Acceptor() = default;
        // After the handshake (TLS-5, TLS-6); false ends the link with End::auth.
        virtual bool link_authenticate(Link&, std::string& reason) = 0;
        // The acceptor answers with reply().
        virtual void link_preface(Link&, const Preface&) = 0;
        // The link ended before reply().
        virtual void link_failed(Link&, End, const std::string& detail) = 0;
    };

    class Owner {
    public:
        virtual ~Owner() = default;
        // Outbound: the answer; with status != 0 the owner closes.
        virtual void link_reply(Link&, const PrefaceReply&) = 0;
        // Valid frames; PING is answered by the link.
        virtual void link_frame(Link&, const Frame&) = 0;
        // The link ended by itself; no further calls.
        virtual void link_end(Link&, End, const std::string& detail) = 0;
        virtual void link_drained(Link&) = 0;
    };

    struct Timing {
        TimePoint deadline;       // for the preface (CON-4, CON-5)
        Millis keepalive_interval{15000};
        Millis keepalive_timeout{60000};
    };

    static std::shared_ptr<Link> outbound(Loop& loop, StreamPtr stream, const TlsIdentity& own, const Key32& expected,
                                          const Preface& preface, const Timing& timing, Owner* owner);
    static std::shared_ptr<Link> inbound(Loop& loop, StreamPtr stream, IdentitySelector select, const Timing& timing,
                                         Acceptor* acceptor);

    ~Link() override;
    Link(const Link&) = delete;
    Link& operator=(const Link&) = delete;

    // Inbound: answers the preface; status != 0 closes afterwards, otherwise owner takes over.
    void reply(const PrefaceReply& reply, Owner* owner = nullptr);
    void send(FrameType type, ByteView payload = {});
    // Sends close_notify and closes; no further calls.
    void close();
    // Closes at once; no further calls.
    void abort();
    // Back pressure (DAT-11); keepalive_timeout is suspended while paused.
    void pause(bool paused);

    bool outbound() const { return outbound_; }
    bool ended() const { return ended_; }
    ChannelKind kind() const { return kind_; }
    std::optional<Key32> peer_key() const { return tls_->peer_key(); }
    const std::string& server_name() const { return tls_->server_name(); }
    const TlsIdentity* identity() const { return tls_->identity(); }
    const std::string& peer() const { return peer_; }
    std::optional<Bytes> exporter(std::string_view label, std::size_t length);

private:
    enum class Stage : std::uint8_t { tls, preface, reply, answer, frames };

    Link(Loop& loop, StreamPtr stream, std::unique_ptr<TlsSession> tls, bool outbound, const Timing& timing);
    void start();
    void on_data(ByteView data) override;
    void on_end(bool error) override;
    void on_drained() override;
    void flush();
    void process();
    bool step();
    bool step_preface();
    bool step_reply();
    bool step_frame();
    bool stop();
    void begin_frames();
    void schedule_ping();
    void arm_silence(Millis delay);
    void finish(End end, const std::string& detail);
    void stop_timers();

    Loop& loop_;
    StreamPtr stream_;
    std::unique_ptr<TlsSession> tls_;
    bool outbound_;
    Timing timing_;
    Owner* owner_ = nullptr;
    Acceptor* acceptor_ = nullptr;
    std::string peer_;
    Stage stage_ = Stage::tls;
    Preface preface_; // outbound: sent; inbound: received
    ChannelKind kind_ = ChannelKind::control;
    std::optional<Key32> expected_;
    Bytes input_;
    FrameDecoder decoder_;
    bool paused_ = false;
    bool ended_ = false;
    TimePoint last_rx_{};
    Loop::TimerId deadline_timer_ = 0;
    Loop::TimerId ping_timer_ = 0;
    Loop::TimerId silence_timer_ = 0;
};

std::string_view end_name(Link::End end);

} // namespace swp
