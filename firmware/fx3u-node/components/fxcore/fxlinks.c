#include "fxlinks.h"

#include <string.h>

#include "fxproto.h" /* fx_sha256 */

static size_t nlen(const char *s, size_t max)
{
    size_t n = 0;
    while (n < max && s[n])
        n++;
    return n;
}

/* ---------------- HMAC-SHA256 over fx_sha256 (frames are small: one buffer) ---------------- */
static void hmac16(const uint8_t key[FL_KEY_LEN], const uint8_t *m, size_t n, uint8_t out[16])
{
    uint8_t buf[64 + FL_FRAME_LEN], ih[32];
    uint8_t ob[64 + 32];
    for (int i = 0; i < 64; i++) {
        uint8_t k = i < (int)FL_KEY_LEN ? key[i] : 0;
        buf[i] = k ^ 0x36;
        ob[i] = k ^ 0x5c;
    }
    memcpy(buf + 64, m, n);
    fx_sha256(buf, 64 + n, ih);
    memcpy(ob + 64, ih, 32);
    uint8_t h[32];
    fx_sha256(ob, sizeof ob, h);
    memcpy(out, h, 16);
}

static void put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static bool name_ok(const char *s, bool empty_ok)
{
    size_t n = strlen(s);
    if (n > FL_STATION_LEN || (!n && !empty_ok))
        return false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return false;
    }
    return true;
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

size_t fl_encode(const fl_state_t *f, const uint8_t key[FL_KEY_LEN], uint8_t out[FL_FRAME_LEN])
{
    memset(out, 0, FL_FRAME_LEN);
    out[0] = 'F';
    out[1] = 'V';
    out[2] = 1;
    out[3] = 1;
    memcpy(out + 4, f->src, nlen(f->src, FL_STATION_LEN));
    put32(out + 20, f->boot_ctr);
    put32(out + 24, f->seq);
    put16(out + 28, f->epoch);
    put32(out + 32, f->age_ms);
    for (unsigned i = 0; i < FL_WORDS; i++)
        put16(out + 36 + 2 * i, f->w[i]);
    hmac16(key, out, 56, out + 56);
    return FL_FRAME_LEN;
}

static bool field(const uint8_t *p, char *dst)
{
    size_t n = nlen((const char *)p, FL_STATION_LEN);
    for (size_t i = n; i < FL_STATION_LEN; i++)
        if (p[i])
            return false; /* padding must be zero */
    memcpy(dst, p, n);
    dst[n] = 0;
    return true;
}

bool fl_decode(const uint8_t *b, size_t n, const uint8_t key[FL_KEY_LEN], fl_state_t *f)
{
    memset(f, 0, sizeof *f);
    if (n != FL_FRAME_LEN || b[0] != 'F' || b[1] != 'V' || b[2] != 1 || b[3] != 1)
        return false;
    uint8_t h[16];
    hmac16(key, b, 56, h);
    uint8_t d = 0;
    for (int i = 0; i < 16; i++)
        d |= h[i] ^ b[56 + i]; /* constant time */
    if (d)
        return false;
    if (b[30] || b[31] || b[52] || b[53] || b[54] || b[55])
        return false;
    if (!field(b + 4, f->src) || !name_ok(f->src, false))
        return false;
    f->boot_ctr = get32(b + 20);
    f->seq = get32(b + 24);
    f->epoch = get16(b + 28);
    f->age_ms = get32(b + 32);
    for (unsigned i = 0; i < FL_WORDS; i++)
        f->w[i] = get16(b + 36 + 2 * i);
    return true;
}

int fl_station_index(const char *name)
{
    if (strlen(name) == 4 && !memcmp(name, "plc", 3) && name[3] >= '1' && name[3] < '1' + FL_MAX_STATIONS)
        return name[3] - '1';
    return -1;
}

const char *fl_link_check(const fl_link_t *l)
{
    if (!name_ok(l->src, false) || !name_ok(l->dst, false))
        return "station";
    if (l->type < FL_CLICK_SINGLE || l->type > FL_CLICK_LONG)
        return "type";
    if (l->input >= FL_ZONES || l->zone >= FL_ZONES)
        return "range";
    if (l->action < FL_ACT_FOLLOW || l->action > FL_ACT_OFF)
        return "action";
    if (l->type == FL_CLICK_LONG && l->action != FL_ACT_ON && l->action != FL_ACT_OFF)
        return "long_on_off_only";
    return NULL;
}

