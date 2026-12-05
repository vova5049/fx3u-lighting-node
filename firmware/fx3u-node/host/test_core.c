/* Host tests for fxcore. Build: scripts/host_test.sh (ASan/UBSan).
 *   test_core               run all unit tests and scenarios
 *   test_core trace NAME F  run one deploy scenario, write TX hex lines to F (differential test)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fxdeploy.h"
#include "fxemu.h"
#include "fxmanifest.h"
#include "fxproto.h"

int fxemu_setup_scenario(fxemu_t *e, const char *name, uint8_t *candidate, uint32_t *size,
                         uint8_t expected[32], int *layout16k);

static int failures, checks;
#define CHECK(c)                                                                 \
    do {                                                                         \
        checks++;                                                                \
        if (!(c)) {                                                              \
            failures++;                                                          \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);         \
        }                                                                        \
    } while (0)

/* ---- transport bound to the emulator, fake clock ---- */
typedef struct {
    fxemu_t *emu;
    uint32_t now;
    FILE *trace;
    int foreign_after_writes; /* >0: after this many writes the line shows a foreign master */
    int writes;
    size_t sent;
} emu_tr_t;

static int tr_write(void *c, const uint8_t *b, size_t n)
{
    emu_tr_t *t = c;
    t->writes++;
    t->sent += n;
    fxemu_feed(t->emu, b, n);
    return (int)n;
}
static int tr_read(void *c, uint8_t *b, size_t n, uint32_t timeout)
{
    emu_tr_t *t = c;
    if (t->foreign_after_writes && t->writes >= t->foreign_after_writes)
        return -FX_ERR_FOREIGN;
    size_t k = fxemu_take(t->emu, b, n);
    if (!k)
        t->now += timeout;
    return (int)k;
}
static int tr_quiet(void *c, uint32_t ms)
{
    emu_tr_t *t = c;
    t->now += ms;
    if (t->foreign_after_writes && t->writes >= t->foreign_after_writes)
        return -FX_ERR_FOREIGN;
    return 0;
}
static uint32_t tr_now(void *c) { return ((emu_tr_t *)c)->now; }
static void tr_sleep(void *c, uint32_t ms) { ((emu_tr_t *)c)->now += ms; }
static void tr_flush(void *c)
{
    uint8_t junk[512];
    while (fxemu_take(((emu_tr_t *)c)->emu, junk, sizeof junk))
        ;
}
static void tr_trace(void *c, const uint8_t *tx, size_t n, const uint8_t *rx, size_t rn, fx_err_t e)
{
    (void)rx;
    (void)rn;
    emu_tr_t *t = c;
    if (!t->trace || e == FX_ERR_WRITE_DISABLED || e == FX_ERR_SYNC)
        return; /* only frames that reached the wire */
    for (size_t i = 0; i < n; i++)
        fprintf(t->trace, "%02x", tx[i]);
    fputc('\n', t->trace);
}

static void session(fx_session_t *s, emu_tr_t *t, bool write)
{
    fx_transport_t tr = {t, tr_write, tr_read, tr_now, tr_sleep, tr_flush, tr_quiet, tr_trace, NULL};
    fx_session_init(s, &tr, write);
}

/* ---- unit tests ---- */
static void test_frames(void)
{
    uint8_t f[64];
    size_t n = fx_frame("0008003", f, sizeof f);
    CHECK(n == 11 && memcmp(f, "\x02" "0008003\x03" "5E", 11) == 0);
    n = fx_frame("000A003", f, sizeof f);
    CHECK(memcmp(f, "\x02" "000A003\x03" "67", 11) == 0);
    n = fx_frame("010C804", f, sizeof f);
    CHECK(memcmp(f, "\x02" "010C804\x03" "73", 11) == 0);
    n = fx_frame("E01805CFE", f, sizeof f);
    CHECK(memcmp(f, "\x02" "E01805CFE\x03" "14", 13) == 0);
    const uint8_t *b;
    size_t bl;
    CHECK(fx_payload((const uint8_t *)"\x02" "F75E\x03" "FA", 8, &b, &bl) != FX_OK ||
          (bl == 4 && memcmp(b, "F75E", 4) == 0));
    uint8_t r[16];
    n = fx_frame("F75E", r, sizeof r);
    CHECK(fx_payload(r, n, &b, &bl) == FX_OK && bl == 4);
    r[n - 1] ^= 1;
    CHECK(fx_payload(r, n, &b, &bl) == FX_ERR_CHECKSUM);
    CHECK(fx_payload((const uint8_t *)"\x06", 1, &b, &bl) == FX_ERR_FRAME);
}

