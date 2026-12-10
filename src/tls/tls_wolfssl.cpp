// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/crypto.hpp"
#include "core/fault.hpp"
#include "core/keys.hpp"
#include "core/tls.hpp"
#include "tls/wolfssl.hpp"

#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>
#include <utility>

namespace swp {

namespace {

constexpr std::size_t max_client_hello = 16384 + 5;

int accept_any(int, WOLFSSL_X509_STORE_CTX*)
{
    return 1; // KEY-6: only the key counts; it is checked after the handshake
}

struct Buffers {
    Bytes in;
    std::size_t in_pos = 0;
    Bytes out;
};

int io_recv(WOLFSSL*, char* buf, int sz, void* ctx)
{
    auto* b = static_cast<Buffers*>(ctx);
    std::size_t avail = b->in.size() - b->in_pos;
    if (avail == 0)
        return WOLFSSL_CBIO_ERR_WANT_READ;
    std::size_t n = std::min(avail, static_cast<std::size_t>(sz));
    std::memcpy(buf, b->in.data() + b->in_pos, n);
    b->in_pos += n;
    if (b->in_pos == b->in.size()) {
        b->in.clear();
        b->in_pos = 0;
    }
    return static_cast<int>(n);
}

int io_send(WOLFSSL*, char* buf, int sz, void* ctx)
{
    auto* b = static_cast<Buffers*>(ctx);
    b->out.insert(b->out.end(), buf, buf + sz);
    return sz;
}

// One context per identity and role, kept for the life of the process.
WOLFSSL_CTX* context_for(const TlsIdentity& id, bool server)
{
    static std::mutex mutex;
    static std::map<std::pair<std::string, bool>, WOLFSSL_CTX*> contexts;
    std::lock_guard lock(mutex);
    auto key = std::make_pair(id.fingerprint, server);
    auto it = contexts.find(key);
    if (it != contexts.end())
        return it->second;
    wolf::init();
    WOLFSSL_CTX* ctx = wolfSSL_CTX_new(server ? wolfTLSv1_3_server_method() : wolfTLSv1_3_client_method());
    int groups[] = {WOLFSSL_ECC_X25519};
    if (SWP_FAULT("ctx") || !ctx || wolfSSL_CTX_set_cipher_list(ctx, "TLS13-AES128-GCM-SHA256") != WOLFSSL_SUCCESS ||
        wolfSSL_CTX_set_groups(ctx, groups, 1) != WOLFSSL_SUCCESS ||
        wolfSSL_CTX_use_certificate_buffer(ctx, id.certificate.data(), static_cast<long>(id.certificate.size()),
                                           WOLFSSL_FILETYPE_ASN1) != WOLFSSL_SUCCESS ||
        wolfSSL_CTX_use_PrivateKey_buffer(ctx, id.key_der.data(), static_cast<long>(id.key_der.size()),
                                          WOLFSSL_FILETYPE_ASN1) != WOLFSSL_SUCCESS) {
        wolfSSL_CTX_free(ctx);
        return nullptr;
    }
    wolfSSL_CTX_set_verify(ctx, server ? WOLFSSL_VERIFY_PEER | WOLFSSL_VERIFY_FAIL_IF_NO_PEER_CERT : WOLFSSL_VERIFY_PEER,
                           accept_any);
    wolfSSL_CTX_SetIORecv(ctx, io_recv);
    wolfSSL_CTX_SetIOSend(ctx, io_send);
    contexts.emplace(key, ctx);
    return ctx;
}

class WolfSession final : public TlsSession {
public:
    WolfSession(bool server, IdentitySelector select) : server_(server), select_(std::move(select)) {}

    ~WolfSession() override
    {
        if (ssl_)
            wolfSSL_free(ssl_);
    }

    bool start_client(const TlsIdentity& own, const std::string& sni)
    {
        identity_ = &own;
        if (!create(own))
            return false;
        wolfSSL_UseSNI(ssl_, WOLFSSL_SNI_HOST_NAME, sni.data(), static_cast<word16>(sni.size()));
        wolfSSL_UseKeyShare(ssl_, WOLFSSL_ECC_X25519);
        pump();
        return true;
    }

    void receive(ByteView cipher) override
    {
        if (state_ == State::failed || state_ == State::closed)
            return;
        buffers_.in.insert(buffers_.in.end(), cipher.begin(), cipher.end());
        pump();
    }

    Bytes take_output() override { return std::exchange(buffers_.out, {}); }

