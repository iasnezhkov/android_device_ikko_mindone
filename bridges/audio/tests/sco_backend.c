/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "AudioBackend.h"

PRODUCTION_ENUMS

struct mindone_stream_out {
    enum output_device routed_device;
    bool reopen_pending;
    struct mindone_stream_out *next;
};

struct mindone_stream_in {
    enum input_device routed_device;
    bool reopen_pending;
};

struct mindone_audio_device {
    pthread_mutex_t lock;
    bool bt_wb;
    bool bt_nrec;
    bool in_call;
    bool speech_on;
    enum output_device voice_out_device;
    struct mindone_stream_out *outs;
    struct mindone_stream_in *ins[4];
    int n_ins;
    struct mindone_stream_in *active_in;
};

static struct mindone_audio_device g_dev;
static struct mindone_stream_out g_sco_out;
static struct mindone_stream_out g_spk_out;
static struct mindone_stream_in g_sco_in;
static struct mindone_stream_in g_sco_in_aux;
static unsigned int g_voice_changes;
static unsigned int g_nrec_mode_changes;
static int g_change_error;
static int g_nrec_error;
static unsigned int g_opens;
static unsigned int g_closes;
static unsigned int g_patch_creates;
static unsigned int g_patch_releases;
static audio_patch_handle_t g_next_patch_handle;
static audio_patch_handle_t g_last_released_handle;
static int g_patch_create_error;
static bool g_released_before_create;
static float g_voice_volume;
static unsigned int g_voice_volume_calls;
static int g_voice_volume_error;

static int voice_route_change_sco(struct mindone_audio_device *adev, enum output_device out) {
    if (!adev->in_call || out != OUT_DEVICE_BT_SCO) return -EINVAL;
    ++g_voice_changes;
    return g_change_error;
}

static int speech_ccci_set_mode(struct mindone_audio_device *adev, enum output_device out) {
    if (!adev->in_call || !adev->speech_on || out != OUT_DEVICE_BT_SCO) return -EINVAL;
    ++g_nrec_mode_changes;
    return g_nrec_error;
}

PRODUCTION_SET_SCO

void sco_test_reset(void) {
    memset(&g_dev, 0, sizeof(g_dev));
    pthread_mutex_init(&g_dev.lock, NULL);
    g_sco_out = (struct mindone_stream_out){
        .routed_device = OUT_DEVICE_BT_SCO,
        .reopen_pending = false,
        .next = &g_spk_out,
    };
    g_spk_out = (struct mindone_stream_out){
        .routed_device = OUT_DEVICE_SPEAKER,
        .reopen_pending = false,
        .next = NULL,
    };
    g_sco_in = (struct mindone_stream_in){
        .routed_device = IN_DEVICE_BT_SCO,
        .reopen_pending = false,
    };
    g_sco_in_aux = (struct mindone_stream_in){
        .routed_device = IN_DEVICE_BT_SCO,
        .reopen_pending = false,
    };
    g_dev.outs = &g_sco_out;
    g_dev.ins[0] = &g_sco_in;
    g_dev.ins[1] = &g_sco_in_aux;
    g_dev.n_ins = 2;
    g_dev.active_in = &g_sco_in;
    g_voice_changes = 0;
    g_nrec_mode_changes = 0;
    g_change_error = 0;
    g_nrec_error = 0;
    g_opens = 0;
    g_closes = 0;
    g_patch_creates = 0;
    g_patch_releases = 0;
    g_next_patch_handle = 1;
    g_last_released_handle = AUDIO_PATCH_HANDLE_NONE;
    g_patch_create_error = 0;
    g_released_before_create = false;
    g_voice_volume = 1.0f;
    g_voice_volume_calls = 0;
    g_voice_volume_error = 0;
}

void sco_test_set_in_call(bool in_call, bool bt_sco_voice) {
    g_dev.in_call = in_call;
    g_dev.speech_on = in_call;
    g_dev.voice_out_device = bt_sco_voice ? OUT_DEVICE_BT_SCO : OUT_DEVICE_EARPIECE;
}

