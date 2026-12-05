/* Port of plc-workbench src/fx3u/client.py Session + layout.py. See fxproto.h. */
#include "fxproto.h"
#include "fxlinks.h"

#include <stdio.h>
#include <string.h>

/* layout.py OBSERVED_16K.static_header_sha256 */
#ifdef FX_TEST_HEADER_DIGEST
uint8_t FX_16K_STATIC_HEADER_SHA256[32] = {
#else
const uint8_t FX_16K_STATIC_HEADER_SHA256[32] = {
#endif
    0xb4, 0x34, 0x1b, 0x6b, 0x7e, 0xc4, 0x80, 0x0e, 0x72, 0x75, 0x7c, 0x47, 0xa2, 0x28, 0x4d, 0x3e,
    0xd0, 0xb3, 0x09, 0xfa, 0xb9, 0xdb, 0xf9, 0xbb, 0x26, 0x69, 0x67, 0x9b, 0x2e, 0xc3, 0xff, 0xf4,
};

/* layout.py OBSERVED_16K_D200_511: same 16k layout, D latch 200-511 (PLC1, FX3U 3.21, 2026-12-02) */
static const uint8_t FX_16K_D200_511_SHA256[32] = {0x97, 0x7b, 0xc8, 0x8f, 0x0c, 0xcd, 0x8d, 0x9a, 0xea, 0xae, 0xd4, 0x8f, 0x87, 0x12, 0xbb, 0x9f, 0xa3, 0xe8, 0xbb, 0x86, 0xfc, 0xa3, 0xf4, 0xeb, 0xcc, 0xdd, 0x58, 0x43, 0x9d, 0xb2, 0xd3, 0xa1};

const char *fx_err_name(fx_err_t e)
{
    static const char *names[] = {
        "ok", "nak", "timeout", "frame", "checksum", "unexpected", "sync_uncertain", "range",
        "write_disabled", "cpu_profile", "state", "verify", "preflight", "header",
        "program_sum", "io", "foreign_master", "nomem",
    };
    return (unsigned)e < sizeof names / sizeof names[0] ? names[e] : "unknown";
}

void fx_session_init(fx_session_t *s, const fx_transport_t *t, bool write_enabled)
{
    memset(s, 0, sizeof *s);
    s->t = *t;
    s->write_enabled = write_enabled && FX_WRITE_COMPILED;
    s->region_size = FX_REGION_LEGACY;
    s->baud = s->baud_pref = FX_BAUD_LOW;
    s->baud_err = FX_ERR_STATE; /* not negotiated */
    s->clk_base = -1;
    s->link_me = -2;
}

static const char HEX[] = "0123456789ABCDEF";

size_t fx_frame(const char *payload, uint8_t *out, size_t cap)
{
    size_t n = strlen(payload);
    if (n + 4 > cap)
        return 0;
    unsigned sum = 0;
    out[0] = 0x02;
    for (size_t i = 0; i < n; i++) {
        out[1 + i] = (uint8_t)payload[i];
        sum += (uint8_t)payload[i];
    }
    out[1 + n] = 0x03;
    sum += 0x03;
    out[2 + n] = (uint8_t)HEX[(sum >> 4) & 15];
    out[3 + n] = (uint8_t)HEX[sum & 15];
    return n + 4;
}

/* client.py payload(): accepts upper-case checksum only (f'{..:02X}'). */
fx_err_t fx_payload(const uint8_t *rx, size_t n, const uint8_t **body, size_t *body_len)
{
    if (n < 5 || rx[0] != 0x02 || rx[n - 3] != 0x03)
        return FX_ERR_FRAME;
    unsigned sum = 0;
    for (size_t i = 1; i < n - 2; i++)
        sum += rx[i];
    if (rx[n - 2] != (uint8_t)HEX[(sum >> 4) & 15] || rx[n - 1] != (uint8_t)HEX[sum & 15])
        return FX_ERR_CHECKSUM;
    *body = rx + 1;
    *body_len = n - 4;
    return FX_OK;
}

static int hexval(uint8_t c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return -1;
}

static bool starts(const uint8_t *cmd, size_t n, const char *p)
{
    size_t k = strlen(p);
    return n >= k && memcmp(cmd, p, k) == 0;
}

static bool equals(const uint8_t *cmd, size_t n, const char *p)
{
    return n == strlen(p) && memcmp(cmd, p, n) == 0;
}

/* D16: explicit allow-list of what may leave the device. Address ranges are checked by the
 * typed functions; this filter is the last line and is independent of them. */
static long upper_hex(const uint8_t *p, size_t n)
{
    long v = 0;
    for (size_t i = 0; i < n; i++) {
        uint8_t c = p[i];
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F')))
            return -1;
        v = v * 16 + hexval(c);
    }
    return v;
}

#ifdef FX_CORE_BAUD_SWITCH
/* D23: the frames GX sends before 115200: read 0x0EE8 (4 B), write 4 B to 0x0EEC, A5. The 0x0EEC
 * value depends on the 0x0EE8 value of the CPU (function unknown = [HIP]); only pairs GX was seen
 * to use are replayed. */
static const char BAUD_W_HEAD[] = "E100EEC04";
static const char BAUD_A[] = "A5";
static const char BAUD_GUARD_READ[] = "E000EE804";
static const uint8_t BAUD_PAIRS[][8] = {
    {0xE5, 0x33, 0x8A, 0x94, 0xD0, 0x2B, 0x08, 0x04}, /* 3 GX traces 2026-11-07 */
    {0x9B, 0x57, 0xEE, 0x71, 0xC8, 0x2A, 0x9E, 0x30}, /* 5 GX traces 2026-11-23 (p-zas-1) */
};
#endif

/* The whole frame is checked: STX, command, upper-case HEX only, exact length, ETX,
 * checksum, nothing after the checksum. */
/* STX ... ETX + 2-character upper-case sum, no STX/ETX inside. */
static bool fx_frame_allowed_shape(const uint8_t *tx, size_t n)
{
    if (n < 5 || tx[0] != 0x02 || tx[n - 3] != 0x03)
        return false;
    for (size_t i = 1; i < n - 3; i++)
        if (tx[i] == 0x02 || tx[i] == 0x03)
            return false;
    unsigned sum = 0;
    for (size_t i = 1; i < n - 2; i++)
        sum += tx[i];
    return tx[n - 2] == (uint8_t)HEX[(sum >> 4) & 15] && tx[n - 1] == (uint8_t)HEX[sum & 15];
}

bool fx_frame_allowed(const uint8_t *tx, size_t n, bool write_enabled)
{
    if (n == 1 && tx[0] == 0x05)
        return true;
    if (!fx_frame_allowed_shape(tx, n))
        return false;
    const uint8_t *cmd = tx + 1;
    size_t cn = n - 4;
    if (cn == 7 && cmd[0] == '0')
        return upper_hex(cmd + 1, 6) >= 0 && upper_hex(cmd + 5, 2) >= 1 &&
               upper_hex(cmd + 5, 2) <= (long)FX_BLOCK; /* 0 + addr4 + count2 */
    if (cn == 9 && starts(cmd, cn, "E0"))
        return upper_hex(cmd + 2, 7) >= 0 && upper_hex(cmd + 7, 2) >= 1 &&
               upper_hex(cmd + 7, 2) <= (long)FX_BLOCK; /* E0 + addr5 + count2 */
    if (equals(cmd, cn, "F50100060"))
        return true; /* CPU RUN state */
    if (!write_enabled || !FX_WRITE_COMPILED)
        return false;
#ifdef FX_CORE_WRITE_ALLOWED
    if (equals(cmd, cn, "E72560") || equals(cmd, cn, "E82560"))
        return true; /* STOP / RUN */
    if (cn > 9 && starts(cmd, cn, "E1")) {
        /* program block write only: E1 + addr5 + count2 + data, inside the program region */
        long addr = upper_hex(cmd + 2, 5), count = upper_hex(cmd + 7, 2);
        if (addr < 0 || count < 1 || count > (long)FX_BLOCK || cn != 9 + 2 * (size_t)count)
            return false;
        for (size_t i = 9; i < cn; i++)
            if (upper_hex(cmd + i, 1) < 0)
                return false;
        return addr >= (long)FX_BASE && addr + count <= (long)(FX_BASE + FX_REGION_16K);
    }
#endif
    return false;
}

static void trace(fx_session_t *s, const uint8_t *tx, size_t n, fx_err_t e)
{
    if (s->t.trace)
        s->t.trace(s->t.ctx, tx, n, s->rxn ? s->rx : NULL, s->rxn, e);
}

/* Reads exactly k bytes or fails at the exchange deadline (client.py exact()). */
static fx_err_t exact(fx_session_t *s, size_t k, uint32_t start)
{
    size_t got = 0;
    while (got < k) {
        uint32_t el = s->t.now_ms(s->t.ctx) - start;
        if (el >= FX_EXCHANGE_DEADLINE_MS)
            return FX_ERR_TIMEOUT;
        if (s->rxn + (k - got) > sizeof s->rx)
            return FX_ERR_FRAME;
        int r = s->t.read(s->t.ctx, s->rx + s->rxn, k - got, FX_EXCHANGE_DEADLINE_MS - el);
        if (r < 0)
            return -r == FX_ERR_FOREIGN ? FX_ERR_FOREIGN : FX_ERR_IO;
        if ((size_t)r > k - got)
            return FX_ERR_IO;
        s->rxn += (size_t)r;
        got += (size_t)r;
    }
    return FX_OK;
}

static fx_err_t data_check(const uint8_t *rx, size_t n, size_t count)
{
    const uint8_t *b;
    size_t bl;
    fx_err_t e = fx_payload(rx, n, &b, &bl);
    if (e)
        return e;
    if (bl != count * 2)
        return FX_ERR_UNEXPECTED;
    for (size_t i = 0; i < bl; i++)
        if (hexval(b[i]) < 0)
            return FX_ERR_UNEXPECTED;
    return FX_OK;
}

static fx_err_t exchange_inner(fx_session_t *s, const uint8_t *tx, size_t n, uint32_t start)
{
    int w = s->t.write(s->t.ctx, tx, n);
    if (w < 0)
        return -w == FX_ERR_FOREIGN ? FX_ERR_FOREIGN : FX_ERR_IO;
    if ((size_t)w != n)
        return FX_ERR_IO;
    fx_err_t e = exact(s, 1, start);
    if (e)
        return e;
    if (s->rx[0] == 0x02) {
        while (s->rx[s->rxn - 1] != 3 && s->rxn < FX_MAX_RESPONSE)
            if ((e = exact(s, 1, start)))
                return e;
        if (s->rx[s->rxn - 1] != 3)
            return FX_ERR_FRAME;
        if ((e = exact(s, 2, start)))
            return e;
        const uint8_t *b;
        size_t bl;
        if ((e = fx_payload(s->rx, s->rxn, &b, &bl)))
            return e;
    } else if (s->rx[0] == 0x15) {
        return FX_ERR_NAK;
    } else if (s->rx[0] != 0x06) {
        return FX_ERR_UNEXPECTED;
    }
    bool framed = n >= 4 && tx[0] == 0x02;
    const uint8_t *cmd = framed ? tx + 1 : tx;
    size_t cn = framed ? n - 4 : 0;
    if (framed && (starts(cmd, cn, "0") || starts(cmd, cn, "E0"))) {
        int hi = hexval(cmd[cn - 2]), lo = hexval(cmd[cn - 1]);
        if (hi < 0 || lo < 0)
            return FX_ERR_RANGE;
        return data_check(s->rx, s->rxn, (size_t)(hi * 16 + lo));
    }
    if (framed && starts(cmd, cn, "F501")) {
        const uint8_t *b;
        size_t bl;
        if ((e = fx_payload(s->rx, s->rxn, &b, &bl)))
            return e;
        if (bl != 1 || (b[0] != '0' && b[0] != '1'))
            return FX_ERR_UNEXPECTED;
        return FX_OK;
    }
    bool ack_cmd = (n == 1 && tx[0] == 0x05) ||
                   (framed && (starts(cmd, cn, "1") || starts(cmd, cn, "7") || starts(cmd, cn, "8") ||
                               starts(cmd, cn, "E1") || starts(cmd, cn, "E7") || starts(cmd, cn, "E8") ||
                               starts(cmd, cn, "FC") || equals(cmd, cn, "A5")));
    if (ack_cmd && !(s->rxn == 1 && s->rx[0] == 0x06))
        return FX_ERR_UNEXPECTED;
    return FX_OK;
}

fx_err_t fx_exchange(fx_session_t *s, const uint8_t *tx, size_t n)
{
    s->rxn = 0;
    if (s->sync_uncertain)
        return FX_ERR_SYNC;
    bool extra = (s->baud_switch && fx_frame_baud_switch(s, tx, n)) || fx_frame_clock(s, tx, n) || fx_frame_box(s, tx, n);
    if (!extra && !fx_frame_allowed(tx, n, s->write_enabled)) {
        trace(s, tx, n, FX_ERR_WRITE_DISABLED);
        return FX_ERR_WRITE_DISABLED; /* refused before transmission: link state unchanged */
    }
    uint32_t start = s->t.now_ms(s->t.ctx);
    fx_err_t e = exchange_inner(s, tx, n, start);
    if (e && e != FX_ERR_NAK)
        s->sync_uncertain = true;
    trace(s, tx, n, e);
    return e;
}

static fx_err_t ack(fx_session_t *s, const uint8_t *tx, size_t n)
{
    fx_err_t e = fx_exchange(s, tx, n);
    if (e)
        return e;
    if (!(s->rxn == 1 && s->rx[0] == 0x06))
        return FX_ERR_UNEXPECTED;
    return FX_OK;
}

#ifdef FX_CORE_WRITE_ALLOWED
static fx_err_t ackp(fx_session_t *s, const char *payload)
{
    uint8_t f[FX_BLOCK * 2 + 32];
    size_t n = fx_frame(payload, f, sizeof f);
    if (!n)
        return FX_ERR_RANGE;
    return ack(s, f, n);
}
#endif

fx_err_t fx_handshake(fx_session_t *s)
{
    static const uint8_t enq = 0x05;
    for (unsigned attempt = 0; attempt < FX_ENQ_ATTEMPTS; attempt++) {
        fx_err_t e = ack(s, &enq, 1);
        if (e != FX_ERR_NAK)
            return e;
        if (attempt == FX_ENQ_ATTEMPTS - 1)
            return e;
        s->t.sleep_ms(s->t.ctx, FX_ENQ_RETRY_MS);
    }
    return FX_ERR_NAK;
}

static fx_err_t data_into(fx_session_t *s, size_t count, uint8_t *out)
{
    const uint8_t *b;
    size_t bl;
    fx_err_t e = fx_payload(s->rx, s->rxn, &b, &bl);
    if (e)
        return e;
    if (bl != count * 2)
        return FX_ERR_UNEXPECTED;
    for (size_t i = 0; i < count; i++) {
        int hi = hexval(b[2 * i]), lo = hexval(b[2 * i + 1]);
        if (hi < 0 || lo < 0)
            return FX_ERR_UNEXPECTED;
        out[i] = (uint8_t)(hi * 16 + lo);
    }
    return FX_OK;
}

fx_err_t fx_read(fx_session_t *s, uint16_t addr, uint8_t count, uint8_t *out)
{
    if (count < 1 || count > FX_BLOCK)
        return FX_ERR_RANGE;
    char p[16];
    snprintf(p, sizeof p, "0%04X%02X", addr, count);
    uint8_t f[24];
    size_t n = fx_frame(p, f, sizeof f);
    fx_err_t e = fx_exchange(s, f, n);
    if (e)
        return e;
    return data_into(s, count, out);
}

static fx_err_t cpu_check(fx_session_t *s)
{
    uint8_t v[2];
    fx_err_t e = fx_read(s, FX_CPU_VERSION_ADDR, 2, v);
    if (e)
        return e;
    /* D8001: 24311 = FX3U 3.11 (PLC2, qualified), 24321 = FX3U 3.21 (PLC1, 2026-12-02: same D8000-D8003,
     * full program region read with a valid header sum, same program format) */
    uint16_t ver = (uint16_t)(v[0] | v[1] << 8);
    return (ver == 24311u || ver == 24321u) ? FX_OK : FX_ERR_CPU_PROFILE;
}

static fx_err_t quiet(fx_session_t *s)
{
    int q = s->t.wait_quiet ? s->t.wait_quiet(s->t.ctx, FX_QUIET_MS) : 0;
    return q < 0 ? (-q == FX_ERR_FOREIGN ? FX_ERR_FOREIGN : FX_ERR_IO) : FX_OK;
}

bool fx_frame_baud_switch(const fx_session_t *s, const uint8_t *tx, size_t n)
{
#ifdef FX_CORE_BAUD_SWITCH
    if (n < 5 || tx[0] != 0x02 || !fx_frame_allowed_shape(tx, n))
        return false;
    if (equals(tx + 1, n - 4, BAUD_A))
        return true;
    if (!s->baud_key_set)
        return false;
    char w[sizeof BAUD_W_HEAD + 8];
    static const char hx[] = "0123456789ABCDEF";
    memcpy(w, BAUD_W_HEAD, sizeof BAUD_W_HEAD - 1);
    for (int i = 0; i < 4; i++) {
        w[sizeof BAUD_W_HEAD - 1 + 2 * i] = hx[s->baud_key[i] >> 4];
        w[sizeof BAUD_W_HEAD - 1 + 2 * i + 1] = hx[s->baud_key[i] & 15];
    }
    w[sizeof w - 1] = 0;
    return equals(tx + 1, n - 4, w);
#else
    (void)s;
    (void)tx;
    (void)n;
    return false;
#endif
}

bool fx_baud_key(const fx_session_t *s, const uint8_t guard[4], uint8_t key[4])
{
#ifdef FX_CORE_BAUD_SWITCH
    for (size_t i = 0; i < sizeof BAUD_PAIRS / sizeof BAUD_PAIRS[0]; i++)
        if (!memcmp(guard, BAUD_PAIRS[i], 4)) {
            memcpy(key, BAUD_PAIRS[i] + 4, 4);
            return true;
        }
    if (s->baud_learned_set && !memcmp(guard, s->baud_learned, 4)) {
        memcpy(key, s->baud_learned + 4, 4);
        return true;
    }
    /* Any other CPU: the function GX uses (EasySocket, decompiled; reproduces all pairs above):
     * x = 0x0EE8 as LE u32, u = rotl(x,18) + x, key = rotl(u,2) ^ x, written LE. A wrong key
     * only means the CPU does not follow the A5; the session then ends at a confirmed 9600 (test 4b). */
    uint32_t x = (uint32_t)guard[0] | (uint32_t)guard[1] << 8 | (uint32_t)guard[2] << 16 | (uint32_t)guard[3] << 24;
    uint32_t u = ((x << 18) | (x >> 14)) + x;
    uint32_t k = ((u << 2) | (u >> 30)) ^ x;
    for (int i = 0; i < 4; i++)
        key[i] = (uint8_t)(k >> (8 * i));
    return true;
#else
    (void)s;
    (void)guard;
    (void)key;
#endif
    return false;
}

static void set_baud(fx_session_t *s, uint32_t baud)
{
    if (s->t.set_baud && s->t.set_baud(s->t.ctx, baud) == 0)
        s->baud = baud;
}

/* One ENQ at the current speed; clears the uncertainty a wrong-speed probe leaves behind. */
static fx_err_t probe(fx_session_t *s)
{
    static const uint8_t enq = 0x05;
    s->t.flush_input(s->t.ctx);
    fx_err_t e = ack(s, &enq, 1);
    s->sync_uncertain = false;
    s->t.flush_input(s->t.ctx);
    return e;
}

/* Like GX: if a high speed is wanted, try it first (the PLC may still be at 115200 from an
 * earlier session), otherwise or on failure use 9600 with the qualified handshake. */
static fx_err_t connect(fx_session_t *s)
{
    if (s->t.set_baud && s->baud_pref == FX_BAUD_HIGH && FX_BAUD_SWITCH_COMPILED) {
        set_baud(s, FX_BAUD_HIGH);
        if (s->baud == FX_BAUD_HIGH && probe(s) == FX_OK) {
            fx_err_t e = cpu_check(s);
            s->baud_err = e;
            return e;
        }
    }
    if (s->baud != FX_BAUD_LOW)
        set_baud(s, FX_BAUD_LOW);
    s->t.flush_input(s->t.ctx);
    s->sync_uncertain = false;
    fx_err_t e = fx_handshake(s);
    if (!e)
        e = cpu_check(s);
    if (!e && s->baud_pref == FX_BAUD_HIGH && s->baud_switch && FX_BAUD_SWITCH_COMPILED)
        s->baud_err = fx_switch_baud_high(s); /* failure keeps a working 9600 session */
    return e;
}

fx_err_t fx_open(fx_session_t *s)
{
    s->sync_uncertain = false;
    fx_err_t q = quiet(s); /* D11(a) */
    if (q) {
        s->sync_uncertain = true;
        return q;
    }
    s->t.flush_input(s->t.ctx); /* purge after port configuration, before ENQ */
    if (s->t.set_baud && s->baud_pref != FX_BAUD_HIGH) {
        set_baud(s, FX_BAUD_LOW); /* the UART may still be at 115200 from an earlier session */
        s->t.flush_input(s->t.ctx);
    }
    if (!s->t.set_baud || s->baud_pref != FX_BAUD_HIGH) {
        fx_err_t e = fx_handshake(s); /* qualified 9600 path, unchanged */
        if (e && s->t.set_baud && FX_BAUD_SWITCH_COMPILED) {
            /* the PLC may still be at 115200 from an earlier session: one ENQ there */
            set_baud(s, FX_BAUD_HIGH);
            s->sync_uncertain = false; /* the probe below is the resynchronization */
            if (s->baud == FX_BAUD_HIGH && probe(s) == FX_OK)
                return cpu_check(s);
            set_baud(s, FX_BAUD_LOW);
            s->t.flush_input(s->t.ctx);
        }
        if (e)
            return e;
        return cpu_check(s);
    }
    return connect(s);
}

fx_err_t fx_resynchronize(fx_session_t *s)
{
    s->sync_uncertain = true;
    fx_err_t e = quiet(s); /* D11(b): silence >= 2 s before resynchronizing */
    if (e)
        return e;
    s->t.flush_input(s->t.ctx);
    s->sync_uncertain = false;
    if (s->t.set_baud && s->baud_pref == FX_BAUD_HIGH) {
        e = connect(s);
    } else {
        if (s->t.set_baud)
            set_baud(s, FX_BAUD_LOW);
        e = fx_handshake(s);
        if (!e)
            e = cpu_check(s);
    }
    if (e)
        s->sync_uncertain = true;
    return e;
}

fx_err_t fx_switch_baud_high(fx_session_t *s)
{
#ifdef FX_CORE_BAUD_SWITCH
    if (!s->t.set_baud || !s->baud_switch)
        return FX_ERR_WRITE_DISABLED;
    if (s->baud != FX_BAUD_LOW || s->sync_uncertain)
        return FX_ERR_STATE;
    uint8_t g[4];
    uint8_t f[32];
    size_t n = fx_frame(BAUD_GUARD_READ, f, sizeof f);
    fx_err_t e = fx_exchange(s, f, n);
    if (!e)
        e = data_into(s, 4, g);
    if (e)
        return e;
    memcpy(s->baud_guard_seen, g, 4);
    s->baud_guard_known = true;
    if (!fx_baud_key(s, g, s->baud_key))
        return FX_ERR_CPU_PROFILE; /* no GX pair for this value: nothing is written */
    char w[sizeof BAUD_W_HEAD + 8];
    static const char hx[] = "0123456789ABCDEF";
    memcpy(w, BAUD_W_HEAD, sizeof BAUD_W_HEAD - 1);
    for (int i = 0; i < 4; i++) {
        w[sizeof BAUD_W_HEAD - 1 + 2 * i] = hx[s->baud_key[i] >> 4];
        w[sizeof BAUD_W_HEAD - 1 + 2 * i + 1] = hx[s->baud_key[i] & 15];
    }
    w[sizeof w - 1] = 0;
    s->baud_key_set = true; /* the filter lets exactly this 0x0EEC write through */
    n = fx_frame(w, f, sizeof f);
    e = ack(s, f, n);
    s->baud_key_set = false;
    if (e)
        return e;
    n = fx_frame(BAUD_A, f, sizeof f);
    if ((e = ack(s, f, n)))
        return e;
    set_baud(s, FX_BAUD_HIGH);
    s->t.sleep_ms(s->t.ctx, FX_BAUD_SETTLE_MS);
    if (s->baud == FX_BAUD_HIGH && probe(s) == FX_OK && cpu_check(s) == FX_OK)
        return FX_OK;
    /* the PLC did not follow: go back and make sure 9600 still works */
    set_baud(s, FX_BAUD_LOW);
    s->t.sleep_ms(s->t.ctx, FX_BAUD_SETTLE_MS);
    s->sync_uncertain = false;
    s->t.flush_input(s->t.ctx);
    e = fx_handshake(s);
    if (!e)
        e = cpu_check(s);
    return e ? e : FX_ERR_STATE;
#else
    (void)s;
    return FX_ERR_WRITE_DISABLED;
#endif
}

fx_err_t fx_running(fx_session_t *s, bool *run)
{
    uint8_t f[16];
    size_t n = fx_frame("F50100060", f, sizeof f);
    fx_err_t e = fx_exchange(s, f, n);
    if (e)
        return e;
    const uint8_t *b;
    size_t bl;
    if ((e = fx_payload(s->rx, s->rxn, &b, &bl)))
        return e;
    if (bl != 1 || (b[0] != '0' && b[0] != '1'))
        return FX_ERR_UNEXPECTED;
    *run = b[0] == '1';
    return FX_OK;
}

fx_err_t fx_set_running(fx_session_t *s, bool run)
{
#ifndef FX_CORE_WRITE_ALLOWED
    (void)s;
    (void)run;
    return FX_ERR_WRITE_DISABLED; /* D16: STOP/RUN frames are not even compiled in */
#else
    fx_err_t e = ackp(s, run ? "E82560" : "E72560");
    if (e)
        return e;
    uint32_t start = s->t.now_ms(s->t.ctx);
    for (;;) {
        bool now;
        if ((e = fx_running(s, &now)))
            return e;
        if (now == run)
            return FX_OK;
        if (s->t.now_ms(s->t.ctx) - start >= FX_RUN_DEADLINE_MS) {
            uint8_t diag[20];
            fx_read(s, FX_DIAG_ADDR, 20, diag); /* evidence only, like client.py */
            return FX_ERR_STATE;
        }
        s->t.sleep_ms(s->t.ctx, FX_RUN_POLL_MS);
    }
#endif
}

fx_err_t fx_read_header(fx_session_t *s, uint8_t out[FX_HEADER_LEN])
{
    uint8_t f[24];
    size_t n = fx_frame("E0180005C", f, sizeof f);
    fx_err_t e = fx_exchange(s, f, n);
    if (e)
        return e;
    return data_into(s, FX_HEADER_LEN, out);
}

fx_err_t fx_qualify_program_header(const uint8_t header[FX_HEADER_LEN])
{
    uint8_t tmp[FX_HEADER_LEN], d[32];
    memcpy(tmp, header, FX_HEADER_LEN);
    tmp[2] = tmp[3] = 0;
    fx_sha256(tmp, FX_HEADER_LEN, d);
    return (memcmp(d, FX_16K_STATIC_HEADER_SHA256, 32) && memcmp(d, FX_16K_D200_511_SHA256, 32)) ? FX_ERR_HEADER : FX_OK;
}

fx_err_t fx_validate_program_checksum(const uint8_t header[FX_HEADER_LEN], const uint8_t *program, size_t n)
{
    fx_err_t e = fx_qualify_program_header(header);
    if (e)
        return e;
    if (n != FX_REGION_16K)
        return FX_ERR_RANGE;
    uint32_t sum = 0;
    for (size_t i = 0; i < n; i += 2)
        sum += (uint32_t)program[i] | ((uint32_t)program[i + 1] << 8);
    uint16_t expected = (uint16_t)(header[2] | (header[3] << 8));
    return (uint16_t)sum == expected ? FX_OK : FX_ERR_PROGRAM_SUM;
}

fx_err_t fx_qualify_full_region(fx_session_t *s)
{
    uint8_t h[FX_HEADER_LEN];
    fx_err_t e = fx_read_header(s, h);
    if (e)
        return e;
    if ((e = fx_qualify_program_header(h)))
        return e;
    memcpy(s->header, h, sizeof h);
    s->header_valid = true;
    s->region_size = FX_REGION_16K;
    return FX_OK;
}

static uint32_t block_len(const fx_session_t *s, uint32_t offset)
{
    uint32_t rest = s->region_size - offset;
    return rest < FX_BLOCK ? rest : FX_BLOCK;
}

fx_err_t fx_read_block(fx_session_t *s, uint32_t offset, uint8_t *out)
{
    if (offset >= s->region_size || offset % FX_BLOCK)
        return FX_ERR_RANGE;
    uint32_t count = block_len(s, offset);
    char p[24];
    snprintf(p, sizeof p, "E0%05X%02X", (unsigned)(FX_BASE + offset), (unsigned)count);
    uint8_t f[24];
    size_t n = fx_frame(p, f, sizeof f);
    fx_err_t e = fx_exchange(s, f, n);
    if (e)
        return e;
    return data_into(s, count, out);
}

fx_err_t fx_write_block(fx_session_t *s, uint32_t offset, const uint8_t *data)
{
#ifndef FX_CORE_WRITE_ALLOWED
    (void)s;
    (void)offset;
    (void)data;
    return FX_ERR_WRITE_DISABLED;
#else
    if (offset >= s->region_size || offset % FX_BLOCK)
        return FX_ERR_RANGE;
    uint32_t count = block_len(s, offset);
    char p[16 + FX_BLOCK * 2];
    int k = snprintf(p, sizeof p, "E1%05X%02X", (unsigned)(FX_BASE + offset), (unsigned)count);
    for (uint32_t i = 0; i < count; i++) {
        p[k++] = HEX[data[i] >> 4];
        p[k++] = HEX[data[i] & 15];
    }
    p[k] = 0;
    return ackp(s, p);
#endif
}

fx_err_t fx_image(fx_session_t *s, uint8_t *out, void (*progress)(void *, uint32_t, uint32_t), void *pctx)
{
    for (uint32_t off = 0; off < s->region_size; off += FX_BLOCK) {
        fx_err_t e = fx_read_block(s, off, out + off);
        if (e)
            return e;
        if (progress)
            progress(pctx, off + block_len(s, off), s->region_size);
    }
    return FX_OK;
}

bool fx_frame_clock(const fx_session_t *s, const uint8_t *tx, size_t n)
{
#ifdef FX_CORE_CLOCK_SET
    if (s->clk_base < 0 || s->clk_base > 127 - (int)FX_CLK_WORDS + 1 || !fx_frame_allowed_shape(tx, n))
        return false;
    const uint8_t *cmd = tx + 1;
    size_t cn = n - 4;
    if (cn < 11 || cmd[0] != '1')
        return false;
    long addr = upper_hex(cmd + 1, 4), count = upper_hex(cmd + 5, 2);
    if (addr < 0 || count < 2 || count % 2 || cn != 7 + 2 * (size_t)count)
        return false;
    for (size_t i = 7; i < cn; i++)
        if (upper_hex(cmd + i, 1) < 0)
            return false;
    long lo = (long)(FX_D_BASE + 2u * (unsigned)s->clk_base), hi = lo + 2 * (long)FX_CLK_WORDS;
    return addr >= lo && (addr - lo) % 2 == 0 && addr + count <= hi;
#else
    (void)s;
    (void)tx;
    (void)n;
    return false;
#endif
}

bool fx_frame_box(const fx_session_t *s, const uint8_t *tx, size_t n)
{
#ifdef FX_CORE_MAILBOX
    if (s->link_me < -1 || !s->link_armed || !fx_frame_allowed_shape(tx, n))
        return false;
    const uint8_t *cmd = tx + 1;
    size_t cn = n - 4;
    if (cn < 11 || cmd[0] != '1')
        return false;
    long addr = upper_hex(cmd + 1, 4), count = upper_hex(cmd + 5, 2);
    if (addr < 0 || count < 2 || count % 2 || cn != 7 + 2 * (size_t)count)
        return false;
    for (size_t i = 7; i < cn; i++)
        if (upper_hex(cmd + i, 1) < 0)
            return false;
    if (addr < (long)FX_D_BASE || (addr - (long)FX_D_BASE) % 2)
        return false;
    long d = (addr - (long)FX_D_BASE) / 2;
    if (d >= (long)FL_D_STAGE && !s->tbl_armed)
        return false; /* table writes only to a program that announces the interpreter */
    return d < (long)(FL_D_COMMIT + FL_COMMIT_WORDS) && fl_write_allowed(s->link_me, (uint16_t)d, (uint8_t)(count / 2));
#else
    (void)s;
    (void)tx;
    (void)n;
    return false;
#endif
}

fx_err_t fx_write_d(fx_session_t *s, uint16_t d, const uint16_t *w, uint8_t nw)
{
#if defined(FX_CORE_CLOCK_SET) || defined(FX_CORE_MAILBOX)
    /* the windows (clock, links, table stage D400..D591) decide below; this is only the frame size */
    if (nw < 1 || nw > FX_WRITE_D_MAX || d + nw > FL_D_COMMIT + FL_COMMIT_WORDS)
        return FX_ERR_RANGE;
    char p[8 + 4 * FX_WRITE_D_MAX + 1];
    int k = snprintf(p, sizeof p, "1%04X%02X", (unsigned)(FX_D_BASE + 2u * d), (unsigned)(2 * nw));
    for (uint8_t i = 0; i < nw; i++) /* D words little endian, as live.py */
        k += snprintf(p + k, sizeof p - (size_t)k, "%02X%02X", w[i] & 0xFF, (w[i] >> 8) & 0xFF);
    uint8_t f[sizeof p + 8];
    size_t n = fx_frame(p, f, sizeof f);
    if (!fx_frame_clock(s, f, n) && !fx_frame_box(s, f, n))
        return FX_ERR_WRITE_DISABLED; /* outside the windows: nothing sent */
    return ack(s, f, n);
#else
    (void)s;
    (void)d;
    (void)w;
    (void)nw;
    return FX_ERR_WRITE_DISABLED;
#endif
}
