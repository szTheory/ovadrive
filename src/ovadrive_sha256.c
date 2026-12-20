#include "ovadrive_sha256.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static uint32_t rotate_right(uint32_t word, unsigned count)
{
    return (word >> count) | (word << (32U - count));
}

/* SHA-256 compression per FIPS 180-4 sections 4.2.2 and 6.2.2. */
static void sha256_block(uint32_t state[8], const uint8_t block[64])
{
    static const uint32_t constants[64] = {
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
    uint32_t words[64];
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    uint32_t e = state[4], f = state[5], g = state[6], h = state[7];

    for (size_t i = 0; i < 16; ++i) {
        const uint8_t *bytes = block + i * 4U;
        words[i] = ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) |
                   ((uint32_t)bytes[2] << 8) | (uint32_t)bytes[3];
    }
    for (size_t i = 16; i < 64; ++i) {
        uint32_t x = words[i - 15];
        uint32_t y = words[i - 2];
        uint32_t s0 = rotate_right(x, 7) ^ rotate_right(x, 18) ^ (x >> 3);
        uint32_t s1 = rotate_right(y, 17) ^ rotate_right(y, 19) ^ (y >> 10);
        words[i] = words[i - 16] + s0 + words[i - 7] + s1;
    }
    for (size_t i = 0; i < 64; ++i) {
        uint32_t sum1 = rotate_right(e, 6) ^ rotate_right(e, 11) ^
                        rotate_right(e, 25);
        uint32_t choice = (e & f) ^ (~e & g);
        uint32_t first = h + sum1 + choice + constants[i] + words[i];
        uint32_t sum0 = rotate_right(a, 2) ^ rotate_right(a, 13) ^
                        rotate_right(a, 22);
        uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        h = g;
        g = f;
        f = e;
        e = d + first;
        d = c;
        c = b;
        b = a;
        a = first + sum0 + majority;
    }

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

void ovadrive_sha256(const uint8_t *bytes, size_t size, char out_hex[65])
{
    uint32_t state[8] = {
        0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
        0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U
    };
    uint8_t tail[128];
    size_t offset = 0;
    size_t remaining;
    size_t tail_blocks;
    uint64_t bit_length = (uint64_t)size * 8U;

    while (size - offset >= 64U) {
        sha256_block(state, bytes + offset);
        offset += 64U;
    }
    remaining = size - offset;
    memset(tail, 0, sizeof(tail));
    if (remaining != 0U) {
        memcpy(tail, bytes + offset, remaining);
    }
    tail[remaining] = 0x80U;
    tail_blocks = remaining + 1U + 8U <= 64U ? 1U : 2U;
    for (size_t i = 0; i < 8U; ++i) {
        tail[tail_blocks * 64U - 1U - i] = (uint8_t)(bit_length >> (8U * i));
    }
    sha256_block(state, tail);
    if (tail_blocks == 2U) {
        sha256_block(state, tail + 64U);
    }
    for (size_t i = 0; i < 8U; ++i) {
        (void)snprintf(out_hex + i * 8U, 9U, "%08" PRIx32, state[i]);
    }
}

bool ovadrive_sha256_hex_equals(const char *a, const char *b)
{
    uint8_t difference = 0;

    for (size_t i = 0; i < 64U; ++i) {
        difference |= (uint8_t)(a[i] ^ b[i]);
    }
    return difference == 0U && a[64] == '\0' && b[64] == '\0';
}
