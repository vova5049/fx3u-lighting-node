/* Shared virtual M space between PLCs over ESP-NOW. Core logic in components/fxcore/fxlinks.c (host tested). Here: radio, signed table, the
 * PLC step (called by the plc task, or by a model task in the prototype), statistics. */
#include "links.h"

#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_log.h"
#include "esp_now.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static void tsnap_update(void);
#include "fxlinks.h"
#include "fxmanifest.h"
#include "fxproto.h"
#include "nvs.h"

#ifdef CONFIG_FX3U_PROTO
#define CONFIG_FX3U_PROTO_ENABLED 1
#else
#define CONFIG_FX3U_PROTO_ENABLED 0
#endif

static const char *TAG = "links";

#define MAX_LINKS 64
#define TABLE_MAX 6144
static fl_link_t table[MAX_LINKS];
static int n_links;
static uint32_t table_ver;
static uint8_t key[FL_KEY_LEN];
static const uint8_t *pubkey;
/* separate table key (HA editor fx3u_links); the release key still works for the laptop tool */
extern const uint8_t links_pub_start[] asm("_binary_links_pub_bin_start");
extern const uint8_t links_pub_end[] asm("_binary_links_pub_bin_end");
static fl_node_t node;
static SemaphoreHandle_t mu;
static QueueHandle_t rxq, evq;
static bool started;
static uint32_t n_rx_bad, n_rxq_full, n_evq_full;

typedef struct {
    uint8_t b[FL_FRAME_LEN];
    uint32_t at;
    int8_t rssi;
    uint8_t mac[6];
} rxmsg_t;

/* Neighbour map for HA: every station heard with a valid HMAC, its MAC, signal and age. */
#define NB_MAX 8
typedef struct {
    char st[FL_STATION_LEN + 1];
    uint8_t mac[6];
    int8_t rssi, rssi_min, rssi_max;
    uint32_t last_ms, n;
} nb_t;
static nb_t nb[NB_MAX];
static uint32_t vreq_pend[FL_TYPES]; /* virtual lamp toggles waiting for D88..D95 to be free */
static uint32_t n_vreq, n_vreq_old, vreq_at; /* time of the oldest pending toggle */

static void nb_note(const char *st, const rxmsg_t *m)
{
    int free_i = -1;
    for (int i = 0; i < NB_MAX; i++) {
        if (nb[i].n && !strcmp(nb[i].st, st)) {
            nb_t *x = &nb[i];
            x->rssi = m->rssi;
            if (m->rssi < x->rssi_min)
                x->rssi_min = m->rssi;
            if (m->rssi > x->rssi_max)
                x->rssi_max = m->rssi;
            memcpy(x->mac, m->mac, 6);
            x->last_ms = m->at;
            x->n++;
            return;
        }
        if (!nb[i].n && free_i < 0)
            free_i = i;
    }
    if (free_i < 0)
        return;
    nb_t *x = &nb[free_i];
    snprintf(x->st, sizeof x->st, "%s", st);
    memcpy(x->mac, m->mac, 6);
    x->rssi = x->rssi_min = x->rssi_max = m->rssi;
    x->last_ms = m->at;
    x->n = 1;
}
enum { EV_CLICK, EV_ZONE, EV_VBIT };
typedef struct {
    uint8_t kind, a, b;
    uint32_t at;
} evmsg_t;
static uint32_t n_ev_old;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

/* ---------------- prototype PLC model (FX3U_PROTO): the v3.1 program, 9600 timing ---------------- */
static struct {
    uint16_t d[128];
    uint32_t zones;
} model;

