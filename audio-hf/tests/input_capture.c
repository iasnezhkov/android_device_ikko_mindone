// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "sco_codec.h"
#include "mic_dsp/mic_dsp.h"

#define ALOGI(...) ((void)0)
#define ALOGW(...) ((void)0)
#define ALOGE(...) ((void)0)
#define ALOGD(...) ((void)0)

#define PCM_CARD 0
#define PCM_IN 1
#define PCM_MONOTONIC 0x80000000u
#define PCM_FORMAT_S16_LE 0
#define PCM_FORMAT_S32_LE 1
#define PCM_DEVICE_CAPTURE_MAIN 9
#define PCM_DEVICE_CAPTURE_VOICE 17
#define PCM_DEVICE_BTCVSD 46
#define SCO_RATE_NB 8000
#define SCO_RATE_WB 16000

#define IN_SAMPLING_RATE 48000
#define IN_PERIOD_SIZE 960
#define IN_PERIOD_COUNT 4
#define IN_FAST_PERIOD_SIZE 240
#define IN_FAST_PERIOD_COUNT 4
#define IN_CHANNEL_COUNT 2
#define IN_DIGITAL_GAIN_Q8 3072
#define IN_DMIC_MUTE_FRAMES 1920
#define IN_DMIC_RAMP_FRAMES 480
#define OUT_SAMPLING_RATE 48000
#define OUT_CHANNEL_COUNT 2

typedef uint32_t audio_devices_t;
typedef uint32_t audio_input_flags_t;
typedef uint32_t audio_output_flags_t;
typedef uint32_t audio_channel_mask_t;
typedef uint32_t audio_format_t;
typedef int32_t audio_mode_t;
typedef int32_t audio_io_handle_t;
typedef int32_t audio_patch_handle_t;

enum {
    AUDIO_FORMAT_PCM_16_BIT = 1,
    AUDIO_CHANNEL_NONE = 0,
    AUDIO_CHANNEL_IN_MONO = 0x10u,
    AUDIO_CHANNEL_IN_STEREO = 0x0cu,
    AUDIO_CHANNEL_IN_5POINT1 = 0xfcu,
    AUDIO_INPUT_FLAG_NONE = 0,
    AUDIO_INPUT_FLAG_FAST = 0x1u,
    AUDIO_INPUT_FLAG_MMAP_NOIRQ = 0x10u,
    AUDIO_DEVICE_NONE = 0,
    AUDIO_DEVICE_BIT_IN = 0x80000000u,
    AUDIO_DEVICE_IN_BUILTIN_MIC = AUDIO_DEVICE_BIT_IN | 0x4u,
    AUDIO_DEVICE_IN_BLUETOOTH_SCO_HEADSET = AUDIO_DEVICE_BIT_IN | 0x8u,
    AUDIO_DEVICE_IN_WIRED_HEADSET = AUDIO_DEVICE_BIT_IN | 0x10u,
    AUDIO_DEVICE_IN_VOICE_CALL = AUDIO_DEVICE_BIT_IN | 0x40u,
    AUDIO_DEVICE_IN_BACK_MIC = AUDIO_DEVICE_BIT_IN | 0x80u,
    AUDIO_DEVICE_OUT_EARPIECE = 0x1u,
    AUDIO_DEVICE_OUT_SPEAKER = 0x2u,
    AUDIO_DEVICE_OUT_WIRED_HEADSET = 0x4u,
    AUDIO_DEVICE_OUT_WIRED_HEADPHONE = 0x8u,
    AUDIO_DEVICE_OUT_BLUETOOTH_SCO = 0x10u,
    AUDIO_DEVICE_OUT_BLUETOOTH_SCO_HEADSET = 0x20u,
    AUDIO_DEVICE_OUT_BLUETOOTH_SCO_CARKIT = 0x40u,
    PCM_STATE_RUNNING = 3,
    SNDRV_PCM_IOCTL_PAUSE = 1,
};

struct audio_config {
    uint32_t sample_rate;
    audio_channel_mask_t channel_mask;
    audio_format_t format;
    size_t frame_count;
};

struct pcm_config {
    unsigned int channels, rate, period_size, period_count;
    int format;
    unsigned int start_threshold, stop_threshold, silence_threshold, silence_size, avail_min;
};

struct pcm {
    int alive;
    int dev_id;
    struct pcm_config config;
};

struct audio_route {
    char last_paths[16][64];
    unsigned int path_count;
    unsigned int updates;
};

struct mixer {
    int tx_mute_val;
    unsigned int tx_mute_writes;
    char band_val[8];
    unsigned int band_writes;
    int pga_val;
    unsigned int pga_writes;
};

#define PGA_VOLUME_MIN 0
#define PGA_VOLUME_MAX 4

struct mixer_ctl {
    struct mixer *mixer;
    const char *name;
};

static struct mixer g_mixer;
static struct mixer_ctl g_ctl_band = { &g_mixer, "BTCVSD Band" };
static struct mixer_ctl g_ctl_tx_mute = { &g_mixer, "BTCVSD Tx Mute Switch" };
static struct mixer_ctl g_ctl_pga = { &g_mixer, "PGA Volume" };

static struct mixer_ctl *mixer_get_ctl_by_name(struct mixer *mixer, const char *name)
{
    if (!mixer || !name)
        return NULL;
    if (strcmp(name, "BTCVSD Band") == 0)
        return &g_ctl_band;
    if (strcmp(name, "BTCVSD Tx Mute Switch") == 0)
        return &g_ctl_tx_mute;
    if (strcmp(name, "PGA Volume") == 0)
        return &g_ctl_pga;
    return NULL;
}

static int mixer_ctl_get_value(struct mixer_ctl *ctl, unsigned int id)
{
    (void)id;
    if (ctl == &g_ctl_tx_mute)
        return ctl->mixer->tx_mute_val;
    return 0;
}

static int mixer_ctl_set_value(struct mixer_ctl *ctl, unsigned int id, int value)
{
    (void)id;
    if (ctl == &g_ctl_tx_mute) {
        ctl->mixer->tx_mute_val = value;
        ctl->mixer->tx_mute_writes++;
    } else if (ctl == &g_ctl_pga) {
        ctl->mixer->pga_val = value;
        ctl->mixer->pga_writes++;
    }
    return 0;
}

static int mixer_ctl_get_range_min(struct mixer_ctl *ctl)
{
    assert(ctl == &g_ctl_pga);
    return PGA_VOLUME_MIN;
}

static int mixer_ctl_get_range_max(struct mixer_ctl *ctl)
{
    assert(ctl == &g_ctl_pga);
    return PGA_VOLUME_MAX;
}

static unsigned int mixer_ctl_get_num_values(struct mixer_ctl *ctl)
{
    assert(ctl == &g_ctl_pga);
    return 1U;
}

static int mixer_ctl_set_enum_by_string(struct mixer_ctl *ctl, const char *str)
{
    if (ctl == &g_ctl_band && str) {
        snprintf(ctl->mixer->band_val, sizeof(ctl->mixer->band_val), "%s", str);
        ctl->mixer->band_writes++;
    }
    return 0;
}

PRODUCTION_ENUMS
PRODUCTION_STRUCTS

