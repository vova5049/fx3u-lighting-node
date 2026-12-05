/* D27: relay D2 -> D3 on the emulator. World model (a test model, not evidence about the CPU):
 *   GX (fx_session at its own speed) -> tap UART (ESP speed) -> fxbridge -> CPU (emulator)
 *   CPU answers -> GX directly and -> D1 (ESP speed) -> fxbridge (speed follower)
 *   own ESP session -> CPU, refused while the foreign master is active. */
#include <stdio.h>
#include <string.h>

#include "fxbridge.h"
#include "fxemu.h"
#include "fxproto.h"

static int *C, *F;
#define BCHECK(c)                                                                \
    do {                                                                         \
        (*C)++;                                                                  \
        if (!(c)) {                                                              \
            (*F)++;                                                              \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);         \
        }                                                                        \
    } while (0)

typedef struct {
    fxemu_t *emu;
    fxbridge_t br;
    uint32_t now;
    uint32_t esp_baud; /* both ESP UARTs (tap and D1/D3) */
    uint32_t own_baud; /* speed the own session last set (plc_port: sess_baud) */
    uint32_t gx_baud;
    uint32_t relayed;  /* bytes the CPU got from the bridge */
    int foreign;       /* FX_ERR_FOREIGN returned to the own session */
} world_t;

static void esp_set(world_t *w, uint32_t b)
{
    w->esp_baud = b;
    fxemu_set_line_baud(w->emu, b);
}

/* ESP reads the answer line while the foreign master is active (plc_port bridge task). */
static void bridge_sees_answers(world_t *w, const uint8_t *b, size_t n)
{
    if (!fxb_active(&w->br, w->now))
        return;
    /* answers are modelled at the right speed: the emulator changes speed when it takes A5 */
    uint32_t want = fxb_resp(&w->br, b, n);
    if (want != w->esp_baud)
        esp_set(w, want);
}

/* ---- GX on the MINI-DIN side ---- */
static int gx_write(void *c, const uint8_t *b, size_t n)
{
    world_t *w = c;
    uint8_t junk[512];
    const uint8_t *seen = b;
    size_t m = n;
    if (w->gx_baud != w->esp_baud) { /* tap decodes noise */
        memset(junk, 0x00, sizeof junk);
        seen = junk;
        m = n < sizeof junk ? n : sizeof junk;
    }
    w->now += 1;
    uint32_t want = fxb_tap(&w->br, w->now, w->esp_baud, seen, m);
    fxemu_feed(w->emu, seen, m); /* relayed unchanged at the ESP speed */
    w->relayed += (uint32_t)m;
    if (want != w->esp_baud)
        esp_set(w, want);
    return (int)n;
}

static int gx_read(void *c, uint8_t *b, size_t n, uint32_t timeout)
{
    world_t *w = c;
    size_t k = fxemu_take(w->emu, b, n);
    if (!k) {
        w->now += timeout;
        return 0;
    }
    bridge_sees_answers(w, b, k);
    return (int)k;
}

static uint32_t g_now(void *c) { return ((world_t *)c)->now; }
static void g_sleep(void *c, uint32_t ms) { ((world_t *)c)->now += ms; }
static void gx_flush(void *c)
{
    world_t *w = c;
    uint8_t j[256];
    size_t k;
    while ((k = fxemu_take(w->emu, j, sizeof j)))
        bridge_sees_answers(w, j, k);
}
static int gx_quiet(void *c, uint32_t ms) { ((world_t *)c)->now += ms; return 0; }
static int gx_baud(void *c, uint32_t b) { ((world_t *)c)->gx_baud = b; return 0; }

/* ---- own ESP session (plc_port transport in bridge mode) ---- */
static int own_write(void *c, const uint8_t *b, size_t n)
{
    world_t *w = c;
    if (fxb_active(&w->br, w->now)) {
        w->foreign++;
        return -FX_ERR_FOREIGN;
    }
    fxemu_feed(w->emu, b, n);
    return (int)n;
}

static int own_read(void *c, uint8_t *b, size_t n, uint32_t timeout)
{
    world_t *w = c;
    if (fxb_active(&w->br, w->now)) {
        w->foreign++;
        return -FX_ERR_FOREIGN;
    }
    size_t k = fxemu_take(w->emu, b, n);
    if (!k)
        w->now += timeout;
    return (int)k;
}

static void own_flush(void *c)
{
    uint8_t j[256];
    while (fxemu_take(((world_t *)c)->emu, j, sizeof j))
        ;
}

