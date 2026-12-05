/* fx_mqtt_uri_select: TLS only, no plaintext fallback. */
#include <stdio.h>
#include <string.h>

#include "fxuri.h"

static int c, f;
#define CHECK(x)                                                         \
    do {                                                                 \
        c++;                                                             \
        if (!(x)) {                                                      \
            f++;                                                         \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); \
        }                                                                \
    } while (0)

#define LEG "mqtt://192.0.2.226:1883"
#define TLS "mqtts://192.0.2.226:8883"

int main(void)
{
    char o[64];
    CHECK(fx_mqtt_uri_select(LEG, LEG, TLS, o, sizeof o) == FX_URI_MIGRATED && !strcmp(o, TLS));
    CHECK(fx_mqtt_uri_select("mqtts://198.51.100.5:8883", LEG, TLS, o, sizeof o) == FX_URI_TLS &&
          !strcmp(o, "mqtts://198.51.100.5:8883"));
    /* refused: other plaintext, other schemes, near-misses of the legacy URI, credentials in the URI */
    const char *bad[] = {"mqtt://198.51.100.5:1883", "mqtt://192.0.2.226", "mqtt://192.0.2.226:18830",
                         "mqtt://192.0.2.226:1883/", "MQTT://192.0.2.226:1883", "ws://192.0.2.226:9001",
                         "mqtts://", "mqtts://u:p@192.0.2.226:8883", "", "tcp://192.0.2.226:1883"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        strcpy(o, "x");
        CHECK(fx_mqtt_uri_select(bad[i], LEG, TLS, o, sizeof o) == FX_URI_REFUSED && o[0] == 0);
    }
    /* a plaintext tls_uri is never used */
    CHECK(fx_mqtt_uri_select(LEG, LEG, LEG, o, sizeof o) == FX_URI_REFUSED);
    /* no legacy configured: only mqtts:// */
    CHECK(fx_mqtt_uri_select(LEG, "", TLS, o, sizeof o) == FX_URI_REFUSED);
    /* too small output buffer */
    CHECK(fx_mqtt_uri_select(LEG, LEG, TLS, o, 8) == FX_URI_REFUSED);
    CHECK(fx_mqtt_uri_select(NULL, LEG, TLS, o, sizeof o) == FX_URI_REFUSED);
    printf("test_uri: %d checks, %d failed\n", c, f);
    return f != 0;
}
