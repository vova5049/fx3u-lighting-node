/* fx3u-node application: configuration (NVS partition "fxcfg"), Wi-Fi, MQTT discovery for
 * Home Assistant, PLC polling, signed releases and the update entity. */
#include "node.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_http_client.h"
#include "esp_netif_sntp.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "mbedtls/sha256.h"
#include "mbedtls/ssl.h"
#include "mbedtls/platform_util.h" /* mbedtls_platform_zeroize */
#include "mbedtls/net_sockets.h" /* MBEDTLS_ERR_NET_* */
#include "esp_random.h"
#include "fxlinks.h" /* fx_bridge_key */
#include <sys/time.h>
#include <time.h>
#include <stdarg.h>
#include <stdio.h>
#include "esp_task_wdt.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "fxdeploy.h"
#include "fxmanifest.h"
#include "fxproto.h"
#include "fxsniff.h"
#include "fxuri.h"
#include "lwip/sockets.h"
#include "mqtt_client.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "links.h"
#include "plc_port.h"
#include "sdkconfig.h"

static const char *TAG = "node";
extern const uint8_t release_pub_start[] asm("_binary_release_pub_bin_start");
extern const uint8_t release_pub_end[] asm("_binary_release_pub_bin_end");
/* own CA of the home broker: public, EMBED_TXTFILES = NUL-terminated PEM */
extern const char mqtt_ca_pem[] asm("_binary_mqtt_ca_crt_start");

#define BOOT_GPIO 9 /* strapping pin: read only at run time (D11c) */
#ifndef CONFIG_FX3U_BAUD_SWITCH
#define CONFIG_FX3U_BAUD_SWITCH 0
#endif
#ifndef CONFIG_FX3U_CLOCK_SET
#define CONFIG_FX3U_CLOCK_SET 0
#endif
#define CLK_OFF 255
#define CLK_AUTO_UNSET 255
#define DIAG_PERIOD_MS 10000
#define CLOCK_AUTO_LIMIT_S 2      /* D26: auto-set when |PLC - NTP| > 2 s */
#define CLOCK_AUTO_MIN_GAP_MS (6LL * 3600 * 1000)

/* ---------------- configuration ---------------- */
typedef struct {
    char ssid[33], pass[65], ssid2[33], pass2[65], ssid3[33], pass3[65], uri[128], user[64], mqpass[64], station[FXM_STATION_LEN + 1];
    char ntp[64], tz[48];
    uint8_t layout; /* FXM_LAYOUT_* */
    uint8_t x_count, y_count;
    uint32_t baud;    /* D23: wanted PLC link speed (9600 / 115200) */
    uint8_t clk_d;    /* D26: first D of the clock mailbox, CLK_OFF = no clock writes */
    uint8_t clk_auto; /* D26: 1 = auto clock, 0 = off, CLK_AUTO_UNSET = auto when the program has D41 bit 0 */
    uint8_t link_key[32]; /* ESP-NOW: HMAC key shared by the stations (secret, never logged) */
    bool have_link_key;
    bool have_wifi, have_mqtt;
} cfg_t;
static cfg_t cfg = {.layout = FXM_LAYOUT_LEGACY, .x_count = 24, .y_count = 24, .baud = FX_BAUD_LOW,
                    .clk_d = CLK_OFF, .clk_auto = CLK_AUTO_UNSET, .ntp = "pool.ntp.org", .tz = "CET-1CEST,M3.5.0,M10.5.0/3"};

static bool station_name_ok(const char *s)
{
    size_t n = strlen(s);
    if (!n || n > FXM_STATION_LEN || !strcmp(s, "unset"))
        return false;
    for (; *s; s++)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') || *s == '_' || *s == '-'))
            return false;
    return true;
}

static void cfg_str(nvs_handle_t h, const char *k, char *dst, size_t cap)
{
    size_t n = cap;
    if (nvs_get_str(h, k, dst, &n) != ESP_OK)
        dst[0] = 0;
}

/* 2026-12-03 (plc2 boot loop after cmd/layout 2, owner: "must be caught and rolled back"):
 * every boot that does not reach HEALTHY (MQTT up for HEALTHY_MS, enough free heap) is counted in RTC
 * memory. From FAST_BOOT_MAX on: SAFE MODE - layout override removed (back to fxcfg), no PLC session,
 * no ESP-NOW, no HA discovery; MQTT commands and firmware OTA only. A pending OTA image is rolled back
 * at once. Exit: cmd/safe OFF, a new OTA image, or a power-on. */
#define FAST_BOOT_MAGIC 0x46424F54u
#define FAST_BOOT_MAX 3u
#define HEALTHY_MS (120u * 1000u)
#define STABLE_MS (20u * 60u * 1000u)            /* counter cleared only after 20 min healthy */
#define UNHEALTHY_RESTART_MS (5u * 60u * 1000u)  /* MQTT seen, not healthy: restart (counted) ... */
#define UNHEALTHY_RESTART_END_MS (15u * 60u * 1000u) /* ... only in this window */
#define SAFE_EXIT_MS (30u * 60u * 1000u)         /* safe mode tries a normal boot again */
#define HEAP_MIN_OK 16384u                      /* below this the boot is not healthy, OTA not confirmed */
RTC_NOINIT_ATTR static uint32_t fast_boot_magic, fast_boots;
static bool safe_mode, healthy;
static size_t img_a_size; /* recover may need a bigger image than the boot layout */
static volatile uint32_t mqtt_connects;

static void load_config(void)
{
    strcpy(cfg.station, "unset");
    if (nvs_flash_init_partition("fxcfg") != ESP_OK) {
        ESP_LOGW(TAG, "no fxcfg partition data: offline mode");
        return;
    }
    nvs_handle_t h;
    if (nvs_open_from_partition("fxcfg", "fxnode", NVS_READONLY, &h) != ESP_OK) {
        ESP_LOGW(TAG, "no configuration (namespace fxnode): offline mode");
        return;
    }
    cfg_str(h, "wifi_ssid", cfg.ssid, sizeof cfg.ssid);
    cfg_str(h, "wifi_pass", cfg.pass, sizeof cfg.pass);
    cfg_str(h, "wifi_ssid2", cfg.ssid2, sizeof cfg.ssid2);
    cfg_str(h, "wifi_pass2", cfg.pass2, sizeof cfg.pass2);
    cfg_str(h, "wifi_ssid3", cfg.ssid3, sizeof cfg.ssid3);
    cfg_str(h, "wifi_pass3", cfg.pass3, sizeof cfg.pass3);
    char tmp[64];
    cfg_str(h, "ntp", tmp, sizeof tmp);
    if (tmp[0])
        strcpy(cfg.ntp, tmp);
    cfg_str(h, "tz", tmp, sizeof tmp);
    if (tmp[0] && strlen(tmp) < sizeof cfg.tz)
        strcpy(cfg.tz, tmp);
    nvs_get_u32(h, "baud", &cfg.baud);
    if (cfg.baud != FX_BAUD_HIGH)
        cfg.baud = FX_BAUD_LOW;
    nvs_get_u8(h, "clk_d", &cfg.clk_d);
    if (cfg.clk_d != CLK_OFF && cfg.clk_d > 127 - FX_CLK_WORDS + 1)
        cfg.clk_d = CLK_OFF; /* mailbox must fit in D0..D127 */
    nvs_get_u8(h, "clk_auto", &cfg.clk_auto);
    {
        char hx[65];
        cfg_str(h, "link_key", hx, sizeof hx);
        cfg.have_link_key = strlen(hx) == 64;
        for (int i = 0; cfg.have_link_key && i < 32; i++) {
            unsigned v;
            cfg.have_link_key = sscanf(hx + 2 * i, "%2x", &v) == 1;
            cfg.link_key[i] = (uint8_t)v;
        }
        memset(hx, 0, sizeof hx);
    }
    cfg_str(h, "mqtt_uri", cfg.uri, sizeof cfg.uri);
    cfg_str(h, "mqtt_user", cfg.user, sizeof cfg.user);
    cfg_str(h, "mqtt_pass", cfg.mqpass, sizeof cfg.mqpass);
    char st[FXM_STATION_LEN + 1];
    cfg_str(h, "station", st, sizeof st);
    bool st_ok = st[0] != 0;
    for (const char *c = st; *c; c++) /* the station name goes into MQTT topics and JSON */
        st_ok = st_ok && ((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '_' || *c == '-');
    if (st_ok)
        strcpy(cfg.station, st);
    else if (st[0])
        ESP_LOGE(TAG, "station name rejected: only [a-z0-9_-]");
    { /* station rename over MQTT (cmd/station): override in fxstate, checked like fxcfg */
        nvs_handle_t s2;
        char ov[FXM_STATION_LEN + 1] = "";
        size_t n2 = sizeof ov;
        if (nvs_open("fxstate", NVS_READONLY, &s2) == ESP_OK) {
            if (nvs_get_str(s2, "station", ov, &n2) == ESP_OK && station_name_ok(ov)) {
                ESP_LOGW(TAG, "station renamed over MQTT: %s -> %s", cfg.station, ov);
                strcpy(cfg.station, ov);
            }
            nvs_close(s2);
        }
    }
    nvs_get_u8(h, "layout", &cfg.layout);
    if (safe_mode) { /* boot loop: the layout override goes away (rollback of the config change) */
        nvs_handle_t s4;
        if (nvs_open("fxstate", NVS_READWRITE, &s4) == ESP_OK) {
            if (nvs_erase_key(s4, "layout") == ESP_OK)
                nvs_commit(s4);
            nvs_close(s4);
        }
        ESP_LOGE(TAG, "SAFE MODE (boot loop x%" PRIu32 "): cmd/layout override removed", fast_boots);
    } else { /* owner 2026-12-02: layout override over MQTT (cmd/layout 1|2), fxstate wins over fxcfg */
        nvs_handle_t s3;
        uint8_t lo;
        if (nvs_open("fxstate", NVS_READONLY, &s3) == ESP_OK) {
            if (nvs_get_u8(s3, "layout", &lo) == ESP_OK && (lo == 1 || lo == 2))
                cfg.layout = lo;
            nvs_close(s3);
        }
    }
    nvs_get_u8(h, "x_count", &cfg.x_count);
    nvs_get_u8(h, "y_count", &cfg.y_count);
    if (cfg.x_count > 24)
        cfg.x_count = 24;
    if (cfg.y_count > 24)
        cfg.y_count = 24;
    nvs_close(h);
    cfg.have_wifi = cfg.ssid[0] != 0 || cfg.ssid2[0] != 0 || cfg.ssid3[0] != 0;
    cfg.have_mqtt = cfg.have_wifi && cfg.uri[0] != 0;
    /* never log secrets: only presence */
    ESP_LOGI(TAG, "config: station=%s layout=%u wifi=%s wifi2=%s wifi3=%s mqtt=%s baud=%lu clk_d=%u clk_auto=%u", cfg.station,
             cfg.layout, cfg.ssid[0] ? "set" : "unset", cfg.ssid2[0] ? "set" : "unset", cfg.ssid3[0] ? "set" : "unset", cfg.have_mqtt ? "set" : "unset",
             (unsigned long)cfg.baud, cfg.clk_d, cfg.clk_auto);
}

/* ---------------- state (NVS "nvs", namespace fxstate) ---------------- */
typedef struct {
    uint32_t last_seq;
    bool service;
    bool marker;          /* D17 deploy in progress */
    uint8_t m_base[32], m_cand[32];
    uint32_t m_seq;
    uint8_t m_layout;
    uint32_t baud;        /* D23: HA select overrides fxcfg; 0 = use fxcfg */
    uint32_t fw_seq;      /* D21: last installed firmware release */
} pstate_t;
static pstate_t ps;

static void state_load(void)
{
    nvs_handle_t h;
    if (nvs_open("fxstate", NVS_READONLY, &h) != ESP_OK)
        return;
    uint8_t v = 0;
    nvs_get_u32(h, "last_seq", &ps.last_seq);
    nvs_get_u32(h, "baud", &ps.baud);
    nvs_get_u32(h, "fw_seq", &ps.fw_seq);
    if (nvs_get_u8(h, "service", &v) == ESP_OK)
        ps.service = v;
    size_t n = 32;
    if (nvs_get_blob(h, "m_base", ps.m_base, &n) == ESP_OK && n == 32) {
        n = 32;
        ps.marker = nvs_get_blob(h, "m_cand", ps.m_cand, &n) == ESP_OK && n == 32 &&
                    nvs_get_u32(h, "m_seq", &ps.m_seq) == ESP_OK && nvs_get_u8(h, "m_layout", &ps.m_layout) == ESP_OK;
    }
    nvs_close(h);
}

static esp_err_t state_set_u32(const char *k, uint32_t v)
{
    nvs_handle_t h;
    esp_err_t e = nvs_open("fxstate", NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = nvs_set_u32(h, k, v);
        if (e == ESP_OK)
            e = nvs_commit(h);
        nvs_close(h);
    }
    return e;
}

static esp_err_t state_set_u8(const char *k, uint8_t v)
{
    nvs_handle_t h;
    esp_err_t e = nvs_open("fxstate", NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = nvs_set_u8(h, k, v);
        if (e == ESP_OK)
            e = nvs_commit(h);
        nvs_close(h);
    }
    return e;
}

/* ---------------- shared runtime status ---------------- */
typedef struct {
    const char *link;  /* rx_only_build | no_plc | ok | cpu_profile | foreign_master | full_read | busy | pins_fail */
    bool run_known, run;
    uint32_t x, y;
    uint16_t err_relay, scan_x10;
    bool image_known;
    uint8_t image_sha[32];
    const char *release_status; /* none | valid | base_mismatch | invalid:<why> */
    bool release_valid;
    char release_version[FXM_VERSION_LEN + 1];
    uint8_t release_sha[32], release_base[32];
    uint32_t release_seq;
    bool in_progress;
    int percent;
    char last_result[96];
    /* D22 diagnostics, D26 clock */
    bool diag_known;
    uint16_t d80[13];   /* D8000..D8012 */
    uint16_t d806[10];  /* D8060..D8069 */
    bool rtc_known;
    uint16_t rtc[7];    /* D8013..D8019: s, min, h, day, month, year, weekday */
    bool drift_known;
    int32_t drift_s;    /* PLC - NTP local time */
    const char *clock_result;
    uint32_t baud_now;
    const char *baud_result;
    /* D21 firmware */
    bool fw_valid;
    fxm_firmware_t fw;
    const char *fw_status;
    bool fw_in_progress;
    bool plc_op; /* install, recover or clock write in progress */
    int fw_percent;
} status_t;
static status_t st = {.link = "starting", .release_status = "none", .percent = -1, .clock_result = "none",
                      .baud_now = FX_BAUD_LOW, .baud_result = "9600", .fw_status = "none", .fw_percent = -1};
static SemaphoreHandle_t lock;
static esp_mqtt_client_handle_t mqtt;
static bool mqtt_up;
static uint8_t *rx_buf;      /* MQTT parts are assembled here */
/* heap low-water phase label (heapwatch_task) */
static volatile const char *heap_phase = "boot";
#define HEAP_PHASE(p) (heap_phase = (p))
static uint8_t *release_buf; /* complete payload; changes only under rel_lock and never during install */
static size_t release_len;
static SemaphoreHandle_t rel_lock;
static bool install_busy;    /* under rel_lock */
static bool nvs_state_broken; /* state NVS could not be opened; write actions blocked */
static bool g_pins_ok;
static volatile uint32_t want_cmd_ms; /* install/recover expire after CMD_TTL_MS */
#define CMD_TTL_MS 60000u
static volatile bool want_install, want_recover, want_full_read, want_clock, want_reconnect, want_fw;
static volatile bool rename_pending;
static bool ota_running(void);
static bool image_pending(void);
static bool time_synced;
static uint8_t fw_buf[FXM_HEADER_LEN + FXM_SIG_LEN + FXF_URL_MAX];
static size_t fw_len;

static void hex12(const uint8_t *sha, char out[13])
{
    for (int i = 0; i < 6; i++)
        sprintf(out + 2 * i, "%02x", sha[i]);
}

/* ---------------- MQTT / Home Assistant ---------------- */
static void topic(char *out, size_t cap, const char *suffix)
{
    snprintf(out, cap, "fx3u/%s/%s", cfg.station, suffix);
}

static void pub(const char *suffix, const char *payload, bool retain)
{
    if (!mqtt_up)
        return;
    char t[96];
    topic(t, sizeof t, suffix);
    esp_mqtt_client_publish(mqtt, t, payload, 0, 1, retain);
}

/* Zone state freshness (owner 2026-12-02: "tylko jeśli stan jest nieświeży to ma być oznaczone"): the light
 * entities are unavailable only while the Y image is older than ZONE_STALE_MS (bridge, service, no PLC). */
#define ZONE_STALE_MS 5000u
static volatile uint32_t y_fresh_ms; /* time of the last good Y read (0 = never) */
static int zones_avail_pub = -1;           /* last published zones/avail (avail_task only) */
/* 2026-12-03: zones/avail blinked offline for < 1 s every few seconds (Y image older than ZONE_STALE_MS).
 * Measured in avail_task, published in diag: the longest Y age, the loop stage at that time, the gap count. */
/* the gap is measured at every good Y read (exact, also without MQTT); avail_task only
 * notes the loop stage at the largest age and whether the gap had a service or bridge period (excluded). */
static volatile uint8_t plc_stage; /* defined again below (stall diagnosis) */
static portMUX_TYPE ygap_mux = portMUX_INITIALIZER_UNLOCKED;
static struct {
    uint32_t max_ms, last_ms, n;
    int max_stage, last_stage;
} ygap = {0, 0, 0, -1, -1};
static volatile uint32_t gap_hint_age;
static volatile int gap_hint_stage = -1;
static volatile bool gap_excl;

/* age of a "ms | 1" time stamp: it can be 1 ms ahead of now (no signed cast, which made a
 * stamp older than 24.9 days fresh; only up to 1 s ahead counts as 0, else the unsigned age) */
static uint32_t stamp_age(uint32_t now, uint32_t at)
{
    return at - now < 1000u ? 0u : now - at;
}

static __attribute__((unused)) void ygap_note(uint32_t now, uint32_t prev) /* plc_task, at a good Y read */
{
    uint32_t gap = prev ? stamp_age(now, prev) : 0u;
    int hs = gap_hint_stage;
    bool excl = gap_excl;
    gap_hint_age = 0;
    gap_hint_stage = -1;
    gap_excl = false;
    if (!prev || excl)
        return;
    if (hs < 0)
        hs = plc_stage;
    taskENTER_CRITICAL(&ygap_mux);
    if (gap > ygap.max_ms) {
        ygap.max_ms = gap;
        ygap.max_stage = hs;
    }
    if (gap >= ZONE_STALE_MS) {
        ygap.n++;
        ygap.last_ms = gap;
        ygap.last_stage = hs;
    }
    taskEXIT_CRITICAL(&ygap_mux);
}
static volatile bool zones_avail_again;    /* MQTT reconnect: publish again */
static volatile bool zones_avail_again_vb; /* the same for vbits */
/* Network deploy (owner 2026-12-02 lifted "no program writes through the node"): armed from HA for
 * NET_ARM_MS, one LAN client on TCP NET_PORT gets the PLC port; fx_cli does every check. Since 2026-12-04
 * the whole session is TLS 1.2 PSK with the station key
 * fx_bridge_key(link_key, station); the PLC port is given only after the handshake (NET_AUTH_MS). */
#define NET_PORT 5020
#define NET_ARM_MS (10u * 60u * 1000u)
#define NET_IDLE_MS (120u * 1000u)
#define NET_AUTH_MS 5000u
static volatile uint32_t net_armed_at; /* 0 = off */
static volatile bool net_active, net_state_dirty = true;

static void device_json(char *out, size_t cap, bool zones)
{
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(out, cap,
             "\"dev\":{\"ids\":[\"fx3u_%s\"],\"name\":\"FX3U %s\",\"mdl\":\"FX3U + XIAO ESP32-C6 fx3u-node\","
             "\"sw\":\"%s\",\"cns\":[[\"mac\",\"%02x:%02x:%02x:%02x:%02x:%02x\"]]},"
             "\"avty_t\":\"fx3u/%s/status\"",
             cfg.station, cfg.station, FX_BUILD_ID, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], cfg.station);
    if (zones) { /* node online AND fresh Y */
        char *a = strstr(out, "\"avty_t\"");
        if (a)
            snprintf(a, cap - (size_t)(a - out),
                     "\"avty\":[{\"t\":\"fx3u/%s/status\"},{\"t\":\"fx3u/%s/zones/avail\"}],\"avty_mode\":\"all\"",
                     cfg.station, cfg.station);
    }
}

