// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, UniXNU contributors. All rights reserved.
//
// Linux host shim for <CommonCrypto/CommonDigest.h>: the SHA-256 surface the host tests use
// (CC_SHA256 and the CC_SHA256_CTX lifecycle), over OpenSSL's <sha.h>. macOS picks the real
// CommonCrypto up from the SDK; only the Linux host builds put this directory on the include
// path (tooling/k27/build-native-piano-video.sh and drivers/PianoVideo/tests/run-bringup-host.sh
// add it when uname is not Darwin, and link -lcrypto).
#pragma once
// OpenSSL 3.0 marks the low-level SHA256_* functions deprecated; the host tests build with -Werror,
// so keep the deprecation attribute quiet (the functions remain fully supported in 3.x).
#ifndef OPENSSL_SUPPRESS_DEPRECATED
#define OPENSSL_SUPPRESS_DEPRECATED
#endif
#include <openssl/sha.h>
#include <stddef.h>
#include <stdint.h>

// CommonCrypto's length type (CommonTypes.h): 32 bits, matching the LP64 ABI; the wrappers below widen to size_t.
typedef uint32_t CC_LONG;
typedef SHA256_CTX CC_SHA256_CTX;

#define CC_SHA256_DIGEST_LENGTH SHA256_DIGEST_LENGTH
#define CC_SHA256_Init(a) SHA256_Init(a)
#define CC_SHA256_Update(a, d, n) SHA256_Update((a), (const unsigned char *)(d), (size_t)(n))
#define CC_SHA256_Final(d, a) SHA256_Final((d), (a))
#define CC_SHA256(d, n, md) SHA256((const unsigned char *)(d), (size_t)(n), (md))
