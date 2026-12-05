/* FX3U programming-port session (pure C, no ESP-IDF).
 *
 * Port of plc-workbench src/fx3u/client.py `Session` (qualified on CPU 3.11, 9600 7E1).
 * Constants below are 1:1.
 */
#ifndef FXPROTO_H
#define FXPROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FX_BASE 0x1805Cu
#define FX_BLOCK 254u
#define FX_REGION_LEGACY 6096u
#define FX_REGION_16K 32000u
#define FX_HEADER_LEN 92u
#define FX_MAX_RESPONSE 2048u
#define FX_EXCHANGE_DEADLINE_MS 3000u  /* client.py exchange(): deadline = monotonic()+3 */
#define FX_ENQ_ATTEMPTS 3u             /* handshake(attempts=3) */
#define FX_ENQ_RETRY_MS 500u           /* handshake(retry_delay=.5) */
#define FX_RUN_DEADLINE_MS 2000u       /* set_running(): deadline = monotonic()+2 */
#define FX_RUN_POLL_MS 50u             /* set_running(): time.sleep(.05) */
#define FX_CPU_VERSION_ADDR 0x0E02u
#define FX_DIAG_ADDR 0x0E78u           /* D8060..D8069, read on failed transition */
#define FX_QUIET_MS 2000u              /* podlaczenie.md §2: silence on PLC_RX before a session */
#define FX_BAUD_LOW 9600u
#define FX_BAUD_HIGH 115200u
#define FX_BAUD_SETTLE_MS 120u         /* GX: ~130 ms between the A5 ACK and the ENQ at 115200 */
#define FX_DIAG_STATUS_ADDR 0x0E00u    /* D8000..D8012 (D22) */

/* D23: 115200 negotiation copied from three passive GX traces (private wire logs, 2026-11-07).
 * Compiled only with FX_CORE_BAUD_SWITCH (firmware: CONFIG_FX3U_BAUD_SWITCH, needs TX_WIRED). */
/* D26: write of the clock mailbox (8 D words in D0..D127, qualified word-write form '1' of
 * plc-workbench live.py). Compiled only with FX_CORE_CLOCK_SET (CONFIG_FX3U_CLOCK_SET). */
#ifdef FX_CORE_CLOCK_SET
#define FX_CLOCK_COMPILED 1
#else
#define FX_CLOCK_COMPILED 0
#endif
#define FX_D_BASE 0x1000u
#define FX_RTC_ADDR 0x0E1Au   /* D8013..D8019: s, min, h, day, month, year, weekday */
#define FX_WRITE_D_MAX 32u    /* fx_write_d: words per frame (table stage chunk, fxlinks FL_TBL_CHUNK) */
#define FX_CLK_WORDS 8u       /* mailbox: year, month, day, hour, min, sec, weekday, request */
/* Virtual M space: link writes = request words
 * D36..D39 (4 words) or one copy block D48+8*r (8 words, r != own station). Compiled only with
 * FX_CORE_MAILBOX (CONFIG_FX3U_MAILBOX). */
#ifdef FX_CORE_MAILBOX
#define FX_MAILBOX_COMPILED 1
#else
#define FX_MAILBOX_COMPILED 0
#endif

#ifdef FX_CORE_BAUD_SWITCH
#define FX_BAUD_SWITCH_COMPILED 1
#else
#define FX_BAUD_SWITCH_COMPILED 0
#endif

/* D16 at compile time: without FX_CORE_WRITE_ALLOWED the core cannot emit E1/E7/E8,
 * whatever the run-time flag says. The firmware defines it only with
 * CONFIG_FX3U_WRITE_ENABLE=y; host tests define it to exercise the write paths. */
#ifdef FX_CORE_WRITE_ALLOWED
#define FX_WRITE_COMPILED 1
#else
#define FX_WRITE_COMPILED 0
#endif

