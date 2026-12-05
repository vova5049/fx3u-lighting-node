/* Target platform functions (ESP-IDF mbedTLS). The host build uses host/port_openssl.c. */
#include <string.h>

#include "fxmanifest.h"
#include "fxproto.h"
#include "mbedtls/bignum.h"
#include "mbedtls/ecdsa.h"
#include "mbedtls/ecp.h"
#include "mbedtls/sha256.h"

void fx_sha256(const uint8_t *data, size_t n, uint8_t out[32])
{
    mbedtls_sha256(data, n, out, 0);
}

int fx_ecdsa_p256_verify(const uint8_t pubkey65[65], const uint8_t hash32[32], const uint8_t sig64[64])
{
    mbedtls_ecp_group grp;
    mbedtls_ecp_point q;
    mbedtls_mpi r, s;
    mbedtls_ecp_group_init(&grp);
    mbedtls_ecp_point_init(&q);
    mbedtls_mpi_init(&r);
    mbedtls_mpi_init(&s);
    int rc = mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1);
    if (!rc)
        rc = mbedtls_ecp_point_read_binary(&grp, &q, pubkey65, 65);
    if (!rc)
        rc = mbedtls_ecp_check_pubkey(&grp, &q);
    if (!rc)
        rc = mbedtls_mpi_read_binary(&r, sig64, 32);
    if (!rc)
        rc = mbedtls_mpi_read_binary(&s, sig64 + 32, 32);
    if (!rc)
        rc = mbedtls_ecdsa_verify(&grp, hash32, 32, &q, &r, &s);
    mbedtls_mpi_free(&s);
    mbedtls_mpi_free(&r);
    mbedtls_ecp_point_free(&q);
    mbedtls_ecp_group_free(&grp);
    return rc ? -1 : 0;
}
