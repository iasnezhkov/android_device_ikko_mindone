/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "ThreeAEngine.h"
#include "Types.h"

#include <cstdint>
#include <string>
#include <vector>

namespace mindone::cam {

struct MrawFrameRecord {
    uint64_t sequence = 0;
    uint64_t sof_boottime_ns = 0;
    uint32_t mode_id = 0;
    uint16_t vcm_code = 240;
    uint64_t exposure_ns = 10000000ULL;
    float analog_gain = 1.0f;
    float sensor_temp_c = 35.0f;
    Vec3f accel_mps2 = {0.0f, 9.81f, 0.0f};
    Vec3f gyro_rps = {0.0f, 0.0f, 0.0f};
    float ois_pos_x_rad = 0.0f;
    float ois_pos_y_rad = 0.0f;
    RawImage raw;
    PdafRoiSamples pdaf;
};

struct MrawBurstContainer {
    std::string sensor_id = "sony_imx766_mindone";
    bool packed_raw10 = true;
    std::vector<MrawFrameRecord> frames;
};

Status writeMrawFile(const std::string& path, const MrawBurstContainer& burst);
Status readMrawFile(const std::string& path, MrawBurstContainer* out_burst);

}