int fl_apply(const fl_link_t *rows, int n, const char *me, const char *src, const uint32_t chg[FL_TYPES],
             const uint32_t val[FL_TYPES], uint32_t y, uint32_t *req_on, uint32_t *req_off)
{
    uint32_t cur = y & FL_ZMASK, touched = 0;
    int k = 0;
    for (unsigned t = 0; t < FL_TYPES; t++)
        for (unsigned b = 0; b < FL_ZONES; b++) {
            if (!(chg[t] >> b & 1))
                continue;
            bool v = val[t] >> b & 1;
            for (int i = 0; i < n; i++) {
                const fl_link_t *l = &rows[i];
                if (l->type != t + 1 || l->input != b || l->zone >= FL_ZONES || strcmp(l->src, src) ||
                    strcmp(l->dst, me))
                    continue;
                uint32_t bit = 1u << l->zone;
                switch (l->action) {
                case FL_ACT_FOLLOW: cur = v ? cur | bit : cur & ~bit; break;
                case FL_ACT_TOGGLE: cur ^= bit; break;
                case FL_ACT_ON: cur |= bit; break;
                case FL_ACT_OFF: cur &= ~bit; break;
                default: continue;
                }
                touched |= bit;
                k++;
            }
        }
    *req_on = touched & cur;
    *req_off = touched & ~cur;
    return k;
}

/* ---------------- node ---------------- */
void fl_node_init(fl_node_t *n, const char *me, uint32_t boot_ctr)
{
    memset(n, 0, sizeof *n);
    memcpy(n->me, me, nlen(me, FL_STATION_LEN));
    n->me_idx = fl_station_index(n->me);
    n->boot_ctr = boot_ctr;
    n->tbl_pstat = 0xFFFFu;
    n->tbl_pst_due = true;
}

static void merge(fl_node_t *n, uint32_t on, uint32_t off)
{
    n->pend_on = ((n->pend_on & ~off) | on) & FL_ZMASK;
    n->pend_off = ((n->pend_off & ~on) | off) & FL_ZMASK;
}

static uint32_t expected_y(const fl_node_t *n)
{
    uint32_t y = n->y;
    if (n->inflight)
        y = (y & ~n->fly_off) | n->fly_on;
    return ((y & ~n->pend_off) | n->pend_on) & FL_ZMASK;
}

static void diff(const uint16_t *a, const uint16_t *b, uint32_t chg[FL_TYPES], uint32_t val[FL_TYPES])
{
    for (unsigned t = 0; t < FL_TYPES; t++) {
        uint32_t o = ((uint32_t)a[2 * t] | (uint32_t)a[2 * t + 1] << 16) & FL_ZMASK;
        uint32_t v = ((uint32_t)b[2 * t] | (uint32_t)b[2 * t + 1] << 16) & FL_ZMASK;
        chg[t] = o ^ v;
        val[t] = v;
    }
}

static int act(fl_node_t *n, const fl_link_t *rows, int nrows, const char *src, const uint16_t *old,
               const uint16_t *now_w)
{
    uint32_t chg[FL_TYPES], val[FL_TYPES], on, off;
    diff(old, now_w, chg, val);
    int k = fl_apply(rows, nrows, n->me, src, chg, val, expected_y(n), &on, &off);
    if (k) {
        merge(n, on, off);
        n->n_actions += (uint32_t)k;
    }
    return k;
}

static fl_peer_t *peer(fl_node_t *n, const char *src)
{
    fl_peer_t *fr = NULL;
    for (int i = 0; i < FL_PEERS; i++) {
        if (n->p[i].used && !strcmp(n->p[i].src, src))
            return &n->p[i];
        if (!n->p[i].used && !fr)
            fr = &n->p[i];
    }
    if (fr) {
        memset(fr, 0, sizeof *fr);
        fr->used = true;
        strcpy(fr->src, src);
    }
    return fr;
}

