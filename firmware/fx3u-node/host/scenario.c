/* Shared scenarios for the C tests and the Python differential test (via ctypes). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fxemu.h"
#include "fxproto.h"

static uint32_t rng = 0x12345678u;
static uint8_t next_byte(void)
{
    rng = rng * 1664525u + 1013904223u;
    return (uint8_t)(rng >> 24);
}

static int load_header(uint8_t h[92])
{
    const char *path = getenv("FX_HEADER_BIN");
    if (!path) {
#ifdef FX_TEST_HEADER_DIGEST
        /* synthetic header: make it the qualified one for this test build only */
        for (int i = 0; i < 92; i++)
            h[i] = (uint8_t)(0x30 + i);
        uint8_t tmp[92];
        memcpy(tmp, h, 92);
        tmp[2] = tmp[3] = 0;
        fx_sha256(tmp, 92, FX_16K_STATIC_HEADER_SHA256);
        return 0;
#else
        return -1;
#endif
    }
    FILE *f = fopen(path, "rb");
    if (!f)
        return -1;
    size_t n = fread(h, 1, 92, f);
    fclose(f);
    return n == 92 ? 0 : -1;
}

/* Returns 0 on success, 1 if the scenario needs a missing external file (skip), -1 unknown.
 * Fills the emulator, the candidate image, its size, the expected preflight SHA-256. */
int fxemu_setup_scenario(fxemu_t *e, const char *name, uint8_t *candidate, uint32_t *size,
                         uint8_t expected[32], int *layout16k)
{
    rng = 0x12345678u;
    bool big = strstr(name, "16k") != NULL;
    *layout16k = big;
    *size = big ? FX_REGION_16K : FX_REGION_LEGACY;
    uint8_t *base = malloc(EMU_PROG);
    memset(base, 0xFF, EMU_PROG);
    for (uint32_t i = 0; i < *size; i++)
        base[i] = next_byte();
    if (big) {
        uint8_t h[92];
        if (load_header(h)) {
            free(base);
            return 1;
        }
        fxemu_set_prog(e, base, EMU_PROG);
        fxemu_set_header(e, h);
    } else {
        fxemu_set_prog(e, base, EMU_PROG);
        fxemu_set_header(e, NULL);
    }
    memcpy(candidate, base, *size);
    /* dirty blocks 3 and 10 (and the last, short, block) */
    candidate[3 * FX_BLOCK + 7] ^= 0x55;
    candidate[10 * FX_BLOCK + 100] ^= 0xAA;
    candidate[*size - 2] ^= 0x01;
    fx_sha256(base, *size, expected);
    free(base);

    if (!strncmp(name, "ok", 2))
        return 0;
    if (strstr(name, "enq_nak2"))
        fxemu_set_fault(e, EMU_F_FIRST_ENQ_NAK, 2);
    else if (strstr(name, "stop_ignored"))
        fxemu_set_fault(e, EMU_F_STOP_IGNORED, 1);
    else if (strstr(name, "run_ignored"))
        fxemu_set_fault(e, EMU_F_RUN_IGNORED, 1);
    else if (strstr(name, "write_flip"))
        fxemu_set_fault(e, EMU_F_WRITE_FLIP_AT, 2);
    else if (strstr(name, "badsum_write"))
        fxemu_set_fault(e, EMU_F_BADSUM_AFTER_WRITE, 1); /* readback of the 1st written block */
    else if (strstr(name, "silent_write"))
        fxemu_set_fault(e, EMU_F_SILENT_WRITE, 2); /* 2nd E1 applied, no ACK */
    else if (strstr(name, "nak_write"))
        fxemu_set_fault(e, EMU_F_NAK_WRITE, 1);
    else if (strstr(name, "not_run"))
        fxemu_set_run(e, false);
    else if (strstr(name, "preflight")) {
        expected[0] ^= 1;
    } else
        return -1;
    return 0;
}
