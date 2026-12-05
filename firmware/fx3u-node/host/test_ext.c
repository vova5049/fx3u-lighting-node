/* D23 (115200), D24 (tap speed follower), D26 (clock mailbox), D21 (firmware manifest). */
#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/ecdsa.h>
#include <openssl/obj_mac.h>
#include <stdio.h>
#include <string.h>

#include "fxemu.h"
#include "fxmanifest.h"
#include "fxproto.h"
#include "fxsniff.h"

static int *C, *F;
#define XCHECK(c)                                                                \
    do {                                                                         \
        (*C)++;                                                                  \
        if (!(c)) {                                                              \
            (*F)++;                                                              \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);         \
        }                                                                        \
    } while (0)

typedef struct {
    fxemu_t *emu;
    uint32_t now;
    int bauds; /* set_baud calls */
} xt_t;

static int x_write(void *c, const uint8_t *b, size_t n) { fxemu_feed(((xt_t *)c)->emu, b, n); return (int)n; }
static int x_read(void *c, uint8_t *b, size_t n, uint32_t timeout)
{
    xt_t *t = c;
    size_t k = fxemu_take(t->emu, b, n);
    if (!k)
        t->now += timeout;
    return (int)k;
}
static uint32_t x_now(void *c) { return ((xt_t *)c)->now; }
static void x_sleep(void *c, uint32_t ms) { ((xt_t *)c)->now += ms; }
static void x_flush(void *c)
{
    uint8_t j[256];
    while (fxemu_take(((xt_t *)c)->emu, j, sizeof j))
        ;
}
static int x_quiet(void *c, uint32_t ms) { ((xt_t *)c)->now += ms; return 0; }
static int x_baud(void *c, uint32_t b)
{
    xt_t *t = c;
    t->bauds++;
    fxemu_set_line_baud(t->emu, b);
    return 0;
}

static void open_session(fx_session_t *s, xt_t *t, bool high, bool allow)
{
    fx_transport_t tr = {t, x_write, x_read, x_now, x_sleep, x_flush, x_quiet, NULL, x_baud};
    fx_session_init(s, &tr, false);
    s->baud_pref = high ? FX_BAUD_HIGH : FX_BAUD_LOW;
    s->baud_switch = allow;
}