bool fl_node_rx(fl_node_t *n, const fl_state_t *f, const fl_link_t *rows, int nrows, uint32_t rx_ms, uint32_t now)
{
    n->n_rx++;
    if (!strcmp(f->src, n->me))
        return false;
    fl_peer_t *p = peer(n, f->src);
    if (!p) {
        n->n_peer_full++;
        return false;
    }
    /* replay check in RAM only; the first frame after our restart is a base */
    if (p->base && (f->boot_ctr < p->boot_ctr || (f->boot_ctr == p->boot_ctr && f->seq <= p->seq))) {
        n->n_rx_old++;
        return false;
    }
    uint32_t queued = now - rx_ms;
    bool stale = f->age_ms >= FL_AGE_MAX_MS || queued >= FL_AGE_MAX_MS - f->age_ms;
    bool rebase = !p->base || f->boot_ctr != p->boot_ctr || f->epoch != p->epoch ||
                  rx_ms - p->last_rx_ms > FL_GAP_MS;
    if (rebase)
        n->n_rx_base++;
    else if (memcmp(p->w, f->w, sizeof p->w)) {
        if (stale)
            n->n_rx_stale++; /* old change = new base, no action */
        else
            act(n, rows, nrows, f->src, p->w, f->w);
    }
    p->base = true;
    p->last_rx_ms = rx_ms;
    p->boot_ctr = f->boot_ctr;
    p->seq = f->seq;
    p->epoch = f->epoch;
    memcpy(p->w, f->w, sizeof p->w);
    return true;
}

void fl_node_zone(fl_node_t *n, uint8_t zone, bool on)
{
    if (zone >= FL_ZONES)
        return;
    uint32_t bit = 1u << zone;
    merge(n, on ? bit : 0, on ? 0 : bit);
}

static void reset_requests(fl_node_t *n);

/* ---------------- PLC links table ---------------- */
const char *fl_prow_check(const fl_prow_t *r)
{
    if (r->type < FL_CLICK_SINGLE || r->type > FL_CLICK_LONG || r->input > 23)
        return "plc_row";
    if (!r->mask || r->mask > FL_ZMASK || r->action > 3 || r->ref > 23)
        return "plc_row";
    if (r->action != 3 && r->ref)
        return "plc_ref";
    if (r->type == FL_CLICK_LONG && r->action != 1 && r->action != 2)
        return "plc_long"; /* D1: long press only on/off */
    return NULL;
}

void fl_tbl_image(const fl_prow_t *rows, int n, uint16_t img[FL_TBL_WORDS])
{
    memset(img, 0, FL_TBL_WORDS * sizeof img[0]);
    for (int i = 0; i < n; i++) {
        unsigned r = 24u * (rows[i].type - 1u) + rows[i].input;
        img[2 * r] = (uint16_t)rows[i].mask;
        img[2 * r + 1] = (uint16_t)((rows[i].mask >> 16) & 0xFF) | (uint16_t)(rows[i].action << 8) |
                         (uint16_t)(rows[i].ref << 10);
    }
}

uint16_t fl_ver16(uint32_t ver) { return (uint16_t)((ver - 1u) % 65535u + 1u); }

uint16_t fl_sum16(const uint16_t img[FL_TBL_WORDS])
{
    uint16_t s = 0;
    for (unsigned i = 0; i < FL_TBL_WORDS; i++)
        s = (uint16_t)(s + img[i]);
    return s;
}

void fl_node_set_table(fl_node_t *n, const uint16_t img[FL_TBL_WORDS], uint16_t ver16)
{
    memcpy(n->tbl_img, img, sizeof n->tbl_img);
    n->tbl_ver = ver16;
    n->tbl_sum = fl_sum16(img);
    n->tbl_have = true;
    n->tbl_tries = 0;
    n->tbl_full_due = true; /* ver16+sum can repeat; compare the whole image once */
    if (n->tbl == FL_TBL_OK || n->tbl == FL_TBL_FAIL || n->tbl == FL_TBL_OFF)
        n->tbl = FL_TBL_CHECK; /* a transaction in flight ends first */
    n->tbl_check_ms = 0;
}

static void tbl_restart(fl_node_t *n)
{
    if (n->tbl != FL_TBL_OFF && n->tbl != FL_TBL_FAIL) /* fix: the pause holds after a reconnect */
        n->tbl = FL_TBL_CHECK;
    n->tbl_check_ms = 0;
    n->tbl_full_due = true; /* new RUN or lost session: read the whole table again */
    n->tbl_pstat = 0xFFFFu;   /* no D621 from the previous session or RUN */
    n->tbl_pst_due = true;
}

