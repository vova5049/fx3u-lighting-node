/* Core compiled WITHOUT FX_CORE_WRITE_ALLOWED (as flashed): no write path exists. */
#include <stdio.h>
#include <string.h>

#include "fxdeploy.h"
#include "fxproto.h"

static int sent;
static int w(void *c, const uint8_t *b, size_t n) { (void)c; (void)b; sent += (int)n; return (int)n; }
static int r(void *c, uint8_t *b, size_t n, uint32_t t) { (void)c; (void)b; (void)n; (void)t; return 0; }
static uint32_t now(void *c) { (void)c; return 0; }
static void sl(void *c, uint32_t m) { (void)c; (void)m; }
static void fl(void *c) { (void)c; }

static int frame_ok(const char *p)
{
    uint8_t f[64];
    size_t n = fx_frame(p, f, sizeof f);
    return fx_frame_allowed(f, n, true);
}

int main(void)
{
    int bad = 0;
    bad += frame_ok("E72560") || frame_ok("E82560") || frame_ok("E11805C01AB");
    bad += !frame_ok("0008003") || !frame_ok("F50100060");
    fx_transport_t t = {NULL, w, r, now, sl, fl, NULL, NULL, NULL};
    fx_session_t s;
    fx_session_init(&s, &t, true); /* run-time request for write must not matter */
    bad += s.write_enabled;
    uint8_t blk[FX_BLOCK] = {0};
    bad += fx_set_running(&s, false) != FX_ERR_WRITE_DISABLED;
    bad += fx_write_block(&s, 0, blk) != FX_ERR_WRITE_DISABLED;
    static uint8_t a[FX_REGION_LEGACY], b2[FX_REGION_LEGACY], c[FX_REGION_LEGACY];
    uint8_t sha[32] = {0};
    fx_deploy_report_t rep;
    bad += fx_deploy(&s, false, a, sizeof a, sha, b2, c, NULL, &rep) != FX_ERR_WRITE_DISABLED;
    fx_recover_report_t rr;
    bad += fx_recover(&s, false, a, b2, sizeof a, c, NULL, &rr) != FX_ERR_WRITE_DISABLED;
    /* D23/D26 frames do not exist without their compile flags */
    uint8_t f[64];
    size_t n = fx_frame("E100EEC04D02B0804", f, sizeof f);
    s.baud_key_set = true;
    s.baud_key[0] = 0xD0, s.baud_key[1] = 0x2B, s.baud_key[2] = 0x08, s.baud_key[3] = 0x04;
    bad += fx_frame_baud_switch(&s, f, n);
    s.baud_key_set = false;
    s.clk_base = 100;
    n = fx_frame("110C802" "1A00", f, sizeof f);
    bad += fx_frame_clock(&s, f, n);
    uint16_t wd[1] = {1};
    bad += fx_write_d(&s, 100, wd, 1) != FX_ERR_WRITE_DISABLED;
    s.baud_switch = true;
    bad += fx_switch_baud_high(&s) != FX_ERR_WRITE_DISABLED;
    s.link_me = 1;
    s.link_armed = true;
    n = fx_frame("11048080100000000000000", f, sizeof f); /* request ON zone 0 (D36..D39) */
    bad += fx_frame_box(&s, f, n);
    bad += sent != 0;
    printf("%s no-write build: %d problems, %d bytes sent\n", bad ? "FAIL" : "PASS", bad, sent);
    return bad ? 1 : 0;
}
