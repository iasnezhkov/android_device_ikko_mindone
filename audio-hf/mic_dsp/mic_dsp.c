/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mic_dsp.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef __ANDROID__
#include <cutils/properties.h>
#endif

#include "rnnoise/rnnoise.h"

#define MIC_DSP_PI 3.14159265358979323846
#define MIC_DSP_MAX_CH 2U
#define MIC_DSP_RAW_GAIN_Q8 3072
#define MIC_DSP_UNPROCESSED_GAIN 6.0f
#define MIC_DSP_LINEAR_GAIN 9.0f
#define MIC_DSP_RNN_PREGAIN 4.0f
#define MIC_DSP_PRE_LIM_KNEE 0.85f
#define MIC_DSP_PRE_LIM_CEILING 0.98f
#define MIC_DSP_LIM_KNEE 0.78f
#define MIC_DSP_LIM_CEILING 0.89125094f
#define MIC_DSP_VOICE_WET 0.92f
#define MIC_DSP_CAMCORDER_WET 0.22f
#define MIC_DSP_VOICE_TARGET_RMS 0.158f
#define MIC_DSP_CAM_TARGET_RMS 0.126f
#define MIC_DSP_VOICE_POST_MIN 0.50f
#define MIC_DSP_VOICE_POST_NOM 3.00f
#define MIC_DSP_VOICE_POST_MAX 5.00f
#define MIC_DSP_CAM_POST_MIN 0.63f
#define MIC_DSP_CAM_POST_NOM 2.50f
#define MIC_DSP_CAM_POST_MAX 4.00f

#define MIC_SRC_DEFAULT 0
#define MIC_SRC_MIC 1
#define MIC_SRC_CAMCORDER 5
#define MIC_SRC_VOICE_RECOGNITION 6
#define MIC_SRC_VOICE_COMMUNICATION 7
#define MIC_SRC_UNPROCESSED 9

struct biquad_section {
    double b0;
    double b1;
    double b2;
    double a1;
    double a2;
    double z1;
    double z2;
};

struct mindone_mic_dsp {
    unsigned int client_channels;
    uint32_t sample_rate;
    enum mindone_mic_dsp_mode mode;
    bool back_mic;

    struct biquad_section hpf[MIC_DSP_MAX_CH];
    struct biquad_section lpf[MIC_DSP_MAX_CH];
    struct biquad_section demud[MIC_DSP_MAX_CH];
    struct biquad_section presence[MIC_DSP_MAX_CH];
    struct biquad_section r_shelf;

    DenoiseState *rnn[MIC_DSP_MAX_CH];

    float ring_in[MIC_DSP_MAX_CH][MINDONE_MIC_DSP_FRAME_SIZE];
    float ring_out[MIC_DSP_MAX_CH][MINDONE_MIC_DSP_FRAME_SIZE];
    size_t ring_in_fill;
    size_t ring_out_pos;
    size_t ring_out_avail;

    float vad_smooth;
    float floor_gain;
    float agc_post;
    float last_vad;
    float last_applied_gain;
    float last_applied_pres_mix;
};

static void biquad_reset(struct biquad_section *bq)
{
    bq->z1 = 0.0;
    bq->z2 = 0.0;
}

static void biquad_set_identity(struct biquad_section *bq)
{
    bq->b0 = 1.0;
    bq->b1 = 0.0;
    bq->b2 = 0.0;
    bq->a1 = 0.0;
    bq->a2 = 0.0;
    biquad_reset(bq);
}

static void biquad_set_hpf(struct biquad_section *bq, double fs, double fc, double q)
{
    if (fs <= 0.0 || fc <= 0.0 || fc >= 0.49 * fs || q <= 0.0) {
        biquad_set_identity(bq);
        return;
    }
    const double w0 = 2.0 * MIC_DSP_PI * fc / fs;
    const double c = cos(w0);
    const double s = sin(w0);
    const double alpha = s / (2.0 * q);
    const double a0 = 1.0 + alpha;
    bq->b0 = ((1.0 + c) * 0.5) / a0;
    bq->b1 = -(1.0 + c) / a0;
    bq->b2 = ((1.0 + c) * 0.5) / a0;
    bq->a1 = (-2.0 * c) / a0;
    bq->a2 = (1.0 - alpha) / a0;
    biquad_reset(bq);
}