static void model_scan(void)
{
    uint32_t on = model.d[36] | (uint32_t)model.d[37] << 16, off = model.d[38] | (uint32_t)model.d[39] << 16;
    if (on || off) {
        model.d[40]++;
        model.zones = (model.zones | on) & ~off;
        model.d[36] = model.d[37] = model.d[38] = model.d[39] = 0;
    }
    model.d[32] = (uint16_t)model.zones;
    model.d[33] = (uint16_t)(model.zones >> 16);
    model.d[34] = 1;
    model.d[35] = FL_SIGNATURE;
}
static int m_read(void *c, uint16_t d, uint16_t *w, uint8_t n)
{
    (void)c;
    vTaskDelay(pdMS_TO_TICKS(50)); /* 17 words at 9600 */
    model_scan();
    for (int i = 0; i < n; i++)
        w[i] = model.d[d + i];
    return 0;
}
static int m_write(void *c, uint16_t d, const uint16_t *w, uint8_t n)
{
    (void)c;
    if (!fl_write_allowed(-1, d, n))
        return -1;
    vTaskDelay(pdMS_TO_TICKS(25));
    for (int i = 0; i < n; i++)
        model.d[d + i] = w[i];
    model_scan();
    return 0;
}
static const fl_plc_t model_port = {NULL, m_read, m_write};

static void model_click(uint8_t input, uint8_t type) /* the PLC toggles its own virtual bit */
{
    unsigned i = 24 + 2 * (type - 1u) + (input >= 16);
    model.d[i] ^= (uint16_t)(1u << (input % 16));
}

/* ---------------- table: "FXL1" ver u32, sig64 over SHA-256(magic+ver+json), json ---------------- */
static int click_code(const char *s)
{
    static const char *n[] = {"single", "double", "triple", "long"};
    for (int i = 0; i < 4; i++)
        if (!strcmp(s, n[i]))
            return i + 1;
    return 0;
}
static int action_code(const char *s)
{
    static const char *n[] = {"follow", "toggle", "on", "off"};
    for (int i = 0; i < 4; i++)
        if (!strcmp(s, n[i]))
            return i + 1;
    return 0;
}

/* JSON v3 adds the own station rows for the PLC interpreter
 * "station": "plc2", "plc": [[type 1..4, in, mask, action 0..3, ref], ...]; *np = -1 = no "plc" key. */
static const char *parse_plc(cJSON *root, fl_prow_t *pr, int *np)
{
    /* exact key names, like the Python tools */
    cJSON *st = cJSON_GetObjectItemCaseSensitive(root, "station"), *arr = cJSON_GetObjectItemCaseSensitive(root, "plc"), *it;
    *np = -1;
    if (!st && !arr)
        return NULL;
    if (!cJSON_IsString(st) || strcmp(st->valuestring, node.me) || !cJSON_IsArray(arr))
        return "station"; /* a table for another station is never written to this PLC */
    int k = 0;
    cJSON_ArrayForEach(it, arr)
    {
        if (k >= FL_PROWS || !cJSON_IsArray(it) || cJSON_GetArraySize(it) != 5)
            return "plc_row";
        double v[5];
        for (int i = 0; i < 5; i++) {
            cJSON *x = cJSON_GetArrayItem(it, i);
            if (!cJSON_IsNumber(x) || x->valuedouble < 0 || x->valuedouble > (double)FL_ZMASK ||
                x->valuedouble != (double)(uint32_t)x->valuedouble)
                return "plc_row";
            v[i] = x->valuedouble;
        }
        if (v[0] > 4 || v[1] > 23 || v[3] > 3 || v[4] > 23)
            return "plc_row";
        fl_prow_t *r = &pr[k];
        r->type = (uint8_t)v[0];
        r->input = (uint8_t)v[1];
        r->mask = (uint32_t)v[2];
        r->action = (uint8_t)v[3];
        r->ref = (uint8_t)v[4];
        const char *e = fl_prow_check(r);
        if (e)
            return e;
        for (int j = 0; j < k; j++)
            if (pr[j].type == r->type && pr[j].input == r->input)
                return "plc_dup";
        k++;
    }
    *np = k;
    return NULL;
}