void sco_test_set_change_error(int err) { g_change_error = err; }
void sco_test_set_nrec_error(int err) { g_nrec_error = err; }
bool sco_test_bt_wb(void) { return g_dev.bt_wb; }
bool sco_test_bt_nrec(void) { return g_dev.bt_nrec; }
unsigned int sco_test_nrec_mode_changes(void) { return g_nrec_mode_changes; }
bool sco_test_out_reopen_pending(void) { return g_sco_out.reopen_pending; }
bool sco_test_other_out_reopen_pending(void) { return g_spk_out.reopen_pending; }
bool sco_test_in_reopen_pending(void) { return g_sco_in.reopen_pending && g_sco_in_aux.reopen_pending; }
void sco_test_clear_reopen_flags(void) {
    g_sco_out.reopen_pending = false;
    g_spk_out.reopen_pending = false;
    g_sco_in.reopen_pending = false;
    g_sco_in_aux.reopen_pending = false;
}
unsigned int sco_test_voice_change_count(void) { return g_voice_changes; }
unsigned int sco_test_open_count(void) { return g_opens; }
unsigned int sco_test_close_count(void) { return g_closes; }
void sco_test_set_patch_create_error(int err) { g_patch_create_error = err; }
unsigned int sco_test_patch_create_count(void) { return g_patch_creates; }
unsigned int sco_test_patch_release_count(void) { return g_patch_releases; }
audio_patch_handle_t sco_test_last_released_handle(void) { return g_last_released_handle; }
bool sco_test_released_before_create(void) { return g_released_before_create; }
float sco_test_voice_volume(void) { return g_voice_volume; }
unsigned int sco_test_voice_volume_calls(void) { return g_voice_volume_calls; }
void sco_test_set_voice_volume_error(int err) { g_voice_volume_error = err; }

int mindone_audio_device_open(struct mindone_audio_device **device) {
    if (!device) return -EINVAL;
    ++g_opens;
    *device = &g_dev;
    return 0;
}

int mindone_audio_device_close(struct mindone_audio_device *device) {
    if (device != &g_dev) return -EINVAL;
    ++g_closes;
    pthread_mutex_destroy(&g_dev.lock);
    return 0;
}

int mindone_audio_set_mode(struct mindone_audio_device *device, audio_mode_t mode) {
    (void)device;
    (void)mode;
    return 0;
}

int mindone_audio_set_voice_volume(struct mindone_audio_device *device, float volume) {
    (void)device;
    ++g_voice_volume_calls;
    if (g_voice_volume_error) return g_voice_volume_error;
    g_voice_volume = volume;
    return 0;
}

int mindone_audio_set_mic_mute(struct mindone_audio_device *device, bool muted) {
    (void)device;
    (void)muted;
    return 0;
}

int mindone_audio_get_voice(struct mindone_audio_device *device, struct mindone_audio_voice *voice) {
    if (!device || !voice) return -EINVAL;
    memset(voice, 0, sizeof(*voice));
    return 0;
}

int mindone_audio_create_patch(struct mindone_audio_device *device,
                               unsigned int source_count, const struct audio_port_config *sources,
                               unsigned int sink_count, const struct audio_port_config *sinks,
                               audio_patch_handle_t *handle) {
    (void)device;
    (void)source_count;
    (void)sources;
    (void)sink_count;
    (void)sinks;
    if (g_patch_create_error) return g_patch_create_error;
    ++g_patch_creates;
    if (handle) *handle = g_next_patch_handle++;
    return 0;
}

int mindone_audio_release_patch(struct mindone_audio_device *device, audio_patch_handle_t handle) {
    (void)device;
    if (g_patch_creates == 0) g_released_before_create = true;
    ++g_patch_releases;
    g_last_released_handle = handle;
    return 0;
}

int mindone_audio_input_set_source(struct mindone_stream_in *stream, int audio_source) {
    (void)stream;
    (void)audio_source;
    return 0;
}