static bool allowed(const char *payload, bool write)
{
    uint8_t f[600];
    size_t n = fx_frame(payload, f, sizeof f);
    return fx_frame_allowed(f, n, write);
}

static void test_filter(void)
{
    static const uint8_t enq = 5;
    CHECK(fx_frame_allowed(&enq, 1, false));
    CHECK(allowed("0008003", false));
    CHECK(allowed("E01805CFE", false));
    CHECK(allowed("E0180005C", false));
    CHECK(allowed("F50100060", false));
    /* D16: everything else refused without write */
    CHECK(!allowed("E72560", false));
    CHECK(!allowed("E82560", false));
    CHECK(!allowed("E11805C0200", false) && !allowed("E11805C01AB", false));
    CHECK(!allowed("E7006F", false) && !allowed("E8006F", false));
    CHECK(!allowed("10C000400000000", false));
    CHECK(!allowed("FC1805C00020002ABCD", false));
    CHECK(!allowed("F8", false));
    /* whole-frame validation */
    CHECK(!allowed("000800G", false));     /* non hex */
    CHECK(!allowed("0008003X", false));    /* wrong length */
    CHECK(!allowed("0008000", false));     /* count 0 */
    CHECK(!allowed("e01805cfe", false));   /* lower case */
    uint8_t f[32];
    size_t n = fx_frame("0008003", f, sizeof f);
    f[n - 1] ^= 1;
    CHECK(!fx_frame_allowed(f, n, false)); /* bad checksum */
    n = fx_frame("0008003", f, sizeof f);
    f[n] = 'Z';
    CHECK(!fx_frame_allowed(f, n + 1, false)); /* trailing byte */
    f[0] = 0x01;
    CHECK(!fx_frame_allowed(f, n, false));     /* no STX */
    CHECK(!fx_frame_allowed(f, 0, false));
    /* with write enabled: only program-region E1 and STOP/RUN */
    CHECK(allowed("E72560", true) && allowed("E82560", true));
    CHECK(allowed("E11805C01AB", true));
    CHECK(!allowed("E11805C02AB", true));  /* length mismatch */
    CHECK(!allowed("E1080000100", true));  /* outside program region */
    CHECK(!allowed("E10880001FF", true));  /* device area write */
    CHECK(!allowed("E11FD5C0100", true) && allowed("E11FD5B0100", true)); /* region end 0x1FD5C */
    CHECK(!allowed("E7006F", true));        /* FORCE stays refused */
}

