/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "audio_hw_mindone"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <sound/asound.h>
#include <malloc.h>
#include <math.h>
#include <pthread.h>
#include <poll.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <time.h>

#include <log/log.h>
#include <cutils/properties.h>

#include "AudioBackend.h"

#include <tinyalsa/pcm.h>
#include <tinyalsa/mixer.h>

_Static_assert(sizeof(struct pcm_config) == 64, "tinyalsa v2 LP64 configuration ABI");
#include <audio_route/audio_route.h>

#include "sco_codec.h"
#include "speech_param_packer.h"
#include "mic_dsp/mic_dsp.h"

#if defined(MINDONE_AUDIO_RUST_ROUTES)
#include "AudioRustRoutes.h"
#endif

#define PCM_CARD                0

#define PCM_DEVICE_PRIMARY      0
#define PCM_DEVICE_FAST         2
#define PCM_DEVICE_DEEP_BUFFER  3
#define PCM_DEVICE_CAPTURE_MAIN 9
#define PCM_DEVICE_CAPTURE_VOICE 17
#define PCM_DEVICE_BTCVSD       46
#define SCO_RATE_NB             8000
#define SCO_RATE_WB             16000
#define PCM_DEVICE_SPEECH_HOSTLESS  22
#define SPEECH_HOSTLESS_RATE        48000
#define SPEECH_HOSTLESS_CHANNELS    2
#define SPEECH_HOSTLESS_PERIOD_SIZE (SPEECH_HOSTLESS_RATE / 50)
#define SPEECH_HOSTLESS_PERIOD_COUNT 4

#define OUT_SAMPLING_RATE   48000
#define OUT_PERIOD_SIZE     960
#define OUT_PERIOD_COUNT    4

#define OUT_DEEP_PERIOD_SIZE    1920
#define OUT_DEEP_PERIOD_COUNT   8
#define OUT_FAST_PERIOD_SIZE    240
#define OUT_FAST_PERIOD_COUNT   4
#define OUT_CHANNEL_COUNT   2

#define IN_SAMPLING_RATE    48000
#define IN_PERIOD_SIZE      960
#define IN_PERIOD_COUNT     4
#define IN_FAST_PERIOD_SIZE 240
#define IN_FAST_PERIOD_COUNT 4
#define IN_CHANNEL_COUNT    2

#define IN_DIGITAL_GAIN_Q8  3072
#define IN_DMIC_MUTE_FRAMES 1920
#define IN_DMIC_RAMP_FRAMES 480
#define IN_DMIC_S32_MAX_BYTES 39936u

#define MIXER_PATHS_XML     "/vendor/etc/mixer_paths.xml"

enum output_device {
    OUT_DEVICE_NONE = 0,
    OUT_DEVICE_SPEAKER,
    OUT_DEVICE_WIRED_HEADPHONE,
    OUT_DEVICE_EARPIECE,
    OUT_DEVICE_BT_SCO,
    OUT_DEVICE_WIRED_HEADSET,
    OUT_DEVICE_HEADPHONE = OUT_DEVICE_WIRED_HEADPHONE,
};
#define OUT_DEVICE_COUNT (OUT_DEVICE_WIRED_HEADSET + 1)

enum input_device {
    IN_DEVICE_NONE = 0,
    IN_DEVICE_MAIN_MIC,
    IN_DEVICE_BACK_MIC,
    IN_DEVICE_HEADSET_MIC,
    IN_DEVICE_BT_SCO,
    IN_DEVICE_VOICE_CALL,
};
#define IN_DEVICE_COUNT (IN_DEVICE_VOICE_CALL + 1)

struct mindone_audio_device {
    pthread_mutex_t lock;
    struct audio_route *route;
    struct mixer *mixer;

    audio_mode_t mode;
    bool mic_mute;
    float voice_volume;
    struct mixer_ctl *voice_gain_ctls[2];
    long voice_gain_values[2][2];
    unsigned int voice_gain_counts[2];
    unsigned int voice_gain_ctl_count;

    bool bt_wb;
    bool bt_nrec;

    bool in_call;
    bool speech_on;
    int speech_fd;
    enum output_device voice_out_device;
    enum output_device voice_pending_out_device;
    enum input_device voice_in_device;
    audio_patch_handle_t voice_patch_handle;
    audio_patch_handle_t next_patch_handle;
    struct pcm *speech_hostless_out;
    struct pcm *speech_hostless_in;

    struct mindone_stream_out *active_out;
    struct mindone_stream_in *active_in;
    struct mindone_stream_in *ins[8];
    int n_ins;

    int out_ep_users[OUT_DEVICE_COUNT];
    int in_ep_users[IN_DEVICE_COUNT];
    enum input_device input_routed_device;

    struct mindone_stream_out *outs;
};

struct mindone_stream_out {
    size_t frame_size;
    struct mindone_stream_out *next;

    pthread_mutex_t lock;
    struct mindone_audio_device *dev;

    struct pcm *pcm;
    struct pcm_config config;
    int pcm_device;
    audio_output_flags_t flags;
    audio_devices_t device;
    enum output_device routed_device;
    bool crossbar_on;
    audio_io_handle_t io_handle;

    struct pcm_config hw_config;
    bool reopen_pending;

    bool standby;
    bool sco_transient_standby;
    bool aidl_paused;
    bool aidl_hw_paused;
    uint64_t aidl_discarded;
    uint64_t aidl_presented;
    struct timespec aidl_timestamp;
    uint64_t written_frames;

    struct mindone_sco_tx *sco_tx;
    size_t sco_staged;

    int16_t *dsp_buf;
    size_t dsp_frames;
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

struct mindone_stream_in {
    size_t frame_size;
    unsigned int client_channels;

    pthread_mutex_t lock;
    struct mindone_audio_device *dev;

    struct pcm *pcm;
    struct pcm_config config;
    struct pcm_config hw_config;
    audio_devices_t device;
    enum input_device routed_device;
    audio_io_handle_t io_handle;
    bool reopen_pending;

    bool standby;
    uint64_t read_frames;
    int64_t aidl_captured;
    int64_t aidl_time_ns;
    size_t capture_settle_done;

    bool has_pending_gain;
    float pending_gain;

    struct mindone_sco_rx *sco_rx;
    struct mindone_mic_dsp *mic_dsp;
    int input_source;
    bool fast_input;

    int16_t *downmix_buf;
    size_t downmix_frames;
    int32_t *capture_s32_buf;
    size_t capture_s32_frames;
};


static enum output_device output_device_from_mask(audio_devices_t device)
{
    if (device & (AUDIO_DEVICE_OUT_BLUETOOTH_SCO |
                  AUDIO_DEVICE_OUT_BLUETOOTH_SCO_HEADSET |
                  AUDIO_DEVICE_OUT_BLUETOOTH_SCO_CARKIT))
        return OUT_DEVICE_BT_SCO;
    if (device & AUDIO_DEVICE_OUT_SPEAKER)
        return OUT_DEVICE_SPEAKER;
    if (device & AUDIO_DEVICE_OUT_WIRED_HEADSET)
        return OUT_DEVICE_WIRED_HEADSET;
    if (device & AUDIO_DEVICE_OUT_WIRED_HEADPHONE)
        return OUT_DEVICE_WIRED_HEADPHONE;
    if (device & AUDIO_DEVICE_OUT_EARPIECE)
        return OUT_DEVICE_EARPIECE;
    return OUT_DEVICE_SPEAKER;
}

static enum output_device voice_output_device_from_mask(audio_devices_t device)
{
    if (device & (AUDIO_DEVICE_OUT_BLUETOOTH_SCO |
                  AUDIO_DEVICE_OUT_BLUETOOTH_SCO_HEADSET |
                  AUDIO_DEVICE_OUT_BLUETOOTH_SCO_CARKIT))
        return OUT_DEVICE_BT_SCO;
    if (device & AUDIO_DEVICE_OUT_WIRED_HEADSET)
        return OUT_DEVICE_WIRED_HEADSET;
    if (device & AUDIO_DEVICE_OUT_WIRED_HEADPHONE)
        return OUT_DEVICE_WIRED_HEADPHONE;
    if (device & AUDIO_DEVICE_OUT_EARPIECE)
        return OUT_DEVICE_EARPIECE;
    if (device & AUDIO_DEVICE_OUT_SPEAKER)
        return OUT_DEVICE_SPEAKER;
    return OUT_DEVICE_NONE;
}

static const char *output_path_name(enum output_device d)
{
    switch (d) {
    case OUT_DEVICE_WIRED_HEADPHONE:
    case OUT_DEVICE_WIRED_HEADSET: return "headphone";
    case OUT_DEVICE_EARPIECE:      return "earpiece";
    case OUT_DEVICE_BT_SCO:        return NULL;
    case OUT_DEVICE_SPEAKER:
    default:                       return "speaker";
    }
}

static const char *output_path_off_name(enum output_device d)
{
    switch (d) {
    case OUT_DEVICE_WIRED_HEADPHONE:
    case OUT_DEVICE_WIRED_HEADSET: return "headphone-off";
    case OUT_DEVICE_EARPIECE:      return "earpiece-off";
    case OUT_DEVICE_BT_SCO:        return NULL;
    case OUT_DEVICE_SPEAKER:
    default:                       return "speaker-off";
    }
}

#if defined(MINDONE_AUDIO_RUST_ROUTES)
static int plan_endpoint_transition(const struct mindone_audio_route_state *current,
                                    enum output_device old_device,
                                    enum output_device new_device,
                                    struct mindone_audio_route_plan *plan)
{
    _Static_assert(OUT_DEVICE_NONE == 0 && OUT_DEVICE_SPEAKER == 1 &&
                   OUT_DEVICE_WIRED_HEADPHONE == 2 && OUT_DEVICE_EARPIECE == 3 &&
                   OUT_DEVICE_BT_SCO == 4 && OUT_DEVICE_WIRED_HEADSET == 5 &&
                   OUT_DEVICE_COUNT == 6, "endpoint ABI");
    int32_t status = mindone_audio_route_plan(current, (uint32_t)old_device,
                                             (uint32_t)new_device, plan);
    return status == 0 ? 0 : status == -5 ? -EOVERFLOW : -EINVAL;
}

static struct mindone_audio_route_state endpoint_snapshot(const struct mindone_audio_device *adev)
{
    _Static_assert(sizeof(adev->out_ep_users[0]) == sizeof(int32_t), "owner count ABI");
    struct mindone_audio_route_state state;
    for (unsigned int i = 0; i < OUT_DEVICE_COUNT; i++)
        state.users[i] = adev->out_ep_users[i];
    return state;
}

static int check_endpoint_transition(const struct mindone_audio_device *adev,
                                     enum output_device old_device,
                                     enum output_device new_device)
{
    struct mindone_audio_route_state current = endpoint_snapshot(adev);
    struct mindone_audio_route_plan plan;
    return plan_endpoint_transition(&current, old_device, new_device, &plan);
}

static int apply_endpoint_transition(struct mindone_audio_device *adev,
                                     enum output_device old_device,
                                     enum output_device new_device)
{
    struct mindone_audio_route_state current = endpoint_snapshot(adev);
    struct mindone_audio_route_plan plan;
    int status = plan_endpoint_transition(&current, old_device, new_device, &plan);
    if (status != 0)
        return status;
    for (unsigned int i = 0; i < OUT_DEVICE_COUNT; i++)
        adev->out_ep_users[i] = plan.next.users[i];
    for (uint32_t i = 0; i < plan.action_count; i++) {
        const struct mindone_audio_route_action *action = &plan.actions[i];
        enum output_device endpoint = (enum output_device)action->endpoint;
        if (action->kind == 1)
            audio_route_apply_path(adev->route, output_path_name(endpoint));
        else if (action->kind == 2)
            audio_route_apply_path(adev->route, output_path_off_name(endpoint));
        else if (action->kind == 3)
            audio_route_update_mixer(adev->route);
    }
    return 0;
}
#endif

static int endpoint_acquire(struct mindone_audio_device *adev, enum output_device d)
{
#if defined(MINDONE_AUDIO_RUST_ROUTES)
    return apply_endpoint_transition(adev, OUT_DEVICE_NONE, d);
#else
    const char *on_path;

    if (d == OUT_DEVICE_NONE)
        return 0;
    if (adev->out_ep_users[d]++ > 0)
        return 0;
    on_path = output_path_name(d);
    if (on_path) {
        audio_route_apply_path(adev->route, on_path);
        audio_route_update_mixer(adev->route);
    }
    return 0;
#endif
}

static int endpoint_release(struct mindone_audio_device *adev, enum output_device d)
{
#if defined(MINDONE_AUDIO_RUST_ROUTES)
    return apply_endpoint_transition(adev, d, OUT_DEVICE_NONE);
#else
    const char *off_path;

    if (d == OUT_DEVICE_NONE)
        return 0;
    if (adev->out_ep_users[d] <= 0) {
        ALOGW("%s: endpoint %d released more often than acquired", __func__, d);
        return 0;
    }
    if (--adev->out_ep_users[d] > 0)
        return 0;
    off_path = output_path_off_name(d);
    if (off_path) {
        audio_route_apply_path(adev->route, off_path);
        if (d == OUT_DEVICE_SPEAKER && adev->out_ep_users[OUT_DEVICE_EARPIECE] > 0)
            audio_route_apply_path(adev->route, output_path_name(OUT_DEVICE_EARPIECE));
        else if (d == OUT_DEVICE_EARPIECE && adev->out_ep_users[OUT_DEVICE_SPEAKER] > 0)
            audio_route_apply_path(adev->route, output_path_name(OUT_DEVICE_SPEAKER));
        else if (d == OUT_DEVICE_WIRED_HEADPHONE && adev->out_ep_users[OUT_DEVICE_WIRED_HEADSET] > 0)
            audio_route_apply_path(adev->route, output_path_name(OUT_DEVICE_WIRED_HEADSET));
        else if (d == OUT_DEVICE_WIRED_HEADSET && adev->out_ep_users[OUT_DEVICE_WIRED_HEADPHONE] > 0)
            audio_route_apply_path(adev->route, output_path_name(OUT_DEVICE_WIRED_HEADPHONE));
        audio_route_update_mixer(adev->route);
    }
    return 0;
#endif
}

static int apply_output_route(struct mindone_audio_device *adev,
                                enum output_device old_device,
                                enum output_device new_device)
{
#if defined(MINDONE_AUDIO_RUST_ROUTES)
    if (old_device == OUT_DEVICE_NONE) {
        return endpoint_acquire(adev, new_device);
    }
    return apply_endpoint_transition(adev, old_device, new_device);
#else
    if (old_device == new_device)
        return 0;
    endpoint_release(adev, old_device);
    endpoint_acquire(adev, new_device);
    return 0;
#endif
}

static int teardown_output_route(struct mindone_audio_device *adev,
                                   enum output_device device)
{
    return endpoint_release(adev, device);
}

static const char *dl_crossbar_path_name(int pcm_device)
{
    switch (pcm_device) {
    case PCM_DEVICE_FAST:        return "dl2-adda";
    case PCM_DEVICE_DEEP_BUFFER: return "dl3-adda";
    case PCM_DEVICE_PRIMARY:
    default:                     return "dl1-adda";
    }
}

static const char *dl_crossbar_off_path_name(int pcm_device)
{
    switch (pcm_device) {
    case PCM_DEVICE_FAST:        return "dl2-adda-off";
    case PCM_DEVICE_DEEP_BUFFER: return "dl3-adda-off";
    case PCM_DEVICE_PRIMARY:
    default:                     return "dl1-adda-off";
    }
}

static void apply_dl_crossbar(struct mindone_audio_device *adev,
                               struct mindone_stream_out *out)
{
    if (out->crossbar_on)
        return;
    audio_route_apply_path(adev->route, dl_crossbar_path_name(out->pcm_device));
    audio_route_update_mixer(adev->route);
    out->crossbar_on = true;
}

static void teardown_dl_crossbar(struct mindone_audio_device *adev,
                                  struct mindone_stream_out *out)
{
    if (!out->crossbar_on)
        return;
    audio_route_apply_path(adev->route, dl_crossbar_off_path_name(out->pcm_device));
    audio_route_update_mixer(adev->route);
    out->crossbar_on = false;
}


static enum input_device input_device_from_mask(audio_devices_t device)
{
    const audio_devices_t type = device & ~AUDIO_DEVICE_BIT_IN;

    if (type & (AUDIO_DEVICE_IN_VOICE_CALL & ~AUDIO_DEVICE_BIT_IN))
        return IN_DEVICE_VOICE_CALL;
    if (type & (AUDIO_DEVICE_IN_BLUETOOTH_SCO_HEADSET & ~AUDIO_DEVICE_BIT_IN))
        return IN_DEVICE_BT_SCO;
    if (type & (AUDIO_DEVICE_IN_WIRED_HEADSET & ~AUDIO_DEVICE_BIT_IN))
        return IN_DEVICE_HEADSET_MIC;
    if (type & (AUDIO_DEVICE_IN_BACK_MIC & ~AUDIO_DEVICE_BIT_IN))
        return IN_DEVICE_BACK_MIC;
    return IN_DEVICE_MAIN_MIC;
}

static int input_pcm_device(enum input_device d)
{
    if (d == IN_DEVICE_BT_SCO)
        return PCM_DEVICE_BTCVSD;
    if (d == IN_DEVICE_VOICE_CALL)
        return PCM_DEVICE_CAPTURE_VOICE;
    return PCM_DEVICE_CAPTURE_MAIN;
}

static const char *input_path_name(enum input_device d)
{
    switch (d) {
    case IN_DEVICE_BACK_MIC:    return "mic-back";
    case IN_DEVICE_HEADSET_MIC: return "headset-mic";
    case IN_DEVICE_VOICE_CALL:  return "voice-uplink-capture";
    case IN_DEVICE_BT_SCO:      return NULL;
    case IN_DEVICE_MAIN_MIC:
    default:                    return "mic";
    }
}

static const char *input_path_off_name(enum input_device d)
{
    switch (d) {
    case IN_DEVICE_BACK_MIC:    return "mic-back-off";
    case IN_DEVICE_HEADSET_MIC: return "headset-mic-off";
    case IN_DEVICE_VOICE_CALL:  return "voice-uplink-capture-off";
    case IN_DEVICE_BT_SCO:      return NULL;
    case IN_DEVICE_MAIN_MIC:
    default:                    return "mic-off";
    }
}

static void apply_input_route(struct mindone_audio_device *adev,
                              enum input_device old_device,
                              enum input_device new_device)
{
    enum input_device selected = IN_DEVICE_NONE;
    const char *off, *on;
    bool update = false;