static int own_quiet(void *c, uint32_t ms)
{
    world_t *w = c;
    if (!fxb_quiet(&w->br, w->now, ms)) /* the model jumps to the end of the silence */
        w->now = w->br.last_ms + (ms > w->br.hold_ms ? ms : w->br.hold_ms);
    if (w->esp_baud != w->own_baud) /* plc_port: give the UARTs back to the own session */
        esp_set(w, w->own_baud);
    return 0;
}

static int own_set_baud(void *c, uint32_t b)
{
    world_t *w = c;
    w->own_baud = b;
    esp_set(w, b);
    return 0;
}

static void gx_session(fx_session_t *s, world_t *w, bool high)
{
    fx_transport_t tr = {w, gx_write, gx_read, g_now, g_sleep, gx_flush, gx_quiet, NULL, gx_baud};
    fx_session_init(s, &tr, false);
    s->baud_pref = high ? FX_BAUD_HIGH : FX_BAUD_LOW;
    s->baud_switch = high;
}

static void own_session(fx_session_t *s, world_t *w)
{
    fx_transport_t tr = {w, own_write, own_read, g_now, g_sleep, own_flush, own_quiet, NULL, own_set_baud};
    fx_session_init(s, &tr, false);
    s->baud_pref = FX_BAUD_LOW;
    s->baud_switch = false;
}

static void world(world_t *w)
{
    memset(w, 0, sizeof *w);
    w->emu = fxemu_new();
    fxb_init(&w->br);
    w->esp_baud = w->own_baud = w->gx_baud = 9600;
    w->now = 100000;
}

static void test_unit(void)
{
    fxbridge_t z;
    fxb_init(&z);
    BCHECK(!fxb_active(&z, 5) && fxb_quiet(&z, 5, FXB_HOLD_MS));
    const uint8_t enq = 0x05;
    BCHECK(fxb_tap(&z, 10, 9600, &enq, 1) == 9600 && z.bursts == 1 && z.fwd == 1);
    BCHECK(fxb_active(&z, 10 + FXB_HOLD_MS - 1) && !fxb_active(&z, 10 + FXB_HOLD_MS));
    BCHECK(!fxb_quiet(&z, 10 + FXB_HOLD_MS - 1, 1000) && fxb_quiet(&z, 10 + FXB_HOLD_MS, 1000)); /* >= hold */
    BCHECK(fxb_tap(&z, 500, 9600, &enq, 1) == 9600 && z.bursts == 1); /* same burst */
    BCHECK(fxb_tap(&z, 500, 9600, &enq, 0) == 9600 && z.fwd == 2);     /* empty read: no burst, no time */
    /* a new burst takes the UART speed of that moment (the own session may have changed it) */
    BCHECK(fxb_tap(&z, 500 + FXB_HOLD_MS, 115200, &enq, 1) == 115200 && z.bursts == 2);
    /* clock wrap */
    fxb_init(&z);
    fxb_tap(&z, 0xFFFFFF00u, 9600, &enq, 1);
    BCHECK(fxb_active(&z, 0x00000100u) && !fxb_active(&z, 0xFFFFFF00u + FXB_HOLD_MS));
    /* A5 + ACK -> 115200; wait_ack in between */
    fxb_init(&z);
    const uint8_t a5[] = {0x02, 'A', '5', 0x03, '7', '9'}, ack = 0x06;
    fxb_tap(&z, 1, 9600, a5, sizeof a5);
    BCHECK(fxb_wait_ack(&z));
    BCHECK(fxb_resp(&z, &ack, 1) == 115200 && !fxb_wait_ack(&z) && z.sniff.follows == 1);
    /* after A5 + ACK the GX session keeps priority for FXB_HOLD_GX_MS */
    BCHECK(z.hold_ms == FXB_HOLD_GX_MS && fxb_active(&z, 1 + FXB_HOLD_MS) && !fxb_quiet(&z, 1 + FXB_HOLD_MS, FXB_HOLD_MS));
    BCHECK(fxb_quiet(&z, 1 + FXB_HOLD_GX_MS, FXB_HOLD_MS));
    /* once confirmed, a few junk bytes do not toggle; a long run does */
    const uint8_t junk[FXB_BAD_CONFIRMED] = {0};
    BCHECK(fxb_tap(&z, 2, 115200, junk, FXS_BAD_LIMIT) == 115200);
    BCHECK(fxb_tap(&z, 3, 115200, (const uint8_t *)"\x05", 1) == 115200); /* good byte resets */
    BCHECK(fxb_tap(&z, 4, 115200, junk, FXB_BAD_CONFIRMED) == 9600);
    /* a new burst after the long hold starts with the short hold and the normal limit */
    BCHECK(fxb_tap(&z, 4 + FXB_HOLD_GX_MS, 9600, &enq, 1) == 9600 && z.hold_ms == FXB_HOLD_MS &&
           z.sniff.bad_limit == FXS_BAD_LIMIT);
    /* plc_port feeds answers already in D1 before the next relayed chunk. A stale answer
     * digit fed after A5 would cancel the follow (shown first), fed before it does not. */
    fxb_init(&z);
    const uint8_t stale = '0';
    fxb_tap(&z, 1, 9600, a5, sizeof a5);
    fxb_resp(&z, &stale, 1);
    BCHECK(fxb_resp(&z, &ack, 1) == 9600); /* the hazard: a stale answer after A5 */
    fxb_init(&z);
    fxb_resp(&z, &stale, 1);
    fxb_tap(&z, 1, 9600, a5, sizeof a5);
    BCHECK(fxb_resp(&z, &ack, 1) == 115200);
}

