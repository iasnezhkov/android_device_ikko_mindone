/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#include "venc_rc.h"

#include <errno.h>
#include <math.h>
#include <string.h>

#define RC_ABS_MIN_QP 10U
#define RC_ABS_MAX_QP 51U
#define RC_DEFAULT_MIN_QP 14U
#define RC_DEFAULT_MAX_QP 48U
#define RC_DEFAULT_IP_DELTA 2

static double rc_clamp_d(double v, double lo, double hi) {
    if (!isfinite(v)) {
        return (lo + hi) * 0.5;
    }
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

static uint32_t rc_clamp_u32(uint32_t v, uint32_t lo, uint32_t hi) {
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

static double rc_estimate_init_qp(const struct venc_rc_config *cfg) {
    double pixels = (double)cfg->width * (double)cfg->height;
    double fps = (double)(cfg->fps ? cfg->fps : 30U);
    double bpp;
    double qp;

    if (pixels < 1.0) {
        pixels = 1280.0 * 720.0;
    }
    bpp = (double)cfg->bitrate_bps / (pixels * fps);
    if (bpp < 0.001) {
        bpp = 0.001;
    }
    qp = 22.0 - 5.5 * log2(bpp / 0.12);
    if (cfg->is_hevc) {
        qp += 1.5;
    }
    return rc_clamp_d(qp, (double)cfg->min_qp, (double)cfg->max_qp);
}

static void rc_recompute_targets(struct venc_rc_state *rc) {
    uint32_t fps = rc->cfg.fps ? rc->cfg.fps : 30U;
    double bitrate = (double)(rc->cfg.bitrate_bps ? rc->cfg.bitrate_bps : 2000000U);
    double buf_sec = (rc->cfg.mode == VENC_RC_MODE_CBR) ? 1.0 : 2.0;

    rc->target_bits_per_frame = bitrate / (double)fps;
    rc->buffer_capacity_bits = bitrate * buf_sec;
    if (rc->buffer_capacity_bits < rc->target_bits_per_frame * 8.0) {
        rc->buffer_capacity_bits = rc->target_bits_per_frame * 8.0;
    }
    rc->buffer_fullness_bits = rc_clamp_d(rc->buffer_fullness_bits,
                                          0.0, rc->buffer_capacity_bits);
}

int venc_rc_init(struct venc_rc_state *rc, const struct venc_rc_config *cfg) {
    if (!rc || !cfg) {
        return -EINVAL;
    }

    memset(rc, 0, sizeof(*rc));
    rc->cfg = *cfg;

    if (rc->cfg.width < 16U) {
        rc->cfg.width = 1280U;
    }
    if (rc->cfg.height < 16U) {
        rc->cfg.height = 720U;
    }
    if (rc->cfg.fps == 0U || rc->cfg.fps > 240U) {
        rc->cfg.fps = 30U;
    }
    if (rc->cfg.bitrate_bps < 64000U) {
        rc->cfg.bitrate_bps = 2000000U;
    }
    if (rc->cfg.bitrate_bps > 200000000U) {
        rc->cfg.bitrate_bps = 200000000U;
    }
    if ((int32_t)rc->cfg.min_qp <= 0 || rc->cfg.min_qp > RC_ABS_MAX_QP) {
        rc->cfg.min_qp = RC_DEFAULT_MIN_QP;
    }
    if ((int32_t)rc->cfg.max_qp <= 0 || rc->cfg.max_qp > RC_ABS_MAX_QP) {
        rc->cfg.max_qp = RC_DEFAULT_MAX_QP;
    }
    rc->cfg.min_qp = rc_clamp_u32(rc->cfg.min_qp, RC_ABS_MIN_QP, RC_ABS_MAX_QP);
    rc->cfg.max_qp = rc_clamp_u32(rc->cfg.max_qp, rc->cfg.min_qp, RC_ABS_MAX_QP);

    if (rc->cfg.ip_qp_delta < -6 || rc->cfg.ip_qp_delta > 12) {
        rc->cfg.ip_qp_delta = RC_DEFAULT_IP_DELTA;
    }

    rc_recompute_targets(rc);
    rc->buffer_fullness_bits = rc->buffer_capacity_bits * 0.5;

    if (rc->cfg.mode == VENC_RC_MODE_CQ) {
        uint32_t q = ((int32_t)rc->cfg.fixed_qp_p > 0 && rc->cfg.fixed_qp_p <= RC_ABS_MAX_QP) ?
                     rc->cfg.fixed_qp_p :
                     (((int32_t)rc->cfg.fixed_qp_i > 0 && rc->cfg.fixed_qp_i <= RC_ABS_MAX_QP) ?
                      rc->cfg.fixed_qp_i : 28U);
        rc->cur_qp = (double)rc_clamp_u32(q, rc->cfg.min_qp, rc->cfg.max_qp);
    } else if ((int32_t)rc->cfg.fixed_qp_p > 0 &&
               rc->cfg.fixed_qp_p < RC_ABS_MAX_QP &&
               rc->cfg.fixed_qp_p >= rc->cfg.min_qp &&
               rc->cfg.fixed_qp_p <= rc->cfg.max_qp) {
        rc->cur_qp = (double)rc->cfg.fixed_qp_p;
    } else {
        rc->cur_qp = rc_estimate_init_qp(&rc->cfg);
    }

    rc->avg_qp = rc->cur_qp;
    rc->complexity_ema = rc->target_bits_per_frame * pow(2.0, (rc->cur_qp - 26.0) / 6.0);
    rc->force_idr_pending = true;
    return 0;
}

void venc_rc_set_bitrate(struct venc_rc_state *rc, uint32_t bitrate_bps) {
    double old_target;
    double ratio;

    if (!rc || bitrate_bps == 0U) {
        return;
    }
    old_target = rc->target_bits_per_frame;
    rc->cfg.bitrate_bps = rc_clamp_u32(bitrate_bps, 64000U, 200000000U);
    rc_recompute_targets(rc);
    if (old_target > 1.0 && rc->cfg.mode != VENC_RC_MODE_CQ) {
        ratio = rc->target_bits_per_frame / old_target;
        if (ratio > 0.05 && ratio < 20.0) {
            rc->cur_qp = rc_clamp_d(rc->cur_qp - 4.0 * log2(ratio),
                                    (double)rc->cfg.min_qp, (double)rc->cfg.max_qp);
        }
    }
}

void venc_rc_set_framerate(struct venc_rc_state *rc, uint32_t fps) {
    if (!rc || fps == 0U) {
        return;
    }
    rc->cfg.fps = rc_clamp_u32(fps, 1U, 240U);
    rc_recompute_targets(rc);
}

void venc_rc_set_gop(struct venc_rc_state *rc, uint32_t gop_size) {
    if (!rc) {
        return;
    }
    rc->cfg.gop_size = gop_size;
}

void venc_rc_set_qp_bounds(struct venc_rc_state *rc, uint32_t min_qp, uint32_t max_qp) {
    if (!rc) {
        return;
    }
    if ((int32_t)min_qp > 0 && min_qp <= RC_ABS_MAX_QP) {
        rc->cfg.min_qp = rc_clamp_u32(min_qp, RC_ABS_MIN_QP, RC_ABS_MAX_QP);
    }
    if ((int32_t)max_qp > 0 && max_qp <= RC_ABS_MAX_QP) {
        rc->cfg.max_qp = rc_clamp_u32(max_qp, RC_ABS_MIN_QP, RC_ABS_MAX_QP);
    }
    if (rc->cfg.max_qp < rc->cfg.min_qp) {
        rc->cfg.max_qp = rc->cfg.min_qp;
    }
    rc->cur_qp = rc_clamp_d(rc->cur_qp, (double)rc->cfg.min_qp, (double)rc->cfg.max_qp);
}

void venc_rc_set_ip_qp_delta(struct venc_rc_state *rc, int32_t delta) {
    if (!rc) {
        return;
    }
    if (delta < -6) {
        delta = -6;
    } else if (delta > 12) {
        delta = 12;
    }
    rc->cfg.ip_qp_delta = delta;
}

void venc_rc_set_mode(struct venc_rc_state *rc, enum venc_rc_mode mode) {
    if (!rc) {
        return;
    }
    rc->cfg.mode = mode;
    rc_recompute_targets(rc);
}

void venc_rc_set_frame_qp_override(struct venc_rc_state *rc, uint32_t qp) {
    if (!rc || (int32_t)qp <= 0 || qp > RC_ABS_MAX_QP) {
        return;
    }
    rc->frame_qp_override = rc_clamp_u32(qp, rc->cfg.min_qp, rc->cfg.max_qp);
    rc->frame_qp_override_pending = true;
}

void venc_rc_force_idr(struct venc_rc_state *rc) {
    if (!rc) {
        return;
    }
    rc->force_idr_pending = true;
}

bool venc_rc_is_next_idr(const struct venc_rc_state *rc) {
    if (!rc) {
        return true;
    }
    if (rc->frames_encoded == 0ULL || rc->force_idr_pending) {
        return true;
    }
    if (rc->cfg.gop_size > 0U && rc->cfg.gop_size != 0xFFFFFFFFU &&
        rc->frames_since_idr >= rc->cfg.gop_size) {
        return true;
    }
    return false;
}

uint32_t venc_rc_select_qp(struct venc_rc_state *rc, bool *out_is_idr) {
    bool is_idr;
    double selected;

    if (!rc) {
        if (out_is_idr) {
            *out_is_idr = true;
        }
        return 28U;
    }

    is_idr = venc_rc_is_next_idr(rc);
    if (out_is_idr) {
        *out_is_idr = is_idr;
    }

    if (rc->frame_qp_override_pending) {
        return rc_clamp_u32(rc->frame_qp_override, rc->cfg.min_qp, rc->cfg.max_qp);
    }

    if (rc->cfg.mode == VENC_RC_MODE_CQ) {
        if (is_idr && rc->cfg.fixed_qp_i >= rc->cfg.min_qp && rc->cfg.fixed_qp_i <= rc->cfg.max_qp) {
            return rc->cfg.fixed_qp_i;
        }
        if (!is_idr && rc->cfg.fixed_qp_p >= rc->cfg.min_qp && rc->cfg.fixed_qp_p <= rc->cfg.max_qp) {
            return rc->cfg.fixed_qp_p;
        }
        selected = is_idr ? (rc->cur_qp - (double)rc->cfg.ip_qp_delta) : rc->cur_qp;
        return (uint32_t)llround(rc_clamp_d(selected, (double)rc->cfg.min_qp, (double)rc->cfg.max_qp));
    }

    selected = rc->cur_qp;
    if (is_idr) {
        selected -= (double)rc->cfg.ip_qp_delta;
    }
    selected = rc_clamp_d(selected, (double)rc->cfg.min_qp, (double)rc->cfg.max_qp);
    return (uint32_t)llround(selected);
}

void venc_rc_post_encode(struct venc_rc_state *rc, uint32_t encoded_bytes,
                         uint32_t used_qp, bool was_idr) {
    double bits;
    double target;
    double expected_idr_mult;
    double err_ratio;
    double fullness_ratio;
    double qp_step;
    double max_step;
    double complexity;

    if (!rc) {
        return;
    }

    rc->frame_qp_override_pending = false;
    bits = (double)encoded_bytes * 8.0;
    rc->frames_encoded++;
    rc->total_bits += (uint64_t)encoded_bytes * 8ULL;

    if (was_idr) {
        rc->force_idr_pending = false;
        rc->frames_since_idr = 1U;
    } else {
        rc->frames_since_idr++;
    }

    rc->avg_qp = 0.9 * rc->avg_qp + 0.1 * (double)used_qp;

    if (rc->cfg.mode == VENC_RC_MODE_CQ) {
        return;
    }

    rc->buffer_fullness_bits += bits - rc->target_bits_per_frame;
    rc->buffer_fullness_bits = rc_clamp_d(rc->buffer_fullness_bits,
                                          0.0, rc->buffer_capacity_bits);

    expected_idr_mult = was_idr ? 3.0 : 1.0;
    target = rc->target_bits_per_frame * expected_idr_mult;
    if (target < 1024.0) {
        target = 1024.0;
    }

    if (bits > 0.0) {
        complexity = (bits / expected_idr_mult) * pow(2.0, ((double)used_qp - 26.0) / 6.0);
        if (isfinite(complexity) && complexity > 1.0) {
            rc->complexity_ema = 0.85 * rc->complexity_ema + 0.15 * complexity;
        }
    }

    err_ratio = (bits > 64.0) ? (bits / target) : 0.25;
    err_ratio = rc_clamp_d(err_ratio, 0.25, 4.0);

    fullness_ratio = (rc->buffer_fullness_bits / rc->buffer_capacity_bits) - 0.5;

    if (rc->cfg.mode == VENC_RC_MODE_CBR) {
        qp_step = 2.0 * log2(err_ratio) + 6.0 * fullness_ratio;
        max_step = was_idr ? 2.0 : 3.0;
    } else {
        qp_step = 1.2 * log2(err_ratio) + 3.0 * fullness_ratio;
        max_step = was_idr ? 1.5 : 2.0;
    }

    qp_step = rc_clamp_d(qp_step, -max_step, max_step);
    rc->cur_qp = rc_clamp_d(rc->cur_qp + qp_step,
                            (double)rc->cfg.min_qp, (double)rc->cfg.max_qp);
}
