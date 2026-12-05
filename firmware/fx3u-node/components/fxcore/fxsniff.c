#include "fxsniff.h"

#include <string.h>

#include "fxproto.h"

void fxsniff_init(fxsniff_t *z)
{
    memset(z, 0, sizeof *z);
    z->baud = FX_BAUD_LOW;
    z->bad_limit = FXS_BAD_LIMIT;
}

/* Every byte of the programming protocol: STX, ETX, ENQ, ACK, NAK and upper-case HEX/commands. */
bool fxsniff_in_alphabet(uint8_t c)
{
    return c == 0x02 || c == 0x03 || c == 0x05 || c == 0x06 || c == 0x15 || (c >= '0' && c <= '9') ||
           (c >= 'A' && c <= 'F');
}

static uint32_t toggle(fxsniff_t *z)
{
    z->baud = z->baud == FX_BAUD_LOW ? FX_BAUD_HIGH : FX_BAUD_LOW;
    z->bad = 0;
    z->cpun = 0;
    z->a5_seen = false;
    z->switches++;
    return z->baud;
}

uint32_t fxsniff_feed(fxsniff_t *z, bool to_cpu, const uint8_t *b, size_t n)
{
    static const uint8_t A5[] = {0x02, 'A', '5', 0x03, '7', '9'};
    for (size_t i = 0; i < n; i++) {
        uint8_t c = b[i];
        if (!fxsniff_in_alphabet(c)) {
            if (++z->bad >= z->bad_limit)
                return toggle(z);
            continue;
        }
        z->bad = 0;
        if (to_cpu) {
            if (z->cpun == sizeof z->cpu)
                memmove(z->cpu, z->cpu + 1, --z->cpun);
            z->cpu[z->cpun++] = c;
            z->a5_seen = z->cpun >= sizeof A5 && !memcmp(z->cpu + z->cpun - sizeof A5, A5, sizeof A5);
        } else if (z->a5_seen && c == 0x06 && z->baud == FX_BAUD_LOW) {
            z->follows++;
            return toggle(z); /* GX and the PLC are at 115200 from the next byte */
        } else if (z->a5_seen) {
            z->a5_seen = false;
        }
    }
    return z->baud;
}
