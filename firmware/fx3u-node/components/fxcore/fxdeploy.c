/* Port of plc-workbench client.py Session.deploy (leave_stopped=False) + D17 recover. */
#include "fxdeploy.h"

#include <string.h>

static void progress(const fx_deploy_hooks_t *h, fx_phase_t p, uint32_t d, uint32_t t)
{
    if (h && h->progress)
        h->progress(h->ctx, p, d, t);
}

/* full reads take tens of seconds at 9600 bit/s; report them so the caller can feed its WDT. */
static void read_progress(void *ctx, uint32_t done, uint32_t total)
{
    progress((const fx_deploy_hooks_t *)ctx, FX_PHASE_READ, done, total);
}

static uint32_t blen(uint32_t size, uint32_t off)
{
    return size - off < FX_BLOCK ? size - off : FX_BLOCK;
}

static fx_mode_t final_mode(fx_session_t *s)
{
    bool run;
    if (fx_running(s, &run))
        return FX_MODE_UNKNOWN;
    return run ? FX_MODE_RUN : FX_MODE_STOP;
}

static fx_err_t stop_verified(fx_session_t *s)
{
    fx_err_t e = fx_set_running(s, false);
    if (e)
        return e;
    bool run;
    if ((e = fx_running(s, &run)))
        return e;
    return run ? FX_ERR_STATE : FX_OK; /* 'STOP verification failed before program access' */
}

/* Writes the blocks of `target` where `mask` differs (all listed blocks), with per-block
 * readback, then compares the full image. Used by deploy (dirty) and recovery. */
static fx_err_t write_blocks(fx_session_t *s, const uint8_t *target, const uint8_t *dirty_ref,
                             uint32_t size, bool readback, fx_phase_t phase, const fx_deploy_hooks_t *h,
                             uint8_t *scratch, uint32_t ndirty)
{
    uint32_t done = 0;
    for (uint32_t off = 0; off < size; off += FX_BLOCK) {
        uint32_t n = blen(size, off);
        if (memcmp(dirty_ref + off, target + off, n) == 0)
            continue;
        fx_err_t e = fx_write_block(s, off, target + off);
        if (e)
            return e;
        if (readback) {
            if ((e = fx_read_block(s, off, scratch)))
                return e;
            if (memcmp(scratch, target + off, n))
                return FX_ERR_VERIFY; /* 'Block readback differs' */
        }
        progress(h, phase, ++done, ndirty);
    }
    return FX_OK;
}

