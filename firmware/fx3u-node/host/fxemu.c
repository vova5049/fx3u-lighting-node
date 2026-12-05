#include "fxemu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BASE 0x1805Cu

fxemu_t *fxemu_new(void)
{
    fxemu_t *e = calloc(1, sizeof *e);
    e->run = true;
    e->pending = -1;
    e->transition_polls = 3;
    memset(e->prog, 0xFF, sizeof e->prog);
    e->dev[0x0E02] = 0xF7;
    e->dev[0x0E03] = 0x5E;
    static const uint8_t guard[4] = {0xE5, 0x33, 0x8A, 0x94}; /* GX traces, 0x0EE8 */
    memcpy(e->dev + 0x0EE8, guard, 4);
    e->baud = e->line_baud = 9600;
    return e;
}

void fxemu_set_line_baud(fxemu_t *e, uint32_t baud) { e->line_baud = baud; }

void fxemu_free(fxemu_t *e) { free(e); }
void fxemu_set_prog(fxemu_t *e, const uint8_t *p, size_t n) { memcpy(e->prog, p, n < EMU_PROG ? n : EMU_PROG); }
void fxemu_get_prog(const fxemu_t *e, uint8_t *p, size_t n) { memcpy(p, e->prog, n < EMU_PROG ? n : EMU_PROG); }
void fxemu_set_run(fxemu_t *e, bool run) { e->run = run; }
bool fxemu_get_run(const fxemu_t *e) { return e->run; }
void fxemu_set_transition_polls(fxemu_t *e, int polls) { e->transition_polls = polls; }
size_t fxemu_pending(const fxemu_t *e) { return e->outn - e->outpos; }

void fxemu_set_fault(fxemu_t *e, int fault, int value)
{
    if (fault > 0 && fault < EMU_F_COUNT)
        e->fault[fault] = value;
    if (fault == EMU_F_CPU_VERSION)
        e->dev[0x0E03] = value ? 0x5F : 0x5E;
    if (fault == EMU_F_BAUD_GUARD)
        e->dev[0x0EE8] = value ? 0xE4 : 0xE5;
}

/* layout.py: header word 1 is the CPU-maintained sum16 of the 32000 B program window. */
void fxemu_recompute_sum(fxemu_t *e)
{
    uint32_t s = 0;
    for (size_t i = 0; i < EMU_PROG; i += 2)
        s += e->prog[i] | (e->prog[i + 1] << 8);
    e->header[2] = (uint8_t)(s & 0xFF);
    e->header[3] = (uint8_t)((s >> 8) & 0xFF);
}

void fxemu_set_header(fxemu_t *e, const uint8_t *h)
{
    e->has_header = h != NULL;
    if (h) {
        memcpy(e->header, h, 92);
        fxemu_recompute_sum(e);
    }
}

static const char HEX[] = "0123456789ABCDEF";

static void put(fxemu_t *e, uint8_t b)
{
    if (e->outn < sizeof e->out)
        e->out[e->outn++] = b;
}

static void reply_data(fxemu_t *e, const uint8_t *d, size_t n, bool badsum)
{
    unsigned sum = 0;
    put(e, 0x02);
    for (size_t i = 0; i < n; i++) {
        uint8_t a = HEX[d[i] >> 4], b = HEX[d[i] & 15];
        put(e, a);
        put(e, b);
        sum += a + b;
    }
    put(e, 0x03);
    sum += 3;
    if (badsum)
        sum ^= 0x5A;
    put(e, HEX[(sum >> 4) & 15]);
    put(e, HEX[sum & 15]);
}

static void reply_text(fxemu_t *e, const char *t, bool badsum)
{
    unsigned sum = 0;
    put(e, 0x02);
    for (const char *p = t; *p; p++) {
        put(e, (uint8_t)*p);
        sum += (uint8_t)*p;
    }
    put(e, 0x03);
    sum += 3;
    if (badsum)
        sum ^= 0x5A;
    put(e, HEX[(sum >> 4) & 15]);
    put(e, HEX[sum & 15]);
}

