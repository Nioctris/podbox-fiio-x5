/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * The first code of factory.x5. The stock firmware of the FiiO X5 loads the
 * file from the first card to 0x80001000 and starts it there. This checks
 * the player image behind it and the recovery stub, puts the stub where the
 * player expects it and starts the player. Nothing is written to the NAND.
 *
 * From sd-factory-loader-v5 of github.com/shaggitza/fiio-x5-open.
 ****************************************************************************/
typedef unsigned char uint8_t;
typedef unsigned short uint16_t;
typedef unsigned int uint32_t;
typedef unsigned long uintptr_t;

/* Sizes and SHA-256 of the two images, by make_factory.py */
#include "images.h"

#define ROCKBOX_ADDRESS 0x80004000u
#define RECOVERY_SOURCE 0x80300000u
#define RECOVERY_ADDRESS 0x82000000u
#define CACHE_BASE 0x80000000u
#define CACHE_SIZE 0x00004000u
#define CACHE_LINE 32u
#define CPM_CLKGR0 0xb0000020u
#define CPM_CLKGR0_MSC1 (1u << 11)
#define MSC1_STRPCL 0xb0022000u
#define MSC1_STAT 0xb0022004u
#define MSC_STRPCL_STOP 0x0001u
#define MSC_STAT_CLK_EN 0x00000100u
#define MSC_STOP_POLL_LIMIT 1000000u
#define GPIOD_PXPES 0xb0010334u
#define GPIOD_PXFUNC 0xb0010348u
#define GPIOD_PXSELC 0xb0010358u
#define GPIOD_PXDIRC 0xb0010368u
#define TF1_PIN_MASK 0x03f00000u
#define GPIOF_PXDATS 0xb0010514u
#define GPIOF_PXDATC 0xb0010518u
#define TF_POWER_MASK 0x00000080u

struct sha256_ctx {
    uint32_t state[8];
    uint32_t bitlen_hi;
    uint32_t bitlen_lo;
    uint32_t used;
    uint8_t block[64];
};