static bool head_is(const uint16_t h[4], uint16_t ver, uint16_t sum)
{
    return h[0] == FL_TBL_MAGIC && h[1] == ver && (uint16_t)(h[2] ^ ver) == 0xFFFFu && h[3] == sum;
}

static void tbl_fail(fl_node_t *n, uint32_t now)
{
    n->n_tbl_fail++;
    if (++n->tbl_tries >= FL_TBL_TRIES) {
        n->tbl = FL_TBL_FAIL;
        n->tbl_t0 = now;
    } else {
        n->tbl = FL_TBL_CHECK;
        n->tbl_check_ms = 0;
    }
}

/* One table action (at most one frame) per step. 1 = I/O done, 0 = nothing to do, -1 = I/O error. */
static int tbl_step(fl_node_t *n, const fl_plc_t *p, uint32_t now)
{
    uint16_t w[FL_TBL_CHUNK];
    if (!(n->caps & FL_CAP_TABLE) || !n->tbl_have) {
        n->tbl = FL_TBL_OFF;
        return 0;
    }
    if (n->tbl == FL_TBL_OFF) {
        n->tbl = FL_TBL_CHECK;
        n->tbl_check_ms = 0;
        n->tbl_full_due = true;
    }
    switch (n->tbl) {
    case FL_TBL_FAIL:
        if (now - n->tbl_t0 < FL_TBL_PAUSE_MS)
            return 0;
        n->tbl_tries = 0;
        n->tbl = FL_TBL_CHECK;
        n->tbl_check_ms = 0;
        return 0;
    case FL_TBL_OK:
        if (now - n->tbl_full_ms >= FL_TBL_FULL_MS)
            n->tbl_full_due = true;
        if (now - n->tbl_check_ms < FL_TBL_CHECK_MS && !n->tbl_full_due && n->tbl_ver == n->tx_ver &&
            n->tbl_sum == n->tx_sum)
            return 0; /* a new wanted table is checked at once */
        n->tbl = FL_TBL_CHECK;
        /* fall through */
    case FL_TBL_CHECK:
        if (p->read_d(p->ctx, FL_D_TBL, w, 4))
            return -1;
        n->tbl_check_ms = now;
        n->tbl_plc_ver = w[0] == FL_TBL_MAGIC && (uint16_t)(w[2] ^ w[1]) == 0xFFFFu ? w[1] : 0;
        if (n->tbl_pst_due || now - n->tbl_pst_ms >= FL_TBL_PST_MS) {
            /* read_d does not tell a NAK from a lost frame: an error restarts the session as for any read */
            if (p->read_d(p->ctx, FL_D_TBL_STAT, &n->tbl_pstat, 1)) {
                n->tbl_pstat = 0xFFFFu;
                return -1;
            }
            n->tbl_pst_ms = now;
            n->n_pst++;
            /* after a commit the PLC needs one sum pass (about 192 scans): read again at the next CHECK */
            if (n->tbl_pst_wait && n->tbl_pstat != 3u)
                n->tbl_pst_wait--;
            else
                n->tbl_pst_wait = 0;
            n->tbl_pst_due = n->tbl_pst_wait != 0;
        }
        memcpy(n->tx_img, n->tbl_img, sizeof n->tx_img); /* freeze */
        n->tx_ver = n->tbl_ver;
        n->tx_sum = n->tbl_sum;
        n->tbl_chunk = 0;
        if (head_is(w, n->tx_ver, n->tx_sum))
            n->tbl = n->tbl_full_due ? FL_TBL_FULL : FL_TBL_OK;
        else {
            n->tbl = FL_TBL_FREE;
            n->tbl_t0 = now;
        }
        return 1;
    case FL_TBL_FULL: /* read-back of the active table, chunk by chunk */
        if (p->read_d(p->ctx, (uint16_t)(FL_D_ROWS + FL_TBL_CHUNK * n->tbl_chunk), w, FL_TBL_CHUNK))
            return -1;
        if (memcmp(w, n->tx_img + FL_TBL_CHUNK * n->tbl_chunk, sizeof w)) {
            n->n_tbl_repair++;
            if (n->tbl_tries + 1u >= FL_TBL_TRIES) { /* a repair that never holds pauses too */
                tbl_fail(n, now);
                return 1;
            }
            n->tbl_tries++;
            n->tbl = FL_TBL_FREE;
            n->tbl_t0 = now;
            n->tbl_chunk = 0;
        } else if (++n->tbl_chunk == FL_TBL_WORDS / FL_TBL_CHUNK) {
            if (memcmp(n->tx_img, n->tbl_img, sizeof n->tx_img)) { /* fix: new image meanwhile */
                n->tbl = FL_TBL_CHECK;
                n->tbl_check_ms = 0;
                return 1;
            }
            n->tbl_full_due = false;
            n->tbl_full_ms = now;
            n->tbl = FL_TBL_OK;
            if (n->tbl_pst_due)
                n->tbl_check_ms = now - FL_TBL_CHECK_MS; /* D621 at once after a commit (requirement 3 < 2 s) */
            n->tbl_tries = 0; /* only a matching read-back of the whole table clears the counter */
            n->n_tbl_ok++;
        }
        return 1;
    case FL_TBL_FREE: /* no stage write while the PLC still has a commit pending */
        if (p->read_d(p->ctx, FL_D_COMMIT, w, FL_COMMIT_WORDS))
            return -1;
        if (!w[1]) {
            n->tbl = FL_TBL_WRITE;
            n->tbl_chunk = 0;
        } else if (now - n->tbl_t0 > FL_TBL_WAIT_MS)
            tbl_fail(n, now);
        return 1;
    case FL_TBL_WRITE:
        if (p->write_d(p->ctx, (uint16_t)(FL_D_STAGE + FL_TBL_CHUNK * n->tbl_chunk),
                       n->tx_img + FL_TBL_CHUNK * n->tbl_chunk, FL_TBL_CHUNK))
            return -1;
        if (++n->tbl_chunk == FL_TBL_WORDS / FL_TBL_CHUNK) {
            n->tbl = FL_TBL_VERIFY;
            n->tbl_chunk = 0;
        }
        return 1;
    case FL_TBL_VERIFY:
        if (p->read_d(p->ctx, (uint16_t)(FL_D_STAGE + FL_TBL_CHUNK * n->tbl_chunk), w, FL_TBL_CHUNK))
            return -1;
        if (memcmp(w, n->tx_img + FL_TBL_CHUNK * n->tbl_chunk, sizeof w))
            tbl_fail(n, now); /* stage changed or a write was lost: from the start */
        else if (++n->tbl_chunk == FL_TBL_WORDS / FL_TBL_CHUNK)
            n->tbl = FL_TBL_COMMIT;
        return 1;
    case FL_TBL_COMMIT:
        w[0] = n->tx_sum;
        w[1] = n->tx_ver;
        w[2] = n->epoch; /* the PLC refuses the commit after a RUN since the stage write */
        if (p->write_d(p->ctx, FL_D_COMMIT, w, FL_COMMIT_WORDS))
            return -1; /* outcome unknown: the session restarts with a header check */
        n->n_tbl_commit++;
        n->tbl = FL_TBL_WAIT;
        n->tbl_t0 = now;
        return 1;
    case FL_TBL_WAIT:
        if (p->read_d(p->ctx, FL_D_TBL, w, 4))
            return -1;
        if (head_is(w, n->tx_ver, n->tx_sum)) {
            n->tbl_plc_ver = n->tx_ver;
            n->tbl_pst_due = true;  /* D621 after the commit (sum pass of the new table) */
            n->tbl_pst_wait = 5;
            n->tbl_full_due = true; /* read the copied rows back once (BMOV evidence) */
            n->tbl_chunk = 0;
            n->tbl = FL_TBL_FULL;
        } else if (now - n->tbl_t0 > FL_TBL_WAIT_MS)
            tbl_fail(n, now);
        return 1;
    default:
        return 0;
    }
}