static bool disc_clear; /* rename: remove the old HA entities (empty retained config) */

static void disc(const char *component, const char *obj, const char *body)
{
    char t[128], dev[480], msg[1200];
    snprintf(t, sizeof t, "homeassistant/%s/fx3u_%s/%s/config", component, cfg.station, obj);
    /* QoS 0 (gate 2026-12-04, HEAP trace): QoS 1 keeps a copy of every discovery message in the esp-mqtt outbox until
     * its PUBACK, and PUBACKs are read only after the CONNECTED handler returns: about 55 KB at once over TLS. Retained
     * QoS 0 over TCP is delivered while the session lives; every reconnect publishes discovery again. */
    if (disc_clear) {
        esp_mqtt_client_publish(mqtt, t, "", 0, 0, 1);
        return;
    }
    device_json(dev, sizeof dev, !strcmp(component, "light"));
    /* HA >= 2025.10 uses default_entity_id instead of object_id */
    snprintf(msg, sizeof msg, "{\"uniq_id\":\"fx3u_%s_%s\",\"def_ent_id\":\"%s.fx3u_%s_%s\",%s,%s}", cfg.station,
             obj, component, cfg.station, obj, dev, body);
    esp_mqtt_client_publish(mqtt, t, msg, 0, 0, 1);
}

static void publish_discovery(void)
{
    char b[600], s[96];
    topic(s, sizeof s, "state");
    snprintf(b, sizeof b, "\"name\":\"RUN\",\"stat_t\":\"%s\",\"val_tpl\":\"{{ 'None' if value_json.run is none else ('ON' if value_json.run else 'OFF') }}\","
             "\"dev_cla\":\"running\"", s);
    disc("binary_sensor", "run", b);
    snprintf(b, sizeof b, "\"name\":\"Łącze PLC\",\"stat_t\":\"%s\",\"val_tpl\":\"{{ value_json.link }}\",\"ent_cat\":\"diagnostic\"", s);
    disc("sensor", "link", b);
    snprintf(b, sizeof b, "\"name\":\"Czas skanu\",\"stat_t\":\"%s\",\"val_tpl\":\"{{ value_json.scan_ms }}\",\"unit_of_meas\":\"ms\",\"ent_cat\":\"diagnostic\"", s);
    disc("sensor", "scan", b);
    snprintf(b, sizeof b, "\"name\":\"Przekaźnik błędu D8004\",\"stat_t\":\"%s\",\"val_tpl\":\"{{ value_json.err_relay }}\",\"ent_cat\":\"diagnostic\"", s);
    disc("sensor", "err_relay", b);
    snprintf(b, sizeof b, "\"name\":\"Obcy nadawca\",\"stat_t\":\"%s\",\"val_tpl\":\"{{ value_json.foreign }}\",\"ent_cat\":\"diagnostic\"", s);
    disc("sensor", "foreign", b);
    {
        char nt[96];
        topic(nt, sizeof nt, "links/neighbors");
        snprintf(b, sizeof b, "\"name\":\"Sąsiedzi ESP-NOW\",\"stat_t\":\"%s\",\"val_tpl\":\"{{ value_json.nb | length }}\","
                 "\"json_attr_t\":\"%s\",\"icon\":\"mdi:access-point-network\",\"ent_cat\":\"diagnostic\"", nt, nt);
        disc("sensor", "nb", b);
    }
    {
        char dc[96], ds[96];
        topic(dc, sizeof dc, "cmd/deploy");
        topic(ds, sizeof ds, "deploy/state");
        snprintf(b, sizeof b, "\"name\":\"Tryb wgrywania przez Wi-Fi (10 min)\",\"cmd_t\":\"%s\",\"stat_t\":\"%s\","
                 "\"icon\":\"mdi:upload-network\",\"ent_cat\":\"config\"", dc, ds);
        disc("switch", "deploy", b);
    }
    snprintf(b, sizeof b, "\"name\":\"Stan wydania\",\"stat_t\":\"%s\",\"val_tpl\":\"{{ value_json.release }}\",\"ent_cat\":\"diagnostic\"", s);
    disc("sensor", "release", b);
    snprintf(b, sizeof b, "\"name\":\"PLC wymaga naprawy\",\"stat_t\":\"%s\",\"val_tpl\":\"{{ 'ON' if value_json.problem else 'OFF' }}\","
             "\"dev_cla\":\"problem\"", s);
    disc("binary_sensor", "problem", b);
    char cmd[96];
    topic(cmd, sizeof cmd, "cmd/service");
    snprintf(b, sizeof b, "\"name\":\"Tryb serwisowy\",\"stat_t\":\"%s\",\"val_tpl\":\"{{ 'ON' if value_json.service else 'OFF' }}\","
             "\"cmd_t\":\"%s\",\"ent_cat\":\"config\"", s, cmd);
    disc("switch", "service", b);
    topic(s, sizeof s, "state");
    topic(cmd, sizeof cmd, "cmd/pins");
    snprintf(b, sizeof b, "\"name\":\"Zamiana ról D1/D2\",\"stat_t\":\"%s\",\"cmd_t\":\"%s\",\"pl_on\":\"swap\","
             "\"pl_off\":\"normal\",\"val_tpl\":\"{{ 'swap' if value_json.pin_swap else 'normal' }}\",\"stat_on\":\"swap\","
             "\"stat_off\":\"normal\",\"ent_cat\":\"config\"", s, cmd);
    disc("switch", "pin_swap", b);
    topic(s, sizeof s, "pins/result");
    snprintf(b, sizeof b, "\"name\":\"Wynik zamiany pinów\",\"stat_t\":\"%s\",\"ent_cat\":\"diagnostic\"", s);
    disc("sensor", "pins_result", b);
#if CONFIG_FX3U_TX_WIRED /* D6: no relay switch in the RX-only build */
    topic(s, sizeof s, "state");
    topic(cmd, sizeof cmd, "cmd/bridge");
    snprintf(b, sizeof b, "\"name\":\"Przekazywanie MINI-DIN (D2→D3)\",\"stat_t\":\"%s\",\"cmd_t\":\"%s\","
             "\"val_tpl\":\"{{ 'ON' if value_json.bridge else 'OFF' }}\",\"ent_cat\":\"config\"", s, cmd);
    disc("switch", "bridge", b);
    snprintf(b, sizeof b, "\"name\":\"Bajty przekazane z MINI-DIN\",\"stat_t\":\"%s\",\"val_tpl\":\"{{ value_json.fwd_bytes }}\","
             "\"stat_cla\":\"total_increasing\",\"ent_cat\":\"diagnostic\"", s);
    disc("sensor", "fwd_bytes", b);
    topic(s, sizeof s, "bridge/result");
    snprintf(b, sizeof b, "\"name\":\"Wynik przekazywania\",\"stat_t\":\"%s\",\"ent_cat\":\"diagnostic\"", s);
    disc("sensor", "bridge_result", b);
#endif
    topic(s, sizeof s, "log");
    snprintf(b, sizeof b, "\"name\":\"Log węzła\",\"stat_t\":\"%s\",\"val_tpl\":\"{{ value[:250] }}\","
             "\"ent_cat\":\"diagnostic\"", s);
    disc("sensor", "log", b);
    topic(s, sizeof s, "station/result");
    snprintf(b, sizeof b, "\"name\":\"Wynik zmiany nazwy\",\"stat_t\":\"%s\",\"ent_cat\":\"diagnostic\"", s);
    disc("sensor", "station_result", b);
    topic(s, sizeof s, "cmd/station");
    snprintf(b, sizeof b, "\"name\":\"Nowa nazwa stacji\",\"cmd_t\":\"%s\",\"cmd_tpl\":\"rename {{ value }}\","
             "\"min\":1,\"max\":16,\"pattern\":\"^[a-z0-9_-]{1,16}$\",\"ent_cat\":\"config\"", s);
    disc("text", "station", b);
    topic(cmd, sizeof cmd, "cmd/recover");
    snprintf(b, sizeof b, "\"name\":\"Napraw PLC (recover)\",\"cmd_t\":\"%s\",\"pl_prs\":\"recover\",\"ent_cat\":\"config\"", cmd);
    disc("button", "recover", b);
    char us[96];
    topic(us, sizeof us, "update/state");
    topic(cmd, sizeof cmd, "cmd/install");
    snprintf(b, sizeof b, "\"name\":\"Program PLC\",\"stat_t\":\"%s\",\"cmd_t\":\"%s\",\"pl_inst\":\"install\",\"dev_cla\":\"firmware\"",
             us, cmd);
    disc("update", "program", b);
    /* D21: firmware update entity */
    topic(us, sizeof us, "fw/state");
    topic(cmd, sizeof cmd, "cmd/fw");
    snprintf(b, sizeof b, "\"name\":\"Firmware węzła\",\"stat_t\":\"%s\",\"cmd_t\":\"%s\",\"pl_inst\":\"install\","
             "\"dev_cla\":\"firmware\",\"ent_cat\":\"config\"", us, cmd);
    disc("update", "firmware", b);
    /* D22 / D23 / D26: diagnostics on their own topic */
    char dg[96];
    topic(dg, sizeof dg, "diag");
    static const struct {
        const char *obj, *name, *tpl, *unit, *cls;
    } D[] = {
        {"battery", "Bateria PLC", "{{ value_json.bat_v }}", "V", "voltage"},
        {"pwr_fail", "Zaniki zasilania PLC", "{{ value_json.d8007 }}", NULL, NULL},
        {"scan_min", "Skan minimalny", "{{ value_json.scan_min }}", "ms", NULL},
        {"scan_max", "Skan maksymalny", "{{ value_json.scan_max }}", "ms", NULL},
        {"plc_type", "Typ i wersja PLC (D8001)", "{{ value_json.d8001 }}", NULL, NULL},
        {"err_hw", "Błąd sprzętu D8061", "{{ value_json.d8061 }}", NULL, NULL},
        {"err_comm", "Błąd komunikacji D8062", "{{ value_json.d8062 }}", NULL, NULL},
        {"err_par", "Błąd parametrów D8064", "{{ value_json.d8064 }}", NULL, NULL},
        {"err_syn", "Błąd składni D8065", "{{ value_json.d8065 }}", NULL, NULL},
        {"err_prog", "Błąd programu D8066", "{{ value_json.d8066 }}", NULL, NULL},
        {"err_op", "Błąd operacji D8067", "{{ value_json.d8067 }}", NULL, NULL},
        {"err_step", "Krok błędu D8068", "{{ value_json.d8068 }}", NULL, NULL},
        {"plc_time", "Zegar PLC", "{{ value_json.plc_time }}", NULL, NULL},
        {"drift", "Odchyłka zegara PLC", "{{ value_json.drift_s }}", "s", NULL},
        {"clock", "Ustawianie zegara", "{{ value_json.clock }}", NULL, NULL},
        {"baud", "Prędkość portu PLC", "{{ value_json.baud }}", "bit/s", NULL},
        {"baud_res", "Wynik negocjacji 115200", "{{ value_json.baud_result }}", NULL, NULL},
        {"y_gap_max", "Najdłuższa przerwa odczytu Y", "{{ value_json.y_gap_max_ms }}", "ms", NULL},
        {"y_gap_stage", "Etap pętli przy najdłuższej przerwie", "{{ value_json.y_gap_stage }}", NULL, NULL},
        {"y_gap_last", "Ostatnia przerwa odczytu Y > 5 s", "{{ value_json.y_gap_last_ms }}", "ms", NULL},
        {"y_gap_last_stage", "Etap pętli przy ostatniej przerwie", "{{ value_json.y_gap_last_stage }}", NULL, NULL},
        {"y_gaps", "Przerwy odczytu Y > 5 s", "{{ value_json.y_gaps }}", NULL, NULL},
        {"tbl_pst", "Tabela w PLC (D621: 3 = działa, 1 = awaryjnie 1:1)", "{{ value_json.tbl_pst }}", NULL, NULL},
    };
    for (size_t i = 0; i < sizeof D / sizeof D[0]; i++) {
        int k = snprintf(b, sizeof b, "\"name\":\"%s\",\"stat_t\":\"%s\",\"val_tpl\":\"%s\",\"ent_cat\":\"diagnostic\"",
                         D[i].name, dg, D[i].tpl);
        if (D[i].unit)
            k += snprintf(b + k, sizeof b - (size_t)k, ",\"unit_of_meas\":\"%s\"", D[i].unit);
        if (D[i].cls)
            snprintf(b + k, sizeof b - (size_t)k, ",\"dev_cla\":\"%s\"", D[i].cls);
        disc("sensor", D[i].obj, b);
    }
    topic(cmd, sizeof cmd, "cmd/baud");
    snprintf(b, sizeof b, "\"name\":\"Prędkość portu (żądana)\",\"stat_t\":\"%s\",\"val_tpl\":\"{{ value_json.baud_pref }}\","
             "\"cmd_t\":\"%s\",\"options\":[\"9600\",\"115200\"],\"ent_cat\":\"config\"", dg, cmd);
    disc("select", "baud_pref", b);
    topic(cmd, sizeof cmd, "cmd/clock");
    snprintf(b, sizeof b, "\"name\":\"Ustaw zegar PLC z NTP\",\"cmd_t\":\"%s\",\"pl_prs\":\"set\",\"ent_cat\":\"config\"", cmd);
    disc("button", "clock_set", b);
    topic(s, sizeof s, "state"); /* s was reused above (cmd/station): X/Y read the state JSON */
    for (int kind = 0; kind < 2; kind++) {
        int count = kind ? cfg.y_count : cfg.x_count;
        for (int i = 0; i < count; i++) {
            char obj[16], name[16];
            snprintf(name, sizeof name, "%c%o", kind ? 'Y' : 'X', i); /* octal numbering */
            snprintf(obj, sizeof obj, "%c%o", kind ? 'y' : 'x', i);
#if CONFIG_FX3U_MAILBOX
            if (kind && i < (int)FL_ZONES) { /* v3.1: zone i is the light z<i> (control + state); no read-only Y */
                char t[128];
                snprintf(t, sizeof t, "homeassistant/binary_sensor/fx3u_%s/%s/config", cfg.station, obj);
                esp_mqtt_client_publish(mqtt, t, "", 0, 0, 1); /* empty retained = HA removes the entity (QoS 0, see disc) */
                continue;
            }
#endif
            snprintf(b, sizeof b, "\"name\":\"%s\",\"stat_t\":\"%s\",\"val_tpl\":\"{{ 'ON' if (value_json.%c // %lu) %% 2 == 1 else 'OFF' }}\"",
                     name, s, kind ? 'y' : 'x', (unsigned long)(1ul << i));
            disc("binary_sensor", obj, b);
        }
    }
#if CONFIG_FX3U_MAILBOX
    for (int z = 0; z < cfg.y_count && z < (int)FL_ZONES; z++) { /* v3.1: zone control from HA */
        char obj[8], c[96], sub[24];
        snprintf(obj, sizeof obj, "z%02d", z);
        snprintf(sub, sizeof sub, "cmd/zone/%02d", z);
        topic(c, sizeof c, sub);
        snprintf(b, sizeof b, "\"name\":\"Strefa %02d (Y%o)\",\"stat_t\":\"%s\",\"stat_val_tpl\":\"{{ 'ON' if (value_json.y // %lu) %% 2 == 1 else 'OFF' }}\","
                 "\"cmd_t\":\"%s\",\"pl_on\":\"ON\",\"pl_off\":\"OFF\",\"icon\":\"mdi:lightbulb\"",
                 z, z, s, (unsigned long)(1ul << z), c);
        disc("light", obj, b);
    }
#endif
}