static void test_relay_9600(void)
{
    world_t w;
    world(&w);
    fx_session_t gx, own;
    uint8_t v[4];
    w.emu->dev[0x4000 + 200] = 0x31;
    /* own session first */
    own_session(&own, &w);
    BCHECK(fx_open(&own) == FX_OK && fx_read(&own, 0x0080, 3, v) == FX_OK);
    /* GX through the bridge: works, every byte relayed */
    gx_session(&gx, &w, false);
    BCHECK(fx_open(&gx) == FX_OK);
    BCHECK(fx_read(&gx, 0x4000 + 200, 2, v) == FX_OK && v[0] == 0x31);
    BCHECK(w.br.fwd == w.relayed && w.relayed > 10 && w.br.bursts == 1);
    /* own session is refused while GX is active, and resumes after the silence */
    BCHECK(fx_read(&own, 0x0080, 3, v) == FX_ERR_FOREIGN && w.foreign > 0);
    w.now += FXB_HOLD_MS;
    own_session(&own, &w);
    BCHECK(fx_open(&own) == FX_OK && fx_read(&own, 0x0080, 3, v) == FX_OK);
    fxemu_free(w.emu);
}

static void test_relay_115200(void)
{
    world_t w;
    world(&w);
    fx_session_t gx, own;
    uint8_t v[4];
    gx_session(&gx, &w, true);
    BCHECK(fx_open(&gx) == FX_OK);
    /* GX sequence through the bridge: the PLC and both ESP UARTs went to 115200 */
    BCHECK(gx.baud == FX_BAUD_HIGH && w.emu->baud == 115200 && w.esp_baud == 115200);
    BCHECK(w.br.sniff.follows == 1 && w.emu->baud_frames == 2);
    BCHECK(fx_read(&gx, 0x0080, 3, v) == FX_OK);
    /* GX leaves; the PLC stays at 115200. Own session (pref 9600): probe at 115200 */
    w.now += FXB_HOLD_MS;
    own_session(&own, &w);
    fx_err_t e = fx_open(&own);
    BCHECK(e == FX_OK && own.baud == (FX_BAUD_SWITCH_COMPILED ? FX_BAUD_HIGH : FX_BAUD_LOW));
    BCHECK(fx_read(&own, 0x0080, 3, v) == FX_OK);
    BCHECK(w.esp_baud == 115200);
    /* GX again, trying 115200 first (like connect()): the bridge is already there */
    w.now += 10;
    gx_session(&gx, &w, true);
    uint32_t b0 = w.br.bursts;
    BCHECK(fx_open(&gx) == FX_OK && gx.baud == FX_BAUD_HIGH && w.br.bursts == b0 + 1);
    BCHECK(fx_read(&gx, 0x0080, 3, v) == FX_OK);
    fxemu_free(w.emu);
}

/* PLC at 115200, ESP still at 9600 (e.g. service mode: no own session): GX at 115200 is noise
 * for the tap; FXS_BAD_LIMIT junk bytes toggle the bridge to 115200 and GX gets through. */
