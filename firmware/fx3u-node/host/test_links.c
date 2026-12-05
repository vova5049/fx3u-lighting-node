/* Host tests for fxlinks: virtual M space. */
#include <stdio.h>
#include <string.h>

#include "fxlinks.h"
#include "fxproto.h"

static int *C, *F;
#define LCHECK(x) do { (*C)++; if (!(x)) { (*F)++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

/* ---- PLC model of the v3.1 program: status window, requests, counter, Y image ---- */
typedef struct {
    uint16_t d[640];
    int program;      /* 1 = RUN with the vspace program; 0 = STOP (D cleared, nothing scans) */
    uint32_t zones;   /* zone state bits (M364..) -> Y */
    int lose_next;    /* the next request write is lost (cleared without the PLC taking it) */
    int stuck;        /* PLC does not clear requests (no scan) */
    int fail_write, fail_read;
    int writes, reads;
    uint16_t caps;    /* extra D41 bits (FL_CAP_TABLE) */
    int no_commit;    /* the program does not take D399 (old program with the bit, broken) */
    int corrupt_stage; /* the next stage write arrives changed (one word) */
    int hi_writes;    /* writes at D400 and above */
    int stale_commits; /* commits refused for another epoch */
} plc_t;

static void scan(plc_t *m)
{
    if (!m->program)
        return;
    uint32_t on = m->d[36] | (uint32_t)m->d[37] << 16, off = m->d[38] | (uint32_t)m->d[39] << 16;
    if ((on || off) && !m->stuck) {
        if (m->lose_next) {
            m->lose_next = 0;
        } else {
            m->d[40]++;
            m->zones = (m->zones | on) & ~off;
        }
        m->d[36] = m->d[37] = m->d[38] = m->d[39] = 0;
    }
    if ((m->caps & FL_CAP_TABLE) && m->d[593] && !m->no_commit) { /* generator module table, commit */
        if (m->d[594] == m->d[34]) { /* same RUN epoch only */
            m->d[202] = 0;
            memmove(&m->d[206], &m->d[400], 192 * sizeof m->d[0]);
            m->d[203] = m->d[593];
            m->d[204] = (uint16_t)~m->d[593];
            m->d[205] = m->d[592];
            m->d[202] = FL_TBL_MAGIC;
        } else {
            m->stale_commits++;
        }
        m->d[593] = 0;
    }
    m->d[32] = (uint16_t)m->zones;
    m->d[33] = (uint16_t)(m->zones >> 16);
    m->d[35] = FL_SIGNATURE;
    m->d[41] = FL_CAP_CLOCK | m->caps;
}
static void run(plc_t *m, uint16_t epoch)
{
    m->program = 1;
    m->d[34] = epoch;
    for (int i = 36; i < 40; i++)
        m->d[i] = 0; /* M8002 */
    m->d[593] = 0;
    scan(m);
}
static void stop(plc_t *m)
{
    m->program = 0;
    uint16_t keep[200];
    memcpy(keep, &m->d[200], sizeof keep);  /* latch D200..D399 */
    memset(m->d, 0, sizeof m->d); /* non-latched D cleared at RUN->STOP */
    memcpy(&m->d[200], keep, sizeof keep);
    m->zones = 0;
}
static int p_read(void *c, uint16_t d, uint16_t *w, uint8_t n)
{
    plc_t *m = c;
    if (m->fail_read)
        return -1;
    m->reads++;
    for (int i = 0; i < n; i++)
        w[i] = m->d[d + i];
    scan(m);
    return 0;
}
static int p_write(void *c, uint16_t d, const uint16_t *w, uint8_t n)
{
    plc_t *m = c;
    if (m->fail_write)
        return -1;
    m->writes++;
    LCHECK(fl_write_allowed(-1, d, n)); /* the core never asks for a write outside the window */
    for (int i = 0; i < n; i++)
        m->d[d + i] = w[i];
    if (d >= 400)
        m->hi_writes++;
    if (d >= 400 && m->corrupt_stage) {
        m->corrupt_stage = 0;
        m->d[d] ^= 0x100;
    }
    scan(m);
    return 0;
}
static void click(plc_t *m, int type, int button) /* PLC toggles its own virtual bit */
{
    uint32_t v = m->d[24 + 2 * (type - 1)] | (uint32_t)m->d[25 + 2 * (type - 1)] << 16;
    v ^= 1u << button;
    m->d[24 + 2 * (type - 1)] = (uint16_t)v;
    m->d[25 + 2 * (type - 1)] = (uint16_t)(v >> 16);
}