static void test_baud(void)
{
    fxemu_t *e = fxemu_new();
    xt_t t = {e, 0, 0};
    fx_session_t s;
    uint8_t v[4];
    /* frames: the two exact GX frames are recognized; nothing else; never by the plain filter */
    uint8_t f[40];
    fx_session_t fs;
    memset(&fs, 0, sizeof fs);
    size_t n = fx_frame("E100EEC04D02B0804", f, sizeof f);
    XCHECK(!fx_frame_baud_switch(&fs, f, n)); /* no switch in progress: the 0x0EEC write is closed */
    static const uint8_t k1[4] = {0xD0, 0x2B, 0x08, 0x04};
    memcpy(fs.baud_key, k1, 4);
    fs.baud_key_set = true;
    XCHECK(fx_frame_baud_switch(&fs, f, n) == (bool)FX_BAUD_SWITCH_COMPILED);
    XCHECK(!fx_frame_allowed(f, n, false));
    n = fx_frame("E100EEC04D02B0805", f, sizeof f);
    XCHECK(!fx_frame_baud_switch(&fs, f, n));
    n = fx_frame("A5", f, sizeof f);
    XCHECK(fx_frame_baud_switch(&fs, f, n) == (bool)FX_BAUD_SWITCH_COMPILED);
    n = fx_frame("A6", f, sizeof f);
    XCHECK(!fx_frame_baud_switch(&fs, f, n));
    /* key lookup: two built-in GX pairs, a learned pair only for its own 0x0EE8 value */
    uint8_t key[4];
    static const uint8_t g2[4] = {0x9B, 0x57, 0xEE, 0x71}, g3[4] = {0x12, 0x34, 0x56, 0x78};
    memset(&fs, 0, sizeof fs);
    XCHECK(fx_baud_key(&fs, g2, key) == (bool)FX_BAUD_SWITCH_COMPILED);
    XCHECK(!FX_BAUD_SWITCH_COMPILED || (key[0] == 0xC8 && key[3] == 0x30));
    /* any other CPU: the GX function (PLC1 0x0EE8 21C3BB8D -> 632BBCE4) */
    static const uint8_t g4[4] = {0x21, 0xC3, 0xBB, 0x8D};
    XCHECK(fx_baud_key(&fs, g4, key) == (bool)FX_BAUD_SWITCH_COMPILED);
    XCHECK(!FX_BAUD_SWITCH_COMPILED || (key[0] == 0x63 && key[1] == 0x2B && key[2] == 0xBC && key[3] == 0xE4));
    static const uint8_t lp[8] = {0x12, 0x34, 0x56, 0x78, 0xAA, 0xBB, 0xCC, 0xDD};
    memcpy(fs.baud_learned, lp, 8);
    fs.baud_learned_set = true;
    XCHECK(fx_baud_key(&fs, g3, key) == (bool)FX_BAUD_SWITCH_COMPILED);
    XCHECK(!FX_BAUD_SWITCH_COMPILED || key[0] == 0xAA);

    /* 1. 9600 -> 115200 with the GX sequence */
    open_session(&s, &t, true, true);
    XCHECK(fx_open(&s) == FX_OK);
    XCHECK(s.baud == FX_BAUD_HIGH && s.baud_err == FX_OK && e->baud == 115200 && e->baud_frames == 2);
    XCHECK(e->dev[0x0EEC] == 0xD0 && e->dev[0x0EED] == 0x2B && e->dev[0x0EEE] == 0x08 && e->dev[0x0EEF] == 0x04);
    XCHECK(fx_read(&s, 0x0080, 3, v) == FX_OK);
    /* 2. new session, PLC still at 115200: the first probe works, no new switch frames */
    open_session(&s, &t, true, true);
    XCHECK(fx_open(&s) == FX_OK && s.baud == FX_BAUD_HIGH && e->baud_frames == 2);
    /* 2b. pref 9600 but the PLC is still at 115200: the session still opens there */
    open_session(&s, &t, false, false);
    XCHECK(fx_open(&s) == FX_OK && s.baud == (FX_BAUD_SWITCH_COMPILED ? FX_BAUD_HIGH : FX_BAUD_LOW) &&
           e->baud_frames == 2);
    /* 3. PLC back at 9600 (power cycle), pref 9600: plain qualified path */
    e->baud = 9600;
    open_session(&s, &t, false, true);
    XCHECK(fx_open(&s) == FX_OK && s.baud == FX_BAUD_LOW && e->baud_frames == 2);
    fxemu_free(e);

    /* 4. another 0x0EE8 value: the computed key, the CPU follows */
    e = fxemu_new();
    t.emu = e;
    fxemu_set_fault(e, EMU_F_BAUD_GUARD, 1);
    open_session(&s, &t, true, true);
    XCHECK(fx_open(&s) == FX_OK);
    XCHECK(!FX_BAUD_SWITCH_COMPILED || (s.baud == FX_BAUD_HIGH && e->baud_frames == 2));
    XCHECK(fx_read(&s, 0x0080, 3, v) == FX_OK);
    fxemu_free(e);

    /* 4b. A learned pair goes before the computed key; a wrong key: the CPU does not
     * follow, the session ends at a confirmed 9600 */
    e = fxemu_new();
    t.emu = e;
    open_session(&s, &t, true, true);
    memcpy(s.baud_learned, e->dev + 0x0EE8, 4);
    memset(s.baud_learned + 4, 0x5A, 4);
    s.baud_learned_set = true;
    /* the table pair for this guard wins over a learned one, so use a guard outside the table */
    e->dev[0x0EE8] = 0x01;
    s.baud_learned[0] = 0x01;
    XCHECK(fx_open(&s) == FX_OK && s.baud == FX_BAUD_LOW && e->baud == 9600);
    XCHECK(!FX_BAUD_SWITCH_COMPILED || (e->dev[0x0EEC] == 0x5A && e->baud_frames == 2));
    XCHECK(fx_read(&s, 0x0080, 3, v) == FX_OK);
    fxemu_free(e);

    /* 5. A5 ACKed but the PLC stays at 9600: back to 9600, session usable */
    e = fxemu_new();
    t.emu = e;
    fxemu_set_fault(e, EMU_F_BAUD_NO_SWITCH, 1);
    open_session(&s, &t, true, true);
    XCHECK(fx_open(&s) == FX_OK && s.baud == FX_BAUD_LOW);
    XCHECK(s.baud_err == (FX_BAUD_SWITCH_COMPILED ? FX_ERR_STATE : FX_ERR_STATE));
    XCHECK(fx_read(&s, 0x0080, 3, v) == FX_OK && !s.sync_uncertain);
    fxemu_free(e);

    /* 6. switch not permitted at run time: only harmless ENQ probes, no write frames */
    e = fxemu_new();
    t.emu = e;
    open_session(&s, &t, true, false);
    XCHECK(fx_open(&s) == FX_OK && s.baud == FX_BAUD_LOW && e->baud_frames == 0);
    fxemu_free(e);
}