typedef enum {
    FX_OK = 0,
    FX_ERR_NAK,            /* NakError: does NOT make synchronization uncertain */
    FX_ERR_TIMEOUT,        /* 'Incomplete response' */
    FX_ERR_FRAME,          /* 'Expected framed response', 'Oversized response' */
    FX_ERR_CHECKSUM,       /* 'Checksum mismatch' */
    FX_ERR_UNEXPECTED,     /* unexpected first byte, ACK expected, wrong byte count, bad hex */
    FX_ERR_SYNC,           /* 'Uncertain synchronization; resynchronize before further I/O' */
    FX_ERR_RANGE,          /* argument outside the qualified range (nothing sent) */
    FX_ERR_WRITE_DISABLED, /* frame refused before transmission (build without write) */
    FX_ERR_CPU_PROFILE,    /* CPU version differs from qualified 3.11 profile */
    FX_ERR_STATE,          /* RUN/STOP transition not confirmed, CPU must be RUN, ... */
    FX_ERR_VERIFY,         /* block/image readback differs */
    FX_ERR_PREFLIGHT,      /* preflight image differs from expected; no write performed */
    FX_ERR_HEADER,         /* unknown program header/layout */
    FX_ERR_PROGRAM_SUM,    /* program/header checksum mismatch */
    FX_ERR_IO,             /* transport write failed / short write */
    FX_ERR_FOREIGN,        /* transport saw a foreign master on the line */
    FX_ERR_NOMEM,
} fx_err_t;

const char *fx_err_name(fx_err_t e);

/* Transport. All callbacks are mandatory. read() returns the number of bytes read
 * (0..n) within timeout_ms, or a negative fx_err_t (e.g. -FX_ERR_FOREIGN). */
typedef struct {
    void *ctx;
    int (*write)(void *ctx, const uint8_t *buf, size_t n);
    int (*read)(void *ctx, uint8_t *buf, size_t n, uint32_t timeout_ms);
    uint32_t (*now_ms)(void *ctx);
    void (*sleep_ms)(void *ctx, uint32_t ms);
    void (*flush_input)(void *ctx);
    /* D11: wait until the line to the PLC (PLC_RX tap) has been quiet for quiet_ms.
     * Returns 0, or a negative fx_err_t (-FX_ERR_FOREIGN while traffic persists). */
    int (*wait_quiet)(void *ctx, uint32_t quiet_ms);
    /* Optional: called after every exchange (trace/evidence). rx may be NULL. */
    void (*trace)(void *ctx, const uint8_t *tx, size_t txn, const uint8_t *rx, size_t rxn, fx_err_t err);
    /* Optional (NULL = fixed 9600): change the UART speed of the link. Returns 0 on success. */
    int (*set_baud)(void *ctx, uint32_t baud);
} fx_transport_t;

typedef struct {
    fx_transport_t t;
    bool sync_uncertain;
    bool write_enabled;     /* compile-time policy injected by the caller (D16) */
    uint32_t region_size;   /* FX_REGION_LEGACY or FX_REGION_16K after qualification */
    uint8_t header[FX_HEADER_LEN];
    bool header_valid;
    uint8_t rx[FX_MAX_RESPONSE + 4];
    size_t rxn;
    uint32_t baud;          /* current link speed (FX_BAUD_LOW after init) */
    uint32_t baud_pref;     /* D23: FX_BAUD_HIGH = negotiate 115200 after a 9600 handshake */
    bool baud_switch;       /* D23 run-time permission; effective only if FX_BAUD_SWITCH_COMPILED */
    fx_err_t baud_err;      /* result of the last negotiation attempt (FX_OK = at FX_BAUD_HIGH) */
    int clk_base;           /* D26: first D of the clock mailbox (0..120), -1 = no clock writes */
    int link_me;            /* links: -2 = no link writes, else own station index (-1 = none) */
    bool link_armed;        /* links: PLC signature seen in this session; false = no writes */
    bool tbl_armed;         /* links table: D41 bit 2 seen with the signature */
    /* D27: pair learned from a GX session on this CPU: 0x0EE8 value (4 B) + what GX wrote to
     * 0x0EEC (4 B). Used only when 0x0EE8 reads exactly the same value. */
    uint8_t baud_learned[8];
    bool baud_learned_set;
    uint8_t baud_key[4];    /* value for 0x0EEC chosen for the switch in progress */
    bool baud_key_set;
    uint8_t baud_guard_seen[4]; /* last 0x0EE8 value read (diagnostics) */
    bool baud_guard_known;
} fx_session_t;

