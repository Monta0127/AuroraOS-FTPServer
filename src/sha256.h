/* sha256.h - SHA-256 and HMAC-SHA-256, small and dependency-free (the update
 * check signs and verifies with them). Checked against Python's hashlib/hmac in
 * host/test_update.py. */
#ifndef SHA256_H
#define SHA256_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
  uint32_t h[8];
  uint8_t buf[64];
  uint64_t total;
  size_t fill;
} Sha256;

void sha256_init(Sha256 *s);
void sha256_update(Sha256 *s, const void *data, size_t len);
void sha256_final(Sha256 *s, uint8_t out[32]);

typedef struct {
  Sha256 inner;
  uint8_t opad[64];
} HmacSha256;

void hmac_sha256_init(HmacSha256 *h, const void *key, size_t keylen);
void hmac_sha256_update(HmacSha256 *h, const void *data, size_t len);
void hmac_sha256_final(HmacSha256 *h, uint8_t out[32]);

#endif
