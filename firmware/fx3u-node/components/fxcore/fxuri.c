#include "fxuri.h"

#include <string.h>

static int copy(char *out, size_t n, const char *s)
{
    size_t l = strlen(s);
    if (l + 1 > n)
        return -1;
    memcpy(out, s, l + 1);
    return 0;
}

fx_uri_result_t fx_mqtt_uri_select(const char *cfg, const char *legacy, const char *tls_uri, char *out, size_t n)
{
    if (!cfg || !out || n == 0)
        return FX_URI_REFUSED;
    out[0] = 0;
    if (!strncmp(cfg, "mqtts://", 8) && cfg[8] && !strchr(cfg, '@')) /* no user:pass@ in the URI */
        return copy(out, n, cfg) ? FX_URI_REFUSED : FX_URI_TLS;
    if (legacy && tls_uri && legacy[0] && !strcmp(cfg, legacy) && !strncmp(tls_uri, "mqtts://", 8))
        return copy(out, n, tls_uri) ? FX_URI_REFUSED : FX_URI_MIGRATED;
    return FX_URI_REFUSED;
}
