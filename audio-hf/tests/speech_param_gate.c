/* SPDX-FileCopyrightText: 2026 The LineageOS Project */
/* SPDX-License-Identifier: Apache-2.0 */

#include "speech_param_packer.h"
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PROPERTY_VALUE_MAX 92
#define ALOGI(...) ((void)0)
#define ALOGE(...) ((void)0)
#define ALOGW(...) ((void)0)
#define SPH_APP_NORMAL_CALL 0
#define SP_PARAM_BUF_CAPACITY 49152u
#define SP_IDX_VOLUME_DEFAULT 3u
#define PROP_SPH_PARAM_ENABLE "vendor.audio.mindone.sph_param"

#define AUDIO_DEVICE_OUT_EARPIECE 0x1u
#define AUDIO_DEVICE_OUT_SPEAKER 0x2u
#define AUDIO_DEVICE_OUT_WIRED_HEADSET 0x4u
#define AUDIO_DEVICE_OUT_WIRED_HEADPHONE 0x8u
#define AUDIO_DEVICE_OUT_BLUETOOTH_SCO 0x10u
#define AUDIO_DEVICE_IN_BUILTIN_MIC 0x80000004u
#define AUDIO_DEVICE_IN_WIRED_HEADSET 0x80000010u
#define AUDIO_DEVICE_IN_BLUETOOTH_SCO_HEADSET 0x80000008u

enum output_device {
    OUT_DEVICE_EARPIECE,
    OUT_DEVICE_SPEAKER,
    OUT_DEVICE_WIRED_HEADSET,
    OUT_DEVICE_WIRED_HEADPHONE,
    OUT_DEVICE_BT_SCO,
};

struct mindone_audio_device {
    bool bt_wb;
    bool bt_nrec;
};

static char g_prop[PROPERTY_VALUE_MAX];
static int g_prop_len;
static unsigned char g_written[SP_PARAM_BUF_CAPACITY];
static uint32_t g_written_size;
static int g_write_rc;
static uint32_t g_md_version = MINDONE_SPEECH_PARAM_MD_VERSION_GEN95;
static int g_md_rc;
static const char *g_param_dir;

static int property_get(const char *key, char *value, const char *dflt)
{
    (void)key;
    if (g_prop_len <= 0) {
        snprintf(value, PROPERTY_VALUE_MAX, "%s", dflt);
        return (int)strlen(dflt);
    }
    snprintf(value, PROPERTY_VALUE_MAX, "%s", g_prop);
    return g_prop_len;
}

static bool property_get_bool(const char *key, bool dflt)
{
    (void)key;
    if (g_prop_len <= 0)
        return dflt;
    if (!strcmp(g_prop, "0") || !strcmp(g_prop, "false") || !strcmp(g_prop, "off"))
        return false;
    if (!strcmp(g_prop, "1") || !strcmp(g_prop, "true") || !strcmp(g_prop, "on"))
        return true;
    return dflt;
}

static void sph_info_set_real_params(unsigned char *info, uint32_t size, uint32_t offset)
{
    info[0] = 2;
    info[1] = (unsigned char)(size & 0xff);
    info[2] = (unsigned char)(offset & 0xff);
}

static int sph_md_version(uint32_t *version)
{
    if (g_md_rc)
        return g_md_rc;
    *version = g_md_version;
    return 0;
}

static int sph_usip_write(struct mindone_audio_device *adev, const unsigned char *data,
                          uint32_t size, uint32_t *offset)
{
    (void)adev;
    if (g_write_rc)
        return g_write_rc;
    memcpy(g_written, data, size);
    g_written_size = size;
    *offset = 0x4000u;
    return 0;
}

static int sph_param_fetch_real(struct mindone_audio_device *adev, enum output_device out,
                                unsigned char *info)
{
    (void)adev;
    (void)out;
    info[0] = 0xAA;
    return -ENOENT;
}


@MINDONE_SPH_GATE_FUNCTIONS@

