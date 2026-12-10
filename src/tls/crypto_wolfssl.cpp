// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/crypto.hpp"
#include "core/fault.hpp"
#include "tls/wolfssl.hpp"

#include <algorithm>
#include <mutex>

namespace swp {

namespace wolf {

namespace {

std::mutex rng_mutex;

struct Rng {
    WC_RNG rng{};
    bool ok = false;
    Rng()
    {
        init();
        ok = wc_InitRng(&rng) == 0;
    }
};

} // namespace

void init()
{
    static const bool done = [] {
        wolfSSL_Init();
        return true;
    }();
    (void)done;
}

WC_RNG& rng()
{
    static Rng r;
    return r.rng;
}

void lock_rng()
{
    rng_mutex.lock();
}

void unlock_rng()
{
    rng_mutex.unlock();
}

} // namespace wolf

namespace crypto {

namespace {

class Ed25519 {
public:
    Ed25519() { ok_ = wc_ed25519_init(&key_) == 0; }
    ~Ed25519() { wc_ed25519_free(&key_); }
    Ed25519(const Ed25519&) = delete;
    Ed25519& operator=(const Ed25519&) = delete;
    ed25519_key* get() { return ok_ ? &key_ : nullptr; }

private:
    ed25519_key key_{};
    bool ok_ = false;
};

struct RngLock {
    RngLock() { wolf::lock_rng(); }
    ~RngLock() { wolf::unlock_rng(); }
};

} // namespace

bool random_bytes(std::span<std::uint8_t> out)
{
    RngLock lock;
    return !SWP_FAULT("rng") && wc_RNG_GenerateBlock(&wolf::rng(), out.data(), static_cast<word32>(out.size())) == 0;
}

Digest sha256(ByteView data)
{
    Digest d{};
    wc_Sha256Hash(data.data(), static_cast<word32>(data.size()), d.data());
    return d;
}

std::optional<KeyPair> generate_key_pair()
{
    KeyPair pair;
    if (!random_bytes(pair.private_key))
        return std::nullopt;
    auto pub = public_from_private(pair.private_key);
    if (!pub)
        return std::nullopt;
    pair.public_key = *pub;
    return pair;
}

std::optional<Key32> public_from_private(const Key32& private_key)
{
    Ed25519 key;
    Key32 pub{};
    if (SWP_FAULT("ed25519") || !key.get() || wc_ed25519_import_private_only(private_key.data(), 32, key.get()) != 0 ||
        wc_ed25519_make_public(key.get(), pub.data(), 32) != 0)
        return std::nullopt;
    return pub;
}

bool is_valid_public_key(const Key32& public_key)
{
    Ed25519 key;
    return key.get() && wc_ed25519_import_public_ex(public_key.data(), 32, key.get(), 0) == 0 &&
           wc_ed25519_check_key(key.get()) == 0;
}

std::optional<Signature> sign(const Key32& private_key, ByteView message)
{
    auto pub = public_from_private(private_key);
    Ed25519 key;
    Signature sig{};
    word32 len = 64;
    if (!pub || !key.get() || wc_ed25519_import_private_key(private_key.data(), 32, pub->data(), 32, key.get()) != 0 ||
        wc_ed25519_sign_msg(message.data(), static_cast<word32>(message.size()), sig.data(), &len, key.get()) != 0)
        return std::nullopt;
    return sig;
}

bool verify(const Key32& public_key, ByteView message, const Signature& signature)
{
    Ed25519 key;
    int result = 0;
    return key.get() && wc_ed25519_import_public_ex(public_key.data(), 32, key.get(), 0) == 0 &&
           wc_ed25519_verify_msg(signature.data(), 64, message.data(), static_cast<word32>(message.size()), &result,
                                 key.get()) == 0 &&
           result == 1;
}

} // namespace crypto

} // namespace swp