static uint32_t baud_wanted(void) { return ps.baud ? ps.baud : cfg.baud; }
static fx_session_t sess; /* tentative definition; owned by the plc task (diag reads it) */

/* append without moving past the buffer after a cut (snprintf returns the full length) */
#define DIAG_ADD(...)                                                                                   \
    do {                                                                                                \
        if (k >= 0 && (size_t)k < sizeof b) {                                                           \
            int r_ = snprintf(b + k, sizeof b - (size_t)k, __VA_ARGS__);                                \
            k = r_ < 0 ? (int)sizeof b : k + r_;                                                        \
        }                                                                                               \
    } while (0)

static void publish_diag(void)
{
    if (!mqtt_up)
        return;
    char b[900], t[48] = "null";
    xSemaphoreTake(lock, portMAX_DELAY);
    if (st.rtc_known) /* D8018 may hold 2 or 4 digits */
        snprintf(t, sizeof t, "\"%04u-%02u-%02u %02u:%02u:%02u\"", st.rtc[5] < 100 ? 2000 + st.rtc[5] : st.rtc[5],
                 st.rtc[4], st.rtc[3], st.rtc[2], st.rtc[1], st.rtc[0]);
    const uint16_t *a = st.d80, *e = st.d806;
    int k = 0;
    DIAG_ADD( "{\"diag\":%s,\"baud\":%" PRIu32 ",\"baud_pref\":\"%" PRIu32
                     "\",\"baud_result\":\"%s\",\"plc_time\":%s,\"clock\":\"%s\",\"ntp\":%s",
                     st.diag_known ? "true" : "false", st.baud_now, baud_wanted(), st.baud_result, t,
                     st.clock_result, time_synced ? "true" : "false");
    if (sess.baud_guard_known) /* D27: 0x0EE8 of this CPU, and the pair learned from GX */
        DIAG_ADD( ",\"baud_guard\":\"%02X%02X%02X%02X\"", sess.baud_guard_seen[0],
                      sess.baud_guard_seen[1], sess.baud_guard_seen[2], sess.baud_guard_seen[3]);
    DIAG_ADD( ",\"baud_learned\":%s", sess.baud_learned_set ? "true" : "false");
    taskENTER_CRITICAL(&ygap_mux);
    __typeof__(ygap) g = ygap;
    taskEXIT_CRITICAL(&ygap_mux);
    DIAG_ADD(
                  ",\"y_gap_max_ms\":%" PRIu32 ",\"y_gap_stage\":%d,\"y_gap_last_ms\":%" PRIu32
                  ",\"y_gap_last_stage\":%d,\"y_gaps\":%" PRIu32 ",\"tbl_pst\":%d",
                  g.max_ms, g.max_stage, g.last_ms, g.last_stage, g.n, links_tbl_pstat());
    if (st.drift_known)
        DIAG_ADD( ",\"drift_s\":%" PRId32, st.drift_s);
    else
        DIAG_ADD( ",\"drift_s\":null");
    if (st.diag_known)
        DIAG_ADD(
                 ",\"d8000\":%u,\"d8001\":%u,\"d8002\":%u,\"d8003\":%u,\"bat_v\":%u.%u,\"d8006\":%u,"
                 "\"d8007\":%u,\"scan_min\":%u.%u,\"scan_max\":%u.%u,\"d8060\":%u,\"d8061\":%u,\"d8062\":%u,"
                 "\"d8063\":%u,\"d8064\":%u,\"d8065\":%u,\"d8066\":%u,\"d8067\":%u,\"d8068\":%u,\"d8069\":%u}",
                 a[0], a[1], a[2], a[3], a[5] / 10, a[5] % 10, a[6], a[7], a[11] / 10, a[11] % 10, a[12] / 10,
                 a[12] % 10, e[0], e[1], e[2], e[3], e[4], e[5], e[6], e[7], e[8], e[9]);
    else
        DIAG_ADD( "}");
    char inst[24], latest[40], sum[160], pct[16] = "null";
    snprintf(inst, sizeof inst, "%s", FX_BUILD_ID);
    strcpy(latest, inst);
    if (st.fw_valid) {
        snprintf(latest, sizeof latest, "%s", st.fw.version);
        snprintf(sum, sizeof sum, "seq %" PRIu32 ", %" PRIu32 " B. Restart węzła; PLC pracuje dalej.", st.fw.seq,
                 st.fw.image_size);
    } else {
        snprintf(sum, sizeof sum, "wydanie firmware: %s", st.fw_status);
    }
    if (st.fw_percent >= 0)
        snprintf(pct, sizeof pct, "%d", st.fw_percent);
    char u[400];
    snprintf(u, sizeof u,
             "{\"installed_version\":\"%s\",\"latest_version\":\"%s\",\"title\":\"fx3u-node\","
             "\"release_summary\":\"%s\",\"in_progress\":%s,\"update_percentage\":%s}",
             inst, latest, sum, st.fw_in_progress ? "true" : "false", pct);
    xSemaphoreGive(lock);
    if ((size_t)k < sizeof b)
        pub("diag", b, true);
    else
        ESP_LOGW(TAG, "diag JSON cut (%d B)", k);
    pub("fw/state", u, true);
}

static uint32_t y_published = UINT32_MAX; /* Y in the last state message (under lock) */

static uint32_t x_published; /* owner 2026-12-02: X in HA lagged (state sent only on a Y change) */
static void publish_state(void)
{
    if (!mqtt_up)
        return;
    const plc_port_stats_t *p = plc_port_stats();
    char b[700];
    xSemaphoreTake(lock, portMAX_DELAY);
    y_published = st.y;
    x_published = st.x;
    snprintf(b, sizeof b,
             "{\"link\":\"%s\",\"run\":%s,\"x\":%" PRIu32 ",\"y\":%" PRIu32 ",\"scan_ms\":%u.%u,\"err_relay\":%u,"
             "\"foreign\":%" PRIu32 ",\"release\":\"%s\",\"problem\":%s,\"service\":%s,\"resp_bytes\":%" PRIu32
             ",\"tap_bytes\":%" PRIu32 ",\"safe_mode\":%s,\"write_build\":%s,\"tx_wired\":%s,\"pin_swap\":%s,\"bridge\":%s,\"fwd_bytes\":%" PRIu32
             ",\"fwd_bursts\":%" PRIu32 ",\"fwd_follows\":%" PRIu32 ",\"fwd_toggles\":%" PRIu32 ",\"fwd_dropped\":%" PRIu32 ",\"baud_now\":%" PRIu32 "}",
             st.link, st.run_known ? (st.run ? "true" : "false") : "null", st.x, st.y, st.scan_x10 / 10,
             st.scan_x10 % 10, st.err_relay, p->foreign_events, st.release_status, ps.marker ? "true" : "false",
             ps.service ? "true" : "false", p->resp_bytes, p->rxtap_bytes,
             safe_mode ? "true" : "false", CONFIG_FX3U_WRITE_ENABLE ? "true" : "false", CONFIG_FX3U_TX_WIRED ? "true" : "false",
             p->pin_swap ? "true" : "false", p->bridge ? "true" : "false", p->fwd_bytes, p->fwd_bursts,
             p->fwd_follows, p->fwd_toggles, p->fwd_dropped, p->baud);
    /* D7: latest == installed unless a valid release can actually be installed */
    char inst[16] = "unknown", latest[16];
    if (st.image_known)
        hex12(st.image_sha, inst);
    strcpy(latest, inst);
    char summary[320];
    if (st.release_valid && st.image_known && !memcmp(st.release_base, st.image_sha, 32) &&
        memcmp(st.release_sha, st.image_sha, 32)) {
        hex12(st.release_sha, latest);
        snprintf(summary, sizeof summary, "%s (seq %" PRIu32 "). Instalacja zatrzymuje PLC (STOP) i gasi wyjścia na czas zapisu.%s%s%.90s",
                 st.release_version, st.release_seq,
                 CONFIG_FX3U_WRITE_ENABLE ? "" : " Ten build NIE ma zapisu do PLC.",
                 st.last_result[0] ? " Ostatnio: " : "", st.last_result); /* 2026-12-03: refusals were hidden */
    } else {
        snprintf(summary, sizeof summary, "wydanie: %s; %s", st.release_status, st.last_result);
    }
    char u[600];
    char pct[16];
    if (st.percent >= 0)
        snprintf(pct, sizeof pct, "%d", st.percent);
    else
        strcpy(pct, "null");
    snprintf(u, sizeof u,
             "{\"installed_version\":\"%s\",\"latest_version\":\"%s\",\"title\":\"Program FX3U %s\","
             "\"release_summary\":\"%s\",\"in_progress\":%s,\"update_percentage\":%s}",
             inst, latest, cfg.station, summary, st.in_progress ? "true" : "false", pct);
    xSemaphoreGive(lock);
    pub("state", b, true);
    pub("update/state", u, true);
}

static void set_release_invalid(const char *why)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    st.release_valid = false;
    st.release_status = why;
    xSemaphoreGive(lock);
}

static void evaluate_release(void)
{
    const uint8_t *pubkey = release_pub_start;
    if (release_pub_end - release_pub_start != 65) {
        set_release_invalid("invalid:pubkey");
        return;
    }
    fxm_release_t rel;
    xSemaphoreTake(rel_lock, portMAX_DELAY);
    if (!release_len || install_busy) {
        xSemaphoreGive(rel_lock);
        return;
    }
    fxm_err_t e = fxm_parse(release_buf, release_len, pubkey, cfg.station, ps.last_seq, &rel);
    bool already = false;
    if (e == FXM_ERR_SEQ) { /* the installed release itself is not an error */
        fxm_release_t r2;
        already = fxm_parse(release_buf, release_len, pubkey, cfg.station, 0, &r2) == FXM_OK && r2.seq == ps.last_seq;
    }
    xSemaphoreGive(rel_lock);
    xSemaphoreTake(lock, portMAX_DELAY);
    st.release_valid = e == FXM_OK && rel.layout == cfg.layout;
    if (already)
        st.release_status = "installed";
    else if (e == FXM_OK && rel.layout != cfg.layout)
        st.release_status = "invalid:layout_differs_from_station";
    else if (e == FXM_OK)
        st.release_status = "valid";
    else {
        static char why[40];
        snprintf(why, sizeof why, "invalid:%s", fxm_err_name(e));
        st.release_status = why;
    }
    if (st.release_valid) {
        memcpy(st.release_sha, rel.image_sha256, 32);
        memcpy(st.release_base, rel.base_sha256, 32);
        strcpy(st.release_version, rel.version);
        st.release_seq = rel.seq;
        if (st.image_known && memcmp(rel.base_sha256, st.image_sha, 32) && memcmp(rel.image_sha256, st.image_sha, 32))
            st.release_status = "base_mismatch";
    }
    xSemaphoreGive(lock);
    ESP_LOGI(TAG, "release: %s", st.release_status);
}

/* D21: firmware release (small: header, signature, URL). */
static void evaluate_firmware(void)
{
    /* OTA never raises the rights of the node beyond this build (TX, BAUD, CLOCK). Owner 2026-12-02
     * lifted D20: a TX node may take a signed WRITE image over OTA (program deploy by the node). */
    uint8_t allowed = (CONFIG_FX3U_TX_WIRED ? FXF_FLAG_TX | FXF_FLAG_WRITE : 0) |
                      (CONFIG_FX3U_BAUD_SWITCH ? FXF_FLAG_BAUD : 0) | (CONFIG_FX3U_CLOCK_SET ? FXF_FLAG_CLOCK : 0);
    fxm_firmware_t m;
    fxm_err_t e = release_pub_end - release_pub_start == 65
                      ? fxm_parse_firmware(fw_buf, fw_len, release_pub_start, cfg.station, ps.fw_seq, allowed, &m)
                      : FXM_ERR_SIGNATURE;
    xSemaphoreTake(lock, portMAX_DELAY);
    st.fw_valid = e == FXM_OK;
    if (st.fw_valid) {
        st.fw = m;
        st.fw_status = "valid";
    } else {
        static char why[40];
        snprintf(why, sizeof why, "invalid:%s", fxm_err_name(e));
        st.fw_status = e == FXM_ERR_SEQ ? "installed_or_older" : why;
    }
    xSemaphoreGive(lock);
    ESP_LOGI(TAG, "firmware release: %s", st.fw_status);
}

