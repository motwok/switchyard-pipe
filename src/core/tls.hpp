// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

// TLS 1.3 over memory buffers (TLS-1 .. TLS-10); implemented in tls/tls_wolfssl.cpp.

#include "core/bytes.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace swp {

// Own key with its in-memory certificate (S-03, KEY-5).
struct TlsIdentity {
    Key32 private_key{};
    Key32 public_key{};
    std::string fingerprint;
    Bytes certificate; // DER
    Bytes key_der;     // RFC 8410 private key
};

// Creates the self-signed certificate; none if the library fails.
std::optional<TlsIdentity> make_identity(const Key32& private_key);

class TlsSession {
public:
    enum class State { handshaking, established, closed, failed };

    virtual ~TlsSession() = default;
    // Ciphertext from the peer.
    virtual void receive(ByteView cipher) = 0;
    // Ciphertext for the peer.
    virtual Bytes take_output() = 0;
    // Plaintext from the peer; reading stops after close_notify (state closed).
    virtual Bytes read() = 0;
    virtual void write(ByteView plain) = 0;
    // Sends close_notify.
    virtual void shutdown() = 0;
    virtual State state() const = 0;
    // After the handshake: the peer's Ed25519 key (KEY-6).
    virtual std::optional<Key32> peer_key() const = 0;
    // Server side: the SNI of the client.
    virtual const std::string& server_name() const = 0;
    // The own identity used (server: chosen by SNI).
    virtual const TlsIdentity* identity() const = 0;
    // RFC 8446, 7.5 with empty context (CTL-8).
    virtual std::optional<Bytes> export_keying_material(std::string_view label, std::size_t length) = 0;
    // Reason of a failure for the log.
    virtual std::string failure() const = 0;
};

// Connecting side: presents own, expects the peer key in sni (TLS-3).
std::unique_ptr<TlsSession> make_client_session(const TlsIdentity& own, const std::string& sni);
// Accepting side: select returns the identity for an SNI or nullptr (TLS-4).
using IdentitySelector = std::function<const TlsIdentity*(const std::string& sni)>;
std::unique_ptr<TlsSession> make_server_session(IdentitySelector select);

// SubjectPublicKeyInfo of an Ed25519 certificate (DER); none for other key types.
std::optional<Key32> ed25519_key_of_certificate(ByteView der);

} // namespace swp
