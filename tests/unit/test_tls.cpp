// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/crypto.hpp"
#include "core/keys.hpp"
#include "core/tls.hpp"

#include <gtest/gtest.h>

using namespace swp;

namespace {

TlsIdentity identity()
{
    auto pair = crypto::generate_key_pair();
    auto id = make_identity(pair->private_key);
    EXPECT_TRUE(id);
    return *id;
}

// Moves bytes until neither side has output.
void shuttle(TlsSession& a, TlsSession& b)
{
    for (int i = 0; i < 20; ++i) {
        auto x = a.take_output();
        auto y = b.take_output();
        if (x.empty() && y.empty())
            return;
        if (!x.empty())
            b.receive(x);
        if (!y.empty())
            a.receive(y);
    }
}

} // namespace

TEST(Tls, CertificateCarriesTheKey)
{
    auto id = identity();
    EXPECT_EQ(id.fingerprint, fingerprint(id.public_key));
    auto key = ed25519_key_of_certificate(id.certificate);
    ASSERT_TRUE(key);
    EXPECT_EQ(*key, id.public_key);
    EXPECT_FALSE(id.key_der.empty());
}

TEST(Tls, HandshakeDataExporterAndClose)
{
    auto server_id = identity();
    auto client_id = identity();
    auto other = identity();
    auto server = make_server_session([&](const std::string& sni) -> const TlsIdentity* {
        if (sni == server_id.fingerprint)
            return &server_id;
        return sni == other.fingerprint ? &other : nullptr;
    });
    auto client = make_client_session(client_id, server_id.fingerprint);
    EXPECT_EQ(client->state(), TlsSession::State::handshaking);
    EXPECT_FALSE(client->export_keying_material("x", 32));
    client->write(as_bytes("too early"));
    shuttle(*client, *server);
    ASSERT_EQ(client->state(), TlsSession::State::established) << client->failure();
    ASSERT_EQ(server->state(), TlsSession::State::established) << server->failure();
    EXPECT_EQ(*client->peer_key(), server_id.public_key);
    EXPECT_EQ(*server->peer_key(), client_id.public_key);
    EXPECT_EQ(server->server_name(), server_id.fingerprint);
    EXPECT_EQ(server->identity(), &server_id);
    EXPECT_EQ(client->identity(), &client_id);
    auto e1 = client->export_keying_material("EXPORTER-test", 32);
    auto e2 = server->export_keying_material("EXPORTER-test", 32);
    ASSERT_TRUE(e1 && e2);
    EXPECT_EQ(*e1, *e2);
    EXPECT_NE(*e1, *client->export_keying_material("EXPORTER-other", 32));

    Bytes big(100000, 0x5A);
    client->write(big);
    shuttle(*client, *server);
    EXPECT_EQ(server->read(), big);
    server->write(as_bytes("pong"));
    shuttle(*client, *server);
    auto r = client->read();
    EXPECT_EQ(std::string(r.begin(), r.end()), "pong");

    client->shutdown();
    shuttle(*client, *server);
    EXPECT_EQ(server->state(), TlsSession::State::closed);
    server->receive(as_bytes("ignored"));
    EXPECT_EQ(server->state(), TlsSession::State::closed);
    EXPECT_TRUE(server->failure().empty());
}

TEST(Tls, UnknownSniFails)
{
    auto server_id = identity();
    auto client_id = identity();
    auto server = make_server_session([](const std::string&) -> const TlsIdentity* { return nullptr; });
    auto client = make_client_session(client_id, server_id.fingerprint);
    shuttle(*client, *server);
    EXPECT_EQ(server->state(), TlsSession::State::failed);
    EXPECT_EQ(server->failure(), "unknown server name");
}

TEST(Tls, WrongCertificateFailsOnClientCheck)
{
    // The server presents a different key than the client expects: the handshake succeeds, the caller compares.
    auto server_id = identity();
    auto client_id = identity();
    auto server = make_server_session([&](const std::string&) { return &server_id; });
    auto client = make_client_session(client_id, "kother");
    shuttle(*client, *server);
    ASSERT_EQ(client->state(), TlsSession::State::established);
    EXPECT_EQ(*client->peer_key(), server_id.public_key);
}