fx_err_t fx_deploy(fx_session_t *s, bool layout_16k, const uint8_t *candidate, uint32_t size,
                   const uint8_t expected_sha256[32], uint8_t *before, uint8_t *scratch,
                   const fx_deploy_hooks_t *hooks, fx_deploy_report_t *r)
{
    memset(r, 0, sizeof *r);
    r->final_mode = FX_MODE_UNKNOWN;
    fx_sha256(candidate, size, r->candidate_sha256);
    fx_err_t e = FX_OK;
    if (!s->write_enabled) { /* D16: refuse before any PLC access */
        r->error = FX_ERR_WRITE_DISABLED;
        r->final_mode = FX_MODE_UNKNOWN;
        return FX_ERR_WRITE_DISABLED;
    }

    /* --- preflight (no write possible before this block completes) --- */
    if (layout_16k) {
        if ((e = fx_qualify_full_region(s)))
            goto fail_untouched;
    } else {
        s->region_size = FX_REGION_LEGACY;
    }
    if (size != s->region_size) {
        e = FX_ERR_RANGE; /* 'Wrong region size' */
        goto fail_untouched;
    }
    if ((e = fx_image(s, before, read_progress, (void *)hooks)))
        goto fail_untouched;
    fx_sha256(before, size, r->before_sha256);
    if (memcmp(r->before_sha256, expected_sha256, 32)) {
        e = FX_ERR_PREFLIGHT;
        goto fail_untouched;
    }
    if (layout_16k && (e = fx_validate_program_checksum(s->header, before, size)))
        goto fail_untouched;
    bool run;
    if ((e = fx_running(s, &run)))
        goto fail_untouched;
    if (!run) {
        e = FX_ERR_STATE; /* 'CPU must initially be RUN' */
        goto fail_untouched;
    }
    for (uint32_t off = 0; off < size; off += FX_BLOCK)
        if (memcmp(before + off, candidate + off, blen(size, off)))
            r->dirty_blocks++;
    progress(hooks, FX_PHASE_PREFLIGHT, 1, 1);

    uint32_t t0 = 0;
    if (r->dirty_blocks) {
        if (hooks && hooks->before_stop && hooks->before_stop(hooks->ctx, before, candidate, size)) {
            e = FX_ERR_IO; /* D17 marker could not be persisted: never STOP without it */
            goto fail_untouched;
        }
        r->touched = true;
        t0 = s->t.now_ms(s->t.ctx);
        if ((e = stop_verified(s)))
            goto fail_touched;
        if ((e = write_blocks(s, candidate, before, size, true, FX_PHASE_WRITE, hooks, scratch,
                              r->dirty_blocks)))
            goto fail_touched;
        if ((e = fx_image(s, scratch, read_progress, (void *)hooks)))
            goto fail_touched;
        if (memcmp(scratch, candidate, size)) {
            e = FX_ERR_VERIFY; /* 'Stopped image differs' */
            goto fail_touched;
        }
        progress(hooks, FX_PHASE_VERIFY_STOP, 1, 1);
        if ((e = fx_set_running(s, true)))
            goto fail_touched;
        r->stop_ms = s->t.now_ms(s->t.ctx) - t0;
    }
    if (layout_16k && (e = fx_qualify_full_region(s)))
        goto fail_touched;
    if ((e = fx_image(s, scratch, read_progress, (void *)hooks)))
        goto fail_touched;
    if (layout_16k && (e = fx_validate_program_checksum(s->header, scratch, size)))
        goto fail_touched;
    if (memcmp(scratch, candidate, size)) {
        e = FX_ERR_VERIFY; /* 'Final image/RUN verification failed' */
        goto fail_touched;
    }
    if ((e = fx_running(s, &run)))
        goto fail_touched;
    if (!run) {
        e = FX_ERR_VERIFY;
        goto fail_touched;
    }
    progress(hooks, FX_PHASE_VERIFY_RUN, 1, 1);
    r->ok = true;
    r->final_mode = FX_MODE_RUN;
    return FX_OK;

fail_touched:
    r->error = e;
    if (r->touched) {
        fx_err_t re = FX_OK;
        if (s->sync_uncertain)
            re = fx_resynchronize(s);
        if (!re)
            re = stop_verified(s); /* 'Recovery STOP verification failed before program access' */
        if (!re) /* restore all possibly touched blocks, including uncertain writes */
            re = write_blocks(s, before, candidate, size, false, FX_PHASE_RECOVERY, hooks, scratch,
                              r->dirty_blocks);
        if (!re)
            re = fx_image(s, scratch, read_progress, (void *)hooks);
        if (!re && memcmp(scratch, before, size))
            re = FX_ERR_VERIFY; /* 'Recovery image differs' */
        if (!re)
            re = fx_set_running(s, true);
        if (!re && layout_16k) {
            re = fx_qualify_full_region(s);
            if (!re)
                re = fx_validate_program_checksum(s->header, scratch, size);
        }
        if (re) {
            r->recovery_error = re;
            fx_set_running(s, false); /* 'final_stop': best effort, result read below */
        } else {
            r->recovered = true;
        }
    }
    r->final_mode = final_mode(s); /* never inferred from a command ACK */
    return e;

fail_untouched:
    /* Like Session.deploy: nothing was touched, no extra state read; the mode is unobserved. */
    r->error = e;
    r->final_mode = FX_MODE_UNKNOWN;
    return e;
}

