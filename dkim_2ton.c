#include "dkim_crypto.h"

#include <string.h>

extern void ht_heap_init(void);
extern void *ht_integer(const unsigned char *, size_t);
extern unsigned ht_length(void *);
extern size_t ht_encode(void *, unsigned char *);
extern void ht_destroy(void *);
extern void *ht_monty(void *, void *);
extern void ht_power(void *, void *, void *);
extern void ht_release(void *);
extern int ht_ed_verify(const unsigned char *, size_t, const unsigned char *, const unsigned char *);

struct bytes {
    const unsigned char *p;
    size_t n;
};

/* Only the definite, minimal DER lengths needed by a <=4096-bit SPKI. */
static bool take(struct bytes *src, unsigned tag, struct bytes *value)
{
    if (src->n < 2 || src->p[0] != tag)
        return false;
    size_t len = src->p[1], offset = 2;
    if (len >= 128) {
        unsigned count = len - 128;
        if (!count || count > 2 || src->n < 2 + count || !src->p[2])
            return false;
        len = 0;
        while (count--)
            len = len * 256 + src->p[offset++];
        if (len < 128)
            return false;
    }
    if (!len || len > src->n - offset)
        return false;
    *value = (struct bytes){src->p + offset, len};
    src->p += offset + len;
    src->n -= offset + len;
    return true;
}

static bool positive(struct bytes *src, struct bytes *v)
{
    if (!take(src, 2, v) || (v->p[0] & 128))
        return false;
    if (!v->p[0]) {
        if (--v->n == 0 || !(*++v->p & 128))
            return false;
    }
    return v->p[v->n - 1] & 1;
}

static bool rsa_public_key(struct bytes input, struct bytes *n, struct bytes *e)
{
    static const unsigned char rsa_id[] = {
        6,9,0x2a,0x86,0x48,0x86,0xf7,0x0d,1,1,1,5,0
    };
    struct bytes outer, alg, bits, pair;
    if (!take(&input, 0x30, &outer) || input.n || !take(&outer, 0x30, &alg) ||
        alg.n != sizeof(rsa_id) || memcmp(alg.p, rsa_id, alg.n) ||
        !take(&outer, 3, &bits) || outer.n || *bits.p++ != 0)
        return false;
    bits.n--;
    return take(&bits, 0x30, &pair) && !bits.n && positive(&pair, n) && positive(&pair, e) &&
        !pair.n && n->n >= 128 && n->n <= 512 && (n->n != 128 || (n->p[0] & 128)) &&
        e->n <= 4 && (e->n > 1 || e->p[0] >= 3);
}

int mail_verify(bool ed, const unsigned char *key, size_t key_len,
                const unsigned char *sig, size_t sig_len, const unsigned char hash[32])
{
    if (ed)
        return key_len == 32 && sig_len == 64 && ht_ed_verify(hash, 32, key, sig);

    struct bytes n, e;
    if (!rsa_public_key((struct bytes){key, key_len}, &n, &e) || sig_len != n.n ||
        memcmp(sig, n.p, n.n) >= 0)
        return 0;

    /* Pth is cooperative. No yield or private-key operation in this section. */
    static bool initialized;
    if (!initialized) {
        ht_heap_init();
        initialized = true;
    }
    void *modulus = ht_integer(n.p, n.n);
    void *exponent = ht_integer(e.p, e.n);
    void *signature = ht_integer(sig, sig_len);
    void *operation = ht_monty(exponent, modulus);
    ht_power(operation, modulus, signature);

    /* EMSA-PKCS1-v1_5 with SHA-256. Compare the complete, fixed-width
       encoding including the leading zero omitted by bigint$encode. */
    static const unsigned char digest_info[] = {
        0x30,0x31,0x30,0x0d,0x06,0x09,0x60,0x86,0x48,0x01,0x65,
        0x03,0x04,0x02,0x01,0x05,0x00,0x04,0x20
    };
    unsigned char actual[512] = {0}, expected[512] = {0, 1};
    size_t separator = n.n - sizeof(digest_info) - 32 - 1;
    memset(expected + 2, 0xff, separator - 2);
    memcpy(expected + separator + 1, digest_info, sizeof(digest_info));
    memcpy(expected + n.n - 32, hash, 32);
    int ok = ht_length(modulus) == n.n - 1 &&
        ht_encode(modulus, actual + 1) == n.n - 1 && !memcmp(actual, expected, n.n);
    ht_release(operation);
    ht_destroy(signature);
    ht_destroy(exponent);
    ht_destroy(modulus);
    return ok;
}