    if (old_device == new_device)
        return;
    if (old_device != IN_DEVICE_NONE) {
        if (adev->in_ep_users[old_device] <= 0) {
            ALOGW("%s: input %d released more often than acquired", __func__, old_device);
            return;
        }
        adev->in_ep_users[old_device]--;
        if (old_device == IN_DEVICE_VOICE_CALL &&
            adev->in_ep_users[IN_DEVICE_VOICE_CALL] == 0) {
            audio_route_apply_path(adev->route, input_path_off_name(IN_DEVICE_VOICE_CALL));
            update = true;
        }
    }
    if (new_device != IN_DEVICE_NONE) {
        adev->in_ep_users[new_device]++;
        if (new_device == IN_DEVICE_VOICE_CALL &&
            adev->in_ep_users[IN_DEVICE_VOICE_CALL] == 1) {
            audio_route_apply_path(adev->route, input_path_name(IN_DEVICE_VOICE_CALL));
            update = true;
        }
    }
    if (adev->voice_in_device != IN_DEVICE_NONE &&
        adev->in_ep_users[adev->voice_in_device] > 0)
        selected = adev->voice_in_device;
    else if (adev->in_ep_users[IN_DEVICE_MAIN_MIC] > 0)
        selected = IN_DEVICE_MAIN_MIC;
    else if (adev->in_ep_users[IN_DEVICE_BACK_MIC] > 0)
        selected = IN_DEVICE_BACK_MIC;
    else if (adev->in_ep_users[IN_DEVICE_HEADSET_MIC] > 0)
        selected = IN_DEVICE_HEADSET_MIC;
    if (adev->input_routed_device != selected) {
        off = adev->input_routed_device != IN_DEVICE_NONE ?
            input_path_off_name(adev->input_routed_device) : NULL;
        on = selected != IN_DEVICE_NONE ? input_path_name(selected) : NULL;
        if (off)
            audio_route_apply_path(adev->route, off);
        if (on)
            audio_route_apply_path(adev->route, on);
        adev->input_routed_device = selected;
        update = true;
    }
    if (update)
        audio_route_update_mixer(adev->route);
}

static void teardown_input_route(struct mindone_audio_device *adev,
                                 enum input_device device)
{
    apply_input_route(adev, device, IN_DEVICE_NONE);
}

static unsigned int output_volume_control_names(enum output_device device,
                                                const char *names[2])
{
    switch (device) {
    case OUT_DEVICE_WIRED_HEADPHONE:
    case OUT_DEVICE_WIRED_HEADSET:
        names[0] = "Headphone Volume";
        return 1;
    case OUT_DEVICE_EARPIECE:
        names[0] = "Handset Volume";
        return 1;
    case OUT_DEVICE_SPEAKER:
        names[0] = "Lineout Volume";
        names[1] = "Handset Volume";
        return 2;
    default:
        return 0;
    }
}

static int voice_gain_acquire(struct mindone_audio_device *adev, enum output_device device)
{
    const char *names[2];
    struct mixer_ctl *ctls[2];
    long values[2][2];
    unsigned int counts[2];
    unsigned int num_ctls;

    if (!adev->mixer || adev->voice_gain_ctl_count)
        return -EINVAL;
    num_ctls = output_volume_control_names(device, names);
    if (!num_ctls)
        return -EINVAL;
    for (unsigned int c = 0; c < num_ctls; c++) {
        struct mixer_ctl *ctl = mixer_get_ctl_by_name(adev->mixer, names[c]);
        unsigned int count;

        if (!ctl)
            return -ENODEV;
        count = mixer_ctl_get_num_values(ctl);
        if (!count || count > sizeof(values[0]) / sizeof(values[0][0]))
            return -EINVAL;
        for (unsigned int i = 0; i < count; i++) {
            int value = mixer_ctl_get_value(ctl, i);

            if (value < 0)
                return value;
            if (value < mixer_ctl_get_range_min(ctl) || value > mixer_ctl_get_range_max(ctl))
                return -ERANGE;
            values[c][i] = value;
        }
        ctls[c] = ctl;
        counts[c] = count;
    }
    for (unsigned int c = 0; c < num_ctls; c++) {
        adev->voice_gain_ctls[c] = ctls[c];
        adev->voice_gain_counts[c] = counts[c];
        for (unsigned int i = 0; i < counts[c]; i++)
            adev->voice_gain_values[c][i] = values[c][i];
    }
    adev->voice_gain_ctl_count = num_ctls;
    return 0;
}

static void voice_gain_release(struct mindone_audio_device *adev)
{
    if (!adev->voice_gain_ctl_count)
        return;
    for (unsigned int c = 0; c < adev->voice_gain_ctl_count; c++) {
        int rc = mixer_ctl_set_array(adev->voice_gain_ctls[c], adev->voice_gain_values[c],
                                     adev->voice_gain_counts[c]);
        if (rc)
            ALOGE("%s: failed to restore endpoint gain: %d", __func__, rc);
        adev->voice_gain_ctls[c] = NULL;
        adev->voice_gain_counts[c] = 0;
    }
    adev->voice_gain_ctl_count = 0;
}

static void set_hw_output_volume(struct mindone_audio_device *adev,
                                  enum output_device device, float vol)
{
    const char *names[2];
    unsigned int num_ctls;

    if (!adev->mixer)
        return;
    num_ctls = output_volume_control_names(device, names);
    if (!num_ctls)
        return;

    if (vol < 0.0f) vol = 0.0f;
    if (vol > 1.0f) vol = 1.0f;

    for (unsigned int c = 0; c < num_ctls; c++) {
        struct mixer_ctl *ctl = mixer_get_ctl_by_name(adev->mixer, names[c]);
        int min, max, value;
        unsigned int i, num_values;

        if (!ctl) {
            ALOGW("%s: mixer control '%s' not found", __func__, names[c]);
            continue;
        }

        min = mixer_ctl_get_range_min(ctl);
        max = mixer_ctl_get_range_max(ctl);
        value = min + (int)lroundf(vol * (float)(max - min));

        num_values = mixer_ctl_get_num_values(ctl);
        for (i = 0; i < num_values; i++)
            mixer_ctl_set_value(ctl, (int)i, value);
    }
}

#define SCO_PCM_PACKET_BYTES    MINDONE_SCO_TX_PACKET_BYTES
#define SCO_PCM_PACKET_FRAMES   MINDONE_SCO_TX_PACKET_ALSA_FRAMES
#define SCO_TX_PERIOD_FRAMES    90u
#define SCO_TX_PERIOD_COUNT     6u
#define SCO_RX_PERIOD_FRAMES    96u
#define SCO_RX_PERIOD_COUNT     8u

static uint32_t sco_rate(const struct mindone_audio_device *adev)
{
    return adev->bt_wb ? SCO_RATE_WB : SCO_RATE_NB;
}

static void sco_pcm_config(const struct mindone_audio_device *adev, struct pcm_config *c,
                           bool input)
{
    memset(c, 0, sizeof(*c));
    c->channels = 1;
    c->rate = sco_rate(adev);
    c->format = PCM_FORMAT_S16_LE;
    c->period_size = input ? SCO_RX_PERIOD_FRAMES : SCO_TX_PERIOD_FRAMES;
    c->period_count = input ? SCO_RX_PERIOD_COUNT : SCO_TX_PERIOD_COUNT;
    c->start_threshold = input ? 1 : SCO_TX_PERIOD_FRAMES;
    c->avail_min = c->period_size;
}

static void bt_sco_configure(struct mindone_audio_device *adev)
{
    struct mixer_ctl *ctl;

    if (!adev->mixer)
        return;

    ctl = mixer_get_ctl_by_name(adev->mixer, "BTCVSD Band");
    if (ctl)
        mixer_ctl_set_enum_by_string(ctl, adev->bt_wb ? "WB" : "NB");
    else
        ALOGW("%s: 'BTCVSD Band' not found", __func__);

    ctl = mixer_get_ctl_by_name(adev->mixer, "BTCVSD Tx Mute Switch");
    if (ctl)
        mixer_ctl_set_value(ctl, 0, 0);
}

static int output_pcm_device(const struct mindone_stream_out *out, enum output_device dev)
{
    return (dev == OUT_DEVICE_BT_SCO) ? PCM_DEVICE_BTCVSD : out->pcm_device;
}

#define CCCI_AUD_NODE "/dev/ccci_aud"

#define SPH_MSG_ID_SPEECH_ON 12064
#define SPH_MSG_ID_SPEECH_OFF 12065
#define SPH_MSG_ID_SET_SPEECH_MODE 12075

#define SPH_APP_NORMAL_CALL 0

#define SPH_CCCI_CHANNEL 5
#define SPH_CCCI_PAYLOAD_MAGIC 0xA2A2
#define SPH_TASK_SPEECH_ON 25

#define SPH_INFO_PAYLOAD_SIZE 128
#define SPH_INFO_OFF_APP 0
#define SPH_INFO_OFF_BT 1
#define SPH_INFO_OFF_RATE_ENUM 2
#define SPH_INFO_OFF_OPENDSP 3
#define SPH_INFO_OFF_PATH 4
#define SPH_INFO_OFF_PARAM_EMI_VALID 5
#define SPH_INFO_OFF_EMI_PARAM_SIZE 20
#define SPH_INFO_OFF_EMI_PARAM_OFFSET 24
#define SPH_INFO_OFF_SMARTPA_CONFIG 84
#define SPH_INFO_PATH_SHM_CCCI 0
#define SPH_INFO_PATH_SHM_USIP 2
#define SPH_INFO_EMI_EMPTY_VALID 2
#define SPH_INFO_EMI_REAL_VALID 1
#define SPH_INFO_SMARTPA_SINGLE 1
#define SPH_INFO_RATE_48K 3

#define PROP_SPH_PARAM_ENABLE "vendor.audio.mindone.sph_param"

#define CCCI_RAW_AUDIO_NODE "/dev/ccci_raw_audio"
#define SPEECHPARSER_LIB "/vendor/lib64/libspeechparser_vendor.so"

#define CCCI_IOC_MAGIC 'C'
#define CCCI_IOC_SMEM_LEN _IOR(CCCI_IOC_MAGIC, 49, unsigned int)
#define SPH_SHM_SIZE 53248u
#define SPH_SHM_OFF_MD_VERSION 120
#define USIP_NODE "/dev/usip"
#define USIP_IOC_SIZE _IOWR('D', 0xf0, uint64_t)
#define USIP_MAP_SIZE 0x30000u
#define USIP_PARAM_OFFSET 0x4000u
#define USIP_PARAM_SIZE 0x2bfe0u
#define USIP_INIT_CTL "Speech_SHM_USIP"
#define USIP_WIDX_CTL "Speech_SHM_Widx"

#define SP_PARAM_BUF_CAPACITY 49152u
#define SP_IDX_VOLUME_DEFAULT 3u

#define SPH_OPEN_PARAM_DIR "/vendor/etc/audio_param"

enum sph_param_source {
    SPH_PARAM_SOURCE_OFF,
    SPH_PARAM_SOURCE_VENDOR,
    SPH_PARAM_SOURCE_OPEN,
};

struct sp_input_attr {
    uint32_t inputDevice;
    uint32_t outputDevice;
    uint32_t idxVolume;
    uint32_t scenario;
    uint32_t ttyMode;
    uint16_t speechFeatureOn;
    uint8_t custType;
    uint8_t ipcPath;
    uint8_t extraMode;
    uint8_t memoryIdx;
    uint8_t pad[2];
} __attribute__((packed));

_Static_assert(sizeof(struct sp_input_attr) == 28,
               "sp_input_attr must match the MediaTek SpeechParserAttribute ABI");
_Static_assert(sizeof(struct sp_input_attr) == sizeof(struct mindone_sph_input_attr),
               "sp_input_attr and mindone_sph_input_attr must stay layout compatible");
_Static_assert(offsetof(struct sp_input_attr, ttyMode) == 16 &&
                   offsetof(struct mindone_sph_input_attr, ttyMode) == 16,
               "ttyMode sits at +0x10");
_Static_assert(offsetof(struct sp_input_attr, speechFeatureOn) == 20 &&
                   offsetof(struct mindone_sph_input_attr, speechFeatureOn) == 20,
               "speechFeatureOn sits at +0x14");
_Static_assert(offsetof(struct sp_input_attr, custType) == 22 &&
                   offsetof(struct sp_input_attr, ipcPath) == 23 &&
                   offsetof(struct sp_input_attr, extraMode) == 24 &&
                   offsetof(struct sp_input_attr, memoryIdx) == 25,
               "the trailing byte fields sit at +0x16..+0x19");
_Static_assert(SP_PARAM_BUF_CAPACITY == MINDONE_SPEECH_PARAM_BUFFER_SIZE,
               "the Gen95 parameter buffer is 49152 bytes");

struct sp_out_buf {
    uint32_t memorySize;
    uint32_t dataSize;
    void *bufferAddr;
} __attribute__((packed));

struct sp_kv {
    uint64_t reserved0;
    char *stringAddr;
};

typedef void *(*sp_handle_get_instance_fn)(void);
typedef int (*sp_handle_init_fn)(void *);
typedef int (*sp_get_param_buffer_fn)(void *, const struct sp_input_attr *, struct sp_out_buf *);
typedef int (*sp_key_value_fn)(void *, struct sp_kv *);

struct ccci_sph_mailbox {
    int32_t reserved0;
    uint16_t param16;
    uint16_t msg_id;
    uint32_t channel;
    uint32_t param32;
} __attribute__((packed));

struct ccci_sph_payload_hdr {
    int32_t reserved0;
    uint32_t len_a;
    uint32_t channel;
    uint16_t len_b;
    uint16_t msg_id;
    uint16_t magic;
    uint16_t task;
    uint16_t payload_size;
} __attribute__((packed));

static void build_sph_info(unsigned char *out)
{
    memset(out, 0, SPH_INFO_PAYLOAD_SIZE);
    out[SPH_INFO_OFF_APP] = SPH_APP_NORMAL_CALL;
    out[SPH_INFO_OFF_RATE_ENUM] = SPH_INFO_RATE_48K;
    out[SPH_INFO_OFF_PATH] = SPH_INFO_PATH_SHM_CCCI;
    out[SPH_INFO_OFF_PARAM_EMI_VALID] = SPH_INFO_EMI_EMPTY_VALID;
    out[SPH_INFO_OFF_SMARTPA_CONFIG] = SPH_INFO_SMARTPA_SINGLE;
}

static void speech_bt_info(unsigned char *info, bool wb)
{
    info[SPH_INFO_OFF_BT] = wb ? 4 : 3;
    info[SPH_INFO_OFF_RATE_ENUM] = wb ? 1 : 0;
}

static void sph_put_u32_le(unsigned char *out, int off, uint32_t v)
{
    out[off] = (unsigned char)(v & 0xff);
    out[off + 1] = (unsigned char)((v >> 8) & 0xff);
    out[off + 2] = (unsigned char)((v >> 16) & 0xff);
    out[off + 3] = (unsigned char)((v >> 24) & 0xff);
}

static uint32_t sph_get_u32_le(const volatile unsigned char *in, int off)
{
    return (uint32_t)in[off] | ((uint32_t)in[off + 1] << 8) | ((uint32_t)in[off + 2] << 16) |
           ((uint32_t)in[off + 3] << 24);
}

static void sph_info_set_real_params(unsigned char *info, uint32_t size, uint32_t offset)
{
    info[SPH_INFO_OFF_PATH] = SPH_INFO_PATH_SHM_USIP;
    info[SPH_INFO_OFF_PARAM_EMI_VALID] = SPH_INFO_EMI_REAL_VALID;
    sph_put_u32_le(info, SPH_INFO_OFF_EMI_PARAM_SIZE, size);
    sph_put_u32_le(info, SPH_INFO_OFF_EMI_PARAM_OFFSET, offset);
}

static void sph_input_attr_for_route(enum output_device out, struct sp_input_attr *attr)
{
    memset(attr, 0, sizeof(*attr));
    attr->idxVolume = SP_IDX_VOLUME_DEFAULT;
    attr->scenario = SPH_APP_NORMAL_CALL;

    switch (out) {
    case OUT_DEVICE_SPEAKER:
        attr->outputDevice = AUDIO_DEVICE_OUT_SPEAKER;
        attr->inputDevice = AUDIO_DEVICE_IN_BUILTIN_MIC;
        break;
    case OUT_DEVICE_WIRED_HEADSET:
        attr->outputDevice = AUDIO_DEVICE_OUT_WIRED_HEADSET;
        attr->inputDevice = AUDIO_DEVICE_IN_WIRED_HEADSET;
        break;
    case OUT_DEVICE_WIRED_HEADPHONE:
        attr->outputDevice = AUDIO_DEVICE_OUT_WIRED_HEADPHONE;
        attr->inputDevice = AUDIO_DEVICE_IN_BUILTIN_MIC;
        break;
    case OUT_DEVICE_BT_SCO:
        attr->outputDevice = AUDIO_DEVICE_OUT_BLUETOOTH_SCO;
        attr->inputDevice = AUDIO_DEVICE_IN_BLUETOOTH_SCO_HEADSET;
        break;
    case OUT_DEVICE_EARPIECE:
    default:
        attr->outputDevice = AUDIO_DEVICE_OUT_EARPIECE;
        attr->inputDevice = AUDIO_DEVICE_IN_BUILTIN_MIC;
        break;
    }
}

static void sph_memory_barrier(void)
{
#if defined(__aarch64__)
    __asm__ __volatile__("dsb ish" ::: "memory");
#else
    __sync_synchronize();
#endif
}

static void sph_memory_copy(volatile unsigned char *dst, const unsigned char *src, size_t size)
{
    for (size_t i = 0; i < size; ++i)
        dst[i] = src[i];
    sph_memory_barrier();
}

static int sph_md_version(uint32_t *version)
{
    unsigned int len = 0;
    int fd = open(CCCI_RAW_AUDIO_NODE, O_RDONLY | O_CLOEXEC);
    const volatile unsigned char *map;
    int rc = -EIO;

    if (fd < 0)
        return -errno;
    if (ioctl(fd, CCCI_IOC_SMEM_LEN, &len) < 0 || len < SPH_SHM_SIZE)
        goto done;
    map = mmap(NULL, SPH_SHM_SIZE, PROT_READ, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED)
        goto done;
    *version = sph_get_u32_le(map, SPH_SHM_OFF_MD_VERSION) & 0xffffu;
    munmap((void *)map, SPH_SHM_SIZE);
    if (*version && *version != 0xffffu)
        rc = 0;
done:
    close(fd);
    return rc;
}

static int sph_usip_write(struct mindone_audio_device *adev, const unsigned char *data,
                          uint32_t size, uint32_t *offset)
{
    struct mixer_ctl *init_ctl = mixer_get_ctl_by_name(adev->mixer, USIP_INIT_CTL);
    struct mixer_ctl *widx_ctl = mixer_get_ctl_by_name(adev->mixer, USIP_WIDX_CTL);
    volatile unsigned char *map = MAP_FAILED;
    uint64_t len = 0;
    uint32_t widx;
    int fd = -1, rc = -EIO, initialized, value;

    if (!data || !offset || !size || size > USIP_PARAM_SIZE - 16u)
        return -EINVAL;
    if (!init_ctl || !widx_ctl || mixer_ctl_get_num_values(init_ctl) != 1 ||
        mixer_ctl_get_num_values(widx_ctl) != 1 ||
        mixer_ctl_get_type(init_ctl) != MIXER_CTL_TYPE_BOOL ||
        mixer_ctl_get_type(widx_ctl) != MIXER_CTL_TYPE_INT)
        return -ENODEV;
    initialized = mixer_ctl_get_value(init_ctl, 0);
    value = mixer_ctl_get_value(widx_ctl, 0);
    if ((initialized != 0 && initialized != 1) || value < 0 ||
        (uint32_t)value >= USIP_PARAM_SIZE)
        return -EINVAL;
    widx = initialized ? (uint32_t)value : 0;
    fd = open(USIP_NODE, O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return -errno;
    if (ioctl(fd, USIP_IOC_SIZE, &len) < 0 || len < USIP_MAP_SIZE)
        goto done;
    map = mmap(NULL, USIP_MAP_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED)
        goto done;
    if (!initialized) {
        for (size_t i = 0; i < 32; ++i) {
            map[0xc00u + i] = 0x0a;
            map[0x2ffe0u + i] = 0x0a;
        }
        *(volatile uint32_t *)(map + 0xc20u) = 0xc28u;
        *(volatile uint32_t *)(map + 0xc24u) = USIP_PARAM_OFFSET;
        sph_memory_barrier();
        if (mixer_ctl_set_value(widx_ctl, 0, 0) ||
            mixer_ctl_get_value(widx_ctl, 0) != 0 ||
            mixer_ctl_set_value(init_ctl, 0, 1) ||
            mixer_ctl_get_value(init_ctl, 0) != 1)
            goto done;
    } else if (sph_get_u32_le(map, 0xc20) != 0xc28u ||
               sph_get_u32_le(map, 0xc24) != USIP_PARAM_OFFSET) {
        goto done;
    }
    if (USIP_PARAM_SIZE - widx < size) {
        widx = 0;
        if (mixer_ctl_set_value(widx_ctl, 0, 0) ||
            mixer_ctl_get_value(widx_ctl, 0) != 0)
            goto done;
    }
    sph_memory_copy(map + USIP_PARAM_OFFSET + widx, data, size);
    for (uint32_t i = 0; i < size; ++i) {
        if (map[USIP_PARAM_OFFSET + widx + i] != data[i])
            goto done;
    }
    value = (int)(widx + size);
    if ((uint32_t)value == USIP_PARAM_SIZE)
        value = 0;
    if (mixer_ctl_set_value(widx_ctl, 0, value) ||
        mixer_ctl_get_value(widx_ctl, 0) != value)
        goto done;
    *offset = widx;
    rc = 0;
done:
    if (map != MAP_FAILED)
        munmap((void *)map, USIP_MAP_SIZE);
    close(fd);
    if (rc)
        ALOGE("%s: USIP parameter write failed (%d)", __func__, rc);
    return rc;
}

static enum sph_param_source sph_param_source(void)
{
    char value[PROPERTY_VALUE_MAX];

    if (property_get(PROP_SPH_PARAM_ENABLE, value, "") <= 0)
        return SPH_PARAM_SOURCE_OPEN;
    if (!strcmp(value, "open"))
        return SPH_PARAM_SOURCE_OPEN;
    if (!strcmp(value, "vendor") || !strcmp(value, "legacy"))
        return SPH_PARAM_SOURCE_VENDOR;
    return property_get_bool(PROP_SPH_PARAM_ENABLE, true) ? SPH_PARAM_SOURCE_OPEN
                                                          : SPH_PARAM_SOURCE_OFF;
}

static void sph_open_input_attr(const struct sp_input_attr *in,
                                struct mindone_sph_input_attr *out)
{
    out->inputDevice = in->inputDevice;
    out->outputDevice = in->outputDevice;
    out->idxVolume = in->idxVolume;
    out->scenario = in->scenario;
    out->ttyMode = in->ttyMode;
    out->speechFeatureOn = in->speechFeatureOn;
    out->custType = in->custType;
    out->ipcPath = in->ipcPath;
    out->extraMode = in->extraMode;
    out->memoryIdx = in->memoryIdx;
    out->pad[0] = 0;
    out->pad[1] = 0;
}

static int sph_param_fetch_open(struct mindone_audio_device *adev, enum output_device out,
                                unsigned char *info)
{
    struct sp_input_attr attr;
    struct mindone_sph_input_attr request;
    unsigned char *param_buf = NULL;
    uint32_t md_version = 0u, offset = 0u;
    size_t size = 0u;
    int32_t build;
    int rc = sph_md_version(&md_version);

    if (rc)
        return rc;
    param_buf = calloc(1, SP_PARAM_BUF_CAPACITY);
    if (!param_buf)
        return -ENOMEM;
    sph_input_attr_for_route(out, &attr);
    if (out == OUT_DEVICE_BT_SCO) {
        if (adev->bt_nrec)
            attr.speechFeatureOn |= MINDONE_SPH_FEATURE_BT_NREC;
        if (adev->bt_wb)
            attr.speechFeatureOn |= MINDONE_SPH_FEATURE_BT_WIDEBAND;
    }
    sph_open_input_attr(&attr, &request);
    build = mindone_speech_param_build(SPH_OPEN_PARAM_DIR, md_version, &request, param_buf,
                                       SP_PARAM_BUF_CAPACITY, &size);
    if (build) {
        ALOGE("%s: the open packer rejected route=%d md=%#x (%d)", __func__, out, md_version,
              build);
        rc = (build == MINDONE_SPEECH_PARAM_ERR_MISSING_FILE ||
              build == MINDONE_SPEECH_PARAM_ERR_IO)
                 ? -ENOENT
                 : -EPROTO;
        goto done;
    }
    if (!size || size > SP_PARAM_BUF_CAPACITY) {
        rc = -EPROTO;
        goto done;
    }
    if (mindone_speech_param_validate(param_buf, size)) {
        rc = -EPROTO;
        goto done;
    }
    rc = sph_usip_write(adev, param_buf, (uint32_t)size, &offset);
    if (!rc) {
        sph_info_set_real_params(info, (uint32_t)size, offset);
        ALOGI("%s: open USIP params route=%d out=%#x vol=%u size=%zu offset=%u", __func__, out,
              attr.outputDevice, attr.idxVolume, size, offset);
    }
done:
    free(param_buf);
    if (rc)
        ALOGE("%s: open USIP parameter build failed (%d)", __func__, rc);
    return rc;
}

static int sph_param_fetch_real(struct mindone_audio_device *adev, enum output_device out,
                                unsigned char *info)
{
    void *lib = NULL, *handle;
    struct sp_input_attr attr;
    struct sp_out_buf out_buf;
    unsigned char *param_buf = NULL;
    uint32_t md_version, offset;
    int rc = sph_md_version(&md_version);

    if (rc)
        return rc;
    lib = dlopen(SPEECHPARSER_LIB, RTLD_NOW);
    if (!lib)
        return -ENOENT;
    sp_handle_get_instance_fn get_instance =
        (sp_handle_get_instance_fn)dlsym(lib, "spHandleGetInstance");
    sp_handle_init_fn init_fn = (sp_handle_init_fn)dlsym(lib, "spHandleInit");
    sp_get_param_buffer_fn get_param = (sp_get_param_buffer_fn)dlsym(lib, "getParamBuffer");
    sp_key_value_fn set_kv = (sp_key_value_fn)dlsym(lib, "setKeyValuePair");
    rc = -ENOSYS;
    if (!get_instance || !init_fn || !get_param || !set_kv)
        goto done;
    handle = get_instance();
    rc = -EIO;
    if (!handle || init_fn(handle) <= 0)
        goto done;
    char query[64];
    struct sp_kv kv = { .reserved0 = 0, .stringAddr = query };
    snprintf(query, sizeof(query), "SPEECH_PARSER_SET_PARAM,MDVERSION=%u", md_version);
    if (set_kv(handle, &kv))
        goto done;
    param_buf = calloc(1, SP_PARAM_BUF_CAPACITY);
    if (!param_buf) {
        rc = -ENOMEM;
        goto done;
    }
    sph_input_attr_for_route(out, &attr);
    if (out == OUT_DEVICE_BT_SCO) {
        if (adev->bt_nrec)
            attr.speechFeatureOn |= MINDONE_SPH_FEATURE_BT_NREC;
        if (adev->bt_wb)
            attr.speechFeatureOn |= MINDONE_SPH_FEATURE_BT_WIDEBAND;
    }
    memset(&out_buf, 0, sizeof(out_buf));
    out_buf.memorySize = SP_PARAM_BUF_CAPACITY;
    out_buf.bufferAddr = param_buf;
    if (get_param(handle, &attr, &out_buf) || out_buf.bufferAddr != param_buf ||
        !out_buf.dataSize || out_buf.dataSize > out_buf.memorySize ||
        out_buf.memorySize > SP_PARAM_BUF_CAPACITY)
        goto done;
    rc = sph_usip_write(adev, param_buf, out_buf.dataSize, &offset);
    if (!rc) {
        sph_info_set_real_params(info, out_buf.dataSize, offset);
        ALOGI("%s: USIP params route=%d size=%u offset=%u", __func__, out,
              out_buf.dataSize, offset);
    }
done:
    free(param_buf);
    dlclose(lib);
    if (rc)
        ALOGE("%s: parameters unavailable (%d)", __func__, rc);
    return rc;
}

static int ccci_send_mailbox(int fd, uint16_t msg_id, uint16_t param16, uint32_t param32)
{
    struct ccci_sph_mailbox m;

    memset(&m, 0, sizeof(m));
    m.reserved0 = -1;
    m.param16 = param16;
    m.msg_id = msg_id;
    m.channel = SPH_CCCI_CHANNEL;
    m.param32 = param32;
    return write(fd, &m, sizeof(m)) == (ssize_t)sizeof(m) ? 0 : -1;
}

static int ccci_send_payload(int fd, uint16_t msg_id, const void *payload, uint16_t payload_size)
{
    unsigned char buf[sizeof(struct ccci_sph_payload_hdr) + SPH_INFO_PAYLOAD_SIZE];
    struct ccci_sph_payload_hdr hdr;
    size_t total = sizeof(hdr) + payload_size;

    if (total > sizeof(buf))
        return -1;
    memset(&hdr, 0, sizeof(hdr));
    hdr.len_a = (uint32_t)payload_size + 6;
    hdr.channel = SPH_CCCI_CHANNEL;
    hdr.len_b = (uint16_t)(payload_size + 6);
    hdr.msg_id = msg_id;
    hdr.magic = SPH_CCCI_PAYLOAD_MAGIC;
    hdr.task = SPH_TASK_SPEECH_ON;
    hdr.payload_size = payload_size;
    memcpy(buf, &hdr, sizeof(hdr));
    memcpy(buf + sizeof(hdr), payload, payload_size);
    return write(fd, buf, total) == (ssize_t)total ? 0 : -1;
}

static int64_t sph_monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts))
        return -1;
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int ccci_receive(int fd, uint16_t expected, bool stale)
{
    unsigned char buf[4096];
    int64_t now = sph_monotonic_ms();
    if (now < 0)
        return -EIO;
    int64_t deadline = now + (stale ? 200 : 1000);
    for (;;) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        now = sph_monotonic_ms();
        if (now < 0 || now >= deadline)
            return -ETIMEDOUT;
        int timeout = stale ? 0 : (int)(deadline - now);
        int rc = poll(&pfd, 1, timeout);
        if (rc < 0 && errno == EINTR)
            continue;
        if (!rc)
            return stale ? 0 : -ETIMEDOUT;
        if (rc < 0 || !(pfd.revents & POLLIN) ||
            (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)))
            return -EIO;
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0 && (errno == EINTR || errno == EAGAIN))
            continue;
        if (n < 16)
            return -EIO;
        uint32_t first = sph_get_u32_le(buf, 0);
        uint32_t channel = sph_get_u32_le(buf, 8) & 0xffffu;
        uint32_t args = sph_get_u32_le(buf, first == UINT32_MAX ? 4 : 12);
        uint16_t id = (uint16_t)(args >> 16);
        ALOGI("CCCI RX phase=%s id=0x%04x channel=%u raw16=0x%04x raw32=0x%08x",
              stale ? "stale" : "ack", id, channel, (unsigned int)(args & 0xffffu),
              sph_get_u32_le(buf, 12));
        if (channel != 4 || (first == UINT32_MAX && n != 16) ||
            (first != UINT32_MAX &&
             (n < 26 || sph_get_u32_le(buf, 4) != (uint32_t)n ||
              (sph_get_u32_le(buf, 16) & 0xffffu) != 0x1234u ||
              (sph_get_u32_le(buf, 20) & 0xffffu) + 26u != (uint32_t)n)))
            return -EPROTO;
        if (id == 0xafa0 && first != UINT32_MAX && n == 58 &&
            (sph_get_u32_le(buf, 16) >> 16) == 26) {
            if (ccci_send_mailbox(fd, 0x2fa0, 0, 0))
                return -EIO;
        }
        if (!stale && id == expected)
            return 0;
    }
}