static void on_data(esp_mqtt_event_handle_t ev)
{
    char rel_t[96], inst_t[96], rec_t[96], svc_t[96], fwr_t[96], fwc_t[96], baud_t[96], clk_t[96];
    char lnk_t[96], emu_t[96], stn_t[96], pin_t[96], brg_t[96];
    topic(pin_t, sizeof pin_t, "cmd/pins");
    topic(brg_t, sizeof brg_t, "cmd/bridge");
    topic(stn_t, sizeof stn_t, "cmd/station");
    topic(lnk_t, sizeof lnk_t, "links/table");
    topic(emu_t, sizeof emu_t, "emu/click");
#if CONFIG_FX3U_MAILBOX
    char zone_p[96], vbit_p[96], depl_t[96], lay_t[96];
    topic(lay_t, sizeof lay_t, "cmd/layout");
    char safe_t[96];
    topic(safe_t, sizeof safe_t, "cmd/safe");
    topic(depl_t, sizeof depl_t, "cmd/deploy");
    topic(zone_p, sizeof zone_p, "cmd/zone/");
    topic(vbit_p, sizeof vbit_p, "cmd/vbit/");
#endif
    topic(fwr_t, sizeof fwr_t, "firmware/release");
    topic(fwc_t, sizeof fwc_t, "cmd/fw");
    topic(baud_t, sizeof baud_t, "cmd/baud");
    topic(clk_t, sizeof clk_t, "cmd/clock");
    topic(rel_t, sizeof rel_t, "program/release");
    topic(inst_t, sizeof inst_t, "cmd/install");
    topic(rec_t, sizeof rec_t, "cmd/recover");
    topic(svc_t, sizeof svc_t, "cmd/service");
    static bool in_release;
    if (ev->topic_len) { /* first part carries the topic */
        in_release = (size_t)ev->topic_len == strlen(rel_t) && !memcmp(ev->topic, rel_t, ev->topic_len);
#define IS(t) ((size_t)ev->topic_len == strlen(t) && !memcmp(ev->topic, t, ev->topic_len))
        if (!in_release && IS(fwr_t)) { /* small message: one part */
            if (ev->total_data_len == ev->data_len && ev->data_len <= (int)sizeof fw_buf) {
                memcpy(fw_buf, ev->data, ev->data_len);
                fw_len = ev->data_len;
                evaluate_firmware();
            } else {
                xSemaphoreTake(lock, portMAX_DELAY);
                st.fw_valid = false;
                st.fw_status = "invalid:size";
                xSemaphoreGive(lock);
            }
            publish_diag();
            return;
        }
        if (!in_release && IS(lnk_t)) { /* signed links table (retained); one part */
            HEAP_PHASE("links_rx");
            if (ev->total_data_len != ev->data_len) {
                pub("links/result", "size", false); /* D5 */
            } else {
                const char *r = links_table_message((const uint8_t *)ev->data, (size_t)ev->data_len);
                if (strcmp(r, "old_ver") && strcmp(r, "off"))
                    pub("links/result", r, false);
            }
            return;
        }
#if CONFIG_FX3U_MAILBOX
        if (ev->topic_len == (int)strlen(safe_t) && !strncmp(ev->topic, safe_t, strlen(safe_t)) && !ev->retain &&
            ev->data_len == 3 && !memcmp(ev->data, "OFF", 3) && safe_mode) {
            fast_boots = 0; /* next boot is normal */
            rename_pending = true; /* the heartbeat restarts the node */
            pub("log", "SAFE MODE off: restart", false);
            return;
        }
        if (ev->topic_len == (int)strlen(lay_t) && !strncmp(ev->topic, lay_t, strlen(lay_t)) && !ev->retain &&
            ev->data_len == 1 && (ev->data[0] == '1' || ev->data[0] == '2')) {
            uint8_t lo = (uint8_t)(ev->data[0] - '0');
            /* 2026-12-03 + the session minimum must hold the bigger img_a, a recover (img_b +
             * img_c) and the healthy margin; going down to legacy is always allowed */
            size_t need = (FX_REGION_16K - FX_REGION_LEGACY) + 2 * FX_REGION_16K + HEAP_MIN_OK; /* HEAP_MIN_OK is the margin */
            const char *why = NULL;
            if (safe_mode)
                why = "tryb awaryjny";
            else if (ps.marker)
                why = "znacznik D17 (najpierw recover)";
            else if (lo == FXM_LAYOUT_16K && lo != cfg.layout &&
                     (esp_get_minimum_free_heap_size() < need ||
                      heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) < FX_REGION_16K))
                why = "za mało pamięci";
            if (why) {
                char m[128];
                snprintf(m, sizeof m, "cmd/layout %u odrzucone: %s (heap_min %u B, potrzeba %u B)", lo, why,
                         (unsigned)esp_get_minimum_free_heap_size(), (unsigned)need);
                pub("log", m, false);
                return;
            }
            if (lo != cfg.layout && !image_pending() && state_set_u8("layout", lo) == ESP_OK) { /* no restart in PENDING_VERIFY */
                ESP_LOGW(TAG, "layout %u -> %u stored, restart", cfg.layout, lo);
                rename_pending = true; /* the 10 s loop restarts the node */
            }
            return;
        }
        if (ev->topic_len == (int)strlen(depl_t) && !strncmp(ev->topic, depl_t, strlen(depl_t)) && !ev->retain) {
            bool on = ev->data_len == 2 && !memcmp(ev->data, "ON", 2);
            uint32_t t = (uint32_t)(esp_timer_get_time() / 1000);
            net_armed_at = on ? (t ? t : 1) : 0;
            net_state_dirty = true;
            ESP_LOGW(TAG, "network deploy %s", on ? "armed (10 min)" : "off");
            return;
        }
        if (!in_release && ev->topic_len > (int)strlen(vbit_p) && !strncmp(ev->topic, vbit_p, strlen(vbit_p))) {
            /* cmd/vbit/<1..4>/<NN> "TOGGLE": own virtual lamp through D88..D95; never retained */
            const char *r = ev->topic + strlen(vbit_p);
            int rl = ev->topic_len - (int)strlen(vbit_p);
            bool tg = ev->data_len == 6 && !memcmp(ev->data, "TOGGLE", 6);
            if (rl == 4 && r[1] == '/' && r[0] >= '1' && r[0] <= '4' && r[2] >= '0' && r[2] <= '9' && r[3] >= '0' &&
                r[3] <= '9' && !ev->retain && tg) {
                unsigned in = (unsigned)(r[2] - '0') * 10u + (unsigned)(r[3] - '0');
                if (in < FL_ZONES)
                    links_vbit((uint8_t)(r[0] - '0'), (uint8_t)in);
            }
            return;
        }
        if (!in_release && ev->topic_len > (int)strlen(zone_p) && !strncmp(ev->topic, zone_p, strlen(zone_p))) {
            /* v3.1: cmd/zone/NN "ON"|"OFF" -> request word; never retained (no replay at connect) */
            char z2[4] = {0};
            int zl = ev->topic_len - (int)strlen(zone_p);
            bool on = ev->data_len == 2 && !memcmp(ev->data, "ON", 2);
            bool off = ev->data_len == 3 && !memcmp(ev->data, "OFF", 3);
            if (zl == 2 && !ev->retain && (on || off)) {
                memcpy(z2, ev->topic + strlen(zone_p), 2);
                if (z2[0] >= '0' && z2[0] <= '9' && z2[1] >= '0' && z2[1] <= '9') {
                    unsigned z = (unsigned)(z2[0] - '0') * 10u + (unsigned)(z2[1] - '0');
                    if (z < FL_ZONES && (int)z < cfg.y_count)
                        links_zone((uint8_t)z, on); /* Y change is published by the plc task */
                }
            }
            return;
        }
#endif
#ifdef CONFIG_FX3U_PROTO
        if (!in_release && IS(emu_t)) { /* prototype: "input,click" from MQTT (not BOOT) */
            unsigned in, ck;
            char m[16] = {0};
            if (!ev->retain && ev->data_len < (int)sizeof m) {
                memcpy(m, ev->data, ev->data_len);
                if (sscanf(m, "%u,%u", &in, &ck) == 2 && in <= 23 && ck >= 1 && ck <= 4) /* D6 */
                    links_click((uint8_t)in, (uint8_t)ck);
            }
            return;
        }
#endif
        if (!in_release && IS(brg_t)) { /* D27: "ON" / "OFF": relay D2 -> D3 (MINI-DIN after the cut) */
            bool on = ev->data_len == 2 && !memcmp(ev->data, "ON", 2);
            bool off = ev->data_len == 3 && !memcmp(ev->data, "OFF", 3);
            const char *res;
            if (ev->retain || (!on && !off))
                res = "odrzucone: 'ON' albo 'OFF', bez retain";
            else if (!CONFIG_FX3U_TX_WIRED)
                res = "odrzucone: build bez TX (D3)";
            else if (on == plc_port_stats()->bridge)
                res = "bez zmian";
            else if (!plc_port_set_bridge(on))
                res = "błąd: zadanie przekazywania nie działa";
            else if (state_set_u8("bridge", on) != ESP_OK) {
                plc_port_set_bridge(!on); /* D3: NVS and the running state stay equal */
                res = "błąd: zapis NVS";
            } else
                res = on ? "przekazywanie D2 -> D3 włączone" : "przekazywanie D2 -> D3 wyłączone";
            pub("bridge/result", res, false);
            publish_state();
            return;
        }
        if (!in_release && IS(pin_t)) { /* "swap" / "normal": D1<->D2 roles, applied at restart */
            bool sw = ev->data_len == 4 && !memcmp(ev->data, "swap", 4);
            bool nm = ev->data_len == 6 && !memcmp(ev->data, "normal", 6);
            if (ev->retain || (!sw && !nm) || ota_running() || rename_pending || image_pending()) {
                pub("pins/result", "odrzucone: 'swap' albo 'normal', bez retain, nie w czasie OTA i przed potwierdzeniem obrazu", false);
                return;
            }
            if (sw == plc_port_stats()->pin_swap) {
                pub("pins/result", "bez zmian", false);
                return;
            }
            if (state_set_u8("pin_swap", sw) != ESP_OK) {
                pub("pins/result", "błąd: zapis NVS", false);
                return;
            }
            pub("pins/result", sw ? "zamiana D1/D2 zapisana, restart" : "układ normalny zapisany, restart", false);
            rename_pending = true; /* the heartbeat restarts the node; pins are set before the UARTs start */
            return;
        }
        if (!in_release && IS(stn_t)) { /* "rename <name>": new station name, then restart */
            char m[32] = "", nn[FXM_STATION_LEN + 1] = "";
            const char *res = NULL;
            if (ev->retain || ev->data_len >= (int)sizeof m)
                res = "odrzucone: retained albo za długie";
            else {
                memcpy(m, ev->data, ev->data_len);
                if (strncmp(m, "rename ", 7) || strlen(m + 7) > FXM_STATION_LEN || !station_name_ok(m + 7))
                    res = "odrzucone: format 'rename <[a-z0-9_-]{1,16}>'";
                else if (!strcmp(m + 7, cfg.station))
                    res = "odrzucone: ta sama nazwa";
                else if (ota_running() || rename_pending || image_pending())
                    res = "odrzucone: trwa OTA, zmiana nazwy albo obraz niepotwierdzony";
                else
                    strcpy(nn, m + 7);
            }
            if (res) {
                pub("station/result", res, false);
                return;
            }
            nvs_handle_t h;
            bool opened = nvs_open("fxstate", NVS_READWRITE, &h) == ESP_OK;
            bool ok = opened && nvs_set_str(h, "station", nn) == ESP_OK && nvs_commit(h) == ESP_OK;
            if (opened)
                nvs_close(h);
            if (!ok) {
                pub("station/result", "błąd: zapis NVS", false);
                return;
            }
            ESP_LOGW(TAG, "station rename %s -> %s: clearing old retained topics, restart", cfg.station, nn);
            char r[64];
            snprintf(r, sizeof r, "zmiana nazwy na %s, restart", nn);
            pub("station/result", r, false);
            disc_clear = true; /* old HA entities: empty retained configs */
            publish_discovery();
            static const char *const old[] = {"state", "diag", "fw/state", "status", "links/table"};
            for (size_t i = 0; i < sizeof old / sizeof old[0]; i++)
                pub(old[i], "", true);
            rename_pending = true; /* heartbeat restarts the node after the queue is sent */
            return;
        }
        if (!in_release && (IS(fwc_t) || IS(clk_t))) {
            if (ev->retain) /* rule for every command that acts */
                return;
            if (IS(fwc_t) && ev->data_len == 7 && !memcmp(ev->data, "install", 7))
                want_fw = true;
            if (IS(clk_t) && ev->data_len == 3 && !memcmp(ev->data, "set", 3))
                want_clock = true;
            return;
        }
        if (!in_release && IS(baud_t)) {
            uint32_t b = ev->data_len == 6 && !memcmp(ev->data, "115200", 6) ? FX_BAUD_HIGH
                         : ev->data_len == 4 && !memcmp(ev->data, "9600", 4) ? FX_BAUD_LOW : 0;
            if (b && b != baud_wanted()) {
                ps.baud = b;
                state_set_u32("baud", b);
                want_reconnect = true;
            }
            publish_diag();
            return;
        }
#undef IS
        if (!in_release) {
            bool is = (size_t)ev->topic_len == strlen(inst_t) && !memcmp(ev->topic, inst_t, ev->topic_len);
            bool rc = (size_t)ev->topic_len == strlen(rec_t) && !memcmp(ev->topic, rec_t, ev->topic_len);
            bool sv = (size_t)ev->topic_len == strlen(svc_t) && !memcmp(ev->topic, svc_t, ev->topic_len);
            /* a retained command would run again after each reconnect (D8: no automatic install) */
            if ((is || rc) && ev->retain) {
                ESP_LOGW(TAG, "retained command ignored");
                return;
            }
            if (is && ev->data_len == 7 && !memcmp(ev->data, "install", 7))
                want_install = true, want_cmd_ms = (uint32_t)(esp_timer_get_time() / 1000);
            if (rc && ev->data_len == 7 && !memcmp(ev->data, "recover", 7))
                want_recover = true, want_cmd_ms = (uint32_t)(esp_timer_get_time() / 1000);
            if (sv && (ev->data_len == 2 || ev->data_len == 3)) {
                bool on = ev->data_len == 2 && !memcmp(ev->data, "ON", 2);
                if (on != ps.service) {
                    ps.service = on;
                    state_set_u8("service", on);
                    if (!on)
                        want_full_read = true;
                }
                publish_state();
            }
            return;
        }
    }
    if (!in_release)
        return;
    /* parts of a large message; limit and reject oversize */
    if (ev->total_data_len > (int)FXM_MAX_PAYLOAD || ev->current_data_offset + ev->data_len > ev->total_data_len) {
        set_release_invalid("invalid:too_large");
        free(rx_buf);
        rx_buf = NULL;
        in_release = false;
        publish_state();
        return;
    }
    if (!rx_buf && ev->current_data_offset == 0 && !install_busy) {
        HEAP_PHASE("release_rx");
        rx_buf = malloc(FXM_MAX_PAYLOAD); /* only while a release arrives */
    }
    if (!rx_buf || !release_buf) {
        if (install_busy) /* the release under install stays as it is */
            ESP_LOGW(TAG, "release ignored: install in progress (send it again later)");
        else
            set_release_invalid("invalid:nomem");
        in_release = false;
        return;
    }
    memcpy(rx_buf + ev->current_data_offset, ev->data, ev->data_len);
    if (ev->current_data_offset + ev->data_len == ev->total_data_len) {
        in_release = false;
        bool taken = false;
        xSemaphoreTake(rel_lock, portMAX_DELAY);
        if (!install_busy) { /* the release under install never changes */
            memcpy(release_buf, rx_buf, ev->total_data_len);
            release_len = ev->total_data_len;
            taken = true;
        }
        xSemaphoreGive(rel_lock);
        free(rx_buf);
        rx_buf = NULL;
        HEAP_PHASE("release_eval");
        if (taken)
            evaluate_release();
        else
            ESP_LOGW(TAG, "release ignored: install in progress (send it again later)");
        publish_state();
        HEAP_PHASE("connected");
    }
}

/* D21 (yardwatch fleetwatch fw_update.c pattern), a new image is confirmed only after the
 * self-test (pins OK), OTA_CONFIRM_MS of stable work with at least OTA_CONFIRM_LOOPS rounds of the
 * PLC task, and MQTT connected (if MQTT is configured). A restart before that = bootloader
 * rollback. A failed self-test rolls back at once. */
#define OTA_CONFIRM_MS 120000
#define OTA_ROLLBACK_MS 600000
#define OTA_FOREIGN_QUIET_MS 30000 /* D27: no OTA start within 30 s of MINI-DIN traffic */
#define OTA_CONFIRM_LOOPS 3 /* one loop without a PLC takes ~8 s */
static volatile bool mqtt_seen;
static volatile uint32_t plc_loops;
/* STALL restarts in a row (RTC memory, kept over esp_restart); after STALL_MAX the relay
 * stays off until the next power-on or cmd/bridge (RAM only, NVS unchanged) */
#define STALL_MAX 3u
#define STALL_MAGIC 0x57A11u
RTC_NOINIT_ATTR static uint32_t stall_magic, stall_count;
static volatile uint8_t plc_stage; /* stall diagnosis: last step of plc_task */
static TaskHandle_t plc_handle;
static bool image_pending(void)
{
    esp_ota_img_states_t ost;
    return esp_ota_get_state_partition(esp_ota_get_running_partition(), &ost) == ESP_OK &&
           ost == ESP_OTA_IMG_PENDING_VERIFY;
}

static void confirm_image(const char *why)
{
    if (!image_pending())
        return;
    if (!g_pins_ok) {
        ESP_LOGE(TAG, "OTA image self-test failed (pins): rollback");
        esp_ota_mark_app_invalid_rollback_and_reboot();
        esp_restart();
    }
    if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK)
        ESP_LOGW(TAG, "OTA image confirmed (%s)", why);
    /* (previous image without TLS): not erased (a race with the next OTA and flash stalls).
     * After the password rotation it only knows revoked passwords, and 1883 from the LAN accepts only WLED (phase B). */
}

static void mqtt_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    esp_mqtt_event_handle_t ev = data;
    if (id == MQTT_EVENT_CONNECTED) {
        HEAP_PHASE("mqtt_conn");
        mqtt_up = true;
        pub("status", "online", true);
        zones_avail_again = true;
        zones_avail_again_vb = true;
        char t[96];
        topic(t, sizeof t, "cmd/#");
        esp_mqtt_client_subscribe(mqtt, t, 1);
        topic(t, sizeof t, "program/release");
        esp_mqtt_client_subscribe(mqtt, t, 1);
        topic(t, sizeof t, "firmware/release");
        esp_mqtt_client_subscribe(mqtt, t, 1);
        topic(t, sizeof t, "links/table");
        esp_mqtt_client_subscribe(mqtt, t, 1);
#ifdef CONFIG_FX3U_PROTO
        topic(t, sizeof t, "emu/click");
        esp_mqtt_client_subscribe(mqtt, t, 0);
#endif
        mqtt_connects++;
        if (safe_mode) {
            char m[96];
            snprintf(m, sizeof m, "SAFE MODE: boot loop x%lu, layout override removed; cmd/safe OFF to leave",
                     (unsigned long)fast_boots);
            pub("log", m, false);
        } else {
            HEAP_PHASE("discovery");
            publish_discovery();
        }
        HEAP_PHASE("state");
        publish_state();
        publish_diag();
        HEAP_PHASE("connected");
        mqtt_seen = true;
        ESP_LOGI(TAG, "mqtt connected");
    } else if (id == MQTT_EVENT_DISCONNECTED) {
        mqtt_up = false;
        free(rx_buf); /* a release cut by the disconnect; the next part gets no buffer */
        rx_buf = NULL;
        ESP_LOGW(TAG, "mqtt disconnected");
    } else if (id == MQTT_EVENT_DATA) {
        on_data(ev);
    }
}

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)data;
    static int fails, net; /* D25: 3 failures -> next configured network (up to 3, in order) */
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const char *ss[3] = {cfg.ssid, cfg.ssid2, cfg.ssid3}, *pp[3] = {cfg.pass, cfg.pass2, cfg.pass3};
        if (++fails >= 3) {
            fails = 0;
            int n = net;
            for (int i = 1; i <= 3; i++)
                if (ss[(net + i) % 3][0]) {
                    n = (net + i) % 3;
                    break;
                }
            if (n != net) {
                net = n;
                wifi_config_t w = {0};
                strncpy((char *)w.sta.ssid, ss[net], sizeof w.sta.ssid);
                strncpy((char *)w.sta.password, pp[net], sizeof w.sta.password);
                esp_wifi_set_config(WIFI_IF_STA, &w);
                ESP_LOGW(TAG, "wifi: trying network %d", net + 1);
            }
        }
        esp_wifi_connect();
    }
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START)
        esp_wifi_connect();
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        fails = 0;
        ESP_LOGI(TAG, "wifi: got IP (network %d)", net + 1);
        static bool started;
        if (mqtt && !started) {
            started = true;
            esp_mqtt_client_start(mqtt);
        }
        static bool sntp_on; /* D26 */
        if (!sntp_on) {
            sntp_on = true;
            esp_sntp_config_t sc = ESP_NETIF_SNTP_DEFAULT_CONFIG(cfg.ntp);
            esp_netif_sntp_init(&sc);
        }
    }
}

