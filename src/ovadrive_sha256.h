#ifndef OVADRIVE_SHA256_H
#define OVADRIVE_SHA256_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* FIPS 180-4 SHA-256 over a bounded buffer. Writes 64 lowercase hex digits and
 * a terminating null into out_hex[65]. */
void ovadrive_sha256(const uint8_t *bytes, size_t size, char out_hex[65]);

/* Compare two 64-digit lowercase hex digests without an early exit. Both
 * buffers must hold 65 bytes. */
bool ovadrive_sha256_hex_equals(const char *a, const char *b);

#endif
