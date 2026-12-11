// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/protocol.hpp"

#include <gtest/gtest.h>

using namespace swp;

TEST(Protocol, ReasonNames)
{
    EXPECT_EQ(reason_name(0), "OK");
    EXPECT_EQ(reason_name(4), "MAX_CONNECTIONS_REACHED");
    EXPECT_EQ(reason_name(9), "PROTOCOL_ERROR");
    EXPECT_EQ(reason_name(77), "77");
}

TEST(Protocol, ControlPreface)
{
    Preface p;
    auto b = encode_preface(p);
    EXPECT_EQ(to_hex(b), "53595031000100014"
                         "3");
    Preface q;
    std::size_t used = 0;
    EXPECT_EQ(parse_preface(ByteView(b.data(), 8), q, used), Parse::more);
    EXPECT_EQ(parse_preface(b, q, used), Parse::ok);
    EXPECT_EQ(used, 9u);
    EXPECT_EQ(q.kind, ChannelKind::control);
}

TEST(Protocol, DataPreface)
{
    Preface p;
    p.kind = ChannelKind::data;
    p.conn_id[0] = 7;
    p.resume = true;
    p.received = 1234;
    auto b = encode_preface(p);
    EXPECT_EQ(b.size(), 34u);
    Preface q;
    std::size_t used = 0;
    EXPECT_EQ(parse_preface(ByteView(b.data(), 20), q, used), Parse::more);
    EXPECT_EQ(parse_preface(b, q, used), Parse::ok);
    EXPECT_EQ(used, 34u);
    EXPECT_EQ(q.conn_id[0], 7);
    EXPECT_TRUE(q.resume);
    EXPECT_EQ(q.received, 1234u);
    b[25] = 2;
    EXPECT_EQ(parse_preface(b, q, used), Parse::bad);
    b[0] = 'X';
    EXPECT_EQ(parse_preface(b, q, used), Parse::bad);
    b[0] = 'S';
    b[8] = 'Q';
    EXPECT_EQ(parse_preface(b, q, used), Parse::bad);
}

TEST(Protocol, Replies)
{
    PrefaceReply r;
    r.kind = ChannelKind::data;
    r.received = 99;
    auto b = encode_reply(r);
    PrefaceReply q;
    std::size_t used = 0;
    EXPECT_EQ(parse_reply(ByteView(b.data(), 10), true, q, used), Parse::more);
    EXPECT_EQ(parse_reply(ByteView(b.data(), 12), true, q, used), Parse::more);
    EXPECT_EQ(parse_reply(b, true, q, used), Parse::ok);
    EXPECT_EQ(used, 19u);
    EXPECT_EQ(*q.received, 99u);
    PrefaceReply n;
    n.status = 6;
    n.kind = ChannelKind::data;
    auto c = encode_reply(n);
    EXPECT_EQ(parse_reply(c, true, q, used), Parse::ok);
    EXPECT_EQ(used, 11u);
    EXPECT_EQ(q.status, 6);
    c[0] = 0;
    EXPECT_EQ(parse_reply(c, false, q, used), Parse::bad);
}

TEST(Protocol, Negotiate)
{
    EXPECT_EQ(negotiate(1, 1, 1, 1), 1);
    EXPECT_EQ(negotiate(1, 3, 2, 5), 3);
    EXPECT_FALSE(negotiate(1, 1, 2, 2));
}

TEST(Protocol, FrameDecoder)
{
    FrameDecoder d;
    auto a = encode_frame(FrameType::data, as_bytes("hello"));
    auto b = encode_frame(FrameType::fin);
    d.feed(ByteView(a.data(), 2));
    EXPECT_FALSE(d.next());
    d.feed(ByteView(a.data() + 2, 4));
    EXPECT_FALSE(d.next());
    d.feed(ByteView(a.data() + 6, a.size() - 6));
    d.feed(b);
    auto f = d.next();
    ASSERT_TRUE(f);
    EXPECT_EQ(f->type, FrameType::data);
    EXPECT_EQ(std::string(f->payload.begin(), f->payload.end()), "hello");
    auto g = d.next();
    ASSERT_TRUE(g);
    EXPECT_EQ(g->type, FrameType::fin);
    EXPECT_EQ(d.buffered(), 0u);
    d.feed(b);
    EXPECT_TRUE(d.next());
}

TEST(Protocol, FrameDecoderCompacts)
{
    FrameDecoder d;
    Bytes big(60000, 1);
    auto f = encode_frame(FrameType::data, big);
    d.feed(f);
    d.feed(f);
    d.feed(ByteView(f.data(), 1));
    EXPECT_TRUE(d.next());
    EXPECT_TRUE(d.next());
    EXPECT_FALSE(d.next());
    EXPECT_EQ(d.buffered(), 1u);
}