static void start_network(void)
{
    if (!cfg.have_wifi) {
        ESP_LOGW(TAG, "wifi not configured: no network");
        return;
    }
    esp_netif_init();
    esp_event_loop_create_default();
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t wc = WIFI_INIT_CONFIG_DEFAULT();
    esp_wifi_init(&wc);
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL);
    wifi_config_t w = {0};
    const char *s0 = cfg.ssid[0] ? cfg.ssid : cfg.ssid2[0] ? cfg.ssid2 : cfg.ssid3;
    const char *p0 = cfg.ssid[0] ? cfg.pass : cfg.ssid2[0] ? cfg.pass2 : cfg.pass3;
    strncpy((char *)w.sta.ssid, s0, sizeof w.sta.ssid);
    strncpy((char *)w.sta.password, p0, sizeof w.sta.password);
    setenv("TZ", cfg.tz, 1); /* D26: local time for the PLC clock */
    tzset();
    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_set_config(WIFI_IF_STA, &w);
    /* TLS date checks before SNTP (pool.ntp.org needs the internet): the clock starts at the build time at the
     * earliest, so a valid certificate is never "not yet valid"; SNTP sets the real time later. time_synced (PLC
     * clock) still needs a real SNTP sync. */
    if (time(NULL) < (time_t)FX_BUILD_EPOCH) {
        struct timeval tv = {.tv_sec = (time_t)FX_BUILD_EPOCH};
        settimeofday(&tv, NULL);
    }
    static char uri[sizeof cfg.uri];
    fx_uri_result_t ur = cfg.have_mqtt ? fx_mqtt_uri_select(cfg.uri, CONFIG_FX3U_MQTT_LEGACY_URI,
                                                            CONFIG_FX3U_MQTT_TLS_URI, uri, sizeof uri)
                                       : FX_URI_REFUSED;
    if (cfg.have_mqtt && ur == FX_URI_REFUSED) /* no plaintext login; have_mqtt stays: no MQTT = no confirm */
        ESP_LOGE(TAG, "mqtt: configured URI refused (TLS only: mqtts:// without user@, or %s)",
                 CONFIG_FX3U_MQTT_LEGACY_URI);
    if (cfg.have_mqtt && ur != FX_URI_REFUSED) {
        if (ur == FX_URI_MIGRATED)
            ESP_LOGW(TAG, "mqtt: legacy URI -> %s", uri);
        static char lwt[96];
        topic(lwt, sizeof lwt, "status");
        esp_mqtt_client_config_t mc = {
            .broker.address.uri = uri,
            .broker.verification.certificate = mqtt_ca_pem, /* own CA; host name / IP SAN checked by esp-tls */
            .credentials.username = cfg.user[0] ? cfg.user : NULL,
            .credentials.authentication.password = cfg.mqpass[0] ? cfg.mqpass : NULL,
            .session.last_will = {.topic = lwt, .msg = "offline", .qos = 1, .retain = 1},
            .task.stack_size = 10240, /* ECDSA verification and discovery run in this task */
        };
        mqtt = esp_mqtt_client_init(&mc);
        esp_mqtt_client_register_event(mqtt, ESP_EVENT_ANY_ID, mqtt_event, NULL);
    }
    esp_wifi_start();
#if defined(CONFIG_FX3U_PROTO) || defined(CONFIG_FX3U_MAILBOX)
    if (safe_mode)
        ESP_LOGW(TAG, "links off: safe mode");
    else if (cfg.have_link_key && strcmp(cfg.station, "unset") && release_pub_end - release_pub_start == 65)
        links_start(cfg.station, cfg.link_key, release_pub_start);
    else
        ESP_LOGW(TAG, "links off: no link_key/station");
#endif
}

/* ---------------- PLC task ---------------- */
static fx_session_t sess;
static bool session_ok;
static uint8_t *img_a, *img_b, *img_c; /* region-sized buffers */

static void set_link(const char *l)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    st.link = l;
    xSemaphoreGive(lock);
}

static const char *err_link(fx_err_t e)
{
    switch (e) {
    case FX_ERR_CPU_PROFILE: return "cpu_profile";
    case FX_ERR_FOREIGN: return "foreign_master";
    case FX_ERR_HEADER: return "unknown_header";
    default: return "no_plc";
    }
}

static void wdt_progress(void *ctx, uint32_t done, uint32_t total)
{
    (void)ctx;
    (void)done;
    (void)total;
    esp_task_wdt_reset(); /* a full read at 9600 bit/s is longer than the WDT period */
}

static fx_err_t full_read(void)
{
    set_link("full_read"); /* polling pauses; availability unchanged */
    publish_state();
    fx_err_t e = FX_OK;
    if (cfg.layout == FXM_LAYOUT_16K)
        e = fx_qualify_full_region(&sess);
    else
        sess.region_size = FX_REGION_LEGACY;
    if (!e)
        e = fx_image(&sess, img_a, wdt_progress, NULL);
    xSemaphoreTake(lock, portMAX_DELAY);
    st.image_known = !e;
    if (!e)
        fx_sha256(img_a, sess.region_size, st.image_sha);
    xSemaphoreGive(lock);
    return e;
}

static fx_err_t poll_once(void)
{
    uint8_t x[3], y[3], d[2], s[2];
    bool run;
    fx_err_t e = fx_read(&sess, 0x0080, 3, x);
    if (!e)
        e = fx_read(&sess, 0x00A0, 3, y);
    if (!e)
        e = fx_running(&sess, &run);
    if (!e)
        e = fx_read(&sess, 0x0E08, 2, d); /* D8004 */
    if (!e)
        e = fx_read(&sess, 0x0E14, 2, s); /* D8010, 0.1 ms */
    if (e)
        return e;
    xSemaphoreTake(lock, portMAX_DELAY);
    st.x = x[0] | x[1] << 8 | (uint32_t)x[2] << 16;
    st.y = y[0] | y[1] << 8 | (uint32_t)y[2] << 16;
    st.run_known = true;
    st.run = run;
    st.err_relay = d[0] | d[1] << 8;
    st.scan_x10 = s[0] | s[1] << 8;
    st.link = "ok";
    xSemaphoreGive(lock);
    return FX_OK;
}

/* one operation at a time: OTA excludes PLC writes and the reverse. */
static bool op_begin(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    bool ok = !st.fw_in_progress;
    if (ok)
        st.plc_op = true;
    xSemaphoreGive(lock);
    return ok;
}

static void op_end(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    st.plc_op = false;
    xSemaphoreGive(lock);
}

static bool ota_running(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    bool r = st.fw_in_progress;
    xSemaphoreGive(lock);
    return r;
}

/* ---------------- D22 diagnostics, D23 speed, D26 clock ---------------- */
static void apply_baud_pref(void)
{
    sess.baud_pref = baud_wanted();
    sess.baud_switch = CONFIG_FX3U_BAUD_SWITCH && sess.baud_pref == FX_BAUD_HIGH;
}

static void note_baud(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    st.baud_now = sess.baud;
    if (sess.baud_pref != FX_BAUD_HIGH)
        st.baud_result = sess.baud == FX_BAUD_HIGH ? "9600 wybrane, PLC został na 115200" : "9600 (wybrane)";
    else if (!CONFIG_FX3U_BAUD_SWITCH)
        st.baud_result = "115200 niedostępne w tym buildzie";
    else if (sess.baud == FX_BAUD_HIGH)
        st.baud_result = "115200 OK";
    else
        st.baud_result = sess.baud_err == FX_ERR_CPU_PROFILE ? "odmowa: brak pary GX dla 0x0EE8 tego CPU (jedna sesja GX przez MINI-DIN ją uczy)"
                         : sess.baud_err == FX_ERR_STATE    ? "PLC nie przeszedł na 115200, praca na 9600"
                                                            : "błąd negocjacji, praca na 9600";
    xSemaphoreGive(lock);
}

static bool ntp_ok(void)
{
    if (!time_synced && esp_netif_sntp_sync_wait(0) == ESP_OK) {
        time_t t = time(NULL);
        struct tm tm;
        localtime_r(&t, &tm);
        time_synced = tm.tm_year + 1900 >= 2025;
        if (time_synced)
            ESP_LOGI(TAG, "NTP: time synchronized");
    }
    return time_synced;
}

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

static fx_err_t poll_diag(void)
{
    uint8_t a[26], e[20], r[14];
    fx_err_t x = fx_read(&sess, FX_DIAG_STATUS_ADDR, sizeof a, a);
    if (!x)
        x = fx_read(&sess, FX_DIAG_ADDR, sizeof e, e);
    if (!x)
        x = fx_read(&sess, FX_RTC_ADDR, sizeof r, r);
    if (x)
        return x;
    bool ntp = ntp_ok();
    xSemaphoreTake(lock, portMAX_DELAY);
    for (int i = 0; i < 13; i++)
        st.d80[i] = le16(a + 2 * i);
    for (int i = 0; i < 10; i++)
        st.d806[i] = le16(e + 2 * i);
    for (int i = 0; i < 7; i++)
        st.rtc[i] = le16(r + 2 * i);
    st.diag_known = st.rtc_known = true;
    st.drift_known = false;
    if (ntp && st.rtc[4] >= 1 && st.rtc[4] <= 12 && st.rtc[3] >= 1 && st.rtc[3] <= 31) {
        struct tm tm = {.tm_year = (st.rtc[5] < 100 ? 2000 + st.rtc[5] : st.rtc[5]) - 1900,
                        .tm_mon = st.rtc[4] - 1, .tm_mday = st.rtc[3], .tm_hour = st.rtc[2],
                        .tm_min = st.rtc[1], .tm_sec = st.rtc[0], .tm_isdst = -1};
        time_t plc = mktime(&tm);
        if (plc != (time_t)-1) {
            st.drift_s = (int32_t)(plc - time(NULL));
            st.drift_known = true;
        }
    }
    xSemaphoreGive(lock);
    return FX_OK;
}

/* D26: NTP local time -> mailbox D(clk_d)..D(clk_d+6), request D(clk_d+7) = 1; the PLC program
 * runs TWR and writes 0 back. Returns a short result text. */
/* fxcfg clk_d wins; without it the v3.1 program announces its mailbox (D41 bit 0) -> D80, auto on */
static uint8_t clk_addr(void)
{
#if CONFIG_FX3U_MAILBOX
    /* the v3 program owns D24..D87: its own mailbox D80, never an old fxcfg clk_d */
    if (links_clock_ok())
        return FL_D_CLOCK;
    if (links_program_ok())
        return cfg.clk_d != CLK_OFF && cfg.clk_d >= FL_D_CLOCK + 8u ? cfg.clk_d : CLK_OFF;
#endif
    return cfg.clk_d;
}

static bool clk_auto_on(void)
{
    if (cfg.clk_auto != CLK_AUTO_UNSET) /* an explicit fxcfg value wins */
        return cfg.clk_auto == 1;
#if CONFIG_FX3U_MAILBOX
    return links_clock_ok();
#else
    return false;
#endif
}

static const char *set_plc_clock(void)
{
    uint8_t clk_d = clk_addr();
    if (!CONFIG_FX3U_CLOCK_SET)
        return "wyłączone w tym buildzie";
    if (clk_d == CLK_OFF)
        return "brak skrzynki (fxcfg clk_d / D41)";
    if (!ntp_ok())
        return "brak czasu NTP";
    if (ps.service)
        return "tryb serwisowy";
    if (!st.run_known || !st.run) /* TWR runs only in RUN; a stale request must not wait */
        return "PLC nie jest w RUN";
#if CONFIG_FX3U_CLOCK_SET
    static char res[48];
#if CONFIG_FX3U_MAILBOX
    if (clk_d == FL_D_CLOCK) { /* the program with the mailbox runs now, not one poll ago */
        uint8_t v[2 * FL_STATUS_WORDS];
        if (fx_read(&sess, (uint16_t)(FX_D_BASE + 2u * FL_D_STATUS), sizeof v, v))
            return "odczyt D24..D41: błąd";
        if ((v[22] | v[23] << 8) != FL_SIGNATURE || !(v[34] & FL_CAP_CLOCK))
            return "brak programu ze skrzynką zegara (D35/D41)";
    }
#endif
    sess.clk_base = clk_d;
    time_t t = time(NULL) + 1; /* the write and TWR take well under 1 s */
    struct tm tm;
    localtime_r(&t, &tm);
    /* D8018 in 4-digit mode (value >= 100): TWR gets the full year [HIP, manual TWR/D8018] */
    uint16_t year = st.rtc_known && st.rtc[5] >= 100 ? (uint16_t)(tm.tm_year + 1900) : (uint16_t)(tm.tm_year % 100);
    uint16_t w[7] = {year, (uint16_t)(tm.tm_mon + 1), (uint16_t)tm.tm_mday,
                     (uint16_t)tm.tm_hour,         (uint16_t)tm.tm_min,       (uint16_t)tm.tm_sec,
                     (uint16_t)tm.tm_wday};
    uint16_t one = 1;
    fx_err_t e = fx_write_d(&sess, clk_d, w, 7);
    if (!e)
        e = fx_write_d(&sess, clk_d + 7, &one, 1);
    const char *out = NULL;
    if (e) {
        snprintf(res, sizeof res, "zapis: %s", fx_err_name(e));
        out = res;
    } else {
        out = "brak potwierdzenia z programu PLC (TWR?)";
        for (int i = 0; i < 30; i++) {
            uint8_t v[2];
            vTaskDelay(pdMS_TO_TICKS(100));
            if (fx_read(&sess, (uint16_t)(FX_D_BASE + 2u * (clk_d + 7u)), 2, v))
                break;
            if (!v[0] && !v[1]) {
                out = "OK";
                break;
            }
        }
        if (strcmp(out, "OK")) { /* withdraw the request so a later RUN does not set an old time */
            uint16_t zero = 0;
            if (fx_write_d(&sess, clk_d + 7, &zero, 1))
                out = "brak potwierdzenia; żądanie NIE wycofane";
        }
    }
    sess.clk_base = -1;
    return out;
#else
    return "wyłączone w tym buildzie";
#endif
}

#if CONFIG_FX3U_WRITE_ENABLE
/* SHA-256 of a partition range, read in 1 KB parts (2026-12-03: 16k layout memory budget). */
static int part_sha(const esp_partition_t *p, uint32_t off, uint32_t size, uint8_t out[32])
{
    static uint8_t chunk[1024];
    mbedtls_sha256_context c;
    mbedtls_sha256_init(&c);
    int r = mbedtls_sha256_starts(&c, 0);
    for (uint32_t i = 0; !r && i < size; i += sizeof chunk) {
        uint32_t k = size - i < sizeof chunk ? size - i : sizeof chunk;
        r = esp_partition_read(p, off + i, chunk, k) || mbedtls_sha256_update(&c, chunk, k);
    }
    if (!r)
        r = mbedtls_sha256_finish(&c, out);
    mbedtls_sha256_free(&c);
    return r ? -1 : 0;
}

/* D17: images first (with read-back and SHA), marker last. */
static int persist_marker(void *ctx, const uint8_t *before, const uint8_t *cand, uint32_t size)
{
    const uint32_t seq = *(const uint32_t *)ctx; /* seq of the parsed release, not of st */
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x40, "fximg");
    if (!p || p->size < 2 * 32768)
        return -1;
    if (esp_partition_erase_range(p, 0, p->size) || esp_partition_write(p, 0, before, size) ||
        esp_partition_write(p, 32768, cand, size))
        return -1;
    uint8_t h1[32], h2[32], hb[32], hc[32];
    fx_sha256(before, size, hb);
    fx_sha256(cand, size, hc);
    if (part_sha(p, 0, size, h1) || part_sha(p, 32768, size, h2)) /* 2026-12-03: no third image buffer */
        return -1;
    if (memcmp(h1, hb, 32) || memcmp(h2, hc, 32))
        return -1;
    nvs_handle_t h;
    if (nvs_open("fxstate", NVS_READWRITE, &h) != ESP_OK)
        return -1;
    esp_err_t e = nvs_set_blob(h, "m_base", hb, 32);
    e = e ? e : nvs_set_blob(h, "m_cand", hc, 32);
    e = e ? e : nvs_set_u32(h, "m_seq", seq);
    e = e ? e : nvs_set_u8(h, "m_layout", cfg.layout);
    e = e ? e : nvs_commit(h);
    nvs_close(h);
    if (e)
        return -1;
    ps.marker = true;
    memcpy(ps.m_base, hb, 32);
    memcpy(ps.m_cand, hc, 32);
    ps.m_seq = seq;
    ps.m_layout = cfg.layout;
    return 0;
}

