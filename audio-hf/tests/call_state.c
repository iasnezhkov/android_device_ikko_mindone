// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define ALOGI(...) ((void)0)
#define ALOGW(...) ((void)0)
#define ALOGE(...) ((void)0)
#define ALOGD(...) ((void)0)

#define PCM_DEVICE_CAPTURE_MAIN 9
#define PCM_DEVICE_CAPTURE_VOICE 17
#define PCM_DEVICE_BTCVSD 46

typedef uint32_t audio_devices_t;
typedef int32_t audio_mode_t;
typedef int32_t audio_io_handle_t;
typedef int32_t audio_patch_handle_t;
typedef uint32_t audio_output_flags_t;

enum {
    AUDIO_OUTPUT_FLAG_NONE = 0,
    AUDIO_OUTPUT_FLAG_PRIMARY = 0x2,
    AUDIO_OUTPUT_FLAG_DEEP_BUFFER = 0x8,
    AUDIO_OUTPUT_FLAG_FAST = 0x4,
};

enum {
    AUDIO_MODE_NORMAL = 0,
    AUDIO_MODE_RINGTONE = 1,
    AUDIO_MODE_IN_CALL = 2,
    AUDIO_MODE_IN_COMMUNICATION = 3,
};

enum {
    AUDIO_DEVICE_NONE = 0,
    AUDIO_DEVICE_OUT_EARPIECE = 0x1,
    AUDIO_DEVICE_OUT_SPEAKER = 0x2,
    AUDIO_DEVICE_OUT_WIRED_HEADSET = 0x4,
    AUDIO_DEVICE_OUT_WIRED_HEADPHONE = 0x8,
    AUDIO_DEVICE_OUT_BLUETOOTH_SCO = 0x10,
    AUDIO_DEVICE_OUT_BLUETOOTH_SCO_HEADSET = 0x20,
    AUDIO_DEVICE_OUT_BLUETOOTH_SCO_CARKIT = 0x40,
    AUDIO_DEVICE_OUT_TELEPHONY_TX = 0x10000,
    AUDIO_DEVICE_BIT_IN = 0x80000000u,
    AUDIO_DEVICE_IN_BUILTIN_MIC = AUDIO_DEVICE_BIT_IN | 0x4u,
    AUDIO_DEVICE_IN_BLUETOOTH_SCO_HEADSET = AUDIO_DEVICE_BIT_IN | 0x8u,
    AUDIO_DEVICE_IN_WIRED_HEADSET = AUDIO_DEVICE_BIT_IN | 0x10u,
    AUDIO_DEVICE_IN_VOICE_CALL = AUDIO_DEVICE_BIT_IN | 0x40u,
    AUDIO_DEVICE_IN_BACK_MIC = AUDIO_DEVICE_BIT_IN | 0x80u,
};

enum {
    AUDIO_PATCH_HANDLE_NONE = 0,
    AUDIO_PORT_TYPE_DEVICE = 1,
    AUDIO_PORT_TYPE_MIX = 2,
};

struct audio_port_config {
    int type;
    union {
        struct { audio_devices_t type; } device;
        struct { audio_io_handle_t handle; } mix;
    } ext;
};

PRODUCTION_ENUMS

struct mindone_stream_out {
    pthread_mutex_t lock;
    struct mindone_audio_device *dev;
    audio_io_handle_t io_handle;
    audio_output_flags_t flags;
    audio_devices_t device;
    enum output_device routed_device;
    bool standby;
    bool reopen_pending;
    struct mindone_stream_out *next;
};

struct mindone_stream_in {
    pthread_mutex_t lock;
    struct mindone_audio_device *dev;
    audio_io_handle_t io_handle;
    audio_devices_t device;
    enum input_device routed_device;
    unsigned int client_channels;
    bool standby;
    bool reopen_pending;
};

