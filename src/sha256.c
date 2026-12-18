#include "sha256.h"

#include "util.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    uint32_t state[8];
    uint64_t bit_len;
    unsigned char block[64];
    size_t block_len;
} Sha256;

static const uint32_t k[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
    0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
    0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
    0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
    0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
    0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
    0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
    0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
};

static uint32_t rotr(uint32_t x, unsigned n)
{
    return (x >> n) | (x << (32U - n));
}

static void transform(Sha256 *ctx, const unsigned char block[64])
{
    uint32_t w[64];
    uint32_t a, b, c, d, e, f, g, h;

    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i * 4] << 24) |
               ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) |
               (uint32_t)block[i * 4 + 3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);

        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    a = ctx->state[0];
    b = ctx->state[1];
    c = ctx->state[2];
    d = ctx->state[3];
    e = ctx->state[4];
    f = ctx->state[5];
    g = ctx->state[6];
    h = ctx->state[7];

    for (int i = 0; i < 64; i++) {
        uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t temp1 = h + s1 + ch + k[i] + w[i];
        uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t temp2 = s0 + maj;

        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    ctx->state[0] += a;
    ctx->state[1] += b;
    ctx->state[2] += c;
    ctx->state[3] += d;
    ctx->state[4] += e;
    ctx->state[5] += f;
    ctx->state[6] += g;
    ctx->state[7] += h;
}

static void sha_init(Sha256 *ctx)
{
    ctx->state[0] = 0x6a09e667U;
    ctx->state[1] = 0xbb67ae85U;
    ctx->state[2] = 0x3c6ef372U;
    ctx->state[3] = 0xa54ff53aU;
    ctx->state[4] = 0x510e527fU;
    ctx->state[5] = 0x9b05688cU;
    ctx->state[6] = 0x1f83d9abU;
    ctx->state[7] = 0x5be0cd19U;
    ctx->bit_len = 0U;
    ctx->block_len = 0U;
}

static void sha_update(Sha256 *ctx, const unsigned char *data, size_t len)
{
    while (len > 0U) {
        size_t room = 64U - ctx->block_len;
        size_t take = len < room ? len : room;

        memcpy(ctx->block + ctx->block_len, data, take);
        ctx->block_len += take;
        data += take;
        len -= take;
        if (ctx->block_len == 64U) {
            transform(ctx, ctx->block);
            ctx->bit_len += 512U;
            ctx->block_len = 0U;
        }
    }
}

static void sha_final(Sha256 *ctx, unsigned char digest[32])
{
    size_t i = ctx->block_len;

    ctx->bit_len += (uint64_t)ctx->block_len * 8U;
    ctx->block[i++] = 0x80U;
    if (i > 56U) {
        while (i < 64U)
            ctx->block[i++] = 0U;
        transform(ctx, ctx->block);
        i = 0U;
    }
    while (i < 56U)
        ctx->block[i++] = 0U;
    for (int j = 7; j >= 0; j--)
        ctx->block[i++] = (unsigned char)(ctx->bit_len >> (j * 8));
    transform(ctx, ctx->block);
    for (int j = 0; j < 8; j++) {
        digest[j * 4] = (unsigned char)(ctx->state[j] >> 24);
        digest[j * 4 + 1] = (unsigned char)(ctx->state[j] >> 16);
        digest[j * 4 + 2] = (unsigned char)(ctx->state[j] >> 8);
        digest[j * 4 + 3] = (unsigned char)ctx->state[j];
    }
}

static void to_hex(const unsigned char digest[32], char out[65])
{
    static const char hex[] = "0123456789abcdef";

    for (int i = 0; i < 32; i++) {
        out[i * 2] = hex[digest[i] >> 4];
        out[i * 2 + 1] = hex[digest[i] & 0x0fU];
    }
    out[64] = '\0';
}

void kp_sha256_hex(const void *data, size_t len, char out[65])
{
    Sha256 ctx;
    unsigned char digest[32];

    sha_init(&ctx);
    sha_update(&ctx, data, len);
    sha_final(&ctx, digest);
    to_hex(digest, out);
}

int kp_sha256_file(const char *path, char out[65])
{
    Sha256 ctx;
    unsigned char digest[32];
    FILE *fp;
    unsigned char buffer[65536];

    fp = fopen(path, "rb");
    if (fp == NULL)
        return -1;
    sha_init(&ctx);
    for (;;) {
        size_t got = fread(buffer, 1U, sizeof(buffer), fp);

        if (got > 0U)
            sha_update(&ctx, buffer, got);
        if (got < sizeof(buffer)) {
            if (ferror(fp)) {
                int saved = errno;
                fclose(fp);
                errno = saved;
                return -1;
            }
            break;
        }
    }
    fclose(fp);
    sha_final(&ctx, digest);
    to_hex(digest, out);
    return 0;
}
