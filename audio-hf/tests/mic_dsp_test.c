/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef __APPLE__
#include <malloc/malloc.h>
#endif

#include "mic_dsp.h"

#define TEST_PI 3.14159265358979323846
#define TEST_SR 48000U
#define TEST_VOICE_RNN_PREGAIN 4.0
#define TEST_AGC_LEGACY_RELEASE_RMS_GATE 0.008
#define TEST_VOICE_POST_NOM 3.00
#define TEST_VOICE_POST_MAX 5.00
#define TEST_CAM_POST_NOM 2.50
#define TEST_CAM_POST_MAX 4.00
#define TEST_AGC_POST_NOM_OVERSHOOT 0.15

static double rms_dbfs_mono(const int16_t *buf, size_t start, size_t count)
{
    double sum = 0.0;
    for (size_t i = start; i < start + count; i++) {
        double v = (double)buf[i] / 32768.0;
        sum += v * v;
    }
    double rms = sqrt(sum / (double)count);
    if (rms < 1e-12)
        rms = 1e-12;
    return 20.0 * log10(rms);
}

static void test_mode_selection(void)
{
    assert(mindone_mic_dsp_select_mode(9, false, MINDONE_MIC_DSP_OVERRIDE_AUTO) ==
           MINDONE_MIC_DSP_UNPROCESSED);
    assert(mindone_mic_dsp_select_mode(7, false, MINDONE_MIC_DSP_OVERRIDE_AUTO) ==
           MINDONE_MIC_DSP_LINEAR);
    assert(mindone_mic_dsp_select_mode(1, true, MINDONE_MIC_DSP_OVERRIDE_AUTO) ==
           MINDONE_MIC_DSP_LINEAR);
    assert(mindone_mic_dsp_select_mode(5, false, MINDONE_MIC_DSP_OVERRIDE_AUTO) ==
           MINDONE_MIC_DSP_CAMCORDER);
    assert(mindone_mic_dsp_select_mode(1, false, MINDONE_MIC_DSP_OVERRIDE_AUTO) ==
           MINDONE_MIC_DSP_VOICE);
    assert(mindone_mic_dsp_select_mode(0, false, MINDONE_MIC_DSP_OVERRIDE_LINEAR) ==
           MINDONE_MIC_DSP_LINEAR);
    assert(mindone_mic_dsp_select_mode(1, false, MINDONE_MIC_DSP_OVERRIDE_RAW) ==
           MINDONE_MIC_DSP_RAW);
    assert(mindone_mic_dsp_select_mode(10, false, MINDONE_MIC_DSP_OVERRIDE_AUTO) ==
           MINDONE_MIC_DSP_LINEAR);
    assert(mindone_mic_dsp_select_mode(1999, false, MINDONE_MIC_DSP_OVERRIDE_AUTO) ==
           MINDONE_MIC_DSP_LINEAR);
}

static void test_reset_zero_leak(void)
{
    struct mindone_mic_dsp *dsp = mindone_mic_dsp_create(2, TEST_SR);
    assert(dsp != NULL);
    mindone_mic_dsp_reset(dsp);
#ifdef __APPLE__
    struct mstats before = mstats();
#endif
    for (int i = 0; i < 500; i++)
        mindone_mic_dsp_reset(dsp);
#ifdef __APPLE__
    struct mstats after = mstats();
    assert(after.bytes_used == before.bytes_used);
    assert(after.chunks_used == before.chunks_used);
#endif
    mindone_mic_dsp_destroy(dsp);
}

static void test_comb_filter_and_rumble_and_ultrasonic(void)
{
    const size_t total = TEST_SR / 2;
    int16_t *hw = (int16_t *)calloc(total * 2, sizeof(int16_t));
    int16_t *out_raw = (int16_t *)calloc(total, sizeof(int16_t));
    int16_t *out_lin = (int16_t *)calloc(total, sizeof(int16_t));
    assert(hw && out_raw && out_lin);

    for (size_t i = 0; i < total; i++) {
        double s = 1200.0 * sin(2.0 * TEST_PI * 2500.0 * (double)i / (double)TEST_SR);
        hw[i * 2 + 0] = (int16_t)lrint(s);
        hw[i * 2 + 1] = (int16_t)lrint(-s);
    }

    struct mindone_mic_dsp *dsp = mindone_mic_dsp_create(1, TEST_SR);
    assert(dsp != NULL);
    mindone_mic_dsp_configure(dsp, MINDONE_MIC_DSP_RAW, false);
    mindone_mic_dsp_process(dsp, hw, out_raw, total);

    mindone_mic_dsp_configure(dsp, MINDONE_MIC_DSP_LINEAR, false);
    mindone_mic_dsp_process(dsp, hw, out_lin, total);

    double raw_db = rms_dbfs_mono(out_raw, 4800, total - 4800);
    double lin_db = rms_dbfs_mono(out_lin, 4800, total - 4800);
    assert(raw_db < -80.0);
    assert(lin_db > -20.0);

    for (size_t i = 0; i < total; i++) {
        double s = 2000.0 * sin(2.0 * TEST_PI * 40.0 * (double)i / (double)TEST_SR);
        hw[i * 2 + 0] = (int16_t)lrint(s);
        hw[i * 2 + 1] = (int16_t)lrint(s);
    }
    mindone_mic_dsp_configure(dsp, MINDONE_MIC_DSP_UNPROCESSED, false);
    mindone_mic_dsp_process(dsp, hw, out_raw, total);
    mindone_mic_dsp_configure(dsp, MINDONE_MIC_DSP_LINEAR, false);
    mindone_mic_dsp_process(dsp, hw, out_lin, total);
    double unp_40 = rms_dbfs_mono(out_raw, 9600, total - 9600);
    double lin_40 = rms_dbfs_mono(out_lin, 9600, total - 9600);
    assert(unp_40 - lin_40 > 10.0);

    for (size_t i = 0; i < total; i++) {
        double s = 2000.0 * sin(2.0 * TEST_PI * 20000.0 * (double)i / (double)TEST_SR);
        hw[i * 2 + 0] = (int16_t)lrint(s);
        hw[i * 2 + 1] = (int16_t)lrint(s);
    }
    mindone_mic_dsp_configure(dsp, MINDONE_MIC_DSP_UNPROCESSED, false);
    mindone_mic_dsp_process(dsp, hw, out_raw, total);
    mindone_mic_dsp_configure(dsp, MINDONE_MIC_DSP_LINEAR, false);
    mindone_mic_dsp_process(dsp, hw, out_lin, total);
    double unp_20k = rms_dbfs_mono(out_raw, 9600, total - 9600);
    double lin_20k = rms_dbfs_mono(out_lin, 9600, total - 9600);
    assert(unp_20k - lin_20k > 10.0);

    mindone_mic_dsp_destroy(dsp);
    free(hw);
    free(out_raw);
    free(out_lin);
}