static int expect_attr(enum output_device out, uint32_t output_device, uint32_t input_device)
{
    struct sp_input_attr attr;
    struct mindone_sph_input_attr request;

    memset(&attr, 0xA5, sizeof(attr));
    sph_input_attr_for_route(out, &attr);
    if (attr.outputDevice != output_device || attr.inputDevice != input_device)
        return 1;
    if (attr.idxVolume != SP_IDX_VOLUME_DEFAULT || attr.scenario != SPH_APP_NORMAL_CALL)
        return 1;
    if (attr.ttyMode != 0u || attr.speechFeatureOn != 0u || attr.ipcPath != 0u)
        return 1;
    memset(&request, 0x5A, sizeof(request));
    sph_open_input_attr(&attr, &request);
    if (memcmp(&attr, &request, sizeof(attr)))
        return 1;
    return 0;
}

int main(void)
{
    struct mindone_audio_device adev = { .bt_wb = true };
    unsigned char info[128];
    size_t size = 0u;

    g_param_dir = SPH_OPEN_PARAM_DIR;
    if (sizeof(struct sp_input_attr) != 28u || sizeof(struct mindone_sph_input_attr) != 28u)
        return 1;
    if (offsetof(struct sp_input_attr, ttyMode) != 16u ||
        offsetof(struct sp_input_attr, speechFeatureOn) != 20u)
        return 2;

    g_prop_len = 0;
    if (sph_param_source() != SPH_PARAM_SOURCE_OPEN) return 3;
    g_prop_len = (int)snprintf(g_prop, sizeof(g_prop), "open");
    if (sph_param_source() != SPH_PARAM_SOURCE_OPEN) return 4;
    g_prop_len = (int)snprintf(g_prop, sizeof(g_prop), "vendor");
    if (sph_param_source() != SPH_PARAM_SOURCE_VENDOR) return 5;
    g_prop_len = (int)snprintf(g_prop, sizeof(g_prop), "legacy");
    if (sph_param_source() != SPH_PARAM_SOURCE_VENDOR) return 6;
    g_prop_len = (int)snprintf(g_prop, sizeof(g_prop), "0");
    if (sph_param_source() != SPH_PARAM_SOURCE_OFF) return 7;
    g_prop_len = (int)snprintf(g_prop, sizeof(g_prop), "1");
    if (sph_param_source() != SPH_PARAM_SOURCE_OPEN) return 8;
    g_prop_len = (int)snprintf(g_prop, sizeof(g_prop), "garbage");
    if (sph_param_source() != SPH_PARAM_SOURCE_OPEN) return 9;

    if (expect_attr(OUT_DEVICE_EARPIECE, AUDIO_DEVICE_OUT_EARPIECE, AUDIO_DEVICE_IN_BUILTIN_MIC))
        return 10;
    if (expect_attr(OUT_DEVICE_SPEAKER, AUDIO_DEVICE_OUT_SPEAKER, AUDIO_DEVICE_IN_BUILTIN_MIC))
        return 11;
    if (expect_attr(OUT_DEVICE_WIRED_HEADSET, AUDIO_DEVICE_OUT_WIRED_HEADSET,
                    AUDIO_DEVICE_IN_WIRED_HEADSET))
        return 12;
    if (expect_attr(OUT_DEVICE_WIRED_HEADPHONE, AUDIO_DEVICE_OUT_WIRED_HEADPHONE,
                    AUDIO_DEVICE_IN_BUILTIN_MIC))
        return 13;
    if (expect_attr(OUT_DEVICE_BT_SCO, AUDIO_DEVICE_OUT_BLUETOOTH_SCO,
                    AUDIO_DEVICE_IN_BLUETOOTH_SCO_HEADSET))
        return 14;

    if (mindone_speech_param_build(NULL, g_md_version, NULL, NULL, 0u, NULL) !=
        MINDONE_SPEECH_PARAM_ERR_NULL)
        return 15;
    if (mindone_speech_param_validate(NULL, 0u) != MINDONE_SPEECH_PARAM_ERR_NULL)
        return 16;
    if (mindone_speech_param_validate(g_written, 1u) != MINDONE_SPEECH_PARAM_ERR_LAYOUT)
        return 17;
    mindone_speech_param_reset_cache();

    g_prop_len = (int)snprintf(g_prop, sizeof(g_prop), "vendor");
    memset(info, 0, sizeof(info));
    if (sph_param_fetch(&adev, OUT_DEVICE_EARPIECE, info) != -ENOENT || info[0] != 0xAA)
        return 18;
    g_prop_len = (int)snprintf(g_prop, sizeof(g_prop), "0");
    memset(info, 0, sizeof(info));
    if (sph_param_fetch(&adev, OUT_DEVICE_EARPIECE, info) != 0 || info[0] != 0)
        return 19;

    struct mindone_sph_input_attr probe;
    memset(&probe, 0, sizeof(probe));
    probe.outputDevice = AUDIO_DEVICE_OUT_EARPIECE;
    probe.idxVolume = SP_IDX_VOLUME_DEFAULT;
    unsigned char *staging = calloc(1, SP_PARAM_BUF_CAPACITY);
    if (!staging)
        return 20;
    const int32_t available = mindone_speech_param_build(
        g_param_dir, g_md_version, &probe, staging, SP_PARAM_BUF_CAPACITY, &size);
    const bool have_params = available == 0;
    if (have_params) {
        if (size != SP_PARAM_BUF_CAPACITY) {
            free(staging);
            return 21;
        }
        if (mindone_speech_param_validate(staging, size) != 0) {
            free(staging);
            return 22;
        }
        if (mindone_speech_param_build(g_param_dir, 0x2000u, &probe, staging,
                                       SP_PARAM_BUF_CAPACITY, &size) !=
            MINDONE_SPEECH_PARAM_ERR_VERSION) {
            free(staging);
            return 23;
        }
        if (mindone_speech_param_build(g_param_dir, g_md_version, &probe, staging, 1024u, &size) !=
            MINDONE_SPEECH_PARAM_ERR_CAPACITY) {
            free(staging);
            return 24;
        }
    } else if (available != MINDONE_SPEECH_PARAM_ERR_MISSING_FILE &&
               available != MINDONE_SPEECH_PARAM_ERR_IO) {
        free(staging);
        return 25;
    }
    free(staging);
    mindone_speech_param_reset_cache();

    g_prop_len = (int)snprintf(g_prop, sizeof(g_prop), "open");
    memset(info, 0, sizeof(info));
    g_written_size = 0u;
    const int rc = sph_param_fetch(&adev, OUT_DEVICE_EARPIECE, info);
    if (have_params) {
        if (rc != 0 || info[0] != 2 || g_written_size != SP_PARAM_BUF_CAPACITY)
            return 26;
        if (mindone_speech_param_validate(g_written, g_written_size) != 0)
            return 27;
        printf("  open path packed %u bytes from %s\n", g_written_size, g_param_dir);
    } else {
        if (rc != -ENOENT || info[0] != 0xAA)
            return 28;
        printf("  open path with no %s fell back to the vendor parser (rc=%d)\n", g_param_dir, rc);
    }

    g_md_rc = -EIO;
    memset(info, 0, sizeof(info));
    if (sph_param_fetch(&adev, OUT_DEVICE_SPEAKER, info) != -ENOENT || info[0] != 0xAA)
        return 29;
    g_md_rc = 0;

    g_write_rc = -EIO;
    memset(info, 0, sizeof(info));
    if (sph_param_fetch(&adev, OUT_DEVICE_SPEAKER, info) != -ENOENT || info[0] != 0xAA)
        return 30;
    g_write_rc = 0;

    g_md_version = 0x2000u;
    memset(info, 0, sizeof(info));
    if (sph_param_fetch(&adev, OUT_DEVICE_EARPIECE, info) != -ENOENT || info[0] != 0xAA)
        return 31;
    g_md_version = MINDONE_SPEECH_PARAM_MD_VERSION_GEN95;

    printf("PASS audio_hw sph_param gating: sp_input_attr matches the 28-byte MediaTek ABI with "
           "ttyMode at +0x10 and speechFeatureOn at +0x14; unset/open/1/garbage select the Rust "
           "packer, vendor/legacy keep the blob, 0 disables; 5 route attribute pairs round-trip "
           "into mindone_sph_input_attr; the FFI rejects null arguments, short buffers, wrong "
           "buffers and a mismatched MD version; the dispatcher propagates the blob error, the "
           "disabled no-op and the open build, and falls back to the vendor parser when the modem "
           "version, the packer or the USIP write fails\n");
    return 0;
}