static const uint8_t KEY[FL_KEY_LEN] = {1, 2, 3};

static void test_frames(void)
{
    uint8_t b[FL_FRAME_LEN], bad[FL_KEY_LEN] = {9};
    fl_state_t f = {.src = "plc1", .boot_ctr = 7, .seq = 42, .age_ms = 120, .epoch = 3, .w = {1, 2, 3, 4, 5, 6, 7, 0xFFFF}}, g;
    LCHECK(fl_encode(&f, KEY, b) == FL_FRAME_LEN);
    LCHECK(fl_decode(b, FL_FRAME_LEN, KEY, &g) && !strcmp(g.src, "plc1") && g.seq == 42 && g.boot_ctr == 7 &&
           g.age_ms == 120 && g.epoch == 3 && g.w[7] == 0xFFFF && g.w[0] == 1);
    LCHECK(!fl_decode(b, FL_FRAME_LEN, bad, &g));      /* wrong key */
    LCHECK(!fl_decode(b, FL_FRAME_LEN - 1, KEY, &g));  /* cut frame */
    b[36] ^= 1;
    LCHECK(!fl_decode(b, FL_FRAME_LEN, KEY, &g));      /* changed word */
    fl_state_t x = {.src = "Plc!"};
    fl_encode(&x, KEY, b);
    LCHECK(!fl_decode(b, FL_FRAME_LEN, KEY, &g));      /* bad station name */
    fl_encode(&f, KEY, b);
    b[2] = 2;
    LCHECK(!fl_decode(b, FL_FRAME_LEN, KEY, &g));      /* other version */
    LCHECK(fl_station_index("plc1") == 0 && fl_station_index("plc4") == 3 && fl_station_index("plc5") == -1 &&
           fl_station_index("bench1") == -1);
}

static void test_table(void)
{
    fl_link_t l = {.src = "plc1", .dst = "plc2", .type = FL_CLICK_SINGLE, .input = 3, .zone = 5, .action = FL_ACT_TOGGLE};
    LCHECK(!fl_link_check(&l));
    l.type = FL_CLICK_LONG;
    LCHECK(fl_link_check(&l) != NULL);                 /* D1: long + toggle refused */
    l.action = FL_ACT_OFF;
    LCHECK(!fl_link_check(&l));
    l.zone = 24;
    LCHECK(fl_link_check(&l) != NULL);
    /* two toggles of one zone in one batch = two changes (D1) */
    fl_link_t r[3] = {{"plc1", "plc2", 1, 3, 5, FL_ACT_TOGGLE}, {"plc1", "plc2", 2, 3, 5, FL_ACT_TOGGLE},
                      {"plc1", "plc9", 1, 3, 6, FL_ACT_ON}};
    uint32_t chg[4] = {1u << 3, 1u << 3, 0, 0}, val[4] = {1u << 3, 0, 0, 0}, on, off;
    LCHECK(fl_apply(r, 3, "plc2", "plc1", chg, val, 0, &on, &off) == 2 && on == 0 && off == 1u << 5);
    fl_link_t fo = {"plc1", "plc2", 1, 3, 7, FL_ACT_FOLLOW};
    LCHECK(fl_apply(&fo, 1, "plc2", "plc1", chg, val, 0, &on, &off) == 1 && on == 1u << 7 && !off);
    val[0] = 0;
    LCHECK(fl_apply(&fo, 1, "plc2", "plc1", chg, val, 0xFFFFFF, &on, &off) == 1 && !on && off == 1u << 7);
}

static fl_state_t remote(uint32_t boot, uint32_t seq, uint16_t epoch, uint32_t age, uint32_t single)
{
    fl_state_t f = {.src = "plc1", .boot_ctr = boot, .seq = seq, .epoch = epoch, .age_ms = age};
    f.w[0] = (uint16_t)single;
    f.w[1] = (uint16_t)(single >> 16);
    return f;
}