static long hexn(const uint8_t *p, int n)
{
    long v = 0;
    for (int i = 0; i < n; i++) {
        int c = p[i];
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0)
            return -1;
        v = v * 16 + d;
    }
    return v;
}

static void transition_tick(fxemu_t *e)
{
    if (e->pending < 0)
        return;
    if (e->polls_left > 0) {
        e->polls_left--;
        return;
    }
    e->run = e->pending == 1;
    if (e->run && e->has_header)
        fxemu_recompute_sum(e);
    e->pending = -1;
}

static void handle(fxemu_t *e, const uint8_t *cmd, size_t n)
{
    int idx = e->exchange++;
    if (e->fault[EMU_F_SILENT_AT] && e->fault[EMU_F_SILENT_AT] - 1 == idx)
        return;
    if (e->fault[EMU_F_NAK_AT] && e->fault[EMU_F_NAK_AT] - 1 == idx) {
        put(e, 0x15);
        return;
    }
    bool bad = e->fault[EMU_F_BADSUM_AT] && e->fault[EMU_F_BADSUM_AT] - 1 == idx;
    if (e->badsum_armed && !(n >= 2 && cmd[0] == 'E' && (cmd[1] == '1' || cmd[1] == '7' || cmd[1] == '8'))) {
        bad = true;
        e->badsum_armed = 0;
    }
    if (n == 7 && cmd[0] == '0') {
        long a = hexn(cmd + 1, 4), c = hexn(cmd + 5, 2);
        if (a < 0 || c < 1 || a + c > 0x10000) {
            put(e, 0x15);
            return;
        }
        reply_data(e, e->dev + a, (size_t)c, bad);
        return;
    }
    if (n == 9 && cmd[0] == 'E' && cmd[1] == '0') {
        long a = hexn(cmd + 2, 5), c = hexn(cmd + 7, 2);
        if (a == 0x18000 && c == 92 && e->has_header) {
            reply_data(e, e->header, 92, bad);
            return;
        }
        if (a >= (long)BASE && c >= 1 && a + c <= (long)(BASE + EMU_PROG)) {
            reply_data(e, e->prog + (a - BASE), (size_t)c, bad);
            return;
        }
        if (a >= 0 && c >= 1 && a + c <= 0x10000) { /* E0 below 0x10000 = the same device map as '0' */
            reply_data(e, e->dev + a, (size_t)c, bad);
            return;
        }
        put(e, 0x15);
        return;
    }
    if (n >= 9 && cmd[0] == '1') { /* legacy device write (D words), accepted in RUN */
        long a = hexn(cmd + 1, 4), c = hexn(cmd + 5, 2);
        if (a < 0x1000 || c < 1 || a + c > 0x1100 || n != 7 + 2 * (size_t)c) {
            put(e, 0x15);
            return;
        }
        for (long i = 0; i < c; i++)
            e->dev[a + i] = (uint8_t)hexn(cmd + 7 + 2 * i, 2);
        put(e, 0x06);
        return;
    }
    if (n == 17 && memcmp(cmd, "E100EEC04", 9) == 0) { /* D23: special-register write as GX did it */
        for (int i = 0; i < 4; i++)
            e->dev[0x0EEC + i] = (uint8_t)hexn(cmd + 9 + 2 * i, 2);
        e->baud_frames++;
        put(e, 0x06);
        return;
    }
    if (n == 2 && memcmp(cmd, "A5", 2) == 0) {
        e->baud_frames++;
        put(e, 0x06);
        /* the CPU follows only with the right 0x0EEC value for its 0x0EE8 (GX function) */
        const uint8_t *g = e->dev + 0x0EE8, *k = e->dev + 0x0EEC;
        uint32_t x = (uint32_t)g[0] | (uint32_t)g[1] << 8 | (uint32_t)g[2] << 16 | (uint32_t)g[3] << 24;
        uint32_t u = ((x << 18) | (x >> 14)) + x, want = ((u << 2) | (u >> 30)) ^ x;
        uint32_t got = (uint32_t)k[0] | (uint32_t)k[1] << 8 | (uint32_t)k[2] << 16 | (uint32_t)k[3] << 24;
        if (!e->fault[EMU_F_BAUD_NO_SWITCH] && got == want)
            e->baud = 115200; /* after the ACK */
        return;
    }
    if (n >= 9 && cmd[0] == 'E' && cmd[1] == '1') {
        long a = hexn(cmd + 2, 5), c = hexn(cmd + 7, 2);
        if (e->run || a < (long)BASE || c < 1 || a + c > (long)(BASE + EMU_PROG) || n != 9 + 2 * (size_t)c) {
            put(e, 0x15); /* model: program writes accepted only in STOP */
            return;
        }
        if (e->fault[EMU_F_NAK_WRITE] == e->writes + 1) {
            e->fault[EMU_F_NAK_WRITE] = 0;
            put(e, 0x15);
            return;
        }
        for (long i = 0; i < c; i++)
            e->prog[a - BASE + i] = (uint8_t)hexn(cmd + 9 + 2 * i, 2);
        e->writes++;
        if (e->fault[EMU_F_WRITE_FLIP_AT] == e->writes)
            e->prog[a - BASE] ^= 0x01;
        if (e->fault[EMU_F_BADSUM_AFTER_WRITE] == e->writes)
            e->badsum_armed = 1;
        if (e->fault[EMU_F_SILENT_WRITE] == e->writes)
            return;
        put(e, 0x06);
        return;
    }
    if (n == 6 && memcmp(cmd, "E72560", 6) == 0) {
        put(e, 0x06);
        if (!e->fault[EMU_F_STOP_IGNORED]) {
            e->pending = 0;
            e->polls_left = e->transition_polls;
        }
        return;
    }
    if (n == 6 && memcmp(cmd, "E82560", 6) == 0) {
        put(e, 0x06);
        if (!e->fault[EMU_F_RUN_IGNORED]) {
            e->pending = 1;
            e->polls_left = e->transition_polls;
        }
        return;
    }
    if (n == 9 && memcmp(cmd, "F50100060", 9) == 0) {
        transition_tick(e);
        reply_text(e, e->run ? "1" : "0", bad);
        return;
    }
    put(e, 0x15);
}

