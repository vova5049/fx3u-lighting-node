/* D24: passive speed follower for the RX-only tap (pure C, host-tested).
 * GX switches the port to 115200 in every session (A5 frame, then ACK). The tap must follow,
 * and must come back to 9600 when the line no longer decodes. */
#ifndef FXSNIFF_H
#define FXSNIFF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FXS_BAD_LIMIT 4u /* bytes outside the protocol alphabet before the speed is toggled */

typedef struct {
    uint32_t baud;       /* speed both tap UARTs should use now */
    uint8_t cpu[8];      /* last bytes on the line to the CPU */
    size_t cpun;
    bool a5_seen;        /* "STX A 5 ETX 7 9" seen; waiting for the PLC ACK */
    uint32_t bad;        /* consecutive bytes outside the alphabet */
    uint32_t bad_limit;  /* FXS_BAD_LIMIT; the relay raises it once the speed is confirmed (D27) */
    uint32_t switches;   /* counters for diagnostics */
    uint32_t follows;    /* switches caused by A5 + ACK */
} fxsniff_t;

void fxsniff_init(fxsniff_t *z);
/* Feed bytes; returns the speed to use (changed => the caller reconfigures both UARTs and
 * drops buffered input). to_cpu: line to the CPU (PC master); else PLC answers. */
uint32_t fxsniff_feed(fxsniff_t *z, bool to_cpu, const uint8_t *b, size_t n);
bool fxsniff_in_alphabet(uint8_t c);

#endif