void fx_session_init(fx_session_t *s, const fx_transport_t *t, bool write_enabled);

/* Frame helpers (exposed for tests). */
size_t fx_frame(const char *payload, uint8_t *out, size_t cap);
fx_err_t fx_payload(const uint8_t *rx, size_t n, const uint8_t **body, size_t *body_len);

/* D16 policy: is this exact frame allowed to leave the device? */
bool fx_frame_allowed(const uint8_t *tx, size_t n, bool write_enabled);

fx_err_t fx_exchange(fx_session_t *s, const uint8_t *tx, size_t n);
fx_err_t fx_handshake(fx_session_t *s);
fx_err_t fx_open(fx_session_t *s);            /* flush, ENQ/ACK, CPU version check */
fx_err_t fx_resynchronize(fx_session_t *s);
fx_err_t fx_read(fx_session_t *s, uint16_t addr, uint8_t count, uint8_t *out);
fx_err_t fx_running(fx_session_t *s, bool *run);
fx_err_t fx_set_running(fx_session_t *s, bool run);
fx_err_t fx_read_header(fx_session_t *s, uint8_t out[FX_HEADER_LEN]);
fx_err_t fx_qualify_full_region(fx_session_t *s);
fx_err_t fx_read_block(fx_session_t *s, uint32_t offset, uint8_t *out);
fx_err_t fx_write_block(fx_session_t *s, uint32_t offset, const uint8_t *data);
fx_err_t fx_image(fx_session_t *s, uint8_t *out, void (*progress)(void *, uint32_t, uint32_t), void *pctx);

/* D23: is this an exact GX baud-switch frame: A5, or the 0x0EEC write with the value chosen for the
 * switch in progress (s->baud_key)? (false without FX_CORE_BAUD_SWITCH) */
bool fx_frame_baud_switch(const fx_session_t *s, const uint8_t *tx, size_t n);
/* D23/D27: value GX writes to 0x0EEC for this 0x0EE8 value: built-in pairs from GX traces, then the
 * learned pair. false = unknown CPU: nothing is written. */
bool fx_baud_key(const fx_session_t *s, const uint8_t guard[4], uint8_t key[4]);
/* D23: 9600 -> 115200 with the GX sequence. Needs an open session at 9600. On any failure the
 * session is returned to 9600 when possible; s->baud tells the result. */
fx_err_t fx_switch_baud_high(fx_session_t *s);

/* D26: is this a word write that stays inside the clock mailbox? (false without FX_CORE_CLOCK_SET) */
bool fx_frame_clock(const fx_session_t *s, const uint8_t *tx, size_t n);
/* Links: request words or a copy block (fl_write_allowed), only when armed. False without
 * FX_CORE_MAILBOX. */
bool fx_frame_box(const fx_session_t *s, const uint8_t *tx, size_t n);
/* D26 / links: write words w[0..nw) to D(d)..D(d+nw-1); refused unless the frame passes
 * fx_frame_clock or fx_frame_box. ACK = accepted. */
fx_err_t fx_write_d(fx_session_t *s, uint16_t d, const uint16_t *w, uint8_t nw);

/* layout.py */
#ifdef FX_TEST_HEADER_DIGEST
extern uint8_t FX_16K_STATIC_HEADER_SHA256[32]; /* host tests may use a synthetic header */
#else
extern const uint8_t FX_16K_STATIC_HEADER_SHA256[32];
#endif
fx_err_t fx_qualify_program_header(const uint8_t header[FX_HEADER_LEN]);
fx_err_t fx_validate_program_checksum(const uint8_t header[FX_HEADER_LEN], const uint8_t *program, size_t n);

/* Platform hash (port_openssl.c on host, port_mbedtls.c on target). */
void fx_sha256(const uint8_t *data, size_t n, uint8_t out[32]);

#ifdef __cplusplus
}
#endif
#endif
