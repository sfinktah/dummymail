#include "dkim_crypto.h"

#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>

int mail_sha256(const void *data, size_t size, unsigned char hash[32])
{
    return EVP_Digest(data, size, hash, NULL, EVP_sha256(), NULL) == 1 ? 0 : -1;
}

int mail_verify(bool ed, const unsigned char *key, size_t key_len,
                const unsigned char *sig, size_t sig_len, const unsigned char hash[32])
{
    if (ed) {
        if (key_len != 32 || sig_len != 64)
            return 0;
        EVP_PKEY *pk = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, NULL, key, key_len);
        EVP_MD_CTX *ctx = EVP_MD_CTX_new();
        int valid = -1;
        if (pk && ctx && EVP_DigestVerifyInit(ctx, NULL, NULL, NULL, pk) == 1)
            valid = EVP_DigestVerify(ctx, sig, sig_len, hash, 32) == 1;
        EVP_MD_CTX_free(ctx);
        EVP_PKEY_free(pk);
        return valid;
    }

    const unsigned char *p = key;
    EVP_PKEY *pk = d2i_PUBKEY(NULL, &p, key_len);
    int valid = 0;
    if (pk && p == key + key_len && EVP_PKEY_base_id(pk) == EVP_PKEY_RSA &&
        EVP_PKEY_bits(pk) >= 1024 && EVP_PKEY_bits(pk) <= 4096 &&
        sig_len == (size_t)EVP_PKEY_size(pk)) {
        EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new(pk, NULL);
        valid = -1;
        if (ctx && EVP_PKEY_verify_init(ctx) > 0 &&
            EVP_PKEY_CTX_set_rsa_padding(ctx, RSA_PKCS1_PADDING) > 0 &&
            EVP_PKEY_CTX_set_signature_md(ctx, EVP_sha256()) > 0)
            valid = EVP_PKEY_verify(ctx, sig, sig_len, hash, 32) == 1;
        EVP_PKEY_CTX_free(ctx);
    }
    EVP_PKEY_free(pk);
    return valid;
}