static void test_write_disabled_session(void)
{
    emu_tr_t t = {fxemu_new(), 0, NULL, 0, 0, 0};
    fx_session_t s;
    session(&s, &t, false);
    CHECK(fx_open(&s) == FX_OK);
    size_t sent = t.sent;
    CHECK(fx_set_running(&s, false) == FX_ERR_WRITE_DISABLED);
    uint8_t blk[FX_BLOCK] = {0};
    CHECK(fx_write_block(&s, 0, blk) == FX_ERR_WRITE_DISABLED);
    CHECK(t.sent == sent);            /* nothing reached the wire */
    CHECK(!s.sync_uncertain);
    CHECK(fxemu_get_run(t.emu));
    /* full deploy refuses before STOP and leaves the PLC untouched */
    static uint8_t cand[FX_REGION_16K], before[FX_REGION_16K], scr[FX_REGION_16K], orig[FX_REGION_16K];
    uint32_t size;
    uint8_t exp[32];
    int big;
    fxemu_free(t.emu);
    t.emu = fxemu_new();
    fxemu_setup_scenario(t.emu, "ok", cand, &size, exp, &big);
    fxemu_get_prog(t.emu, orig, size);
    session(&s, &t, false);
    CHECK(fx_open(&s) == FX_OK);
    size_t sent0 = t.sent;
    fx_deploy_report_t r;
    fx_err_t e = fx_deploy(&s, false, cand, size, exp, before, scr, NULL, &r);
    CHECK(e == FX_ERR_WRITE_DISABLED && !r.touched && !r.ok);
    CHECK(t.sent == sent0);
    fxemu_get_prog(t.emu, scr, size);
    CHECK(memcmp(scr, orig, size) == 0 && fxemu_get_run(t.emu));
    fxemu_free(t.emu);
}

static void test_cpu_profile(void)
{
    emu_tr_t t = {fxemu_new(), 0, NULL, 0, 0, 0};
    fxemu_set_fault(t.emu, EMU_F_CPU_VERSION, 1);
    fx_session_t s;
    session(&s, &t, true);
    CHECK(fx_open(&s) == FX_ERR_CPU_PROFILE);
    fxemu_free(t.emu);
    /* FX3U 3.21 (D8001 = 24321, PLC1) is accepted */
    emu_tr_t t2 = {fxemu_new(), 0, NULL, 0, 0, 0};
    t2.emu->dev[0x0E02] = 0x01;
    t2.emu->dev[0x0E03] = 0x5F;
    session(&s, &t2, true);
    CHECK(fx_open(&s) == FX_OK);
    fxemu_free(t2.emu);
}

/* ---- deploy scenarios ---- */
typedef struct {
    const char *name;
    bool ok;
    fx_err_t err;
    bool recovered;
    int final_mode; /* expected mode */
    int image;      /* 1 candidate, 0 base in PLC afterwards */
} expect_t;

static int run_scenario(const char *name, FILE *trace, fx_deploy_report_t *rep, uint8_t *plc,
                        uint8_t *base, uint8_t *cand, uint32_t *psize, bool *run)
{
    static uint8_t before[FX_REGION_16K], scr[FX_REGION_16K];
    emu_tr_t t = {fxemu_new(), 0, trace, 0, 0, 0};
    uint8_t exp[32];
    int big;
    int rc = fxemu_setup_scenario(t.emu, name, cand, psize, exp, &big);
    if (rc) {
        fxemu_free(t.emu);
        return rc;
    }
    fxemu_get_prog(t.emu, base, *psize);
    fx_session_t s;
    session(&s, &t, true);
    fx_err_t e = fx_open(&s);
    if (!e && big) /* as the fx3u CLI and the app: qualify before deploy */
        e = fx_qualify_full_region(&s);
    if (!e)
        fx_deploy(&s, big, cand, *psize, exp, before, scr, NULL, rep);
    else
        rep->error = e;
    fxemu_get_prog(t.emu, plc, *psize);
    *run = fxemu_get_run(t.emu);
    fxemu_free(t.emu);
    return 0;
}

