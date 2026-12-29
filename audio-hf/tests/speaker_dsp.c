// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OUT_CHANNEL_COUNT 2

struct pcm_config {
    unsigned int channels;
    unsigned int rate;
};

struct mindone_stream_out {
    struct pcm_config config;
    float hp_b0, hp_b1, hp_b2, hp_a1, hp_a2;
    uint32_t hp_rate;
    float hp_x1[OUT_CHANNEL_COUNT], hp_x2[OUT_CHANNEL_COUNT];
    float hp_y1[OUT_CHANNEL_COUNT], hp_y2[OUT_CHANNEL_COUNT];
    float lim_gain;
    float volume_left;
    float volume_right;
    float vol_applied_left;
    float vol_applied_right;
};

PRODUCTION_DSP
PRODUCTION_VOLUME

static void init_out(struct mindone_stream_out *out)
{
    memset(out, 0, sizeof(*out));
    out->config.channels = 2;
    out->config.rate = 48000;
    out->lim_gain = 1.0f;
    out->volume_left = 1.0f;
    out->volume_right = 1.0f;
    out->vol_applied_left = 1.0f;
    out->vol_applied_right = 1.0f;
}

int main(void)
{
    struct mindone_stream_out out;

    init_out(&out);
    int16_t impulse[128 * 2];
    memset(impulse, 0, sizeof(impulse));
    for (size_t i = 0; i < 64; i++) {
        impulse[i * 2] = 32700;
        impulse[i * 2 + 1] = -32700;
    }
    speaker_dsp_process(&out, impulse, 128);
    int peak_abs = 0;
    for (size_t i = 0; i < 64; i++) {
        int a = abs((int)impulse[i * 2]);
        if (a > peak_abs)
            peak_abs = a;
    }
    assert(peak_abs > (int)(SPK_LIMIT_CEILING * 32768.0f));
    assert(peak_abs < 32767);
    assert(out.lim_gain < 0.90f && out.lim_gain > 0.70f);

    init_out(&out);
    int16_t low_tone[4800 * 2];
    for (size_t i = 0; i < 4800; i++) {
        int16_t v = (int16_t)lrintf(20000.0f * sinf(2.0f * (float)M_PI * 50.0f * (float)i / 48000.0f));
        low_tone[i * 2] = v;
        low_tone[i * 2 + 1] = v;
    }
    speaker_dsp_process(&out, low_tone, 4800);
    double rms_low = 0.0;
    for (size_t i = 2400; i < 4800; i++)
        rms_low += (double)low_tone[i * 2] * (double)low_tone[i * 2];
    rms_low = sqrt(rms_low / 2400.0);
    assert(rms_low < 1500.0);

    init_out(&out);
    int16_t mid_tone[4800 * 2];
    for (size_t i = 0; i < 4800; i++) {
        int16_t v = (int16_t)lrintf(10000.0f * sinf(2.0f * (float)M_PI * 2000.0f * (float)i / 48000.0f));
        mid_tone[i * 2] = v;
        mid_tone[i * 2 + 1] = v;
    }
    speaker_dsp_process(&out, mid_tone, 4800);
    double rms_mid = 0.0;
    for (size_t i = 2400; i < 4800; i++)
        rms_mid += (double)mid_tone[i * 2] * (double)mid_tone[i * 2];
    rms_mid = sqrt(rms_mid / 2400.0);
    assert(rms_mid > 6500.0 && rms_mid < 7300.0);

    init_out(&out);
    int16_t unity[16 * 2];
    for (size_t i = 0; i < 32; i++)
        unity[i] = (int16_t)(1000 + (int)i * 7);
    int16_t unity_copy[16 * 2];
    memcpy(unity_copy, unity, sizeof(unity));
    output_volume_process(&out, unity, 16);
    assert(memcmp(unity, unity_copy, sizeof(unity)) == 0);

    out.volume_left = 0.5f;
    out.volume_right = 0.25f;
    int16_t ramp[100 * 2];
    for (size_t i = 0; i < 100; i++) {
        ramp[i * 2] = 10000;
        ramp[i * 2 + 1] = 10000;
    }
    output_volume_process(&out, ramp, 100);
    assert(ramp[0] > 9900 && ramp[0] < 10000);
    assert(ramp[198] == 5000);
    assert(ramp[199] == 2500);
    assert(out.vol_applied_left == 0.5f && out.vol_applied_right == 0.25f);

    out.volume_left = 0.0f;
    out.volume_right = 0.0f;
    out.vol_applied_left = out.volume_left;
    out.vol_applied_right = out.volume_right;
    int16_t muted[16 * 2];
    for (size_t i = 0; i < 32; i++)
        muted[i] = 20000;
    output_volume_process(&out, muted, 16);
    for (size_t i = 0; i < 32; i++)
        assert(muted[i] == 0);

    puts("PASS audio-hf speaker_dsp_check: smooth attack/release DRC, reachable tanhf ceiling, 180Hz HPF, unity bypass, smooth volume ramp");
    return 0;
}
