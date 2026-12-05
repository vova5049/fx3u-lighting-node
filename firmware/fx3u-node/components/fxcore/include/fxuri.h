/* MQTT broker URI selection for the TLS-only image.
 * Pure C, no IDF: host-tested in host/test_uri.c. */
#pragma once
#include <stddef.h>

typedef enum {
    FX_URI_TLS = 0,      /* cfg is already mqtts:// - used as is */
    FX_URI_MIGRATED = 1, /* cfg is the known legacy plaintext URI - replaced by tls_uri */
    FX_URI_REFUSED = -1, /* anything else (other mqtt://, ws://, empty, too long): no login at all */
} fx_uri_result_t;

/* cfg: URI from the config partition. legacy: the one plaintext URI that is migrated ("mqtt://host:1883").
 * tls_uri: its TLS replacement. out gets the URI to use (only for a result >= 0). Never falls back to plaintext. */
fx_uri_result_t fx_mqtt_uri_select(const char *cfg, const char *legacy, const char *tls_uri, char *out, size_t n);