static void test_soft_limiter_zero_hard_clip_and_vad_agc(void)
{
    const size_t total = TEST_SR;
    int16_t *hw = (int16_t *)calloc(total * 2, sizeof(int16_t));
    int16_t *out = (int16_t *)calloc(total, sizeof(int16_t));
    assert(hw && out);

    for (size_t i = 0; i < total; i++) {
        double s = 16000.0 * sin(2.0 * TEST_PI * 1000.0 * (double)i / (double)TEST_SR);
        hw[i * 2 + 0] = (int16_t)lrint(s);
        hw[i * 2 + 1] = (int16_t)lrint(s);
    }

    struct mindone_mic_dsp *dsp = mindone_mic_dsp_create(1, TEST_SR);
    assert(dsp != NULL);
    mindone_mic_dsp_configure(dsp, MINDONE_MIC_DSP_VOICE, false);
    for (size_t off = 0; off < total; off += 960)
        mindone_mic_dsp_process(dsp, hw + off * 2, out + off, 960);

    int max_abs = 0;
    for (size_t i = 0; i < total; i++) {
        int a = abs((int)out[i]);
        if (a > max_abs)
            max_abs = a;
    }
    assert(max_abs > 20000 && max_abs < 31000);

    uint32_t rng = 0x12345678U;
    for (size_t i = 0; i < total; i++) {
        rng = rng * 1664525U + 1013904223U;
        int16_t n = (int16_t)(((int32_t)(rng >> 16) - 32768) / 256);
        hw[i * 2 + 0] = n;
        hw[i * 2 + 1] = n;
    }
    mindone_mic_dsp_reset(dsp);
    float gain_start = mindone_mic_dsp_last_gain(dsp);
    for (size_t off = 0; off < total; off += 960)
        mindone_mic_dsp_process(dsp, hw + off * 2, out + off, 960);
    float gain_end = mindone_mic_dsp_last_gain(dsp);
    assert(gain_end <= gain_start + 0.05f);

    double noise_in_db = rms_dbfs_mono(hw, 4800, 9600);
    double noise_out_db = rms_dbfs_mono(out, 24000, 9600);
    double noise_path_gain_db = 20.0 * log10((double)gain_end);
    printf("NOISE TEST: in=%.2f dBFS, out=%.2f dBFS, path_gain=%.2f dB, vad=%.3f, gain_start=%.2f, gain_end=%.2f\n",
           noise_in_db, noise_out_db, noise_path_gain_db, mindone_mic_dsp_last_vad(dsp),
           gain_start, gain_end);
    assert(noise_out_db - noise_path_gain_db < noise_in_db - 4.0);

    mindone_mic_dsp_destroy(dsp);
    free(hw);
    free(out);
}

static void test_stereo_camcorder_and_odd_frame_sizes(void)
{
    const size_t total = 2400;
    int16_t *hw = (int16_t *)calloc(total * 2, sizeof(int16_t));
    int16_t *out = (int16_t *)calloc(total * 2, sizeof(int16_t));
    assert(hw && out);

    for (size_t i = 0; i < total; i++) {
        double sl = 1500.0 * sin(2.0 * TEST_PI * 1000.0 * (double)i / (double)TEST_SR);
        double sr = 1500.0 * sin(2.0 * TEST_PI * 3000.0 * (double)i / (double)TEST_SR);
        hw[i * 2 + 0] = (int16_t)lrint(sl);
        hw[i * 2 + 1] = (int16_t)lrint(sr);
    }

    struct mindone_mic_dsp *dsp = mindone_mic_dsp_create(2, TEST_SR);
    assert(dsp != NULL);
    mindone_mic_dsp_configure(dsp, MINDONE_MIC_DSP_CAMCORDER, false);
    const size_t chunks[] = {137, 240, 503, 960, 560};
    size_t off = 0;
    for (size_t k = 0; k < sizeof(chunks) / sizeof(chunks[0]); k++) {
        mindone_mic_dsp_process(dsp, hw + off * 2, out + off * 2, chunks[k]);
        off += chunks[k];
    }
    assert(off == total);

    int peak_l = 0, peak_r = 0;
    for (size_t i = 960; i < total; i++) {
        int al = abs((int)out[i * 2 + 0]);
        int ar = abs((int)out[i * 2 + 1]);
        if (al > peak_l)
            peak_l = al;
        if (ar > peak_r)
            peak_r = ar;
    }
    assert(peak_l > 2000 && peak_r > 2000);
    mindone_mic_dsp_destroy(dsp);
    free(hw);
    free(out);
}