static void biquad_set_lpf(struct biquad_section *bq, double fs, double fc, double q)
{
    if (fs <= 0.0 || fc <= 0.0 || fc >= 0.49 * fs || q <= 0.0) {
        biquad_set_identity(bq);
        return;
    }
    const double w0 = 2.0 * MIC_DSP_PI * fc / fs;
    const double c = cos(w0);
    const double s = sin(w0);
    const double alpha = s / (2.0 * q);
    const double a0 = 1.0 + alpha;
    bq->b0 = ((1.0 - c) * 0.5) / a0;
    bq->b1 = (1.0 - c) / a0;
    bq->b2 = ((1.0 - c) * 0.5) / a0;
    bq->a1 = (-2.0 * c) / a0;
    bq->a2 = (1.0 - alpha) / a0;
    biquad_reset(bq);
}

static void biquad_set_peaking(struct biquad_section *bq, double fs, double fc, double q,
                               double gain_db)
{
    if (fs <= 0.0 || fc <= 0.0 || fc >= 0.49 * fs || q <= 0.0) {
        biquad_set_identity(bq);
        return;
    }
    const double a_amp = pow(10.0, gain_db / 40.0);
    const double w0 = 2.0 * MIC_DSP_PI * fc / fs;
    const double c = cos(w0);
    const double s = sin(w0);
    const double alpha = s / (2.0 * q);
    const double a0 = 1.0 + alpha / a_amp;
    bq->b0 = (1.0 + alpha * a_amp) / a0;
    bq->b1 = (-2.0 * c) / a0;
    bq->b2 = (1.0 - alpha * a_amp) / a0;
    bq->a1 = (-2.0 * c) / a0;
    bq->a2 = (1.0 - alpha / a_amp) / a0;
    biquad_reset(bq);
}

static void biquad_set_highshelf(struct biquad_section *bq, double fs, double fc, double gain_db)
{
    if (fs <= 0.0 || fc <= 0.0 || fc >= 0.49 * fs) {
        biquad_set_identity(bq);
        return;
    }
    const double a_amp = pow(10.0, gain_db / 40.0);
    const double w0 = 2.0 * MIC_DSP_PI * fc / fs;
    const double c = cos(w0);
    const double s = sin(w0);
    const double alpha = s * 0.5 * sqrt(2.0);
    const double two_sqrt_a_alpha = 2.0 * sqrt(a_amp) * alpha;
    const double a0 = (a_amp + 1.0) - (a_amp - 1.0) * c + two_sqrt_a_alpha;
    bq->b0 = (a_amp * ((a_amp + 1.0) + (a_amp - 1.0) * c + two_sqrt_a_alpha)) / a0;
    bq->b1 = (-2.0 * a_amp * ((a_amp - 1.0) + (a_amp + 1.0) * c)) / a0;
    bq->b2 = (a_amp * ((a_amp + 1.0) + (a_amp - 1.0) * c - two_sqrt_a_alpha)) / a0;
    bq->a1 = (2.0 * ((a_amp - 1.0) - (a_amp + 1.0) * c)) / a0;
    bq->a2 = ((a_amp + 1.0) - (a_amp - 1.0) * c - two_sqrt_a_alpha) / a0;
    biquad_reset(bq);
}

static inline float biquad_step(struct biquad_section *bq, float x_in)
{
    const double x = (double)x_in;
    const double y = bq->b0 * x + bq->z1;
    bq->z1 = bq->b1 * x - bq->a1 * y + bq->z2;
    bq->z2 = bq->b2 * x - bq->a2 * y;
    return (float)y;
}

static inline float soft_limit(float x, float knee, float ceiling)
{
    const float ax = fabsf(x);
    if (ax <= knee)
        return x;
    const float range = ceiling - knee;
    const float excess = (ax - knee) / range;
    const float limited = knee + range * tanhf(excess);
    return x < 0.0f ? -limited : limited;
}

static inline int16_t float_to_s16(float x)
{
    if (!isfinite(x))
        return 0;
    float scaled = x * 32767.0f;
    if (scaled > 32767.0f)
        scaled = 32767.0f;
    else if (scaled < -32768.0f)
        scaled = -32768.0f;
    return (int16_t)lrintf(scaled);
}