static void finish_marker(bool candidate_installed, uint32_t seq)
{
    nvs_handle_t h;
    if (nvs_open("fxstate", NVS_READWRITE, &h) != ESP_OK)
        return;
    if (candidate_installed) { /* seq before clearing the marker */
        esp_err_t e = nvs_set_u32(h, "last_seq", seq);
        e = e ? e : nvs_commit(h);
        if (e) { /* keep the marker; it still protects against the old seq */
            ESP_LOGE(TAG, "last_seq not saved (%s): marker kept", esp_err_to_name(e));
            nvs_close(h);
            return;
        }
        ps.last_seq = seq;
    }
    nvs_erase_key(h, "m_base");
    nvs_erase_key(h, "m_cand");
    nvs_erase_key(h, "m_seq");
    nvs_erase_key(h, "m_layout");
    nvs_commit(h);
    nvs_close(h);
    ps.marker = false;
}

static void progress(void *ctx, fx_phase_t ph, uint32_t done, uint32_t total)
{
    (void)ctx;
    esp_task_wdt_reset();
    if (ph == FX_PHASE_READ) /* per-block read progress only feeds the WDT */
        return;
    st.percent = ph == FX_PHASE_WRITE && total ? (int)(10 + 70 * done / total) : ph == FX_PHASE_VERIFY_RUN ? 100 : st.percent;
    publish_state();
}
#endif

static void do_install(void);
static void do_recover(void);
/* 2026-12-03 (plc2 boot loop at 16k): img_b/img_c live only during install/recover */
static void with_buffers(bool install)
{
    if (!install && !ps.marker) { /* refusal text first, no memory needed */
        do_recover();
        return;
    }
    size_t region = cfg.layout == FXM_LAYOUT_16K ? FX_REGION_16K : FX_REGION_LEGACY;
    if (!install && ps.m_layout == FXM_LAYOUT_16K)
        region = FX_REGION_16K;
    uint8_t *a_boot = img_a, *a_tmp = NULL;
    if (region > img_a_size) { /* marker from a 16k install, node now at the legacy layout */
        a_tmp = malloc(region);
        img_a = a_tmp;
    }
    HEAP_PHASE(install ? "install" : "recover");
    img_b = malloc(region);
    img_c = install ? NULL : malloc(region);
    if (!img_a || !img_b || (!install && !img_c)) {
        snprintf(st.last_result, sizeof st.last_result, "%s odrzucone: brak pamięci (wolne %u B)",
                 install ? "install" : "recover", (unsigned)esp_get_free_heap_size());
    } else if (install) {
        do_install();
    } else {
        do_recover();
    }
    free(img_b);
    free(img_c);
    img_b = img_c = NULL;
    free(a_tmp);
    img_a = a_boot;
}

static void do_install(void)
{
    char *res = st.last_result;
    if (!CONFIG_FX3U_WRITE_ENABLE) {
        snprintf(res, sizeof st.last_result, "install odrzucone: zapis wyłączony w tym buildzie (D16)");
        return;
    }
#if CONFIG_FX3U_WRITE_ENABLE
    if (nvs_state_broken || !g_pins_ok || !session_ok || ps.marker || ps.service || !st.release_valid ||
        !st.image_known || memcmp(st.release_base, st.image_sha, 32)) { /* D8 */
        snprintf(res, sizeof st.last_result, "install odrzucone: warunki D8 (marker=%d service=%d release=%s)",
                 ps.marker, ps.service, st.release_status);
        return;
    }
    fxm_release_t rel;
    /* freeze the release buffer for the whole install, then parse it again */
    xSemaphoreTake(rel_lock, portMAX_DELAY);
    install_busy = true;
    xSemaphoreGive(rel_lock);
    if (fxm_parse(release_buf, release_len, release_pub_start, cfg.station, ps.last_seq, &rel) != FXM_OK ||
        rel.layout != cfg.layout || memcmp(rel.image_sha256, st.release_sha, 32) ||
        memcmp(rel.base_sha256, st.image_sha, 32)) {
        snprintf(res, sizeof st.last_result, "install odrzucone: wydanie nieważne albo zmienione");
        xSemaphoreTake(rel_lock, portMAX_DELAY);
        install_busy = false;
        xSemaphoreGive(rel_lock);
        return;
    }
    st.in_progress = true;
    st.percent = 0;
    set_link("busy");
    publish_state();
    bool big = rel.layout == FXM_LAYOUT_16K;
    fx_err_t e = big ? fx_qualify_full_region(&sess) : FX_OK;
    fx_deploy_report_t r = {0};
    uint32_t seq = rel.seq;
    fx_deploy_hooks_t hooks = {.ctx = &seq, .before_stop = persist_marker, .progress = progress};
    if (!e)
        e = fx_deploy(&sess, big, rel.image, rel.image_size, rel.base_sha256, img_a, img_b, &hooks, &r);
    if (r.ok || (r.touched && r.recovered))
        finish_marker(r.ok, rel.seq);
    snprintf(res, sizeof st.last_result, "deploy %s err=%s recovered=%d final=%d dirty=%" PRIu32,
             r.ok ? "OK" : "FAIL", fx_err_name(e), r.recovered, r.final_mode, r.dirty_blocks);
    st.in_progress = false;
    st.percent = -1;
    xSemaphoreTake(rel_lock, portMAX_DELAY);
    install_busy = false;
    xSemaphoreGive(rel_lock);
#endif
}

static void do_recover(void)
{
    char *res = st.last_result;
    if (!CONFIG_FX3U_WRITE_ENABLE) {
        snprintf(res, sizeof st.last_result, "recover odrzucone: zapis wyłączony w tym buildzie (D16)");
        return;
    }
#if CONFIG_FX3U_WRITE_ENABLE
    if (!ps.marker) {
        snprintf(res, sizeof st.last_result, "recover: brak znacznika D17");
        return;
    }
    if (nvs_state_broken || !g_pins_ok || ps.service || !session_ok) { /* D11c, D15 */
        snprintf(res, sizeof st.last_result, "recover odrzucone: serwis=%d piny=%d sesja=%d", ps.service, g_pins_ok,
                 session_ok);
        return;
    }
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x40, "fximg");
    uint32_t size = ps.m_layout == FXM_LAYOUT_16K ? FX_REGION_16K : FX_REGION_LEGACY;
    uint8_t h[32];
    if (!p || esp_partition_read(p, 0, img_a, size) || esp_partition_read(p, 32768, img_b, size)) {
        snprintf(res, sizeof st.last_result, "recover: brak obrazów w partycji");
        return;
    }
    fx_sha256(img_a, size, h);
    bool ok = !memcmp(h, ps.m_base, 32);
    fx_sha256(img_b, size, h);
    ok = ok && !memcmp(h, ps.m_cand, 32);
    if (!ok) { /* partition images must match the marker */
        snprintf(res, sizeof st.last_result, "recover: obrazy w partycji niezgodne ze znacznikiem");
        return;
    }
    st.in_progress = true;
    publish_state();
    fx_recover_report_t r = {0};
    fx_deploy_hooks_t hooks = {.progress = progress}; /* WDT reset during recovery */
    fx_err_t e = fx_recover(&sess, ps.m_layout == FXM_LAYOUT_16K, img_a, img_b, size, img_c, &hooks, &r);
    if (!e)
        finish_marker(r.candidate_installed, ps.m_seq);
    snprintf(res, sizeof st.last_result, "recover outcome=%d err=%s final=%d", r.outcome, fx_err_name(e), r.final_mode);
    st.in_progress = false;
#endif
}

/* ---------------- Phase L: virtual M space on the real PLC (links_plc_step) ---------------- */
#if CONFIG_FX3U_MAILBOX
static int bp_read(void *c, uint16_t d, uint16_t *w, uint8_t n)
{
    (void)c;
    uint8_t b[2 * FL_TBL_CHUNK]; /* status window (18) or a table chunk (32) */
    if (n > FL_TBL_CHUNK || fx_read(&sess, (uint16_t)(FX_D_BASE + 2u * d), (uint8_t)(2 * n), b))
        return -1;
    for (int i = 0; i < n; i++)
        w[i] = (uint16_t)(b[2 * i] | b[2 * i + 1] << 8);
    if (d == FL_D_STATUS && n > 11) /* link writes only while this program runs */
    {
        sess.link_armed = w[11] == FL_SIGNATURE;
        sess.tbl_armed = sess.link_armed && n > 17 && (w[17] & FL_CAP_TABLE);
    }
    return 0;
}
static int bp_write(void *c, uint16_t d, const uint16_t *w, uint8_t n)
{
    (void)c;
    return fx_write_d(&sess, d, w, n) ? -1 : 0;
}
static const fl_plc_t vs_port = {NULL, bp_read, bp_write};
#endif


static void plc_task(void *arg)
{
    bool pins_ok = (bool)(intptr_t)arg;
    g_pins_ok = pins_ok;
    esp_task_wdt_add(NULL);
    int64_t last_full = 0, last_pub = 0, last_diag = 0, last_auto_clock = -CLOCK_AUTO_MIN_GAP_MS;
    for (;;) {
        esp_task_wdt_reset();
        plc_loops++; /* OTA confirmation needs this task alive */
        plc_stage = 1;
        int64_t now = esp_timer_get_time() / 1000;
        uint8_t lp[8];
        /* NVS write stalls the cache: only after the GX session went quiet */
        if (!plc_port_foreign_recent(FX_QUIET_MS) && plc_port_take_learned(lp) &&
            (!sess.baud_learned_set || memcmp(lp, sess.baud_learned, 8))) {
            nvs_handle_t h;
            bool saved = nvs_open("fxstate", NVS_READWRITE, &h) == ESP_OK;
            if (saved) {
                saved = nvs_set_blob(h, "baud_pair", lp, 8) == ESP_OK && nvs_commit(h) == ESP_OK;
                nvs_close(h);
            }
            memcpy(sess.baud_learned, lp, 8); /* this task owns sess */
            sess.baud_learned_set = true;
            ESP_LOGW(TAG, "115200: pair learned from GX: 0x0EE8=%02X%02X%02X%02X -> 0x0EEC=%02X%02X%02X%02X (NVS %s)",
                     lp[0], lp[1], lp[2], lp[3], lp[4], lp[5], lp[6], lp[7], saved ? "ok" : "error");
            if (baud_wanted() == FX_BAUD_HIGH)
                want_reconnect = true;
        }
        if (!pins_ok) {
            set_link("pins_fail");
            vTaskDelay(pdMS_TO_TICKS(1000));
        } else if (!CONFIG_FX3U_TX_WIRED) {
            set_link("rx_only_build");
            plc_port_passive_poll(500);
            xSemaphoreTake(lock, portMAX_DELAY);
            st.baud_now = plc_port_stats()->baud; /* D24: follows GX */
            if (want_clock)
                st.clock_result = "build RX-only: brak nadawania";
            xSemaphoreGive(lock);
            if (want_clock) {
                want_clock = false;
                publish_diag();
            }
        } else if (ps.service || net_active || safe_mode) {
            set_link(safe_mode ? "safe_mode" : net_active ? "net_deploy" : "service");
            session_ok = false;
            vTaskDelay(pdMS_TO_TICKS(500));
        } else if (ota_running()) { /* flash erase stalls the UART; no PLC session during OTA */
            set_link("ota");
            session_ok = false;
            vTaskDelay(pdMS_TO_TICKS(500));
        } else {
            if (want_reconnect) {
                want_reconnect = false;
                session_ok = false;
            }
            if (!session_ok) {
#if CONFIG_FX3U_MAILBOX
                sess.link_armed = false; /* until the signature is read in this session */
                links_session_lost();
#endif
                plc_stage = 4;
                apply_baud_pref();
                fx_err_t e = fx_open(&sess);
                session_ok = !e;
                note_baud();
                if (e) {
                    set_link(err_link(e));
                    vTaskDelay(pdMS_TO_TICKS(5000));
                    continue;
                }
                want_full_read = true;
            }
            if (want_install || want_recover) {
                bool inst = want_install;
                want_install = want_recover = false;
                if (!op_begin()) {
                    snprintf(st.last_result, sizeof st.last_result, "%s odrzucone: trwa OTA",
                             inst ? "install" : "recover");
                } else {
                    if (inst)
                        with_buffers(true);
                    else
                        with_buffers(false);
                    op_end();
                }
                pub("log", st.last_result, false); /* 2026-12-03: every install/recover result visible */
                want_full_read = true;
            }
            if (want_full_read || now - last_full > 24LL * 3600 * 1000) {
                want_full_read = false;
                last_full = now;
                plc_stage = 6;
                if (full_read())
                    session_ok = false;
                if (release_len)
                    evaluate_release();
            }
            plc_stage = 7;
            if (poll_once()) {
                session_ok = false;
                set_link("no_plc");
            } else if (st.x != x_published) {
                publish_state(); /* X changed: HA sees a held button within one poll */
            }
            if (session_ok && now - last_diag > DIAG_PERIOD_MS) {
                last_diag = now;
                plc_stage = 8;
                if (poll_diag()) {
                    session_ok = false;
                } else {
                    bool drift = clk_auto_on() && st.drift_known && (st.drift_s > CLOCK_AUTO_LIMIT_S ||
                                                                    st.drift_s < -CLOCK_AUTO_LIMIT_S);
                    if (drift && now - last_auto_clock > CLOCK_AUTO_MIN_GAP_MS) {
                        last_auto_clock = now;
                        want_clock = true;
                    }
                    publish_diag();
                }
            }
            if (want_clock && session_ok) {
                want_clock = false;
                const char *cr = "odrzucone: trwa OTA";
                if (op_begin()) {
                    cr = set_plc_clock();
                    op_end();
                }
                xSemaphoreTake(lock, portMAX_DELAY);
                st.clock_result = cr;
                xSemaphoreGive(lock);
                ESP_LOGI(TAG, "PLC clock: %s", st.clock_result);
                last_diag = 0; /* read the clock back at once */
                publish_diag();
            }
            plc_stage = 10;
#if CONFIG_FX3U_MAILBOX
            /* Phase L: 100 ms slices: status window, requests, copies, STATE */
            for (int64_t end = esp_timer_get_time() / 1000 + CONFIG_FX3U_POLL_MS;
                 session_ok && esp_timer_get_time() / 1000 < end;) {
                esp_task_wdt_reset();
                plc_stage = 15;
                if (links_plc_step(&vs_port) == FL_PLC_IOERR) {
                    session_ok = false;
                    set_link("no_plc");
                    break;
                }
                uint32_t ly;
                if (links_y(&ly)) { /* HA light state follows Y at once, not every 30 s */
                    uint32_t ynow = (uint32_t)(esp_timer_get_time() / 1000) | 1u;
                    ygap_note(ynow, y_fresh_ms);
                    y_fresh_ms = ynow;
                    xSemaphoreTake(lock, portMAX_DELAY);
                    uint32_t mask = cfg.y_count >= 32 ? 0xFFFFFFFFu : ((1u << cfg.y_count) - 1u);
                    /* compare with the published Y: the normal poll may update st.y first */
                    bool ch = (y_published & mask & FL_ZMASK) != (ly & mask);
                    st.y = (st.y & ~(mask & FL_ZMASK)) | (ly & mask);
                    xSemaphoreGive(lock);
                    if (ch)
                        publish_state();
                }
                plc_stage = 10;
                /* requirement 3 (< 2 s): about 22 steps per table write; 10 ms pause only during the write */
                vTaskDelay(pdMS_TO_TICKS(links_tbl_busy() ? 10 : 100));
            }
#else
            vTaskDelay(pdMS_TO_TICKS(CONFIG_FX3U_POLL_MS));
#endif
            plc_stage = 11;
        }
        /* no session here: only record the refusal. 2026-12-03: only without a session - with the
         * MAILBOX slices the command arrived during the session loop and was refused here every time */
        if ((want_install || want_recover) &&
            (uint32_t)(esp_timer_get_time() / 1000) - want_cmd_ms > CMD_TTL_MS) { /* never hours later */
            bool inst = want_install;
            want_install = want_recover = false;
            snprintf(st.last_result, sizeof st.last_result, "%s odrzucone: polecenie wygasło (60 s bez sesji)",
                     inst ? "install" : "recover");
            pub("log", st.last_result, false);
            last_pub = 0;
        }
        if ((want_install || want_recover) && !session_ok) {
            bool inst = want_install;
            want_install = want_recover = false;
            if (!CONFIG_FX3U_WRITE_ENABLE) {
                if (inst)
                    do_install(); /* writes the D16 refusal only */
                else
                    do_recover();
            } else {
                snprintf(st.last_result, sizeof st.last_result, "%s odrzucone: brak sesji z PLC (link=%s)",
                         inst ? "install" : "recover", st.link);
                pub("log", st.last_result, false);
            }
            last_pub = 0;
        }
        if (now - last_pub > 30000) {
            last_pub = now;
            plc_stage = 12;
            publish_state();
            plc_stage = 13;
            publish_diag();
            plc_stage = 14;
        }
    }
}