static void benchmark_wav_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return;
    uint8_t hdr[44];
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr)) {
        fclose(f);
        return;
    }
    if (memcmp(hdr, "RIFF", 4) != 0 || memcmp(hdr + 8, "WAVE", 4) != 0) {
        fclose(f);
        return;
    }
    fseek(f, 0, SEEK_END);
    long fsz = ftell(f);
    if (fsz <= 44) {
        fclose(f);
        return;
    }
    size_t data_bytes = (size_t)(fsz - 44);
    size_t frames = data_bytes / 4U;
    frames = (frames / 960U) * 960U;
    if (frames < 9600U) {
        fclose(f);
        return;
    }
    fseek(f, 44, SEEK_SET);
    int16_t *hw = (int16_t *)malloc(frames * 2U * sizeof(int16_t));
    int16_t *out_raw = (int16_t *)malloc(frames * sizeof(int16_t));
    int16_t *out_lin = (int16_t *)malloc(frames * sizeof(int16_t));
    int16_t *out_voice = (int16_t *)malloc(frames * sizeof(int16_t));
    assert(hw && out_raw && out_lin && out_voice);
    assert(fread(hw, 4U, frames, f) == frames);
    fclose(f);

    struct mindone_mic_dsp *dsp = mindone_mic_dsp_create(1, TEST_SR);
    assert(dsp != NULL);

    mindone_mic_dsp_configure(dsp, MINDONE_MIC_DSP_RAW, false);
    for (size_t off = 0; off < frames; off += 960U)
        mindone_mic_dsp_process(dsp, hw + off * 2U, out_raw + off, 960U);

    mindone_mic_dsp_configure(dsp, MINDONE_MIC_DSP_LINEAR, false);
    for (size_t off = 0; off < frames; off += 960U)
        mindone_mic_dsp_process(dsp, hw + off * 2U, out_lin + off, 960U);

    mindone_mic_dsp_configure(dsp, MINDONE_MIC_DSP_VOICE, false);
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (size_t off = 0; off < frames; off += 960U)
        mindone_mic_dsp_process(dsp, hw + off * 2U, out_voice + off, 960U);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double elapsed_ms = ((double)(t1.tv_sec - t0.tv_sec) * 1000.0) +
                        ((double)(t1.tv_nsec - t0.tv_nsec) / 1e6);
    double ms_per_10ms = elapsed_ms / ((double)frames / 480.0);

    size_t skip = 4800U;
    double db_raw = rms_dbfs_mono(out_raw, skip, frames - skip);
    double db_lin = rms_dbfs_mono(out_lin, skip, frames - skip);
    double db_voice = rms_dbfs_mono(out_voice, skip, frames - skip);
    size_t raw_clips = 0, voice_clips = 0;
    for (size_t i = skip; i < frames; i++) {
        if (out_raw[i] >= 32766 || out_raw[i] <= -32767)
            raw_clips++;
        if (out_voice[i] >= 32766 || out_voice[i] <= -32767)
            voice_clips++;
    }
    assert(voice_clips == 0U);
    printf("WAV %s (%zu frames): raw=%.2f dBFS (clips=%zu) | linear=%.2f dBFS | voice_rnnoise=%.2f dBFS (clips=%zu, %.3f ms/10ms)\n",
           path, frames, db_raw, raw_clips, db_lin, db_voice, voice_clips, ms_per_10ms);

    mindone_mic_dsp_destroy(dsp);
    free(hw);
    free(out_raw);
    free(out_lin);
    free(out_voice);
}

static double rms_dbfs_strided(const int16_t *buf, size_t start, size_t count,
                               size_t stride, size_t ch)
{
    double sum = 0.0;
    for (size_t i = start; i < start + count; i++) {
        double v = (double)buf[i * stride + ch] / 32768.0;
        sum += v * v;
    }
    double rms = sqrt(sum / (double)count);
    if (rms < 1e-12)
        rms = 1e-12;
    return 20.0 * log10(rms);
}

static void fill_uncorrelated_wind(int16_t *hw, size_t total, float scale, uint32_t seed)
{
    uint32_t rng = seed;
    float lp1 = 0.0f, lp2 = 0.0f, lp3 = 0.0f, lp4 = 0.0f;
    double sum_l = 0.0;
    float *wl = (float *)calloc(total, sizeof(float));
    float *wr = (float *)calloc(total, sizeof(float));
    assert(wl && wr);
    for (size_t i = 0; i < total; i++) {
        rng = rng * 1664525U + 1013904223U;
        float w1 = ((float)(int32_t)(rng >> 16) / 32768.0f) - 1.0f;
        rng = rng * 1664525U + 1013904223U;
        float w2 = ((float)(int32_t)(rng >> 16) / 32768.0f) - 1.0f;
        float env = 0.6f + 0.4f * sinf((float)(2.0 * TEST_PI * 1.7 * (double)i / (double)TEST_SR));
        lp1 = 0.96f * lp1 + 0.04f * w1;
        lp2 = 0.96f * lp2 + 0.04f * lp1;
        lp3 = 0.96f * lp3 + 0.04f * w2;
        lp4 = 0.96f * lp4 + 0.04f * lp3;
        wl[i] = lp2 * env;
        wr[i] = lp4 * env * 0.6f;
        sum_l += (double)wl[i] * (double)wl[i];
    }
    float norm = scale / sqrtf((float)(sum_l / (double)total));
    for (size_t i = 0; i < total; i++) {
        double sl = (double)wl[i] * norm * 32768.0;
        double sr = (double)wr[i] * norm * 32768.0;
        if (sl > 32767.0)
            sl = 32767.0;
        else if (sl < -32768.0)
            sl = -32768.0;
        if (sr > 32767.0)
            sr = 32767.0;
        else if (sr < -32768.0)
            sr = -32768.0;
        hw[i * 2 + 0] = (int16_t)lrint(sl);
        hw[i * 2 + 1] = (int16_t)lrint(sr);
    }
    free(wl);
    free(wr);
}

