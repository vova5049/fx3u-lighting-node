#include "fxbridge.h"

#include <string.h>

#include "fxproto.h"

void fxb_init(fxbridge_t *z)
{
    memset(z, 0, sizeof *z);
    fxsniff_init(&z->sniff);
    z->hold_ms = FXB_HOLD_MS;
}

bool fxb_active(const fxbridge_t *z, uint32_t now_ms)
{
    return z->seen && (uint32_t)(now_ms - z->last_ms) < z->hold_ms;
}

bool fxb_quiet(const fxbridge_t *z, uint32_t now_ms, uint32_t quiet_ms)
{
    uint32_t q = quiet_ms > z->hold_ms ? quiet_ms : z->hold_ms;
    return !z->seen || (uint32_t)(now_ms - z->last_ms) >= q;
}

/* Collects STX..ETX+2 sum characters. Returns the body length when a frame with a valid sum is
 * complete (body = buf+1), else 0. */
static size_t frame_byte(uint8_t *buf, size_t cap, size_t *n, uint8_t c)
{
    if (c == 0x02) {
        buf[0] = c;
        *n = 1;
        return 0;
    }
    if (!*n)
        return 0;
    if (*n >= cap) {
        *n = 0;
        return 0;
    }
    buf[(*n)++] = c;
    if (*n < 4 || buf[*n - 3] != 0x03)
        return 0;
    size_t body = *n - 4;
    *n = 0;
    unsigned sum = 0;
    for (size_t i = 1; i <= body + 1; i++) /* body + ETX */
        sum += buf[i];
    static const char hx[] = "0123456789ABCDEF";
    if (buf[body + 2] != (uint8_t)hx[(sum >> 4) & 15] || buf[body + 3] != (uint8_t)hx[sum & 15])
        return 0;
    return body;
}

static bool hex_bytes(const uint8_t *p, uint8_t *out, size_t n)
{
    for (size_t i = 0; i < 2 * n; i++) {
        uint8_t c = p[i];
        int v = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (v < 0)
            return false;
        if (i & 1)
            out[i / 2] = (uint8_t)(out[i / 2] << 4 | v);
        else
            out[i / 2] = (uint8_t)v;
    }
    return true;
}

static void learn_tap(fxbridge_t *z, const uint8_t *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        size_t body = frame_byte(z->tf, sizeof z->tf, &z->tfn, b[i]);
        if (!body)
            continue;
        const uint8_t *f = z->tf + 1;
        uint8_t key[4];
        if (body == 9 && !memcmp(f, "E000EE804", 9)) {
            z->want_guard = true;
            z->guard_ok = false;
        } else if (body == 17 && !memcmp(f, "E100EEC04", 9) && z->guard_ok && hex_bytes(f + 9, key, 4)) {
            memcpy(z->cand, z->guard, 4); /* confirmed only by A5 + ACK (fxb_resp) */
            memcpy(z->cand + 4, key, 4);
            z->cand_ok = true;
            z->want_guard = z->guard_ok = false;
        } else {
            z->want_guard = z->guard_ok = false;
        }
    }
}

static void learn_resp(fxbridge_t *z, const uint8_t *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        size_t body = frame_byte(z->rf, sizeof z->rf, &z->rfn, b[i]);
        if (!body || !z->want_guard)
            continue;
        z->want_guard = false;
        z->guard_ok = body == 8 && hex_bytes(z->rf + 1, z->guard, 4);
    }
}

bool fxb_take_learned(fxbridge_t *z, uint8_t out[8])
{
    if (!z->learned)
        return false;
    z->learned = false;
    memcpy(out, z->pair, 8);
    return true;
}

uint32_t fxb_tap(fxbridge_t *z, uint32_t now_ms, uint32_t cur_baud, const uint8_t *b, size_t n)
{
    if (!n)
        return z->sniff.baud;
    uint32_t gap = (uint32_t)(now_ms - z->last_ms);
    if (!z->seen || gap >= FXB_HOLD_MS) {
        /* new burst: speed = UARTs now (the own session may have changed it), normal
         * junk limit; the long GX priority ends only after its own silence */
        uint32_t sw = z->sniff.switches, fo = z->sniff.follows;
        fxsniff_init(&z->sniff);
        z->sniff.baud = cur_baud;
        z->sniff.switches = sw;
        z->sniff.follows = fo;
        if (!z->seen || gap >= z->hold_ms)
            z->hold_ms = FXB_HOLD_MS;
        z->want_guard = z->guard_ok = z->cand_ok = false;
        z->tfn = z->rfn = 0;
        z->bursts++;
    }
    z->seen = true;
    z->last_ms = now_ms;
    z->fwd += (uint32_t)n;
    learn_tap(z, b, n);
    return fxsniff_feed(&z->sniff, true, b, n);
}

uint32_t fxb_resp(fxbridge_t *z, const uint8_t *b, size_t n)
{
    learn_resp(z, b, n);
    uint32_t fo = z->sniff.follows;
    uint32_t want = fxsniff_feed(&z->sniff, false, b, n);
    if (z->sniff.follows != fo) { /* A5 + ACK: speed confirmed by the PLC */
        z->hold_ms = FXB_HOLD_GX_MS;
        z->sniff.bad_limit = FXB_BAD_CONFIRMED;
        if (z->cand_ok && memcmp(z->cand, z->pair, 8)) { /* the PLC accepted the pair */
            memcpy(z->pair, z->cand, 8);
            z->learned = true;
        }
        z->cand_ok = false;
    }
    return want;
}

bool fxb_wait_ack(const fxbridge_t *z)
{
    return z->sniff.a5_seen && z->sniff.baud == FX_BAUD_LOW;
}