TEST(Protocol, FrameValidity)
{
    auto C = ChannelKind::control;
    auto D = ChannelKind::data;
    EXPECT_TRUE(frame_valid({FrameType::ping, Bytes(8)}, C));
    EXPECT_FALSE(frame_valid({FrameType::pong, Bytes(9)}, D));
    EXPECT_TRUE(frame_valid({FrameType::request, Bytes(85)}, C));
    EXPECT_FALSE(frame_valid({FrameType::request, Bytes(85)}, D));
    EXPECT_TRUE(frame_valid({FrameType::accept, Bytes(20)}, C));
    EXPECT_TRUE(frame_valid({FrameType::reject, Bytes(18)}, C));
    Bytes ann(97);
    ann[0] = 1;
    EXPECT_TRUE(frame_valid({FrameType::announce, ann}, C));
    ann[0] = 2;
    EXPECT_FALSE(frame_valid({FrameType::announce, ann}, C));
    EXPECT_FALSE(frame_valid({FrameType::announce, Bytes{}}, C));
    EXPECT_FALSE(frame_valid({FrameType::announce, Bytes(1)}, C));
    EXPECT_TRUE(frame_valid({FrameType::opened, {}}, D));
    EXPECT_TRUE(frame_valid({FrameType::fin, {}}, D));
    EXPECT_TRUE(frame_valid({FrameType::fin_ack, {}}, D));
    EXPECT_FALSE(frame_valid({FrameType::opened, {}}, C));
    EXPECT_TRUE(frame_valid({FrameType::failed, Bytes(2)}, D));
    EXPECT_TRUE(frame_valid({FrameType::abort, Bytes(2)}, D));
    EXPECT_TRUE(frame_valid({FrameType::data, Bytes(0)}, D));
    EXPECT_FALSE(frame_valid({FrameType::data, Bytes(1)}, C));
    EXPECT_TRUE(frame_valid({FrameType::ack, Bytes(8)}, D));
    EXPECT_FALSE(frame_valid({static_cast<FrameType>(0x99), {}}, D));
}

TEST(Protocol, Payloads)
{
    Request r;
    r.conn_id[15] = 1;
    r.client_key[0] = 2;
    r.server_key[31] = 3;
    r.mode = PipeMode::datagram;
    r.recover_timeout = 300;
    auto rb = encode(r);
    EXPECT_EQ(rb.size(), 85u);
    auto rr = decode_request(rb);
    ASSERT_TRUE(rr);
    EXPECT_EQ(rr->conn_id, r.conn_id);
    EXPECT_EQ(rr->client_key, r.client_key);
    EXPECT_EQ(rr->server_key, r.server_key);
    EXPECT_EQ(rr->mode, PipeMode::datagram);
    EXPECT_EQ(rr->recover_timeout, 300u);
    rb[80] = 2;
    EXPECT_FALSE(decode_request(rb));
    rb.pop_back();
    EXPECT_FALSE(decode_request(rb));

    Accept a{r.conn_id, 60};
    auto ab = decode_accept(encode(a));
    ASSERT_TRUE(ab);
    EXPECT_EQ(ab->recover_timeout, 60u);
    EXPECT_FALSE(decode_accept(Bytes(19)));

    Reject j{r.conn_id, 4};
    auto jb = decode_reject(encode(j));
    ASSERT_TRUE(jb);
    EXPECT_EQ(jb->code, 4);
    EXPECT_FALSE(decode_reject(Bytes(17)));

    std::vector<Announcement> list(2);
    list[1].key[0] = 9;
    list[1].signature[63] = 8;
    auto lb = decode_announce(encode_announce(list));
    ASSERT_TRUE(lb);
    ASSERT_EQ(lb->size(), 2u);
    EXPECT_EQ((*lb)[1].key[0], 9);
    EXPECT_EQ((*lb)[1].signature[63], 8);
    EXPECT_FALSE(decode_announce(Bytes{0}));
    EXPECT_FALSE(decode_announce(Bytes{1, 2}));

    EXPECT_EQ(*decode_code(encode_code(5)), 5);
    EXPECT_FALSE(decode_code(Bytes(3)));
    EXPECT_EQ(*decode_counter(encode_counter(1ull << 40)), 1ull << 40);
    EXPECT_FALSE(decode_counter(Bytes(7)));
}

TEST(Protocol, AnnounceMessage)
{
    Bytes exp(32, 0xAA);
    Key32 key{};
    key[0] = 1;
    auto m = announce_message(exp, key);
    std::string head(m.begin(), m.begin() + 27);
    EXPECT_EQ(head, "switchyard-pipe announce v1");
    EXPECT_EQ(m[27], 0);
    EXPECT_EQ(m.size(), 28u + 32 + 32);
    EXPECT_EQ(m[28], 0xAA);
    EXPECT_EQ(m[60], 1);
}