/* ---------------- D21 OTA ---------------- */
static void fw_progress(int pct)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    st.fw_percent = pct;
    xSemaphoreGive(lock);
    publish_diag();
}

static const char *ota_run(const fxm_firmware_t *m)
{
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part)
        return "brak partycji OTA";
    if (m->image_size > part->size)
        return "obraz za duży";
    esp_http_client_config_t hc = {.url = m->url, .timeout_ms = 15000, .buffer_size = 2048};
    esp_http_client_handle_t c = esp_http_client_init(&hc);
    if (!c)
        return "http init";
    const char *res = NULL;
    esp_ota_handle_t oh = 0;
    bool begun = false;
    mbedtls_sha256_context sc;
    mbedtls_sha256_init(&sc);
    mbedtls_sha256_starts(&sc, 0);
    int64_t deadline = esp_timer_get_time() + 300000000LL; /* 300 s, as yardwatch DOWNLOAD_US */
    if (esp_http_client_open(c, 0) != ESP_OK) {
        res = "http: brak połączenia";
        goto out;
    }
    int64_t len = esp_http_client_fetch_headers(c);
    if (esp_http_client_get_status_code(c) != 200) {
        res = "http: status inny niż 200";
        goto out;
    }
    if (len > 0 && len != (int64_t)m->image_size) {
        res = "http: inny rozmiar niż w wydaniu";
        goto out;
    }
    if (esp_ota_begin(part, m->image_size, &oh) != ESP_OK) {
        res = "ota begin";
        goto out;
    }
    begun = true;
    static uint8_t buf[2048];
    uint32_t got = 0;
    int last = -1;
    while (got < m->image_size) {
        if (esp_timer_get_time() > deadline) {
            res = "pobieranie trwa ponad 300 s";
            goto out;
        }
        int r = esp_http_client_read(c, (char *)buf, sizeof buf);
        if (r <= 0)
            break;
        if (got + (uint32_t)r > m->image_size) {
            res = "http: plik dłuższy niż w wydaniu";
            goto out;
        }
        mbedtls_sha256_update(&sc, buf, (size_t)r);
        if (esp_ota_write(oh, buf, (size_t)r) != ESP_OK) {
            res = "ota write";
            goto out;
        }
        got += (uint32_t)r;
        int pct = (int)(100ull * got / m->image_size);
        if (pct / 5 != last / 5) {
            last = pct;
            fw_progress(pct);
        }
    }
    uint8_t h[32];
    mbedtls_sha256_finish(&sc, h);
    if (got != m->image_size) {
        res = "http: plik krótszy niż w wydaniu";
        goto out;
    }
    if (memcmp(h, m->image_sha256, 32)) {
        res = "SHA-256 inne niż w podpisanym wydaniu";
        goto out;
    }
    begun = false;
    if (esp_ota_end(oh) != ESP_OK) {
        res = "obraz odrzucony przez bootloader (esp_ota_end)";
        goto out;
    }
    esp_app_desc_t d;
    if (esp_ota_get_partition_description(part, &d) != ESP_OK || strcmp(d.project_name, "fx3u_node")) {
        res = "inny projekt w obrazie";
        goto out;
    }
    if (state_set_u32("fw_seq", m->seq) != ESP_OK) {
        res = "NVS: fw_seq nie zapisany";
        goto out;
    }
    ps.fw_seq = m->seq;
    if (esp_ota_set_boot_partition(part) != ESP_OK)
        res = "set boot partition";
out:
    if (begun)
        esp_ota_abort(oh);
    mbedtls_sha256_free(&sc);
    esp_http_client_cleanup(c);
    return res;
}

static void ota_task(void *arg)
{
    (void)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(500));
        int64_t up = esp_timer_get_time() / 1000;
        bool heap_ok = esp_get_minimum_free_heap_size() >= HEAP_MIN_OK;
        if (safe_mode && image_pending()) { /* normally the bootloader already rolled back; kept as a guard */
            ESP_LOGE(TAG, "SAFE MODE with an unconfirmed image: rollback");
            vTaskDelay(pdMS_TO_TICKS(200));
            esp_ota_mark_app_invalid_rollback_and_reboot();
            esp_restart();
        }
        if (!safe_mode && heap_ok && up > OTA_CONFIRM_MS && plc_loops >= OTA_CONFIRM_LOOPS && (mqtt_seen || !cfg.have_mqtt))
            confirm_image(mqtt_seen ? "mqtt + stable work + heap" : "stable work, no mqtt configured");
        /* health from the current heap, not the minimum since boot */
        bool heap_now = esp_get_free_heap_size() >= HEAP_MIN_OK &&
                        heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) >= HEAP_MIN_OK / 2;
        if (!healthy && !safe_mode && heap_now && up > HEALTHY_MS && (mqtt_up || !cfg.have_mqtt))
            healthy = true;
        if (healthy && fast_boots && up > STABLE_MS)
            fast_boots = 0; /* a crash every few minutes still reaches safe mode */
        if (safe_mode && up > SAFE_EXIT_MS && mqtt_up && heap_now) { /* try normal again */
            fast_boots = FAST_BOOT_MAX - 1; /* one more failure = safe mode again at once */
            pub("log", "SAFE MODE: 30 min stable, normal start test", false);
            vTaskDelay(pdMS_TO_TICKS(1000));
            esp_restart();
        }
        if (!healthy && !safe_mode && up > UNHEALTHY_RESTART_MS && up < UNHEALTHY_RESTART_END_MS &&
            mqtt_connects >= 1) { /* hang without crash (one connect is enough) */
            ESP_LOGE(TAG, "not healthy in 5 min (mqtt connects %lu, heap_min %u): restart",
                     (unsigned long)mqtt_connects, (unsigned)esp_get_minimum_free_heap_size());
            vTaskDelay(pdMS_TO_TICKS(200));
            esp_restart();
        }
        if (up > OTA_ROLLBACK_MS && image_pending()) { /* no MQTT for 10 min: back to the old image */
            ESP_LOGE(TAG, "OTA image not confirmed in 10 min: rollback");
            vTaskDelay(pdMS_TO_TICKS(200));
            esp_ota_mark_app_invalid_rollback_and_reboot();
            esp_restart();
        }
        if (!want_fw)
            continue;
        want_fw = false;
        /* test-and-set under one lock: no OTA while a PLC write runs or waits */
        xSemaphoreTake(lock, portMAX_DELAY);
        bool pending = image_pending(); /* esp_ota_begin refuses while this image is not confirmed */
        bool gx = plc_port_foreign_recent(OTA_FOREIGN_QUIET_MS); /* D27: flash writes stall the relay */
        bool ok = !pending && !gx && st.fw_valid && !st.in_progress && !st.plc_op && !want_install && !want_recover &&
                  !want_clock;
        fxm_firmware_t m = st.fw;
        if (ok) {
            st.fw_in_progress = true;
            st.fw_status = "pobieranie";
        } else {
            st.fw_status = pending ? "instalacja odrzucona: bieżący obraz jeszcze niepotwierdzony (do 2 min po starcie)"
                           : gx    ? "instalacja odrzucona: ruch z MINI-DIN (GX) w ostatnich 30 s (60 s po GX na 115200)"
                                   : "instalacja odrzucona: brak ważnego wydania albo trwa operacja na PLC";
        }
        xSemaphoreGive(lock);
        if (!ok) {
            publish_diag();
            continue;
        }
        fw_progress(0);
        ESP_LOGW(TAG, "OTA: %s (seq %" PRIu32 ")", m.version, m.seq);
        const char *r = ota_run(&m);
        xSemaphoreTake(lock, portMAX_DELAY);
        st.fw_in_progress = r == NULL; /* on success it stays set until the restart */
        st.fw_percent = -1;
        st.fw_status = r ? r : "zainstalowane, restart";
        if (!r)
            st.fw_valid = false;
        xSemaphoreGive(lock);
        ESP_LOGW(TAG, "OTA result: %s", st.fw_status);
        publish_diag();
        if (!r) {
            fast_boots = 0; /* the new image gets its own chance (and its own rollback) */
            vTaskDelay(pdMS_TO_TICKS(1500));
            esp_restart();
        }
    }
}

#if CONFIG_FX3U_MAILBOX
/* zones/avail: own task (publish_state needs ~1.5 KB of stack; the button task has 2.5 KB) */
static bool same_lan(uint32_t peer_be)
{
    esp_netif_ip_info_t ip;
    esp_netif_t *n = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (!n || esp_netif_get_ip_info(n, &ip) != ESP_OK || !ip.netmask.addr)
        return false;
    return (peer_be & ip.netmask.addr) == (ip.ip.addr & ip.netmask.addr);
}

static int net_rng(void *ctx, unsigned char *b, size_t n)
{
    (void)ctx;
    esp_fill_random(b, n);
    return 0;
}

/* Blocking socket; every callback moves the whole request or fails (the ESP-IDF dynamic RX buffer
 * keeps a record header in a local array, so a partial header followed by WANT_READ would lose bytes). */
typedef struct {
    int fd;
    uint32_t deadline_ms; /* esp_timer ms; the current handshake or record must finish before it */
} net_io_t;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static int net_wait(net_io_t *io, bool wr)
{
    int32_t left = (int32_t)(io->deadline_ms - now_ms());
    if (left <= 0)
        return MBEDTLS_ERR_SSL_TIMEOUT;
    fd_set s;
    FD_ZERO(&s);
    FD_SET(io->fd, &s);
    struct timeval tv = {left / 1000, (left % 1000) * 1000};
    int r = select(io->fd + 1, wr ? NULL : &s, wr ? &s : NULL, NULL, &tv);
    return r > 0 ? 0 : r == 0 ? MBEDTLS_ERR_SSL_TIMEOUT : (wr ? MBEDTLS_ERR_NET_SEND_FAILED : MBEDTLS_ERR_NET_RECV_FAILED);
}

static int net_bio_send(void *ctx, const unsigned char *b, size_t n)
{
    net_io_t *io = ctx;
    size_t off = 0;
    while (off < n) {
        int r = net_wait(io, true);
        if (r)
            return r;
        int k = send(io->fd, b + off, n - off, 0);
        if (k <= 0)
            return MBEDTLS_ERR_NET_SEND_FAILED;
        off += (size_t)k;
    }
    return (int)n;
}

static int net_bio_recv(void *ctx, unsigned char *b, size_t n)
{
    net_io_t *io = ctx;
    size_t off = 0;
    while (off < n) {
        int r = net_wait(io, false);
        if (r)
            return r;
        int k = recv(io->fd, b + off, n - off, 0);
        if (k == 0)
            return off ? MBEDTLS_ERR_NET_RECV_FAILED : MBEDTLS_ERR_SSL_CONN_EOF;
        if (k < 0)
            return MBEDTLS_ERR_NET_RECV_FAILED;
        off += (size_t)k;
    }
    return (int)n;
}

static void net_disarm(const char *why)
{
    net_armed_at = 0;
    net_state_dirty = true;
    ESP_LOGW(TAG, "%s, disarmed", why);
    pub("log", why, false);
}

static void net_session(int c)
{
    static const int suites[] = {MBEDTLS_TLS_PSK_WITH_AES_128_GCM_SHA256, 0};
    uint8_t key[32];
    if (!cfg.have_link_key || fx_bridge_key(cfg.link_key, cfg.station, key)) {
        net_disarm("network deploy refused: no link_key/station for the bridge key");
        return;
    }
    net_io_t io = {.fd = c, .deadline_ms = now_ms() + NET_AUTH_MS};
    HEAP_PHASE("bridge_tls");
    mbedtls_ssl_config conf;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config_init(&conf);
    mbedtls_ssl_init(&ssl);
    int r = mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_SERVER, MBEDTLS_SSL_TRANSPORT_STREAM,
                                        MBEDTLS_SSL_PRESET_DEFAULT);
    if (!r) {
        mbedtls_ssl_conf_rng(&conf, net_rng, NULL);
        mbedtls_ssl_conf_min_tls_version(&conf, MBEDTLS_SSL_VERSION_TLS1_2);
        mbedtls_ssl_conf_max_tls_version(&conf, MBEDTLS_SSL_VERSION_TLS1_2);
        mbedtls_ssl_conf_ciphersuites(&conf, suites);
        /* server side: the client identity must equal the station name, else unknown_psk_identity */
        r = mbedtls_ssl_conf_psk(&conf, key, sizeof key, (const unsigned char *)cfg.station, strlen(cfg.station));
    }
    mbedtls_platform_zeroize(key, sizeof key); /* mbedTLS keeps (and later zeroes) its own copy */
    if (!r)
        r = mbedtls_ssl_setup(&ssl, &conf);
    if (!r) {
        mbedtls_ssl_set_bio(&ssl, &io, net_bio_send, net_bio_recv, NULL);
        r = mbedtls_ssl_handshake(&ssl); /* the whole handshake within NET_AUTH_MS (io.deadline_ms) */
    }
    if (r) {
        char m[96];
        snprintf(m, sizeof m, "network deploy: bridge authentication failed (-0x%04x)", (unsigned)-r);
        net_disarm(m);
        mbedtls_ssl_free(&ssl);
        mbedtls_ssl_config_free(&conf);
        return;
    }
    bool br = plc_port_bridge_on();
    net_active = true;
    net_state_dirty = true;
    vTaskDelay(pdMS_TO_TICKS(800)); /* the plc task leaves its session (service branch) */
    if (br)
        plc_port_set_bridge(false);
    uint8_t b[256];
    uint32_t last = now_ms(), tx = 0, rx = 0;
    const char *end = "idle/disarmed";
    for (;;) {
        uint32_t now = now_ms();
        if (!net_armed_at || now - net_armed_at > NET_ARM_MS || now - last > NET_IDLE_MS)
            break;
        bool rd = mbedtls_ssl_get_bytes_avail(&ssl) > 0; /* decrypted bytes first */
        if (!rd) {
            fd_set rs;
            FD_ZERO(&rs);
            FD_SET(c, &rs);
            struct timeval tv = {0, 2000};
            int s = select(c + 1, &rs, NULL, NULL, &tv);
            if (s < 0) {
                end = "socket error";
                break;
            }
            rd = s > 0;
        }
        if (rd) {
            io.deadline_ms = now_ms() + 2000; /* a started record must arrive whole within 2 s */
            int k = mbedtls_ssl_read(&ssl, b, sizeof b);
            if (k <= 0) {
                end = k == 0 || k == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || k == MBEDTLS_ERR_SSL_CONN_EOF
                          ? "client closed" : "TLS error (bad record or timeout)";
                break;
            }
            if (plc_port_net_write(b, (size_t)k) != k) {
                end = "PLC write incomplete";
                break;
            }
            tx += (uint32_t)k;
            last = now;
        }
        int k = plc_port_net_read(b, sizeof b, 2);
        if (k > 0) {
            io.deadline_ms = now_ms() + 2000;
            if (mbedtls_ssl_write(&ssl, b, (size_t)k) != k) { /* blocking bio: all or an error */
                end = "TLS write failed";
                break;
            }
            rx += (uint32_t)k;
            last = now;
        }
    }
    io.deadline_ms = now_ms() + 500;
    mbedtls_ssl_close_notify(&ssl);
    mbedtls_ssl_free(&ssl);
    mbedtls_ssl_config_free(&conf);
    if (br)
        plc_port_set_bridge(true);
    net_active = false;
    net_state_dirty = true;
    char m[128];
    snprintf(m, sizeof m, "network deploy session end (%s): %lu B to PLC, %lu B back, stack free %u B", end,
             (unsigned long)tx, (unsigned long)rx, (unsigned)uxTaskGetStackHighWaterMark(NULL));
    ESP_LOGW(TAG, "%s", m);
    pub("log", m, false);
}

static void net_task(void *arg)
{
    (void)arg;
    int ls = -1;
    for (;;) {
        uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
        if (net_armed_at && now - net_armed_at > NET_ARM_MS) {
            net_armed_at = 0;
            net_state_dirty = true;
        }
        if (net_state_dirty && mqtt_up) {
            net_state_dirty = false;
            pub("deploy/state", net_armed_at ? "ON" : "OFF", true);
        }
        if (!net_armed_at || !CONFIG_FX3U_TX_WIRED || safe_mode) {
            if (ls >= 0) {
                close(ls);
                ls = -1;
            }
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }
        if (ls < 0) {
            ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(NET_PORT), .sin_addr.s_addr = htonl(INADDR_ANY)};
            int one = 1;
            setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
            if (ls < 0 || bind(ls, (struct sockaddr *)&a, sizeof a) || listen(ls, 1)) {
                if (ls >= 0)
                    close(ls);
                ls = -1;
                vTaskDelay(pdMS_TO_TICKS(2000));
                continue;
            }
        }
        fd_set rs;
        FD_ZERO(&rs);
        FD_SET(ls, &rs);
        struct timeval tv = {0, 500000};
        if (select(ls + 1, &rs, NULL, NULL, &tv) <= 0)
            continue;
        struct sockaddr_in pa;
        socklen_t pl = sizeof pa;
        int c = accept(ls, (struct sockaddr *)&pa, &pl);
        if (c < 0)
            continue;
        if (!same_lan(pa.sin_addr.s_addr)) { /* LAN only */
            close(c);
            continue;
        }
        int one = 1;
        setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        net_session(c);
        close(c);
    }
}

