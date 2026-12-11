/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* wolfSSL build of switchyard-pipe: only what spec TLS-1 and TLS-9 need (BLD-3). */
#ifndef SWITCHYARD_PIPE_WOLFSSL_USER_SETTINGS_H
#define SWITCHYARD_PIPE_WOLFSSL_USER_SETTINGS_H

/* TLS 1.3 only */
#define WOLFSSL_TLS13
#define WOLFSSL_NO_TLS12
#define NO_OLD_TLS
#define HAVE_TLS_EXTENSIONS
#define HAVE_SUPPORTED_CURVES
#define HAVE_SNI
#define HAVE_HKDF
#define HAVE_KEYING_MATERIAL
#define SESSION_CERTS
#define NO_SESSION_CACHE
#define NO_PSK
#define WOLFSSL_NO_DEF_TICKET_ENC_CB

/* Algorithms: X25519, Ed25519, AES-128-GCM, SHA-256, SHA-512 (Ed25519) */
#define HAVE_CURVE25519
#define HAVE_ED25519
#define HAVE_AESGCM
#define WOLFSSL_SHA512
#define WOLFSSL_CERT_GEN
#define WOLFSSL_CERT_EXT
#define WOLFSSL_KEY_GEN
#define HAVE_HASHDRBG

#define NO_RSA
#define NO_DH
#define NO_DSA
#define NO_MD4
#define NO_MD5
#define NO_SHA
#define NO_DES3
#define NO_RC4
#define NO_AES_CBC
#define NO_PWDBASED
#define NO_PKCS12
#define NO_PKCS8
#if defined(__linux__)
/* Seed from getrandom(); without file system support wolfSSL does not read /dev/urandom. */
#define WOLFSSL_GETRANDOM
#define NO_FILESYSTEM
#elif !defined(__APPLE__)
#define NO_FILESYSTEM
#endif
/* macOS: the seed comes from /dev/urandom, which needs the file system code. */
#define NO_WOLFSSL_STUB
#define NO_ERROR_STRINGS
#define WOLFSSL_NO_SHAKE128
#define WOLFSSL_NO_SHAKE256
#define WOLFSSL_SP_MATH_ALL
#define WOLFSSL_SP_SMALL
#define TFM_TIMING_RESISTANT
#define ECC_TIMING_RESISTANT

#endif