TEST(Tls, GarbageInput)
{
    auto server = make_server_session([](const std::string&) -> const TlsIdentity* { return nullptr; });
    server->receive(as_bytes("GET"));
    EXPECT_EQ(server->state(), TlsSession::State::handshaking);
    server->receive(as_bytes(" / HTTP/1.1\r\n"));
    EXPECT_EQ(server->state(), TlsSession::State::failed);
    EXPECT_EQ(server->failure(), "not a TLS handshake");

    auto big = make_server_session([](const std::string&) -> const TlsIdentity* { return nullptr; });
    Bytes rec = {0x16, 0x03, 0x01, 0xFF, 0xFF};
    big->receive(rec);
    EXPECT_EQ(big->failure(), "client hello too large");

    auto nosni = make_server_session([](const std::string&) -> const TlsIdentity* { return nullptr; });
    Bytes junk = {0x16, 0x03, 0x01, 0x00, 0x04, 1, 0, 0, 0};
    nosni->receive(ByteView(junk.data(), 7));
    EXPECT_EQ(nosni->state(), TlsSession::State::handshaking);
    nosni->receive(ByteView(junk.data() + 7, 2));
    EXPECT_EQ(nosni->failure(), "no server name");

    auto client_id = identity();
    auto client = make_client_session(client_id, "kx");
    client->take_output();
    Bytes alert = {0x15, 0x03, 0x03, 0x00, 0x02, 0x02, 0x28};
    client->receive(alert);
    EXPECT_EQ(client->state(), TlsSession::State::failed);
}

TEST(Tls, CorruptRecordAfterHandshake)
{
    auto server_id = identity();
    auto client_id = identity();
    auto server = make_server_session([&](const std::string&) { return &server_id; });
    auto client = make_client_session(client_id, server_id.fingerprint);
    shuttle(*client, *server);
    client->write(as_bytes("data"));
    auto out = client->take_output();
    out.back() ^= 1;
    server->receive(out);
    EXPECT_EQ(server->state(), TlsSession::State::failed);
    server->write(as_bytes("x"));
    server->shutdown();
}

TEST(Der, RejectsOtherStructures)
{
    auto id = identity();
    auto der = id.certificate;
    EXPECT_FALSE(ed25519_key_of_certificate({}));
    EXPECT_FALSE(ed25519_key_of_certificate(Bytes{0x31, 0x00}));
    EXPECT_FALSE(ed25519_key_of_certificate(Bytes{0x30, 0x80}));
    EXPECT_FALSE(ed25519_key_of_certificate(Bytes{0x30, 0x84, 1, 1, 1, 1}));
    EXPECT_FALSE(ed25519_key_of_certificate(Bytes{0x30, 0x82, 0x01}));
    EXPECT_FALSE(ed25519_key_of_certificate(Bytes{0x30, 0x05, 1}));
    EXPECT_FALSE(ed25519_key_of_certificate(Bytes{0x30, 0x02, 0x31, 0x00}));
    EXPECT_FALSE(ed25519_key_of_certificate(Bytes{0x30, 0x02, 0x30, 0x00}));
    EXPECT_FALSE(ed25519_key_of_certificate(Bytes{0x30, 0x04, 0x30, 0x02, 0xA0, 0x05}));
    // Change the OID's last byte (0x70 -> 0x71: X448).
    auto oid = der;
    for (std::size_t i = 0; i + 4 < oid.size(); ++i)
        if (oid[i] == 0x06 && oid[i + 1] == 0x03 && oid[i + 2] == 0x2B && oid[i + 3] == 0x65 && oid[i + 4] == 0x70)
            oid[i + 4] = 0x71;
    EXPECT_FALSE(ed25519_key_of_certificate(oid));
    // A bit string with unused bits.
    auto bits = der;
    for (std::size_t i = 0; i + 2 < bits.size(); ++i)
        if (bits[i] == 0x03 && bits[i + 1] == 0x21 && bits[i + 2] == 0x00) {
            bits[i + 2] = 1;
            break;
        }
    EXPECT_FALSE(ed25519_key_of_certificate(bits));
    // Truncated inside the TBS.
    Bytes cut(der.begin(), der.begin() + 40);
    cut[1] = 0x81;
    cut[2] = 37;
    EXPECT_FALSE(ed25519_key_of_certificate(cut));
}