static void test_camcorder_music_and_wind(void)
{
    const size_t total = 3U * TEST_SR;
    int16_t *hw = (int16_t *)calloc(total * 2U, sizeof(int16_t));
    int16_t *out_cam = (int16_t *)calloc(total * 2U, sizeof(int16_t));
    int16_t *out_unp = (int16_t *)calloc(total * 2U, sizeof(int16_t));
    assert(hw && out_cam && out_unp);

    const double freqs[5] = {220.0, 330.0, 440.0, 554.37, 659.25};
    for (size_t i = 0; i < total; i++) {
        double sl = 0.0;
        double sr = 0.0;
        for (size_t f = 0; f < 5; f++) {
            double t0 = (double)i / (double)TEST_SR;
            double t1 = (i >= 4U ? (double)(i - 4U) : 0.0) / (double)TEST_SR;
            sl += 0.2 * sin(2.0 * TEST_PI * freqs[f] * t0);
            sr += 0.2 * sin(2.0 * TEST_PI * freqs[f] * t1);
        }
        hw[i * 2 + 0] = (int16_t)lrint(sl * 450.0);
        hw[i * 2 + 1] = (int16_t)lrint(sr * 450.0);
    }

    struct mindone_mic_dsp *dcam = mindone_mic_dsp_create(2, TEST_SR);
    struct mindone_mic_dsp *dunp = mindone_mic_dsp_create(2, TEST_SR);
    assert(dcam && dunp);
    mindone_mic_dsp_configure(dcam, MINDONE_MIC_DSP_CAMCORDER, false);
    mindone_mic_dsp_configure(dunp, MINDONE_MIC_DSP_UNPROCESSED, false);

    for (size_t off = 0; off < total; off += 480U) {
        mindone_mic_dsp_process(dcam, hw + off * 2U, out_cam + off * 2U, 480U);
        mindone_mic_dsp_process(dunp, hw + off * 2U, out_unp + off * 2U, 480U);
    }

    double mus_cam_db = rms_dbfs_strided(out_cam, TEST_SR, TEST_SR * 2U, 2U, 0U);
    double mus_unp_db = rms_dbfs_strided(out_unp, TEST_SR, TEST_SR * 2U, 2U, 0U);
    double cam_gain_db = 20.0 * log10((double)mindone_mic_dsp_last_gain(dcam) /
                                      (double)mindone_mic_dsp_last_gain(dunp));
    double mus_loss_db = (mus_cam_db - mus_unp_db) - cam_gain_db;
    assert(mus_loss_db > -3.5);

    fill_uncorrelated_wind(hw, total, (float)pow(10.0, -32.0 / 20.0), 0x55AA1234U);
    mindone_mic_dsp_reset(dcam);
    mindone_mic_dsp_reset(dunp);
    for (size_t off = 0; off < total; off += 480U) {
        mindone_mic_dsp_process(dcam, hw + off * 2U, out_cam + off * 2U, 480U);
        mindone_mic_dsp_process(dunp, hw + off * 2U, out_unp + off * 2U, 480U);
    }
    double wind_cam_db = rms_dbfs_strided(out_cam, TEST_SR, TEST_SR * 2U, 2U, 0U);
    double wind_unp_db = rms_dbfs_strided(out_unp, TEST_SR, TEST_SR * 2U, 2U, 0U);
    double wind_gain_db = 20.0 * log10((double)mindone_mic_dsp_last_gain(dcam) /
                                      (double)mindone_mic_dsp_last_gain(dunp));
    double wind_rej_db = (wind_unp_db - wind_cam_db) + wind_gain_db;
    assert(wind_rej_db >= 7.5);

    mindone_mic_dsp_destroy(dcam);
    mindone_mic_dsp_destroy(dunp);
    free(hw);
    free(out_cam);
    free(out_unp);
}