static void steps(fl_node_t *n, const fl_plc_t *p, const fl_link_t *r, int nr, uint32_t *t, int k)
{
    for (int i = 0; i < k; i++) {
        *t += 100;
        fl_node_step(n, p, r, nr, *t);
    }
}

static void test_node(void)
{
    plc_t m = {0};
    fl_plc_t p = {&m, p_read, p_write};
    fl_node_t n;
    fl_node_init(&n, "plc2", 5);
    const fl_link_t rows[] = {
        {"plc1", "plc2", FL_CLICK_SINGLE, 3, 5, FL_ACT_TOGGLE},
        {"plc1", "plc2", FL_CLICK_SINGLE, 4, 6, FL_ACT_FOLLOW},
        {"plc2", "plc2", FL_CLICK_LONG, 0, 5, FL_ACT_OFF}, /* own long press -> zone 5 off too */
    };
    const int nr = 3;
    uint32_t t = 1000;
    fl_state_t out;

    /* STOP: no STATE, no writes, HA command dropped */
    fl_node_zone(&n, 1, true);
    LCHECK(fl_node_step(&n, &p, rows, nr, t) == FL_PLC_NOPROG && m.writes == 0 && !fl_node_tx(&n, t, &out));
    run(&m, 1);
    steps(&n, &p, rows, nr, &t, 3);
    LCHECK(n.plc == FL_PLC_OK && m.writes == 0 && !(m.zones & 2)); /* no stale request */
    LCHECK(n.caps == FL_CAP_CLOCK); /* D41: clock mailbox announced */
    LCHECK(fl_node_tx(&n, t, &out) && out.epoch == 1 && out.age_ms >= FL_AGE_MAX_MS); /* base */
    LCHECK(!fl_node_tx(&n, t + 100, &out));
    LCHECK(fl_node_tx(&n, t + FL_PERIOD_MS, &out));                                   /* periodic */

    /* remote: first frame = base, no action */
    fl_state_t f = remote(9, 1, 4, 50, 1u << 3);
    LCHECK(fl_node_rx(&n, &f, rows, nr, t, t) && n.n_actions == 0);
    steps(&n, &p, rows, nr, &t, 2);
    LCHECK(m.d[48] == 1u << 3 && n.n_copy == 1); /* copy of plc1's block at D48 */
    /* change (click) -> toggle zone 5 */
    f = remote(9, 2, 4, 80, 0);
    LCHECK(fl_node_rx(&n, &f, rows, nr, t, t) && n.n_actions == 1);
    steps(&n, &p, rows, nr, &t, 2);
    LCHECK(m.zones == 1u << 5 && n.n_req_ok == 1 && m.d[40] == 1);
    LCHECK(m.d[48] == 0); /* copy follows */
    /* replay of an old frame */
    f = remote(9, 2, 4, 80, 1u << 3);
    LCHECK(!fl_node_rx(&n, &f, rows, nr, t, t) && n.n_rx_old == 1);
    /* stale change (age >= 3 s) = base only */
    f = remote(9, 3, 4, 5000, 1u << 3);
    LCHECK(fl_node_rx(&n, &f, rows, nr, t, t) && n.n_rx_stale == 1 && n.n_actions == 1);
    /* new boot of the sender = base */
    f = remote(10, 1, 4, 10, 0);
    LCHECK(fl_node_rx(&n, &f, rows, nr, t, t) && n.n_actions == 1);
    /* new epoch of the sender (its PLC restarted) = base */
    f = remote(10, 2, 5, 10, 1u << 3);
    LCHECK(fl_node_rx(&n, &f, rows, nr, t, t) && n.n_actions == 1);
    /* follow */
    f = remote(10, 3, 5, 10, (1u << 3) | (1u << 4));
    fl_node_rx(&n, &f, rows, nr, t, t);
    steps(&n, &p, rows, nr, &t, 2);
    LCHECK(m.zones == ((1u << 5) | (1u << 6)));

    /* own click: STATE soon, own long -> zone 5 off through the table */
    click(&m, FL_CLICK_LONG, 0);
    steps(&n, &p, rows, nr, &t, 1);
    LCHECK(fl_node_tx(&n, t, &out) && out.age_ms == 0 && out.w[6] == 1);
    steps(&n, &p, rows, nr, &t, 2);
    LCHECK(m.zones == 1u << 6);

    /* HA command; a lost write is retried, at most FL_REQ_RETRY times */
    fl_node_zone(&n, 10, true);
    m.lose_next = 1;
    steps(&n, &p, rows, nr, &t, 3);
    LCHECK(m.zones & (1u << 10) && n.n_req_retry == 1);
    fl_node_zone(&n, 10, false);
    fl_node_zone(&n, 10, true);
    fl_node_zone(&n, 10, false); /* latest wins */
    steps(&n, &p, rows, nr, &t, 2);
    LCHECK(!(m.zones & (1u << 10)));
    /* PLC does not scan: words stay, node stops waiting, no flood of writes */
    m.stuck = 1;
    fl_node_zone(&n, 11, true);
    int w0 = m.writes;
    steps(&n, &p, rows, nr, &t, 15);
    LCHECK(n.n_req_stuck == 1 && m.writes == w0 + 1);
    m.stuck = 0;
    steps(&n, &p, rows, nr, &t, 2);

    /* STOP -> RUN (new epoch): requests from STOP dropped, copies written again, base again */
    fl_node_zone(&n, 12, true);
    stop(&m);
    steps(&n, &p, rows, nr, &t, 1);
    LCHECK(n.plc == FL_PLC_NOPROG && !fl_node_tx(&n, t, &out));
    run(&m, 2);
    uint32_t c0 = n.n_copy, a0 = n.n_actions;
    steps(&n, &p, rows, nr, &t, 3);
    LCHECK(!(m.zones & (1u << 12)) && n.n_copy == c0 + 1 && m.d[48] == ((1u << 3) | (1u << 4)));
    LCHECK(fl_node_tx(&n, t, &out) && out.epoch == 2 && out.age_ms >= FL_AGE_MAX_MS && n.n_actions == a0);

    /* port error: state IOERR, nothing sent */
    m.fail_read = 1;
    LCHECK(fl_node_step(&n, &p, rows, nr, t + 100) == FL_PLC_IOERR && !fl_node_tx(&n, t + 5000, &out));
    m.fail_read = 0;
    fl_node_session_lost(&n);
    t += 200;
    LCHECK(fl_node_step(&n, &p, rows, nr, t) == FL_PLC_OK);

    /* a frame that waited 5 s in the queue (steps paused) acts as a base only */
    uint32_t a1 = n.n_actions;
    f = remote(10, 4, 5, 0, 1u << 4);
    LCHECK(fl_node_rx(&n, &f, rows, nr, t, t + 5000) && n.n_actions == a1);
    /* after a silence > FL_GAP_MS the next change is a base, even with age 0 */
    f = remote(10, 5, 5, 0, 0);
    LCHECK(fl_node_rx(&n, &f, rows, nr, t + 20000, t + 20000) && n.n_actions == a1);
    f = remote(10, 6, 5, 0, 1u << 3);  /* the next live change acts again */
    LCHECK(fl_node_rx(&n, &f, rows, nr, t + 20500, t + 20500) && n.n_actions == a1 + 1);
    /* requests do not survive a session loss */
    fl_node_zone(&n, 13, true);
    fl_node_session_lost(&n);
    LCHECK(!n.pend_on && !n.pend_off);

    /* own frames are ignored; peer table limit */
    fl_state_t me = remote(1, 1, 1, 0, 0);
    strcpy(me.src, "plc2");
    LCHECK(!fl_node_rx(&n, &me, rows, nr, t, t));
}