static const uint32_t sha256_k[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5,
    0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
    0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
    0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
    0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

static uint32_t rotr(uint32_t value, unsigned shift)
{
    return (value >> shift) | (value << (32u - shift));
}

static uint32_t load_be32(const uint8_t *data)
{
    return ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
           ((uint32_t)data[2] << 8) | data[3];
}

static void store_be32(uint8_t *data, uint32_t value)
{
    data[0] = value >> 24;
    data[1] = value >> 16;
    data[2] = value >> 8;
    data[3] = value;
}

static void sha256_transform(struct sha256_ctx *ctx, const uint8_t *block)
{
    uint32_t w[64];
    uint32_t a, b, c, d, e, f, g, h;
    unsigned i;

    for (i = 0; i < 16; ++i)
        w[i] = load_be32(block + i * 4);
    for (; i < 64; ++i) {
        uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^
                      (w[i - 15] >> 3);
        uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^
                      (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    a = ctx->state[0]; b = ctx->state[1];
    c = ctx->state[2]; d = ctx->state[3];
    e = ctx->state[4]; f = ctx->state[5];
    g = ctx->state[6]; h = ctx->state[7];

    for (i = 0; i < 64; ++i) {
        uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + s1 + ch + sha256_k[i] + w[i];
        uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }

    ctx->state[0] += a; ctx->state[1] += b;
    ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f;
    ctx->state[6] += g; ctx->state[7] += h;
}

static void sha256_init(struct sha256_ctx *ctx)
{
    static const uint32_t initial[8] = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
    };
    unsigned i;
    for (i = 0; i < 8; ++i)
        ctx->state[i] = initial[i];
    ctx->bitlen_hi = 0;
    ctx->bitlen_lo = 0;
    ctx->used = 0;
}

static void sha256_update(struct sha256_ctx *ctx, const uint8_t *data,
                          uint32_t length)
{
    uint32_t bits = length << 3;
    uint32_t old = ctx->bitlen_lo;
    ctx->bitlen_lo += bits;
    ctx->bitlen_hi += (length >> 29) + (ctx->bitlen_lo < old);

    while (length) {
        uint32_t space = 64u - ctx->used;
        uint32_t take = length < space ? length : space;
        uint32_t i;
        for (i = 0; i < take; ++i)
            ctx->block[ctx->used + i] = data[i];
        ctx->used += take;
        data += take;
        length -= take;
        if (ctx->used == 64) {
            sha256_transform(ctx, ctx->block);
            ctx->used = 0;
        }
    }
}

static void sha256_final(struct sha256_ctx *ctx, uint8_t digest[32])
{
    unsigned i;
    ctx->block[ctx->used++] = 0x80;
    if (ctx->used > 56) {
        while (ctx->used < 64)
            ctx->block[ctx->used++] = 0;
        sha256_transform(ctx, ctx->block);
        ctx->used = 0;
    }
    while (ctx->used < 56)
        ctx->block[ctx->used++] = 0;
    store_be32(ctx->block + 56, ctx->bitlen_hi);
    store_be32(ctx->block + 60, ctx->bitlen_lo);
    sha256_transform(ctx, ctx->block);
    for (i = 0; i < 8; ++i)
        store_be32(digest + i * 4, ctx->state[i]);
}

static int verify_sha256(const void *address, uint32_t size,
                         const uint8_t expected[32])
{
    struct sha256_ctx ctx;
    uint8_t digest[32];
    unsigned i;
    sha256_init(&ctx);
    sha256_update(&ctx, (const uint8_t *)address, size);
    sha256_final(&ctx, digest);
    for (i = 0; i < 32; ++i)
        if (digest[i] != expected[i])
            return 0;
    return 1;
}

static void copy_bytes(void *destination, const void *source, uint32_t size)
{
    uint8_t *out = (uint8_t *)destination;
    const uint8_t *in = (const uint8_t *)source;
    uint32_t i;
    for (i = 0; i < size; ++i)
        out[i] = in[i];
}

#ifndef HOST_SHA_TEST
static void disable_interrupts(void)
{
    uint32_t status;
    __asm__ volatile(
        ".set push\n"
        ".set noreorder\n"
        "mfc0 %0, $12\n"
        "li $8, -2\n"
        "and %0, %0, $8\n"
        "mtc0 %0, $12\n"
        "ssnop\nssnop\nssnop\n"
        ".set pop\n"
        : "=&r"(status) : : "$8", "memory");
}

__attribute__((noreturn)) static void fail_stop(void)
{
    for (;;)
        __asm__ volatile("wait");
}

static void isolate_tf1_and_power_off(void)
{
    /* Preload GPIO input/no-pull state before disconnecting MSC1 from all six
     * TF1 contacts. TF2 is absent for this factory-only reset experiment. */
    *(volatile uint32_t *)GPIOD_PXDIRC = TF1_PIN_MASK;
    *(volatile uint32_t *)GPIOD_PXPES = TF1_PIN_MASK;
    *(volatile uint32_t *)GPIOD_PXSELC = TF1_PIN_MASK;
    *(volatile uint32_t *)GPIOD_PXFUNC = TF1_PIN_MASK;
    __asm__ volatile("sync" : : : "memory");

    *(volatile uint32_t *)GPIOF_PXDATC = TF_POWER_MASK;
    __asm__ volatile("sync" : : : "memory");
}

static void commit_discard_idcache(void)
{
    uintptr_t address;
    uint32_t tmp;

    for (address = CACHE_BASE; address < CACHE_BASE + CACHE_SIZE;
         address += CACHE_LINE)
        __asm__ volatile("cache 1, 0(%0)" : : "r"(address) : "memory");
    __asm__ volatile("sync" : : : "memory");

    __asm__ volatile(
        ".set push\n.set noreorder\n.set mips32\n"
        "mtc0 $0, $28\n"
        "mtc0 $0, $29\n"
        ".set pop\n" : : : "memory");
    for (address = CACHE_BASE; address < CACHE_BASE + CACHE_SIZE;
         address += CACHE_LINE)
        __asm__ volatile("cache 8, 0(%0)" : : "r"(address) : "memory");

    __asm__ volatile(
        ".set push\n.set noreorder\n.set mips32\n"
        "mfc0 %0, $16, 7\n"
        "ssnop\n"
        "ori %0, 2\n"
        "mtc0 %0, $16, 7\n"
        "ssnop\n"
        ".set pop\n" : "=&r"(tmp) : : "memory");
}

__attribute__((section(".text.start"), noreturn)) void main(void)
{
    void (*rockbox)(void) = (void (*)(void))ROCKBOX_ADDRESS;
    uint32_t timeout;
    int clock_stopped;

    disable_interrupts();

    /* Stop only the externally visible MSC1 card clock. Do not touch the CPM
     * gate or reset/controller state; the embedded Rockbox payload owns reinit. */
    if ((*(volatile uint32_t *)CPM_CLKGR0 & CPM_CLKGR0_MSC1) == 0) {
        *(volatile uint16_t *)MSC1_STRPCL = MSC_STRPCL_STOP;
        clock_stopped = 0;
        for (timeout = MSC_STOP_POLL_LIMIT; timeout != 0; --timeout) {
            if ((*(volatile uint32_t *)MSC1_STAT & MSC_STAT_CLK_EN) == 0) {
                clock_stopped = 1;
                break;
            }
        }
    } else {
        clock_stopped = 1;
    }

    isolate_tf1_and_power_off();
    if (!clock_stopped)
        fail_stop();

    /* Keep TF1 isolated and unpowered through all bounded integrity work. */
    if (!verify_sha256((const void *)ROCKBOX_ADDRESS, ROCKBOX_SIZE,
                       rockbox_sha256))
        fail_stop();
    if (!verify_sha256((const void *)RECOVERY_SOURCE, RECOVERY_SIZE,
                       recovery_sha256))
        fail_stop();

    copy_bytes((void *)RECOVERY_ADDRESS, (const void *)RECOVERY_SOURCE,
               RECOVERY_SIZE);
    if (!verify_sha256((const void *)RECOVERY_ADDRESS, RECOVERY_SIZE,
                       recovery_sha256))
        fail_stop();

    /* Restore only the shared rail; Rockbox remuxes PD20..PD25 and resets MSC1. */
    *(volatile uint32_t *)GPIOF_PXDATS = TF_POWER_MASK;
    __asm__ volatile("sync" : : : "memory");

    commit_discard_idcache();
    rockbox();
    fail_stop();
}
#else
static int host_vector(const uint8_t *data, uint32_t size,
                       const uint8_t expected[32])
{
    return verify_sha256(data, size, expected) ? 0 : 1;
}

int main(void)
{
    static const uint8_t empty_sha[32] = {
        0xe3, 0xb0, 0xc4, 0x42, 0x98, 0xfc, 0x1c, 0x14,
        0x9a, 0xfb, 0xf4, 0xc8, 0x99, 0x6f, 0xb9, 0x24,
        0x27, 0xae, 0x41, 0xe4, 0x64, 0x9b, 0x93, 0x4c,
        0xa4, 0x95, 0x99, 0x1b, 0x78, 0x52, 0xb8, 0x55,
    };
    static const uint8_t abc_sha[32] = {
        0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea,
        0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
        0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c,
        0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad,
    };
    static const uint8_t abc[] = { 'a', 'b', 'c' };
    return host_vector(abc, 0, empty_sha) |
           host_vector(abc, sizeof(abc), abc_sha);
}
#endif