static void test_dual_mic_spatial_and_24bit_s32(void)
{
    const size_t total = 3U * TEST_SR;
    int16_t *hw_dual = (int16_t *)calloc(total * 2U, sizeof(int16_t));
    int16_t *hw_mono = (int16_t *)calloc(total * 2U, sizeof(int16_t));
    int16_t *out_dual = (int16_t *)calloc(total, sizeof(int16_t));
    int16_t *out_mono = (int16_t *)calloc(total, sizeof(int16_t));
    int16_t *out_back = (int16_t *)calloc(total, sizeof(int16_t));
    assert(hw_dual && hw_mono && out_dual && out_mono && out_back);

    for (size_t i = 10; i < total; i++) {
        double t = (double)i / (double)TEST_SR;
        double env = 0.55 + 0.45 * sin(2.0 * TEST_PI * 3.5 * t);
        double sig = env * (0.50 * sin(2.0 * TEST_PI * 240.0 * t) +
                            0.35 * sin(2.0 * TEST_PI * 480.0 * t) +
                            0.25 * sin(2.0 * TEST_PI * 960.0 * t) +
                            0.15 * sin(2.0 * TEST_PI * 1440.0 * t));
        int16_t sl = (int16_t)lrint(sig * 700.0);
        int16_t sr = (int16_t)lrint(sig * 700.0 * 1.45);
        hw_dual[i * 2 + 0] = sl;
        hw_dual[(i - 8) * 2 + 1] = sr;
        hw_mono[i * 2 + 0] = sl;
        hw_mono[i * 2 + 1] = sl;
    }

    struct mindone_mic_dsp *dsp = mindone_mic_dsp_create(1, TEST_SR);
    assert(dsp != NULL);
    mindone_mic_dsp_configure(dsp, MINDONE_MIC_DSP_VOICE, false);
    for (size_t off = 0; off < total; off += 480U)
        mindone_mic_dsp_process(dsp, hw_dual + off * 2U, out_dual + off, 480U);

    mindone_mic_dsp_reset(dsp);
    for (size_t off = 0; off < total; off += 480U)
        mindone_mic_dsp_process(dsp, hw_mono + off * 2U, out_mono + off, 480U);

    mindone_mic_dsp_configure(dsp, MINDONE_MIC_DSP_VOICE, true);
    for (size_t off = 0; off < total; off += 480U)
        mindone_mic_dsp_process(dsp, hw_dual + off * 2U, out_back + off, 480U);

    double back_talker_dual = rms_dbfs_mono(out_dual, TEST_SR, TEST_SR * 2U);
    double back_talker_mono = rms_dbfs_mono(out_mono, TEST_SR, TEST_SR * 2U);
    double back_mic_out = rms_dbfs_mono(out_back, TEST_SR, TEST_SR * 2U);
    assert(back_talker_mono - back_talker_dual >= 10.0);
    assert(back_mic_out > back_talker_dual + 10.0);

    memset(hw_dual, 0, total * 2U * sizeof(int16_t));
    memset(hw_mono, 0, total * 2U * sizeof(int16_t));
    for (size_t i = 0; i + 2 < total; i++) {
        double t = (double)i / (double)TEST_SR;
        double env = 0.55 + 0.45 * sin(2.0 * TEST_PI * 3.2 * t);
        double sig = env * (0.50 * sin(2.0 * TEST_PI * 220.0 * t) +
                            0.35 * sin(2.0 * TEST_PI * 440.0 * t) +
                            0.25 * sin(2.0 * TEST_PI * 880.0 * t) +
                            0.15 * sin(2.0 * TEST_PI * 1320.0 * t));
        int16_t s = (int16_t)lrint(sig * 700.0);
        hw_dual[i * 2 + 0] = s;
        hw_dual[(i + 1) * 2 + 1] = s;
        hw_mono[i * 2 + 0] = s;
        hw_mono[i * 2 + 1] = s;
    }
    mindone_mic_dsp_configure(dsp, MINDONE_MIC_DSP_VOICE, false);
    for (size_t off = 0; off < total; off += 480U)
        mindone_mic_dsp_process(dsp, hw_dual + off * 2U, out_dual + off, 480U);
    mindone_mic_dsp_reset(dsp);
    for (size_t off = 0; off < total; off += 480U)
        mindone_mic_dsp_process(dsp, hw_mono + off * 2U, out_mono + off, 480U);
    double far_dual = rms_dbfs_mono(out_dual, TEST_SR, TEST_SR * 2U);
    double far_mono = rms_dbfs_mono(out_mono, TEST_SR, TEST_SR * 2U);
    assert(fabs(far_dual - far_mono) < 2.0);

    fill_uncorrelated_wind(hw_dual, total, (float)pow(10.0, -34.0 / 20.0), 0xBEEF42U);
    for (size_t i = 0; i < total; i++) {
        hw_mono[i * 2 + 0] = hw_dual[i * 2 + 0];
        hw_mono[i * 2 + 1] = hw_dual[i * 2 + 0];
    }
    mindone_mic_dsp_reset(dsp);
    for (size_t off = 0; off < total; off += 480U)
        mindone_mic_dsp_process(dsp, hw_dual + off * 2U, out_dual + off, 480U);
    mindone_mic_dsp_reset(dsp);
    for (size_t off = 0; off < total; off += 480U)
        mindone_mic_dsp_process(dsp, hw_mono + off * 2U, out_mono + off, 480U);
    double wind_dual = rms_dbfs_mono(out_dual, TEST_SR, TEST_SR * 2U);
    double wind_mono = rms_dbfs_mono(out_mono, TEST_SR, TEST_SR * 2U);
    assert(wind_mono - wind_dual >= 4.0);

    const size_t n24 = TEST_SR / 2U;
    int32_t *hw_s32 = (int32_t *)calloc(n24 * 2U, sizeof(int32_t));
    int16_t *hw_s16 = (int16_t *)calloc(n24 * 2U, sizeof(int16_t));
    int16_t *out_s32 = (int16_t *)calloc(n24, sizeof(int16_t));
    int16_t *out_s16 = (int16_t *)calloc(n24, sizeof(int16_t));
    assert(hw_s32 && hw_s16 && out_s32 && out_s16);

    const double amp_m66 = pow(10.0, -66.0 / 20.0);
    for (size_t i = 0; i < n24; i++) {
        double v = amp_m66 * sin(2.0 * TEST_PI * 1000.0 * (double)i / (double)TEST_SR);
        int32_t q24 = (int32_t)llround(v * 8388608.0) * 256;
        int16_t q16 = (int16_t)llround(v * 32768.0);
        hw_s32[i * 2 + 0] = q24;
        hw_s32[i * 2 + 1] = q24;
        hw_s16[i * 2 + 0] = q16;
        hw_s16[i * 2 + 1] = q16;
    }

    mindone_mic_dsp_configure(dsp, MINDONE_MIC_DSP_UNPROCESSED, false);
    const double unp_gain = (double)mindone_mic_dsp_last_gain(dsp);
    mindone_mic_dsp_process_s32(dsp, hw_s32, out_s32, n24);
    mindone_mic_dsp_reset(dsp);
    mindone_mic_dsp_process(dsp, hw_s16, out_s16, n24);

    double err_s32 = 0.0, err_s16 = 0.0, sig_e = 0.0;
    for (size_t i = 4800; i < n24; i++) {
        double ref = amp_m66 * unp_gain * 32767.0 *
                     sin(2.0 * TEST_PI * 1000.0 * (double)i / (double)TEST_SR);
        double d32 = (double)out_s32[i] - ref;
        double d16 = (double)out_s16[i] - ref;
        err_s32 += d32 * d32;
        err_s16 += d16 * d16;
        sig_e += ref * ref;
    }
    double snr_s32 = 10.0 * log10(sig_e / fmax(err_s32, 1e-12));
    double snr_s16 = 10.0 * log10(sig_e / fmax(err_s16, 1e-12));
    assert(snr_s32 - snr_s16 >= 10.0);

    mindone_mic_dsp_destroy(dsp);
    free(hw_dual);
    free(hw_mono);
    free(out_dual);
    free(out_mono);
    free(out_back);
    free(hw_s32);
    free(hw_s16);
    free(out_s32);
    free(out_s16);
}