static void test_scenarios(void)
{
    static const expect_t ex[] = {
        {"ok", true, FX_OK, false, FX_MODE_RUN, 1},
        {"ok_16k", true, FX_OK, false, FX_MODE_RUN, 1},
        {"enq_nak2", true, FX_OK, false, FX_MODE_RUN, 1},
        {"stop_ignored", false, FX_ERR_STATE, false, FX_MODE_RUN, 0},
        {"run_ignored", false, FX_ERR_STATE, false, FX_MODE_STOP, 0},
        {"write_flip", false, FX_ERR_VERIFY, true, FX_MODE_RUN, 0},
        {"badsum_write", false, FX_ERR_CHECKSUM, true, FX_MODE_RUN, 0},
        {"silent_write", false, FX_ERR_TIMEOUT, true, FX_MODE_RUN, 0},
        {"nak_write", false, FX_ERR_NAK, true, FX_MODE_RUN, 0},
        {"not_run", false, FX_ERR_STATE, false, FX_MODE_UNKNOWN, 0},
        {"preflight", false, FX_ERR_PREFLIGHT, false, FX_MODE_UNKNOWN, 0},
        {"silent_write_16k", false, FX_ERR_TIMEOUT, true, FX_MODE_RUN, 0},
    };
    static uint8_t plc[FX_REGION_16K], base[FX_REGION_16K], cand[FX_REGION_16K];
    for (size_t i = 0; i < sizeof ex / sizeof ex[0]; i++) {
        fx_deploy_report_t r;
        memset(&r, 0, sizeof r);
        uint32_t size;
        bool run;
        int rc = run_scenario(ex[i].name, NULL, &r, plc, base, cand, &size, &run);
        if (rc == 1) {
            printf("SKIP %s (FX_HEADER_BIN not set)\n", ex[i].name);
            continue;
        }
        CHECK(rc == 0);
        int before_fail = failures;
        CHECK(r.ok == ex[i].ok);
        CHECK(r.error == ex[i].err);
        CHECK(r.recovered == ex[i].recovered);
        CHECK(r.final_mode == ex[i].final_mode);
        CHECK(memcmp(plc, ex[i].image ? cand : base, size) == 0);
        if (ex[i].final_mode != FX_MODE_UNKNOWN)
            CHECK(run == (ex[i].final_mode == FX_MODE_RUN));
        else
            CHECK(run == (strcmp(ex[i].name, "not_run") != 0)); /* untouched: state as before */
        printf("%s %s err=%s recovered=%d final=%d dirty=%u\n", failures == before_fail ? "PASS" : "FAIL",
               ex[i].name, fx_err_name(r.error), r.recovered, r.final_mode, (unsigned)r.dirty_blocks);
    }
}

/* ---- D17 recover ---- */
static void test_recover(void)
{
    static uint8_t base[FX_REGION_16K], cand[FX_REGION_16K], scr[FX_REGION_16K], plc[FX_REGION_16K];
    uint32_t size;
    uint8_t exp[32];
    int big;
    struct {
        const char *what;
        int mutate; /* 0 base, 1 candidate, 2 mixed, 3 garbage on dirty block, 4 foreign change */
        bool stopped;
        fx_recover_outcome_t out;
        int image; /* 0 base, 1 candidate, -1 unchanged */
    } cases[] = {
        {"base RUN", 0, false, FX_RECOVER_BASE_KEPT, 0},
        {"cand RUN", 1, false, FX_RECOVER_CANDIDATE_KEPT, 1},
        {"cand STOP", 1, true, FX_RECOVER_CANDIDATE_KEPT, 1},
        {"base STOP", 0, true, FX_RECOVER_BASE_KEPT, 0},
        {"mixed STOP", 2, true, FX_RECOVER_BASE_RESTORED, 0},
        {"garbage on dirty", 3, true, FX_RECOVER_BASE_RESTORED, 0},
        {"foreign change", 4, true, FX_RECOVER_REFUSED, -1},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        emu_tr_t t = {fxemu_new(), 0, NULL, 0, 0, 0};
        fxemu_setup_scenario(t.emu, "ok", cand, &size, exp, &big);
        fxemu_get_prog(t.emu, base, size);
        memcpy(plc, base, size);
        if (cases[i].mutate == 1)
            memcpy(plc, cand, size);
        if (cases[i].mutate == 2)
            memcpy(plc + 3 * FX_BLOCK, cand + 3 * FX_BLOCK, FX_BLOCK);
        if (cases[i].mutate == 3)
            memset(plc + 10 * FX_BLOCK, 0x00, FX_BLOCK);
        if (cases[i].mutate == 4)
            plc[5 * FX_BLOCK] ^= 0xFF;
        uint8_t keep[FX_REGION_16K];
        memcpy(keep, plc, size);
        fxemu_set_prog(t.emu, plc, size);
        fxemu_set_run(t.emu, !cases[i].stopped);
        fx_session_t s;
        session(&s, &t, true);
        CHECK(fx_open(&s) == FX_OK);
        fx_recover_report_t r;
        fx_recover(&s, false, base, cand, size, scr, NULL, &r);
        fxemu_get_prog(t.emu, plc, size);
        int before_fail = failures;
        CHECK(r.outcome == cases[i].out);
        if (cases[i].image >= 0) {
            CHECK(memcmp(plc, cases[i].image ? cand : base, size) == 0);
            CHECK(fxemu_get_run(t.emu));
        } else {
            CHECK(memcmp(plc, keep, size) == 0);
            CHECK(fxemu_get_run(t.emu) == !cases[i].stopped);
        }
        CHECK(r.candidate_installed == (cases[i].out == FX_RECOVER_CANDIDATE_KEPT));
        printf("%s recover %s outcome=%d err=%s\n", failures == before_fail ? "PASS" : "FAIL", cases[i].what,
               r.outcome, fx_err_name(r.error));
        fxemu_free(t.emu);
    }
}