/* JSON v2: {"links":[{"src","type","in","dst","zone","action"}]} */
static const char *parse_table(const char *json, size_t len, fl_link_t *out, int *n, fl_prow_t *pr, int *np)
{
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (!root)
        return "json";
    const char *err = NULL;
    cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, "links"), *it;
    *n = 0;
    if (!cJSON_IsArray(arr)) {
        err = "links";
        goto out;
    }
    cJSON_ArrayForEach(it, arr)
    {
        if (*n >= MAX_LINKS) {
            err = "too_many";
            goto out;
        }
        cJSON *src = cJSON_GetObjectItemCaseSensitive(it, "src"), *dst = cJSON_GetObjectItemCaseSensitive(it, "dst");
        cJSON *in = cJSON_GetObjectItemCaseSensitive(it, "in"), *zone = cJSON_GetObjectItemCaseSensitive(it, "zone");
        cJSON *type = cJSON_GetObjectItemCaseSensitive(it, "type"), *act = cJSON_GetObjectItemCaseSensitive(it, "action");
        if (!cJSON_IsString(src) || !cJSON_IsString(dst) || !cJSON_IsNumber(in) || !cJSON_IsNumber(zone) ||
            !cJSON_IsString(type) || !cJSON_IsString(act) || strlen(src->valuestring) > FL_STATION_LEN ||
            strlen(dst->valuestring) > FL_STATION_LEN || in->valueint < 0 || in->valueint > 23 ||
            zone->valueint < 0 || zone->valueint > 23) {
            err = "row";
            goto out;
        }
        fl_link_t *l = &out[*n];
        memset(l, 0, sizeof *l);
        strcpy(l->src, src->valuestring);
        strcpy(l->dst, dst->valuestring);
        l->input = (uint8_t)in->valueint;
        l->zone = (uint8_t)zone->valueint;
        l->type = (uint8_t)click_code(type->valuestring);
        l->action = (uint8_t)action_code(act->valuestring);
        if (fl_link_check(l)) {
            err = fl_link_check(l);
            goto out;
        }
        (*n)++;
    }
    err = parse_plc(root, pr, np);
out:
    cJSON_Delete(root);
    return err;
}

static const char *accept_table(const uint8_t *b, size_t n, bool from_nvs)
{
    if (n < 4 + 4 + 64 + 2 || n > TABLE_MAX || memcmp(b, "FXL1", 4))
        return "format";
    uint32_t ver = (uint32_t)b[4] | (uint32_t)b[5] << 8 | (uint32_t)b[6] << 16 | (uint32_t)b[7] << 24;
    if (!from_nvs && ver <= table_ver)
        return "old_ver";
    static uint8_t tmp[TABLE_MAX];
    memcpy(tmp, b, 8);
    memcpy(tmp + 8, b + 72, n - 72);
    uint8_t h[32];
    fx_sha256(tmp, 8 + (n - 72), h);
    bool by_links = links_pub_end - links_pub_start == 65 && !fx_ecdsa_p256_verify(links_pub_start, h, b + 8);
    if (!by_links && (!pubkey || fx_ecdsa_p256_verify(pubkey, h, b + 8)))
        return "signature";
    static fl_link_t nt[MAX_LINKS];
    static fl_prow_t pr[FL_PROWS];
    static uint16_t img[FL_TBL_WORDS];
    int nn, np;
    const char *e = parse_table((const char *)b + 72, n - 72, nt, &nn, pr, &np);
    if (e)
        return e;
    if (np >= 0)
        fl_tbl_image(pr, np, img);
    if (!from_nvs) { /* stored first, so a restart never brings back an older table */
        nvs_handle_t hh;
        bool ok = nvs_open("fxlinks", NVS_READWRITE, &hh) == ESP_OK;
        if (ok) {
            ok = nvs_set_blob(hh, "table", b, n) == ESP_OK && nvs_commit(hh) == ESP_OK;
            nvs_close(hh);
        }
        if (!ok)
            return "nvs";
    }
    xSemaphoreTake(mu, portMAX_DELAY);
    memcpy(table, nt, sizeof table);
    n_links = nn;
    table_ver = ver;
    if (np >= 0) /* no "plc" key = the node leaves the PLC table as it is */
        fl_node_set_table(&node, img, fl_ver16(ver));
    xSemaphoreGive(mu);
    ESP_LOGI(TAG, "table ver %lu: %d links", (unsigned long)ver, nn);
    return NULL;
}