void fl_node_session_lost(fl_node_t *n)
{
    tbl_restart(n);
    n->own_base = false;
    if (n->inflight)
        n->n_req_lost++; /* outcome unknown; ON/OFF are absolute, the user sees Y */
    reset_requests(n); /* no old request after a pause */
    for (int i = 0; i < FL_PEERS; i++)
        n->p[i].written_ok = false;
}

static void reset_requests(fl_node_t *n)
{
    n->pend_on = n->pend_off = n->fly_on = n->fly_off = 0;
    n->inflight = false;
    n->retries = 0;
}

fl_plc_state_t fl_node_step(fl_node_t *n, const fl_plc_t *p, const fl_link_t *rows, int nrows, uint32_t now)
{
    uint16_t s[FL_STATUS_WORDS];
    if (p->read_d(p->ctx, FL_D_STATUS, s, FL_STATUS_WORDS)) {
        n->n_io++;
        return n->plc = FL_PLC_IOERR;
    }
    if (s[11] != FL_SIGNATURE) { /* STOP or another program: no STATE, no writes */
        if (n->plc != FL_PLC_NOPROG)
            fl_node_session_lost(n);
        reset_requests(n);
        return n->plc = FL_PLC_NOPROG;
    }
    n->plc = FL_PLC_OK;
    n->caps = s[17];
    if (!n->own_base || s[10] != n->epoch) {
        if (s[10] != n->epoch || !n->own_base) { /* new RUN = PLC copies cleared */
            for (int i = 0; i < FL_PEERS; i++)
                n->p[i].written_ok = false;
            tbl_restart(n); /* new RUN = stage cleared, check the table again */
        }
        if (n->own_base && s[10] != n->epoch)
            reset_requests(n);
        n->epoch = s[10];
        memcpy(n->own, s, sizeof n->own);
        n->own_base = true;
        n->own_change_ms = now - FL_AGE_MAX_MS; /* base: receivers take it without actions */
        n->tx_due = true;
    } else if (memcmp(n->own, s, sizeof n->own)) {
        if (!(n->caps & FL_CAP_TABLE)) /* with D41 b2 the PLC executes its own rows */
            act(n, rows, nrows, n->me, n->own, s); /* own clicks go through the table too */
        memcpy(n->own, s, sizeof n->own);
        n->own_change_ms = now;
        n->tx_due = true;
    }
    n->y = ((uint32_t)s[8] | (uint32_t)s[9] << 16) & FL_ZMASK;

    bool req_zero = !s[12] && !s[13] && !s[14] && !s[15];
    if (n->inflight) {
        if (req_zero) {
            if (s[16] != n->cnt_at_write) {
                n->n_req_ok++;
                n->inflight = false;
                n->retries = 0;
            } else if (n->retries < FL_REQ_RETRY) { /* written but not taken (lost write) */
                n->retries++;
                n->n_req_retry++;
                n->inflight = false;
                uint32_t on = n->fly_on & ~n->pend_off, off = n->fly_off & ~n->pend_on;
                n->pend_on |= on;
                n->pend_off |= off;
            } else {
                n->n_req_lost++;
                n->inflight = false;
                n->retries = 0;
            }
        } else if (now - n->write_ms > FL_REQ_WAIT_MS) {
            n->n_req_stuck++; /* PLC does not clear them: leave the words, stop waiting */
            n->inflight = false;
            n->retries = 0;
            return n->plc;
        } else {
            return n->plc;
        }
    }
    if ((n->pend_on || n->pend_off) && req_zero) {
        uint16_t w[4] = {(uint16_t)n->pend_on, (uint16_t)(n->pend_on >> 16), (uint16_t)n->pend_off,
                         (uint16_t)(n->pend_off >> 16)};
        if (p->write_d(p->ctx, FL_D_REQ, w, 4)) {
            n->n_io++;
            return n->plc = FL_PLC_IOERR;
        }
        n->fly_on = n->pend_on;
        n->fly_off = n->pend_off;
        n->pend_on = n->pend_off = 0;
        n->inflight = true;
        n->cnt_at_write = s[16];
        n->write_ms = now;
        n->n_req_write++;
        return n->plc; /* one write per step */
    }
    bool copy_due = false; /* table frames and copies take turns, neither waits for the other */
    for (int i = 0; i < FL_PEERS && !copy_due; i++) {
        fl_peer_t *q = &n->p[i];
        int idx = fl_station_index(q->src);
        copy_due = q->used && q->base && idx >= 0 && idx != n->me_idx &&
                   !(q->written_ok && !memcmp(q->written, q->w, sizeof q->w));
    }
    if (!copy_due || n->tbl_turn) {
        int tr = tbl_step(n, p, now); /* table: after HA requests */
        if (tr < 0) {
            n->n_io++;
            if (++n->tbl_tries >= FL_TBL_TRIES) { /* fix: table I/O errors count too */
                n->tbl = FL_TBL_FAIL;
                n->tbl_t0 = now;
                n->n_tbl_fail++;
            }
            return n->plc = FL_PLC_IOERR;
        }
        if (tr > 0) {
            n->tbl_turn = false;
            return n->plc;
        }
    }
    n->tbl_turn = true;
    for (int i = 0; i < FL_PEERS; i++) { /* copies with low priority, one per step */
        fl_peer_t *q = &n->p[i];
        int idx = fl_station_index(q->src);
        if (!q->used || !q->base || idx < 0 || idx == n->me_idx)
            continue;
        if (q->written_ok && !memcmp(q->written, q->w, sizeof q->w))
            continue;
        if (p->write_d(p->ctx, (uint16_t)(FL_D_COPY + 8 * idx), q->w, FL_WORDS)) {
            n->n_io++;
            return n->plc = FL_PLC_IOERR;
        }
        memcpy(q->written, q->w, sizeof q->w);
        q->written_ok = true;
        n->n_copy++;
        break;
    }
    return n->plc;
}