static void mic_dsp_update_filters(struct mindone_mic_dsp *dsp)
{
    const double fs = dsp->sample_rate > 0 ? (double)dsp->sample_rate : 48000.0;
    const double q_bw = 0.7071067811865476;
    const double hpf_hz = (dsp->mode == MINDONE_MIC_DSP_CAMCORDER) ? 70.0 : 90.0;
    const double demud_db = (dsp->mode == MINDONE_MIC_DSP_CAMCORDER) ? -2.0 : -2.5;
    const double pres_db = (dsp->mode == MINDONE_MIC_DSP_LINEAR) ? 2.5 : 3.5;

    for (unsigned int c = 0; c < MIC_DSP_MAX_CH; c++) {
        biquad_set_hpf(&dsp->hpf[c], fs, hpf_hz, q_bw);
        biquad_set_lpf(&dsp->lpf[c], fs, 15500.0, q_bw);
        biquad_set_peaking(&dsp->demud[c], fs, 350.0, 0.9, demud_db);
        biquad_set_peaking(&dsp->presence[c], fs, 3200.0, 0.8, pres_db);
    }
    biquad_set_highshelf(&dsp->r_shelf, fs, 4000.0, 3.0);
}

struct mindone_mic_dsp *mindone_mic_dsp_create(unsigned int client_channels, uint32_t sample_rate)
{
    struct mindone_mic_dsp *dsp = (struct mindone_mic_dsp *)calloc(1, sizeof(*dsp));
    if (!dsp)
        return NULL;

    dsp->client_channels = (client_channels == 2U) ? 2U : 1U;
    dsp->sample_rate = sample_rate ? sample_rate : 48000U;
    dsp->mode = MINDONE_MIC_DSP_VOICE;
    dsp->back_mic = false;

    for (unsigned int c = 0; c < dsp->client_channels; c++) {
        dsp->rnn[c] = rnnoise_create(NULL);
        if (!dsp->rnn[c]) {
            mindone_mic_dsp_destroy(dsp);
            return NULL;
        }
    }

    mic_dsp_update_filters(dsp);
    mindone_mic_dsp_reset(dsp);
    return dsp;
}

void mindone_mic_dsp_destroy(struct mindone_mic_dsp *dsp)
{
    if (!dsp)
        return;
    for (unsigned int c = 0; c < MIC_DSP_MAX_CH; c++) {
        if (dsp->rnn[c]) {
            rnnoise_destroy(dsp->rnn[c]);
            dsp->rnn[c] = NULL;
        }
    }
    free(dsp);
}

void mindone_mic_dsp_reset(struct mindone_mic_dsp *dsp)
{
    if (!dsp)
        return;
    for (unsigned int c = 0; c < MIC_DSP_MAX_CH; c++) {
        biquad_reset(&dsp->hpf[c]);
        biquad_reset(&dsp->lpf[c]);
        biquad_reset(&dsp->demud[c]);
        biquad_reset(&dsp->presence[c]);
        if (dsp->rnn[c] && rnnoise_init(dsp->rnn[c], NULL) != 0) {
            rnnoise_destroy(dsp->rnn[c]);
            dsp->rnn[c] = NULL;
        }
    }
    biquad_reset(&dsp->r_shelf);
    memset(dsp->ring_in, 0, sizeof(dsp->ring_in));
    memset(dsp->ring_out, 0, sizeof(dsp->ring_out));
    dsp->ring_in_fill = 0U;
    dsp->ring_out_pos = 0U;
    dsp->ring_out_avail = MINDONE_MIC_DSP_FRAME_SIZE;
    dsp->vad_smooth = 0.0f;
    dsp->floor_gain = 1.0f;
    dsp->last_vad = 0.0f;
    dsp->agc_post = (dsp->mode == MINDONE_MIC_DSP_CAMCORDER) ? MIC_DSP_CAM_POST_NOM
                                                             : MIC_DSP_VOICE_POST_NOM;
    dsp->last_applied_gain = dsp->agc_post * dsp->floor_gain;
    dsp->last_applied_pres_mix = 0.0f;
}

void mindone_mic_dsp_configure(struct mindone_mic_dsp *dsp,
                               enum mindone_mic_dsp_mode mode,
                               bool back_mic)
{
    if (!dsp)
        return;
    const bool mode_changed = (dsp->mode != mode) || (dsp->back_mic != back_mic);
    dsp->mode = mode;
    dsp->back_mic = back_mic;
    if (mode_changed) {
        mic_dsp_update_filters(dsp);
        mindone_mic_dsp_reset(dsp);
    }
}