static struct pcm g_pcm;
static int16_t g_fake_pcm_samples[8192];
static size_t g_fake_pcm_len;
static int32_t g_fake_pcm_s32[16384];
static size_t g_fake_pcm_s32_len;
static bool g_fail_s32_open;
static uint8_t g_fake_sco_rx[4096];
static size_t g_fake_sco_rx_len;
static size_t g_fake_sco_rx_pos;
static unsigned int g_pcm_opens;
static unsigned int g_pcm_closes;
static unsigned int g_pcm_prepares;
static unsigned int g_pcm_readi_calls;
static unsigned int g_pcm_writei_calls;
static unsigned int g_out_standbys;
static unsigned int g_last_open_flags;
static unsigned int g_sco_band_writes_at_open;
static int g_inject_readi_err;
static unsigned int g_inject_readi_count;
static int g_inject_writei_err;
static unsigned int g_inject_writei_count;
static uint64_t g_fake_pcm_delay_frames;
static int g_fake_pcm_delay_err;

static int in_pcm_delay_frames(struct pcm *pcm, uint64_t *queued)
{
    if (!pcm || !queued)
        return -EINVAL;
    if (g_fake_pcm_delay_err)
        return g_fake_pcm_delay_err;
    *queued = g_fake_pcm_delay_frames;
    return 0;
}

static void audio_route_apply_path(struct audio_route *route, const char *path)
{
    assert(route != NULL && path != NULL);
    if (route->path_count < 16)
        snprintf(route->last_paths[route->path_count++], 64, "%s", path);
}

static void audio_route_update_mixer(struct audio_route *route)
{
    assert(route != NULL);
    route->updates++;
}

static int speech_modem_mute(struct mindone_audio_device *adev, uint16_t msg, bool mute)
{
    (void)adev;
    (void)msg;
    (void)mute;
    return 0;
}

static int voice_route_disable(struct mindone_audio_device *adev, bool force)
{
    (void)adev;
    (void)force;
    return 0;
}

static struct pcm *pcm_open(unsigned int card, unsigned int device, unsigned int flags,
                            const struct pcm_config *config)
{
    (void)card;
    g_last_open_flags = flags;
    if (device == PCM_DEVICE_BTCVSD)
        g_sco_band_writes_at_open = g_mixer.band_writes;
    g_pcm_opens++;
    if (g_fail_s32_open && config->format == PCM_FORMAT_S32_LE)
        return NULL;
    g_pcm.alive = 1;
    g_pcm.dev_id = (int)device;
    g_pcm.config = *config;
    return &g_pcm;
}

static int pcm_is_ready(const struct pcm *pcm)
{
    return pcm && pcm->alive;
}

static __attribute__((unused)) const char *pcm_get_error(const struct pcm *pcm)
{
    (void)pcm;
    return "mock";
}

static const struct pcm_config *pcm_get_config(const struct pcm *pcm)
{
    return &pcm->config;
}

static void pcm_close(struct pcm *pcm)
{
    assert(pcm && pcm->alive);
    pcm->alive = 0;
    g_pcm_closes++;
}

static int pcm_prepare(struct pcm *pcm)
{
    assert(pcm && pcm->alive);
    g_pcm_prepares++;
    return 0;
}

static int pcm_readi(struct pcm *pcm, void *buf, unsigned int frames)
{
    assert(pcm && pcm->alive);
    g_pcm_readi_calls++;
    if (g_inject_readi_count > 0) {
        g_inject_readi_count--;
        return g_inject_readi_err;
    }
    if (pcm->dev_id != PCM_DEVICE_BTCVSD && pcm->config.format == PCM_FORMAT_S32_LE) {
        size_t samples = (size_t)frames * pcm->config.channels;
        if (g_fake_pcm_s32_len > 0) {
            assert(samples <= g_fake_pcm_s32_len);
            memcpy(buf, g_fake_pcm_s32, samples * sizeof(int32_t));
        } else {
            assert(samples <= g_fake_pcm_len);
            int32_t *dst32 = (int32_t *)buf;
            for (size_t i = 0; i < samples; i++)
                dst32[i] = (int32_t)g_fake_pcm_samples[i] * 65536;
        }
        return (int)frames;
    }
    size_t frame_bytes = (pcm->dev_id == PCM_DEVICE_BTCVSD || pcm->config.channels == 1)
                             ? sizeof(int16_t)
                             : pcm->config.channels * sizeof(int16_t);
    size_t total_bytes = (size_t)frames * frame_bytes;
    if (pcm->dev_id == PCM_DEVICE_BTCVSD) {
        assert(total_bytes == MINDONE_SCO_RX_READ_BYTES);
        if (g_fake_sco_rx_pos + total_bytes <= g_fake_sco_rx_len) {
            memcpy(buf, g_fake_sco_rx + g_fake_sco_rx_pos, total_bytes);
            g_fake_sco_rx_pos += total_bytes;
        } else {
            memset(buf, 0, total_bytes);
        }
        return (int)frames;
    }
    assert(total_bytes <= g_fake_pcm_len * sizeof(int16_t));
    memcpy(buf, g_fake_pcm_samples, total_bytes);
    return (int)frames;
}

static int pcm_writei(struct pcm *pcm, const void *buf, unsigned int frames)
{
    assert(pcm && pcm->alive);
    (void)buf;
    g_pcm_writei_calls++;
    if (g_inject_writei_count > 0) {
        g_inject_writei_count--;
        return g_inject_writei_err;
    }
    return (int)frames;
}

static int g_out_aidl_run_err;
static int g_out_aidl_run_err_count;
static int g_out_aidl_tail_err;
static int g_out_aidl_tail_err_count;
static unsigned int g_out_starts;
static struct pcm g_mock_out_pcm;

static int do_out_standby(struct mindone_stream_out *out)
{
    if (!out || out->standby)
        return 0;
    if (out->pcm) {
        pcm_close(out->pcm);
        out->pcm = NULL;
    }
    if (out->sco_tx)
        mindone_sco_tx_reset(out->sco_tx, out->hw_config.rate == SCO_RATE_WB);
    out->sco_staged = 0;
    out->routed_device = OUT_DEVICE_NONE;
    out->standby = true;
    g_out_standbys++;
    return 0;
}

static int start_output_stream(struct mindone_stream_out *out)
{
    g_out_starts++;
    g_mock_out_pcm.alive = 1;
    g_mock_out_pcm.dev_id = PCM_DEVICE_BTCVSD;
    out->pcm = &g_mock_out_pcm;
    out->standby = false;
    out->routed_device = OUT_DEVICE_BT_SCO;
    out->reopen_pending = false;
    return 0;
}

static int aidl_pcm_ioctl(struct pcm *pcm, int request, void *arg)
{
    (void)pcm;
    (void)request;
    (void)arg;
    return -ENOSYS;
}

static int aidl_pcm_state(struct pcm *pcm)
{
    return pcm && pcm->alive ? PCM_STATE_RUNNING : -ENODEV;
}

static int pcm_stop(struct pcm *pcm)
{
    return pcm && pcm->alive ? 0 : -ENODEV;
}

static int out_aidl_position(struct mindone_stream_out *out, uint64_t *frames,
                             struct timespec *timestamp)
{
    if (out->aidl_paused || out->standby) {
        if (!out->aidl_timestamp.tv_sec && !out->aidl_timestamp.tv_nsec)
            return -ENODATA;
        *frames = out->aidl_presented;
        *timestamp = out->aidl_timestamp;
        return 0;
    }
    if (clock_gettime(CLOCK_MONOTONIC, timestamp))
        return -errno;
    uint64_t submitted = out->written_frames >= out->aidl_discarded
                             ? out->written_frames - out->aidl_discarded
                             : 0;
    if (submitted > out->aidl_presented)
        out->aidl_presented = submitted;
    out->aidl_timestamp = *timestamp;
    *frames = out->aidl_presented;
    return 0;
}

