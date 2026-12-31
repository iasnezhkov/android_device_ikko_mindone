/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MINDONE_MIC_DSP_FRAME_SIZE 480U

enum mindone_mic_dsp_mode {
    MINDONE_MIC_DSP_RAW = 0,
    MINDONE_MIC_DSP_UNPROCESSED = 1,
    MINDONE_MIC_DSP_LINEAR = 2,
    MINDONE_MIC_DSP_VOICE = 3,
    MINDONE_MIC_DSP_CAMCORDER = 4,
};

enum mindone_mic_dsp_override {
    MINDONE_MIC_DSP_OVERRIDE_AUTO = 0,
    MINDONE_MIC_DSP_OVERRIDE_LINEAR = 1,
    MINDONE_MIC_DSP_OVERRIDE_RAW = 2,
};

struct mindone_mic_dsp;

struct mindone_mic_dsp *mindone_mic_dsp_create(unsigned int client_channels, uint32_t sample_rate);
void mindone_mic_dsp_destroy(struct mindone_mic_dsp *dsp);
void mindone_mic_dsp_reset(struct mindone_mic_dsp *dsp);
void mindone_mic_dsp_configure(struct mindone_mic_dsp *dsp,
                               enum mindone_mic_dsp_mode mode,
                               bool back_mic);

void mindone_mic_dsp_process(struct mindone_mic_dsp *dsp,
                             const int16_t *hw_stereo_in,
                             int16_t *client_out,
                             size_t frames);

void mindone_mic_dsp_process_s32(struct mindone_mic_dsp *dsp,
                                 const int32_t *hw_stereo_in,
                                 int16_t *client_out,
                                 size_t frames);

enum mindone_mic_dsp_mode mindone_mic_dsp_select_mode(int audio_source,
                                                      bool is_fast,
                                                      enum mindone_mic_dsp_override override_mode);

enum mindone_mic_dsp_override mindone_mic_dsp_read_override_prop(void);

float mindone_mic_dsp_last_vad(const struct mindone_mic_dsp *dsp);
float mindone_mic_dsp_last_gain(const struct mindone_mic_dsp *dsp);

#ifdef __cplusplus
}
#endif