static void test_gain_ramp_no_onset_click(void)
{
    const size_t total = 72000U;
    const double freqs[2] = {1000.0, 300.0};
    const size_t offsets[2] = {24012U, 24040U};
    int16_t *hw = (int16_t *)calloc(total * 2U, sizeof(int16_t));
    int16_t *out = (int16_t *)calloc(total, sizeof(int16_t));
    assert(hw && out);

    struct mindone_mic_dsp *dsp = mindone_mic_dsp_create(1, TEST_SR);
    assert(dsp != NULL);
    mindone_mic_dsp_configure(dsp, MINDONE_MIC_DSP_VOICE, false);

    for (int variant = 0; variant < 2; variant++) {
        const size_t silence_frames = offsets[variant];
        memset(hw, 0, total * 2U * sizeof(int16_t));
        memset(out, 0, total * sizeof(int16_t));
        for (size_t i = silence_frames; i < total; i++) {
            double t = (double)(i - silence_frames) / (double)TEST_SR;
            int16_t v = (int16_t)lrint(6000.0 * sin(2.0 * TEST_PI * freqs[variant] * t));
            hw[i * 2U + 0U] = v;
            hw[i * 2U + 1U] = v;
        }

        mindone_mic_dsp_reset(dsp);
        float max_vad = 0.0f;
        for (size_t off = 0U; off < total; off += 960U) {
            mindone_mic_dsp_process(dsp, hw + off * 2U, out + off, 960U);
            float vad = mindone_mic_dsp_last_vad(dsp);
            if (vad > max_vad)
                max_vad = vad;
        }

        float max_boundary_step = 0.0f;
        float max_intra_block_step = 0.0f;
        float max_boundary_d2 = 0.0f;
        float max_intra_d2 = 0.0f;
        for (size_t i = 2U; i < total; i++) {
            float step = fabsf((float)out[i] - (float)out[i - 1U]) / 32768.0f;
            float d2 = fabsf((float)out[i] - 2.0f * (float)out[i - 1U] + (float)out[i - 2U]) /
                       32768.0f;
            if ((i % MINDONE_MIC_DSP_FRAME_SIZE) == 0U) {
                if (step > max_boundary_step)
                    max_boundary_step = step;
                if (d2 > max_boundary_d2)
                    max_boundary_d2 = d2;
            } else {
                if (step > max_intra_block_step)
                    max_intra_block_step = step;
                if ((i % MINDONE_MIC_DSP_FRAME_SIZE) != 1U && d2 > max_intra_d2)
                    max_intra_d2 = d2;
            }
        }
        assert(max_vad > 0.5f);
        assert(max_intra_block_step > 0.01f);
        assert(max_boundary_step <= max_intra_block_step * 1.5f + 0.02f);
        assert(max_boundary_d2 <= max_intra_d2 * 1.5f + 0.005f);
    }

    mindone_mic_dsp_destroy(dsp);
    free(hw);
    free(out);
}

static void fill_voice_harmonics(int16_t *hw, size_t total, double amplitude, double base_hz)
{
    for (size_t i = 0; i < total; i++) {
        double t = (double)i / (double)TEST_SR;
        double env = 0.55 + 0.45 * sin(2.0 * TEST_PI * 3.5 * t);
        double sig = env * (0.50 * sin(2.0 * TEST_PI * base_hz * t) +
                            0.35 * sin(2.0 * TEST_PI * base_hz * 2.0 * t) +
                            0.25 * sin(2.0 * TEST_PI * base_hz * 4.0 * t) +
                            0.15 * sin(2.0 * TEST_PI * base_hz * 6.0 * t));
        double s = sig * amplitude;
        if (s > 32767.0)
            s = 32767.0;
        else if (s < -32768.0)
            s = -32768.0;
        hw[i * 2U + 0U] = (int16_t)lrint(s);
        hw[i * 2U + 1U] = (int16_t)lrint(s);
    }
}