static void test_sniff(void)
{
    fxsniff_t z;
    fxsniff_init(&z);
    static const uint8_t a5[] = {0x02, 'A', '5', 0x03, '7', '9'};
    static const uint8_t ack = 0x06, junk[] = {0x00, 0x80, 0xFE, 0x7F};
    XCHECK(fxsniff_feed(&z, true, a5, sizeof a5) == FX_BAUD_LOW);
    XCHECK(fxsniff_feed(&z, false, &ack, 1) == FX_BAUD_HIGH && z.follows == 1);
    XCHECK(fxsniff_feed(&z, false, (const uint8_t *)"\x02" "F75E\x03" "FA", 8) == FX_BAUD_HIGH);
    XCHECK(fxsniff_feed(&z, true, junk, 3) == FX_BAUD_HIGH);
    XCHECK(fxsniff_feed(&z, true, junk + 3, 1) == FX_BAUD_LOW && z.switches == 2);
    /* ACK without a preceding A5 does not switch */
    XCHECK(fxsniff_feed(&z, false, &ack, 1) == FX_BAUD_LOW);
    /* A5 then another CPU byte before the ACK: no switch */
    fxsniff_feed(&z, true, a5, sizeof a5);
    fxsniff_feed(&z, true, (const uint8_t *)"\x05", 1);
    XCHECK(fxsniff_feed(&z, false, &ack, 1) == FX_BAUD_LOW);
    XCHECK(fxsniff_in_alphabet('F') && !fxsniff_in_alphabet('a') && !fxsniff_in_alphabet(0x7F));
}

static void test_clock(void)
{
    fxemu_t *e = fxemu_new();
    xt_t t = {e, 0, 0};
    fx_session_t s;
    open_session(&s, &t, false, false);
    XCHECK(fx_open(&s) == FX_OK);
    uint16_t w[8] = {26, 12, 2, 13, 45, 30, 3, 1};
    /* no mailbox configured: refused before transmission */
    XCHECK(fx_write_d(&s, 100, w, 8) == FX_ERR_WRITE_DISABLED);
    s.clk_base = 100;
    uint8_t f[64];
    size_t n = fx_frame("110C810" "1A000C0002000D002D001E0003000100", f, sizeof f);
    XCHECK(fx_frame_clock(&s, f, n) == (bool)FX_CLOCK_COMPILED);
    n = fx_frame("110D802" "0100", f, sizeof f); /* D108, one word after the mailbox */
    XCHECK(!fx_frame_clock(&s, f, n));
    n = fx_frame("110C602" "0100", f, sizeof f); /* D99, one word before */
    XCHECK(!fx_frame_clock(&s, f, n));
    n = fx_frame("110C901" "01", f, sizeof f); /* odd address / byte count */
    XCHECK(!fx_frame_clock(&s, f, n));
    XCHECK(!fx_frame_allowed(f, n, true)); /* the plain filter never passes '1' */
    fx_err_t r = fx_write_d(&s, 100, w, 8);
    if (FX_CLOCK_COMPILED) {
        XCHECK(r == FX_OK);
        XCHECK(e->dev[0x10C8] == 26 && e->dev[0x10C9] == 0 && e->dev[0x10D6] == 1);
        XCHECK(fx_write_d(&s, 107, w, 2) == FX_ERR_WRITE_DISABLED); /* D107..D108 crosses the end */
        XCHECK(fx_write_d(&s, 127, w, 2) == FX_ERR_WRITE_DISABLED); /* outside every window */
        XCHECK(fx_write_d(&s, 594, w, 2) == FX_ERR_RANGE);
    } else {
        XCHECK(r == FX_ERR_WRITE_DISABLED);
    }
    fxemu_free(e);
}

static void put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

static const char *g_ver = "fw-1";
static size_t fw(uint8_t *o, EC_KEY *k, const char *st, uint8_t flags, uint32_t seq, const char *proj, const char *url)
{
    memset(o, 0, FXM_HEADER_LEN + FXM_SIG_LEN);
    memcpy(o, "FXF1", 4);
    strncpy((char *)o + 4, st, FXM_STATION_LEN);
    o[20] = flags;
    put32(o + 24, seq);
    put32(o + 28, 900000);
    memset(o + 32, 0x5A, 32);
    strncpy((char *)o + 64, proj, 32);
    strncpy((char *)o + 96, g_ver, 32);
    uint8_t h[32];
    fx_sha256(o, FXM_HEADER_LEN, h);
    ECDSA_SIG *sig = ECDSA_do_sign(h, 32, k);
    const BIGNUM *r, *s;
    ECDSA_SIG_get0(sig, &r, &s);
    BN_bn2binpad(r, o + FXM_HEADER_LEN, 32);
    BN_bn2binpad(s, o + FXM_HEADER_LEN + 32, 32);
    ECDSA_SIG_free(sig);
    size_t ul = strlen(url);
    memcpy(o + FXM_HEADER_LEN + FXM_SIG_LEN, url, ul);
    return FXM_HEADER_LEN + FXM_SIG_LEN + ul;
}

