/* fxlinks: shared virtual M space between PLCs over a broadcast radio (ESP-NOW).
 * Pure C, no IDF: time, radio and PLC access are
 * injected, so host tests drive every path.
 *
 * PLC contract (generator tools/build_station.py, stations/config.py VSPACE), status window
 * D24..D40 read in one go:
 *   D24..D31 own block image: 2 words per click type (bit b = button b, 24 used)
 *   D32..D33 Y image (zones 0..23)   D34 epoch (INC on every RUN)   D35 signature 22099
 *   D36..D37 request ON, D38..D39 request OFF (bit = zone; the PLC clears them every scan)
 *   D40 counter of accepted requests   D41 program capabilities (bit 0 = clock mailbox D80..D87)
 *   D48 + 8*s .. +7: copy of the block of station s (s != me), written by the node.
 *
 * STATE frame (little endian), then HMAC-SHA256 truncated to 16 B over everything before it:
 *   0 'F','V'  2 version 1  3 type 1
 *   4 src[16]  20 boot_ctr u32  24 seq u32  28 epoch u16  30 0  32 age_ms u32
 *   36 words[8]  52 0 (4 B)  56 hmac[16]   -> 72 B */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FL_FRAME_LEN 72u
#define FL_STATION_LEN 16u
#define FL_KEY_LEN 32u
#define FL_WORDS 8u
#define FL_ZONES 24u
#define FL_TYPES 4u
#define FL_ZMASK 0xFFFFFFu

/* PLC addresses (stations/config.py VSPACE is the source) */
#define FL_D_STATUS 24u
#define FL_STATUS_WORDS 18u /* D24..D41 */
#define FL_CAP_CLOCK 1u      /* D41 bit 0: clock mailbox D80..D87 (TWR) in the program */
#define FL_D_CLOCK 80u
#define FL_CAP_VLAMP 2u      /* D41 bit 1: virtual lamp toggle mailbox D88..D95 in the program */
#define FL_D_VREQ 88u        /* 2 words per click type like D24..D31; the PLC toggles and clears them */
#define FL_CAP_TABLE 4u      /* D41 bit 2: links table interpreter */
#define FL_D_TBL 202u        /* D202 magic, D203 ver16, D204 NOT ver16, D205 spare, D206..D397 rows */
#define FL_TBL_MAGIC 18008u  /* 0x4658 "FX" */
#define FL_D_ROWS 206u
#define FL_D_COMMIT 592u     /* D592 image sum, D593 ver16, D594 epoch: one 3-word write after a verified
                              * stage; the PLC copies only in the same RUN epoch, sets the
                              * header (D205 = sum) and clears D593 */
#define FL_COMMIT_WORDS 3u
#define FL_D_TBL_STAT 621u   /* PLC table state: b0 header valid, b1 rolling sum matches (3 = the PLC uses the
                              * table, else 1:1); read with every CHECK (2026-12-03: data OK but PLC in 1:1) */
#define FL_D_STAGE 400u      /* D400..D591, the same layout as D206..D397 */
#define FL_TBL_WORDS 192u
#define FL_TBL_CHUNK 32u     /* words per stage write / read-back */
#define FL_D_REQ 36u
#define FL_D_COPY 48u
#define FL_MAX_STATIONS 4
#define FL_SIGNATURE 22099u

#define FL_PERIOD_MS 2000u  /* STATE repeat without a change */
#define FL_AGE_MAX_MS 3000u /* an older change is only a new base, never an action */
#define FL_GAP_MS (FL_PERIOD_MS + 1500u) /* silence longer than this = new base */
#define FL_REQ_RETRY 2u
#define FL_REQ_WAIT_MS 1000u /* request words still set after this: PLC does not scan, give up */

enum { FL_CLICK_SINGLE = 1, FL_CLICK_DOUBLE = 2, FL_CLICK_TRIPLE = 3, FL_CLICK_LONG = 4 };
enum { FL_ACT_FOLLOW = 1, FL_ACT_TOGGLE = 2, FL_ACT_ON = 3, FL_ACT_OFF = 4 };