static void agc_release_case(enum mindone_mic_dsp_mode mode, const char *label,
                             double post_nom, double post_max)
{
    const size_t loud_total = 12U * MINDONE_MIC_DSP_FRAME_SIZE;
    const size_t quiet_total = 400U * MINDONE_MIC_DSP_FRAME_SIZE;
    int16_t *hw_loud = (int16_t *)calloc(loud_total * 2U, sizeof(int16_t));
    int16_t *hw_quiet = (int16_t *)calloc(quiet_total * 2U, sizeof(int16_t));
    int16_t *out_loud = (int16_t *)calloc(loud_total, sizeof(int16_t));
    int16_t *out_quiet = (int16_t *)calloc(quiet_total, sizeof(int16_t));
    assert(hw_loud && hw_quiet && out_loud && out_quiet);

    fill_voice_harmonics(hw_loud, loud_total, 26000.0, 240.0);
    fill_voice_harmonics(hw_quiet, quiet_total, 26.0, 240.0);

    struct mindone_mic_dsp *dsp = mindone_mic_dsp_create(1, TEST_SR);
    assert(dsp != NULL);
    mindone_mic_dsp_configure(dsp, mode, false);

    const float gain_nominal = mindone_mic_dsp_last_gain(dsp);
    assert(fabs((double)gain_nominal - post_nom * TEST_VOICE_RNN_PREGAIN) < 1e-3);

    for (size_t off = 0U; off < loud_total; off += MINDONE_MIC_DSP_FRAME_SIZE)
        mindone_mic_dsp_process(dsp, hw_loud + off * 2U, out_loud + off,
                                MINDONE_MIC_DSP_FRAME_SIZE);
    const float gain_after_transient = mindone_mic_dsp_last_gain(dsp);
    assert(gain_after_transient < gain_nominal * 0.5f);

    float max_quiet_vad = 0.0f;
    for (size_t off = 0U; off < quiet_total; off += MINDONE_MIC_DSP_FRAME_SIZE) {
        mindone_mic_dsp_process(dsp, hw_quiet + off * 2U, out_quiet + off,
                                MINDONE_MIC_DSP_FRAME_SIZE);
        const float vad = mindone_mic_dsp_last_vad(dsp);
        if (vad > max_quiet_vad)
            max_quiet_vad = vad;
    }
    const float gain_recovered = mindone_mic_dsp_last_gain(dsp);

    const size_t tail = quiet_total / 4U;
    const double quiet_out_rms =
            pow(10.0, rms_dbfs_mono(out_quiet, quiet_total - tail, tail) / 20.0);
    const double agc_post_recovered = (double)gain_recovered / TEST_VOICE_RNN_PREGAIN;
    const double quiet_block_rms = quiet_out_rms / agc_post_recovered;

    printf("AGC RELEASE TEST [%s]: gain nominal=%.2f after_transient=%.2f recovered=%.2f | "
           "quiet vad=%.3f block_rms=%.5f (legacy gate=%.3f) | "
           "agc_post=%.3f nom=%.2f max=%.2f\n",
           label, gain_nominal, gain_after_transient, gain_recovered, max_quiet_vad,
           quiet_block_rms, TEST_AGC_LEGACY_RELEASE_RMS_GATE,
           agc_post_recovered, post_nom, post_max);

    assert(max_quiet_vad > 0.45f);
    assert(quiet_block_rms < TEST_AGC_LEGACY_RELEASE_RMS_GATE);
    assert(gain_recovered > gain_after_transient * 2.0f);
    assert(gain_recovered >= gain_nominal);
    assert(agc_post_recovered >= post_nom);
    assert(agc_post_recovered <= post_nom + TEST_AGC_POST_NOM_OVERSHOOT);
    assert(agc_post_recovered < post_max);

    mindone_mic_dsp_destroy(dsp);
    free(hw_loud);
    free(hw_quiet);
    free(out_loud);
    free(out_quiet);
}

static void agc_quiet_ambience_case(enum mindone_mic_dsp_mode mode, const char *label,
                                    double post_nom, double post_max)
{
    const size_t quiet_total = 400U * MINDONE_MIC_DSP_FRAME_SIZE;
    int16_t *hw_quiet = (int16_t *)calloc(quiet_total * 2U, sizeof(int16_t));
    int16_t *out_quiet = (int16_t *)calloc(quiet_total, sizeof(int16_t));
    assert(hw_quiet && out_quiet);

    fill_voice_harmonics(hw_quiet, quiet_total, 26.0, 240.0);

    struct mindone_mic_dsp *dsp = mindone_mic_dsp_create(1, TEST_SR);
    assert(dsp != NULL);
    mindone_mic_dsp_configure(dsp, mode, false);

    const float gain_nominal = mindone_mic_dsp_last_gain(dsp);
    float max_quiet_vad = 0.0f;
    for (size_t off = 0U; off < quiet_total; off += MINDONE_MIC_DSP_FRAME_SIZE) {
        mindone_mic_dsp_process(dsp, hw_quiet + off * 2U, out_quiet + off,
                                MINDONE_MIC_DSP_FRAME_SIZE);
        const float vad = mindone_mic_dsp_last_vad(dsp);
        if (vad > max_quiet_vad)
            max_quiet_vad = vad;
    }
    const float gain_end = mindone_mic_dsp_last_gain(dsp);

    const size_t tail = quiet_total / 4U;
    const double quiet_out_rms =
            pow(10.0, rms_dbfs_mono(out_quiet, quiet_total - tail, tail) / 20.0);
    const double agc_post_end = (double)gain_end / TEST_VOICE_RNN_PREGAIN;
    const double quiet_block_rms = quiet_out_rms / agc_post_end;

    printf("AGC AMBIENCE TEST [%s]: gain nominal=%.2f end=%.2f | quiet vad=%.3f "
           "block_rms=%.5f (gate=%.3f) | agc_post=%.3f nom=%.2f max=%.2f\n",
           label, gain_nominal, gain_end, max_quiet_vad, quiet_block_rms,
           TEST_AGC_LEGACY_RELEASE_RMS_GATE, agc_post_end, post_nom, post_max);

    assert(max_quiet_vad > 0.45f);
    assert(quiet_block_rms < TEST_AGC_LEGACY_RELEASE_RMS_GATE);
    assert(agc_post_end <= post_nom + 1e-3);
    assert(agc_post_end < post_max);

    mindone_mic_dsp_destroy(dsp);
    free(hw_quiet);
    free(out_quiet);
}

