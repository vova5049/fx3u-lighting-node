/* Deterministic FX3U programming-port emulator for host tests (C tests and, through
 * ctypes, the Python reference Session). It models only what the qualified client uses.
 * It is a test model, not evidence about the real CPU. */
#ifndef FXEMU_H
#define FXEMU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define EMU_PROG 32000u

typedef enum {
    EMU_F_NONE = 0,
    EMU_F_NAK_AT,          /* NAK instead of the normal reply at exchange index v */
    EMU_F_SILENT_AT,       /* no reply at exchange index v (timeout) */
    EMU_F_BADSUM_AT,       /* corrupted checksum at exchange index v */
    EMU_F_STOP_IGNORED,    /* STOP is ACKed but never takes effect */
    EMU_F_RUN_IGNORED,     /* RUN is ACKed but never takes effect */
    EMU_F_WRITE_FLIP_AT,   /* the v-th E1 write stores one flipped byte */
    EMU_F_CPU_VERSION,     /* report a different CPU version word */
    EMU_F_FIRST_ENQ_NAK,   /* NAK for the first v ENQ */
    EMU_F_SILENT_WRITE,    /* the v-th E1 is applied but gets no reply (uncertain write) */
    EMU_F_NAK_WRITE,       /* the v-th E1 is refused with NAK (not applied) */
    EMU_F_BADSUM_AFTER_WRITE, /* the first data reply after the v-th E1 has a bad checksum */
    EMU_F_BAUD_GUARD,      /* 0x0EE8 holds another value than GX saw (D23 guard) */
    EMU_F_BAUD_NO_SWITCH,  /* A5 is ACKed but the port stays at 9600 */
    EMU_F_COUNT
} emu_fault_t;

typedef struct {
    uint8_t prog[EMU_PROG];
    uint8_t header[92];
    bool has_header;
    uint8_t dev[0x10000];
    bool run;
    int pending;           /* -1 none, 0 -> STOP, 1 -> RUN */
    int polls_left;
    int transition_polls;  /* F501 answers before a requested transition is visible */
    int fault[EMU_F_COUNT];
    int exchange;          /* index of the current request (0-based) */
    int writes;
    int enq_seen;
    int badsum_armed;
    uint8_t in[4200];
    size_t inn;
    uint8_t out[4200];
    size_t outn, outpos;
    uint32_t baud;         /* PLC port speed */
    uint32_t line_baud;    /* speed of the client; mismatch = garbage */
    int baud_frames;       /* D23 frames accepted (E1 0x0EEC, A5) */
} fxemu_t;

fxemu_t *fxemu_new(void);
void fxemu_free(fxemu_t *e);
void fxemu_set_prog(fxemu_t *e, const uint8_t *p, size_t n);
void fxemu_get_prog(const fxemu_t *e, uint8_t *p, size_t n);
void fxemu_set_header(fxemu_t *e, const uint8_t *h); /* NULL = no header (legacy) */
void fxemu_set_run(fxemu_t *e, bool run);
bool fxemu_get_run(const fxemu_t *e);
void fxemu_set_fault(fxemu_t *e, int fault, int value);
void fxemu_set_transition_polls(fxemu_t *e, int polls);
void fxemu_feed(fxemu_t *e, const uint8_t *b, size_t n);
size_t fxemu_take(fxemu_t *e, uint8_t *b, size_t cap);
size_t fxemu_pending(const fxemu_t *e);
void fxemu_recompute_sum(fxemu_t *e);
void fxemu_set_line_baud(fxemu_t *e, uint32_t baud);

#endif