static void process_neural_block(struct mindone_mic_dsp *dsp,
                                 const float in_blk[MIC_DSP_MAX_CH][MINDONE_MIC_DSP_FRAME_SIZE],
                                 float out_blk[MIC_DSP_MAX_CH][MINDONE_MIC_DSP_FRAME_SIZE])
{
    const unsigned int ch = dsp->client_channels;
    const bool is_cam = (dsp->mode == MINDONE_MIC_DSP_CAMCORDER);
    const float wet = is_cam ? MIC_DSP_CAMCORDER_WET : MIC_DSP_VOICE_WET;

    bool identical_lr = true;
    for (size_t i = 0; i < MINDONE_MIC_DSP_FRAME_SIZE; i++) {
        if (in_blk[0][i] != in_blk[1][i]) {
            identical_lr = false;
            break;
        }
    }

    float rnn_in[MIC_DSP_MAX_CH][MINDONE_MIC_DSP_FRAME_SIZE];
    float rnn_out[MINDONE_MIC_DSP_FRAME_SIZE];
    float max_vad = 0.0f;
    float max_rms = 0.0f;

    for (unsigned int c = 0; c < MIC_DSP_MAX_CH; c++) {
        if (ch == 1U && dsp->back_mic && c == 0U)
            continue;
        for (size_t i = 0; i < MINDONE_MIC_DSP_FRAME_SIZE; i++) {
            float x = in_blk[c][i];
            x = biquad_step(&dsp->hpf[c], x);
            x = biquad_step(&dsp->lpf[c], x);
            x = biquad_step(&dsp->demud[c], x);
            const float pre = soft_limit(x * MIC_DSP_RNN_PREGAIN,
                                         MIC_DSP_PRE_LIM_KNEE,
                                         MIC_DSP_PRE_LIM_CEILING);
            rnn_in[c][i] = pre * 32768.0f;
        }
    }

    for (unsigned int c = 0; c < ch; c++) {
        const float *prim = (ch == 1U && dsp->back_mic) ? rnn_in[1] : rnn_in[c];
        const float *ref = NULL;
        int spatial_mode = RNNOISE_SPATIAL_OFF;

        if (!dsp->back_mic) {
            if (ch == 1U) {
                ref = rnn_in[1];
                if (!identical_lr)
                    spatial_mode = is_cam ? RNNOISE_SPATIAL_WIND : RNNOISE_SPATIAL_FULL;
            } else {
                ref = rnn_in[1U - c];
                if (!identical_lr)
                    spatial_mode = RNNOISE_SPATIAL_WIND;
            }
        }

        float vad = 0.0f;
        if (dsp->rnn[c]) {
            vad = rnnoise_process_frame_dual(dsp->rnn[c], rnn_out, prim, ref, spatial_mode, wet);
            if (!isfinite(vad))
                vad = 0.0f;
            if (vad < 0.0f)
                vad = 0.0f;
            else if (vad > 1.0f)
                vad = 1.0f;
        } else {
            memcpy(rnn_out, prim, sizeof(rnn_out));
            vad = 1.0f;
        }
        if (vad > max_vad)
            max_vad = vad;

        double sum_sq = 0.0;
        for (size_t i = 0; i < MINDONE_MIC_DSP_FRAME_SIZE; i++) {
            const float y = rnn_out[i] * (1.0f / 32768.0f);
            out_blk[c][i] = y;
            sum_sq += (double)y * (double)y;
        }
        const float rms = (float)sqrt(sum_sq / (double)MINDONE_MIC_DSP_FRAME_SIZE);
        if (rms > max_rms)
            max_rms = rms;
    }

    dsp->last_vad = max_vad;
    const float vad_alpha = (max_vad > dsp->vad_smooth) ? 0.35f : 0.08f;
    dsp->vad_smooth += (max_vad - dsp->vad_smooth) * vad_alpha;

    float target_floor = 1.0f;
    if (!is_cam) {
        if (dsp->vad_smooth <= 0.12f)
            target_floor = 0.316f;
        else if (dsp->vad_smooth < 0.35f)
            target_floor = 0.316f + (1.0f - 0.316f) * ((dsp->vad_smooth - 0.12f) / 0.23f);
    }
    const float floor_alpha = (target_floor > dsp->floor_gain) ? 0.45f : 0.08f;
    dsp->floor_gain += (target_floor - dsp->floor_gain) * floor_alpha;

    const float target_rms = is_cam ? MIC_DSP_CAM_TARGET_RMS : MIC_DSP_VOICE_TARGET_RMS;
    const float post_min = is_cam ? MIC_DSP_CAM_POST_MIN : MIC_DSP_VOICE_POST_MIN;
    const float post_nom = is_cam ? MIC_DSP_CAM_POST_NOM : MIC_DSP_VOICE_POST_NOM;
    const float post_max = is_cam ? MIC_DSP_CAM_POST_MAX : MIC_DSP_VOICE_POST_MAX;

    if (max_rms > 1e-4f) {
        float desired = target_rms / max_rms;
        if (desired < post_min)
            desired = post_min;
        else if (desired > post_max)
            desired = post_max;

        if (desired < dsp->agc_post) {
            const float atk = is_cam ? 0.14f : 0.25f;
            dsp->agc_post += (desired - dsp->agc_post) * atk;
        } else if (dsp->vad_smooth > 0.45f &&
                   (max_rms > 0.008f || dsp->agc_post < post_nom)) {
            const float rel = is_cam ? 0.025f : 0.05f;
            dsp->agc_post += (desired - dsp->agc_post) * rel;
        }
    }

    if (dsp->agc_post < post_min)
        dsp->agc_post = post_min;
    else if (dsp->agc_post > post_max)
        dsp->agc_post = post_max;

    const float pres_mix = is_cam ? 0.0f : (0.20f + 0.80f * dsp->vad_smooth);
    const float gain = dsp->agc_post * dsp->floor_gain;
    const float g0 = dsp->last_applied_gain;
    const float pm0 = dsp->last_applied_pres_mix;

    for (unsigned int c = 0; c < ch; c++) {
        for (size_t i = 0; i < MINDONE_MIC_DSP_FRAME_SIZE; i++) {
            const float t = (float)(i + 1U) / (float)MINDONE_MIC_DSP_FRAME_SIZE;
            const float g = g0 + (gain - g0) * t;
            const float pm = pm0 + (pres_mix - pm0) * t;
            float y = out_blk[c][i];
            if (!is_cam) {
                const float boosted = biquad_step(&dsp->presence[c], y);
                y = y + (boosted - y) * pm;
            } else if (ch == 2U && c == 1U) {
                y = biquad_step(&dsp->r_shelf, y);
            }
            out_blk[c][i] = soft_limit(y * g, MIC_DSP_LIM_KNEE, MIC_DSP_LIM_CEILING);
        }
    }
    dsp->last_applied_gain = gain;
    dsp->last_applied_pres_mix = pres_mix;
}