struct mindone_audio_device {
    pthread_mutex_t lock;
    audio_mode_t mode;
    bool in_call;
    bool speech_on;
    bool mic_mute;
    enum output_device voice_out_device;
    enum output_device voice_pending_out_device;
    audio_patch_handle_t voice_patch_handle;
    audio_patch_handle_t next_patch_handle;
    struct mindone_stream_out *outs;
    struct mindone_stream_out *active_out;
    struct mindone_stream_in *ins[4];
    int n_ins;
};

static unsigned int g_out_standby_calls;
static unsigned int g_standby_calls;
static unsigned int g_input_route_calls;
static unsigned int g_voice_enable_calls;
static unsigned int g_voice_disable_calls;
static unsigned int g_voice_change_analog_calls;
static unsigned int g_voice_change_sco_calls;
static enum output_device g_last_voice_enable_out;
static int g_voice_enable_rc;

static void in_refresh_mic_dsp(struct mindone_stream_in *in, enum input_device dev) {
    (void)in;
    (void)dev;
}

static int do_out_standby(struct mindone_stream_out *out)
{
    ++g_out_standby_calls;
    out->standby = true;
    out->routed_device = OUT_DEVICE_NONE;
    return 0;
}

static void do_in_standby(struct mindone_stream_in *in)
{
    ++g_standby_calls;
    in->standby = true;
}

static void apply_input_route(struct mindone_audio_device *adev,
                              enum input_device old_d, enum input_device new_d)
{
    (void)adev;
    (void)old_d;
    (void)new_d;
    ++g_input_route_calls;
}

static int apply_output_route(struct mindone_audio_device *adev,
                              enum output_device old_d, enum output_device new_d)
{
    (void)adev;
    (void)old_d;
    (void)new_d;
    return 0;
}

static int voice_route_enable(struct mindone_audio_device *adev, enum output_device out)
{
    ++g_voice_enable_calls;
    g_last_voice_enable_out = out;
    if (g_voice_enable_rc)
        return g_voice_enable_rc;
    adev->in_call = true;
    adev->speech_on = true;
    adev->voice_out_device = out;
    return 0;
}

static int voice_route_disable(struct mindone_audio_device *adev, bool force)
{
    (void)force;
    ++g_voice_disable_calls;
    adev->in_call = false;
    adev->speech_on = false;
    adev->voice_out_device = OUT_DEVICE_NONE;
    adev->voice_patch_handle = AUDIO_PATCH_HANDLE_NONE;
    return 0;
}

static int voice_route_change_analog(struct mindone_audio_device *adev, enum output_device out)
{
    ++g_voice_change_analog_calls;
    adev->voice_out_device = out;
    return 0;
}

static int voice_route_change_sco(struct mindone_audio_device *adev, enum output_device out)
{
    ++g_voice_change_sco_calls;
    adev->voice_out_device = out;
    return 0;
}

PRODUCTION_FUNCTIONS

static void reset_env(struct mindone_audio_device *adev, struct mindone_stream_in *in)
{
    memset(adev, 0, sizeof(*adev));
    memset(in, 0, sizeof(*in));
    pthread_mutex_init(&adev->lock, NULL);
    pthread_mutex_init(&in->lock, NULL);
    in->dev = adev;
    in->io_handle = 42;
    adev->ins[0] = in;
    adev->n_ins = 1;
    g_out_standby_calls = 0;
    g_standby_calls = 0;
    g_input_route_calls = 0;
    g_voice_enable_calls = 0;
    g_voice_disable_calls = 0;
    g_voice_change_analog_calls = 0;
    g_voice_change_sco_calls = 0;
    g_last_voice_enable_out = OUT_DEVICE_NONE;
    g_voice_enable_rc = 0;
}