static bool linkw(fx_session_t *s, const char *payload)
{
    uint8_t f[192];
    size_t n = fx_frame(payload, f, sizeof f);
    return fx_frame_box(s, f, n);
}

/* with D41 b2 the PLC executes its own rows; the node must not do them a second time */
static void test_own_rows_cap(void)
{
    const fl_link_t rows[] = {
        {"plc2", "plc2", FL_CLICK_SINGLE, 0, 5, FL_ACT_TOGGLE}, /* own row */
        {"plc1", "plc2", FL_CLICK_SINGLE, 3, 7, FL_ACT_TOGGLE}, /* row of another station */
    };
    for (int cap = 0; cap < 2; cap++) {
        plc_t m = {0};
        m.caps = cap ? FL_CAP_TABLE : 0;
        fl_plc_t p = {&m, p_read, p_write};
        fl_node_t n;
        fl_node_init(&n, "plc2", 5);
        uint32_t t = 1000;
        fl_state_t f;
        run(&m, 1);
        steps(&n, &p, rows, 2, &t, 3);
        click(&m, FL_CLICK_SINGLE, 0);
        steps(&n, &p, rows, 2, &t, 3);
        LCHECK(cap ? !(m.zones & 1u << 5) && n.n_actions == 0 : (m.zones & 1u << 5) && n.n_actions == 1);
        f = remote(9, 1, 4, 50, 0);
        fl_node_rx(&n, &f, rows, 2, t, t);
        f = remote(9, 2, 4, 50, 1u << 3);
        fl_node_rx(&n, &f, rows, 2, t, t);
        steps(&n, &p, rows, 2, &t, 3);
        LCHECK(m.zones & 1u << 7); /* cross-station rows stay in the node */
    }
}