static int out_aidl_run(struct mindone_stream_out *out)
{
    (void)out;
    if (g_out_aidl_run_err_count > 0) {
        g_out_aidl_run_err_count--;
        return g_out_aidl_run_err;
    }
    return 0;
}

static int out_aidl_align(struct mindone_stream_out *out)
{
    (void)out;
    return 0;
}

static int out_aidl_tail(struct mindone_stream_out *out)
{
    (void)out;
    if (g_out_aidl_tail_err_count > 0) {
        g_out_aidl_tail_err_count--;
        return g_out_aidl_tail_err;
    }
    return 0;
}

static void output_volume_process(struct mindone_stream_out *out, int16_t *data, size_t frames)
{
    (void)out;
    (void)data;
    (void)frames;
}

static void speaker_dsp_process(struct mindone_stream_out *out, int16_t *data, size_t frames)
{
    (void)out;
    (void)data;
    (void)frames;
}

PRODUCTION_FUNCTIONS

static void reset_device(struct mindone_audio_device *adev, struct audio_route *route)
{
    memset(adev, 0, sizeof(*adev));
    memset(route, 0, sizeof(*route));
    memset(&g_mixer, 0, sizeof(g_mixer));
    adev->route = route;
    adev->mixer = &g_mixer;
    pthread_mutex_init(&adev->lock, NULL);
    g_pcm_opens = 0;
    g_pcm_closes = 0;
    g_pcm_prepares = 0;
    g_pcm_readi_calls = 0;
    g_pcm_writei_calls = 0;
    g_out_standbys = 0;
    g_last_open_flags = 0;
    g_sco_band_writes_at_open = 0;
    g_inject_readi_err = 0;
    g_inject_readi_count = 0;
    g_inject_writei_err = 0;
    g_inject_writei_count = 0;
    g_out_aidl_run_err = 0;
    g_out_aidl_run_err_count = 0;
    g_out_aidl_tail_err = 0;
    g_out_aidl_tail_err_count = 0;
    g_out_starts = 0;
    g_fake_sco_rx_len = 0;
    g_fake_sco_rx_pos = 0;
    g_fake_pcm_s32_len = 0;
    g_fail_s32_open = false;
}

static void prepare_sco_rx_sine(bool wb, size_t packets_60b)
{
    struct mindone_sco_tx *tx = mindone_sco_tx_create(wb);
    assert(tx != NULL);
    g_fake_sco_rx_len = 0;
    g_fake_sco_rx_pos = 0;
    for (size_t p = 0; p < packets_60b; p++) {
        int16_t pcm[MINDONE_SCO_PACKET_CLIENT_FRAMES_48K];
        for (size_t n = 0; n < MINDONE_SCO_PACKET_CLIENT_FRAMES_48K; n++) {
            double t = (double)(p * MINDONE_SCO_PACKET_CLIENT_FRAMES_48K + n) / 48000.0;
            pcm[n] = (int16_t)lrint(12000.0 * sin(2.0 * 3.14159265358979323846 * 1000.0 * t));
        }
        uint8_t enc[MINDONE_SCO_TX_PACKET_BYTES];
        size_t out_bytes = 0;
        assert(mindone_sco_tx_push(tx, pcm, MINDONE_SCO_PACKET_CLIENT_FRAMES_48K, 1,
                                   enc, sizeof(enc), &out_bytes) == 0);
        assert(out_bytes == MINDONE_SCO_TX_PACKET_BYTES);
        for (size_t half = 0; half < 2; half++) {
            assert(g_fake_sco_rx_len + MINDONE_SCO_RX_PACKET_BYTES <= sizeof(g_fake_sco_rx));
            memcpy(g_fake_sco_rx + g_fake_sco_rx_len, enc + half * 30, 30);
            g_fake_sco_rx[g_fake_sco_rx_len + 30] = 1;
            g_fake_sco_rx[g_fake_sco_rx_len + 31] = 0;
            g_fake_sco_rx_len += MINDONE_SCO_RX_PACKET_BYTES;
        }
    }
    mindone_sco_tx_destroy(tx);
}

static float unprocessed_dsp_gain(void)
{
    struct mindone_mic_dsp *probe = mindone_mic_dsp_create(1, 48000);
    assert(probe != NULL);
    mindone_mic_dsp_configure(probe, MINDONE_MIC_DSP_UNPROCESSED, false);
    const float gain = mindone_mic_dsp_last_gain(probe);
    mindone_mic_dsp_destroy(probe);
    assert(gain >= 1.0f);
    return gain;
}

static int unprocessed_expect(int hw_sample, float gain)
{
    float scaled = (float)hw_sample * (1.0f / 32768.0f) * gain * 32767.0f;
    if (scaled > 32767.0f)
        scaled = 32767.0f;
    else if (scaled < -32768.0f)
        scaled = -32768.0f;
    return (int)lrintf(scaled);
}

static int unprocessed_ramp_expect_s32(int hw_sample, size_t step, float gain)
{
    const int64_t wide = (int64_t)hw_sample * 65536;
    const int32_t ramped = (int32_t)((wide * (int64_t)step) / (int64_t)IN_DMIC_RAMP_FRAMES);
    float scaled = (float)ramped * (1.0f / 2147483648.0f) * gain * 32767.0f;
    if (scaled > 32767.0f)
        scaled = 32767.0f;
    else if (scaled < -32768.0f)
        scaled = -32768.0f;
    return (int)lrintf(scaled);
}

