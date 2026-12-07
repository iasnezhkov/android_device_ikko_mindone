/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef MINDONE_TOUCH_PROXIMITY_H_
#define MINDONE_TOUCH_PROXIMITY_H_

#include <cstdint>
#include <string>

namespace mindone {
namespace sensors {

class TouchProximity {
  public:
    static constexpr const char* kDefaultEnablePath =
            "/sys/devices/platform/soc/11e00000.i2c/i2c-0/0-0058/hyn_prox_enable";
    static constexpr const char* kDefaultStatePath =
            "/sys/devices/platform/soc/11e00000.i2c/i2c-0/0-0058/hyn_prox_state";
    static constexpr float kNearCm = 0.0f;
    static constexpr float kFarCm = 5.0f;

    struct Sample {
        bool near = false;
        int64_t timestampNs = 0;
    };

    TouchProximity();
    TouchProximity(std::string enablePath, std::string statePath);

    bool probe() const;
    bool setEnabled(bool enabled) const;
    int openStateFd() const;
    bool readStateFd(int fd, Sample* out) const;

    static bool parseState(const char* text, Sample* out);
    static float distanceCm(bool near) { return near ? kNearCm : kFarCm; }

  private:
    std::string enablePath_;
    std::string statePath_;
};

}
}

#endif
