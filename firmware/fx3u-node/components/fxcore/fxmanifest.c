#include "fxmanifest.h"

#include <stdbool.h>
#include <string.h>

#include "fxproto.h"

const char *fxm_err_name(fxm_err_t e)
{
    static const char *n[] = {"ok", "size", "magic", "layout", "signature", "station", "image_hash", "seq", "url", "flags"};
    return (unsigned)e < sizeof n / sizeof n[0] ? n[e] : "unknown";
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void text(char *dst, const uint8_t *src, size_t n)
{
    memcpy(dst, src, n);
    dst[n] = 0;
}

fxm_err_t fxm_parse(const uint8_t *p, size_t n, const uint8_t pubkey65[65], const char *station,
                    uint32_t last_seq, fxm_release_t *out)
{
    memset(out, 0, sizeof *out);
    if (n < FXM_HEADER_LEN + FXM_SIG_LEN)
        return FXM_ERR_SIZE;
    if (memcmp(p, "FXN1", 4))
        return FXM_ERR_MAGIC;
    uint8_t layout = p[20];
    uint32_t size = le32(p + 28);
    if (p[21] || p[22] || p[23])
        return FXM_ERR_LAYOUT;
    if (!((layout == FXM_LAYOUT_LEGACY && size == FX_REGION_LEGACY) ||
          (layout == FXM_LAYOUT_16K && size == FX_REGION_16K)))
        return FXM_ERR_LAYOUT;
    if (n != FXM_HEADER_LEN + FXM_SIG_LEN + size)
        return FXM_ERR_SIZE;
    uint8_t h[32];
    fx_sha256(p, FXM_HEADER_LEN, h);
    if (fx_ecdsa_p256_verify(pubkey65, h, p + FXM_HEADER_LEN))
        return FXM_ERR_SIGNATURE;
    /* Fields are trusted only after the signature check. */
    text(out->station, p + 4, FXM_STATION_LEN);
    size_t sl = strlen(out->station);
    for (size_t i = sl; i < FXM_STATION_LEN; i++)
        if (p[4 + i])
            return FXM_ERR_STATION; /* NUL padding only */
    if (strcmp(out->station, station))
        return FXM_ERR_STATION;
    const uint8_t *image = p + FXM_HEADER_LEN + FXM_SIG_LEN;
    fx_sha256(image, size, h);
    if (memcmp(h, p + 64, 32))
        return FXM_ERR_IMAGE_HASH;
    out->layout = layout;
    out->seq = le32(p + 24);
    out->image_size = size;
    memcpy(out->base_sha256, p + 32, 32);
    memcpy(out->image_sha256, p + 64, 32);
    text(out->version, p + 96, FXM_VERSION_LEN);
    out->image = image;
    if (out->seq <= last_seq)
        return FXM_ERR_SEQ;
    return FXM_OK;
}

fxm_err_t fxm_parse_firmware(const uint8_t *p, size_t n, const uint8_t pubkey65[65], const char *station,
                             uint32_t last_seq, uint8_t allowed_flags, fxm_firmware_t *out)
{
    memset(out, 0, sizeof *out);
    if (n < FXM_HEADER_LEN + FXM_SIG_LEN + 8 || n > FXM_HEADER_LEN + FXM_SIG_LEN + FXF_URL_MAX)
        return FXM_ERR_SIZE;
    if (memcmp(p, "FXF1", 4))
        return FXM_ERR_MAGIC;
    uint8_t flags = p[20];
    uint32_t size = le32(p + 28);
    if (p[21] || p[22] || p[23] || (flags & ~15u) || size < 1024 || size > FXF_MAX_IMAGE)
        return FXM_ERR_LAYOUT;
    uint8_t h[32];
    fx_sha256(p, FXM_HEADER_LEN, h);
    if (fx_ecdsa_p256_verify(pubkey65, h, p + FXM_HEADER_LEN))
        return FXM_ERR_SIGNATURE;
    text(out->station, p + 4, FXM_STATION_LEN);
    size_t sl = strlen(out->station);
    for (size_t i = sl; i < FXM_STATION_LEN; i++)
        if (p[4 + i])
            return FXM_ERR_STATION;
    if (strcmp(out->station, "*") && strcmp(out->station, station))
        return FXM_ERR_STATION;
    text(out->project, p + 64, 32);
    if (strcmp(out->project, "fx3u_node"))
        return FXM_ERR_MAGIC;
    if (flags & ~allowed_flags)
        return FXM_ERR_FLAGS;
    size_t ul = n - FXM_HEADER_LEN - FXM_SIG_LEN;
    const uint8_t *u = p + FXM_HEADER_LEN + FXM_SIG_LEN;
    for (size_t i = 0; i < ul; i++)
        if (u[i] <= 0x20 || u[i] >= 0x7F || u[i] == '"' || u[i] == '\\')
            return FXM_ERR_URL;
    memcpy(out->url, u, ul);
    out->url[ul] = 0;
    if (strncmp(out->url, "http://", 7)) /* no CA bundle in the node: plain HTTP in the LAN only */
        return FXM_ERR_URL;
    out->flags = flags;
    out->seq = le32(p + 24);
    out->image_size = size;
    memcpy(out->image_sha256, p + 32, 32);
    text(out->version, p + 96, FXM_VERSION_LEN);
    /* the version goes into HA JSON: [A-Za-z0-9._-] only, NUL padded */
    size_t vl = strlen(out->version);
    if (!vl)
        return FXM_ERR_MAGIC;
    for (size_t i = 0; i < 32; i++) {
        uint8_t c = p[96 + i];
        bool ok = i < vl ? (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                               c == '.' || c == '_' || c == '-'
                         : c == 0;
        if (!ok)
            return FXM_ERR_MAGIC;
    }
    if (out->seq <= last_seq)
        return FXM_ERR_SEQ;
    return FXM_OK;
}