const char *links_table_message(const uint8_t *b, size_t n)
{
    if (!mu)
        return "off";
    const char *e = accept_table(b, n, false);
    if (e && strcmp(e, "old_ver"))
        ESP_LOGW(TAG, "table refused: %s", e);
    return e ? e : "ok";
}

/* ---------------- NVS: own boot counter ---------------- */
static uint32_t boot_counter(void)
{
    nvs_handle_t h;
    uint32_t c = 0;
    if (nvs_open("fxlinks", NVS_READWRITE, &h) != ESP_OK)
        return 0;
    esp_err_t e = nvs_get_u32(h, "boot", &c);
    if (e != ESP_OK && e != ESP_ERR_NVS_NOT_FOUND)
        c = UINT32_MAX;
    c++;
    bool ok = c != 0 && nvs_set_u32(h, "boot", c) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok ? c : 0; /* 0 = not stored -> links stay off (fail-closed) */
}

/* ---------------- radio ---------------- */
static const uint8_t BCAST[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};

static void on_recv(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
    if (len != FL_FRAME_LEN)
        return;
    rxmsg_t m;
    memcpy(m.b, data, FL_FRAME_LEN);
    m.at = now_ms();
    m.rssi = (info && info->rx_ctrl) ? (int8_t)info->rx_ctrl->rssi : 0;
    if (info && info->src_addr)
        memcpy(m.mac, info->src_addr, 6);
    else
        memset(m.mac, 0, 6);
    if (xQueueSend(rxq, &m, 0) != pdTRUE)
        n_rxq_full++;
}

int links_plc_step(const fl_plc_t *port)
{
    if (!started)
        return -1;
    xSemaphoreTake(mu, portMAX_DELAY);
    rxmsg_t m;
    while (xQueueReceive(rxq, &m, 0) == pdTRUE) {
        fl_state_t f;
        if (!fl_decode(m.b, sizeof m.b, key, &f))
            n_rx_bad++;
        else {
            nb_note(f.src, &m);
            fl_node_rx(&node, &f, table, n_links, m.at, now_ms());
        }
    }
    evmsg_t e;
    while (xQueueReceive(evq, &e, 0) == pdTRUE) {
        if (now_ms() - e.at >= FL_AGE_MAX_MS) { /* no old HA command after a pause */
            n_ev_old++;
            continue;
        }
        if (e.kind == EV_ZONE)
            fl_node_zone(&node, e.a, e.b);
        else if (e.kind == EV_VBIT) {
            if (!(vreq_pend[0] | vreq_pend[1] | vreq_pend[2] | vreq_pend[3]))
                vreq_at = e.at;
            vreq_pend[e.b - 1] ^= 1u << e.a; /* two requests for one bit before a write cancel out */
        }
        else if (CONFIG_FX3U_PROTO_ENABLED)
            model_click(e.a, e.b);
    }
    int r = fl_node_step(&node, port ? port : &model_port, table, n_links, now_ms());
    tsnap_update();
    bool vpend = vreq_pend[0] | vreq_pend[1] | vreq_pend[2] | vreq_pend[3];
    if (vpend && (now_ms() - vreq_at >= FL_AGE_MAX_MS || node.plc != FL_PLC_OK || !(node.caps & FL_CAP_VLAMP))) {
        memset(vreq_pend, 0, sizeof vreq_pend); /* no late toggles after a STOP or a pause */
        n_vreq_old++;
        vpend = false;
    }
    if (port && vpend) {
        uint16_t cur[FL_WORDS], w[FL_WORDS];
        if (port->read_d(port->ctx, FL_D_VREQ, cur, FL_WORDS) == 0) {
            bool idle = true;
            for (int i = 0; i < (int)FL_WORDS; i++)
                idle = idle && cur[i] == 0;
            if (idle) { /* the PLC has taken the previous request */
                for (int t = 0; t < (int)FL_TYPES; t++) {
                    w[2 * t] = (uint16_t)vreq_pend[t];
                    w[2 * t + 1] = (uint16_t)(vreq_pend[t] >> 16);
                }
                bool done = port->write_d(port->ctx, FL_D_VREQ, w, FL_WORDS) == 0;
                if (!done && port->read_d(port->ctx, FL_D_VREQ, cur, FL_WORDS) == 0) {
                    /* ACK lost but the words arrived (or were already taken: all zero is
                     * ambiguous, so only an exact match counts) -> no second write = no double toggle */
                    done = !memcmp(cur, w, sizeof w);
                }
                if (done) {
                    memset(vreq_pend, 0, sizeof vreq_pend);
                    n_vreq++;
                }
            }
        }
    }
    fl_state_t f;
    if (fl_node_tx(&node, now_ms(), &f)) {
        uint8_t b[FL_FRAME_LEN];
        fl_encode(&f, key, b);
        esp_now_send(BCAST, b, sizeof b);
    }
    xSemaphoreGive(mu);
    return r;
}

