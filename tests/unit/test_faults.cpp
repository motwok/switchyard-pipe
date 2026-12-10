// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/crypto.hpp"
#include "core/fault.hpp"
#include "core/tls.hpp"

#include <gtest/gtest.h>

using namespace swp;

namespace {

struct Fault {
    explicit Fault(std::string_view point) { test::set_fault(point); }
    ~Fault() { test::set_fault({}); }
};

TlsIdentity identity()
{
    return *make_identity(crypto::generate_key_pair()->private_key);
}

void shuttle(TlsSession& a, TlsSession& b)
{
    for (int i = 0; i < 20; ++i) {
        auto x = a.take_output();
        auto y = b.take_output();
        if (x.empty() && y.empty())
            return;
        b.receive(x);
        a.receive(y);
    }
}

} // namespace

TEST(Faults, Crypto)
{
    Key32 k{};
    {
        Fault f("rng");
        EXPECT_FALSE(crypto::random_bytes(k));
        EXPECT_FALSE(crypto::generate_key_pair());
    }
    {
        Fault f("ed25519");
        EXPECT_FALSE(crypto::generate_key_pair());
        EXPECT_FALSE(crypto::sign(k, as_bytes("m")));
        EXPECT_FALSE(make_identity(k));
    }
    Fault f("cert");
    EXPECT_FALSE(make_identity(k));
}

TEST(Faults, Context)
{
    auto id = identity();
    Fault f("ctx");
    auto c = make_client_session(id, "kx");
    EXPECT_EQ(c->state(), TlsSession::State::failed);
    EXPECT_EQ(c->failure(), "context");
}

TEST(Faults, CachedContextAndPeerChecks)
{
    auto server_id = identity();
    auto client_id = identity();
    for (const char* point : {"chain", "peer_key", "write"}) {
        auto server = make_server_session([&](const std::string&) { return &server_id; });
        auto client = make_client_session(client_id, server_id.fingerprint);
        Fault f(point);
        shuttle(*client, *server);
        if (std::string(point) == "write") {
            client->write(as_bytes("x"));
            EXPECT_EQ(client->failure(), "write");
        } else {
            EXPECT_EQ(client->state(), TlsSession::State::failed) << point;
        }
    }
}
