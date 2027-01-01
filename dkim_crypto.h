#pragma once

#include <stdbool.h>
#include <stddef.h>

int mail_sha256(const void *data, size_t size, unsigned char hash[32]);
/* Input is the SHA-256 header digest for both DKIM algorithms.
   Return 1 for a valid signature, 0 for invalid, -1 for a local error. */
int mail_verify(bool ed, const unsigned char *key, size_t key_len,
                const unsigned char *sig, size_t sig_len, const unsigned char hash[32]);