static void test_relay_speed_recovery(void)
{
    world_t w;
    world(&w);
    w.emu->baud = 115200;
    w.gx_baud = 115200;
    const uint8_t enq = 0x05;
    for (int i = 0; i < (int)FXS_BAD_LIMIT; i++)
        gx_write(&w, &enq, 1); /* lost: decoded as junk at 9600 */
    BCHECK(w.esp_baud == 115200);
    fx_session_t gx;
    gx_session(&gx, &w, true);
    gx.baud = FX_BAUD_HIGH;
    uint8_t v[4];
    BCHECK(fx_open(&gx) == FX_OK && fx_read(&gx, 0x0080, 3, v) == FX_OK);
    fxemu_free(w.emu);
}

/* D27: a CPU with an unknown 0x0EE8 value. GX knows the answer; the relay learns the pair from
 * the frames it relays; the own session uses it only for that exact 0x0EE8 value. */
static void test_learn_pair(void)
{
    world_t w;
    world(&w);
    static const uint8_t guard[4] = {0x12, 0x34, 0x56, 0x78}, key[4] = {0xBB, 0x61, 0xD6, 0x5A}; /* GX function */
    memcpy(&w.emu->dev[0x0EE8], guard, 4);
    fx_session_t gx, own;
    uint8_t v[4], pair[8];
    /* own session without a learned pair: the computed key, the CPU follows */
    own_session(&own, &w);
    own.baud_pref = FX_BAUD_HIGH;
    own.baud_switch = true;
    BCHECK(fx_open(&own) == FX_OK);
    BCHECK(!FX_BAUD_SWITCH_COMPILED || (own.baud == FX_BAUD_HIGH && !memcmp(&w.emu->dev[0x0EEC], key, 4)));
    BCHECK(!FX_BAUD_SWITCH_COMPILED || (own.baud_guard_known && !memcmp(own.baud_guard_seen, guard, 4)));
    BCHECK(!fxb_take_learned(&w.br, pair));
    w.emu->baud = 9600; /* power cycle before the GX part; the node reopens at 9600 */
    own_set_baud(&w, 9600);
    memset(&w.emu->dev[0x0EEC], 0, 4);
    /* GX (knows the pair) through the relay */
    w.now += FXB_HOLD_MS;
    gx_session(&gx, &w, true);
    memcpy(gx.baud_learned, guard, 4);
    memcpy(gx.baud_learned + 4, key, 4);
    gx.baud_learned_set = true;
    BCHECK(fx_open(&gx) == FX_OK && gx.baud == FX_BAUD_HIGH && w.emu->baud == 115200);
    BCHECK(fxb_take_learned(&w.br, pair) && !memcmp(pair, guard, 4) && !memcmp(pair + 4, key, 4));
    BCHECK(!fxb_take_learned(&w.br, pair)); /* once */
    /* power cycle: PLC back at 9600; own session with the learned pair goes to 115200 itself */
    w.emu->baud = 9600;
    memset(&w.emu->dev[0x0EEC], 0, 4);
    w.now += FXB_HOLD_MS;
    own_session(&own, &w);
    own.baud_pref = FX_BAUD_HIGH;
    own.baud_switch = true;
    memcpy(own.baud_learned, pair, 8);
    own.baud_learned_set = true;
    BCHECK(fx_open(&own) == FX_OK && own.baud == FX_BAUD_HIGH && w.emu->baud == 115200);
    BCHECK(!memcmp(&w.emu->dev[0x0EEC], key, 4) && fx_read(&own, 0x0080, 3, v) == FX_OK);
    /* a corrupted relayed frame (bad sum) teaches nothing */
    fxbridge_t z;
    fxb_init(&z);
    const uint8_t rd[] = "\x02" "E000EE804\x03" "FE", ans[] = "\x02" "12345678\x03" "00",
                  wr[] = "\x02" "E100EEC04AABBCCDD\x03" "00";
    fxb_tap(&z, 1, 9600, rd, sizeof rd - 1);
    fxb_resp(&z, ans, sizeof ans - 1);
    fxb_tap(&z, 2, 9600, wr, sizeof wr - 1);
    BCHECK(!fxb_take_learned(&z, pair));
    fxemu_free(w.emu);
}

int bridge_tests(int *checks, int *failures)
{
    C = checks;
    F = failures;
    test_unit();
    test_relay_9600();
    test_relay_115200();
    test_relay_speed_recovery();
    test_learn_pair();
    printf("PASS bridge: relay 9600, 115200 follow, own session after silence, speed recovery, 115200 pair learned from GX\n");
    return 0;
}