    Bytes read() override { return std::exchange(plain_, {}); }

    void write(ByteView plain) override
    {
        if (state_ != State::established)
            return;
        std::size_t done = 0;
        while (done < plain.size()) {
            int chunk = static_cast<int>(std::min<std::size_t>(plain.size() - done, 16384));
            int n = wolfSSL_write(ssl_, plain.data() + done, chunk);
            if (SWP_FAULT("write") || n <= 0) {
                fail("write");
                return;
            }
            done += static_cast<std::size_t>(n);
        }
    }

    void shutdown() override
    {
        if (ssl_ && state_ == State::established)
            wolfSSL_shutdown(ssl_);
    }

    State state() const override { return state_; }
    std::optional<Key32> peer_key() const override { return peer_key_; }
    const std::string& server_name() const override { return sni_; }
    const TlsIdentity* identity() const override { return identity_; }
    std::string failure() const override { return failure_; }

    std::optional<Bytes> export_keying_material(std::string_view label, std::size_t length) override
    {
        Bytes out(length);
        if (state_ != State::established ||
            wolfSSL_export_keying_material(ssl_, out.data(), length, label.data(), label.size(), nullptr, 0, 0) !=
                WOLFSSL_SUCCESS)
            return std::nullopt;
        return out;
    }

private:
    bool create(const TlsIdentity& id)
    {
        WOLFSSL_CTX* ctx = context_for(id, server_);
        ssl_ = ctx ? wolfSSL_new(ctx) : nullptr;
        if (!ssl_) {
            fail("context");
            return false;
        }
        wolfSSL_SetIOReadCtx(ssl_, &buffers_);
        wolfSSL_SetIOWriteCtx(ssl_, &buffers_);
        wolfSSL_KeepArrays(ssl_); // for the exporter (CTL-8)
        return true;
    }

    void fail(std::string reason)
    {
        state_ = State::failed;
        failure_ = std::move(reason);
    }

    // TLS-4: the certificate follows the SNI of the ClientHello.
    bool choose_identity()
    {
        const Bytes& in = buffers_.in;
        if (in.size() < 5)
            return false;
        if (in[0] != 0x16) {
            fail("not a TLS handshake");
            return false;
        }
        std::size_t record = 5 + ((std::size_t{in[3]} << 8) | in[4]);
        if (record > max_client_hello) {
            fail("client hello too large");
            return false;
        }
        if (in.size() < record)
            return false;
        unsigned char name[256];
        word32 len = sizeof name;
        if (wolfSSL_SNI_GetFromBuffer(in.data(), static_cast<word32>(record), WOLFSSL_SNI_HOST_NAME, name, &len) !=
                WOLFSSL_SUCCESS ||
            len == 0) {
            fail("no server name");
            return false;
        }
        sni_.assign(reinterpret_cast<const char*>(name), len);
        identity_ = select_(sni_);
        if (!identity_) {
            fail("unknown server name");
            return false;
        }
        return create(*identity_);
    }

    void pump()
    {
        if (server_ && !ssl_ && !choose_identity())
            return;
        if (state_ == State::handshaking) {
            int ret = server_ ? wolfSSL_accept(ssl_) : wolfSSL_connect(ssl_);
            if (ret != WOLFSSL_SUCCESS) {
                int err = wolfSSL_get_error(ssl_, ret);
                if (err != WOLFSSL_ERROR_WANT_READ && err != WOLFSSL_ERROR_WANT_WRITE)
                    fail("handshake error " + std::to_string(err));
                return;
            }
            if (!check_peer())
                return;
            state_ = State::established;
        }
        while (state_ == State::established) {
            unsigned char buf[16384];
            int n = wolfSSL_read(ssl_, buf, sizeof buf);
            if (n > 0) {
                plain_.insert(plain_.end(), buf, buf + n);
                continue;
            }
            int err = wolfSSL_get_error(ssl_, n);
            if (err == WOLFSSL_ERROR_WANT_READ || err == WOLFSSL_ERROR_WANT_WRITE)
                return;
            if (err == WOLFSSL_ERROR_ZERO_RETURN)
                state_ = State::closed;
            else
                fail("read error " + std::to_string(err));
        }
    }