fx_err_t fx_recover(fx_session_t *s, bool layout_16k, const uint8_t *base, const uint8_t *candidate,
                    uint32_t size, uint8_t *scratch, const fx_deploy_hooks_t *hooks,
                    fx_recover_report_t *r)
{
    memset(r, 0, sizeof *r);
    r->outcome = FX_RECOVER_FAILED;
    r->final_mode = FX_MODE_UNKNOWN;
    fx_err_t e;
    if (!s->write_enabled) { /* D16 */
        r->error = FX_ERR_WRITE_DISABLED;
        return FX_ERR_WRITE_DISABLED;
    }
    if (s->sync_uncertain && (e = fx_resynchronize(s)))
        goto out;
    if (layout_16k) { /* (a) */
        if ((e = fx_qualify_full_region(s)))
            goto out;
    } else {
        s->region_size = FX_REGION_LEGACY;
    }
    if (size != s->region_size) {
        e = FX_ERR_RANGE;
        goto out;
    }
    if ((e = fx_image(s, scratch, read_progress, (void *)hooks))) /* (b) */
        goto out;
    bool is_base = memcmp(scratch, base, size) == 0;
    bool is_cand = memcmp(scratch, candidate, size) == 0;
    /* (g) a block that differs from base outside the dirty positions (base != candidate)
     * is a foreign change: refuse. Unknown content on a dirty position is an interrupted
     * E1 frame and is restored like the deploy recovery path. */
    for (uint32_t off = 0; off < size; off += FX_BLOCK) {
        uint32_t n = blen(size, off);
        bool dirty = memcmp(base + off, candidate + off, n) != 0;
        if (!dirty && memcmp(scratch + off, base + off, n)) {
            r->outcome = FX_RECOVER_REFUSED;
            e = FX_ERR_VERIFY;
            goto out;
        }
    }
    bool run;
    if ((e = fx_running(s, &run)))
        goto out;
    if (is_base || is_cand) {
        const uint8_t *kept = is_cand ? candidate : base;
        if (!run) { /* (e) */
            if ((e = fx_set_running(s, true)))
                goto out;
            if (layout_16k && (e = fx_qualify_full_region(s)))
                goto out;
            if ((e = fx_image(s, scratch, read_progress, (void *)hooks)))
                goto out;
            if (memcmp(scratch, kept, size)) {
                e = FX_ERR_VERIFY;
                goto out;
            }
        }
        if (layout_16k) { /* (c) */
            e = fx_validate_program_checksum(s->header, scratch, size);
            if (e == FX_ERR_PROGRAM_SUM && is_cand)
                goto restore; /* candidate with a bad CPU sum -> restore base */
            if (e == FX_ERR_PROGRAM_SUM) {
                r->outcome = FX_RECOVER_REFUSED;
                goto out;
            }
            if (e)
                goto out;
        }
        r->outcome = is_cand ? FX_RECOVER_CANDIDATE_KEPT : FX_RECOVER_BASE_KEPT;
        r->candidate_installed = is_cand;
        e = FX_OK;
        goto out;
    }
restore:
    /* (f) mixed image: restore base exactly like the deploy recovery path */
    if ((e = stop_verified(s)))
        goto out;
    uint32_t nd = 0;
    for (uint32_t off = 0; off < size; off += FX_BLOCK)
        nd += memcmp(scratch + off, base + off, blen(size, off)) != 0;
    /* write every block that differs from base in the PLC image read above */
    for (uint32_t off = 0, done = 0; off < size; off += FX_BLOCK) {
        uint32_t n = blen(size, off);
        if (memcmp(scratch + off, base + off, n) == 0)
            continue;
        if ((e = fx_write_block(s, off, base + off)))
            goto out;
        progress(hooks, FX_PHASE_RECOVERY, ++done, nd);
    }
    if ((e = fx_image(s, scratch, read_progress, (void *)hooks)))
        goto out;
    if (memcmp(scratch, base, size)) {
        e = FX_ERR_VERIFY;
        goto out;
    }
    if ((e = fx_set_running(s, true)))
        goto out;
    if (layout_16k) {
        if ((e = fx_qualify_full_region(s)))
            goto out;
        if ((e = fx_validate_program_checksum(s->header, scratch, size)))
            goto out;
    }
    r->outcome = FX_RECOVER_BASE_RESTORED;
    e = FX_OK;
out:
    r->error = e;
    if (e && r->outcome != FX_RECOVER_REFUSED)
        r->outcome = FX_RECOVER_FAILED;
    r->final_mode = final_mode(s);
    return e;
}