/* ---- PLC table transfer ---- */
static void tbl_img(uint16_t img[FL_TBL_WORDS], uint32_t zone_of_single0)
{
    fl_prow_t r[3] = {{1, 0, 0, 0, zone_of_single0}, {1, 5, 3, 6, (1u << 5) | (1u << 6)}, {4, 23, 2, 0, 0xFFFFFF}};
    fl_tbl_image(r, 3, img);
}
static void run_steps(fl_node_t *n, const fl_plc_t *p, uint32_t *t, int k) { steps(n, p, NULL, 0, t, k); }
static bool plc_has(const plc_t *m, const uint16_t img[FL_TBL_WORDS], uint16_t ver)
{
    return m->d[202] == FL_TBL_MAGIC && m->d[203] == ver && (uint16_t)(m->d[204] ^ ver) == 0xFFFFu &&
           m->d[205] == fl_sum16(img) && !memcmp(&m->d[206], img, FL_TBL_WORDS * 2) && m->d[593] == 0;
}

static void test_tbl(void)
{
    uint16_t img[FL_TBL_WORDS], img2[FL_TBL_WORDS];
    tbl_img(img, 1);
    tbl_img(img2, 1u << 20);
    /* image layout = tools/links_tool.py image() (vector from its self-test) */
    LCHECK(img[0] == 1 && img[1] == 0 && img[10] == 0x60 && img[11] == (3 << 8 | 6 << 10) &&
           img[2 * 95] == 0xFFFF && img[2 * 95 + 1] == (0xFF | 2 << 8) && img2[1] == 0x10);
    LCHECK(fl_ver16(1) == 1 && fl_ver16(65535) == 65535 && fl_ver16(65536) == 1);
    fl_prow_t bad[] = {{0, 0, 0, 0, 1}, {1, 24, 0, 0, 1}, {1, 0, 0, 0, 0}, {1, 0, 4, 0, 1}, {1, 0, 0, 3, 1},
                       {4, 0, 0, 0, 1}, {4, 0, 3, 1, 1}, {1, 0, 3, 24, 1}, {1, 0, 0, 0, 1u << 24}};
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++)
        LCHECK(fl_prow_check(&bad[i]) != NULL);
    fl_prow_t good = {4, 0, 2, 0, 1};
    LCHECK(!fl_prow_check(&good));

    plc_t m = {0};
    m.caps = FL_CAP_TABLE;
    fl_plc_t p = {&m, p_read, p_write};
    fl_node_t n;
    uint32_t t = 1000;
    /* without D41 b2: no table writes at all */
    m.caps = 0;
    fl_node_init(&n, "plc2", 5);
    fl_node_set_table(&n, img, 7);
    run(&m, 1);
    run_steps(&n, &p, &t, 40);
    LCHECK(m.hi_writes == 0 && n.tbl == FL_TBL_OFF);
    /* full cycle: header check, stage free, 6 writes, 6 read-backs, commit, wait, full read-back */
    m.caps = FL_CAP_TABLE;
    m.d[621] = 3; /* PLC: header and rolling sum OK (read once after the commit) */
    run_steps(&n, &p, &t, 25);
    LCHECK(plc_has(&m, img, 7) && n.tbl == FL_TBL_OK && n.n_tbl_commit == 1 && n.n_tbl_ok == 1 && m.hi_writes == 7);
    LCHECK(n.tbl_plc_ver == 7);
    /* steady state: one header read per second, no writes */
    int w0 = m.hi_writes, r0 = m.reads;
    run_steps(&n, &p, &t, 30);
    LCHECK(m.hi_writes == w0 && m.reads - r0 <= 30 + 4 + 4); /* status + header per CHECK, D621 every 10 s */
    LCHECK(n.tbl_pstat == 3 && n.n_pst >= 1);
    /* session lost: D621 unknown until read again */
    uint32_t np0 = n.n_pst;
    fl_node_session_lost(&n);
    LCHECK(n.tbl_pstat == 0xFFFFu);
    run_steps(&n, &p, &t, 3);
    LCHECK(n.tbl_pstat == 3 && n.n_pst > np0);
    /* new node (restart) with the same table in the PLC: header + full read-back, no write */
    fl_node_init(&n, "plc2", 6);
    fl_node_set_table(&n, img, 7);
    run_steps(&n, &p, &t, 15);
    LCHECK(m.hi_writes == w0 && n.tbl == FL_TBL_OK);
    /* new version */
    fl_node_set_table(&n, img2, 8);
    run_steps(&n, &p, &t, 25);
    LCHECK(plc_has(&m, img2, 8) && n.n_tbl_commit == 1);
    /* battery loss (latch cleared) + RUN: 1:1 in the PLC until the node restores the table */
    stop(&m);
    memset(&m.d[200], 0, 200 * sizeof m.d[0]);
    run(&m, 2);
    run_steps(&n, &p, &t, 30);
    LCHECK(plc_has(&m, img2, 8) && n.n_tbl_commit == 2);
    /* a changed active row with a correct header: found by the 10 min read-back and repaired */
    m.d[206 + 40] ^= 1;
    t += FL_TBL_FULL_MS;
    run_steps(&n, &p, &t, 30);
    LCHECK(plc_has(&m, img2, 8) && n.n_tbl_repair == 1 && n.n_tbl_commit == 3);
    /* STOP in the middle of the stage write: from the start after RUN */
    fl_node_set_table(&n, img, 9);
    run_steps(&n, &p, &t, 4);
    LCHECK(n.tbl == FL_TBL_WRITE);
    stop(&m);
    run_steps(&n, &p, &t, 3);
    LCHECK(m.d[593] == 0 && m.d[203] == 8); /* no commit to a stopped PLC */
    run(&m, 3);
    run_steps(&n, &p, &t, 30);
    LCHECK(plc_has(&m, img, 9));
    /* a lost/changed stage word: read-back finds it, the transaction starts again */
    uint32_t f0 = n.n_tbl_fail;
    fl_node_set_table(&n, img2, 10);
    m.corrupt_stage = 1;
    run_steps(&n, &p, &t, 40);
    LCHECK(plc_has(&m, img2, 10) && n.n_tbl_fail == f0 + 1);
    /* a new blob in the middle of a transaction: the frozen one ends first, then the new one */
    fl_node_set_table(&n, img, 11);
    run_steps(&n, &p, &t, 5);
    fl_node_set_table(&n, img2, 12);
    LCHECK(!memcmp(n.tx_img, img, sizeof img) && n.tx_ver == 11);
    run_steps(&n, &p, &t, 50);
    LCHECK(plc_has(&m, img2, 12));
    /* the PLC does not take the commit: 3 transactions, then a pause (no write storm) */
    m.no_commit = 1;
    f0 = n.n_tbl_fail;
    fl_node_set_table(&n, img, 13);
    run_steps(&n, &p, &t, 200);
    LCHECK(n.tbl == FL_TBL_FAIL && n.n_tbl_fail >= f0 + 3 && m.d[203] == 12);
    w0 = m.hi_writes;
    run_steps(&n, &p, &t, 100); /* 10 s of pause */
    LCHECK(m.hi_writes == w0);
    m.no_commit = 0;
    m.d[593] = 0;
    t += FL_TBL_PAUSE_MS;
    run_steps(&n, &p, &t, 30);
    LCHECK(plc_has(&m, img, 13));
    /* STOP->RUN after the stage was verified, before the commit: the PLC refuses it */
    fl_node_set_table(&n, img, 15);
    for (int i = 0; i < 60 && n.tbl != FL_TBL_COMMIT; i++)
        run_steps(&n, &p, &t, 1);
    LCHECK(n.tbl == FL_TBL_COMMIT);
    stop(&m);
    run(&m, 9);  /* new epoch, stage cleared; the node has not read the status window yet */
    uint16_t cw[3] = {n.tx_sum, n.tx_ver, n.epoch};
    LCHECK(p_write(&m, FL_D_COMMIT, cw, 3) == 0 && m.stale_commits == 1 && m.d[203] == 13);
    run_steps(&n, &p, &t, 40);
    LCHECK(plc_has(&m, img, 15)); /* the node saw the new epoch and wrote everything again */
    /* read error during the transaction = I/O error, session lost restarts it */
    fl_node_set_table(&n, img2, 14);
    run_steps(&n, &p, &t, 3);
    m.fail_read = 1;
    LCHECK(fl_node_step(&n, &p, NULL, 0, t += 100) == FL_PLC_IOERR);
    m.fail_read = 0;
    fl_node_session_lost(&n);
    run_steps(&n, &p, &t, 30);
    LCHECK(plc_has(&m, img2, 14));
}

