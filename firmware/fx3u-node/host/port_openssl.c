/* Host platform functions for tests (OpenSSL). */
#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/ecdsa.h>
#include <openssl/obj_mac.h>
#include <openssl/sha.h>

#include "fxmanifest.h"
#include "fxproto.h"

void fx_sha256(const uint8_t *data, size_t n, uint8_t out[32])
{
    SHA256(data, n, out);
}

int fx_ecdsa_p256_verify(const uint8_t pubkey65[65], const uint8_t hash32[32], const uint8_t sig64[64])
{
    int ok = 0;
    EC_KEY *key = EC_KEY_new_by_curve_name(NID_X9_62_prime256v1);
    EC_POINT *pt = key ? EC_POINT_new(EC_KEY_get0_group(key)) : NULL;
    ECDSA_SIG *sig = ECDSA_SIG_new();
    BIGNUM *r = BN_bin2bn(sig64, 32, NULL), *s = BN_bin2bn(sig64 + 32, 32, NULL);
    if (key && pt && sig && r && s &&
        EC_POINT_oct2point(EC_KEY_get0_group(key), pt, pubkey65, 65, NULL) == 1 &&
        EC_KEY_set_public_key(key, pt) == 1 && ECDSA_SIG_set0(sig, r, s) == 1) {
        r = s = NULL; /* owned by sig */
        ok = ECDSA_do_verify(hash32, 32, sig, key) == 1;
    }
    BN_free(r);
    BN_free(s);
    ECDSA_SIG_free(sig);
    EC_POINT_free(pt);
    EC_KEY_free(key);
    return ok ? 0 : -1;
}