/* table state copied under mu after every step; readers never wait for the UART */
static portMUX_TYPE tsnap_mux = portMUX_INITIALIZER_UNLOCKED;
static struct {
    int pst;            /* D621, -1 unknown or no table interpreter */
    unsigned plc_ver, want;
    uint32_t commits, n_pst;
    bool busy;          /* a table transaction runs (write, verify, commit, read-back) */
} tsnap = {-1, 0, 0, 0, 0, false};

static void tsnap_update(void) /* under mu */
{
    int v = (node.caps & FL_CAP_TABLE) && node.tbl_pstat != 0xFFFFu ? node.tbl_pstat : -1;
    taskENTER_CRITICAL(&tsnap_mux);
    tsnap.pst = v;
    tsnap.plc_ver = node.tbl_plc_ver;
    tsnap.want = node.tbl_have ? node.tbl_ver : 0u;
    tsnap.commits = node.n_tbl_commit;
    tsnap.n_pst = node.n_pst;
    tsnap.busy = node.tbl != FL_TBL_OK && node.tbl != FL_TBL_OFF && node.tbl != FL_TBL_FAIL &&
                 node.tbl != FL_TBL_CHECK;
    taskEXIT_CRITICAL(&tsnap_mux);
}

bool links_tbl_event(char *b, size_t n)
{
    static uint32_t commits, npst_at;
    static int pst = -2;
    static bool pend;
    if (!started)
        return false;
    taskENTER_CRITICAL(&tsnap_mux);
    __typeof__(tsnap) t = tsnap;
    taskEXIT_CRITICAL(&tsnap_mux);
    if (t.commits != commits) { /* report a commit only after a D621 read that follows it */
        commits = t.commits;
        pend = true;
        npst_at = t.n_pst;
    }
    if (pend) {
        if (t.n_pst == npst_at || t.plc_ver != t.want || t.pst < 0)
            return false;
        if (t.pst != 3 && t.n_pst - npst_at < 3) /* sum pass of the new table: wait a few reads */
            return false;
        pend = false;
        pst = t.pst;
        snprintf(b, n, "tabela PLC ver %u, D621=%d (zapis)", t.plc_ver, t.pst);
        return true;
    }
    bool ev = t.pst != pst && t.pst >= 0;
    if (ev)
        snprintf(b, n, "tabela PLC ver %u, D621=%d", t.plc_ver, t.pst);
    pst = t.pst;
    return ev;
}

bool links_tbl_busy(void)
{
    taskENTER_CRITICAL(&tsnap_mux);
    bool b = tsnap.busy;
    taskEXIT_CRITICAL(&tsnap_mux);
    return b;
}

int links_tbl_pstat(void)
{
    if (!started)
        return -1;
    taskENTER_CRITICAL(&tsnap_mux);
    int v = tsnap.pst;
    taskEXIT_CRITICAL(&tsnap_mux);
    return v;
}

bool links_program_ok(void)
{
    if (!started)
        return false;
    xSemaphoreTake(mu, portMAX_DELAY);
    bool ok = node.plc == FL_PLC_OK;
    xSemaphoreGive(mu);
    return ok;
}

