/* the flashed TX configuration (FX_CORE_BAUD_SWITCH + FX_CORE_CLOCK_SET + FX_CORE_MAILBOX, no
 * FX_CORE_WRITE_ALLOWED): only A5 and the 0x0EEC write with the value chosen for the switch in
 * progress leave the device; program write, STOP and RUN never do. */
#include <stdio.h>
#include <string.h>

#include "fxproto.h"

static int sent;
static int w(void *c, const uint8_t *b, size_t n) { (void)c; (void)b; sent += (int)n; return (int)n; }
static int r(void *c, uint8_t *b, size_t n, uint32_t t) { (void)c; (void)n; (void)t; b[0] = 6; return 1; }
static uint32_t now(void *c) { (void)c; return 0; }
static void sl(void *c, uint32_t m) { (void)c; (void)m; }
static void fl(void *c) { (void)c; }

static int ex(fx_session_t *s, const char *p)
{
    uint8_t f[64];
    size_t n = fx_frame(p, f, sizeof f);
    int before = sent;
    s->sync_uncertain = false;
    fx_exchange(s, f, n);
    return sent != before;
}

int main(void)
{
    fx_transport_t t = {NULL, w, r, now, sl, fl, NULL, NULL, NULL};
    fx_session_t s;
    fx_session_init(&s, &t, true); /* the caller asks for writes; the build must refuse them */
    s.baud_switch = true;
    int bad = s.write_enabled;
    bad += ex(&s, "E100EEC04D02B0804"); /* 0x0EEC outside a switch */
    s.baud_key_set = true;
    s.baud_key[0] = 0xD0, s.baud_key[1] = 0x2B, s.baud_key[2] = 0x08, s.baud_key[3] = 0x04;
    bad += ex(&s, "E100EEC04D02B0805") + ex(&s, "E100EEC08D02B0804D02B0804") + ex(&s, "E100EED04D02B0804");
    bad += !ex(&s, "E100EEC04D02B0804");
    s.baud_key_set = false;
    bad += ex(&s, "E72560") + ex(&s, "E82560") + ex(&s, "E11805C01AB") + ex(&s, "E108000020000");
    bad += !ex(&s, "A5");
#ifdef FX_CORE_MAILBOX
    /* links (vspace v3.1): only D36..D39 / foreign copy block, only when armed */
    const char *req = "11048080100000000000000";
    bad += ex(&s, req);                       /* links off */
    s.link_me = 1;
    bad += ex(&s, req);                       /* not armed (no signature) */
    s.link_armed = true;
    bad += !ex(&s, req);
    bad += ex(&s, "110701001000200030004000500060007000800"); /* D56..D63: own copy slot, 8 words */
    bad += !ex(&s, "110601001000200030004000500060007000800"); /* D48..D55: other station */
    bad += ex(&s, "1100002" "0100");          /* D0 */
    bad += ex(&s, "E72560") + ex(&s, "E11805C01AB"); /* program write / RUN still refused */
#endif
    printf("%s TX no-write build: %d problems\n", bad ? "FAIL" : "PASS", bad);
    return bad ? 1 : 0;
}
