/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#ifndef VCU_OPEN_VENC_RC_H
#define VCU_OPEN_VENC_RC_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum venc_rc_mode {
    VENC_RC_MODE_VBR = 0,
    VENC_RC_MODE_CBR = 1,
    VENC_RC_MODE_CQ = 2
};

struct venc_rc_config {
    enum venc_rc_mode mode;
    uint32_t width;
    uint32_t height;
    uint32_t bitrate_bps;
    uint32_t fps;
    uint32_t gop_size;
    uint32_t min_qp;
    uint32_t max_qp;
    int32_t ip_qp_delta;
    uint32_t fixed_qp_i;
    uint32_t fixed_qp_p;
    bool is_hevc;
};

struct venc_rc_state {
    struct venc_rc_config cfg;
    double cur_qp;
    double avg_qp;
    double target_bits_per_frame;
    double buffer_capacity_bits;
    double buffer_fullness_bits;
    double complexity_ema;
    uint64_t frames_encoded;
    uint64_t total_bits;
    uint32_t frames_since_idr;
    bool force_idr_pending;
    bool frame_qp_override_pending;
    uint32_t frame_qp_override;
};

int venc_rc_init(struct venc_rc_state *rc, const struct venc_rc_config *cfg);
void venc_rc_set_bitrate(struct venc_rc_state *rc, uint32_t bitrate_bps);
void venc_rc_set_framerate(struct venc_rc_state *rc, uint32_t fps);
void venc_rc_set_gop(struct venc_rc_state *rc, uint32_t gop_size);
void venc_rc_set_qp_bounds(struct venc_rc_state *rc, uint32_t min_qp, uint32_t max_qp);
void venc_rc_set_ip_qp_delta(struct venc_rc_state *rc, int32_t delta);
void venc_rc_set_mode(struct venc_rc_state *rc, enum venc_rc_mode mode);
void venc_rc_set_frame_qp_override(struct venc_rc_state *rc, uint32_t qp);
void venc_rc_force_idr(struct venc_rc_state *rc);

bool venc_rc_is_next_idr(const struct venc_rc_state *rc);
uint32_t venc_rc_select_qp(struct venc_rc_state *rc, bool *out_is_idr);
void venc_rc_post_encode(struct venc_rc_state *rc, uint32_t encoded_bytes,
                         uint32_t used_qp, bool was_idr);

#ifdef __cplusplus
}
#endif

#endif