bool fl_node_tx(fl_node_t *n, uint32_t now, fl_state_t *out)
{
    if (n->plc != FL_PLC_OK || !n->own_base)
        return false;
    if (!n->tx_due && now - n->last_tx_ms < FL_PERIOD_MS)
        return false;
    memset(out, 0, sizeof *out);
    strcpy(out->src, n->me);
    out->boot_ctr = n->boot_ctr;
    out->seq = ++n->seq;
    out->epoch = n->epoch;
    out->age_ms = now - n->own_change_ms;
    memcpy(out->w, n->own, sizeof n->own);
    n->tx_due = false;
    n->last_tx_ms = now;
    n->n_tx++;
    return true;
}

bool fl_write_allowed(int me_idx, uint16_t d, uint8_t nw)
{
    if (d == FL_D_REQ && nw == 4)
        return true;
    if (d == FL_D_VREQ && nw == FL_WORDS) /* virtual lamp toggle requests from HA (D41 bit1) */
        return true;
    if (d == FL_D_COMMIT && nw == FL_COMMIT_WORDS) /* table commit: sum, ver16, epoch (D41 bit2) */
        return true;
    if (d >= FL_D_STAGE && d < FL_D_STAGE + FL_TBL_WORDS) /* table stage, aligned chunks */
        return nw == FL_TBL_CHUNK && (d - FL_D_STAGE) % FL_TBL_CHUNK == 0;
    if (nw != FL_WORDS || d < FL_D_COPY || (d - FL_D_COPY) % 8)
        return false;
    int idx = (d - FL_D_COPY) / 8;
    return idx < FL_MAX_STATIONS && idx != me_idx;
}

