/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef MINDONE_SPEECH_PARAM_PACKER_H
#define MINDONE_SPEECH_PARAM_PACKER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MINDONE_SPEECH_PARAM_BUFFER_SIZE 49152u
#define MINDONE_SPEECH_PARAM_MD_VERSION_GEN95 0x3000u

#define MINDONE_SPEECH_PARAM_ERR_NULL (-1)
#define MINDONE_SPEECH_PARAM_ERR_IO (-2)
#define MINDONE_SPEECH_PARAM_ERR_MISSING_FILE (-3)
#define MINDONE_SPEECH_PARAM_ERR_XML (-4)
#define MINDONE_SPEECH_PARAM_ERR_VERSION (-5)
#define MINDONE_SPEECH_PARAM_ERR_PARAM (-6)
#define MINDONE_SPEECH_PARAM_ERR_LOOKUP (-7)
#define MINDONE_SPEECH_PARAM_ERR_CAPACITY (-8)
#define MINDONE_SPEECH_PARAM_ERR_LAYOUT (-9)

#define MINDONE_SPH_FEATURE_LOOPBACK 0x01u
#define MINDONE_SPH_FEATURE_BT_NREC 0x02u
#define MINDONE_SPH_FEATURE_HAC 0x10u
#define MINDONE_SPH_FEATURE_SUPER_VOLUME 0x20u
#define MINDONE_SPH_FEATURE_BT_WIDEBAND 0x40u

struct mindone_sph_input_attr {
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

int32_t mindone_speech_param_build(const char *xml_dir, uint32_t md_version,
                                   const struct mindone_sph_input_attr *attr, uint8_t *out_buf,
                                   size_t out_cap, size_t *out_size);

int32_t mindone_speech_param_validate(const uint8_t *buf, size_t len);

void mindone_speech_param_reset_cache(void);

#ifdef __cplusplus
}
#endif

#endif