bool links_clock_ok(void)
{
    if (!started)
        return false;
    xSemaphoreTake(mu, portMAX_DELAY);
    bool ok = node.plc == FL_PLC_OK && (node.caps & FL_CAP_CLOCK);
    xSemaphoreGive(mu);
    return ok;
}

bool links_own(uint32_t mask[FL_TYPES])
{
    if (!started)
        return false;
    xSemaphoreTake(mu, portMAX_DELAY);
    bool ok = node.plc == FL_PLC_OK && node.own_base;
    for (int t = 0; t < (int)FL_TYPES; t++) /* D24..D31: 2 words per type, bit b = button b */
        mask[t] = ((uint32_t)node.own[2 * t] | (uint32_t)node.own[2 * t + 1] << 16) & FL_ZMASK;
    xSemaphoreGive(mu);
    return ok;
}

bool links_y(uint32_t *y)
{
    if (!started)
        return false;
    xSemaphoreTake(mu, portMAX_DELAY);
    bool ok = node.plc == FL_PLC_OK;
    *y = node.y;
    xSemaphoreGive(mu);
    return ok;
}

void links_session_lost(void)
{
    if (!started)
        return;
    xSemaphoreTake(mu, portMAX_DELAY);
    fl_node_session_lost(&node);
    tsnap_update();
    xSemaphoreGive(mu);
}