static void test_agc_release_recovers_after_loud_transient(void)
{
    agc_release_case(MINDONE_MIC_DSP_VOICE, "voice",
                     TEST_VOICE_POST_NOM, TEST_VOICE_POST_MAX);
    agc_release_case(MINDONE_MIC_DSP_CAMCORDER, "camcorder",
                     TEST_CAM_POST_NOM, TEST_CAM_POST_MAX);
    agc_quiet_ambience_case(MINDONE_MIC_DSP_CAMCORDER, "camcorder",
                            TEST_CAM_POST_NOM, TEST_CAM_POST_MAX);
    agc_quiet_ambience_case(MINDONE_MIC_DSP_VOICE, "voice",
                            TEST_VOICE_POST_NOM, TEST_VOICE_POST_MAX);
}

static void test_burst_size_change_zero_splice(void)
{
    const size_t total = 14400U;
    int16_t *hw = (int16_t *)calloc(total * 2U, sizeof(int16_t));
    int16_t *out_ref = (int16_t *)calloc(total * 2U, sizeof(int16_t));
    int16_t *out_var = (int16_t *)calloc(total * 2U, sizeof(int16_t));
    assert(hw && out_ref && out_var);

    for (size_t i = 0U; i < total; i++) {
        double t = (double)i / (double)TEST_SR;
        double sl = 1800.0 * (0.60 * sin(2.0 * TEST_PI * 300.0 * t) +
                              0.40 * sin(2.0 * TEST_PI * 1000.0 * t));
        double sr = 1800.0 * (0.50 * sin(2.0 * TEST_PI * 300.0 * t + 0.3) +
                              0.50 * sin(2.0 * TEST_PI * 1200.0 * t));
        hw[i * 2U + 0U] = (int16_t)lrint(sl);
        hw[i * 2U + 1U] = (int16_t)lrint(sr);
    }

    const size_t chunks[] = {
        960U, 960U, 512U, 960U, 240U, 137U, 503U, 960U,
        320U, 480U, 1U, 479U, 960U, 512U, 960U, 5456U
    };
    size_t sum = 0U;
    for (size_t k = 0U; k < sizeof(chunks) / sizeof(chunks[0]); k++)
        sum += chunks[k];
    assert(sum == total);

    struct mindone_mic_dsp *dsp_ref = mindone_mic_dsp_create(1, TEST_SR);
    struct mindone_mic_dsp *dsp_var = mindone_mic_dsp_create(1, TEST_SR);
    assert(dsp_ref && dsp_var);
    mindone_mic_dsp_configure(dsp_ref, MINDONE_MIC_DSP_VOICE, false);
    mindone_mic_dsp_configure(dsp_var, MINDONE_MIC_DSP_VOICE, false);

    for (size_t off = 0U; off < total; off += 960U)
        mindone_mic_dsp_process(dsp_ref, hw + off * 2U, out_ref + off, 960U);

    size_t off = 0U;
    for (size_t k = 0U; k < sizeof(chunks) / sizeof(chunks[0]); k++) {
        mindone_mic_dsp_process(dsp_var, hw + off * 2U, out_var + off, chunks[k]);
        off += chunks[k];
    }
    assert(memcmp(out_ref, out_var, total * sizeof(int16_t)) == 0);

    size_t zero_run = 0U;
    size_t max_zero_run = 0U;
    for (size_t i = 1920U; i < total; i++) {
        if (out_var[i] == 0) {
            zero_run++;
            if (zero_run > max_zero_run)
                max_zero_run = zero_run;
        } else {
            zero_run = 0U;
        }
    }
    assert(max_zero_run < 4U);
    mindone_mic_dsp_destroy(dsp_ref);
    mindone_mic_dsp_destroy(dsp_var);

    dsp_ref = mindone_mic_dsp_create(2, TEST_SR);
    dsp_var = mindone_mic_dsp_create(2, TEST_SR);
    assert(dsp_ref && dsp_var);
    mindone_mic_dsp_configure(dsp_ref, MINDONE_MIC_DSP_CAMCORDER, false);
    mindone_mic_dsp_configure(dsp_var, MINDONE_MIC_DSP_CAMCORDER, false);

    for (size_t p = 0U; p < total; p += 960U)
        mindone_mic_dsp_process(dsp_ref, hw + p * 2U, out_ref + p * 2U, 960U);

    off = 0U;
    for (size_t k = 0U; k < sizeof(chunks) / sizeof(chunks[0]); k++) {
        mindone_mic_dsp_process(dsp_var, hw + off * 2U, out_var + off * 2U, chunks[k]);
        off += chunks[k];
    }
    assert(memcmp(out_ref, out_var, total * 2U * sizeof(int16_t)) == 0);

    mindone_mic_dsp_destroy(dsp_ref);
    mindone_mic_dsp_destroy(dsp_var);
    free(hw);
    free(out_ref);
    free(out_var);
}

int main(int argc, char **argv)
{
    test_mode_selection();
    test_reset_zero_leak();
    test_comb_filter_and_rumble_and_ultrasonic();
    test_soft_limiter_zero_hard_clip_and_vad_agc();
    test_stereo_camcorder_and_odd_frame_sizes();
    test_camcorder_music_and_wind();
    test_dual_mic_spatial_and_24bit_s32();
    test_gain_ramp_no_onset_click();
    test_agc_release_recovers_after_loud_transient();
    test_burst_size_change_zero_splice();
    for (int i = 1; i < argc; i++)
        benchmark_wav_file(argv[i]);
    puts("PASS audio-hf mic_dsp_check: modes, comb-filter recovery, 40Hz/20kHz rejection, soft-limiter 0-clip, VAD-AGC no-pump, voice+camcorder AGC release after loud transient, voice+camcorder quiet-ambience no-pump above post_nom, stereo camcorder music/wind, dual-mic spatial PLD/CDR/wind/bypass, 24-bit S32_LE precision, onset gain ramp, burst-size-invariant ring, odd chunks");
    return 0;
}