static void test_filter(void)
{
    fx_session_t s;
    memset(&s, 0, sizeof s);
    s.clk_base = -1;
    s.link_me = -2;
    const char *req = "11048080100000000000000";                   /* D36..D39, 4 words */
    const char *cp0 = "110601001000200030004000500060007000800"; /* D48..D55 (station 0) */
    const char *cp1 = "110701001000200030004000500060007000800"; /* D56..D63 (station 1) */
    LCHECK(!linkw(&s, req));                                     /* links off */
    s.link_me = 1;
    LCHECK(!linkw(&s, req));                                     /* not armed */
    s.link_armed = true;
    LCHECK(linkw(&s, req) == FX_MAILBOX_COMPILED);
    LCHECK(linkw(&s, cp0) == FX_MAILBOX_COMPILED);
    LCHECK(!linkw(&s, cp1));                                     /* own block slot */
    LCHECK(!linkw(&s, "110480601000000000000")); /* 3 words */
    LCHECK(!linkw(&s, "110480401000000"));                       /* 2 words at D36 */
    LCHECK(!linkw(&s, "11030080100000000000000"));               /* D24: status window */
    LCHECK(!linkw(&s, "1104A080100000000000000"));               /* D37..D40: shifted */
    LCHECK(!linkw(&s, "110A01001000200030004000500060007000800")); /* D80: station 4 */
    LCHECK(!linkw(&s, "110621001000200030004000500060007000800")); /* D49: not aligned */
    LCHECK(!linkw(&s, "0104808"));                               /* read */
    uint16_t w4[4] = {1, 0, 0, 0};
    s.link_armed = false;
    LCHECK(fx_write_d(&s, 36, w4, 4) == FX_ERR_WRITE_DISABLED);  /* nothing sent */
    LCHECK(fl_write_allowed(1, 36, 4) && fl_write_allowed(1, 48, 8) && !fl_write_allowed(1, 56, 8) &&
           fl_write_allowed(-1, 56, 8) && !fl_write_allowed(1, 36, 1) && !fl_write_allowed(1, 80, 8));
    LCHECK(fl_write_allowed(1, 88, 8) && !fl_write_allowed(1, 88, 4) && !fl_write_allowed(1, 89, 8) &&
           !fl_write_allowed(1, 96, 8));
    /* table: stage chunks D400..D591 (32 words, aligned), commit D399 (1 word), nothing else */
    LCHECK(fl_write_allowed(1, 592, 3) && !fl_write_allowed(1, 592, 2) && !fl_write_allowed(1, 593, 3) &&
           !fl_write_allowed(1, 398, 2) && !fl_write_allowed(1, 399, 1));
    LCHECK(fl_write_allowed(1, 400, 32) && fl_write_allowed(1, 560, 32) && !fl_write_allowed(1, 592, 32) &&
           !fl_write_allowed(1, 401, 32) && !fl_write_allowed(1, 400, 31) && !fl_write_allowed(1, 206, 32) &&
           !fl_write_allowed(1, 202, 4) && !fl_write_allowed(1, 576, 32));
    uint16_t w32[32] = {0};
    s.link_armed = true;
    LCHECK(fx_write_d(&s, 593, w32, 3) == FX_ERR_RANGE && fx_write_d(&s, 400, w32, 33) == FX_ERR_RANGE);
    LCHECK(!linkw(&s, "1131E0400000000")); /* D399, 2 words */
    LCHECK(!linkw(&s, "114A006000001000000")); /* D592..D594: not armed for the table (no D41 b2) */
    s.tbl_armed = true;
    LCHECK(linkw(&s, "114A006000001000000"));  /* commit frame */
    LCHECK(!linkw(&s, "1131C0400000100"));     /* D398..D399: no longer a window */
    char chunk[8 + 128 + 1] = "1132040";
    memset(chunk + 7, '0', 128);
    chunk[135] = 0;
    LCHECK(linkw(&s, chunk));               /* stage chunk D400..D431 */
    chunk[4] = '2';                         /* D401: not aligned */
    LCHECK(!linkw(&s, chunk));
    LCHECK(!linkw(&s, "1119C02FFFF"));     /* D206 (active table), 1 word */
}