static int speech_rx_pump(struct mindone_audio_device *adev, const char *value)
{
    unsigned char buf[4096];
    unsigned int frames = 0, replies = 0;
    int rc = -EAGAIN;
    int64_t now, deadline;

    if (strcmp(value, "1"))
        return -EINVAL;
    if (!adev->in_call || !adev->speech_on || adev->speech_fd < 0)
        return -ENOTCONN;
    now = sph_monotonic_ms();
    if (now < 0)
        return -EIO;
    deadline = now + 100;
    for (unsigned int attempt = 0; attempt < 8; ++attempt) {
        struct pollfd pfd = { .fd = adev->speech_fd, .events = POLLIN };
        now = sph_monotonic_ms();
        if (now < 0) {
            rc = -EIO;
            break;
        }
        if (now >= deadline)
            break;
        int ready = poll(&pfd, 1, 0);
        if (ready < 0 && errno == EINTR)
            continue;
        if (!ready) {
            rc = 0;
            break;
        }
        if (ready < 0 || !(pfd.revents & POLLIN) ||
            (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))) {
            rc = -EIO;
            break;
        }
        ssize_t n = read(adev->speech_fd, buf, sizeof(buf));
        if (n < 0 && (errno == EAGAIN || errno == EINTR))
            continue;
        if (n < 16) {
            rc = -EIO;
            break;
        }
        ++frames;
        uint32_t first = sph_get_u32_le(buf, 0);
        uint32_t channel = sph_get_u32_le(buf, 8) & 0xffffu;
        uint32_t args = sph_get_u32_le(buf, first == UINT32_MAX ? 4 : 12);
        uint16_t id = (uint16_t)(args >> 16);
        if (channel != 4 || (first == UINT32_MAX && n != 16) ||
            (first != UINT32_MAX &&
             (n < 26 || sph_get_u32_le(buf, 4) != (uint32_t)n ||
              (sph_get_u32_le(buf, 16) & 0xffffu) != 0x1234u ||
              (sph_get_u32_le(buf, 20) & 0xffffu) + 26u != (uint32_t)n))) {
            rc = -EPROTO;
            break;
        }
        ALOGI("CCCI RX phase=pump id=0x%04x bytes=%zd raw16=0x%04x raw32=0x%08x",
              id, n, (unsigned int)(args & 0xffffu), sph_get_u32_le(buf, 12));
        if (id != 0xaf90)
            continue;
        if (first == UINT32_MAX || n != 210 ||
            (sph_get_u32_le(buf, 16) >> 16) != 0x14 ||
            (sph_get_u32_le(buf, 20) >> 16) != 1 ||
            (sph_get_u32_le(buf, 22) >> 16) != 1) {
            ALOGE("CCCI RX phase=pump rejected AF90 layout bytes=%zd", n);
            rc = -EPROTO;
            break;
        }
        now = sph_monotonic_ms();
        if (now < 0 || now >= deadline) {
            rc = now < 0 ? -EIO : -EAGAIN;
            break;
        }
        int write_rc = ccci_send_mailbox(adev->speech_fd, 0x2f90, 0, 0);
        ALOGI("CCCI RX phase=pump AF90 task=20 payload=184 reply=0x2f90 write_rc=%d",
              write_rc);
        if (write_rc) {
            rc = -EIO;
            break;
        }
        ++replies;
    }
    ALOGI("%s: frames=%u replies=%u rc=%d", __func__, frames, replies, rc);
    return rc;
}

static int speech_modem_mute(struct mindone_audio_device *adev, uint16_t message, bool mute)
{
    if (adev->speech_fd < 0)
        return -ENODEV;
    int rc = ccci_receive(adev->speech_fd, 0, true);
    if (rc)
        return rc;
    if (ccci_send_mailbox(adev->speech_fd, message, mute, 0))
        return -EIO;
    return ccci_receive(adev->speech_fd, message | 0x8000, false);
}

static int speech_ccci_off(struct mindone_audio_device *adev)
{
    int rc = 0;
    if (adev->speech_fd < 0)
        return 0;
    int drain_rc = ccci_receive(adev->speech_fd, 0, true);
    if (ccci_send_mailbox(adev->speech_fd, SPH_MSG_ID_SPEECH_OFF, 0, 0))
        rc = -EIO;
    else if (!drain_rc)
        rc = ccci_receive(adev->speech_fd, SPH_MSG_ID_SPEECH_OFF | 0x8000, false);
    else
        rc = drain_rc;
    close(adev->speech_fd);
    adev->speech_fd = -1;
    if (rc)
        ALOGE("%s: SpeechOff not acknowledged (%d)", __func__, rc);
    return rc;
}

static int sph_param_fetch(struct mindone_audio_device *adev, enum output_device out,
                           unsigned char *info)
{
    int rc;

    switch (sph_param_source()) {
    case SPH_PARAM_SOURCE_OFF:
        return 0;
    case SPH_PARAM_SOURCE_OPEN:
        rc = sph_param_fetch_open(adev, out, info);
        if (!rc)
            return 0;
        ALOGW("%s: open USIP parameters unavailable (%d), falling back to the vendor parser",
              __func__, rc);
        return sph_param_fetch_real(adev, out, info);
    case SPH_PARAM_SOURCE_VENDOR:
    default:
        return sph_param_fetch_real(adev, out, info);
    }
}

static int speech_ccci_set_mode(struct mindone_audio_device *adev, enum output_device out)
{
    unsigned char info[SPH_INFO_PAYLOAD_SIZE];
    int rc;

    if (adev->speech_fd < 0)
        return -ENODEV;
    build_sph_info(info);
    if (out == OUT_DEVICE_BT_SCO)
        speech_bt_info(info, adev->bt_wb);
    rc = sph_param_fetch(adev, out, info);
    if (rc)
        return rc;
    rc = ccci_receive(adev->speech_fd, 0, true);
    if (rc)
        return rc;
    rc = ccci_send_payload(adev->speech_fd, SPH_MSG_ID_SET_SPEECH_MODE,
                           info, sizeof(info));
    if (rc)
        return rc;
    return ccci_receive(adev->speech_fd, SPH_MSG_ID_SET_SPEECH_MODE | 0x8000, false);
}

