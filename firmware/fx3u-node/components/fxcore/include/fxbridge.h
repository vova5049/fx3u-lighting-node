/* D27: transparent relay D2 -> D3 (MINI-DIN keeps working after the R -> CPU trace is cut).
 * Wiring: SC-09/GX -> HVD32 R -> D2 (tap) | cut | D3 (ESP TX) -> CPU RX; PLC answers go to
 * SC-09 directly and to D1. Every byte on the tap goes to the CPU unchanged, at the speed the
 * tap decodes. Pure C (host-tested); plc_port.c owns the UARTs and the task.
 *
 * Rules:
 *  - a foreign master has priority: while it was active in the last FXB_HOLD_MS the own session
 *    gets FX_ERR_FOREIGN and waits for silence (D11);
 *  - speed: the GX A5 frame + PLC ACK switch both UARTs to 115200 (fxsniff, D24); a new burst
 *    after silence starts at the speed the UARTs have then. */
#ifndef FXBRIDGE_H
#define FXBRIDGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "fxsniff.h"

#define FXB_HOLD_MS 2000u       /* = FX_QUIET_MS: the own session waits this long after a foreign byte */
#define FXB_HOLD_GX_MS 60000u   /* after A5 + ACK (a GX session at 115200) the own session waits longer [HIP] */
#define FXB_BAD_CONFIRMED 16u   /* junk bytes before a toggle once A5 + ACK confirmed the speed */

typedef struct {
    fxsniff_t sniff;
    uint32_t last_ms; /* time of the last foreign byte */
    bool seen;        /* at least one foreign byte since init */
    uint32_t fwd;     /* bytes relayed to the CPU */
    uint32_t bursts;  /* foreign sessions (byte after >= hold silence) */
    uint32_t hold_ms; /* FXB_HOLD_MS, or FXB_HOLD_GX_MS after A5 + ACK in this burst */
    /* D27: learn the 115200 pair from GX: read 0x0EE8 -> PLC answer, then GX writes 0x0EEC */
    uint8_t tf[24], rf[16]; /* frame accumulators (tap, answers); 0 = outside a frame */
    size_t tfn, rfn;
    bool want_guard, guard_ok, learned, cand_ok;
    uint8_t guard[4], pair[8], cand[8]; /* cand: seen, confirmed by the next A5 + ACK */
} fxbridge_t;

void fxb_init(fxbridge_t *z);
/* Foreign master active: a byte in the last hold_ms. */
bool fxb_active(const fxbridge_t *z, uint32_t now_ms);
/* Silence on the tap for at least max(quiet_ms, hold_ms) (true also when nothing was ever seen). */
bool fxb_quiet(const fxbridge_t *z, uint32_t now_ms, uint32_t quiet_ms);
/* Bytes from the tap (the caller relays them to the CPU unchanged). cur_baud = speed of the
 * UARTs now. Returns the speed both UARTs must use (changed = reconfigure). */
uint32_t fxb_tap(fxbridge_t *z, uint32_t now_ms, uint32_t cur_baud, const uint8_t *b, size_t n);
/* PLC answers seen on D1 while the foreign master is active. Returns the wanted speed. */
uint32_t fxb_resp(fxbridge_t *z, const uint8_t *b, size_t n);
/* The A5 frame went to the CPU: the next answer byte decides the speed; read it at once. */
bool fxb_wait_ack(const fxbridge_t *z);
/* D27: a new pair (0x0EE8 value, value GX wrote to 0x0EEC) seen with valid checksums. Returns true
 * once per pair and copies it to out. */
bool fxb_take_learned(fxbridge_t *z, uint8_t out[8]);

#endif