/* Bridge 5020 PSK: vectors from Python hmac (tests/test_bridge_psk_proxy.py uses the same ones). */
static void test_bridge_key(void)
{
    static const uint8_t v1[32] = {0x4a, 0xce, 0xec, 0xc7, 0x52, 0x07, 0xbb, 0x9e, 0x87, 0x83, 0xef, 0x12, 0x2e, 0x9e, 0x3b, 0xa7,
                                   0x2b, 0x16, 0xb3, 0xa8, 0xe9, 0x1a, 0x4e, 0xdb, 0xdf, 0xee, 0xc5, 0x10, 0xa9, 0x93, 0xca, 0xc2};
    static const uint8_t v2[32] = {0xc1, 0xe9, 0xa8, 0x6a, 0x00, 0x21, 0xe5, 0xe7, 0xae, 0x5f, 0x09, 0xec, 0xd6, 0x18, 0xc7, 0x7e,
                                   0xc5, 0x61, 0x8a, 0x54, 0x12, 0x4c, 0x7f, 0x6d, 0xc7, 0x3e, 0x19, 0x5e, 0xb5, 0x46, 0xb9, 0x3c};
    uint8_t k[32], out[32];
    for (int i = 0; i < 32; i++)
        k[i] = (uint8_t)i;
    LCHECK(fx_bridge_key(k, "plc1", out) == 0 && !memcmp(out, v1, 32));
    memset(k, 0xa5, sizeof k);
    LCHECK(fx_bridge_key(k, "plc2", out) == 0 && !memcmp(out, v2, 32));
    LCHECK(fx_bridge_key(k, "", out) < 0);
    LCHECK(fx_bridge_key(k, NULL, out) < 0);
}

int links_tests(int *checks, int *failures)
{
    C = checks;
    F = failures;
    int before = *failures;
    test_frames();
    test_table();
    test_node();
    test_own_rows_cap();
    test_tbl();
    test_filter();
    test_bridge_key();
    printf("%s links: STATE frames, table/apply, node (base, age, requests, STOP/RUN, copies), filter\n",
           *failures == before ? "PASS" : "FAIL");
    return *failures - before;
}