int main(void)
{
    struct mindone_audio_device adev;
    struct mindone_stream_in in;
    struct mindone_stream_out ring_out = { .device = AUDIO_DEVICE_OUT_SPEAKER };

    reset_env(&adev, &in);
    in.standby = false;
    in.routed_device = IN_DEVICE_MAIN_MIC;
    assert(in_set_route(&in, AUDIO_DEVICE_IN_WIRED_HEADSET) == 0);
    assert(g_standby_calls == 1);
    assert(g_input_route_calls == 0);

    in.standby = false;
    in.routed_device = IN_DEVICE_HEADSET_MIC;
    assert(in_set_route(&in, AUDIO_DEVICE_IN_BUILTIN_MIC) == 0);
    assert(g_standby_calls == 2);
    assert(g_input_route_calls == 0);

    in.standby = false;
    in.routed_device = IN_DEVICE_MAIN_MIC;
    assert(in_set_route(&in, AUDIO_DEVICE_IN_BUILTIN_MIC) == 0);
    assert(g_standby_calls == 2);

    in.standby = false;
    in.client_channels = 1;
    in.routed_device = IN_DEVICE_BACK_MIC;
    unsigned int route_before = g_input_route_calls;
    assert(in_set_route(&in, AUDIO_DEVICE_IN_WIRED_HEADSET) == 0);
    assert(g_standby_calls == 3);
    assert(g_input_route_calls == route_before);

    in.standby = false;
    in.client_channels = 1;
    in.routed_device = IN_DEVICE_HEADSET_MIC;
    assert(in_set_route(&in, AUDIO_DEVICE_IN_BACK_MIC) == 0);
    assert(g_standby_calls == 4);
    assert(g_input_route_calls == route_before);

    in.standby = false;
    in.client_channels = 1;
    in.routed_device = IN_DEVICE_MAIN_MIC;
    assert(in_set_route(&in, AUDIO_DEVICE_IN_BACK_MIC) == 0);
    assert(g_standby_calls == 4);
    assert(in.routed_device == IN_DEVICE_BACK_MIC);
    assert(g_input_route_calls == route_before + 1);

    in.standby = false;
    in.client_channels = 2;
    in.routed_device = IN_DEVICE_MAIN_MIC;
    assert(in_set_route(&in, AUDIO_DEVICE_IN_BACK_MIC) == 0);
    assert(g_standby_calls == 4);
    assert(in.routed_device == IN_DEVICE_MAIN_MIC);

    reset_env(&adev, &in);
    in.standby = false;
    in.client_channels = 1;
    in.routed_device = IN_DEVICE_MAIN_MIC;
    struct audio_port_config src = { .type = AUDIO_PORT_TYPE_DEVICE, .ext.device.type = AUDIO_DEVICE_IN_WIRED_HEADSET };
    struct audio_port_config snk = { .type = AUDIO_PORT_TYPE_MIX, .ext.mix.handle = 42 };
    audio_patch_handle_t h = AUDIO_PATCH_HANDLE_NONE;
    assert(create_audio_patch(&adev, 1, &src, 1, &snk, &h) == 0);
    assert(in.reopen_pending);
    assert(g_input_route_calls == 0);

    in.reopen_pending = false;
    in.routed_device = IN_DEVICE_BACK_MIC;
    assert(create_audio_patch(&adev, 1, &src, 1, &snk, &h) == 0);
    assert(in.reopen_pending);
    assert(g_input_route_calls == 0);

    reset_env(&adev, &in);
    adev.active_out = &ring_out;
    adev.mode = AUDIO_MODE_NORMAL;
    assert(voice_output_device(&adev) == OUT_DEVICE_EARPIECE);

    struct audio_port_config vsrc = { .type = AUDIO_PORT_TYPE_DEVICE, .ext.device.type = AUDIO_DEVICE_IN_VOICE_CALL };
    struct audio_port_config vsnk = { .type = AUDIO_PORT_TYPE_DEVICE, .ext.device.type = AUDIO_DEVICE_OUT_WIRED_HEADSET };
    audio_patch_handle_t vh1 = AUDIO_PATCH_HANDLE_NONE;
    assert(create_audio_patch(&adev, 1, &vsrc, 1, &vsnk, &vh1) == 0);
    assert(!adev.in_call);
    assert(adev.voice_pending_out_device == OUT_DEVICE_WIRED_HEADSET);
    assert(voice_output_device(&adev) == OUT_DEVICE_WIRED_HEADSET);

    adev.mode = AUDIO_MODE_RINGTONE;
    audio_patch_handle_t vh2 = AUDIO_PATCH_HANDLE_NONE;
    assert(create_audio_patch(&adev, 1, &vsrc, 1, &vsnk, &vh2) == 0);
    assert(adev.in_call && g_voice_enable_calls == 1);
    assert(g_last_voice_enable_out == OUT_DEVICE_WIRED_HEADSET);

    assert(release_audio_patch(&adev, vh1) == 0);
    assert(adev.in_call && g_voice_disable_calls == 0);
    assert(release_audio_patch(&adev, vh2) == 0);
    assert(!adev.in_call && g_voice_disable_calls == 1);

    adev.mode = AUDIO_MODE_IN_CALL;
    adev.in_call = false;
    adev.voice_pending_out_device = OUT_DEVICE_NONE;
    assert(set_mode(&adev, AUDIO_MODE_IN_CALL) == 0);
    assert(adev.in_call && g_voice_enable_calls == 2);
    assert(g_last_voice_enable_out == OUT_DEVICE_EARPIECE);

    reset_env(&adev, &in);
    struct mindone_stream_out primary_out;
    struct mindone_stream_out deep_out;
    memset(&primary_out, 0, sizeof(primary_out));
    memset(&deep_out, 0, sizeof(deep_out));
    pthread_mutex_init(&primary_out.lock, NULL);
    pthread_mutex_init(&deep_out.lock, NULL);
    primary_out.dev = &adev;
    primary_out.io_handle = 13;
    primary_out.flags = AUDIO_OUTPUT_FLAG_PRIMARY;
    primary_out.device = AUDIO_DEVICE_OUT_EARPIECE;
    primary_out.standby = true;
    primary_out.next = &deep_out;
    deep_out.dev = &adev;
    deep_out.io_handle = 29;
    deep_out.flags = AUDIO_OUTPUT_FLAG_DEEP_BUFFER;
    deep_out.device = AUDIO_DEVICE_OUT_SPEAKER;
    deep_out.standby = true;
    adev.outs = &primary_out;

    assert(set_mode(&adev, AUDIO_MODE_IN_CALL) == 0);
    assert(adev.in_call && adev.voice_out_device == OUT_DEVICE_EARPIECE);

    assert(out_set_route(&deep_out, AUDIO_DEVICE_OUT_SPEAKER) == 0);
    assert(adev.voice_out_device == OUT_DEVICE_EARPIECE);
    assert(g_voice_change_analog_calls == 0);

    assert(out_set_route(&primary_out, AUDIO_DEVICE_OUT_SPEAKER) == 0);
    assert(adev.voice_out_device == OUT_DEVICE_SPEAKER);
    assert(g_voice_change_analog_calls == 1);

    assert(out_set_route(&primary_out, AUDIO_DEVICE_OUT_EARPIECE) == 0);
    assert(adev.voice_out_device == OUT_DEVICE_EARPIECE);
    assert(g_voice_change_analog_calls == 2);

    assert(out_set_route(&primary_out, AUDIO_DEVICE_OUT_WIRED_HEADSET) == 0);
    assert(adev.voice_out_device == OUT_DEVICE_WIRED_HEADSET);
    assert(g_voice_change_analog_calls == 3);

    assert(out_set_route(&primary_out, AUDIO_DEVICE_OUT_SPEAKER | AUDIO_DEVICE_OUT_WIRED_HEADSET) == 0);
    assert(adev.voice_out_device == OUT_DEVICE_WIRED_HEADSET);
    assert(g_voice_change_analog_calls == 3);

    primary_out.standby = false;
    primary_out.routed_device = OUT_DEVICE_WIRED_HEADSET;
    assert(out_set_route(&primary_out, AUDIO_DEVICE_OUT_BLUETOOTH_SCO_HEADSET) == 0);
    assert(primary_out.standby && g_out_standby_calls == 1);
    assert(adev.voice_out_device == OUT_DEVICE_BT_SCO);
    assert(g_voice_change_sco_calls == 1);

    assert(out_set_route(&primary_out, AUDIO_DEVICE_OUT_SPEAKER | AUDIO_DEVICE_OUT_BLUETOOTH_SCO_HEADSET) == 0);
    assert(adev.voice_out_device == OUT_DEVICE_BT_SCO);
    assert(g_voice_change_sco_calls == 1);

    assert(output_device_from_mask(AUDIO_DEVICE_OUT_SPEAKER | AUDIO_DEVICE_OUT_BLUETOOTH_SCO) == OUT_DEVICE_BT_SCO);
    assert(output_device_from_mask(AUDIO_DEVICE_OUT_SPEAKER | AUDIO_DEVICE_OUT_BLUETOOTH_SCO_HEADSET) == OUT_DEVICE_BT_SCO);
    assert(output_device_from_mask(AUDIO_DEVICE_OUT_SPEAKER | AUDIO_DEVICE_OUT_BLUETOOTH_SCO_CARKIT) == OUT_DEVICE_BT_SCO);
    assert(output_device_from_mask(AUDIO_DEVICE_OUT_SPEAKER | AUDIO_DEVICE_OUT_WIRED_HEADSET) == OUT_DEVICE_SPEAKER);

    primary_out.standby = false;
    primary_out.routed_device = OUT_DEVICE_BT_SCO;
    primary_out.device = AUDIO_DEVICE_OUT_BLUETOOTH_SCO_HEADSET;
    unsigned int standbys_before_dual = g_out_standby_calls;
    assert(out_set_route(&primary_out, AUDIO_DEVICE_OUT_SPEAKER | AUDIO_DEVICE_OUT_BLUETOOTH_SCO_HEADSET) == 0);
    assert(!primary_out.standby && g_out_standby_calls == standbys_before_dual);
    assert(primary_out.routed_device == OUT_DEVICE_BT_SCO);

    struct audio_port_config psrc = { .type = AUDIO_PORT_TYPE_MIX, .ext.mix.handle = 13 };
    struct audio_port_config psnk = { .type = AUDIO_PORT_TYPE_DEVICE, .ext.device.type = AUDIO_DEVICE_OUT_SPEAKER };
    audio_patch_handle_t ph = AUDIO_PATCH_HANDLE_NONE;
    assert(create_audio_patch(&adev, 1, &psrc, 1, &psnk, &ph) == 0);
    assert(adev.voice_out_device == OUT_DEVICE_SPEAKER);
    assert(g_voice_change_sco_calls == 2);

    struct audio_port_config dsrc = { .type = AUDIO_PORT_TYPE_MIX, .ext.mix.handle = 29 };
    struct audio_port_config dsnk = { .type = AUDIO_PORT_TYPE_DEVICE, .ext.device.type = AUDIO_DEVICE_OUT_EARPIECE };
    assert(create_audio_patch(&adev, 1, &dsrc, 1, &dsnk, &ph) == 0);
    assert(adev.voice_out_device == OUT_DEVICE_SPEAKER);
    assert(g_voice_change_analog_calls == 3);

    audio_patch_handle_t explicit_vh = AUDIO_PATCH_HANDLE_NONE;
    struct audio_port_config ex_src = { .type = AUDIO_PORT_TYPE_DEVICE, .ext.device.type = AUDIO_DEVICE_IN_VOICE_CALL };
    struct audio_port_config ex_snk = { .type = AUDIO_PORT_TYPE_DEVICE, .ext.device.type = AUDIO_DEVICE_OUT_EARPIECE };
    assert(create_audio_patch(&adev, 1, &ex_src, 1, &ex_snk, &explicit_vh) == 0);
    assert(adev.voice_out_device == OUT_DEVICE_EARPIECE);
    assert(g_voice_change_analog_calls == 4);
    assert(out_set_route(&primary_out, AUDIO_DEVICE_OUT_SPEAKER) == 0);
    assert(adev.voice_out_device == OUT_DEVICE_EARPIECE);
    assert(g_voice_change_analog_calls == 4);

    puts("PASS audio-hf call_state_check: DMIC/AMIC reopen, early-media patch, voice_output_device, release handle, set_mode post-teardown retry, primary output call routing");
    return 0;
}
