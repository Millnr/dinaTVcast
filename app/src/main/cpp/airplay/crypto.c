/*
 * FireMirror Personal - crypto helpers for the AirPlay receiver.
 *
 * Same API as RPiPlay's crypto.h (GPLv3, Copyright (C) 2019 Florian Draschbacher,
 * Copyright (C) 2020 Jaslo Ziska), re-implemented without OpenSSL so the APK
 * stays small:
 *   - AES-128 (CTR, CBC):  tiny-AES-c (public domain / Unlicense)
 *   - SHA-512, Ed25519:    orlp/ed25519 (zlib licence)
 *   - X25519:              curve25519-donna (BSD-3, Google)
 *
 * This file is part of FireMirror Personal and is distributed under the
 * GNU General Public License version 3 or later.
 */

#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>

#include "crypto.h"
#include "../third_party/aes/aes.h"
#include "../third_party/ed25519/ed25519.h"
#include "../third_party/ed25519/sha512.h"

int curve25519_donna(uint8_t *mypublic, const uint8_t *secret, const uint8_t *basepoint);

void crypto_random_bytes(unsigned char *buf, size_t len) {
#if defined(__ANDROID__) || defined(__APPLE__) || defined(__OpenBSD__)
    arc4random_buf(buf, len);
#else
    int fd = open("/dev/urandom", O_RDONLY);
    size_t got = 0;
    if (fd >= 0) {
        while (got < len) {
            ssize_t r = read(fd, buf + got, len - got);
            if (r <= 0) break;
            got += (size_t) r;
        }
        close(fd);
    }
    assert(got == len);
#endif
}

/* ---------------------------------------------------------------- AES */

typedef enum { MODE_CTR, MODE_CBC } aes_mode_t;

struct aes_ctx_s {
    struct AES_ctx aes;          /* key schedule; Iv used as CTR counter / CBC chaining value */
    aes_mode_t mode;
    aes_direction_t direction;
    uint8_t key[AES_128_BLOCK_SIZE];
    uint8_t iv[AES_128_BLOCK_SIZE];
    /* CTR keystream state: emulates OpenSSL EVP CTR, which keeps the unused
     * part of the last keystream block between calls */
    uint8_t keystream[AES_128_BLOCK_SIZE];
    unsigned int block_offset;   /* 0 = no buffered keystream */
};

static aes_ctx_t *aes_new(const uint8_t *key, const uint8_t *iv, aes_mode_t mode, aes_direction_t direction) {
    aes_ctx_t *ctx = calloc(1, sizeof(aes_ctx_t));
    assert(ctx);
    ctx->mode = mode;
    ctx->direction = direction;
    memcpy(ctx->key, key, AES_128_BLOCK_SIZE);
    memcpy(ctx->iv, iv, AES_128_BLOCK_SIZE);
    AES_init_ctx_iv(&ctx->aes, key, iv);
    ctx->block_offset = 0;
    return ctx;
}

static void ctr_increment(uint8_t counter[AES_128_BLOCK_SIZE]) {
    for (int i = AES_128_BLOCK_SIZE - 1; i >= 0; i--) {
        if (++counter[i] != 0) break;
    }
}

static void ctr_xcrypt(aes_ctx_t *ctx, const uint8_t *in, uint8_t *out, int len) {
    for (int i = 0; i < len; i++) {
        if (ctx->block_offset == 0) {
            memcpy(ctx->keystream, ctx->aes.Iv, AES_128_BLOCK_SIZE);
            AES_ECB_encrypt(&ctx->aes, ctx->keystream);
            ctr_increment(ctx->aes.Iv);
        }
        out[i] = in[i] ^ ctx->keystream[ctx->block_offset];
        ctx->block_offset = (ctx->block_offset + 1) % AES_128_BLOCK_SIZE;
    }
}

aes_ctx_t *aes_ctr_init(const uint8_t *key, const uint8_t *iv) {
    return aes_new(key, iv, MODE_CTR, AES_ENCRYPT);
}

void aes_ctr_reset(aes_ctx_t *ctx) {
    AES_init_ctx_iv(&ctx->aes, ctx->key, ctx->iv);
    ctx->block_offset = 0;
}

void aes_ctr_encrypt(aes_ctx_t *ctx, const uint8_t *in, uint8_t *out, int len) {
    ctr_xcrypt(ctx, in, out, len);
}

void aes_ctr_decrypt(aes_ctx_t *ctx, const uint8_t *in, uint8_t *out, int len) {
    ctr_xcrypt(ctx, in, out, len);
}

void aes_ctr_start_fresh_block(aes_ctx_t *ctx) {
    /* discard the rest of the current keystream block */
    ctx->block_offset = 0;
}

void aes_ctr_destroy(aes_ctx_t *ctx) {
    free(ctx);
}

aes_ctx_t *aes_cbc_init(const uint8_t *key, const uint8_t *iv, aes_direction_t direction) {
    return aes_new(key, iv, MODE_CBC, direction);
}

void aes_cbc_reset(aes_ctx_t *ctx) {
    AES_init_ctx_iv(&ctx->aes, ctx->key, ctx->iv);
}

void aes_cbc_encrypt(aes_ctx_t *ctx, const uint8_t *in, uint8_t *out, int len) {
    assert(ctx->direction == AES_ENCRYPT);
    int full = len - (len % AES_128_BLOCK_SIZE);
    if (out != in) memmove(out, in, full);
    AES_CBC_encrypt_buffer(&ctx->aes, out, full);
}