int main(void)
{
    struct mindone_audio_device adev;
    struct audio_route route;
    struct mindone_stream_in *in = NULL;
    struct audio_config cfg;
    const float unp_gain = unprocessed_dsp_gain();

    reset_device(&adev, &route);
    cfg = (struct audio_config){ .sample_rate = 48000, .channel_mask = AUDIO_CHANNEL_IN_5POINT1, .format = AUDIO_FORMAT_PCM_16_BIT };
    assert(open_input_stream(&adev, 1, AUDIO_DEVICE_IN_BUILTIN_MIC, 0, &cfg, &in) == -EINVAL);
    assert(in == NULL);

    cfg = (struct audio_config){ .sample_rate = 48000, .channel_mask = AUDIO_CHANNEL_IN_MONO, .format = AUDIO_FORMAT_PCM_16_BIT };
    assert(open_input_stream(&adev, 2, AUDIO_DEVICE_IN_BACK_MIC, 0, &cfg, &in) == 0);
    assert(mindone_audio_input_set_source(in, 9) == 0);
    assert(in != NULL && in->client_channels == 1 && in->frame_size == sizeof(int16_t));
    assert(cfg.channel_mask == AUDIO_CHANNEL_IN_MONO);

    struct audio_config reported = {0};
    assert(mindone_audio_input_get_config(in, &reported) == 0);
    assert(reported.channel_mask == AUDIO_CHANNEL_IN_MONO);
    assert(reported.frame_count == IN_PERIOD_SIZE * IN_PERIOD_COUNT);

    g_fake_pcm_len = (IN_DMIC_MUTE_FRAMES + IN_DMIC_RAMP_FRAMES) * 2;
    for (size_t i = 0; i < g_fake_pcm_len; i++)
        g_fake_pcm_samples[i] = 2000;
    int16_t mono_settle[IN_DMIC_MUTE_FRAMES + IN_DMIC_RAMP_FRAMES];
    assert(in_read(in, mono_settle, sizeof(mono_settle)) == (ssize_t)sizeof(mono_settle));
    assert(in->routed_device == IN_DEVICE_BACK_MIC);
    assert(route.path_count == 1 && strcmp(route.last_paths[0], "mic-back") == 0);
    for (size_t i = 0; i < IN_DMIC_MUTE_FRAMES; i++)
        assert(mono_settle[i] == 0);
    assert(mono_settle[IN_DMIC_MUTE_FRAMES] == 0);
    assert(mono_settle[IN_DMIC_MUTE_FRAMES + IN_DMIC_RAMP_FRAMES / 2] ==
           unprocessed_ramp_expect_s32(2000, IN_DMIC_RAMP_FRAMES / 2, unp_gain));
    assert(mono_settle[IN_DMIC_MUTE_FRAMES + IN_DMIC_RAMP_FRAMES - 1] ==
           unprocessed_ramp_expect_s32(2000, IN_DMIC_RAMP_FRAMES - 1, unp_gain));

    g_fake_pcm_samples[0] = 100;
    g_fake_pcm_samples[1] = 200;
    g_fake_pcm_samples[2] = 4000;
    g_fake_pcm_samples[3] = 4000;
    g_fake_pcm_len = 4;

    int16_t mono_out[2] = {0};
    assert(in_read(in, mono_out, sizeof(mono_out)) == (ssize_t)sizeof(mono_out));
    assert(mono_out[0] == unprocessed_expect(200, unp_gain));
    assert(mono_out[1] == unprocessed_expect(4000, unp_gain));
    close_input_stream(in);
    assert(route.path_count == 2 && strcmp(route.last_paths[1], "mic-back-off") == 0);
    assert(adev.in_ep_users[IN_DEVICE_BACK_MIC] == 0);

    reset_device(&adev, &route);
    cfg = (struct audio_config){ .sample_rate = 48000, .channel_mask = AUDIO_CHANNEL_IN_STEREO, .format = AUDIO_FORMAT_PCM_16_BIT };
    assert(open_input_stream(&adev, 3, AUDIO_DEVICE_IN_BACK_MIC, 0, &cfg, &in) == 0);
    assert(mindone_audio_input_set_source(in, 9) == 0);
    assert(in != NULL && in->client_channels == 2 && in->frame_size == 2 * sizeof(int16_t));
    assert(cfg.channel_mask == AUDIO_CHANNEL_IN_STEREO);
    assert(mindone_audio_input_get_config(in, &reported) == 0);
    assert(reported.channel_mask == AUDIO_CHANNEL_IN_STEREO);
    assert(reported.frame_count == IN_PERIOD_SIZE * IN_PERIOD_COUNT);

    g_fake_pcm_len = (IN_DMIC_MUTE_FRAMES + IN_DMIC_RAMP_FRAMES) * 2;
    for (size_t i = 0; i < IN_DMIC_MUTE_FRAMES + IN_DMIC_RAMP_FRAMES; i++) {
        g_fake_pcm_samples[i * 2] = 1000;
        g_fake_pcm_samples[i * 2 + 1] = -2000;
    }
    int16_t stereo_settle[(IN_DMIC_MUTE_FRAMES + IN_DMIC_RAMP_FRAMES) * 2];
    assert(in_read(in, stereo_settle, sizeof(stereo_settle)) == (ssize_t)sizeof(stereo_settle));
    assert(in->routed_device == IN_DEVICE_MAIN_MIC);
    assert(route.path_count == 1 && strcmp(route.last_paths[0], "mic") == 0);
    for (size_t i = 0; i < IN_DMIC_MUTE_FRAMES * 2; i++)
        assert(stereo_settle[i] == 0);
    assert(stereo_settle[(IN_DMIC_MUTE_FRAMES + IN_DMIC_RAMP_FRAMES / 2) * 2] ==
           unprocessed_ramp_expect_s32(1000, IN_DMIC_RAMP_FRAMES / 2, unp_gain));
    assert(stereo_settle[(IN_DMIC_MUTE_FRAMES + IN_DMIC_RAMP_FRAMES / 2) * 2 + 1] ==
           unprocessed_ramp_expect_s32(-2000, IN_DMIC_RAMP_FRAMES / 2, unp_gain));

    g_fake_pcm_samples[0] = 100;
    g_fake_pcm_samples[1] = -250;
    g_fake_pcm_samples[2] = 9000;
    g_fake_pcm_samples[3] = -9000;
    g_fake_pcm_len = 4;

    int16_t stereo_out[4] = {0};
    assert(in_read(in, stereo_out, sizeof(stereo_out)) == (ssize_t)sizeof(stereo_out));
    assert(stereo_out[0] == unprocessed_expect(100, unp_gain));
    assert(stereo_out[1] == unprocessed_expect(-250, unp_gain));
    assert(stereo_out[2] == 32767 && unprocessed_expect(9000, unp_gain) == 32767);
    assert(stereo_out[3] == -32768 && unprocessed_expect(-9000, unp_gain) == -32768);
    assert(in->read_frames == IN_DMIC_MUTE_FRAMES + IN_DMIC_RAMP_FRAMES + 2);
    close_input_stream(in);
    assert(route.path_count == 2 && strcmp(route.last_paths[1], "mic-off") == 0);

    reset_device(&adev, &route);
    cfg = (struct audio_config){ .sample_rate = 48000, .channel_mask = AUDIO_CHANNEL_IN_MONO, .format = AUDIO_FORMAT_PCM_16_BIT };
    assert(open_input_stream(&adev, 6, AUDIO_DEVICE_IN_WIRED_HEADSET, 0, &cfg, &in) == 0);
    g_fake_pcm_samples[0] = 100;
    g_fake_pcm_samples[1] = 200;
    g_fake_pcm_len = 2;
    int16_t hs_out[1] = {0};
    assert(in_read(in, hs_out, sizeof(hs_out)) == (ssize_t)sizeof(hs_out));
    assert(in->routed_device == IN_DEVICE_HEADSET_MIC);
    assert(hs_out[0] == 150);
    close_input_stream(in);

    for (int wb = 0; wb <= 1; wb++) {
        reset_device(&adev, &route);
        adev.bt_wb = wb != 0;
        prepare_sco_rx_sine(adev.bt_wb, 8);
        cfg = (struct audio_config){ .sample_rate = 48000, .channel_mask = AUDIO_CHANNEL_IN_STEREO, .format = AUDIO_FORMAT_PCM_16_BIT };
        assert(open_input_stream(&adev, 4, AUDIO_DEVICE_IN_BLUETOOTH_SCO_HEADSET, 0, &cfg, &in) == 0);
        int16_t sco_stereo[960 * 2] = {0};
        assert(in_read(in, sco_stereo, sizeof(sco_stereo)) == (ssize_t)sizeof(sco_stereo));
        assert((g_last_open_flags & PCM_MONOTONIC) != 0);
        assert(g_sco_band_writes_at_open == 1);
        assert(strcmp(g_mixer.band_val, wb ? "WB" : "NB") == 0);
        int32_t peak = 0;
        for (size_t i = 0; i < 960; i++) {
            assert(sco_stereo[i * 2] == sco_stereo[i * 2 + 1]);
            int32_t a = abs((int)sco_stereo[i * 2]);
            if (a > peak)
                peak = a;
        }
        assert(peak > 5000);
        int16_t odd_stereo[7 * 2] = {0};
        assert(in_read(in, odd_stereo, sizeof(odd_stereo)) == (ssize_t)sizeof(odd_stereo));
        for (size_t i = 0; i < 7; i++)
            assert(odd_stereo[i * 2] == odd_stereo[i * 2 + 1]);
        assert(in->read_frames == 967);
        close_input_stream(in);
    }

    reset_device(&adev, &route);
    cfg = (struct audio_config){ .sample_rate = 48000, .channel_mask = AUDIO_CHANNEL_IN_STEREO, .format = AUDIO_FORMAT_PCM_16_BIT };
    assert(open_input_stream(&adev, 5, AUDIO_DEVICE_IN_VOICE_CALL, 0, &cfg, &in) == 0);
    g_fake_pcm_samples[0] = 777;
    g_fake_pcm_samples[1] = -888;
    g_fake_pcm_len = 2;
    int16_t voice_stereo[4] = {0};
    assert(in_read(in, voice_stereo, sizeof(voice_stereo)) == (ssize_t)sizeof(voice_stereo));
    assert(voice_stereo[0] == 777 && voice_stereo[1] == 777);
    assert(voice_stereo[2] == -888 && voice_stereo[3] == -888);
    assert(in->read_frames == 2);
    assert(set_mic_mute(&adev, true) == 0);
    assert(g_mixer.tx_mute_writes == 0 && g_mixer.tx_mute_val == 0);
    assert(in_read(in, voice_stereo, sizeof(voice_stereo)) == (ssize_t)sizeof(voice_stereo));
    assert(voice_stereo[0] == 777 && voice_stereo[2] == -888);
    close_input_stream(in);

    reset_device(&adev, &route);
    adev.bt_wb = true;
    struct pcm_config tx_cfg = {0};
    struct pcm_config rx_cfg = {0};
    sco_pcm_config(&adev, &tx_cfg, false);
    sco_pcm_config(&adev, &rx_cfg, true);
    assert(tx_cfg.period_size == 90 && tx_cfg.period_count == 6);
    assert(tx_cfg.period_size * tx_cfg.period_count * sizeof(int16_t) == 1080);
    assert(tx_cfg.start_threshold == 90 && tx_cfg.avail_min == 90);
    assert(rx_cfg.period_size == 96 && rx_cfg.period_count == 8);
    assert(rx_cfg.period_size * rx_cfg.period_count * sizeof(int16_t) <= 2048);
    assert(rx_cfg.start_threshold == 1 && rx_cfg.avail_min == 96);

    g_mixer.tx_mute_val = 1;
    assert(set_mic_mute(&adev, true) == 0);
    assert(adev.mic_mute && g_mixer.tx_mute_writes == 0);
    prepare_sco_rx_sine(true, 16);
    cfg = (struct audio_config){ .sample_rate = 48000, .channel_mask = AUDIO_CHANNEL_IN_MONO, .format = AUDIO_FORMAT_PCM_16_BIT };
    assert(open_input_stream(&adev, 7, AUDIO_DEVICE_IN_BLUETOOTH_SCO_HEADSET, 0, &cfg, &in) == 0);
    int16_t muted_sco[960];
    memset(muted_sco, 0x55, sizeof(muted_sco));
    assert(in_read(in, muted_sco, sizeof(muted_sco)) == (ssize_t)sizeof(muted_sco));
    assert(g_mixer.tx_mute_val == 0 && g_mixer.tx_mute_writes == 1);
    for (size_t i = 0; i < 960; i++)
        assert(muted_sco[i] == 0);

    assert(set_mic_mute(&adev, false) == 0);
    assert(!adev.mic_mute && g_mixer.tx_mute_writes == 1);
    int16_t unmuted_sco[960] = {0};
    assert(in_read(in, unmuted_sco, sizeof(unmuted_sco)) == (ssize_t)sizeof(unmuted_sco));
    int32_t unmuted_peak = 0;
    for (size_t i = 0; i < 960; i++) {
        int32_t a = abs((int)unmuted_sco[i]);
        if (a > unmuted_peak)
            unmuted_peak = a;
    }
    assert(unmuted_peak > 5000);

    g_inject_readi_err = -EPIPE;
    g_inject_readi_count = 1;
    unsigned int opens_before = g_pcm_opens;
    unsigned int closes_before = g_pcm_closes;
    unsigned int prepares_before = g_pcm_prepares;
    int16_t xrun_sco[360];
    memset(xrun_sco, 0x22, sizeof(xrun_sco));
    assert(in_read(in, xrun_sco, sizeof(xrun_sco)) == (ssize_t)sizeof(xrun_sco));
    assert(in->standby && g_pcm_closes == closes_before + 1 && g_pcm_prepares == prepares_before);
    for (size_t i = 240; i < 360; i++)
        assert(xrun_sco[i] == 0);
    int64_t sco_pos_frames = 0;
    int64_t sco_pos_time = 0;
    assert(in_get_capture_position(in, &sco_pos_frames, &sco_pos_time) == 0);
    assert(sco_pos_frames == (int64_t)in->read_frames && sco_pos_time > 0);

    g_inject_readi_err = -EIO;
    g_inject_readi_count = 2;
    unsigned int calls_before = g_pcm_readi_calls;
    int16_t eio_full[960];
    memset(eio_full, 0x33, sizeof(eio_full));
    assert(in_read(in, eio_full, sizeof(eio_full)) == (ssize_t)sizeof(eio_full));
    assert(in->standby && g_pcm_opens == opens_before + 1 && g_pcm_closes == closes_before + 2);
    assert(g_pcm_readi_calls == calls_before + 1 && g_pcm_prepares == prepares_before);
    for (size_t i = 0; i < 960; i++)
        assert(eio_full[i] == 0);

    int16_t eio_second[960];
    memset(eio_second, 0x44, sizeof(eio_second));
    assert(in_read(in, eio_second, sizeof(eio_second)) == (ssize_t)sizeof(eio_second));
    assert(in->standby && g_pcm_opens == opens_before + 2 && g_pcm_closes == closes_before + 3);
    assert(g_pcm_readi_calls == calls_before + 2);
    for (size_t i = 0; i < 960; i++)
        assert(eio_second[i] == 0);

    prepare_sco_rx_sine(true, 8);
    int16_t post_eio_sco[960] = {0};
    assert(in_read(in, post_eio_sco, sizeof(post_eio_sco)) == (ssize_t)sizeof(post_eio_sco));
    assert(!in->standby && g_pcm_opens == opens_before + 3);
    int32_t post_peak = 0;
    for (size_t i = 0; i < 960; i++) {
        int32_t a = abs((int)post_eio_sco[i]);
        if (a > post_peak)
            post_peak = a;
    }
    assert(post_peak > 5000);

    g_inject_readi_err = -ENODEV;
    g_inject_readi_count = 1;
    int16_t enodev_sco[360] = {0};
    assert(in_read(in, enodev_sco, sizeof(enodev_sco)) == -ENODEV);
    close_input_stream(in);

    cfg = (struct audio_config){ .sample_rate = 48000, .channel_mask = AUDIO_CHANNEL_IN_MONO, .format = AUDIO_FORMAT_PCM_16_BIT };
    assert(open_input_stream(&adev, 8, AUDIO_DEVICE_IN_BUILTIN_MIC, 0, &cfg, &in) == 0);
    int64_t pos_frames = -1;
    int64_t pos_time = -1;
    assert(in_get_capture_position(NULL, &pos_frames, &pos_time) == -EINVAL);
    assert(in_get_capture_position(in, NULL, &pos_time) == -EINVAL);
    assert(in_get_capture_position(in, &pos_frames, NULL) == -EINVAL);
    assert(in_get_capture_position(in, &pos_frames, &pos_time) == -ENODATA);
    g_fake_pcm_len = 4096;
    for (size_t i = 0; i < g_fake_pcm_len; i++)
        g_fake_pcm_samples[i] = 100;
    g_fake_pcm_delay_err = 0;
    g_fake_pcm_delay_frames = 240;
    int16_t pos_buf[960] = {0};
    assert(in_read(in, pos_buf, sizeof(pos_buf)) == (ssize_t)sizeof(pos_buf));
    assert(in_get_capture_position(in, &pos_frames, &pos_time) == 0);
    assert(pos_frames == 960 + 240 && pos_time > 0);
    g_fake_pcm_delay_err = -EIO;
    int64_t pos_frames2 = 0;
    int64_t pos_time2 = 0;
    assert(in_get_capture_position(in, &pos_frames2, &pos_time2) == 0);
    assert(pos_frames2 == pos_frames && pos_time2 >= pos_time);
    g_fake_pcm_delay_err = 0;
    g_fake_pcm_delay_frames = 120;
    assert(in_read(in, pos_buf, sizeof(pos_buf)) == (ssize_t)sizeof(pos_buf));
    assert(in_standby(in) == 0);
    int64_t pos_frames_standby = 0;
    int64_t pos_time_standby = 0;
    assert(in_get_capture_position(in, &pos_frames_standby, &pos_time_standby) == 0);
    assert(pos_frames_standby == 1920 + 120 && pos_time_standby >= pos_time2);
    close_input_stream(in);

    reset_device(&adev, &route);
    cfg = (struct audio_config){ .sample_rate = 48000, .channel_mask = AUDIO_CHANNEL_IN_MONO, .format = AUDIO_FORMAT_PCM_16_BIT };
    assert(open_input_stream(&adev, 9, AUDIO_DEVICE_IN_WIRED_HEADSET, 0, &cfg, &in) == 0);
    g_fake_pcm_len = 4096;
    for (size_t i = 0; i < g_fake_pcm_len; i++)
        g_fake_pcm_samples[i] = 1000;
    int16_t hs_mono[960] = {0};
    assert(in_read(in, hs_mono, sizeof(hs_mono)) == (ssize_t)sizeof(hs_mono));
    assert(hs_mono[0] == 1000 && hs_mono[959] == 1000);
    close_input_stream(in);

    reset_device(&adev, &route);
    cfg = (struct audio_config){ .sample_rate = 48000, .channel_mask = AUDIO_CHANNEL_IN_STEREO, .format = AUDIO_FORMAT_PCM_16_BIT };
    assert(open_input_stream(&adev, 10, AUDIO_DEVICE_IN_WIRED_HEADSET, 0, &cfg, &in) == 0);
    int16_t hs_stereo[1920] = {0};
    assert(in_read(in, hs_stereo, sizeof(hs_stereo)) == (ssize_t)sizeof(hs_stereo));
    assert(hs_stereo[0] == 1000 && hs_stereo[1919] == 1000);
    close_input_stream(in);

    reset_device(&adev, &route);
    cfg = (struct audio_config){ .sample_rate = 48000, .channel_mask = AUDIO_CHANNEL_IN_MONO, .format = AUDIO_FORMAT_PCM_16_BIT };
    assert(open_input_stream(&adev, 11, AUDIO_DEVICE_IN_BUILTIN_MIC, 0, &cfg, &in) == 0);
    int16_t dmic_mono[960] = {0};
    for (int k = 0; k < 4; k++)
        assert(in_read(in, dmic_mono, sizeof(dmic_mono)) == (ssize_t)sizeof(dmic_mono));
    assert(abs((int)dmic_mono[959]) * 15 < unprocessed_expect(1000, unp_gain));
    assert(mindone_audio_input_set_source(in, 9) == 0);
    assert(in_read(in, dmic_mono, sizeof(dmic_mono)) == (ssize_t)sizeof(dmic_mono));
    assert(dmic_mono[959] == unprocessed_expect(1000, unp_gain));
    assert(in->routed_device == IN_DEVICE_MAIN_MIC);
    g_mixer.pga_writes = 0;
    g_mixer.pga_val = -1;
    assert(mindone_audio_input_gain(in, 1.0f) == 0);
    assert(mindone_audio_input_gain(in, 0.0f) == 0);
    assert(g_mixer.pga_writes == 0 && g_mixer.pga_val == -1);
    close_input_stream(in);

    reset_device(&adev, &route);
    cfg = (struct audio_config){ .sample_rate = 48000, .channel_mask = AUDIO_CHANNEL_IN_MONO, .format = AUDIO_FORMAT_PCM_16_BIT };
    assert(open_input_stream(&adev, 20, AUDIO_DEVICE_IN_WIRED_HEADSET, 0, &cfg, &in) == 0);
    g_fake_pcm_len = 4096;
    for (size_t i = 0; i < g_fake_pcm_len; i++)
        g_fake_pcm_samples[i] = 1000;
    int16_t pga_mono[960] = {0};
    assert(in_read(in, pga_mono, sizeof(pga_mono)) == (ssize_t)sizeof(pga_mono));
    assert(in->routed_device == IN_DEVICE_HEADSET_MIC);
    g_mixer.pga_writes = 0;
    g_mixer.pga_val = -1;
    assert(mindone_audio_input_gain(in, 1.0f) == 0);
    assert(g_mixer.pga_writes == 1 && g_mixer.pga_val == PGA_VOLUME_MAX);
    assert(mindone_audio_input_gain(in, 0.0f) == 0);
    assert(g_mixer.pga_writes == 2 && g_mixer.pga_val == PGA_VOLUME_MIN);
    assert(mindone_audio_input_gain(in, 0.5f) == 0);
    assert(g_mixer.pga_writes == 3 && g_mixer.pga_val == 2);
    assert(mindone_audio_input_gain(in, -0.1f) == -EINVAL);
    assert(mindone_audio_input_gain(NULL, 0.5f) == -EINVAL);
    assert(g_mixer.pga_writes == 3);
    close_input_stream(in);

    reset_device(&adev, &route);
    cfg = (struct audio_config){ .sample_rate = 48000, .channel_mask = AUDIO_CHANNEL_IN_MONO, .format = AUDIO_FORMAT_PCM_16_BIT };
    assert(open_input_stream(&adev, 21, AUDIO_DEVICE_IN_WIRED_HEADSET, 0, &cfg, &in) == 0);
    g_fake_pcm_len = 4096;
    for (size_t i = 0; i < g_fake_pcm_len; i++)
        g_fake_pcm_samples[i] = 1000;
    g_mixer.pga_val = -1;
    assert(in->standby && in->routed_device == IN_DEVICE_NONE);
    assert(mindone_audio_input_gain(in, 0.75f) == 0);
    assert(in->has_pending_gain && in->pending_gain == 0.75f);
    assert(g_mixer.pga_writes == 0 && g_mixer.pga_val == -1);

    int16_t cached_mono[960] = {0};
    assert(in_read(in, cached_mono, sizeof(cached_mono)) == (ssize_t)sizeof(cached_mono));
    assert(in->routed_device == IN_DEVICE_HEADSET_MIC);
    assert(g_mixer.pga_writes == 1 && g_mixer.pga_val == 3);

    assert(in_read(in, cached_mono, sizeof(cached_mono)) == (ssize_t)sizeof(cached_mono));
    assert(g_mixer.pga_writes == 1 && g_mixer.pga_val == 3);

    assert(in_standby(in) == 0);
    assert(in->standby && in->routed_device == IN_DEVICE_NONE);
    assert(in->has_pending_gain && in->pending_gain == 0.75f);
    assert(mindone_audio_input_gain(in, 0.25f) == 0);
    assert(g_mixer.pga_writes == 1 && g_mixer.pga_val == 3);
    assert(in_read(in, cached_mono, sizeof(cached_mono)) == (ssize_t)sizeof(cached_mono));
    assert(in->routed_device == IN_DEVICE_HEADSET_MIC);
    assert(g_mixer.pga_writes == 2 && g_mixer.pga_val == 1);
    close_input_stream(in);

    reset_device(&adev, &route);
    cfg = (struct audio_config){ .sample_rate = 48000, .channel_mask = AUDIO_CHANNEL_IN_MONO, .format = AUDIO_FORMAT_PCM_16_BIT };
    assert(open_input_stream(&adev, 22, AUDIO_DEVICE_IN_BUILTIN_MIC, 0, &cfg, &in) == 0);
    g_fake_pcm_len = 4096;
    for (size_t i = 0; i < g_fake_pcm_len; i++)
        g_fake_pcm_samples[i] = 1000;
    g_mixer.pga_val = -1;
    assert(in->standby && in->routed_device == IN_DEVICE_NONE);
    assert(mindone_audio_input_gain(in, 0.75f) == 0);
    assert(in->has_pending_gain && g_mixer.pga_writes == 0);
    int16_t cached_dmic[960] = {0};
    assert(in_read(in, cached_dmic, sizeof(cached_dmic)) == (ssize_t)sizeof(cached_dmic));
    assert(in->routed_device == IN_DEVICE_MAIN_MIC);
    assert(g_mixer.pga_writes == 0 && g_mixer.pga_val == -1);
    close_input_stream(in);

    reset_device(&adev, &route);
    struct mindone_stream_out sco_out;
    memset(&sco_out, 0, sizeof(sco_out));
    pthread_mutex_init(&sco_out.lock, NULL);
    sco_out.dev = &adev;
    sco_out.frame_size = sizeof(int16_t) * 2;
    sco_out.device = AUDIO_DEVICE_OUT_BLUETOOTH_SCO_HEADSET;
    sco_out.standby = true;
    sco_out.config.rate = OUT_SAMPLING_RATE;
    sco_out.config.channels = 2;
    sco_out.hw_config.rate = SCO_RATE_WB;
    sco_out.volume_left = 1.0f;
    sco_out.volume_right = 1.0f;
    sco_out.vol_applied_left = 1.0f;
    sco_out.vol_applied_right = 1.0f;
    int16_t sco_tx_pcm[MINDONE_SCO_PACKET_CLIENT_FRAMES_48K * 2] = {0};
    const size_t burst_frames = MINDONE_SCO_PACKET_CLIENT_FRAMES_48K;
    const size_t burst_bytes = burst_frames * sco_out.frame_size;

    assert(mindone_audio_output_write(&sco_out, sco_tx_pcm, burst_bytes) == (ssize_t)burst_bytes);
    assert(!sco_out.standby && !sco_out.sco_transient_standby && g_pcm_writei_calls == 1 && g_pcm_prepares == 0);
    assert(sco_out.written_frames == burst_frames);

    g_inject_writei_err = -EPIPE;
    g_inject_writei_count = 1;
    assert(mindone_audio_output_write(&sco_out, sco_tx_pcm, burst_bytes) == (ssize_t)burst_bytes);
    assert(!sco_out.standby && !sco_out.sco_transient_standby && g_pcm_prepares == 1 && g_pcm_writei_calls == 3);
    assert(sco_out.written_frames == burst_frames * 2);

    g_inject_writei_err = -EIO;
    g_inject_writei_count = 1;
    unsigned int prepares_before_eio = g_pcm_prepares;
    assert(mindone_audio_output_write(&sco_out, sco_tx_pcm, burst_bytes) == (ssize_t)burst_bytes);
    assert(sco_out.standby && sco_out.sco_transient_standby && !sco_out.pcm && g_out_standbys == 1);
    assert(g_pcm_prepares == prepares_before_eio);
    assert(sco_out.written_frames == burst_frames * 3);
    assert(sco_out.aidl_presented == burst_frames * 3);
    assert(sco_out.aidl_timestamp.tv_sec > 0 || sco_out.aidl_timestamp.tv_nsec > 0);

    g_out_aidl_run_err = -EIO;
    g_out_aidl_run_err_count = 1;
    assert(mindone_audio_output_write(&sco_out, sco_tx_pcm, burst_bytes) == (ssize_t)burst_bytes);
    assert(sco_out.standby && sco_out.sco_transient_standby && !sco_out.pcm);
    assert(sco_out.written_frames == burst_frames * 4);
    assert(sco_out.aidl_presented == burst_frames * 4);

    assert(mindone_audio_output_command(&sco_out, MINDONE_AUDIO_DRAIN) == 0);
    assert(mindone_audio_output_command(&sco_out, MINDONE_AUDIO_PAUSE) == 0);
    assert(sco_out.aidl_paused && sco_out.sco_transient_standby);
    assert(mindone_audio_output_command(&sco_out, MINDONE_AUDIO_FLUSH) == 0);
    assert(!sco_out.aidl_paused && sco_out.sco_transient_standby);

    assert(mindone_audio_output_write(&sco_out, sco_tx_pcm, burst_bytes) == (ssize_t)burst_bytes);
    assert(!sco_out.standby && !sco_out.sco_transient_standby && sco_out.pcm != NULL);
    assert(sco_out.written_frames == burst_frames * 5);

    int16_t sco_tx_multi[MINDONE_SCO_PACKET_CLIENT_FRAMES_48K * 5 * 2] = {0};
    const size_t multi_frames = MINDONE_SCO_PACKET_CLIENT_FRAMES_48K * 5;
    const size_t multi_bytes = multi_frames * sco_out.frame_size;
    assert(mindone_audio_output_write(&sco_out, sco_tx_pcm, burst_bytes) == (ssize_t)burst_bytes);
    sco_out.aidl_presented = sco_out.written_frames - burst_frames;
    sco_out.aidl_discarded = burst_frames;
    g_inject_writei_err = -EIO;
    g_inject_writei_count = 1;
    assert(mindone_audio_output_write(&sco_out, sco_tx_multi, multi_bytes) == (ssize_t)multi_bytes);
    assert(sco_out.standby && sco_out.sco_transient_standby);
    assert(sco_out.aidl_presented == sco_out.written_frames - sco_out.aidl_discarded);

    assert(mindone_audio_output_write(&sco_out, sco_tx_pcm, burst_bytes) == (ssize_t)burst_bytes);
    assert(!sco_out.standby && !sco_out.sco_transient_standby);
    assert(sco_out.aidl_discarded == burst_frames);

    g_out_aidl_tail_err = -EIO;
    g_out_aidl_tail_err_count = 1;
    assert(mindone_audio_output_command(&sco_out, MINDONE_AUDIO_DRAIN) == 0);
    assert(sco_out.standby && sco_out.sco_transient_standby);

    assert(mindone_audio_output_command(&sco_out, MINDONE_AUDIO_STANDBY) == 0);
    assert(sco_out.standby && !sco_out.sco_transient_standby);
    assert(mindone_audio_output_command(&sco_out, MINDONE_AUDIO_DRAIN) == -ENODEV);

    assert(mindone_audio_output_write(&sco_out, sco_tx_pcm, burst_bytes) == (ssize_t)burst_bytes);
    g_inject_writei_err = -ENODEV;
    g_inject_writei_count = 1;
    assert(mindone_audio_output_write(&sco_out, sco_tx_pcm, burst_bytes) == -ENODEV);
    assert(!sco_out.standby);
    mindone_sco_tx_destroy(sco_out.sco_tx);

    for (int fallback = 0; fallback <= 1; fallback++) {
        reset_device(&adev, &route);
        g_fail_s32_open = (fallback != 0);
        cfg = (struct audio_config){ .sample_rate = 48000, .channel_mask = AUDIO_CHANNEL_IN_MONO, .format = AUDIO_FORMAT_PCM_16_BIT };
        assert(open_input_stream(&adev, 12 + fallback, AUDIO_DEVICE_IN_BUILTIN_MIC, 0, &cfg, &in) == 0);
        assert(mindone_audio_input_set_source(in, 1) == 0);

        g_fake_pcm_len = 1920 * 2;
        for (size_t i = 0; i < 1920; i++) {
            int16_t imp = (i < 480) ? 30442 : 0;
            g_fake_pcm_samples[i * 2] = imp;
            g_fake_pcm_samples[i * 2 + 1] = imp;
        }
        int16_t pop_out[1920] = {0};
        assert(in_read(in, pop_out, sizeof(pop_out)) == (ssize_t)sizeof(pop_out));
        assert(in->hw_config.format == (fallback ? PCM_FORMAT_S16_LE : PCM_FORMAT_S32_LE));
        assert(g_pcm_opens == (fallback ? 2U : 1U));
        for (size_t i = 0; i < 1920; i++)
            assert(pop_out[i] == 0);
        assert(mindone_mic_dsp_last_vad(in->mic_dsp) < 0.05f);
        assert(mindone_mic_dsp_last_gain(in->mic_dsp) >= 5.60f);

        memset(g_fake_pcm_samples, 0, sizeof(g_fake_pcm_samples));
        int16_t after_pop[960] = {0};
        assert(in_read(in, after_pop, sizeof(after_pop)) == (ssize_t)sizeof(after_pop));
        for (size_t i = 0; i < 960; i++)
            assert(after_pop[i] == 0);
        assert(mindone_mic_dsp_last_vad(in->mic_dsp) < 0.05f);
        assert(mindone_mic_dsp_last_gain(in->mic_dsp) >= 5.60f);
        close_input_stream(in);
    }

    {
        int16_t out_s32_sine[960] = {0};
        int16_t out_s16_sine[960] = {0};
        const double amp_m66 = pow(10.0, -66.0 / 20.0);

        reset_device(&adev, &route);
        cfg = (struct audio_config){ .sample_rate = 48000, .channel_mask = AUDIO_CHANNEL_IN_MONO, .format = AUDIO_FORMAT_PCM_16_BIT };
        assert(open_input_stream(&adev, 14, AUDIO_DEVICE_IN_BUILTIN_MIC, 0, &cfg, &in) == 0);
        assert(mindone_audio_input_set_source(in, 9) == 0);
        g_fake_pcm_s32_len = (IN_DMIC_MUTE_FRAMES + IN_DMIC_RAMP_FRAMES) * 2;
        memset(g_fake_pcm_s32, 0, g_fake_pcm_s32_len * sizeof(int32_t));
        int16_t settle_buf[IN_DMIC_MUTE_FRAMES + IN_DMIC_RAMP_FRAMES];
        assert(in_read(in, settle_buf, sizeof(settle_buf)) == (ssize_t)sizeof(settle_buf));
        assert(in->hw_config.format == PCM_FORMAT_S32_LE);
        g_fake_pcm_s32_len = 960 * 2;
        for (size_t i = 0; i < 960; i++) {
            double v = amp_m66 * sin(2.0 * 3.14159265358979323846 * 1000.0 * (double)i / 48000.0);
            int32_t q24 = (int32_t)llround(v * 8388608.0) * 256;
            g_fake_pcm_s32[i * 2] = q24;
            g_fake_pcm_s32[i * 2 + 1] = q24;
        }
        assert(in_read(in, out_s32_sine, sizeof(out_s32_sine)) == (ssize_t)sizeof(out_s32_sine));
        close_input_stream(in);

        reset_device(&adev, &route);
        g_fail_s32_open = true;
        cfg = (struct audio_config){ .sample_rate = 48000, .channel_mask = AUDIO_CHANNEL_IN_MONO, .format = AUDIO_FORMAT_PCM_16_BIT };
        assert(open_input_stream(&adev, 15, AUDIO_DEVICE_IN_BUILTIN_MIC, 0, &cfg, &in) == 0);
        assert(mindone_audio_input_set_source(in, 9) == 0);
        g_fake_pcm_len = (IN_DMIC_MUTE_FRAMES + IN_DMIC_RAMP_FRAMES) * 2;
        memset(g_fake_pcm_samples, 0, g_fake_pcm_len * sizeof(int16_t));
        assert(in_read(in, settle_buf, sizeof(settle_buf)) == (ssize_t)sizeof(settle_buf));
        assert(in->hw_config.format == PCM_FORMAT_S16_LE);
        assert(g_pcm_opens == 2U);
        g_fake_pcm_len = 960 * 2;
        for (size_t i = 0; i < 960; i++) {
            double v = amp_m66 * sin(2.0 * 3.14159265358979323846 * 1000.0 * (double)i / 48000.0);
            int16_t q16 = (int16_t)llround(v * 32768.0);
            g_fake_pcm_samples[i * 2] = q16;
            g_fake_pcm_samples[i * 2 + 1] = q16;
        }
        assert(in_read(in, out_s16_sine, sizeof(out_s16_sine)) == (ssize_t)sizeof(out_s16_sine));
        close_input_stream(in);

        double err32 = 0.0, err16 = 0.0, sig_e = 0.0;
        for (size_t i = 0; i < 960; i++) {
            double ref = amp_m66 * (double)unp_gain * 32767.0 *
                         sin(2.0 * 3.14159265358979323846 * 1000.0 * (double)i / 48000.0);
            double d32 = (double)out_s32_sine[i] - ref;
            double d16 = (double)out_s16_sine[i] - ref;
            err32 += d32 * d32;
            err16 += d16 * d16;
            sig_e += ref * ref;
        }
        double snr32 = 10.0 * log10(sig_e / fmax(err32, 1e-12));
        double snr16 = 10.0 * log10(sig_e / fmax(err16, 1e-12));
        assert(snr32 - snr16 >= 10.0);
    }

    puts("PASS audio-hf input_capture_check: mono/stereo open, mic-back DMIC2 isolation, stereo camcorder dual-DMIC, headset unity gain vs DMIC boost, anti-pop-before-DSP impulse isolation, 24-bit S32_LE capture + S16_LE fallback, route-gated analog PGA Volume writes, standby-cached input gain replayed on headset-mic routing and never on DMIC, BT SCO & voice stereo expansion, SCO config/mute/standby-reopen recovery, SCO TX AIDL multi-burst EIO + drain/pause/flush/position recovery, capture position timestamps");
    return 0;
}
