/* Program deployment state machine: port of plc-workbench client.py Session.deploy
 * (RAM only, same fixed region, full image compare in STOP before RUN, restore of the
 * preflight image on failure, no automatic retry of an uncertain write) plus the
 * explicit post-reset recovery of design decision D17. leave_stopped is not ported. */
#ifndef FXDEPLOY_H
#define FXDEPLOY_H

#include "fxproto.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { FX_MODE_UNKNOWN = -1, FX_MODE_STOP = 0, FX_MODE_RUN = 1 } fx_mode_t;

typedef enum {
    FX_PHASE_PREFLIGHT = 0,
    FX_PHASE_WRITE,
    FX_PHASE_VERIFY_STOP,
    FX_PHASE_VERIFY_RUN,
    FX_PHASE_RECOVERY,
    FX_PHASE_READ, /* full image read (preflight, verification, recovery); lets the caller reset a WDT */
} fx_phase_t;

typedef struct {
    void *ctx;
    /* Called once before the first STOP, only if a write will follow. Must persist the
     * D17 marker (images first, marker last). Non-zero return aborts before STOP. */
    int (*before_stop)(void *ctx, const uint8_t *before, const uint8_t *candidate, uint32_t size);
    void (*progress)(void *ctx, fx_phase_t phase, uint32_t done, uint32_t total);
} fx_deploy_hooks_t;

typedef struct {
    bool ok;
    fx_err_t error;
    bool touched;              /* a STOP was requested */
    bool recovered;            /* preflight image restored and verified, RUN confirmed */
    fx_err_t recovery_error;
    fx_mode_t final_mode;
    uint32_t dirty_blocks;
    uint8_t before_sha256[32];
    uint8_t candidate_sha256[32];
    uint32_t stop_ms;          /* host-observed STOP request to confirmed RUN (success path) */
} fx_deploy_report_t;

/* candidate/before/scratch: region-sized buffers owned by the caller.
 * layout_16k selects the 32000 B header-qualified region (qualify_full_region first). */
fx_err_t fx_deploy(fx_session_t *s, bool layout_16k, const uint8_t *candidate, uint32_t size,
                   const uint8_t expected_sha256[32], uint8_t *before, uint8_t *scratch,
                   const fx_deploy_hooks_t *hooks, fx_deploy_report_t *report);

typedef enum {
    FX_RECOVER_REFUSED = 0,      /* image contains a block that is neither base nor candidate */
    FX_RECOVER_CANDIDATE_KEPT,   /* (c)/(e) deployment had completed: kept, RUN verified */
    FX_RECOVER_BASE_KEPT,        /* (d)/(e) nothing was written: kept, RUN verified */
    FX_RECOVER_BASE_RESTORED,    /* (f) mixed image: base written and verified, RUN */
    FX_RECOVER_FAILED,
} fx_recover_outcome_t;

typedef struct {
    fx_recover_outcome_t outcome;
    fx_err_t error;
    fx_mode_t final_mode;
    bool candidate_installed;    /* caller stores seq when true */
} fx_recover_report_t;

/* D17 explicit recovery. base/candidate: images persisted before STOP. scratch: buffer. */
fx_err_t fx_recover(fx_session_t *s, bool layout_16k, const uint8_t *base, const uint8_t *candidate,
                    uint32_t size, uint8_t *scratch, const fx_deploy_hooks_t *hooks,
                    fx_recover_report_t *report);

#ifdef __cplusplus
}
#endif
#endif