static int speech_ccci_on(struct mindone_audio_device *adev, enum output_device out)
{
    unsigned char info[SPH_INFO_PAYLOAD_SIZE];
    const uint16_t messages[] = { SPH_MSG_ID_SET_SPEECH_MODE, SPH_MSG_ID_SPEECH_ON };
    bool on_sent = false;
    int rc = 0;

    if (adev->speech_fd >= 0)
        return -EBUSY;
    adev->speech_fd = open(CCCI_AUD_NODE, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (adev->speech_fd < 0)
        return -errno;
    build_sph_info(info);
    if (out == OUT_DEVICE_BT_SCO)
        speech_bt_info(info, adev->bt_wb);
    rc = sph_param_fetch(adev, out, info);
    for (size_t i = 0; !rc && i < sizeof(messages) / sizeof(messages[0]); ++i) {
        rc = ccci_receive(adev->speech_fd, 0, true);
        if (rc)
            break;
        if (messages[i] == SPH_MSG_ID_SPEECH_ON)
            on_sent = true;
        if (ccci_send_payload(adev->speech_fd, messages[i], info, sizeof(info))) {
            rc = -EIO;
            break;
        }
        rc = ccci_receive(adev->speech_fd, messages[i] | 0x8000, false);
        if (rc)
            break;
    }
    if (!rc && out == OUT_DEVICE_BT_SCO)
        rc = speech_modem_mute(adev, 0x2f02, adev->mic_mute);
    if (rc) {
        ALOGE("%s: speech start failed (%d)", __func__, rc);
        if (on_sent)
            speech_ccci_off(adev);
        else {
            close(adev->speech_fd);
            adev->speech_fd = -1;
        }
    }
    return rc;
}

static struct pcm *speech_hostless_pcm_open(bool capture)
{
    struct pcm_config c;
    struct pcm *pcm;

    memset(&c, 0, sizeof(c));
    c.channels = SPEECH_HOSTLESS_CHANNELS;
    c.rate = SPEECH_HOSTLESS_RATE;
    c.format = PCM_FORMAT_S16_LE;
    c.period_size = SPEECH_HOSTLESS_PERIOD_SIZE;
    c.period_count = SPEECH_HOSTLESS_PERIOD_COUNT;
    c.stop_threshold = ULONG_MAX;
    pcm = pcm_open(PCM_CARD, PCM_DEVICE_SPEECH_HOSTLESS, capture ? PCM_IN : PCM_OUT, &c);
    if (!pcm || !pcm_is_ready(pcm)) {
        ALOGE("%s: pcm_open(device=%d, capture=%d) failed: %s", __func__,
              PCM_DEVICE_SPEECH_HOSTLESS, capture, pcm ? pcm_get_error(pcm) : "unknown");
        if (pcm) {
            pcm_close(pcm);
            pcm = NULL;
        }
        return NULL;
    }
    return pcm;
}

static void speech_hostless_close(struct mindone_audio_device *adev)
{
    if (adev->speech_hostless_out) {
        pcm_close(adev->speech_hostless_out);
        adev->speech_hostless_out = NULL;
    }
    if (adev->speech_hostless_in) {
        pcm_close(adev->speech_hostless_in);
        adev->speech_hostless_in = NULL;
    }
}

static int speech_hostless_open(struct mindone_audio_device *adev)
{
    if (adev->speech_hostless_out && adev->speech_hostless_in)
        return 0;
    if (adev->speech_hostless_out || adev->speech_hostless_in)
        goto fail;
    adev->speech_hostless_in = speech_hostless_pcm_open(true);
    if (!adev->speech_hostless_in)
        goto fail;
    adev->speech_hostless_out = speech_hostless_pcm_open(false);
    if (!adev->speech_hostless_out)
        goto fail;
    if (pcm_start(adev->speech_hostless_out)) {
        ALOGE("%s: playback start failed: %s", __func__,
              pcm_get_error(adev->speech_hostless_out));
        goto fail;
    }
    if (pcm_start(adev->speech_hostless_in)) {
        ALOGE("%s: capture start failed: %s", __func__,
              pcm_get_error(adev->speech_hostless_in));
        goto fail;
    }
    return 0;

fail:
    speech_hostless_close(adev);
    return -EIO;
}

static int voice_route_disable(struct mindone_audio_device *adev, bool speech_off)
{
#if defined(MINDONE_AUDIO_RUST_ROUTES)
    if (adev->in_call) {
        int rc = check_endpoint_transition(adev, adev->voice_out_device, OUT_DEVICE_NONE);
        if (rc)
            return rc;
    }
#endif
    if (adev->in_call && adev->voice_out_device != OUT_DEVICE_BT_SCO) {
        audio_route_apply_path(adev->route, "voice-echo-ref-off");
        audio_route_apply_path(adev->route, "voice-uplink-off");
        audio_route_apply_path(adev->route, "voice-downlink-off");
        enum input_device in = adev->voice_in_device;
        adev->voice_in_device = IN_DEVICE_NONE;
        teardown_input_route(adev, in);
        audio_route_update_mixer(adev->route);
    }

    if (speech_off) {
        if (adev->speech_on)
            speech_ccci_off(adev);
        speech_hostless_close(adev);
        adev->speech_on = false;
    }

    voice_gain_release(adev);
    if (!adev->in_call)
        return 0;
    endpoint_release(adev, adev->voice_out_device);
    adev->voice_out_device = OUT_DEVICE_NONE;
    adev->in_call = false;
    ALOGI("%s: voice route down", __func__);
    return 0;
}

static int voice_route_enable(struct mindone_audio_device *adev, enum output_device out)
{
    int rc = 0;

    if (adev->in_call)
        return 0;
    rc = apply_output_route(adev, adev->voice_out_device, out);
    if (rc)
        return rc;
    adev->voice_out_device = out;
    adev->voice_in_device = out == OUT_DEVICE_BT_SCO ? IN_DEVICE_NONE :
        out == OUT_DEVICE_WIRED_HEADSET ? IN_DEVICE_HEADSET_MIC : IN_DEVICE_MAIN_MIC;
    if (out != OUT_DEVICE_BT_SCO) {
        apply_input_route(adev, IN_DEVICE_NONE, adev->voice_in_device);
        audio_route_apply_path(adev->route, "voice-downlink");
        if (!adev->mic_mute)
            audio_route_apply_path(adev->route, "voice-uplink");
        audio_route_update_mixer(adev->route);
    }
    adev->in_call = true;

    if (out != OUT_DEVICE_BT_SCO)
        rc = speech_hostless_open(adev);
    if (!rc && out != OUT_DEVICE_BT_SCO)
        rc = voice_gain_acquire(adev, out);
    if (!rc && !adev->speech_on)
        rc = speech_ccci_on(adev, out);
    if (rc) {
        voice_route_disable(adev, true);
        return rc;
    }
    adev->speech_on = true;
    set_hw_output_volume(adev, out, adev->voice_volume);
    ALOGI("%s: voice route up on %s", __func__, output_path_name(out) ? output_path_name(out) : "bt-sco");
    return 0;
}

static int voice_route_change_sco(struct mindone_audio_device *adev, enum output_device out)
{
#if defined(MINDONE_AUDIO_RUST_ROUTES)
    int planning_rc = check_endpoint_transition(adev, adev->voice_out_device, out);
    if (planning_rc)
        return planning_rc;
#endif
    int rc = speech_modem_mute(adev, 0x2f03, true);
    if (!rc)
        rc = speech_modem_mute(adev, 0x2f02, true);
    if (!rc)
        rc = voice_route_disable(adev, false);
    if (!rc) {
        speech_hostless_close(adev);
        rc = voice_route_enable(adev, out);
    }
    if (!rc)
        rc = speech_ccci_set_mode(adev, out);
    if (!rc)
        rc = speech_modem_mute(adev, 0x2f02,
                               out == OUT_DEVICE_BT_SCO && adev->mic_mute);
    if (!rc)
        rc = speech_modem_mute(adev, 0x2f03, false);
    if (rc)
        voice_route_disable(adev, true);
    return rc;
}

static int voice_route_change_analog(struct mindone_audio_device *adev, enum output_device out)
{
    enum output_device old_out = adev->voice_out_device;
    enum input_device old_in = adev->voice_in_device;
    enum input_device new_in = out == OUT_DEVICE_WIRED_HEADSET ?
        IN_DEVICE_HEADSET_MIC : IN_DEVICE_MAIN_MIC;
    int rc;

#if defined(MINDONE_AUDIO_RUST_ROUTES)
    rc = check_endpoint_transition(adev, old_out, out);
    if (rc)
        return rc;
#endif
    rc = speech_ccci_set_mode(adev, out);
    if (rc) {
        voice_route_disable(adev, true);
        return rc;
    }
    voice_gain_release(adev);
    rc = apply_output_route(adev, old_out, out);
    if (rc) {
        voice_route_disable(adev, true);
        return rc;
    }
    adev->voice_out_device = out;
    if (new_in != old_in) {
        speech_hostless_close(adev);
        adev->voice_in_device = new_in;
        apply_input_route(adev, old_in, new_in);
        rc = speech_hostless_open(adev);
    }
    if (!rc)
        rc = voice_gain_acquire(adev, out);
    if (rc) {
        voice_route_disable(adev, true);
        return rc;
    }
    set_hw_output_volume(adev, out, adev->voice_volume);
    ALOGI("%s: voice route switched to %s", __func__,
          output_path_name(out) ? output_path_name(out) : "unknown");
    return 0;
}

static int voice_route_switch(struct mindone_audio_device *adev, enum output_device out)
{
    if (out == OUT_DEVICE_NONE)
        return 0;
    if (adev->in_call) {
        if (adev->voice_out_device == out)
            return 0;
        if (out == OUT_DEVICE_BT_SCO || adev->voice_out_device == OUT_DEVICE_BT_SCO)
            return voice_route_change_sco(adev, out);
        return voice_route_change_analog(adev, out);
    }
    return voice_route_enable(adev, out);
}

static enum output_device voice_output_device(struct mindone_audio_device *adev)
{
    if (adev->voice_pending_out_device != OUT_DEVICE_NONE)
        return adev->voice_pending_out_device;
    return OUT_DEVICE_EARPIECE;
}


static uint32_t out_get_sample_rate(const struct mindone_stream_out *out)
{
    return out->config.rate;
}

static size_t out_get_buffer_size(const struct mindone_stream_out *out)
{
    return out->config.period_size * out->frame_size;
}

static int do_out_standby(struct mindone_stream_out *out)
{
    struct mindone_audio_device *adev = out->dev;

    if (out->standby)
        return 0;

    pthread_mutex_lock(&adev->lock);
#if defined(MINDONE_AUDIO_RUST_ROUTES)
    if (out->routed_device != OUT_DEVICE_BT_SCO) {
        int rc = check_endpoint_transition(adev, out->routed_device, OUT_DEVICE_NONE);
        if (rc) {
            pthread_mutex_unlock(&adev->lock);
            return rc;
        }
    }
#endif
    if (out->pcm) {
        pcm_close(out->pcm);
        out->pcm = NULL;
    }

    teardown_dl_crossbar(adev, out);
    if (out->routed_device != OUT_DEVICE_BT_SCO)
        teardown_output_route(adev, out->routed_device);
    if (adev->active_out == out)
        adev->active_out = NULL;
    out->routed_device = OUT_DEVICE_NONE;
    out->standby = true;
    pthread_mutex_unlock(&adev->lock);
    memset(out->hp_x1, 0, sizeof(out->hp_x1));
    memset(out->hp_x2, 0, sizeof(out->hp_x2));
    memset(out->hp_y1, 0, sizeof(out->hp_y1));
    memset(out->hp_y2, 0, sizeof(out->hp_y2));
    out->lim_gain = 1.0f;
    if (out->sco_tx)
        mindone_sco_tx_reset(out->sco_tx, out->hw_config.rate == SCO_RATE_WB);
    out->sco_staged = 0;
    return 0;
}

static int out_standby(struct mindone_stream_out *out)
{
    int ret;

    pthread_mutex_lock(&out->lock);
    ret = do_out_standby(out);
    pthread_mutex_unlock(&out->lock);
    return ret;
}

static int out_aidl_state(struct mindone_stream_out *out, enum mindone_audio_command command);

static int out_set_route(struct mindone_stream_out *out, audio_devices_t new_mask)
{
    struct mindone_audio_device *adev = out->dev;
    int rc = 0;
    bool restart = false;

    pthread_mutex_lock(&out->lock);
    pthread_mutex_lock(&adev->lock);
    if (!out->standby) {
        enum output_device new_dev = output_device_from_mask(new_mask);

        restart = (new_dev == OUT_DEVICE_BT_SCO) !=
                  (out->routed_device == OUT_DEVICE_BT_SCO);
        if (!restart) {
            rc = apply_output_route(adev, out->routed_device, new_dev);
            if (!rc)
                out->routed_device = new_dev;
        }
    }
    if (!rc && !restart) {
        out->device = new_mask;
        if ((out->flags & AUDIO_OUTPUT_FLAG_PRIMARY) &&
            adev->voice_patch_handle == AUDIO_PATCH_HANDLE_NONE &&
            (adev->in_call || adev->mode == AUDIO_MODE_IN_CALL)) {
            rc = voice_route_switch(adev, voice_output_device_from_mask(new_mask));
        }
    }
    pthread_mutex_unlock(&adev->lock);
    if (restart) {
        rc = do_out_standby(out);
        if (!rc) {
            pthread_mutex_lock(&adev->lock);
            out->device = new_mask;
            if ((out->flags & AUDIO_OUTPUT_FLAG_PRIMARY) &&
                adev->voice_patch_handle == AUDIO_PATCH_HANDLE_NONE &&
                (adev->in_call || adev->mode == AUDIO_MODE_IN_CALL)) {
                rc = voice_route_switch(adev, voice_output_device_from_mask(new_mask));
            }
            pthread_mutex_unlock(&adev->lock);
        }
    }
    pthread_mutex_unlock(&out->lock);
    return rc;
}

static uint32_t out_get_latency(const struct mindone_stream_out *out)
{
    return (out->config.period_size * out->config.period_count * 1000) /
           out->config.rate;
}

static int out_set_volume(struct mindone_stream_out *out, float left, float right)
{

    if (!isfinite(left) || !isfinite(right) || left < 0.0f || left > 1.0f ||
        right < 0.0f || right > 1.0f)
        return -EINVAL;
    pthread_mutex_lock(&out->lock);
    out->volume_left = left;
    out->volume_right = right;
    pthread_mutex_unlock(&out->lock);
    return 0;
}

static int start_output_stream(struct mindone_stream_out *out)
{
    struct mindone_audio_device *adev = out->dev;
    enum output_device new_dev;
    struct pcm_config hw_config;
    int pcm_dev;

    pthread_mutex_lock(&adev->lock);
    new_dev = output_device_from_mask(out->device);
    pcm_dev = output_pcm_device(out, new_dev);
    if (new_dev == OUT_DEVICE_BT_SCO) {
        sco_pcm_config(adev, &hw_config, false);
        bt_sco_configure(adev);
    } else {
        hw_config = out->config;
        apply_dl_crossbar(adev, out);
    }
    pthread_mutex_unlock(&adev->lock);

    struct pcm *pcm = pcm_open(PCM_CARD, pcm_dev, PCM_OUT | PCM_MONOTONIC, &hw_config);
    if (!pcm || !pcm_is_ready(pcm)) {
        ALOGE("%s: pcm_open(device=%d) failed: %s", __func__,
              pcm_dev, pcm ? pcm_get_error(pcm) : "unknown");
        if (pcm)
            pcm_close(pcm);
        pthread_mutex_lock(&adev->lock);
        teardown_dl_crossbar(adev, out);
        pthread_mutex_unlock(&adev->lock);
        return -ENODEV;
    }

    hw_config = *pcm_get_config(pcm);
    pthread_mutex_lock(&adev->lock);
    if (new_dev != output_device_from_mask(out->device) ||
        (new_dev == OUT_DEVICE_BT_SCO && hw_config.rate != sco_rate(adev))) {
        teardown_dl_crossbar(adev, out);
        pthread_mutex_unlock(&adev->lock);
        pcm_close(pcm);
        return -EAGAIN;
    }
#if defined(MINDONE_AUDIO_RUST_ROUTES)
    if (new_dev != OUT_DEVICE_BT_SCO) {
        int rc = check_endpoint_transition(adev, OUT_DEVICE_NONE, new_dev);
        if (rc) {
            teardown_dl_crossbar(adev, out);
            pthread_mutex_unlock(&adev->lock);
            pcm_close(pcm);
            return rc;
        }
    }
#endif
    if (new_dev == OUT_DEVICE_BT_SCO) {
        const bool wb = adev->bt_wb;
        if (!out->sco_tx) {
            out->sco_tx = mindone_sco_tx_create(wb);
            if (!out->sco_tx) {
                pthread_mutex_unlock(&adev->lock);
                pcm_close(pcm);
                return -ENOMEM;
            }
        } else {
            mindone_sco_tx_reset(out->sco_tx, wb);
        }
        out->sco_staged = 0;
    } else {
        apply_output_route(adev, OUT_DEVICE_NONE, new_dev);
    }
    out->pcm = pcm;
    out->hw_config = hw_config;
    out->reopen_pending = false;
    adev->active_out = out;
    out->routed_device = new_dev;
    out->vol_applied_left = out->volume_left;
    out->vol_applied_right = out->volume_right;
    out->standby = false;
    pthread_mutex_unlock(&adev->lock);

    return 0;
}

#define SPK_HPF_HZ          180.0f
#define SPK_LIM_KNEE        0.78f
#define SPK_LIMIT_CEILING   0.89f
#define SPK_LIM_ATTACK      0.08f
#define SPK_LIM_RELEASE     0.0002f

static void speaker_dsp_process(struct mindone_stream_out *out, int16_t *data, size_t frames)
{
    const int ch = (int)out->config.channels;
    float b0, b1, b2, a1, a2;
    size_t i;
    int c;

    if (out->hp_rate != out->config.rate) {
        const float w = 2.0f * (float)M_PI * SPK_HPF_HZ / (float)out->config.rate;
        const float cosw = cosf(w), sinw = sinf(w);
        const float alpha = sinw / 1.41421356f;
        const float a0 = 1.0f + alpha;

        out->hp_b0 = ((1.0f + cosw) * 0.5f) / a0;
        out->hp_b1 = (-(1.0f + cosw)) / a0;
        out->hp_b2 = out->hp_b0;
        out->hp_a1 = (-2.0f * cosw) / a0;
        out->hp_a2 = (1.0f - alpha) / a0;
        out->hp_rate = out->config.rate;
    }
    b0 = out->hp_b0; b1 = out->hp_b1; b2 = out->hp_b2;
    a1 = out->hp_a1; a2 = out->hp_a2;

    for (i = 0; i < frames; i++) {
        float peak = 0.0f;
        float v[OUT_CHANNEL_COUNT];

        for (c = 0; c < ch && c < OUT_CHANNEL_COUNT; c++) {
            const float x = (float)data[i * ch + c] / 32768.0f;
            float y = b0 * x + b1 * out->hp_x1[c] + b2 * out->hp_x2[c]
                      - a1 * out->hp_y1[c] - a2 * out->hp_y2[c];

            out->hp_x2[c] = out->hp_x1[c];
            out->hp_x1[c] = x;
            out->hp_y2[c] = out->hp_y1[c];
            out->hp_y1[c] = y;

            v[c] = y;
            if (fabsf(y) > peak)
                peak = fabsf(y);
        }

        {
            const float want = (peak > SPK_LIM_KNEE)
                               ? (SPK_LIM_KNEE + (peak - SPK_LIM_KNEE) * 0.25f) / peak
                               : 1.0f;
            const float coeff = (want < out->lim_gain) ? SPK_LIM_ATTACK : SPK_LIM_RELEASE;
            out->lim_gain += (want - out->lim_gain) * coeff;
            if (out->lim_gain > 1.0f)
                out->lim_gain = 1.0f;
            if (out->lim_gain < 0.05f)
                out->lim_gain = 0.05f;
        }

        for (c = 0; c < ch && c < OUT_CHANNEL_COUNT; c++) {
            float s = v[c] * out->lim_gain;
            if (s > SPK_LIMIT_CEILING)
                s = SPK_LIMIT_CEILING +
                    (1.0f - SPK_LIMIT_CEILING) *
                        tanhf((s - SPK_LIMIT_CEILING) / (1.0f - SPK_LIMIT_CEILING));
            else if (s < -SPK_LIMIT_CEILING)
                s = -SPK_LIMIT_CEILING -
                    (1.0f - SPK_LIMIT_CEILING) *
                        tanhf((-s - SPK_LIMIT_CEILING) / (1.0f - SPK_LIMIT_CEILING));
            float y = s * 32768.0f;
            if (y > 32767.0f)
                y = 32767.0f;
            else if (y < -32768.0f)
                y = -32768.0f;
            data[i * ch + c] = (int16_t)y;
        }
    }
}

static int pcm_transfer_frames(struct pcm *pcm, const void *buffer, size_t frames,
                               size_t frame_size, bool input)
{
    if (!frame_size || frames > SIZE_MAX / frame_size || (!buffer && frames))
        return -EINVAL;
    unsigned char *data = (unsigned char *)buffer;
    bool recovered = false;
    while (frames) {
        unsigned int count = frames > INT_MAX ? INT_MAX : (unsigned int)frames;
        errno = 0;
        int rc = input ? pcm_readi(pcm, data, count) : pcm_writei(pcm, data, count);
        if (rc < 0) {
            int err = (rc == -1 && errno > 0) ? -errno : rc;
            if (!input && !recovered &&
                (err == -EPIPE
#ifdef ESTRPIPE
                 || err == -ESTRPIPE
#endif
                )) {
                recovered = true;
                if (pcm_prepare(pcm) == 0)
                    continue;
            }
            return err;
        }
        if (!rc || (unsigned int)rc > count)
            return -EIO;
        data += (size_t)rc * frame_size;
        frames -= (unsigned int)rc;
    }
    return 0;
}

static bool sco_tx_error_is_transient(int rc)
{
    bool transient = rc == -EIO || rc == -ETIME || rc == -ETIMEDOUT || rc == -EPIPE;
#ifdef ESTRPIPE
    transient = transient || rc == -ESTRPIPE;
#endif
    return transient;
}

static void sco_out_pace_transient(struct mindone_stream_out *out, size_t pace_frames,
                                   size_t total_frames, bool have_t0, const struct timespec *t0)
{
    uint32_t rate = out->config.rate ? out->config.rate : OUT_SAMPLING_RATE;
    uint64_t target_ns = ((uint64_t)pace_frames * 1000000000ULL) / rate;
    if (target_ns > 50000000ULL)
        target_ns = 50000000ULL;
    uint64_t elapsed_ns = 0;
    struct timespec t1 = {0};
    if (have_t0 && clock_gettime(CLOCK_MONOTONIC, &t1) == 0) {
        int64_t ds = (int64_t)t1.tv_sec - (int64_t)t0->tv_sec;
        int64_t dns = (int64_t)t1.tv_nsec - (int64_t)t0->tv_nsec;
        int64_t total = ds * 1000000000LL + dns;
        if (total > 0)
            elapsed_ns = (uint64_t)total;
    }
    if (target_ns > elapsed_ns) {
        uint64_t rem_ns = target_ns - elapsed_ns;
        struct timespec ts = {
            .tv_sec = (time_t)(rem_ns / 1000000000ULL),
            .tv_nsec = (long)(rem_ns % 1000000000ULL),
        };
        nanosleep(&ts, NULL);
    }
    uint64_t total_written = out->written_frames + total_frames;
    uint64_t submitted = total_written >= out->aidl_discarded
                             ? total_written - out->aidl_discarded
                             : 0;
    if (submitted > out->aidl_presented)
        out->aidl_presented = submitted;
    struct timespec now = {0};
    if (clock_gettime(CLOCK_MONOTONIC, &now) == 0) {
        if (now.tv_sec > out->aidl_timestamp.tv_sec ||
            (now.tv_sec == out->aidl_timestamp.tv_sec &&
             now.tv_nsec > out->aidl_timestamp.tv_nsec))
            out->aidl_timestamp = now;
    }
}

static int sco_out_write_encoded(struct mindone_stream_out *out, const int16_t *in, size_t frames)
{
    if (out->standby || !out->pcm) {
        sco_out_pace_transient(out, frames, frames, false, NULL);
        return 0;
    }
    const bool wb = out->hw_config.rate == SCO_RATE_WB;
    if (!out->sco_tx) {
        out->sco_tx = mindone_sco_tx_create(wb);
        if (!out->sco_tx)
            return -ENOMEM;
    }
    const size_t chunk_max = MINDONE_SCO_PACKET_CLIENT_FRAMES_48K * 4;
    uint8_t pkts[5 * MINDONE_SCO_TX_PACKET_BYTES];
    size_t offset = 0;
    while (offset < frames) {
        size_t chunk = frames - offset;
        if (chunk > chunk_max)
            chunk = chunk_max;
        size_t out_bytes = 0;
        int rc = mindone_sco_tx_push(out->sco_tx, in + offset * out->config.channels, chunk,
                                     out->config.channels, pkts, sizeof(pkts), &out_bytes);
        if (rc) {
            mindone_sco_tx_reset(out->sco_tx, wb);
            out->sco_staged = 0;
            return rc;
        }
        out->sco_staged = mindone_sco_tx_staged_frames(out->sco_tx);
        if (out_bytes) {
            struct timespec t0 = {0};
            bool have_t0 = clock_gettime(CLOCK_MONOTONIC, &t0) == 0;
            rc = pcm_transfer_frames(out->pcm, pkts, out_bytes / sizeof(int16_t),
                                     sizeof(int16_t), false);
            if (rc) {
                if (sco_tx_error_is_transient(rc)) {
                    do_out_standby(out);
                    out->sco_transient_standby = true;
                    sco_out_pace_transient(out, frames - offset, frames, have_t0, &t0);
                    return 0;
                }
                mindone_sco_tx_reset(out->sco_tx, wb);
                out->sco_staged = 0;
                return rc;
            }
        }
        offset += chunk;
    }
    return 0;
}

static int pcm_write_recovering(struct mindone_stream_out *out, const void *buffer, size_t bytes)
{
    return pcm_transfer_frames(out->pcm, buffer, bytes / out->frame_size,
                               out->frame_size, false);
}

static void output_volume_process(struct mindone_stream_out *out, int16_t *data,
                                   size_t frames)
{
    const unsigned int channels = out->config.channels;
    const float start_l = out->vol_applied_left;
    const float start_r = out->vol_applied_right;
    const float target_l = out->volume_left;
    const float target_r = out->volume_right;

    if (start_l == 1.0f && start_r == 1.0f && target_l == 1.0f && target_r == 1.0f)
        return;

    const float inv = frames > 0 ? 1.0f / (float)frames : 0.0f;
    const float step_l = (target_l - start_l) * inv;
    const float step_r = (target_r - start_r) * inv;

    for (size_t i = 0; i < frames; i++) {
        const float gl = start_l + step_l * (float)(i + 1);
        const float gr = start_r + step_r * (float)(i + 1);
        data[i * channels] = (int16_t)((float)data[i * channels] * gl);
        if (channels > 1)
            data[i * channels + 1] =
                (int16_t)((float)data[i * channels + 1] * gr);
    }
    out->vol_applied_left = target_l;
    out->vol_applied_right = target_r;
}

static int aidl_pcm_ioctl(struct pcm *pcm, int request, void *arg)
{
    errno = 0;
    int rc = ioctl(pcm_get_file_descriptor(pcm), request, arg);
    return rc < 0 && errno ? -errno : rc;
}

static int aidl_pcm_state(struct pcm *pcm)
{
    struct snd_pcm_status status = {0};
    int rc = aidl_pcm_ioctl(pcm, SNDRV_PCM_IOCTL_STATUS, &status);
    return rc ? rc : status.state;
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
    snd_pcm_sframes_t delay = 0;
    int rc = aidl_pcm_ioctl(out->pcm, SNDRV_PCM_IOCTL_DELAY, &delay);
    if (rc)
        return rc;
    if (clock_gettime(CLOCK_MONOTONIC, timestamp))
        return -errno;
    uint64_t queued = delay > 0 ? (uint64_t)delay : 0;
    if (out->routed_device == OUT_DEVICE_BT_SCO) {
        queued = queued * MINDONE_SCO_TX_CLIENT_FRAMES_PER_ALSA_FRAME + out->sco_staged;
    } else {
        queued = queued * out->config.rate / out->hw_config.rate;
    }
    uint64_t submitted = out->written_frames - out->aidl_discarded;
    uint64_t presented = submitted - (queued < submitted ? queued : submitted);
    if (presented > out->aidl_presented)
        out->aidl_presented = presented;
    out->aidl_timestamp = *timestamp;
    *frames = out->aidl_presented;
    return 0;
}

static int out_aidl_run(struct mindone_stream_out *out)
{
    int rc = pcm_prepare(out->pcm);
    if (rc)
        return rc;
    struct snd_pcm_sw_params sw = {0};
    sw.tstamp_mode = SNDRV_PCM_TSTAMP_ENABLE;
    sw.period_step = 1;
    sw.avail_min = out->hw_config.period_size;
    sw.start_threshold = out->routed_device == OUT_DEVICE_BT_SCO
                             ? SCO_TX_PERIOD_FRAMES
                             : 1;
    sw.stop_threshold = ULONG_MAX;
    sw.silence_size = out->routed_device == OUT_DEVICE_BT_SCO ? 0 : ULONG_MAX;
    sw.proto = SNDRV_PROTOCOL_VERSION(2, 0, 12);
    sw.tstamp_type = SNDRV_PCM_TSTAMP_TYPE_MONOTONIC;
    rc = aidl_pcm_ioctl(out->pcm, SNDRV_PCM_IOCTL_SW_PARAMS, &sw);
    if (rc)
        return rc;
    if (out->routed_device == OUT_DEVICE_BT_SCO) {
        const bool wb = out->hw_config.rate == SCO_RATE_WB;
        const size_t prime_pkts = SCO_TX_PERIOD_FRAMES / MINDONE_SCO_TX_PACKET_ALSA_FRAMES;
        uint8_t pkts[(SCO_TX_PERIOD_FRAMES / MINDONE_SCO_TX_PACKET_ALSA_FRAMES) *
                     MINDONE_SCO_TX_PACKET_BYTES];
        int16_t silence[MINDONE_SCO_PACKET_CLIENT_FRAMES_48K] = {0};
        struct mindone_sco_tx *prime_tx = NULL;
        struct mindone_sco_tx *enc = NULL;
        if (out->sco_staged == 0) {
            if (!out->sco_tx) {
                out->sco_tx = mindone_sco_tx_create(wb);
                if (!out->sco_tx)
                    return -ENOMEM;
            }
            enc = out->sco_tx;
        } else {
            prime_tx = mindone_sco_tx_create(wb);
            if (!prime_tx)
                return -ENOMEM;
            enc = prime_tx;
        }
        size_t total_bytes = 0;
        for (size_t i = 0; i < prime_pkts; i++) {
            size_t out_bytes = 0;
            rc = mindone_sco_tx_push(enc, silence, MINDONE_SCO_PACKET_CLIENT_FRAMES_48K,
                                     1, pkts + total_bytes, sizeof(pkts) - total_bytes,
                                     &out_bytes);
            if (rc) {
                mindone_sco_tx_destroy(prime_tx);
                return rc;
            }
            total_bytes += out_bytes;
        }
        mindone_sco_tx_destroy(prime_tx);
        rc = pcm_transfer_frames(out->pcm, pkts, total_bytes / sizeof(int16_t),
                                 sizeof(int16_t), false);
        if (rc)
            return rc;
        if (aidl_pcm_state(out->pcm) == PCM_STATE_RUNNING)
            return 0;
    }
    return pcm_start(out->pcm);
}

static int out_aidl_align(struct mindone_stream_out *out)
{
    if (out->routed_device == OUT_DEVICE_BT_SCO)
        return 0;
    snd_pcm_sframes_t delay = 0;
    int rc = aidl_pcm_ioctl(out->pcm, SNDRV_PCM_IOCTL_DELAY, &delay);
    if (rc || delay >= 0)
        return rc;
    snd_pcm_uframes_t frames = (snd_pcm_uframes_t)(-(delay + 1)) + 1;
    return aidl_pcm_ioctl(out->pcm, SNDRV_PCM_IOCTL_FORWARD, &frames);
}

static int out_aidl_tail(struct mindone_stream_out *out)
{
    if (out->routed_device != OUT_DEVICE_BT_SCO)
        return 0;
    snd_pcm_sframes_t delay = 0;
    int rc = aidl_pcm_ioctl(out->pcm, SNDRV_PCM_IOCTL_DELAY, &delay);
    if (rc)
        return rc;
    uint64_t queued_pkts = delay > 0
        ? ((uint64_t)delay + MINDONE_SCO_TX_PACKET_ALSA_FRAMES - 1) /
          MINDONE_SCO_TX_PACKET_ALSA_FRAMES
        : 0;
    bool has_tail = out->sco_tx && out->sco_staged > 0;
    uint64_t total_pkts = queued_pkts + (has_tail ? 1 : 0);
    if (!total_pkts)
        return 0;
    const size_t drain_quantum = 6;
    size_t rem = (size_t)(total_pkts % drain_quantum);
    size_t pad_pkts = rem ? (drain_quantum - rem) : 0;
    if (!has_tail && !pad_pkts)
        return 0;
    const bool wb = out->hw_config.rate == SCO_RATE_WB;
    if (!out->sco_tx) {
        out->sco_tx = mindone_sco_tx_create(wb);
        if (!out->sco_tx)
            return -ENOMEM;
    }
    uint8_t pkts[6 * MINDONE_SCO_TX_PACKET_BYTES];
    size_t total_bytes = 0;
    if (has_tail) {
        size_t out_bytes = 0;
        rc = mindone_sco_tx_flush_tail(out->sco_tx, pkts, MINDONE_SCO_TX_PACKET_BYTES, &out_bytes);
        if (rc) {
            mindone_sco_tx_reset(out->sco_tx, wb);
            out->sco_staged = 0;
            return rc;
        }
        out->sco_staged = mindone_sco_tx_staged_frames(out->sco_tx);
        total_bytes += out_bytes;
    }
    if (pad_pkts) {
        int16_t silence[MINDONE_SCO_PACKET_CLIENT_FRAMES_48K] = {0};
        for (size_t i = 0; i < pad_pkts; i++) {
            size_t out_bytes = 0;
            rc = mindone_sco_tx_push(out->sco_tx, silence, MINDONE_SCO_PACKET_CLIENT_FRAMES_48K,
                                     1, pkts + total_bytes, sizeof(pkts) - total_bytes, &out_bytes);
            if (rc) {
                mindone_sco_tx_reset(out->sco_tx, wb);
                out->sco_staged = 0;
                return rc;
            }
            total_bytes += out_bytes;
        }
        out->sco_staged = mindone_sco_tx_staged_frames(out->sco_tx);
    }
    if (!total_bytes)
        return 0;
    rc = pcm_transfer_frames(out->pcm, pkts, total_bytes / sizeof(int16_t),
                             sizeof(int16_t), false);
    if (rc) {
        mindone_sco_tx_reset(out->sco_tx, wb);
        out->sco_staged = 0;
    }
    return rc;
}

static int out_aidl_get_position(struct mindone_stream_out *out, uint64_t *frames,
                                 struct timespec *timestamp)
{
    if (!frames || !timestamp)
        return -EINVAL;
    pthread_mutex_lock(&out->lock);
    int rc = out_aidl_position(out, frames, timestamp);
    pthread_mutex_unlock(&out->lock);
    return rc;
}

static int out_aidl_state(struct mindone_stream_out *out, enum mindone_audio_command command)
{
    if ((unsigned int)command > MINDONE_AUDIO_TRANSFER)
        return -EINVAL;
    pthread_mutex_lock(&out->lock);
    int rc = 0;
    if (command == MINDONE_AUDIO_STANDBY) {
        if (!out->standby)
            out_aidl_position(out, &out->aidl_presented, &out->aidl_timestamp);
        rc = do_out_standby(out);
        if (!rc) {
            out->sco_transient_standby = false;
            out->aidl_discarded = out->written_frames >= out->aidl_presented
                                      ? out->written_frames - out->aidl_presented
                                      : 0;
            out->aidl_paused = false;
            out->aidl_hw_paused = false;
        }
    } else if (command == MINDONE_AUDIO_START || command == MINDONE_AUDIO_TRANSFER) {
        pthread_mutex_lock(&out->dev->lock);
        bool reopen = out->reopen_pending;
        bool sco_route = output_device_from_mask(out->device) == OUT_DEVICE_BT_SCO ||
                         out->routed_device == OUT_DEVICE_BT_SCO;
        pthread_mutex_unlock(&out->dev->lock);
        if (reopen && !out->standby) {
            out_aidl_position(out, &out->aidl_presented, &out->aidl_timestamp);
            rc = do_out_standby(out);
        }
        bool opening = out->standby;
        if (!rc && opening) {
            out->aidl_discarded = out->written_frames >= out->aidl_presented
                                      ? out->written_frames - out->aidl_presented
                                      : 0;
            out->aidl_paused = false;
            out->aidl_hw_paused = false;
            rc = start_output_stream(out);
        }
        if (!rc && out->aidl_hw_paused)
            rc = aidl_pcm_ioctl(out->pcm, SNDRV_PCM_IOCTL_PAUSE, (void *)(uintptr_t)0);
        else if (!rc && (opening || out->aidl_paused ||
                         aidl_pcm_state(out->pcm) != PCM_STATE_RUNNING))
            rc = out_aidl_run(out);
        if (!rc && command == MINDONE_AUDIO_TRANSFER)
            rc = out_aidl_align(out);
        if (!rc) {
            out->sco_transient_standby = false;
            out->aidl_paused = false;
            out->aidl_hw_paused = false;
        } else {
            do_out_standby(out);
            if (command == MINDONE_AUDIO_TRANSFER && sco_route &&
                sco_tx_error_is_transient(rc)) {
                out->sco_transient_standby = true;
                rc = 0;
            } else {
                out->sco_transient_standby = false;
            }
        }
    } else if (out->standby || !out->pcm) {
        if (out->sco_transient_standby) {
            if (command == MINDONE_AUDIO_PAUSE) {
                out->aidl_discarded = out->written_frames >= out->aidl_presented
                                          ? out->written_frames - out->aidl_presented
                                          : 0;
                out->aidl_paused = true;
                out->aidl_hw_paused = false;
                rc = 0;
            } else if (command == MINDONE_AUDIO_FLUSH) {
                if (out->sco_tx)
                    mindone_sco_tx_reset(out->sco_tx, out->hw_config.rate == SCO_RATE_WB);
                out->sco_staged = 0;
                out->aidl_discarded = out->written_frames >= out->aidl_presented
                                          ? out->written_frames - out->aidl_presented
                                          : 0;
                out->aidl_paused = false;
                out->aidl_hw_paused = false;
                rc = 0;
            } else {
                rc = 0;
            }
        } else {
            rc = -ENODEV;
        }
    } else if (command == MINDONE_AUDIO_PAUSE || command == MINDONE_AUDIO_FLUSH) {
        uint64_t frames;
        struct timespec timestamp;
        rc = out_aidl_position(out, &frames, &timestamp);
        if (!rc && command == MINDONE_AUDIO_PAUSE) {
            rc = aidl_pcm_ioctl(out->pcm, SNDRV_PCM_IOCTL_PAUSE, (void *)(uintptr_t)1);
            if (!rc) {
                out->aidl_hw_paused = true;
            } else if (rc == -EINVAL || rc == -ENOTTY || rc == -ENOSYS ||
                       rc == -EOPNOTSUPP) {
                rc = pcm_stop(out->pcm);
                if (!rc) {
                    out->aidl_discarded = out->written_frames - out->aidl_presented;
                    if (out->sco_tx)
                        mindone_sco_tx_reset(out->sco_tx, out->hw_config.rate == SCO_RATE_WB);
                    out->sco_staged = 0;
                }
            }
            if (!rc)
                out->aidl_paused = true;
        } else if (!rc) {
            rc = pcm_stop(out->pcm);
            if (!rc) {
                out->aidl_discarded = out->written_frames - out->aidl_presented;
                if (out->sco_tx)
                    mindone_sco_tx_reset(out->sco_tx, out->hw_config.rate == SCO_RATE_WB);
                out->sco_staged = 0;
                out->aidl_paused = false;
                out->aidl_hw_paused = false;
                rc = out_aidl_run(out);
            }
        }
    } else {
        bool sco_drain = out->routed_device == OUT_DEVICE_BT_SCO;
        rc = out_aidl_align(out);
        if (!rc)
            rc = out_aidl_tail(out);
        struct timespec begin;
        if (!rc && clock_gettime(CLOCK_MONOTONIC, &begin))
            rc = -errno;
        while (!rc) {
            uint64_t frames;
            struct timespec timestamp;
            rc = out_aidl_position(out, &frames, &timestamp);
            if (rc || frames >= out->written_frames - out->aidl_discarded)
                break;
            if (timestamp.tv_sec - begin.tv_sec >= 2) {
                rc = -ETIMEDOUT;
                break;
            }
            usleep(5000);
        }
        if (rc && sco_drain && sco_tx_error_is_transient(rc)) {
            do_out_standby(out);
            out->sco_transient_standby = true;
            rc = 0;
        }
    }
    pthread_mutex_unlock(&out->lock);
    return rc;
}

static ssize_t out_write(struct mindone_stream_out *out, const void *buffer,
                          size_t bytes)
{
    size_t frames, frame_size;
    int ret;
    enum output_device routed_device;

    pthread_mutex_lock(&out->lock);
    frame_size = out->frame_size;
    if (!frame_size || bytes % frame_size || (!buffer && bytes) ||
        !out->config.channels || out->config.channels > OUT_CHANNEL_COUNT) {
        ret = -EINVAL;
        goto written;
    }
    if (!bytes) {
        ret = 0;
        goto written;
    }
    frames = bytes / frame_size;
    pthread_mutex_lock(&out->dev->lock);
    ret = out->reopen_pending && !out->standby;
    pthread_mutex_unlock(&out->dev->lock);
    if (ret) {
        ret = do_out_standby(out);
        if (ret)
            goto written;
        out->sco_transient_standby = false;
    }

    if (out->standby && !out->sco_transient_standby) {
        ret = start_output_stream(out);
        if (ret != 0)
            goto written;
    }

    pthread_mutex_lock(&out->dev->lock);
    routed_device = (out->standby && out->sco_transient_standby)
                        ? OUT_DEVICE_BT_SCO
                        : out->routed_device;
    pthread_mutex_unlock(&out->dev->lock);

    ssize_t written_bytes = (ret == 0) ? (ssize_t)bytes : (ssize_t)ret;
    const bool need_volume =
        out->volume_left != 1.0f || out->volume_right != 1.0f ||
        out->vol_applied_left != 1.0f || out->vol_applied_right != 1.0f;
    if (routed_device == OUT_DEVICE_SPEAKER || need_volume) {
        int16_t stack_buf[256 * OUT_CHANNEL_COUNT];
        int16_t *work_buf = out->dsp_buf ? out->dsp_buf : stack_buf;
        const size_t cap_frames = out->dsp_buf ? out->dsp_frames : 256;
        const unsigned char *src = (const unsigned char *)buffer;
        size_t done = 0;
        ret = 0;
        while (done < frames) {
            size_t chunk = frames - done;
            if (chunk > cap_frames)
                chunk = cap_frames;
            const size_t chunk_bytes = chunk * frame_size;
            memcpy(work_buf, src + done * frame_size, chunk_bytes);
            if (need_volume)
                output_volume_process(out, work_buf, chunk);
            if (routed_device == OUT_DEVICE_SPEAKER)
                speaker_dsp_process(out, work_buf, chunk);
            if (routed_device == OUT_DEVICE_BT_SCO)
                ret = sco_out_write_encoded(out, work_buf, chunk);
            else
                ret = pcm_write_recovering(out, work_buf, chunk_bytes);
            if (ret != 0)
                break;
            out->written_frames += chunk;
            done += chunk;
        }
        written_bytes = (ret == 0) ? (ssize_t)bytes
                                   : (done > 0 ? (ssize_t)(done * frame_size) : (ssize_t)ret);
    } else if (routed_device == OUT_DEVICE_BT_SCO) {
        ret = sco_out_write_encoded(out, buffer, frames);
        if (ret == 0)
            out->written_frames += frames;
        written_bytes = (ret == 0) ? (ssize_t)bytes : (ssize_t)ret;
    } else {
        ret = pcm_write_recovering(out, buffer, bytes);
        if (ret == 0)
            out->written_frames += frames;
        written_bytes = (ret == 0) ? (ssize_t)bytes : (ssize_t)ret;
    }
    pthread_mutex_unlock(&out->lock);
    return written_bytes;
written:
    pthread_mutex_unlock(&out->lock);
    return (ret == 0) ? (ssize_t)bytes : ret;
}


static uint32_t in_get_sample_rate(const struct mindone_stream_in *in)
{
    return in->config.rate;
}

static size_t in_get_buffer_size(const struct mindone_stream_in *in)
{
    return in->config.period_size * in->config.period_count *
           in->frame_size;
}

static int in_pcm_delay_frames(struct pcm *pcm, uint64_t *queued)
{
    snd_pcm_sframes_t delay = 0;
    int rc = aidl_pcm_ioctl(pcm, SNDRV_PCM_IOCTL_DELAY, &delay);
    if (rc)
        return rc;
    *queued = delay > 0 ? (uint64_t)delay : 0;
    return 0;
}

static int in_capture_position_locked(struct mindone_stream_in *in,
                                      int64_t *frames, int64_t *time_ns)
{
    if (in->standby || !in->pcm) {
        if (in->aidl_time_ns <= 0)
            return -ENODATA;
        *frames = in->aidl_captured;
        *time_ns = in->aidl_time_ns;
        return 0;
    }

    struct timespec ts = {0};
    if (clock_gettime(CLOCK_MONOTONIC, &ts))
        return -errno;

    uint64_t queued = 0;
    if (in->routed_device == IN_DEVICE_BT_SCO) {
        queued = in->sco_rx ? (uint64_t)mindone_sco_rx_available(in->sco_rx) : 0;
    } else if (in->hw_config.rate > 0) {
        uint64_t hw_queued = 0;
        if (in_pcm_delay_frames(in->pcm, &hw_queued) == 0)
            queued = (hw_queued * in->config.rate) / in->hw_config.rate;
    }

    uint64_t total = in->read_frames + queued;
    int64_t captured = total > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)total;
    if (captured > in->aidl_captured)
        in->aidl_captured = captured;

    int64_t now_ns = (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
    if (now_ns <= 0)
        now_ns = 1;
    if (now_ns < in->aidl_time_ns)
        now_ns = in->aidl_time_ns;
    in->aidl_time_ns = now_ns;

    *frames = in->aidl_captured;
    *time_ns = in->aidl_time_ns;
    return 0;
}

static int do_in_standby(struct mindone_stream_in *in)
{
    struct mindone_audio_device *adev = in->dev;

    if (in->standby)
        return 0;

    if (in->pcm) {
        if (in->read_frames > 0) {
            int64_t snap_frames = 0;
            int64_t snap_time_ns = 0;
            (void)in_capture_position_locked(in, &snap_frames, &snap_time_ns);
        }
        pcm_close(in->pcm);
        in->pcm = NULL;
    }

    pthread_mutex_lock(&adev->lock);
    teardown_input_route(adev, in->routed_device);
    if (adev->active_in == in)
        adev->active_in = NULL;
    in->routed_device = IN_DEVICE_NONE;
    in->standby = true;
    pthread_mutex_unlock(&adev->lock);
    if (in->sco_rx)
        mindone_sco_rx_reset(in->sco_rx, in->hw_config.rate == SCO_RATE_WB);
    if (in->mic_dsp)
        mindone_mic_dsp_reset(in->mic_dsp);
    return 0;
}

static int in_standby(struct mindone_stream_in *in)
{
    int ret;

    pthread_mutex_lock(&in->lock);
    ret = do_in_standby(in);
    pthread_mutex_unlock(&in->lock);
    return ret;
}

static int in_aidl_start(struct mindone_stream_in *in);

static void in_refresh_mic_dsp(struct mindone_stream_in *in, enum input_device dev)
{
    if (!in || !in->mic_dsp)
        return;
    if (dev != IN_DEVICE_MAIN_MIC && dev != IN_DEVICE_BACK_MIC)
        return;
    enum mindone_mic_dsp_mode dsp_mode = mindone_mic_dsp_select_mode(
        in->input_source, in->fast_input, mindone_mic_dsp_read_override_prop());
    mindone_mic_dsp_configure(in->mic_dsp, dsp_mode, dev == IN_DEVICE_BACK_MIC);
}

static int in_set_route(struct mindone_stream_in *in, audio_devices_t new_mask)
{
    struct mindone_audio_device *adev = in->dev;
    bool restart = false;

    pthread_mutex_lock(&in->lock);
    pthread_mutex_lock(&adev->lock);
    in->device = new_mask;
    if (!in->standby) {
        enum input_device new_dev = input_device_from_mask(new_mask);
        if (new_dev == IN_DEVICE_BACK_MIC && in->client_channels == 2)
            new_dev = IN_DEVICE_MAIN_MIC;
        bool prev_dmic = (in->routed_device == IN_DEVICE_MAIN_MIC ||
                          in->routed_device == IN_DEVICE_BACK_MIC);
        bool next_dmic = (new_dev == IN_DEVICE_MAIN_MIC ||
                          new_dev == IN_DEVICE_BACK_MIC);

        restart = input_pcm_device(new_dev) != input_pcm_device(in->routed_device) ||
                  (prev_dmic && new_dev == IN_DEVICE_HEADSET_MIC) ||
                  (in->routed_device == IN_DEVICE_HEADSET_MIC && next_dmic);
        if (!restart) {
            apply_input_route(adev, in->routed_device, new_dev);
            in->routed_device = new_dev;
            in_refresh_mic_dsp(in, new_dev);
        }
    }
    pthread_mutex_unlock(&adev->lock);
    if (restart)
        do_in_standby(in);
    pthread_mutex_unlock(&in->lock);
    return 0;
}

static void apply_input_pga_gain(struct mindone_audio_device *adev, float gain)
{
    struct mixer_ctl *ctl;
    int min, max, value;
    unsigned int i, num_values;

    if (!adev->mixer)
        return;

    ctl = mixer_get_ctl_by_name(adev->mixer, "PGA Volume");
    if (!ctl)
        return;

    if (gain < 0.0f) gain = 0.0f;
    if (gain > 1.0f) gain = 1.0f;

    min = mixer_ctl_get_range_min(ctl);
    max = mixer_ctl_get_range_max(ctl);
    value = min + (int)lroundf(gain * (float)(max - min));

    num_values = mixer_ctl_get_num_values(ctl);
    for (i = 0; i < num_values; i++)
        mixer_ctl_set_value(ctl, (int)i, value);
}

static int in_set_gain(struct mindone_stream_in *in, float gain)
{
    struct mindone_audio_device *adev = in->dev;

    pthread_mutex_lock(&in->lock);
    pthread_mutex_lock(&adev->lock);
    in->has_pending_gain = true;
    in->pending_gain = gain;
    if (in->routed_device == IN_DEVICE_HEADSET_MIC)
        apply_input_pga_gain(adev, gain);
    pthread_mutex_unlock(&adev->lock);
    pthread_mutex_unlock(&in->lock);
    return 0;
}

static int start_input_stream(struct mindone_stream_in *in)
{
    struct mindone_audio_device *adev = in->dev;
    enum input_device new_dev;
    int pcm_dev;

    pthread_mutex_lock(&adev->lock);
    new_dev = input_device_from_mask(in->device);
    if (new_dev == IN_DEVICE_BACK_MIC && in->client_channels == 2)
        new_dev = IN_DEVICE_MAIN_MIC;
    pcm_dev = input_pcm_device(new_dev);
    if (new_dev == IN_DEVICE_BT_SCO) {
        sco_pcm_config(adev, &in->hw_config, true);
        bt_sco_configure(adev);
    } else {
        in->hw_config = in->config;
        if (new_dev == IN_DEVICE_VOICE_CALL)
            in->hw_config.channels = 1;
    }
    in->reopen_pending = false;
    if (new_dev != IN_DEVICE_BT_SCO)
        apply_input_route(adev, IN_DEVICE_NONE, new_dev);
    pthread_mutex_unlock(&adev->lock);

    const bool try_s32 =
        (new_dev == IN_DEVICE_MAIN_MIC || new_dev == IN_DEVICE_BACK_MIC) &&
        pcm_dev == PCM_DEVICE_CAPTURE_MAIN &&
        in->hw_config.channels == IN_CHANNEL_COUNT &&
        (size_t)in->hw_config.period_size * in->hw_config.channels *
            sizeof(int32_t) * in->hw_config.period_count <= IN_DMIC_S32_MAX_BYTES;

    if (try_s32) {
        in->hw_config.format = PCM_FORMAT_S32_LE;
        in->pcm = pcm_open(PCM_CARD, pcm_dev, PCM_IN | PCM_MONOTONIC, &in->hw_config);
        if (!in->pcm || !pcm_is_ready(in->pcm)) {
            ALOGW("%s: pcm_open(device=%d, S32_LE) failed (%s), falling back to S16_LE",
                  __func__, pcm_dev, in->pcm ? pcm_get_error(in->pcm) : "unknown");
            if (in->pcm) {
                pcm_close(in->pcm);
                in->pcm = NULL;
            }
            in->hw_config.format = PCM_FORMAT_S16_LE;
            in->pcm = pcm_open(PCM_CARD, pcm_dev, PCM_IN | PCM_MONOTONIC, &in->hw_config);
        }
    } else {
        in->pcm = pcm_open(PCM_CARD, pcm_dev, PCM_IN | PCM_MONOTONIC, &in->hw_config);
    }
    if (!in->pcm || !pcm_is_ready(in->pcm)) {
        ALOGE("%s: pcm_open(device=%d) failed: %s", __func__,
              pcm_dev, in->pcm ? pcm_get_error(in->pcm) : "unknown");
        if (in->pcm) {
            pcm_close(in->pcm);
            in->pcm = NULL;
        }
        if (new_dev != IN_DEVICE_BT_SCO) {
            pthread_mutex_lock(&adev->lock);
            teardown_input_route(adev, new_dev);
            pthread_mutex_unlock(&adev->lock);
        }
        return -ENODEV;
    }

    in->hw_config = *pcm_get_config(in->pcm);
    pthread_mutex_lock(&adev->lock);
    enum input_device cur_dev = input_device_from_mask(in->device);
    if (cur_dev == IN_DEVICE_BACK_MIC && in->client_channels == 2)
        cur_dev = IN_DEVICE_MAIN_MIC;
    if (new_dev != cur_dev ||
        (new_dev == IN_DEVICE_BT_SCO && in->hw_config.rate != sco_rate(adev))) {
        if (new_dev != IN_DEVICE_BT_SCO)
            teardown_input_route(adev, new_dev);
        pthread_mutex_unlock(&adev->lock);
        pcm_close(in->pcm);
        in->pcm = NULL;
        return -EAGAIN;
    }
    if (new_dev == IN_DEVICE_BT_SCO) {
        const bool wb = adev->bt_wb;
        if (!in->sco_rx) {
            in->sco_rx = mindone_sco_rx_create(wb);
            if (!in->sco_rx) {
                pthread_mutex_unlock(&adev->lock);
                pcm_close(in->pcm);
                in->pcm = NULL;
                return -ENOMEM;
            }
        } else {
            mindone_sco_rx_reset(in->sco_rx, wb);
        }
        apply_input_route(adev, IN_DEVICE_NONE, new_dev);
    }
    adev->active_in = in;
    in->routed_device = new_dev;
    if (in->has_pending_gain && in->routed_device == IN_DEVICE_HEADSET_MIC)
        apply_input_pga_gain(adev, in->pending_gain);
    in->capture_settle_done = 0;
    in->standby = false;
    if (in->mic_dsp && (new_dev == IN_DEVICE_MAIN_MIC || new_dev == IN_DEVICE_BACK_MIC)) {
        in_refresh_mic_dsp(in, new_dev);
        mindone_mic_dsp_reset(in->mic_dsp);
    }
    pthread_mutex_unlock(&adev->lock);
    return 0;
}

static int in_aidl_start(struct mindone_stream_in *in)
{
    pthread_mutex_lock(&in->lock);
    int rc = 0;
    if (in->standby)
        rc = start_input_stream(in);
    if (!rc && aidl_pcm_state(in->pcm) != PCM_STATE_RUNNING)
        rc = pcm_prepare(in->pcm);
    if (!rc && aidl_pcm_state(in->pcm) != PCM_STATE_RUNNING)
        rc = pcm_start(in->pcm);
    if (rc)
        do_in_standby(in);
    pthread_mutex_unlock(&in->lock);
    return rc;
}

static void apply_dmic_anti_pop(struct mindone_stream_in *in,
                                enum input_device routed_device,
                                void *raw, size_t frames, size_t ch, bool is_s32)
{
    const size_t total = IN_DMIC_MUTE_FRAMES + IN_DMIC_RAMP_FRAMES;

    if (routed_device != IN_DEVICE_MAIN_MIC && routed_device != IN_DEVICE_BACK_MIC)
        return;
    if (in->capture_settle_done >= total)
        return;

    if (is_s32) {
        int32_t *dst = (int32_t *)raw;
        for (size_t i = 0; i < frames && in->capture_settle_done < total; i++) {
            const size_t pos = in->capture_settle_done++;
            if (pos < IN_DMIC_MUTE_FRAMES) {
                for (size_t c = 0; c < ch; c++)
                    dst[i * ch + c] = 0;
            } else {
                const int64_t step = (int64_t)(pos - IN_DMIC_MUTE_FRAMES);
                for (size_t c = 0; c < ch; c++)
                    dst[i * ch + c] = (int32_t)(((int64_t)dst[i * ch + c] * step) /
                                                (int64_t)IN_DMIC_RAMP_FRAMES);
            }
        }
        return;
    }

    int16_t *dst = (int16_t *)raw;
    for (size_t i = 0; i < frames && in->capture_settle_done < total; i++) {
        const size_t pos = in->capture_settle_done++;
        if (pos < IN_DMIC_MUTE_FRAMES) {
            for (size_t c = 0; c < ch; c++)
                dst[i * ch + c] = 0;
        } else {
            const int32_t step = (int32_t)(pos - IN_DMIC_MUTE_FRAMES);
            for (size_t c = 0; c < ch; c++)
                dst[i * ch + c] = (int16_t)(((int32_t)dst[i * ch + c] * step) /
                                            (int32_t)IN_DMIC_RAMP_FRAMES);
        }
    }
}

static ssize_t in_read(struct mindone_stream_in *in, void *buffer, size_t bytes)
{
    ssize_t result = (ssize_t)bytes;
    int ret;
    enum input_device routed_device = IN_DEVICE_NONE;

    pthread_mutex_lock(&in->lock);
    const size_t frame_size = in->frame_size;
    if (!frame_size || bytes > (size_t)SSIZE_MAX || bytes % frame_size || (!buffer && bytes)) {
        result = -EINVAL;
        goto done;
    }
    if (!bytes)
        goto done;
    if (bytes / frame_size > SIZE_MAX / (IN_CHANNEL_COUNT * sizeof(int16_t))) {
        result = -EINVAL;
        goto done;
    }
    pthread_mutex_lock(&in->dev->lock);
    ret = in->reopen_pending && !in->standby;
    pthread_mutex_unlock(&in->dev->lock);
    if (ret) {
        ret = do_in_standby(in);
        if (ret) {
            result = ret < 0 ? ret : -EIO;
            goto done;
        }
    }

    if (in->standby) {
        ret = start_input_stream(in);
        if (ret != 0) {
            result = ret < 0 ? ret : -EIO;
            goto done;
        }
    }

    pthread_mutex_lock(&in->dev->lock);
    routed_device = in->routed_device;
    pthread_mutex_unlock(&in->dev->lock);

    const size_t client_ch = in->client_channels ? in->client_channels : 1;
    const size_t frames = bytes / frame_size;

    if (routed_device == IN_DEVICE_BT_SCO) {
        if (in->hw_config.rate != SCO_RATE_NB && in->hw_config.rate != SCO_RATE_WB) {
            result = -EINVAL;
            goto done;
        }
        if (!in->sco_rx) {
            in->sco_rx = mindone_sco_rx_create(in->hw_config.rate == SCO_RATE_WB);
            if (!in->sco_rx) {
                result = -ENOMEM;
                goto done;
            }
        }
        int16_t *dst = (int16_t *)buffer;
        size_t done_frames = 0;
        unsigned int stall_reads = 0;
        while (done_frames < frames) {
            size_t avail = mindone_sco_rx_available(in->sco_rx);
            if (avail > 0) {
                size_t want = frames - done_frames;
                if (want > avail)
                    want = avail;
                size_t got = mindone_sco_rx_pop(in->sco_rx, dst + done_frames * client_ch,
                                                want, (uint32_t)client_ch);
                if (!got) {
                    result = -EIO;
                    goto done;
                }
                done_frames += got;
                stall_reads = 0;
                continue;
            }
            if (stall_reads >= 4) {
                result = -EIO;
                goto done;
            }
            uint8_t raw[MINDONE_SCO_RX_READ_BYTES];
            struct timespec t0 = {0}, t1 = {0};
            bool have_t0 = clock_gettime(CLOCK_MONOTONIC, &t0) == 0;
            memset(raw, 0, sizeof(raw));
            ret = pcm_transfer_frames(in->pcm, raw, MINDONE_SCO_RX_READ_ALSA_FRAMES,
                                      sizeof(int16_t), true);
            if (ret != 0) {
                bool transient = ret == -EIO || ret == -ETIME || ret == -ETIMEDOUT ||
                                 ret == -EPIPE;
#ifdef ESTRPIPE
                transient = transient || ret == -ESTRPIPE;
#endif
                if (transient) {
                    do_in_standby(in);
                    memset(dst + done_frames * client_ch, 0,
                           (frames - done_frames) * client_ch * sizeof(int16_t));
                    uint32_t rate = in->config.rate ? in->config.rate : IN_SAMPLING_RATE;
                    uint64_t target_ns =
                        ((uint64_t)(frames - done_frames) * 1000000000ULL) / rate;
                    if (target_ns > 50000000ULL)
                        target_ns = 50000000ULL;
                    uint64_t elapsed_ns = 0;
                    if (have_t0 && clock_gettime(CLOCK_MONOTONIC, &t1) == 0) {
                        int64_t ds = (int64_t)t1.tv_sec - (int64_t)t0.tv_sec;
                        int64_t dns = (int64_t)t1.tv_nsec - (int64_t)t0.tv_nsec;
                        int64_t total = ds * 1000000000LL + dns;
                        if (total > 0)
                            elapsed_ns = (uint64_t)total;
                    }
                    if (target_ns > elapsed_ns) {
                        uint64_t rem_ns = target_ns - elapsed_ns;
                        struct timespec ts = {
                            .tv_sec = (time_t)(rem_ns / 1000000000ULL),
                            .tv_nsec = (long)(rem_ns % 1000000000ULL),
                        };
                        nanosleep(&ts, NULL);
                    }
                    done_frames = frames;
                    break;
                }
                result = ret < 0 ? ret : -EIO;
                goto done;
            }
            ret = mindone_sco_rx_push(in->sco_rx, raw, sizeof(raw));
            if (ret != 0) {
                result = ret;
                goto done;
            }
            stall_reads++;
        }
        in->read_frames += frames;
        if (in->standby) {
            int64_t captured = in->read_frames > (uint64_t)INT64_MAX
                                   ? INT64_MAX
                                   : (int64_t)in->read_frames;
            if (captured > in->aidl_captured)
                in->aidl_captured = captured;
            struct timespec ts = {0};
            if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
                int64_t now_ns = (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
                if (now_ns <= 0)
                    now_ns = 1;
                if (now_ns > in->aidl_time_ns)
                    in->aidl_time_ns = now_ns;
            }
        }
        goto done;
    }

    if (routed_device == IN_DEVICE_VOICE_CALL || in->config.channels == 1) {
        if (client_ch == 1) {
            ret = pcm_transfer_frames(in->pcm, buffer, frames, sizeof(int16_t), true);
            if (ret == 0)
                in->read_frames += frames;
            else
                result = ret < 0 ? ret : -EIO;
            goto done;
        }
        if (in->downmix_frames < frames) {
            int16_t *nb = (int16_t *)realloc(in->downmix_buf,
                                             frames * IN_CHANNEL_COUNT * sizeof(int16_t));
            if (!nb) {
                result = -ENOMEM;
                goto done;
            }
            in->downmix_buf = nb;
            in->downmix_frames = frames;
        }
        ret = pcm_transfer_frames(in->pcm, in->downmix_buf, frames, sizeof(int16_t), true);
        if (ret != 0) {
            result = ret < 0 ? ret : -EIO;
            goto done;
        }
        int16_t *dst = (int16_t *)buffer;
        for (size_t i = 0; i < frames; i++) {
            const int16_t sample = in->downmix_buf[i];
            dst[i * 2] = sample;
            dst[i * 2 + 1] = sample;
        }
        in->read_frames += frames;
        goto done;
    }

    const bool apply_dmic_gain =
        routed_device == IN_DEVICE_MAIN_MIC || routed_device == IN_DEVICE_BACK_MIC;
    const bool hw_is_s32 = in->hw_config.format == PCM_FORMAT_S32_LE;

    if (apply_dmic_gain) {
        int16_t *dst = (int16_t *)buffer;
        const size_t hw_ch = in->hw_config.channels;
        if (hw_ch != IN_CHANNEL_COUNT) {
            result = -EINVAL;
            goto done;
        }
        if (hw_is_s32) {
            if (frames > SIZE_MAX / (hw_ch * sizeof(int32_t))) {
                result = -ENOMEM;
                goto done;
            }
            if (in->capture_s32_frames < frames) {
                int32_t *nb = (int32_t *)realloc(in->capture_s32_buf,
                                                 frames * hw_ch * sizeof(int32_t));
                if (!nb) {
                    result = -ENOMEM;
                    goto done;
                }
                in->capture_s32_buf = nb;
                in->capture_s32_frames = frames;
            }
            ret = pcm_transfer_frames(in->pcm, in->capture_s32_buf, frames,
                                      hw_ch * sizeof(int32_t), true);
            if (ret != 0) {
                result = ret < 0 ? ret : -EIO;
                goto done;
            }
            apply_dmic_anti_pop(in, routed_device, in->capture_s32_buf, frames, hw_ch, true);
            if (in->mic_dsp) {
                mindone_mic_dsp_process_s32(in->mic_dsp, in->capture_s32_buf, dst, frames);
            } else if (client_ch == 2) {
                for (size_t i = 0; i < frames * 2; i++) {
                    const int64_t sc = (int64_t)in->capture_s32_buf[i] * IN_DIGITAL_GAIN_Q8;
                    int64_t v = (sc >= 0 ? (sc + (1LL << 23)) : (sc - (1LL << 23))) / (1LL << 24);
                    if (v > 32767)
                        v = 32767;
                    else if (v < -32768)
                        v = -32768;
                    dst[i] = (int16_t)v;
                }
            } else {
                for (size_t i = 0; i < frames; i++) {
                    const int64_t avg = ((int64_t)in->capture_s32_buf[i * 2] +
                                         (int64_t)in->capture_s32_buf[i * 2 + 1]) / 2;
                    const int64_t sc = avg * IN_DIGITAL_GAIN_Q8;
                    int64_t v = (sc >= 0 ? (sc + (1LL << 23)) : (sc - (1LL << 23))) / (1LL << 24);
                    if (v > 32767)
                        v = 32767;
                    else if (v < -32768)
                        v = -32768;
                    dst[i] = (int16_t)v;
                }
            }
        } else {
            if (frames > SIZE_MAX / (hw_ch * sizeof(int16_t))) {
                result = -ENOMEM;
                goto done;
            }
            if (in->downmix_frames < frames) {
                int16_t *nb = (int16_t *)realloc(in->downmix_buf,
                                                 frames * hw_ch * sizeof(int16_t));
                if (!nb) {
                    result = -ENOMEM;
                    goto done;
                }
                in->downmix_buf = nb;
                in->downmix_frames = frames;
            }
            ret = pcm_transfer_frames(in->pcm, in->downmix_buf, frames,
                                      hw_ch * sizeof(int16_t), true);
            if (ret != 0) {
                result = ret < 0 ? ret : -EIO;
                goto done;
            }
            apply_dmic_anti_pop(in, routed_device, in->downmix_buf, frames, hw_ch, false);
            if (in->mic_dsp) {
                mindone_mic_dsp_process(in->mic_dsp, in->downmix_buf, dst, frames);
            } else if (client_ch == 2) {
                for (size_t i = 0; i < frames * 2; i++) {
                    int32_t v = ((int32_t)in->downmix_buf[i] * IN_DIGITAL_GAIN_Q8) >> 8;
                    if (v > 32767)
                        v = 32767;
                    else if (v < -32768)
                        v = -32768;
                    dst[i] = (int16_t)v;
                }
            } else {
                for (size_t i = 0; i < frames; i++) {
                    const int32_t l = in->downmix_buf[i * 2];
                    const int32_t r = in->downmix_buf[i * 2 + 1];
                    int32_t v = (((l + r) / 2) * IN_DIGITAL_GAIN_Q8) >> 8;
                    if (v > 32767)
                        v = 32767;
                    else if (v < -32768)
                        v = -32768;
                    dst[i] = (int16_t)v;
                }
            }
        }
        in->read_frames += frames;
        goto done;
    }

    if (client_ch == 2) {
        ret = pcm_transfer_frames(in->pcm, buffer, frames,
                                  in->config.channels * sizeof(int16_t), true);
        if (ret != 0) {
            result = ret < 0 ? ret : -EIO;
            goto done;
        }
        in->read_frames += frames;
        goto done;
    }

    {
        const size_t need = frames * in->config.channels;
        int16_t *dst = (int16_t *)buffer;
        size_t i;

        if (in->downmix_frames < frames) {
            int16_t *nb = (int16_t *)realloc(in->downmix_buf, need * sizeof(int16_t));
            if (!nb) {
                result = -ENOMEM;
                goto done;
            }
            in->downmix_buf = nb;
            in->downmix_frames = frames;
        }

        ret = pcm_transfer_frames(in->pcm, in->downmix_buf, frames,
                                  in->config.channels * sizeof(int16_t), true);
        if (ret != 0) {
            result = ret < 0 ? ret : -EIO;
            goto done;
        }

        for (i = 0; i < frames; i++) {
            const int32_t l = in->downmix_buf[i * in->config.channels];
            const int32_t r = in->downmix_buf[i * in->config.channels + 1];
            int32_t v = (l + r) / 2;
            if (v > 32767)
                v = 32767;
            else if (v < -32768)
                v = -32768;
            dst[i] = (int16_t)v;
        }
        in->read_frames += frames;
    }

done:
    if (result > 0 && routed_device != IN_DEVICE_VOICE_CALL) {
        pthread_mutex_lock(&in->dev->lock);
        bool muted = in->dev->mic_mute;
        pthread_mutex_unlock(&in->dev->lock);
        if (muted)
            memset(buffer, 0, (size_t)result);
    }
    pthread_mutex_unlock(&in->lock);
    return result;
}

static int in_get_capture_position(struct mindone_stream_in *stream,
                                    int64_t *frames, int64_t *time)
{
    if (!stream || !frames || !time)
        return -EINVAL;
    pthread_mutex_lock(&stream->lock);
    int rc = in_capture_position_locked(stream, frames, time);
    pthread_mutex_unlock(&stream->lock);
    return rc;
}

static int open_output_stream(struct mindone_audio_device *adev,
                                    audio_io_handle_t handle,
                                    audio_devices_t devices,
                                    audio_output_flags_t flags,
                                    struct audio_config *config,
                                    struct mindone_stream_out **stream_out)
{
    struct mindone_stream_out *out;
    int rc;

    if (!stream_out)
        return -EINVAL;
    *stream_out = NULL;
    if (!adev || !config)
        return -EINVAL;
    if (flags & AUDIO_OUTPUT_FLAG_MMAP_NOIRQ)
        return -ENOSYS;

    out = (struct mindone_stream_out *)calloc(1, sizeof(*out));
    if (!out)
        return -ENOMEM;
    out->io_handle = handle;

    if (flags & AUDIO_OUTPUT_FLAG_DEEP_BUFFER) {
        out->pcm_device = PCM_DEVICE_DEEP_BUFFER;
    } else if (flags & AUDIO_OUTPUT_FLAG_FAST) {
        out->pcm_device = PCM_DEVICE_FAST;
    } else {
        out->pcm_device = PCM_DEVICE_PRIMARY;
    }

    out->config.channels = OUT_CHANNEL_COUNT;
    out->config.rate = OUT_SAMPLING_RATE;
    out->config.format = PCM_FORMAT_S16_LE;
    switch (out->pcm_device) {
    case PCM_DEVICE_DEEP_BUFFER:
        out->config.period_size = OUT_DEEP_PERIOD_SIZE;
        out->config.period_count = OUT_DEEP_PERIOD_COUNT;
        break;
    case PCM_DEVICE_FAST:
        out->config.period_size = OUT_FAST_PERIOD_SIZE;
        out->config.period_count = OUT_FAST_PERIOD_COUNT;
        break;
    default:
        out->config.period_size = OUT_PERIOD_SIZE;
        out->config.period_count = OUT_PERIOD_COUNT;
        break;
    }

    out->frame_size = OUT_CHANNEL_COUNT * sizeof(int16_t);
    {
        const size_t init_frames = (size_t)out->config.period_size * out->config.period_count;
        out->dsp_buf = malloc(init_frames * out->frame_size);
        if (out->dsp_buf)
            out->dsp_frames = init_frames;
    }

    out->dev = adev;
    out->flags = flags;
    out->device = devices;
    out->standby = true;
    out->routed_device = OUT_DEVICE_NONE;
    out->crossbar_on = false;
    out->hw_config = out->config;
    out->lim_gain = 1.0f;
    out->volume_left = 1.0f;
    out->volume_right = 1.0f;
    out->vol_applied_left = 1.0f;
    out->vol_applied_right = 1.0f;
    rc = pthread_mutex_init(&out->lock, NULL);
    if (rc) {
        free(out->dsp_buf);
        free(out);
        return -rc;
    }

    config->format = AUDIO_FORMAT_PCM_16_BIT;
    config->channel_mask = AUDIO_CHANNEL_OUT_STEREO;
    config->sample_rate = OUT_SAMPLING_RATE;

    pthread_mutex_lock(&adev->lock);
    struct mindone_stream_out **link = &adev->outs;
    while (*link)
        link = &(*link)->next;
    *link = out;
    pthread_mutex_unlock(&adev->lock);

    *stream_out = out;
    return 0;
}

static void close_output_stream(struct mindone_stream_out *out)
{
    struct mindone_audio_device *adev = out->dev;

    int rc = out_standby(out);
    if (rc) {
        ALOGE("%s: standby failed: %d", __func__, rc);
        pthread_mutex_lock(&out->lock);
        if (out->pcm) {
            pcm_close(out->pcm);
            out->pcm = NULL;
        }
        pthread_mutex_lock(&adev->lock);
        bool shared_crossbar = false;
        for (const struct mindone_stream_out *other = adev->outs; other; other = other->next) {
            if (other != out && other->crossbar_on && other->pcm_device == out->pcm_device)
                shared_crossbar = true;
        }
        if (shared_crossbar)
            out->crossbar_on = false;
        else
            teardown_dl_crossbar(adev, out);
        if (adev->active_out == out)
            adev->active_out = NULL;
        out->standby = true;
        out->routed_device = OUT_DEVICE_NONE;
        out->reopen_pending = false;
        pthread_mutex_unlock(&adev->lock);
        pthread_mutex_unlock(&out->lock);
    }

    pthread_mutex_lock(&adev->lock);
    struct mindone_stream_out **link = &adev->outs;
    while (*link && *link != out)
        link = &(*link)->next;
    if (*link == out) {
        *link = out->next;
        out->next = NULL;
    }
    pthread_mutex_unlock(&adev->lock);

    pthread_mutex_destroy(&out->lock);
    free(out->dsp_buf);
    mindone_sco_tx_destroy(out->sco_tx);
    free(out);
}

static int open_input_stream(struct mindone_audio_device *adev, audio_io_handle_t handle,
                             audio_devices_t devices, audio_input_flags_t flags,
                             struct audio_config *config, struct mindone_stream_in **stream_in)
{
    struct mindone_stream_in *in;

    if (!stream_in)
        return -EINVAL;
    *stream_in = NULL;
    if (!adev || !config)
        return -EINVAL;
    if (flags & AUDIO_INPUT_FLAG_MMAP_NOIRQ)
        return -ENOSYS;

    unsigned int client_channels;
    if (config->channel_mask == AUDIO_CHANNEL_IN_STEREO) {
        client_channels = 2;
    } else if (config->channel_mask == AUDIO_CHANNEL_IN_MONO ||
               config->channel_mask == AUDIO_CHANNEL_NONE) {
        client_channels = 1;
    } else {
        return -EINVAL;
    }

    in = (struct mindone_stream_in *)calloc(1, sizeof(*in));
    if (!in)
        return -ENOMEM;
    in->io_handle = handle;

    in->config.channels = IN_CHANNEL_COUNT;
    in->config.rate = IN_SAMPLING_RATE;
    if (flags & AUDIO_INPUT_FLAG_FAST) {
        in->config.period_size = IN_FAST_PERIOD_SIZE;
        in->config.period_count = IN_FAST_PERIOD_COUNT;
    } else {
        in->config.period_size = IN_PERIOD_SIZE;
        in->config.period_count = IN_PERIOD_COUNT;
    }
    in->config.format = PCM_FORMAT_S16_LE;
    in->hw_config = in->config;

    in->client_channels = client_channels;
    in->frame_size = client_channels * sizeof(int16_t);
    in->fast_input = (flags & AUDIO_INPUT_FLAG_FAST) != 0;
    in->input_source = 0;
    in->mic_dsp = mindone_mic_dsp_create(client_channels, IN_SAMPLING_RATE);
    in->downmix_buf = (int16_t *)calloc(in->config.period_size * IN_CHANNEL_COUNT, sizeof(int16_t));
    if (in->downmix_buf)
        in->downmix_frames = in->config.period_size;
    in->capture_s32_buf =
        (int32_t *)calloc(in->config.period_size * IN_CHANNEL_COUNT, sizeof(int32_t));
    if (in->capture_s32_buf)
        in->capture_s32_frames = in->config.period_size;

    in->dev = adev;
    in->device = devices;
    in->standby = true;
    in->routed_device = IN_DEVICE_NONE;
    in->has_pending_gain = false;
    in->pending_gain = 0.0f;
    pthread_mutex_init(&in->lock, NULL);

    pthread_mutex_lock(&adev->lock);
    if (adev->n_ins == (int)(sizeof(adev->ins) / sizeof(adev->ins[0]))) {
        pthread_mutex_unlock(&adev->lock);
        pthread_mutex_destroy(&in->lock);
        mindone_mic_dsp_destroy(in->mic_dsp);
        free(in->downmix_buf);
        free(in->capture_s32_buf);
        free(in);
        return -ENOMEM;
    }
    adev->ins[adev->n_ins++] = in;
    pthread_mutex_unlock(&adev->lock);

    config->format = AUDIO_FORMAT_PCM_16_BIT;
    config->channel_mask = (client_channels == 2) ? AUDIO_CHANNEL_IN_STEREO
                                                  : AUDIO_CHANNEL_IN_MONO;
    config->sample_rate = IN_SAMPLING_RATE;

    *stream_in = in;
    return 0;
}

static void close_input_stream(struct mindone_stream_in *in)
{
    struct mindone_audio_device *adev = in->dev;

    in_standby(in);
    pthread_mutex_lock(&adev->lock);
    for (int i = 0; i < adev->n_ins; ++i) {
        if (adev->ins[i] == in) {
            adev->ins[i] = adev->ins[--adev->n_ins];
            break;
        }
    }
    pthread_mutex_unlock(&adev->lock);
    pthread_mutex_destroy(&in->lock);
    free(in->downmix_buf);
    free(in->capture_s32_buf);
    mindone_mic_dsp_destroy(in->mic_dsp);
    mindone_sco_rx_destroy(in->sco_rx);
    free(in);
}

static int set_voice_volume(struct mindone_audio_device *adev, float volume)
{
    if (!isfinite(volume) || volume < 0.0f || volume > 1.0f)
        return -EINVAL;
    pthread_mutex_lock(&adev->lock);
    adev->voice_volume = volume;
    if (adev->in_call)
        set_hw_output_volume(adev, adev->voice_out_device, volume);
    pthread_mutex_unlock(&adev->lock);
    return 0;
}

static int set_mode(struct mindone_audio_device *adev, audio_mode_t mode)
{
    bool want_call;

    pthread_mutex_lock(&adev->lock);
    if (mode == adev->mode && (mode != AUDIO_MODE_IN_CALL || adev->in_call)) {
        pthread_mutex_unlock(&adev->lock);
        return 0;
    }
    int rc = 0;

    want_call = (mode == AUDIO_MODE_IN_CALL);

    if (want_call)
        rc = voice_route_enable(adev, voice_output_device(adev));
    else
        rc = voice_route_disable(adev, true);
    if (!rc) {
        adev->mode = mode;
        if (!want_call) {
            adev->voice_patch_handle = AUDIO_PATCH_HANDLE_NONE;
            adev->voice_pending_out_device = OUT_DEVICE_NONE;
        }
    }

    pthread_mutex_unlock(&adev->lock);
    return rc;
}

static int set_mic_mute(struct mindone_audio_device *adev, bool state)
{
    struct mixer_ctl *controls[2];
    int previous[2];
    size_t count = 0;
    int ret = 0;

    pthread_mutex_lock(&adev->lock);
    if (adev->mic_mute == state)
        goto done;
    if (adev->in_call && adev->voice_out_device == OUT_DEVICE_BT_SCO) {
        ret = speech_modem_mute(adev, 0x2f02, state);
        if (ret)
            voice_route_disable(adev, true);
        else
            adev->mic_mute = state;
        goto done;
    }
    if (adev->in_call) {
        if (!adev->mixer) {
            ret = -ENODEV;
            goto done;
        }
        controls[count++] = mixer_get_ctl_by_name(adev->mixer, "PCM_2_PB_CH1 ADDA_UL_CH1");
        controls[count++] = mixer_get_ctl_by_name(adev->mixer, "PCM_2_PB_CH2 ADDA_UL_CH2");
        for (size_t i = 0; i < count; ++i) {
            if (!controls[i]) {
                ret = -ENOSYS;
                goto done;
            }
            previous[i] = mixer_ctl_get_value(controls[i], 0);
            if (previous[i] < 0) {
                ret = previous[i];
                goto done;
            }
        }
        for (size_t i = 0; i < count; ++i) {
            ret = mixer_ctl_set_value(controls[i], 0, !state);
            if (ret) {
                for (size_t j = 0; j <= i; ++j)
                    mixer_ctl_set_value(controls[j], 0, previous[j]);
                goto done;
            }
        }
        audio_route_apply_path(adev->route, state ? "voice-uplink-off" : "voice-uplink");
    }
    adev->mic_mute = state;
done:
    pthread_mutex_unlock(&adev->lock);
    return ret < 0 ? ret : (ret ? -EIO : 0);
}

#if defined(MINDONE_AUDIO_RUST_ROUTES)
static int check_output_patch(const struct mindone_audio_device *adev,
                               unsigned int num_sources,
                               const struct audio_port_config *sources,
                               enum output_device next)
{
    struct mindone_audio_route_state shadow = endpoint_snapshot(adev);
    for (const struct mindone_stream_out *out = adev->outs; out; out = out->next) {
        bool selected = false;
        for (unsigned int j = 0; j < num_sources; j++)
            if (sources[j].type == AUDIO_PORT_TYPE_MIX &&
                sources[j].ext.mix.handle == out->io_handle)
                selected = true;
        if (!selected || out->standby || out->routed_device == OUT_DEVICE_NONE ||
            out->routed_device == next ||
            ((next == OUT_DEVICE_BT_SCO) != (out->routed_device == OUT_DEVICE_BT_SCO)))
            continue;
        struct mindone_audio_route_plan plan;
        int rc = plan_endpoint_transition(&shadow, out->routed_device, next, &plan);
        if (rc)
            return rc;
        shadow = plan.next;
    }
    return 0;
}
#endif

static audio_patch_handle_t alloc_patch_handle(struct mindone_audio_device *adev)
{
    audio_patch_handle_t h = adev->next_patch_handle;

    if (h <= AUDIO_PATCH_HANDLE_NONE)
        h = AUDIO_PATCH_HANDLE_NONE + 1;
    adev->next_patch_handle = (h == INT_MAX) ? (AUDIO_PATCH_HANDLE_NONE + 1) : (h + 1);
    return h;
}

static int create_audio_patch(struct mindone_audio_device *adev,
                                    unsigned int num_sources,
                                    const struct audio_port_config *sources,
                                    unsigned int num_sinks,
                                    const struct audio_port_config *sinks,
                                    audio_patch_handle_t *handle)
{
    audio_patch_handle_t assigned;

    if (!sources || !sinks || num_sources < 1 || num_sinks < 1 || !handle)
        return -EINVAL;

    pthread_mutex_lock(&adev->lock);

    if (sinks[0].type == AUDIO_PORT_TYPE_DEVICE &&
        sinks[0].ext.device.type == AUDIO_DEVICE_OUT_TELEPHONY_TX) {
        assigned = alloc_patch_handle(adev);
        pthread_mutex_unlock(&adev->lock);
        *handle = assigned;
        return 0;
    }

    if (sinks[0].type == AUDIO_PORT_TYPE_DEVICE) {
        if (num_sinks != 1) {
            pthread_mutex_unlock(&adev->lock);
            return -EINVAL;
        }
        audio_devices_t sink_mask = sinks[0].ext.device.type;
        enum output_device d = output_device_from_mask(sink_mask);

        if (sources[0].type == AUDIO_PORT_TYPE_DEVICE &&
            sources[0].ext.device.type == AUDIO_DEVICE_IN_VOICE_CALL) {
            if (num_sources != 1) {
                pthread_mutex_unlock(&adev->lock);
                return -EINVAL;
            }
            if (adev->in_call || adev->mode == AUDIO_MODE_IN_CALL ||
                adev->mode == AUDIO_MODE_RINGTONE) {
                int rc = voice_route_switch(adev, d);
                if (rc) {
                    pthread_mutex_unlock(&adev->lock);
                    return rc;
                }
            }
            adev->voice_pending_out_device = d;
            assigned = alloc_patch_handle(adev);
            adev->voice_patch_handle = assigned;
            pthread_mutex_unlock(&adev->lock);
            *handle = assigned;
            return 0;
        } else {
            unsigned int si;

            for (si = 0; si < num_sources; si++) {
                bool found = false;
                if (sources[si].type == AUDIO_PORT_TYPE_MIX)
                    for (const struct mindone_stream_out *o = adev->outs; o; o = o->next)
                        if (sources[si].ext.mix.handle == o->io_handle) {
                            found = true;
                            break;
                        }
                if (!found) {
                    pthread_mutex_unlock(&adev->lock);
                    return -EINVAL;
                }
            }

#if defined(MINDONE_AUDIO_RUST_ROUTES)
            int planning_rc = check_output_patch(adev, num_sources, sources, d);
            if (planning_rc) {
                pthread_mutex_unlock(&adev->lock);
                return planning_rc;
            }
#endif
            bool primary_selected = false;
            for (struct mindone_stream_out *o = adev->outs; o; o = o->next) {
                bool mine = false;

                for (si = 0; si < num_sources; si++)
                    if (sources[si].type == AUDIO_PORT_TYPE_MIX &&
                        sources[si].ext.mix.handle == o->io_handle)
                        mine = true;
                if (!mine)
                    continue;
                if (o->flags & AUDIO_OUTPUT_FLAG_PRIMARY)
                    primary_selected = true;
                if (!o->standby && o->routed_device != OUT_DEVICE_NONE) {
                    if ((d == OUT_DEVICE_BT_SCO) != (o->routed_device == OUT_DEVICE_BT_SCO)) {
                        o->reopen_pending = true;
                    } else if (o->routed_device != d) {
                        int rc = apply_output_route(adev, o->routed_device, d);
                        if (rc) {
                            pthread_mutex_unlock(&adev->lock);
                            return rc;
                        }
                        o->routed_device = d;
                    }
                }
                o->device = sink_mask;
            }
            if (primary_selected &&
                adev->voice_patch_handle == AUDIO_PATCH_HANDLE_NONE &&
                (adev->in_call || adev->mode == AUDIO_MODE_IN_CALL)) {
                int rc = voice_route_switch(adev, voice_output_device_from_mask(sink_mask));
                if (rc) {
                    pthread_mutex_unlock(&adev->lock);
                    return rc;
                }
            }
        }
    } else if (sources[0].type == AUDIO_PORT_TYPE_DEVICE) {
        enum input_device d = input_device_from_mask(sources[0].ext.device.type);
        bool matched = false;

        for (int i = 0; i < adev->n_ins; ++i) {
            struct mindone_stream_in *in = adev->ins[i];
            bool mine = false;

            for (unsigned int si = 0; si < num_sinks; ++si)
                if (sinks[si].type == AUDIO_PORT_TYPE_MIX &&
                    sinks[si].ext.mix.handle == in->io_handle)
                    mine = true;
            if (!mine)
                continue;
            matched = true;
            in->device = sources[0].ext.device.type;
            if (!in->standby) {
                enum input_device target = d;
                if (target == IN_DEVICE_BACK_MIC && in->client_channels == 2)
                    target = IN_DEVICE_MAIN_MIC;
                bool prev_dmic = (in->routed_device == IN_DEVICE_MAIN_MIC ||
                                  in->routed_device == IN_DEVICE_BACK_MIC);
                bool next_dmic = (target == IN_DEVICE_MAIN_MIC ||
                                  target == IN_DEVICE_BACK_MIC);
                if (input_pcm_device(target) != input_pcm_device(in->routed_device) ||
                    (prev_dmic && target == IN_DEVICE_HEADSET_MIC) ||
                    (in->routed_device == IN_DEVICE_HEADSET_MIC && next_dmic)) {
                    in->reopen_pending = true;
                } else if (in->routed_device != target) {
                    apply_input_route(adev, in->routed_device, target);
                    in->routed_device = target;
                }
            }
        }
        if (!matched) {
            pthread_mutex_unlock(&adev->lock);
            return -EINVAL;
        }
    }

    assigned = alloc_patch_handle(adev);
    pthread_mutex_unlock(&adev->lock);

    *handle = assigned;
    return 0;
}

static int release_audio_patch(struct mindone_audio_device *adev,
                                     audio_patch_handle_t handle)
{
    int rc = 0;

    if (handle == AUDIO_PATCH_HANDLE_NONE)
        return 0;
    pthread_mutex_lock(&adev->lock);
    if (handle == adev->voice_patch_handle) {
        rc = voice_route_disable(adev, true);
        if (!rc) {
            adev->voice_patch_handle = AUDIO_PATCH_HANDLE_NONE;
            adev->voice_pending_out_device = OUT_DEVICE_NONE;
        }
    }
    pthread_mutex_unlock(&adev->lock);
    return rc;
}

int mindone_audio_device_close(struct mindone_audio_device *adev)
{
    if (!adev)
        return -EINVAL;
    pthread_mutex_lock(&adev->lock);
    if (adev->outs || adev->n_ins) {
        pthread_mutex_unlock(&adev->lock);
        return -EBUSY;
    }
    int rc = voice_route_disable(adev, true);
    if (rc) {
        pthread_mutex_unlock(&adev->lock);
        return rc;
    }
    speech_ccci_off(adev);
    speech_hostless_close(adev);
    pthread_mutex_unlock(&adev->lock);
    if (adev->route)
        audio_route_free(adev->route);
    if (adev->mixer)
        mixer_close(adev->mixer);
    pthread_mutex_destroy(&adev->lock);
    free(adev);
    return 0;
}

int mindone_audio_device_open(struct mindone_audio_device **device)
{
    struct mindone_audio_device *adev;

    if (!device)
        return -EINVAL;
    *device = NULL;

    adev = (struct mindone_audio_device *)calloc(1, sizeof(*adev));
    if (!adev)
        return -ENOMEM;

    adev->speech_fd = -1;
    adev->voice_volume = 1.0f;

    adev->mixer = mixer_open(PCM_CARD);
    if (!adev->mixer) {
        ALOGE("%s: mixer_open(card=%d) failed", __func__, PCM_CARD);
        free(adev);
        return -ENODEV;
    }

    adev->route = audio_route_init(PCM_CARD, MIXER_PATHS_XML);
    if (!adev->route) {
        ALOGE("%s: audio_route_init('%s') failed", __func__, MIXER_PATHS_XML);
        mixer_close(adev->mixer);
        free(adev);
        return -ENODEV;
    }

    pthread_mutex_init(&adev->lock, NULL);
    adev->mode = AUDIO_MODE_NORMAL;

    *device = adev;
    return 0;
}

int mindone_audio_set_mode(struct mindone_audio_device *device, audio_mode_t mode)
{
    if (!device || (mode != AUDIO_MODE_NORMAL && mode != AUDIO_MODE_RINGTONE &&
                    mode != AUDIO_MODE_IN_CALL && mode != AUDIO_MODE_IN_COMMUNICATION))
        return -EINVAL;
    return set_mode(device, mode);
}

int mindone_audio_set_voice_volume(struct mindone_audio_device *device, float volume)
{
    return device ? set_voice_volume(device, volume) : -EINVAL;
}

int mindone_audio_set_mic_mute(struct mindone_audio_device *device, bool muted)
{
    return device ? set_mic_mute(device, muted) : -EINVAL;
}

int mindone_audio_get_voice(struct mindone_audio_device *device, struct mindone_audio_voice *voice)
{
    if (!device || !voice)
        return -EINVAL;
    pthread_mutex_lock(&device->lock);
    voice->mode = device->mode;
    voice->volume = device->voice_volume;
    voice->mic_mute = device->mic_mute;
    pthread_mutex_unlock(&device->lock);
    return 0;
}

int mindone_audio_speech_gain(struct mindone_audio_device *device, int gain)
{
    if (!device || gain < -255 || gain > 0)
        return -EINVAL;
    pthread_mutex_lock(&device->lock);
    int rc = -ENOTCONN;
    if (device->in_call && device->speech_on && device->speech_fd >= 0)
        rc = ccci_send_mailbox(device->speech_fd, 0x2f00, (uint16_t)(int16_t)gain, 0) ? -EIO : 0;
    pthread_mutex_unlock(&device->lock);
    return rc;
}

int mindone_audio_speech_pump(struct mindone_audio_device *device)
{
    if (!device)
        return -EINVAL;
    pthread_mutex_lock(&device->lock);
    int rc = speech_rx_pump(device, "1");
    pthread_mutex_unlock(&device->lock);
    return rc;
}

int mindone_audio_set_sco(struct mindone_audio_device *device, struct mindone_audio_sco sco)
{
    if (!device || (sco.band != MINDONE_AUDIO_SCO_NB && sco.band != MINDONE_AUDIO_SCO_WB))
        return -EINVAL;
    int rc = 0;
    pthread_mutex_lock(&device->lock);
    bool wb = sco.band == MINDONE_AUDIO_SCO_WB;
    if (wb != device->bt_wb) {
        bool prev_wb = device->bt_wb;
        device->bt_wb = wb;
        if (device->in_call && device->voice_out_device == OUT_DEVICE_BT_SCO)
            rc = voice_route_change_sco(device, OUT_DEVICE_BT_SCO);
        if (rc) {
            device->bt_wb = prev_wb;
        } else {
            for (struct mindone_stream_out *out = device->outs; out; out = out->next)
                if (out->routed_device == OUT_DEVICE_BT_SCO)
                    out->reopen_pending = true;
            for (int i = 0; i < device->n_ins; ++i)
                if (device->ins[i] && device->ins[i]->routed_device == IN_DEVICE_BT_SCO)
                    device->ins[i]->reopen_pending = true;
            if (device->active_in && device->active_in->routed_device == IN_DEVICE_BT_SCO)
                device->active_in->reopen_pending = true;
        }
    }
    pthread_mutex_unlock(&device->lock);
    return rc;
}

int mindone_audio_set_bt_nrec(struct mindone_audio_device *device, bool enabled)
{
    if (!device)
        return -EINVAL;
    int rc = 0;
    pthread_mutex_lock(&device->lock);
    if (enabled != device->bt_nrec) {
        bool prev_nrec = device->bt_nrec;
        device->bt_nrec = enabled;
        if (device->in_call && device->speech_on && device->voice_out_device == OUT_DEVICE_BT_SCO) {
            rc = speech_ccci_set_mode(device, OUT_DEVICE_BT_SCO);
            if (rc)
                device->bt_nrec = prev_nrec;
        }
    }
    pthread_mutex_unlock(&device->lock);
    return rc;
}

int mindone_audio_create_patch(struct mindone_audio_device *device,
                              unsigned int source_count, const struct audio_port_config *sources,
                              unsigned int sink_count, const struct audio_port_config *sinks,
                              audio_patch_handle_t *handle)
{
    if (!device || !sources || !sinks || !handle || !source_count || !sink_count)
        return -EINVAL;
    return create_audio_patch(device, source_count, sources, sink_count, sinks, handle);
}

int mindone_audio_release_patch(struct mindone_audio_device *device, audio_patch_handle_t handle)
{
    return device ? release_audio_patch(device, handle) : -EINVAL;
}

int mindone_audio_output_open(struct mindone_audio_device *device, audio_io_handle_t handle,
                             audio_devices_t devices, audio_output_flags_t flags,
                             struct audio_config *config, struct mindone_stream_out **stream)
{
    return open_output_stream(device, handle, devices, flags, config, stream);
}

void mindone_audio_output_close(struct mindone_stream_out *stream)
{
    if (stream)
        close_output_stream(stream);
}

int mindone_audio_output_command(struct mindone_stream_out *stream, enum mindone_audio_command command)
{
    return stream ? out_aidl_state(stream, command) : -EINVAL;
}

ssize_t mindone_audio_output_write(struct mindone_stream_out *stream, const void *buffer, size_t bytes)
{
    if (!stream || (!buffer && bytes) || bytes > SSIZE_MAX ||
        !stream->frame_size || bytes % stream->frame_size)
        return -EINVAL;
    if (bytes) {
        int rc = out_aidl_state(stream, MINDONE_AUDIO_TRANSFER);
        if (rc)
            return rc;
    }
    return out_write(stream, buffer, bytes);
}

int mindone_audio_output_latency(struct mindone_stream_out *stream, uint32_t *latency_ms)
{
    if (!stream || !latency_ms)
        return -EINVAL;
    *latency_ms = out_get_latency(stream);
    return 0;
}

int mindone_audio_output_position(struct mindone_stream_out *stream, uint64_t *frames,
                                 struct timespec *timestamp)
{
    return stream && frames && timestamp
            ? out_aidl_get_position(stream, frames, timestamp) : -EINVAL;
}

int mindone_audio_output_route(struct mindone_stream_out *stream, struct mindone_audio_route route)
{
    return stream ? out_set_route(stream, route.devices) : -EINVAL;
}

int mindone_audio_output_gain(struct mindone_stream_out *stream, struct mindone_audio_gain gain)
{
    return stream ? out_set_volume(stream, gain.left, gain.right) : -EINVAL;
}

int mindone_audio_input_open(struct mindone_audio_device *device, audio_io_handle_t handle,
                            audio_devices_t devices, audio_input_flags_t flags,
                            struct audio_config *config, struct mindone_stream_in **stream)
{
    return open_input_stream(device, handle, devices, flags, config, stream);
}

void mindone_audio_input_close(struct mindone_stream_in *stream)
{
    if (stream)
        close_input_stream(stream);
}

int mindone_audio_input_command(struct mindone_stream_in *stream, enum mindone_audio_command command)
{
    if (!stream)
        return -EINVAL;
    switch (command) {
    case MINDONE_AUDIO_START:
        return in_aidl_start(stream);
    case MINDONE_AUDIO_FLUSH:
    case MINDONE_AUDIO_STANDBY:
        return in_standby(stream);
    case MINDONE_AUDIO_PAUSE:
    case MINDONE_AUDIO_DRAIN:
        return 0;
    default:
        return -EINVAL;
    }
}

ssize_t mindone_audio_input_read(struct mindone_stream_in *stream, void *buffer, size_t bytes)
{
    if (!stream || (!buffer && bytes) || bytes > SSIZE_MAX ||
        !stream->frame_size || bytes % stream->frame_size)
        return -EINVAL;
    return in_read(stream, buffer, bytes);
}

int mindone_audio_input_buffer_size(struct mindone_stream_in *stream, size_t *bytes)
{
    if (!stream || !bytes)
        return -EINVAL;
    *bytes = in_get_buffer_size(stream);
    return 0;
}

int mindone_audio_input_position(struct mindone_stream_in *stream, int64_t *frames, int64_t *time_ns)
{
    return stream && frames && time_ns
            ? in_get_capture_position(stream, frames, time_ns) : -EINVAL;
}

int mindone_audio_input_route(struct mindone_stream_in *stream, struct mindone_audio_route route)
{
    return stream ? in_set_route(stream, route.devices) : -EINVAL;
}

int mindone_audio_input_gain(struct mindone_stream_in *stream, float gain)
{
    if (!stream || !isfinite(gain) || gain < 0.0f || gain > 1.0f)
        return -EINVAL;
    return in_set_gain(stream, gain);
}

int mindone_audio_input_set_source(struct mindone_stream_in *stream, int audio_source)
{
    if (!stream)
        return -EINVAL;
    pthread_mutex_lock(&stream->lock);
    stream->input_source = audio_source;
    enum input_device dev = stream->routed_device;
    if (dev == IN_DEVICE_NONE)
        dev = input_device_from_mask(stream->device);
    in_refresh_mic_dsp(stream, dev);
    pthread_mutex_unlock(&stream->lock);
    return 0;
}

int mindone_audio_output_get_config(struct mindone_stream_out *stream, struct audio_config *config)
{
    if (!stream || !config || !stream->frame_size)
        return -EINVAL;
    *config = (struct audio_config){
        .sample_rate = out_get_sample_rate(stream),
        .channel_mask = AUDIO_CHANNEL_OUT_STEREO,
        .format = AUDIO_FORMAT_PCM_16_BIT,
        .frame_count = out_get_buffer_size(stream) / stream->frame_size,
    };
    return 0;
}

int mindone_audio_input_get_config(struct mindone_stream_in *stream, struct audio_config *config)
{
    if (!stream || !config || !stream->frame_size)
        return -EINVAL;
    *config = (struct audio_config){
        .sample_rate = in_get_sample_rate(stream),
        .channel_mask = (stream->client_channels == 2) ? AUDIO_CHANNEL_IN_STEREO
                                                       : AUDIO_CHANNEL_IN_MONO,
        .format = AUDIO_FORMAT_PCM_16_BIT,
        .frame_count = in_get_buffer_size(stream) / stream->frame_size,
    };
    return 0;
}