typedef struct {
    char src[FL_STATION_LEN + 1];
    uint32_t boot_ctr, seq, age_ms;
    uint16_t epoch;
    uint16_t w[FL_WORDS];
} fl_state_t;

size_t fl_encode(const fl_state_t *f, const uint8_t key[FL_KEY_LEN], uint8_t out[FL_FRAME_LEN]);
/* false on wrong length, magic, version, type, padding, station name or HMAC */
bool fl_decode(const uint8_t *b, size_t n, const uint8_t key[FL_KEY_LEN], fl_state_t *f);

/* Station index from its name: "plc1".."plc4" -> 0..3, else -1 (no copy slot, e.g. bench1). */
int fl_station_index(const char *name);

/* ---- links table: (src, type, input) -> (dst, zone, action); validated by the loader ---- */
typedef struct {
    char src[FL_STATION_LEN + 1], dst[FL_STATION_LEN + 1];
    uint8_t type, input, zone, action;
} fl_link_t;
/* NULL = row is valid; D1: type long allows only on/off. */
const char *fl_link_check(const fl_link_t *l);

/* Applies the changed virtual bits of `src` to the rows for `me`. chg[t]/val[t]: changed bits and
 * their new values for type t+1. Actions are applied one after the other on a copy of y (D1).
 * Result: zones touched, as ON/OFF request masks. Returns the number of rows applied. */
int fl_apply(const fl_link_t *rows, int n, const char *me, const char *src, const uint32_t chg[FL_TYPES],
             const uint32_t val[FL_TYPES], uint32_t y, uint32_t *req_on, uint32_t *req_off);

/* ---- PLC port (injected) ---- */
typedef struct {
    void *ctx;
    int (*read_d)(void *ctx, uint16_t d, uint16_t *w, uint8_t n); /* 0 = OK */
    int (*write_d)(void *ctx, uint16_t d, const uint16_t *w, uint8_t n);
} fl_plc_t;

/* ---- node state ---- */
#define FL_PEERS 8
typedef struct {
    bool used, base;
    char src[FL_STATION_LEN + 1];
    uint32_t boot_ctr, seq;
    uint16_t epoch;
    uint16_t w[FL_WORDS];
    uint16_t written[FL_WORDS];
    bool written_ok;
    uint32_t last_rx_ms;
} fl_peer_t;

typedef enum { FL_PLC_UNKNOWN, FL_PLC_OK, FL_PLC_NOPROG, FL_PLC_IOERR } fl_plc_state_t;

/* ---- PLC links table ---- */
typedef struct {
    uint8_t type, input, action, ref; /* type 1..4, action 0 toggle 1 on 2 off 3 group */
    uint32_t mask;                    /* zones, bits 0..23, not 0 */
} fl_prow_t;
#define FL_PROWS 96
#define FL_TBL_CHECK_MS 1000u     /* header check period */
#define FL_TBL_FULL_MS 600000u    /* full read-back of the active table (10 min) */
#define FL_TBL_WAIT_MS 2000u      /* commit taken / D593 free within this time */
#define FL_TBL_TRIES 3u           /* transactions per version before a pause */
#define FL_TBL_PAUSE_MS 60000u
#define FL_TBL_PST_MS 10000u      /* D621 read period (not a second frame on every CHECK) */
/* NULL = row is valid (the same rules as tools/links_tool.py check_plc) */
const char *fl_prow_check(const fl_prow_t *r);
/* 192 words for D206..D397: lo = zones 0..15, hi = zones 16..23 | action << 8 | ref << 10 */
void fl_tbl_image(const fl_prow_t *rows, int n, uint16_t img[FL_TBL_WORDS]);
uint16_t fl_ver16(uint32_t ver);
uint16_t fl_sum16(const uint16_t img[FL_TBL_WORDS]);
typedef enum { FL_TBL_OFF, FL_TBL_CHECK, FL_TBL_FULL, FL_TBL_FREE, FL_TBL_WRITE, FL_TBL_VERIFY, FL_TBL_COMMIT,
               FL_TBL_WAIT, FL_TBL_OK, FL_TBL_FAIL } fl_tbl_state_t;

