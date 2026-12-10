// SPDX-License-Identifier: AGPL-3.0-or-later
#include "version.hpp"

#include <wolfssl/options.h>
#include <wolfssl/ssl.h>

#include <cstdio>

int main()
{
    wolfSSL_Init();
    std::printf("switchyard-pipe %s\n", switchyard_pipe::version_string);
    WOLFSSL_CTX* ctx = wolfSSL_CTX_new(wolfTLSv1_3_client_method());
    std::printf("%p\n", static_cast<void*>(ctx));
    return 0;
}
