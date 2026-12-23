#ifndef SHA256_H
#define SHA256_H

#include <stdint.h>

struct sha256_ctx {
    uint32_t state[8];
    uint32_t bitlen_hi;
    uint32_t bitlen_lo;
    uint32_t used;
    uint8_t block[64];
};

void sha256_init(struct sha256_ctx *ctx);
void sha256_update(struct sha256_ctx *ctx, const uint8_t *data,
                   uint32_t length);
void sha256_final(struct sha256_ctx *ctx, uint8_t digest[32]);

#endif