void fxemu_feed(fxemu_t *e, const uint8_t *b, size_t n)
{
    if (e->line_baud != e->baud) { /* wrong speed: the PLC sees noise, the client gets a junk byte */
        e->inn = 0;
        if (n)
            put(e, 0x00);
        return;
    }
    for (size_t i = 0; i < n; i++) {
        uint8_t c = b[i];
        if (e->inn == 0 && c == 0x05) {
            int idx = e->exchange++;
            e->enq_seen++;
            if ((e->fault[EMU_F_SILENT_AT] && e->fault[EMU_F_SILENT_AT] - 1 == idx))
                continue;
            if (e->enq_seen <= e->fault[EMU_F_FIRST_ENQ_NAK] ||
                (e->fault[EMU_F_NAK_AT] && e->fault[EMU_F_NAK_AT] - 1 == idx))
                put(e, 0x15);
            else
                put(e, 0x06);
            continue;
        }
        if (e->inn == 0 && c != 0x02)
            continue; /* noise */
        if (e->inn < sizeof e->in)
            e->in[e->inn++] = c;
        /* complete frame: STX ... ETX sum sum */
        if (e->inn >= 4 && e->in[e->inn - 3] == 0x03) {
            unsigned s = 0;
            for (size_t k = 1; k < e->inn - 2; k++)
                s += e->in[k];
            long got = hexn(e->in + e->inn - 2, 2);
            if (got == (long)(s & 0xFF))
                handle(e, e->in + 1, e->inn - 4);
            else
                put(e, 0x15);
            e->inn = 0;
        }
    }
}

size_t fxemu_take(fxemu_t *e, uint8_t *b, size_t cap)
{
    size_t n = e->outn - e->outpos;
    if (n > cap)
        n = cap;
    memcpy(b, e->out + e->outpos, n);
    e->outpos += n;
    if (e->outpos == e->outn)
        e->outpos = e->outn = 0;
    return n;
}