static void test_fw_manifest(void)
{
    EC_KEY *k = EC_KEY_new_by_curve_name(NID_X9_62_prime256v1);
    EC_KEY_generate_key(k);
    uint8_t pub[65];
    EC_POINT_point2oct(EC_KEY_get0_group(k), EC_KEY_get0_public_key(k), POINT_CONVERSION_UNCOMPRESSED, pub, 65, NULL);
    uint8_t b[512];
    fxm_firmware_t m;
    const char *u = "http://192.0.2.11:8123/local/fx3u-node.bin";
    size_t n = fw(b, k, "plc1", 0, 3, "fx3u_node", u);
    XCHECK(fxm_parse_firmware(b, n, pub, "plc1", 2, FXF_FLAG_TX | FXF_FLAG_BAUD, &m) == FXM_OK);
    XCHECK(m.seq == 3 && m.image_size == 900000 && !strcmp(m.url, u) && !strcmp(m.version, "fw-1"));
    XCHECK(fxm_parse_firmware(b, n, pub, "plc1", 3, 0, &m) == FXM_ERR_SEQ);
    XCHECK(fxm_parse_firmware(b, n, pub, "plc2", 0, 0, &m) == FXM_ERR_STATION);
    n = fw(b, k, "*", 0, 3, "fx3u_node", u);
    XCHECK(fxm_parse_firmware(b, n, pub, "plc2", 0, 0, &m) == FXM_OK);
    n = fw(b, k, "plc1", FXF_FLAG_TX | FXF_FLAG_WRITE, 4, "fx3u_node", u);
    XCHECK(fxm_parse_firmware(b, n, pub, "plc1", 0, FXF_FLAG_TX | FXF_FLAG_BAUD, &m) == FXM_ERR_FLAGS); /* D20 */
    n = fw(b, k, "plc1", 0, 4, "other_app", u);
    XCHECK(fxm_parse_firmware(b, n, pub, "plc1", 0, 7, &m) == FXM_ERR_MAGIC);
    n = fw(b, k, "plc1", 0, 4, "fx3u_node", "ftp://x/y.bin");
    XCHECK(fxm_parse_firmware(b, n, pub, "plc1", 0, 7, &m) == FXM_ERR_URL);
    n = fw(b, k, "plc1", 0, 4, "fx3u_node", "http://a b/c");
    XCHECK(fxm_parse_firmware(b, n, pub, "plc1", 0, 7, &m) == FXM_ERR_URL);
    n = fw(b, k, "plc1", 0, 4, "fx3u_node", "https://h/fw.bin"); /* no CA bundle */
    XCHECK(fxm_parse_firmware(b, n, pub, "plc1", 0, 7, &m) == FXM_ERR_URL);
    n = fw(b, k, "plc1", FXF_FLAG_TX | FXF_FLAG_CLOCK, 4, "fx3u_node", u); /* no CLOCK in this build */
    XCHECK(fxm_parse_firmware(b, n, pub, "plc1", 0, FXF_FLAG_TX, &m) == FXM_ERR_FLAGS);
    XCHECK(fxm_parse_firmware(b, n, pub, "plc1", 0, FXF_FLAG_TX | FXF_FLAG_CLOCK, &m) == FXM_OK);
    g_ver = "v\"1"; /* version goes into HA JSON */
    n = fw(b, k, "plc1", 0, 4, "fx3u_node", u);
    XCHECK(fxm_parse_firmware(b, n, pub, "plc1", 0, 7, &m) == FXM_ERR_MAGIC);
    g_ver = "fw-1";
    n = fw(b, k, "plc1", 0, 4, "fx3u_node", u);
    b[30] ^= 1; /* size inside the signed header */
    XCHECK(fxm_parse_firmware(b, n, pub, "plc1", 0, 7, &m) == FXM_ERR_SIGNATURE);
    EC_KEY_free(k);
}

int ext_tests(int *checks, int *failures)
{
    C = checks;
    F = failures;
    int before = *failures;
    test_baud();
    test_sniff();
    test_clock();
    test_fw_manifest();
    printf("%s ext: 115200 (compiled=%d), tap follower, clock mailbox (compiled=%d), firmware manifest\n",
           *failures == before ? "PASS" : "FAIL", FX_BAUD_SWITCH_COMPILED, FX_CLOCK_COMPILED);
    return 0;
}
