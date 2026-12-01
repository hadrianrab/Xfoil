#include <assert.h>
#include <string.h>
#include <openssl/evp.h>
#include "switch.h"

void aes128CtrContextCreate(Aes128CtrContext *ctx, const void *key, const void *ctr)
{
    memcpy(ctx->key, key, 16);
    memcpy(ctx->counter, ctr, 16);
    ctx->offset = 0;
}

void aes128CtrCrypt(Aes128CtrContext *ctx, void *dst, const void *src, size_t size)
{
    uint8_t ctr[16], skip[16] = {0};
    memcpy(ctr, ctx->counter, 16);
    size_t carry = ctx->offset / 16;
    for (int i = 15; carry && i >= 0; --i) {
        carry += ctr[i];
        ctr[i] = (uint8_t)carry;
        carry >>= 8;
    }
    EVP_CIPHER_CTX *cipher = EVP_CIPHER_CTX_new();
    int written;
    assert(cipher && EVP_EncryptInit_ex(cipher, EVP_aes_128_ctr(), NULL, ctx->key, ctr));
    assert(EVP_EncryptUpdate(cipher, skip, &written, skip, (int)(ctx->offset % 16)));
    assert(EVP_EncryptUpdate(cipher, dst, &written, src, (int)size) && written == (int)size);
    ctx->offset += size;
    EVP_CIPHER_CTX_free(cipher);
}
