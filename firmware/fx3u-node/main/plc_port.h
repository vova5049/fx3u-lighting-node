/* PLC programming-port pins and the fxcore transport (D11, D14, D15). */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "fxproto.h"
#include "sdkconfig.h"

/* Kconfig bools that are "n" are absent from sdkconfig.h; make them usable in expressions. */
#ifndef CONFIG_FX3U_TX_WIRED
#define CONFIG_FX3U_TX_WIRED 0
#endif
#ifndef CONFIG_FX3U_WRITE_ENABLE
#define CONFIG_FX3U_WRITE_ENABLE 0
#endif

#define PLC_GPIO_RESP 1   /* D1: RX of PLC answers (net D, HVD32 pin 3) -> UART1 RX */
#define PLC_GPIO_RXTAP 2  /* D2: RX of the line to the PLC CPU (net R, before the gate) -> UART0 RX */
#define PLC_GPIO_TX 21    /* D3: TX to 74LVC1G07, only with CONFIG_FX3U_TX_WIRED */
#define PLC_GPIO_U0TXD 16 /* default U0TXD (ROM log): kept detached */

typedef struct {
    uint32_t resp_bytes;    /* bytes seen on the PLC answer line */
    uint32_t rxtap_bytes;   /* bytes seen on the line to the CPU (another master) */
    uint32_t foreign_events;
    bool pins_ok;           /* GPIO_ENABLE_REG check passed */
    uint32_t baud;          /* current speed of both UARTs */
    uint32_t baud_switches; /* RX-only: speed changes made by the tap follower (D24) */
    uint8_t last_tap[16], last_resp[16]; /* last bytes per line, for remote diagnosis */
    uint8_t n_tap, n_resp;
    bool pin_swap;          /* NVS fxstate/pin_swap: D1 <-> D2 roles exchanged (wiring swapped) */
    uint8_t gpio_resp, gpio_tap;
    bool bridge;            /* D27: NVS fxstate/bridge: tap bytes relayed to the CPU through D3 */
    uint32_t fwd_bytes;     /* D27: bytes relayed */
    uint32_t fwd_bursts;    /* D27: foreign sessions relayed */
    uint32_t fwd_follows;   /* D27: 115200 switches followed (A5 + ACK) */
    uint32_t fwd_toggles;   /* D27: all speed changes made by the relay (incl. junk toggles) */
    uint32_t fwd_dropped;   /* D27: bytes decoded at a speed that changed before they went out */
    /* stall diagnosis (2026-12-02 hang): last step of each task and progress counters */
    volatile uint8_t stage_relay, stage_sess;
    volatile uint32_t relay_loops, sess_calls;
    uint32_t tx_short;      /* D3 writes cut by the time limit */
    uint32_t mx_timeouts;   /* session gave up waiting for tx_mx/rx_mx */
    bool relay_running;     /* relay task started */
} plc_port_stats_t;

/* Configures pins and UARTs. Returns false (and the node never talks to the PLC) when the
 * output-enable check fails. */
bool plc_port_init(void);
const plc_port_stats_t *plc_port_stats(void);
void plc_port_transport(fx_transport_t *t);
/* RX-only build: drain both channels into the counters (passive diagnostics). */
void plc_port_passive_poll(uint32_t wait_ms);
uint32_t plc_port_enable_reg(void);
/* D27: relay on/off at run time (the caller stores fxstate/bridge). Only with CONFIG_FX3U_TX_WIRED. */
bool plc_port_set_bridge(bool on);
/* D27: a foreign master sent a byte in the last `ms` (OTA refuses then: flash writes stall the relay). */
bool plc_port_foreign_recent(uint32_t ms);
/* D27: 115200 pair (0x0EE8 value + value GX wrote to 0x0EEC) learned from a relayed GX session.
 * true once per new pair. */
bool plc_port_take_learned(uint8_t out[8]);

/* Network deploy: raw bytes to/from the CPU at the current speed (own session stopped, relay off). */
int plc_port_net_write(const uint8_t *b, size_t n);
int plc_port_net_read(uint8_t *b, size_t n, uint32_t ms);
bool plc_port_bridge_on(void);