void aes_cbc_decrypt(aes_ctx_t *ctx, const uint8_t *in, uint8_t *out, int len) {
    assert(ctx->direction == AES_DECRYPT);
    int full = len - (len % AES_128_BLOCK_SIZE);
    if (out != in) memmove(out, in, full);
    AES_CBC_decrypt_buffer(&ctx->aes, out, full);
}

void aes_cbc_destroy(aes_ctx_t *ctx) {
    free(ctx);
}

/* ---------------------------------------------------------------- X25519 */

struct x25519_key_s {
    int has_private;
    unsigned char priv[X25519_KEY_SIZE];
    unsigned char pub[X25519_KEY_SIZE];
};

static const unsigned char x25519_basepoint[32] = { 9 };

x25519_key_t *x25519_key_generate(void) {
    x25519_key_t *key = calloc(1, sizeof(x25519_key_t));
    assert(key);
    crypto_random_bytes(key->priv, X25519_KEY_SIZE);
    key->priv[0] &= 248;
    key->priv[31] &= 127;
    key->priv[31] |= 64;
    curve25519_donna(key->pub, key->priv, x25519_basepoint);
    key->has_private = 1;
    return key;
}

x25519_key_t *x25519_key_from_raw(const unsigned char data[X25519_KEY_SIZE]) {
    x25519_key_t *key = calloc(1, sizeof(x25519_key_t));
    assert(key);
    memcpy(key->pub, data, X25519_KEY_SIZE);
    key->has_private = 0;
    return key;
}

void x25519_key_get_raw(unsigned char data[X25519_KEY_SIZE], const x25519_key_t *key) {
    assert(key);
    memcpy(data, key->pub, X25519_KEY_SIZE);
}

void x25519_key_destroy(x25519_key_t *key) {
    if (key) {
        memset(key, 0, sizeof(*key));
        free(key);
    }
}

void x25519_derive_secret(unsigned char secret[X25519_KEY_SIZE], const x25519_key_t *ours, const x25519_key_t *theirs) {
    assert(ours && ours->has_private && theirs);
    curve25519_donna(secret, ours->priv, theirs->pub);
}

/* ---------------------------------------------------------------- Ed25519 */

struct ed25519_key_s {
    int refcount_dummy;
    int has_private;
    unsigned char pub[ED25519_KEY_SIZE];
    unsigned char priv[64];   /* orlp expanded private key */
};

ed25519_key_t *ed25519_key_generate(void) {
    unsigned char seed[32];
    crypto_random_bytes(seed, sizeof(seed));
    ed25519_key_t *key = ed25519_key_from_seed(seed);
    memset(seed, 0, sizeof(seed));
    return key;
}

ed25519_key_t *ed25519_key_from_seed(const unsigned char seed[32]) {
    ed25519_key_t *key = calloc(1, sizeof(ed25519_key_t));
    assert(key);
    ed25519_create_keypair(key->pub, key->priv, seed);
    key->has_private = 1;
    return key;
}

ed25519_key_t *ed25519_key_from_raw(const unsigned char data[ED25519_KEY_SIZE]) {
    ed25519_key_t *key = calloc(1, sizeof(ed25519_key_t));
    assert(key);
    memcpy(key->pub, data, ED25519_KEY_SIZE);
    key->has_private = 0;
    return key;
}

void ed25519_key_get_raw(unsigned char data[ED25519_KEY_SIZE], const ed25519_key_t *key) {
    assert(key);
    memcpy(data, key->pub, ED25519_KEY_SIZE);
}

ed25519_key_t *ed25519_key_copy(const ed25519_key_t *key) {
    ed25519_key_t *copy = malloc(sizeof(ed25519_key_t));
    assert(copy);
    memcpy(copy, key, sizeof(ed25519_key_t));
    return copy;
}

void ed25519_key_destroy(ed25519_key_t *key) {
    if (key) {
        memset(key, 0, sizeof(*key));
        free(key);
    }
}

void ed25519_sign(unsigned char *signature, size_t signature_len,
                  const unsigned char *data, size_t data_len,
                  const ed25519_key_t *key) {
    assert(signature_len >= 64);
    assert(key && key->has_private);
    ed25519_sign_orlp(signature, data, data_len, key->pub, key->priv);
}

/* returns 1 when the signature is valid (OpenSSL convention, as RPiPlay expects) */
int ed25519_verify(const unsigned char *signature, size_t signature_len,
                   const unsigned char *data, size_t data_len,
                   const ed25519_key_t *key) {
    if (signature_len != 64 || !key) return 0;
    return ed25519_verify_orlp(signature, data, data_len, key->pub);
}

/* ---------------------------------------------------------------- SHA-512 */

struct sha_ctx_s {
    sha512_context ctx;
};

sha_ctx_t *sha_init(void) {
    sha_ctx_t *ctx = malloc(sizeof(sha_ctx_t));
    assert(ctx);
    sha512_init(&ctx->ctx);
    return ctx;
}

void sha_update(sha_ctx_t *ctx, const uint8_t *in, int len) {
    sha512_update(&ctx->ctx, in, (size_t) len);
}

void sha_final(sha_ctx_t *ctx, uint8_t *out, unsigned int *len) {
    sha512_final(&ctx->ctx, out);
    if (len) *len = 64;
}

void sha_reset(sha_ctx_t *ctx) {
    sha512_init(&ctx->ctx);
}

void sha_destroy(sha_ctx_t *ctx) {
    free(ctx);
}