static inline void extract_hw_pair_s16(const int16_t *hw_stereo_in, size_t idx,
                                       float out_lr[MIC_DSP_MAX_CH])
{
    out_lr[0] = (float)hw_stereo_in[idx * 2U] * (1.0f / 32768.0f);
    out_lr[1] = (float)hw_stereo_in[idx * 2U + 1U] * (1.0f / 32768.0f);
}

static inline void extract_hw_pair_s32(const int32_t *hw_stereo_in, size_t idx,
                                       float out_lr[MIC_DSP_MAX_CH])
{
    out_lr[0] = (float)hw_stereo_in[idx * 2U] * (1.0f / 2147483648.0f);
    out_lr[1] = (float)hw_stereo_in[idx * 2U + 1U] * (1.0f / 2147483648.0f);
}

static inline void select_client_sample(const float hw_lr[MIC_DSP_MAX_CH],
                                        unsigned int client_ch,
                                        bool back_mic,
                                        float out_ch[MIC_DSP_MAX_CH])
{
    if (client_ch == 2U) {
        out_ch[0] = hw_lr[0];
        out_ch[1] = hw_lr[1];
    } else {
        out_ch[0] = back_mic ? hw_lr[1] : hw_lr[0];
    }
}

static void process_float_frames(struct mindone_mic_dsp *dsp,
                                 const int16_t *in_s16,
                                 const int32_t *in_s32,
                                 int16_t *client_out,
                                 size_t frames)
{
    const unsigned int ch = dsp->client_channels;

    if (dsp->mode == MINDONE_MIC_DSP_RAW) {
        if (in_s32) {
            if (ch == 2U) {
                for (size_t i = 0; i < frames * 2U; i++) {
                    const int64_t scaled = (int64_t)in_s32[i] * MIC_DSP_RAW_GAIN_Q8;
                    int64_t v = (scaled >= 0 ? (scaled + (1LL << 23)) : (scaled - (1LL << 23))) /
                                (1LL << 24);
                    if (v > 32767)
                        v = 32767;
                    else if (v < -32768)
                        v = -32768;
                    client_out[i] = (int16_t)v;
                }
            } else {
                for (size_t i = 0; i < frames; i++) {
                    const int64_t avg = ((int64_t)in_s32[i * 2U] + (int64_t)in_s32[i * 2U + 1U]) / 2;
                    const int64_t scaled = avg * MIC_DSP_RAW_GAIN_Q8;
                    int64_t v = (scaled >= 0 ? (scaled + (1LL << 23)) : (scaled - (1LL << 23))) /
                                (1LL << 24);
                    if (v > 32767)
                        v = 32767;
                    else if (v < -32768)
                        v = -32768;
                    client_out[i] = (int16_t)v;
                }
            }
            return;
        }
        if (ch == 2U) {
            for (size_t i = 0; i < frames * 2U; i++) {
                int32_t v = ((int32_t)in_s16[i] * MIC_DSP_RAW_GAIN_Q8) >> 8;
                if (v > 32767)
                    v = 32767;
                else if (v < -32768)
                    v = -32768;
                client_out[i] = (int16_t)v;
            }
        } else {
            for (size_t i = 0; i < frames; i++) {
                const int32_t l = in_s16[i * 2U];
                const int32_t r = in_s16[i * 2U + 1U];
                int32_t v = (((l + r) / 2) * MIC_DSP_RAW_GAIN_Q8) >> 8;
                if (v > 32767)
                    v = 32767;
                else if (v < -32768)
                    v = -32768;
                client_out[i] = (int16_t)v;
            }
        }
        return;
    }

    if (dsp->mode == MINDONE_MIC_DSP_UNPROCESSED) {
        for (size_t i = 0; i < frames; i++) {
            float lr[MIC_DSP_MAX_CH];
            float s[MIC_DSP_MAX_CH];
            if (in_s32)
                extract_hw_pair_s32(in_s32, i, lr);
            else
                extract_hw_pair_s16(in_s16, i, lr);
            select_client_sample(lr, ch, dsp->back_mic, s);
            for (unsigned int c = 0; c < ch; c++)
                client_out[i * ch + c] = float_to_s16(s[c] * MIC_DSP_UNPROCESSED_GAIN);
        }
        return;
    }

    if (dsp->mode == MINDONE_MIC_DSP_LINEAR) {
        for (size_t i = 0; i < frames; i++) {
            float lr[MIC_DSP_MAX_CH];
            float s[MIC_DSP_MAX_CH];
            if (in_s32)
                extract_hw_pair_s32(in_s32, i, lr);
            else
                extract_hw_pair_s16(in_s16, i, lr);
            select_client_sample(lr, ch, dsp->back_mic, s);
            for (unsigned int c = 0; c < ch; c++) {
                float y = biquad_step(&dsp->hpf[c], s[c]);
                y = biquad_step(&dsp->lpf[c], y);
                y = biquad_step(&dsp->demud[c], y);
                y = biquad_step(&dsp->presence[c], y);
                if (ch == 2U && c == 1U)
                    y = biquad_step(&dsp->r_shelf, y);
                client_out[i * ch + c] = float_to_s16(soft_limit(y * MIC_DSP_LINEAR_GAIN,
                                                                 MIC_DSP_LIM_KNEE,
                                                                 MIC_DSP_LIM_CEILING));
            }
        }
        return;
    }

    size_t done = 0U;
    while (done < frames) {
        size_t step = MINDONE_MIC_DSP_FRAME_SIZE - dsp->ring_in_fill;
        if (step > dsp->ring_out_avail)
            step = dsp->ring_out_avail;
        if (step > frames - done)
            step = frames - done;
        const size_t in_pos = dsp->ring_in_fill;
        const size_t out_pos = dsp->ring_out_pos;
        for (size_t i = 0U; i < step; i++) {
            float lr[MIC_DSP_MAX_CH];
            if (in_s32)
                extract_hw_pair_s32(in_s32, done + i, lr);
            else
                extract_hw_pair_s16(in_s16, done + i, lr);
            dsp->ring_in[0][in_pos + i] = lr[0];
            dsp->ring_in[1][in_pos + i] = lr[1];
            for (unsigned int c = 0U; c < ch; c++)
                client_out[(done + i) * ch + c] = float_to_s16(dsp->ring_out[c][out_pos + i]);
        }
        dsp->ring_in_fill += step;
        dsp->ring_out_pos += step;
        dsp->ring_out_avail -= step;
        done += step;
        if (dsp->ring_in_fill == MINDONE_MIC_DSP_FRAME_SIZE) {
            process_neural_block(dsp, dsp->ring_in, dsp->ring_out);
            dsp->ring_in_fill = 0U;
            dsp->ring_out_pos = 0U;
            dsp->ring_out_avail = MINDONE_MIC_DSP_FRAME_SIZE;
        }
    }
}

