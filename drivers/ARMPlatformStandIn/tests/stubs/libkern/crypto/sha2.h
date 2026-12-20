#pragma once
#include <openssl/evp.h>
#include <cstddef>
#include <cstdint>
constexpr size_t SHA256_DIGEST_LENGTH = 32;
struct SHA256_CTX { EVP_MD_CTX *md = nullptr; };
inline void SHA256_Init(SHA256_CTX *ctx) { ctx->md = EVP_MD_CTX_new(); EVP_DigestInit_ex(ctx->md, EVP_sha256(), nullptr); }
inline void SHA256_Update(SHA256_CTX *ctx, const void *data, size_t len) { EVP_DigestUpdate(ctx->md, data, len); }
inline void SHA256_Final(void *digest, SHA256_CTX *ctx)
{
    unsigned int outLen = 0;
    EVP_DigestFinal_ex(ctx->md, static_cast<unsigned char *>(digest), &outLen);
    EVP_MD_CTX_free(ctx->md);
    ctx->md = nullptr;
}
constexpr size_t SHA512_DIGEST_LENGTH = 64;
struct SHA512_CTX { EVP_MD_CTX *md = nullptr; };
inline void SHA512_Init(SHA512_CTX *ctx) { ctx->md = EVP_MD_CTX_new(); EVP_DigestInit_ex(ctx->md, EVP_sha512(), nullptr); }
inline void SHA512_Update(SHA512_CTX *ctx, const void *data, size_t len) { EVP_DigestUpdate(ctx->md, data, len); }
inline void SHA512_Final(void *digest, SHA512_CTX *ctx)
{
    unsigned int outLen = 0;
    EVP_DigestFinal_ex(ctx->md, static_cast<unsigned char *>(digest), &outLen);
    EVP_MD_CTX_free(ctx->md);
    ctx->md = nullptr;
}