typedef struct {
    char me[FL_STATION_LEN + 1];
    int me_idx;
    uint32_t boot_ctr, seq;
    /* PLC side */
    fl_plc_state_t plc;
    bool own_base;          /* own block read at least once in this epoch/session */
    uint16_t epoch;
    uint16_t own[FL_WORDS];
    uint32_t own_change_ms, last_tx_ms;
    bool tx_due;
    uint32_t y;             /* last Y image */
    uint16_t caps;          /* D41 of the last read (0 = unknown) */
    /* requests */
    uint32_t pend_on, pend_off;  /* not written yet */
    uint32_t fly_on, fly_off;    /* written, waiting for the PLC */
    bool inflight;
    uint16_t cnt_at_write;
    uint32_t write_ms;
    uint8_t retries;
    fl_peer_t p[FL_PEERS];
    /* PLC table (D41 bit 2) */
    bool tbl_have;                       /* a table for this station came in a signed blob */
    uint16_t tbl_img[FL_TBL_WORDS], tbl_ver, tbl_sum;   /* wanted */
    uint16_t tx_img[FL_TBL_WORDS], tx_ver, tx_sum;      /* frozen for one transaction */
    fl_tbl_state_t tbl;
    uint8_t tbl_chunk, tbl_tries;
    bool tbl_turn;                       /* table and copies take turns */
    bool tbl_full_due;
    uint32_t tbl_t0, tbl_check_ms, tbl_full_ms;
    uint16_t tbl_plc_ver;                /* D203 seen last (0 = no valid header) */
    uint16_t tbl_pstat;                  /* D621 seen last (0xFFFF = not read or session lost) */
    bool tbl_pst_due;                    /* read D621 at the next CHECK (after a commit, a new session) */
    uint8_t tbl_pst_wait;                /* after a commit: CHECKs left that read D621 until it shows 3 */
    uint32_t tbl_pst_ms, n_pst;          /* time of the last D621 read; count of D621 reads */
    uint32_t n_tbl_commit, n_tbl_ok, n_tbl_fail, n_tbl_repair;
    /* statistics */
    uint32_t n_tx, n_rx, n_rx_old, n_rx_base, n_rx_stale, n_actions, n_req_write, n_req_ok, n_req_retry,
        n_req_lost, n_req_stuck, n_copy, n_io, n_peer_full;
} fl_node_t;

void fl_node_init(fl_node_t *n, const char *me, uint32_t boot_ctr);
/* STATE from the radio (already decoded), received at rx_ms, processed at now. The time
 * in the queue counts to the age; after a silence > FL_GAP_MS the frame is a base.
 * Returns true when the frame was accepted (not old, not own). */
bool fl_node_rx(fl_node_t *n, const fl_state_t *f, const fl_link_t *rows, int nrows, uint32_t rx_ms, uint32_t now);
/* Zone command (Home Assistant): merged with the pending requests; latest wins per zone. */
void fl_node_zone(fl_node_t *n, uint8_t zone, bool on);
/* One 100 ms step on the PLC: read the window, own changes, requests, one copy write. Call
 * fl_node_session_lost() after a port reconnect. Returns the PLC state. */
fl_plc_state_t fl_node_step(fl_node_t *n, const fl_plc_t *p, const fl_link_t *rows, int nrows, uint32_t now);
void fl_node_session_lost(fl_node_t *n);
/* New wanted table (from a verified blob); a running transaction ends first with its frozen image. */
void fl_node_set_table(fl_node_t *n, const uint16_t img[FL_TBL_WORDS], uint16_t ver16);
/* STATE to send now (own block changed, or FL_PERIOD_MS passed); false = nothing. */
bool fl_node_tx(fl_node_t *n, uint32_t now, fl_state_t *out);
/* Write filter helper: is (d, nw) a write the node may make? me_idx < 0 = no copy slots. */
bool fl_write_allowed(int me_idx, uint16_t d, uint8_t nw);

/* Bridge 5020 TLS-PSK key of one station:
 * HMAC-SHA256(link_key, "fx3u-bridge-5020|" + station). Same derivation in tools/bridge_psk_proxy.py. */
#define FX_BRIDGE_LABEL "fx3u-bridge-5020|"
int fx_bridge_key(const uint8_t link_key[FL_KEY_LEN], const char *station, uint8_t out[32]);