static void avail_task(void *arg)
{
    (void)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(200));
        uint32_t yf = y_fresh_ms, now = (uint32_t)(esp_timer_get_time() / 1000);
        uint32_t age = stamp_age(now, yf);
        if (yf) { /* gap hint for ygap_note (see ygap) */
            if (ps.service || net_active)
                gap_excl = true;
            if (age > gap_hint_age) {
                gap_hint_age = age;
                gap_hint_stage = plc_stage;
            }
        }
        if (mqtt_up) { /* zones/avail: online only with a fresh Y image */
            int fresh = yf && !ps.service && !net_active && age < ZONE_STALE_MS;
            if (zones_avail_again) {
                zones_avail_again = false;
                zones_avail_pub = -1;
            }
            if (fresh != zones_avail_pub) {
                zones_avail_pub = fresh;
                if (fresh)
                    publish_state(); /* the state after the gap goes first, then the entities come back */
                pub("zones/avail", fresh ? "online" : "offline", true);
            }
            char tev[64]; /* after zones/avail; reads a copy, never waits for the UART */
            if (links_tbl_event(tev, sizeof tev))
                pub("links/result", tev, false);
            /* vbits: own virtual lamps for HA (fx3u_links makes entities for the bits in the table) */
            static uint32_t vb_pub[FL_TYPES];
            static bool vb_have;
            uint32_t vb[FL_TYPES];
            if (links_own(vb) && (!vb_have || memcmp(vb, vb_pub, sizeof vb) )) {
                char j[96];
                snprintf(j, sizeof j, "{\"single\":%lu,\"double\":%lu,\"triple\":%lu,\"long\":%lu}",
                         (unsigned long)vb[0], (unsigned long)vb[1], (unsigned long)vb[2], (unsigned long)vb[3]);
                pub("vbits", j, true);
                memcpy(vb_pub, vb, sizeof vb);
                vb_have = true;
            }
            if (zones_avail_again_vb) {
                zones_avail_again_vb = false;
                vb_have = false; /* republish after an MQTT reconnect */
            }
        }
    }
}
#endif

/* ---------------- BOOT button (run time only) ---------------- */
static void button_task(void *arg)
{
    (void)arg;
    gpio_config_t io = {.pin_bit_mask = 1ull << BOOT_GPIO, .mode = GPIO_MODE_INPUT, .pull_up_en = 1};
    gpio_config(&io);
    int held = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(100));
        if (gpio_get_level(BOOT_GPIO) == 0) {
            if (++held == 30) { /* >= 3 s while running (D11c) */
                ps.service = !ps.service;
                state_set_u8("service", ps.service);
                ESP_LOGW(TAG, "service mode %s (BOOT button)", ps.service ? "ON" : "OFF");
                if (!ps.service)
                    want_full_read = true;
                publish_state();
            }
        } else {
            held = 0;
        }
    }
}

/* Remote log (no USB in the field): W/E lines go to a ring, the heartbeat publishes them to
 * fx3u/<st>/log (not retained) together with STAT every 60 s. The hook never logs itself. */
#define LOGRING 3072
static char logring[LOGRING];
static size_t log_head, log_len;
static portMUX_TYPE log_mux = portMUX_INITIALIZER_UNLOCKED;
static vprintf_like_t log_orig;

static int log_hook(const char *fmt, va_list ap)
{
    va_list cp;
    va_copy(cp, ap);
    char clean[160]; /* runs in every task: keep the stack small */
    int n = vsnprintf(clean, sizeof clean, fmt, cp);
    va_end(cp);
    size_t k = 0;
    for (size_t i = 0; clean[i]; i++) { /* in place: drop ANSI colour sequences and CR */
        if (clean[i] == 0x1b) {
            while (clean[i] && clean[i] != 'm')
                i++;
            if (!clean[i])
                break;
            continue;
        }
        if (clean[i] != '\r')
            clean[k++] = clean[i];
    }
    if (n >= (int)sizeof clean && k > 2) { /* truncated line still ends with a newline */
        clean[k - 2] = '~';
        clean[k - 1] = '\n';
    }
    clean[k] = 0;
    /* The Wi-Fi library writes one line in several calls: carry over only within the same task,
     * until the newline (no leak of other tasks' lines). */
    static TaskHandle_t cont;
    TaskHandle_t me = xTaskGetCurrentTaskHandle();
    bool start = (clean[0] == 'W' || clean[0] == 'E') && clean[1] == ' ';
    bool take = n > 0 && (start || cont == me);
    if (take)
        cont = (k && clean[k - 1] == '\n') ? NULL : me;
    else if (cont == me)
        cont = NULL;
    if (take) {
        portENTER_CRITICAL(&log_mux);
        for (size_t i = 0; i < k; i++) {
            if (log_len == LOGRING) { /* full: drop the oldest byte */
                log_head = (log_head + 1) % LOGRING;
                log_len--;
            }
            logring[(log_head + log_len++) % LOGRING] = clean[i];
        }
        portEXIT_CRITICAL(&log_mux);
    }
    return log_orig ? log_orig(fmt, ap) : vprintf(fmt, ap);
}

static void log_flush(void)
{
    static char out[LOGRING + 1];
    if (!mqtt_up)
        return;
    portENTER_CRITICAL(&log_mux);
    size_t n = log_len;
    for (size_t i = 0; i < n; i++)
        out[i] = logring[(log_head + i) % LOGRING];
    log_head = (log_head + n) % LOGRING;
    log_len = 0;
    portEXIT_CRITICAL(&log_mux);
    out[n] = 0;
    if (n)
        pub("log", out, false);
}

/* Heap low-water trace: every 10 ms the allocator minimum is checked; each
 * new low is stored with the uptime and the last phase label set by the code (approximate: the label in force when
 * the low was seen). Published as a "HEAP" log line next to STAT. */
#define HLOG_N 8
static struct {
    uint32_t ms, v;
    const char *ph;
} hlog[HLOG_N];
static volatile int hlog_n;

static void heapwatch_task(void *arg)
{
    (void)arg;
    uint32_t low = UINT32_MAX;
    for (;;) {
        uint32_t m = (uint32_t)esp_get_minimum_free_heap_size();
        if (m < low) {
            low = m;
            int n = hlog_n;
            if (n == HLOG_N) { /* keep the first entry (boot) and the newest ones */
                memmove(&hlog[1], &hlog[2], sizeof hlog[0] * (HLOG_N - 2));
                n = HLOG_N - 1;
            }
            hlog[n].ms = (uint32_t)(esp_timer_get_time() / 1000);
            hlog[n].v = m;
            hlog[n].ph = (const char *)heap_phase;
            hlog_n = n + 1;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

static void heap_line(char *out, size_t cap)
{
    size_t k = (size_t)snprintf(out, cap, "HEAP now=%u blk=%u low:", (unsigned)esp_get_free_heap_size(),
                                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    for (int i = 0; i < hlog_n && k + 40 < cap; i++)
        k += (size_t)snprintf(out + k, cap - k, " %u@%lums/%s", (unsigned)hlog[i].v, (unsigned long)hlog[i].ms,
                              hlog[i].ph);
}

static void heartbeat_task(void *arg)
{
    (void)arg;
    static char stat[760];
    for (unsigned tick = 0;; tick++) {
        const plc_port_stats_t *p = plc_port_stats();
        ntp_ok(); /* NTP state also in the RX-only build (poll_diag runs only with TX) */
        uint8_t mac[6];
        esp_read_mac(mac, ESP_MAC_BASE);
        /* periodic identity marker (the boot banner may scroll by unseen) */
        snprintf(stat, sizeof stat, "STAT build=%s tx_wired=%d write_enable=%d pins=%s base_mac=%02x:%02x:%02x:%02x:%02x:%02x "
                 "station=%s wifi=%s link=%s resp_bytes=%" PRIu32 " tap_bytes=%" PRIu32 " foreign=%" PRIu32
                 " swap=%d bridge=%d fwd=%" PRIu32 "/%" PRIu32 "/%" PRIu32 " service=%d marker=%d mqtt=%d release=%s baud=%" PRIu32 " ntp=%d fw=%s en=0x%08" PRIx32,
                 FX_BUILD_ID, CONFIG_FX3U_TX_WIRED, CONFIG_FX3U_WRITE_ENABLE, p->pins_ok ? "OK" : "FAIL", mac[0],
                 mac[1], mac[2], mac[3], mac[4], mac[5], cfg.station, cfg.have_wifi ? "set" : "unset", st.link,
                 p->resp_bytes, p->rxtap_bytes, p->foreign_events, p->pin_swap, p->bridge, p->fwd_bytes, p->fwd_bursts, p->fwd_follows, ps.service, ps.marker, mqtt_up,
                 st.release_status, st.baud_now, time_synced, st.fw_status, plc_port_enable_reg());
        { /* stack reserve [B] of the tasks that log or publish with small stacks */
            TaskHandle_t ev = xTaskGetHandle("sys_evt");
            size_t k = strlen(stat);
            TaskHandle_t rl = xTaskGetHandle("relay");
            k += snprintf(stat + k, sizeof stat - k, " stk_hb=%u stk_evt=%u stk_relay=%u heap_min=%u blk=%u tap=",
                          (unsigned)uxTaskGetStackHighWaterMark(NULL),
                          ev ? (unsigned)uxTaskGetStackHighWaterMark(ev) : 0u,
                          rl ? (unsigned)uxTaskGetStackHighWaterMark(rl) : 0u,
                          (unsigned)esp_get_minimum_free_heap_size(),
                          (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
            for (int i = 0; i < p->n_tap && k + 3 < sizeof stat; i++) /* last bytes, hex */
                k += snprintf(stat + k, sizeof stat - k, "%02x", p->last_tap[i]);
            k += snprintf(stat + k, sizeof stat - k, " resp=");
            for (int i = 0; i < p->n_resp && k + 3 < sizeof stat; i++)
                k += snprintf(stat + k, sizeof stat - k, "%02x", p->last_resp[i]);
        }
        {
            size_t k = strlen(stat);
            snprintf(stat + k, sizeof stat - k, " stage=s%u/r%u/p%u loops=%" PRIu32 "/%" PRIu32 " tx_short=%" PRIu32 " mx_to=%" PRIu32,
                     p->stage_sess, p->stage_relay, plc_stage, p->sess_calls, p->relay_loops, p->tx_short, p->mx_timeouts);
        }
        ESP_LOGI(TAG, "%s", stat);
        if (stall_count && esp_timer_get_time() > 600LL * 1000000) /* 10 min without STALL */
            stall_count = 0;
        { /* stall guard (2026-12-02 hang): a stuck plc or relay task must not leave the MINI-DIN dead */
            static uint32_t last_p, last_r;
            static unsigned still_p, still_r;
            uint32_t pp = plc_loops + p->sess_calls, rr = p->relay_loops;
            still_p = pp == last_p ? still_p + 1 : 0;
            still_r = rr == last_r && p->relay_running ? still_r + 1 : 0;
            last_p = pp;
            last_r = rr;
            if (still_p >= 9 || still_r >= 3) { /* 90 s without plc progress, 30 s without relay */
                char m[160];
                stall_count++; /* survives the restart (RTC) */
                snprintf(m, sizeof m, "STALL plc=%u relay=%u stage=s%u/r%u/p%u task=%d link=%s n=%" PRIu32 ": %s",
                         still_p * 10, still_r * 10, p->stage_sess, p->stage_relay, plc_stage,
                         plc_handle ? (int)eTaskGetState(plc_handle) : -1, st.link, stall_count,
                         image_pending() ? "restart = ROLLBACK to the previous image" : "restart");
                ESP_LOGE(TAG, "%s", m);
                pub("log", m, false);
                vTaskDelay(pdMS_TO_TICKS(3000));
                esp_restart();
            }
        }
        if (rename_pending) { /* cmd/station: publishes queued 10 s ago; the new name loads at boot */
            if (!safe_mode && fast_boots > 1)
                fast_boots = 1; /* a commanded restart is not a failure */
            esp_mqtt_client_stop(mqtt);
            esp_restart();
        }
        if (tick % 6 == 0) {
            pub("log", stat, false);
            {
                static char hl[400];
                heap_line(hl, sizeof hl);
                ESP_LOGI(TAG, "%s", hl);
                pub("log", hl, false);
            }
            static char lb[640];
            lb[0] = '{';
            links_status(lb + 1, sizeof lb - 2);
            strcat(lb, "}");
            pub("links/state", lb, false);
            static char nbj[900];
            links_neighbors(nbj, sizeof nbj);
            pub("links/neighbors", nbj, false); /* no stale map after a node is gone */
        }
        log_flush();
        vTaskDelay(pdMS_TO_TICKS(10000));
    }
}

void node_start(bool pins_ok)
{
    if (fast_boot_magic != FAST_BOOT_MAGIC || esp_reset_reason() == ESP_RST_POWERON) {
        fast_boot_magic = FAST_BOOT_MAGIC;
        fast_boots = 0;
    }
    fast_boots++; /* cleared when the boot becomes healthy (ota_task) */
    safe_mode = fast_boots > FAST_BOOT_MAX;
    if (stall_magic != STALL_MAGIC || esp_reset_reason() != ESP_RST_SW) {
        stall_magic = STALL_MAGIC;
        stall_count = 0;
    }
    if (stall_count >= STALL_MAX && plc_port_set_bridge(false))
        ESP_LOGE(TAG, "STALL x%" PRIu32 ": relay D2->D3 off until power-on or cmd/bridge ON", stall_count);
    g_pins_ok = pins_ok; /* before any task: the OTA self-test reads it */
    log_orig = esp_log_set_vprintf(log_hook);
    lock = xSemaphoreCreateMutex();
    rel_lock = xSemaphoreCreateMutex();
    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        if (CONFIG_FX3U_WRITE_ENABLE) {
            /* never erase silently: the D17 marker and last_seq live here */
            ESP_LOGE(TAG, "state NVS unusable (%s): install/recover blocked, erase by hand", esp_err_to_name(e));
            nvs_state_broken = true;
        } else {
            ESP_LOGW(TAG, "state NVS erased (%s); RX-only build has no D17 state", esp_err_to_name(e));
            nvs_flash_erase();
            nvs_flash_init();
        }
    }
    load_config();
    state_load();
    if (ps.marker)
        ESP_LOGE(TAG, "D17 marker present: PLC may need repair; no automatic STOP/RUN");
    size_t region = cfg.layout == FXM_LAYOUT_16K ? FX_REGION_16K : FX_REGION_LEGACY;
    img_a = malloc(region); /* 2026-12-03: img_b/img_c/rx_buf only while used (16k memory budget) */
    img_a_size = region;
    release_buf = malloc(FXM_MAX_PAYLOAD);
    if (!img_a || !release_buf) {
        ESP_LOGE(TAG, "out of memory for image buffers: restart");
        vTaskDelay(pdMS_TO_TICKS(1000));
        esp_restart();
    }
    fx_transport_t t;
    plc_port_transport(&t);
    fx_session_init(&sess, &t, CONFIG_FX3U_WRITE_ENABLE);
#if CONFIG_FX3U_MAILBOX
    { /* Phase L: link writes (filter fx_frame_box), own copy slot excluded */
        int idx = fl_station_index(cfg.station);
        sess.link_me = idx < 0 ? -2 : idx; /* no station index = no link writes */
    }
#endif
    { /* D27: 115200 pair learned earlier from GX on this CPU */
        nvs_handle_t h;
        size_t n = 8;
        if (nvs_open("fxstate", NVS_READONLY, &h) == ESP_OK) {
            sess.baud_learned_set = nvs_get_blob(h, "baud_pair", sess.baud_learned, &n) == ESP_OK && n == 8;
            nvs_close(h);
        }
    }
    xTaskCreate(heapwatch_task, "heapwatch", 2048, NULL, 4, NULL);
    HEAP_PHASE("net");
    start_network();
    xTaskCreate(plc_task, "plc", 8192, (void *)(intptr_t)pins_ok, 5, &plc_handle);
    xTaskCreate(button_task, "button", 4096, NULL, 3, NULL); /* publish_state on this stack */
#if CONFIG_FX3U_MAILBOX
    xTaskCreate(avail_task, "avail", 4096, NULL, 2, NULL);
    xTaskCreate(net_task, "netdeploy", 8192, NULL, 5, NULL); /* TLS-PSK server (mbedTLS) */
#endif
    xTaskCreate(heartbeat_task, "heartbeat", 5120, NULL, 2, NULL); /* publishes to MQTT */
    if (esp_ota_get_last_invalid_partition()) /* tell HA that the last update rolled back */
        st.fw_status = "ostatnia aktualizacja wycofana (rollback)";
    xTaskCreate(ota_task, "ota", 6144, NULL, 3, NULL);
}