/* ---- foreign master on the line during deploy ---- */
static void test_foreign(void)
{
    static uint8_t cand[FX_REGION_16K], before[FX_REGION_16K], scr[FX_REGION_16K];
    uint32_t size;
    uint8_t exp[32];
    int big;
    emu_tr_t t = {fxemu_new(), 0, NULL, 0, 0, 0};
    fxemu_setup_scenario(t.emu, "ok", cand, &size, exp, &big);
    fx_session_t s;
    session(&s, &t, true);
    CHECK(fx_open(&s) == FX_OK);
    t.foreign_after_writes = t.writes + 30; /* during the write phase; never clears */
    fx_deploy_report_t r;
    fx_err_t e = fx_deploy(&s, false, cand, size, exp, before, scr, NULL, &r);
    CHECK(e == FX_ERR_FOREIGN && !r.ok && r.touched && !r.recovered && r.recovery_error == FX_ERR_FOREIGN);
    CHECK(r.final_mode == FX_MODE_UNKNOWN);
    printf("%s foreign master during deploy: recovery_error=%s final=%d\n",
           (e == FX_ERR_FOREIGN && r.final_mode == FX_MODE_UNKNOWN) ? "PASS" : "FAIL",
           fx_err_name(r.recovery_error), r.final_mode);
    fxemu_free(t.emu);
}

/* ---- manifest ---- */
extern int manifest_tests(int *checks, int *failures);
extern int ext_tests(int *checks, int *failures);
extern int links_tests(int *checks, int *failures);
extern int bridge_tests(int *checks, int *failures);

int main(int argc, char **argv)
{
    if (argc == 4 && !strcmp(argv[1], "trace")) {
        static uint8_t plc[FX_REGION_16K], base[FX_REGION_16K], cand[FX_REGION_16K];
        FILE *f = fopen(argv[3], "w");
        fx_deploy_report_t r;
        memset(&r, 0, sizeof r);
        uint32_t size;
        bool run;
        int rc = run_scenario(argv[2], f, &r, plc, base, cand, &size, &run);
        fclose(f);
        printf("{\"rc\":%d,\"ok\":%d,\"error\":\"%s\",\"recovered\":%d,\"final\":%d,\"plc_is_candidate\":%d}\n", rc,
               r.ok, fx_err_name(r.error), r.recovered, r.final_mode, memcmp(plc, cand, size) == 0);
        return rc == 1 ? 77 : rc;
    }
    test_frames();
    test_filter();
    test_write_disabled_session();
    test_cpu_profile();
    test_scenarios();
    test_recover();
    test_foreign();
    manifest_tests(&checks, &failures);
    ext_tests(&checks, &failures);
    links_tests(&checks, &failures);
    bridge_tests(&checks, &failures);
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
