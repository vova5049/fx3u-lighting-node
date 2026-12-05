/* Signed program release.
 *
 * Wire format (one binary MQTT payload, all integers little endian):
 *   header (128 B, canonical, signed):
 *     0   magic "FXN1"
 *     4   station[16]  ASCII, NUL padded
 *     20  layout u8    1 = legacy_6096, 2 = observed_16k
 *     21  reserved[3]  zero
 *     24  seq u32      monotonic per station
 *     28  image_size u32
 *     32  base_sha256[32]   image that must be in the PLC before the write
 *     64  image_sha256[32]
 *     96  version[32]  UTF-8, NUL padded, display only
 *   signature (64 B): ECDSA P-256 raw r||s over SHA-256(header)
 *   image (image_size B)
 */
#ifndef FXMANIFEST_H
#define FXMANIFEST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FXM_HEADER_LEN 128u
#define FXM_SIG_LEN 64u
#define FXM_STATION_LEN 16u
#define FXM_VERSION_LEN 32u
#define FXM_LAYOUT_LEGACY 1u
#define FXM_LAYOUT_16K 2u
#define FXM_MAX_PAYLOAD (FXM_HEADER_LEN + FXM_SIG_LEN + 32000u)

typedef enum {
    FXM_OK = 0,
    FXM_ERR_SIZE,
    FXM_ERR_MAGIC,
    FXM_ERR_LAYOUT,
    FXM_ERR_SIGNATURE,
    FXM_ERR_STATION,
    FXM_ERR_IMAGE_HASH,
    FXM_ERR_SEQ,
    FXM_ERR_URL,
    FXM_ERR_FLAGS,
} fxm_err_t;

typedef struct {
    char station[FXM_STATION_LEN + 1];
    uint8_t layout;
    uint32_t seq;
    uint32_t image_size;
    uint8_t base_sha256[32];
    uint8_t image_sha256[32];
    char version[FXM_VERSION_LEN + 1];
    const uint8_t *image; /* points into the payload */
} fxm_release_t;

const char *fxm_err_name(fxm_err_t e);

/* D21: signed ESP firmware release (OTA), same key as the program releases.
 *   header (128 B, signed):
 *     0   magic "FXF1"
 *     4   station[16]  ASCII, NUL padded; "*" = every station
 *     20  flags u8     bit0 TX_WIRED, bit1 WRITE_ENABLE, bit2 BAUD_SWITCH, bit3 CLOCK_SET (of the new image)
 *     21  reserved[3]  zero
 *     24  seq u32      monotonic per device
 *     28  image_size u32
 *     32  image_sha256[32]
 *     64  project[32]  "fx3u_node", NUL padded
 *     96  version[32]  [A-Za-z0-9._-], NUL padded
 *   signature (64 B) over SHA-256(header)
 *   url (rest, 8..200 B ASCII, "http://"): not signed; size and SHA are. */
#define FXF_URL_MAX 200u
#define FXF_FLAG_TX 1u
#define FXF_FLAG_WRITE 2u
#define FXF_FLAG_BAUD 4u
#define FXF_FLAG_CLOCK 8u
#define FXF_MAX_IMAGE 0x1D0000u /* ota_0 / ota_1 size (partitions.csv) */

typedef struct {
    char station[FXM_STATION_LEN + 1];
    uint8_t flags;
    uint32_t seq;
    uint32_t image_size;
    uint8_t image_sha256[32];
    char project[33];
    char version[FXM_VERSION_LEN + 1];
    char url[FXF_URL_MAX + 1];
} fxm_firmware_t;

/* Order: size, magic, flags/reserved/size, signature, station, project, url, seq.
 * allowed_flags: flags the device accepts (D20: no WRITE before GO). */
fxm_err_t fxm_parse_firmware(const uint8_t *payload, size_t n, const uint8_t pubkey65[65], const char *station,
                             uint32_t last_seq, uint8_t allowed_flags, fxm_firmware_t *out);

/* Verifies in this order: size, magic, layout/size, signature, station, image hash, seq.
 * last_seq: highest seq installed on this station (0 = none). seq must be > last_seq. */
fxm_err_t fxm_parse(const uint8_t *payload, size_t n, const uint8_t pubkey65[65], const char *station,
                    uint32_t last_seq, fxm_release_t *out);

/* Platform signature check (port_openssl.c / port_mbedtls.c): 0 = valid. */
int fx_ecdsa_p256_verify(const uint8_t pubkey65[65], const uint8_t hash32[32], const uint8_t sig64[64]);

#ifdef __cplusplus
}
#endif
#endif