int fx_bridge_key(const uint8_t link_key[FL_KEY_LEN], const char *station, uint8_t out[32])
{
    const size_t ll = sizeof FX_BRIDGE_LABEL - 1;
    size_t sl = station ? nlen(station, 32) : 0;
    if (sl == 0 || sl >= 32)
        return -1;
    uint8_t buf[64 + sizeof FX_BRIDGE_LABEL + 32], ob[64 + 32], ih[32];
    for (int i = 0; i < 64; i++) {
        uint8_t k = i < (int)FL_KEY_LEN ? link_key[i] : 0;
        buf[i] = k ^ 0x36;
        ob[i] = k ^ 0x5c;
    }
    memcpy(buf + 64, FX_BRIDGE_LABEL, ll);
    memcpy(buf + 64 + ll, station, sl);
    fx_sha256(buf, 64 + ll + sl, ih);
    memcpy(ob + 64, ih, 32);
    fx_sha256(ob, sizeof ob, out);
    volatile uint8_t *z[] = {buf, ob, ih}; /* key-derived material */
    size_t zn[] = {sizeof buf, sizeof ob, sizeof ih};
    for (int j = 0; j < 3; j++)
        for (size_t i = 0; i < zn[j]; i++)
            z[j][i] = 0;
    return 0;
}