void mindone_mic_dsp_process(struct mindone_mic_dsp *dsp,
                             const int16_t *hw_stereo_in,
                             int16_t *client_out,
                             size_t frames)
{
    if (!dsp || !hw_stereo_in || !client_out || frames == 0U)
        return;
    process_float_frames(dsp, hw_stereo_in, NULL, client_out, frames);
}

void mindone_mic_dsp_process_s32(struct mindone_mic_dsp *dsp,
                                 const int32_t *hw_stereo_in,
                                 int16_t *client_out,
                                 size_t frames)
{
    if (!dsp || !hw_stereo_in || !client_out || frames == 0U)
        return;
    process_float_frames(dsp, NULL, hw_stereo_in, client_out, frames);
}

enum mindone_mic_dsp_mode mindone_mic_dsp_select_mode(int audio_source,
                                                      bool is_fast,
                                                      enum mindone_mic_dsp_override override_mode)
{
    if (override_mode == MINDONE_MIC_DSP_OVERRIDE_RAW)
        return MINDONE_MIC_DSP_RAW;
    if (audio_source == MIC_SRC_UNPROCESSED)
        return MINDONE_MIC_DSP_UNPROCESSED;
    if (override_mode == MINDONE_MIC_DSP_OVERRIDE_LINEAR)
        return MINDONE_MIC_DSP_LINEAR;
    if (is_fast || audio_source == MIC_SRC_VOICE_COMMUNICATION)
        return MINDONE_MIC_DSP_LINEAR;
    if (audio_source == MIC_SRC_CAMCORDER)
        return MINDONE_MIC_DSP_CAMCORDER;
    if (audio_source == MIC_SRC_DEFAULT || audio_source == MIC_SRC_MIC ||
        audio_source == MIC_SRC_VOICE_RECOGNITION) {
        return MINDONE_MIC_DSP_VOICE;
    }
    return MINDONE_MIC_DSP_LINEAR;
}

