// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <wolfssl/options.h>
#include <wolfssl/ssl.h>
#include <wolfssl/wolfcrypt/asn.h>
#include <wolfssl/wolfcrypt/asn_public.h>
#include <wolfssl/wolfcrypt/ed25519.h>
#include <wolfssl/wolfcrypt/hash.h>
#include <wolfssl/wolfcrypt/random.h>

namespace swp::wolf {

// The process-wide generator; call with the lock held.
WC_RNG& rng();
void lock_rng();
void unlock_rng();

// wolfSSL_Init once.
void init();

} // namespace swp::wolf
