/* Manifest tests: sign with a throw-away OpenSSL key, verify with fxm_parse. */
#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/ecdsa.h>
#include <openssl/obj_mac.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fxmanifest.h"
#include "fxproto.h"

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = v & 0xFF;
    p[1] = (v >> 8) & 0xFF;
    p[2] = (v >> 16) & 0xFF;
    p[3] = (v >> 24) & 0xFF;
}

static size_t build(uint8_t *out, EC_KEY *key, const char *station, uint8_t layout, uint32_t seq,
                    uint32_t size)
{
    memset(out, 0, FXM_HEADER_LEN + FXM_SIG_LEN);
    memcpy(out, "FXN1", 4);
    strncpy((char *)out + 4, station, FXM_STATION_LEN);
    out[20] = layout;
    put32(out + 24, seq);
    put32(out + 28, size);
    uint8_t *img = out + FXM_HEADER_LEN + FXM_SIG_LEN;
    for (uint32_t i = 0; i < size; i++)
        img[i] = (uint8_t)(i * 7);
    memset(out + 32, 0xAB, 32);
    fx_sha256(img, size, out + 64);
    strncpy((char *)out + 96, "v1 test", FXM_VERSION_LEN);
    uint8_t h[32];
    fx_sha256(out, FXM_HEADER_LEN, h);
    ECDSA_SIG *sig = ECDSA_do_sign(h, 32, key);
    const BIGNUM *r, *s;
    ECDSA_SIG_get0(sig, &r, &s);
    BN_bn2binpad(r, out + FXM_HEADER_LEN, 32);
    BN_bn2binpad(s, out + FXM_HEADER_LEN + 32, 32);
    ECDSA_SIG_free(sig);
    return FXM_HEADER_LEN + FXM_SIG_LEN + size;
}

int manifest_tests(int *checks, int *failures)
{
#define MCHECK(c)                                                                \
    do {                                                                         \
        (*checks)++;                                                             \
        if (!(c)) {                                                              \
            (*failures)++;                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);         \
        }                                                                        \
    } while (0)
    EC_KEY *key = EC_KEY_new_by_curve_name(NID_X9_62_prime256v1);
    EC_KEY_generate_key(key);
    uint8_t pub[65];
    EC_POINT_point2oct(EC_KEY_get0_group(key), EC_KEY_get0_public_key(key), POINT_CONVERSION_UNCOMPRESSED, pub,
                       65, NULL);
    EC_KEY *other = EC_KEY_new_by_curve_name(NID_X9_62_prime256v1);
    EC_KEY_generate_key(other);
    static uint8_t buf[FXM_MAX_PAYLOAD + 16];
    fxm_release_t rel;
    int before = *failures;

    size_t n = build(buf, key, "plc1", FXM_LAYOUT_LEGACY, 5, FX_REGION_LEGACY);
    MCHECK(fxm_parse(buf, n, pub, "plc1", 4, &rel) == FXM_OK);
    MCHECK(rel.seq == 5 && rel.image_size == FX_REGION_LEGACY && !strcmp(rel.version, "v1 test"));
    MCHECK(fxm_parse(buf, n, pub, "plc2", 4, &rel) == FXM_ERR_STATION);
    MCHECK(fxm_parse(buf, n, pub, "plc1", 5, &rel) == FXM_ERR_SEQ);
    MCHECK(fxm_parse(buf, n - 1, pub, "plc1", 0, &rel) == FXM_ERR_SIZE);
    buf[FXM_HEADER_LEN + FXM_SIG_LEN + 10] ^= 1;
    MCHECK(fxm_parse(buf, n, pub, "plc1", 0, &rel) == FXM_ERR_IMAGE_HASH);
    buf[FXM_HEADER_LEN + FXM_SIG_LEN + 10] ^= 1;
    buf[40] ^= 1; /* base hash inside the signed header */
    MCHECK(fxm_parse(buf, n, pub, "plc1", 0, &rel) == FXM_ERR_SIGNATURE);
    buf[40] ^= 1;
    buf[0] = 'X';
    MCHECK(fxm_parse(buf, n, pub, "plc1", 0, &rel) == FXM_ERR_MAGIC);

    n = build(buf, other, "plc1", FXM_LAYOUT_LEGACY, 5, FX_REGION_LEGACY);
    MCHECK(fxm_parse(buf, n, pub, "plc1", 0, &rel) == FXM_ERR_SIGNATURE);

    n = build(buf, key, "plc1", FXM_LAYOUT_16K, 9, FX_REGION_16K);
    MCHECK(fxm_parse(buf, n, pub, "plc1", 0, &rel) == FXM_OK && rel.layout == FXM_LAYOUT_16K);
    n = build(buf, key, "plc1", FXM_LAYOUT_16K, 9, FX_REGION_LEGACY);
    MCHECK(fxm_parse(buf, n, pub, "plc1", 0, &rel) == FXM_ERR_LAYOUT);
    n = build(buf, key, "plc1", 3, 9, FX_REGION_LEGACY);
    MCHECK(fxm_parse(buf, n, pub, "plc1", 0, &rel) == FXM_ERR_LAYOUT);

    /* fixture produced by tools/fx_release.py (cross-implementation check), if present */
    const char *fx = getenv("FX_RELEASE_FIXTURE");
    if (fx) {
        char path[512];
        snprintf(path, sizeof path, "%s.bin", fx);
        FILE *f = fopen(path, "rb");
        snprintf(path, sizeof path, "%s.pub", fx);
        FILE *g = fopen(path, "rb");
        uint8_t fpub[65];
        MCHECK(f && g && fread(fpub, 1, 65, g) == 65);
        if (f) {
            n = fread(buf, 1, sizeof buf, f);
            MCHECK(fxm_parse(buf, n, fpub, "fixture", 0, &rel) == FXM_OK);
            fclose(f);
        }
        if (g)
            fclose(g);
    } else {
        printf("SKIP python release fixture (FX_RELEASE_FIXTURE not set)\n");
    }
    printf("%s manifest\n", *failures == before ? "PASS" : "FAIL");
    EC_KEY_free(key);
    EC_KEY_free(other);
    return 0;
}