    // KEY-6: exactly one certificate with an Ed25519 key.
    bool check_peer()
    {
        WOLFSSL_X509_CHAIN* chain = wolfSSL_get_peer_chain(ssl_);
        if (SWP_FAULT("chain") || !chain || wolfSSL_get_chain_count(chain) != 1) {
            fail("certificate chain");
            return false;
        }
        const unsigned char* der = wolfSSL_get_chain_cert(chain, 0);
        int len = wolfSSL_get_chain_length(chain, 0);
        peer_key_ = der && len > 0 ? ed25519_key_of_certificate(ByteView(der, static_cast<std::size_t>(len)))
                                   : std::nullopt;
        if (SWP_FAULT("peer_key") || !peer_key_) {
            fail("certificate key type");
            return false;
        }
        return true;
    }

    bool server_;
    IdentitySelector select_;
    WOLFSSL* ssl_ = nullptr;
    Buffers buffers_;
    Bytes plain_;
    State state_ = State::handshaking;
    std::optional<Key32> peer_key_;
    std::string sni_;
    const TlsIdentity* identity_ = nullptr;
    std::string failure_;
};

} // namespace

std::optional<TlsIdentity> make_identity(const Key32& private_key)
{
    auto pub = crypto::public_from_private(private_key);
    if (!pub)
        return std::nullopt;
    TlsIdentity id;
    id.private_key = private_key;
    id.public_key = *pub;
    id.fingerprint = fingerprint(*pub);

    ed25519_key key;
    wc_ed25519_init(&key);
    Cert cert;
    wc_InitCert(&cert);
    std::strncpy(cert.subject.commonName, "switchyard-pipe", CTC_NAME_SIZE - 1);
    std::strncpy(cert.issuer.commonName, "switchyard-pipe", CTC_NAME_SIZE - 1);
    cert.sigType = CTC_ED25519;
    cert.isCA = 0;
    // KEY-5: 1970 .. 9999, independent of the clock (UTCTime before 2050, GeneralizedTime after).
    const char before[] = "700101000000Z";
    const char after[] = "99991231235959Z";
    cert.beforeDate[0] = ASN_UTC_TIME;
    cert.beforeDate[1] = static_cast<byte>(sizeof before - 1);
    std::memcpy(cert.beforeDate + 2, before, sizeof before - 1);
    cert.beforeDateSz = static_cast<int>(sizeof before + 1);
    cert.afterDate[0] = ASN_GENERALIZED_TIME;
    cert.afterDate[1] = static_cast<byte>(sizeof after - 1);
    std::memcpy(cert.afterDate + 2, after, sizeof after - 1);
    cert.afterDateSz = static_cast<int>(sizeof after + 1);
    cert.keyUsage = KEYUSE_DIGITAL_SIG;
    cert.extKeyUsage = EXTKEYUSE_SERVER_AUTH | EXTKEYUSE_CLIENT_AUTH;
    std::array<std::uint8_t, 8> serial{};
    crypto::random_bytes(serial);
    serial[0] = static_cast<std::uint8_t>((serial[0] & 0x7F) | 0x01);
    std::memcpy(cert.serial, serial.data(), serial.size());
    cert.serialSz = static_cast<int>(serial.size());

    Bytes der(1024);
    Bytes key_der(128);
    wolf::lock_rng();
    bool ok = wc_ed25519_import_private_key(private_key.data(), 32, pub->data(), 32, &key) == 0 &&
              wc_MakeCert_ex(&cert, der.data(), static_cast<word32>(der.size()), ED25519_TYPE, &key, &wolf::rng()) > 0;
    int cert_len = ok ? wc_SignCert_ex(cert.bodySz, cert.sigType, der.data(), static_cast<word32>(der.size()),
                                       ED25519_TYPE, &key, &wolf::rng())
                      : -1;
    wolf::unlock_rng();
    int key_len = cert_len > 0 ? wc_Ed25519KeyToDer(&key, key_der.data(), static_cast<word32>(key_der.size())) : -1;
    wc_ed25519_free(&key);
    if (SWP_FAULT("cert") || key_len <= 0)
        return std::nullopt;
    der.resize(static_cast<std::size_t>(cert_len));
    key_der.resize(static_cast<std::size_t>(key_len));
    id.certificate = std::move(der);
    id.key_der = std::move(key_der);
    return id;
}

std::unique_ptr<TlsSession> make_client_session(const TlsIdentity& own, const std::string& sni)
{
    auto s = std::make_unique<WolfSession>(false, nullptr);
    s->start_client(own, sni);
    return s;
}

std::unique_ptr<TlsSession> make_server_session(IdentitySelector select)
{
    return std::make_unique<WolfSession>(true, std::move(select));
}

} // namespace swp
