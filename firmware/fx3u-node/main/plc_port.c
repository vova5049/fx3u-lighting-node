#include "plc_port.h"

#include <string.h>

#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "fxbridge.h"
#include "fxsniff.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "soc/gpio_reg.h"
#include "soc/soc.h"

static const char *TAG = "plc_port";
static plc_port_stats_t stats = {.baud = 9600};
static fxsniff_t sniff;

/* D27 relay state. `bridge_on` and the fxbridge times are written by the relay task and read by
 * the session task (32-bit loads; `seen` only goes false -> true). */
static fxbridge_t br;
static volatile bool bridge_on;
static SemaphoreHandle_t tx_mx; /* one writer of D3 at a time; also guards speed changes */
static SemaphoreHandle_t rx_mx; /* one reader of D1 at a time */
static uint32_t sess_baud = 9600; /* speed the own session set last (restored after a foreign session) */
static uint8_t learned[8];
static volatile bool learned_new; /* written with release / read with acquire */
static volatile bool relay_pending; /* tap bytes read, not yet marked in fxbridge */
/* 2026-12-02 hang: the relay holds the UART0 driver rx mutex almost all the time (blocking read at
 * priority 10); another task calling uart_flush_input(UART_TAP) starves forever. With the relay on,
 * only the relay flushes the tap; other tasks ask with this flag. */
static volatile bool tap_flush_req;
#define MX_WAIT_MS 500u /* the session waits this long for tx_mx/rx_mx, then FX_ERR_IO */
static TaskHandle_t relay_handle;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
#if CONFIG_FX3U_TX_WIRED
static void relay_task(void *arg);
#endif

static void keep(uint8_t *dst, uint8_t *n, const uint8_t *b, int k)
{
    for (int i = 0; i < k; i++) {
        if (*n >= 16) { /* never past the end, even after a race */
            memmove(dst, dst + 1, 15);
            (*n)--;
        }
        dst[(*n)++] = b[i];
    }
}

#define UART_RESP UART_NUM_1
#define UART_TAP UART_NUM_0

#if !CONFIG_FX3U_TX_WIRED && CONFIG_FX3U_WRITE_ENABLE
#error "CONFIG_FX3U_WRITE_ENABLE requires CONFIG_FX3U_TX_WIRED"
#endif

uint32_t plc_port_enable_reg(void) { return REG_READ(GPIO_ENABLE_REG); }

static void rx_pin_floating(int gpio)
{
    gpio_pullup_dis(gpio);   /* podlaczenie.md §1: no pull-up on the taps */
    gpio_pulldown_dis(gpio);
}