enum mindone_mic_dsp_override mindone_mic_dsp_read_override_prop(void)
{
#ifdef __ANDROID__
    char val[PROPERTY_VALUE_MAX] = {0};
    if (property_get("vendor.audio.mindone.mic_dsp", val, "on") > 0) {
        if (strcmp(val, "raw") == 0)
            return MINDONE_MIC_DSP_OVERRIDE_RAW;
        if (strcmp(val, "linear") == 0)
            return MINDONE_MIC_DSP_OVERRIDE_LINEAR;
    }
#endif
    return MINDONE_MIC_DSP_OVERRIDE_AUTO;
}

float mindone_mic_dsp_last_vad(const struct mindone_mic_dsp *dsp)
{
    return dsp ? dsp->last_vad : 0.0f;
}

float mindone_mic_dsp_last_gain(const struct mindone_mic_dsp *dsp)
{
    if (!dsp)
        return 1.0f;
    if (dsp->mode == MINDONE_MIC_DSP_RAW)
        return (float)MIC_DSP_RAW_GAIN_Q8 / 256.0f;
    if (dsp->mode == MINDONE_MIC_DSP_UNPROCESSED)
        return MIC_DSP_UNPROCESSED_GAIN;
    if (dsp->mode == MINDONE_MIC_DSP_LINEAR)
        return MIC_DSP_LINEAR_GAIN;
    return MIC_DSP_RNN_PREGAIN * dsp->agc_post;
}