static void model_task(void *arg) /* prototype: the model PLC instead of the plc task */
{
    (void)arg;
    for (;;) {
        links_plc_step(NULL);
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

static bool push(uint8_t kind, uint8_t a, uint8_t b)
{
    if (!started)
        return false;
    evmsg_t e = {kind, a, b, now_ms()};
    if (xQueueSend(evq, &e, 0) != pdTRUE) {
        n_evq_full++;
        return false;
    }
    return true;
}

bool links_click(uint8_t input, uint8_t click)
{
    return input <= 23 && click >= 1 && click <= 4 && push(EV_CLICK, input, click);
}

bool links_zone(uint8_t zone, bool on) { return zone < FL_ZONES && push(EV_ZONE, zone, on); }
bool links_vbit(uint8_t type, uint8_t input)
{
    return type >= 1 && type <= FL_TYPES && input < FL_ZONES && push(EV_VBIT, input, type);
}

bool links_start(const char *station, const uint8_t link_key[FL_KEY_LEN], const uint8_t pub65[65])
{
    if (started || !station[0])
        return started;
    mu = xSemaphoreCreateMutex();
    rxq = xQueueCreate(16, sizeof(rxmsg_t));
    evq = xQueueCreate(16, sizeof(evmsg_t));
    memcpy(key, link_key, FL_KEY_LEN);
    pubkey = pub65;
    uint32_t boot = boot_counter();
    if (!boot) {
        ESP_LOGE(TAG, "boot counter not stored: links off");
        return false;
    }
    fl_node_init(&node, station, boot);
    nvs_handle_t h;
    static uint8_t buf[TABLE_MAX];
    size_t n = sizeof buf;
    if (nvs_open("fxlinks", NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_blob(h, "table", buf, &n) == ESP_OK)
            accept_table(buf, n, true);
        nvs_close(h);
    }
    esp_wifi_set_ps(WIFI_PS_NONE); /* ESP-NOW reception */
    if (esp_now_init() != ESP_OK)
        return false;
    esp_now_register_recv_cb(on_recv);
    esp_now_peer_info_t p = {0};
    memcpy(p.peer_addr, BCAST, 6);
    p.channel = 0; /* current channel = the AP channel */
    p.ifidx = WIFI_IF_STA;
    esp_now_add_peer(&p);
    started = true;
    if (CONFIG_FX3U_PROTO_ENABLED)
        xTaskCreate(model_task, "links", 6144, NULL, 5, NULL);
    ESP_LOGI(TAG, "vspace links on: station=%s idx=%d boot=%lu table ver %lu (%d links)", node.me, node.me_idx,
             (unsigned long)boot, (unsigned long)table_ver, n_links);
    return true;
}

int links_neighbors(char *b, size_t n)
{
    if (!started)
        return snprintf(b, n, "{\"nb\":[]}");
    xSemaphoreTake(mu, portMAX_DELAY);
    uint32_t now = now_ms();
    int k = snprintf(b, n, "{\"me\":\"%s\",\"nb\":[", node.me);
    bool first = true;
    for (int i = 0; i < NB_MAX && k < (int)n - 120; i++) {
        if (!nb[i].n)
            continue;
        const nb_t *x = &nb[i];
        k += snprintf(b + k, n - (size_t)k,
                      "%s{\"st\":\"%s\",\"mac\":\"%02x:%02x:%02x:%02x:%02x:%02x\",\"rssi\":%d,\"min\":%d,\"max\":%d,"
                      "\"age_s\":%lu,\"n\":%lu}",
                      first ? "" : ",", x->st, x->mac[0], x->mac[1], x->mac[2], x->mac[3], x->mac[4], x->mac[5], x->rssi,
                      x->rssi_min, x->rssi_max, (unsigned long)((now - x->last_ms) / 1000), (unsigned long)x->n);
        first = false;
    }
    k += snprintf(b + k, n - (size_t)k, "]}");
    xSemaphoreGive(mu);
    return k;
}

int links_status(char *b, size_t n)
{
    if (!started)
        return snprintf(b, n, "\"links\":null");
    static const char *ps[] = {"unknown", "ok", "no_program", "io"};
    xSemaphoreTake(mu, portMAX_DELAY);
    fl_node_t *d = &node;
    int k = snprintf(b, n,
                     "\"links\":{\"ver\":%lu,\"n\":%d,\"plc\":\"%s\",\"epoch\":%u,\"y\":%lu,\"tx\":%lu,\"rx\":%lu,"
                     "\"rx_old\":%lu,\"rx_base\":%lu,\"rx_stale\":%lu,\"rx_bad\":%lu,\"rxq_full\":%lu,\"evq_full\":%lu,\"ev_old\":%lu,"
                     "\"actions\":%lu,\"req_write\":%lu,\"req_ok\":%lu,\"req_retry\":%lu,\"req_lost\":%lu,"
                     "\"req_stuck\":%lu,\"copy\":%lu,\"io\":%lu,\"peer_full\":%lu,\"vreq\":%lu,\"vreq_old\":%lu,"
                     "\"tbl\":{\"st\":%d,\"want\":%u,\"plc\":%u,\"commit\":%lu,\"ok\":%lu,\"fail\":%lu,"
                     "\"repair\":%lu,\"pst\":%d}}",
                     (unsigned long)table_ver, n_links, ps[d->plc], d->epoch, (unsigned long)d->y,
                     (unsigned long)d->n_tx, (unsigned long)d->n_rx, (unsigned long)d->n_rx_old,
                     (unsigned long)d->n_rx_base, (unsigned long)d->n_rx_stale, (unsigned long)n_rx_bad,
                     (unsigned long)n_rxq_full, (unsigned long)n_evq_full, (unsigned long)n_ev_old, (unsigned long)d->n_actions,
                     (unsigned long)d->n_req_write, (unsigned long)d->n_req_ok, (unsigned long)d->n_req_retry,
                     (unsigned long)d->n_req_lost, (unsigned long)d->n_req_stuck, (unsigned long)d->n_copy,
                     (unsigned long)d->n_io, (unsigned long)d->n_peer_full, (unsigned long)n_vreq, (unsigned long)n_vreq_old,
                     (int)d->tbl, d->tbl_have ? d->tbl_ver : 0u, d->tbl_plc_ver, (unsigned long)d->n_tbl_commit,
                     (unsigned long)d->n_tbl_ok, (unsigned long)d->n_tbl_fail, (unsigned long)d->n_tbl_repair,
                     d->tbl_pstat == 0xFFFFu ? -1 : (int)d->tbl_pstat);
    xSemaphoreGive(mu);
    return k;
}