static bool uart_rx_only(uart_port_t port, int rx_gpio, int tx_gpio)
{
    const uart_config_t cfg = {
        .baud_rate = 9600,
        .data_bits = UART_DATA_7_BITS,
        .parity = UART_PARITY_EVEN,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    if (uart_driver_install(port, 2048, 0, 0, NULL, 0) != ESP_OK)
        return false;
    if (uart_param_config(port, &cfg) != ESP_OK)
        return false;
    if (uart_set_pin(port, tx_gpio, rx_gpio, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) != ESP_OK)
        return false;
    rx_pin_floating(rx_gpio);
    return true;
}

bool plc_port_init(void)
{
    /* Wiring option (cmd/pins): read before the UARTs start. Both pins are inputs either way. */
    uint8_t swap = 0, bridge = 0;
    nvs_handle_t h;
    if (nvs_flash_init() == ESP_OK && nvs_open("fxstate", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "pin_swap", &swap);
        nvs_get_u8(h, "bridge", &bridge);
        nvs_close(h);
    }
    stats.pin_swap = swap == 1;
    stats.gpio_resp = stats.pin_swap ? PLC_GPIO_RXTAP : PLC_GPIO_RESP;
    stats.gpio_tap = stats.pin_swap ? PLC_GPIO_RESP : PLC_GPIO_RXTAP;
#if CONFIG_FX3U_TX_WIRED
    /* D15: from the first moment an input with pull-up, then the UART drives it idle high. */
    gpio_reset_pin(PLC_GPIO_TX);
    gpio_set_direction(PLC_GPIO_TX, GPIO_MODE_INPUT);
    gpio_pullup_en(PLC_GPIO_TX);
    bool ok = uart_rx_only(UART_RESP, stats.gpio_resp, PLC_GPIO_TX);
#else
    /* No TX wire in iteration 1: GPIO21 stays an input with pull-up, never an output. */
    gpio_reset_pin(PLC_GPIO_TX);
    gpio_set_direction(PLC_GPIO_TX, GPIO_MODE_INPUT);
    gpio_pullup_en(PLC_GPIO_TX);
    bool ok = uart_rx_only(UART_RESP, stats.gpio_resp, UART_PIN_NO_CHANGE);
#endif
    /* UART0: RX tap only. U0TXD is detached from GPIO16 (ROM/bootloader logs end here). */
    ok = ok && uart_rx_only(UART_TAP, stats.gpio_tap, UART_PIN_NO_CHANGE);
    gpio_reset_pin(PLC_GPIO_U0TXD);
    gpio_set_direction(PLC_GPIO_U0TXD, GPIO_MODE_INPUT);

    uint32_t en = plc_port_enable_reg();
    uint32_t forbidden = (1u << PLC_GPIO_RESP) | (1u << PLC_GPIO_RXTAP) | (1u << PLC_GPIO_U0TXD);
#if !CONFIG_FX3U_TX_WIRED
    forbidden |= 1u << PLC_GPIO_TX;
#endif
    stats.pins_ok = ok && !(en & forbidden);
    ESP_LOGI(TAG, "GPIO_ENABLE_REG=0x%08lx forbidden=0x%08lx uart=%d -> pins %s", (unsigned long)en,
             (unsigned long)forbidden, ok, stats.pins_ok ? "OK" : "FAIL");
#if CONFIG_FX3U_TX_WIRED
    if (stats.pins_ok) {
        /* D27: bytes reach the driver after 2 idle symbols or 8 bytes (default: 10 / 120) */
        uart_set_rx_timeout(UART_TAP, 2);
        uart_set_rx_full_threshold(UART_TAP, 8);
        uart_set_rx_timeout(UART_RESP, 2);
        uart_set_rx_full_threshold(UART_RESP, 8);
        fxb_init(&br);
        tx_mx = xSemaphoreCreateMutex();
        rx_mx = xSemaphoreCreateMutex();
        if (tx_mx && rx_mx && xTaskCreate(relay_task, "relay", 3072, NULL, 10, &relay_handle) == pdPASS) {
            stats.relay_running = true; /* the stall guard watches only a started relay */
            plc_port_set_bridge(bridge == 1);
        }
        else
            ESP_LOGE(TAG, "relay task not started"); /* bridge_on stays false: session as before */
    }
#else
    (void)bridge;
#endif
    return stats.pins_ok;
}

const plc_port_stats_t *plc_port_stats(void) { return &stats; }

static size_t tap_pending(void)
{
    size_t n = 0;
    uart_get_buffered_data_len(UART_TAP, &n);
    return n;
}

static void tap_drain(void)
{
    if (bridge_on)
        return; /* D27: the relay task owns the tap */
    uint8_t junk[64];
    int k;
    while ((k = uart_read_bytes(UART_TAP, junk, sizeof junk, 0)) > 0) {
        stats.rxtap_bytes += (uint32_t)k;
        keep(stats.last_tap, &stats.n_tap, junk, k);
    }
}

/* D11(b): any byte on the CPU line during our session. D27: with the relay on, a byte relayed in
 * the last FXB_HOLD_MS (the relay task consumes the tap, so tap_pending() is always empty). */
static bool foreign_now(void)
{
    bool f = bridge_on ? fxb_active(&br, now_ms()) : tap_pending() > 0;
    if (f)
        stats.foreign_events++;
    return f;
}

/* D3 write with a time limit: bytes go straight into the TX FIFO (tx_buffer_size 0). uart_tx_chars
 * waits only for the driver tx mutex (also held by uart_wait_tx_done, max 2 s).
 * [HIP] uart_write_bytes could wait without a limit; the 2026-12-02 hang was rx_mux starvation. */
static int tx_bounded(const uint8_t *b, size_t n, uint32_t ms)
{
    int64_t end = esp_timer_get_time() + (int64_t)ms * 1000;
    size_t off = 0;
    while (off < n) {
        int w = uart_tx_chars(UART_RESP, (const char *)b + off, (uint32_t)(n - off));
        if (w > 0)
            off += (size_t)w;
        else if (esp_timer_get_time() > end) {
            stats.tx_short++;
            break;
        } else
            vTaskDelay(1);
    }
    return (int)off;
}

/* ---- fxcore transport ---- */
static int t_write(void *c, const uint8_t *b, size_t n)
{
    (void)c;
#if CONFIG_FX3U_TX_WIRED
    stats.sess_calls++;
    if (foreign_now())
        return -FX_ERR_FOREIGN;
    /* D27 [HIP]: a foreign byte that arrives now waits until this frame is out (no split frames) */
    stats.stage_sess = 11;
    /* a mutex the relay (prio 10) takes again at once must not stop the session forever */
    if (tx_mx && xSemaphoreTake(tx_mx, pdMS_TO_TICKS(MX_WAIT_MS)) != pdTRUE) {
        stats.mx_timeouts++;
        stats.stage_sess = 0;
        return -FX_ERR_IO;
    }
    if (bridge_on && (relay_pending || fxb_active(&br, now_ms()))) { /* GX started meanwhile */
        xSemaphoreGive(tx_mx);
        stats.foreign_events++;
        stats.stage_sess = 0;
        return -FX_ERR_FOREIGN;
    }
    stats.stage_sess = 12;
    int w = tx_bounded(b, n, 1000);
    stats.stage_sess = 13;
    uart_wait_tx_done(UART_RESP, pdMS_TO_TICKS(2000));
    if (tx_mx)
        xSemaphoreGive(tx_mx);
    stats.stage_sess = 0;
    return w;
#else
    (void)b;
    (void)n;
    return -FX_ERR_IO; /* no TX wire in this build */
#endif
}

static int t_read(void *c, uint8_t *b, size_t n, uint32_t timeout)
{
    (void)c;
    stats.sess_calls++;
    if (foreign_now())
        return -FX_ERR_FOREIGN;
    esp_task_wdt_reset(); /* a 115200 attempt can exceed the WDT period */
    /* D27: short slices with the relay on, so the relay gets D1 within ~20 ms of a foreign byte */
    uint32_t cap = bridge_on ? 20 : 200;
    uint32_t slice = timeout < cap ? timeout : cap;
    stats.stage_sess = 21;
    if (rx_mx && xSemaphoreTake(rx_mx, pdMS_TO_TICKS(MX_WAIT_MS)) != pdTRUE) {
        stats.mx_timeouts++;
        stats.stage_sess = 0;
        return -FX_ERR_IO;
    }
    stats.stage_sess = 22;
    int k = uart_read_bytes(UART_RESP, b, n, pdMS_TO_TICKS(slice ? slice : 1));
    stats.stage_sess = 0;
    if (k > 0) { /* counters of D1 only under rx_mx (the relay updates them too) */
        stats.resp_bytes += (uint32_t)k;
        keep(stats.last_resp, &stats.n_resp, b, k);
    }
    if (rx_mx)
        xSemaphoreGive(rx_mx);
    if (k < 0)
        return -FX_ERR_IO;
    return k;
}

static uint32_t t_now(void *c)
{
    (void)c;
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void t_sleep(void *c, uint32_t ms)
{
    (void)c;
    esp_task_wdt_reset();
    vTaskDelay(pdMS_TO_TICKS(ms ? ms : 1));
}

static void t_flush(void *c)
{
    (void)c;
    if (rx_mx && xSemaphoreTake(rx_mx, pdMS_TO_TICKS(MX_WAIT_MS)) != pdTRUE) {
        stats.mx_timeouts++;
        return;
    }
    uart_flush_input(UART_RESP);
    if (rx_mx)
        xSemaphoreGive(rx_mx);
}

/* D11(a): silence >= quiet_ms on the CPU line; give up after 10 s of traffic. */
static int set_both(uint32_t baud);
static int set_both_locked(uint32_t baud);

/* D27: the relay task watches the tap; wait for its silence. */
static int wait_quiet_bridge(uint32_t quiet_ms)
{
    uint32_t start = now_ms();
    for (;;) {
        esp_task_wdt_reset();
        stats.sess_calls++;
        uint32_t now = now_ms();
        if (fxb_quiet(&br, now, quiet_ms)) {
            /* decide under tx_mx (the relay calls fxb_tap under it): no GX byte in between */
            stats.stage_sess = 31;
            xSemaphoreTake(tx_mx, portMAX_DELAY);
            stats.stage_sess = 32;
            int r = 1;
            if (fxb_quiet(&br, now_ms(), quiet_ms)) {
                r = 0;
                if (stats.baud != sess_baud) { /* the relay followed GX: give the own speed back */
                    uart_wait_tx_done(UART_RESP, pdMS_TO_TICKS(200));
                    r = set_both(sess_baud) ? -1 : 0;
                }
            }
            xSemaphoreGive(tx_mx);
            stats.stage_sess = 0;
            if (r <= 0)
                return r ? -FX_ERR_IO : 0;
        }
        if (now - start >= 10000) {
            stats.foreign_events++;
            return -FX_ERR_FOREIGN;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

static int t_wait_quiet(void *c, uint32_t quiet_ms)
{
    (void)c;
    if (bridge_on)
        return wait_quiet_bridge(quiet_ms);
    int64_t start = esp_timer_get_time() / 1000, last = start;
    tap_drain();
    for (;;) {
        if (bridge_on) /* switched on meanwhile: the relay owns the tap from now */
            return wait_quiet_bridge(quiet_ms);
        uint8_t junk[64];
        int k = uart_read_bytes(UART_TAP, junk, sizeof junk, pdMS_TO_TICKS(100));
        esp_task_wdt_reset(); /* up to 10 s here; no-op if the task is not subscribed */
        int64_t now = esp_timer_get_time() / 1000;
        if (k > 0) {
            stats.rxtap_bytes += (uint32_t)k;
            keep(stats.last_tap, &stats.n_tap, junk, k);
            last = now;
        }
        if (now - last >= quiet_ms)
            return 0;
        if (now - start >= 10000) {
            stats.foreign_events++;
            return -FX_ERR_FOREIGN;
        }
    }
}

/* D23: both UARTs follow the link speed (the tap must decode a foreign master at the same speed). */
static int set_both(uint32_t baud)
{
    if (uart_set_baudrate(UART_RESP, baud) != ESP_OK || uart_set_baudrate(UART_TAP, baud) != ESP_OK)
        return -1;
    uart_flush_input(UART_RESP);
    stats.baud = baud; /* before the flag, with a fence */
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (bridge_on && xTaskGetCurrentTaskHandle() != relay_handle)
        __atomic_store_n(&tap_flush_req, true, __ATOMIC_SEQ_CST); /* the relay flushes before its next read */
    else
        uart_flush_input(UART_TAP);
    return 0;
}

/* Speed change while the other task may write D3: after the bytes in flight are out. */
static int set_both_locked(uint32_t baud)
{
    xSemaphoreTake(tx_mx, portMAX_DELAY);
    uart_wait_tx_done(UART_RESP, pdMS_TO_TICKS(200));
    int r = set_both(baud);
    xSemaphoreGive(tx_mx);
    return r;
}

static int t_set_baud(void *c, uint32_t baud)
{
    (void)c;
    int r = tx_mx ? set_both_locked(baud) : set_both(baud);
    if (!r)
        sess_baud = baud;
    return r;
}

void plc_port_transport(fx_transport_t *t)
{
    memset(t, 0, sizeof *t);
    t->write = t_write;
    t->read = t_read;
    t->now_ms = t_now;
    t->sleep_ms = t_sleep;
    t->flush_input = t_flush;
    t->wait_quiet = t_wait_quiet;
    t->set_baud = t_set_baud;
}

/* RX-only build: count bytes and follow the speed GX negotiates (D24). */
void plc_port_passive_poll(uint32_t wait_ms)
{
    static bool init;
    if (!init) {
        fxsniff_init(&sniff);
        init = true;
    }
    /* short slices on both lines keep the A5 (CPU line) before its ACK (response line) */
    uint8_t b[128];
    int64_t end = esp_timer_get_time() + (int64_t)wait_ms * 1000;
    do {
        uint32_t want = sniff.baud;
        int k = uart_read_bytes(UART_TAP, b, sizeof b, 0);
        if (k > 0) {
            stats.rxtap_bytes += (uint32_t)k;
            keep(stats.last_tap, &stats.n_tap, b, k);
            want = fxsniff_feed(&sniff, true, b, (size_t)k);
        }
        if (want == stats.baud) {
            k = uart_read_bytes(UART_RESP, b, sizeof b, pdMS_TO_TICKS(15));
            if (k > 0) {
                stats.resp_bytes += (uint32_t)k;
                keep(stats.last_resp, &stats.n_resp, b, k);
                want = fxsniff_feed(&sniff, false, b, (size_t)k);
            }
        }
        if (want != stats.baud) {
            set_both(want);
            stats.baud_switches = sniff.switches;
            ESP_LOGI(TAG, "tap speed -> %lu (A5 follows=%lu)", (unsigned long)want, (unsigned long)sniff.follows);
        }
    } while (esp_timer_get_time() < end);
}

/* ---- D27: relay D2 (tap) -> D3 (CPU) ---- */
#if CONFIG_FX3U_TX_WIRED
static void relay_speed(uint32_t want)
{
    if (want == stats.baud)
        return;
    if (set_both_locked(want)) /* D4: count only real changes */
        return;
    stats.fwd_toggles++;
    stats.fwd_follows = br.sniff.follows;
    ESP_LOGW(TAG, "relay speed -> %lu (A5 follows=%lu)", (unsigned long)want, (unsigned long)br.sniff.follows);
}

/* Reads D1 (non-blocking, or one byte up to wait_ack ticks) and feeds the follower and the pair
 * learner. take = how long to wait for rx_mx. */
static void relay_answers(TickType_t take, TickType_t wait_ack)
{
    if (xSemaphoreTake(rx_mx, take) != pdTRUE)
        return;
    uint8_t r[64];
    int n = uart_read_bytes(UART_RESP, r, wait_ack ? 1 : sizeof r, wait_ack);
    if (n > 0) { /* under rx_mx */
        stats.resp_bytes += (uint32_t)n;
        keep(stats.last_resp, &stats.n_resp, r, n);
    }
    xSemaphoreGive(rx_mx);
    if (n > 0) {
        uint8_t lp[8];
        uint32_t want = fxb_resp(&br, r, (size_t)n);
        if (fxb_take_learned(&br, lp) && !learned_new) {
            memcpy(learned, lp, 8);
            __atomic_store_n(&learned_new, true, __ATOMIC_RELEASE);
        }
        relay_speed(want);
    }
}

static void relay_task(void *arg)
{
    (void)arg;
    esp_task_wdt_add(NULL);
    uint8_t b[128];
    bool was_on = false;
    for (;;) {
        esp_task_wdt_reset();
        stats.relay_loops++;
        stats.stage_relay = 1;
        if (!bridge_on) {
            was_on = false;
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        if (tap_flush_req) {
            tap_flush_req = false;
            uart_flush_input(UART_TAP);
        }
        if (!was_on) { /* the session may still be in a 100 ms tap read without the relay */
            was_on = true;
            vTaskDelay(pdMS_TO_TICKS(150));
            uart_flush_input(UART_TAP); /* old bytes are not relayed */
            continue;
        }
        /* first byte: block up to 10 ms (wakes on the byte); then what is already there */
        uint32_t baud_rd = stats.baud;
        int k = uart_read_bytes(UART_TAP, b, 1, pdMS_TO_TICKS(10));
        if (k == 1) {
            relay_pending = true;
            int m = uart_read_bytes(UART_TAP, b + 1, sizeof b - 1, 0);
            if (m > 0)
                k += m;
            /* answers already in D1 are older than these bytes (e.g. the tail before A5) */
            stats.stage_relay = 2;
            if (fxb_active(&br, now_ms()))
                relay_answers(pdMS_TO_TICKS(30), 0);
            stats.stage_relay = 3;
            xSemaphoreTake(tx_mx, portMAX_DELAY);
            stats.stage_relay = 4;
            if (stats.baud != baud_rd) { /* decoded at the old speed: drop */
                relay_pending = false;
                xSemaphoreGive(tx_mx);
                stats.fwd_dropped += (uint32_t)k;
                continue;
            }
            uint32_t want = fxb_tap(&br, now_ms(), baud_rd, b, (size_t)k);
            relay_pending = false;
            int w = tx_bounded(b, (size_t)k, 200); /* unchanged, at the speed it was decoded */
            xSemaphoreGive(tx_mx);
            if (w < k)
                ESP_LOGW(TAG, "relay: %d of %d bytes to the CPU (time limit)", w, k);
            stats.rxtap_bytes += (uint32_t)k;
            stats.fwd_bytes += (uint32_t)(w > 0 ? w : 0);
            stats.fwd_bursts = br.bursts;
            keep(stats.last_tap, &stats.n_tap, b, k);
            uint8_t lp[8];
            if (fxb_take_learned(&br, lp) && !learned_new) { /* the plc task takes it */
                memcpy(learned, lp, 8);
                __atomic_store_n(&learned_new, true, __ATOMIC_RELEASE);
            }
            stats.stage_relay = 5;
            relay_speed(want);
        }
        stats.stage_relay = 6;
        /* PLC answers while the foreign master is active: counters and the 115200 follower.
         * After A5 the PLC ACK decides the speed; GX waits ~130 ms before the next byte. */
        if (fxb_active(&br, now_ms()))
            relay_answers(0, fxb_wait_ack(&br) ? pdMS_TO_TICKS(60) : 0);
    }
}
#endif

bool plc_port_set_bridge(bool on)
{
#if CONFIG_FX3U_TX_WIRED
    if (!tx_mx)
        return false;
    bridge_on = on; /* D1: fxbridge state and counters survive OFF -> ON */
    stats.bridge = on;
    ESP_LOGW(TAG, "relay D2 -> D3 %s", on ? "ON" : "OFF");
    return true;
#else
    (void)on;
    return false;
#endif
}

/* Network deploy (owner 2026-12-02): raw bytes between a LAN client and the CPU, at the current speed.
 * The caller stops the own session (service) and turns the MINI-DIN relay off first. */
int plc_port_net_write(const uint8_t *b, size_t n)
{
#if CONFIG_FX3U_TX_WIRED
    if (tx_mx && xSemaphoreTake(tx_mx, pdMS_TO_TICKS(MX_WAIT_MS)) != pdTRUE)
        return -1;
    int w = tx_bounded(b, n, 1000);
    uart_wait_tx_done(UART_RESP, pdMS_TO_TICKS(2000));
    if (tx_mx)
        xSemaphoreGive(tx_mx);
    return w;
#else
    (void)b;
    (void)n;
    return -1;
#endif
}

int plc_port_net_read(uint8_t *b, size_t n, uint32_t ms)
{
    if (rx_mx && xSemaphoreTake(rx_mx, pdMS_TO_TICKS(MX_WAIT_MS)) != pdTRUE)
        return -1;
    int k = uart_read_bytes(UART_RESP, b, n, pdMS_TO_TICKS(ms));
    if (k > 0)
        stats.resp_bytes += (uint32_t)k;
    if (rx_mx)
        xSemaphoreGive(rx_mx);
    return k;
}

bool plc_port_bridge_on(void) { return bridge_on; }

bool plc_port_take_learned(uint8_t out[8])
{
    if (!__atomic_load_n(&learned_new, __ATOMIC_ACQUIRE))
        return false;
    memcpy(out, learned, 8);
    __atomic_store_n(&learned_new, false, __ATOMIC_RELEASE);
    return true;
}

bool plc_port_foreign_recent(uint32_t ms)
{
    return bridge_on && !fxb_quiet(&br, now_ms(), ms);
}
