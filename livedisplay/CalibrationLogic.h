// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "mediatek_drm_uapi.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <sstream>
#include <string>

namespace mindone {

constexpr int32_t kUnity = 2048;

inline bool isTransientEventError(int error) {
    return error == EINTR || error == EAGAIN || error == EWOULDBLOCK || error == ENOBUFS ||
           error == ENOMEM;
}

inline bool validRgb(const std::array<int32_t, 3>& rgb) {
    return std::all_of(rgb.begin(), rgb.end(), [](int32_t v) { return v >= 0 && v <= kUnity; });
}

inline bool parseRgbProperty(const std::string& value, std::array<int32_t, 3>* out) {
    if (!out) return false;
    std::istringstream input(value);
    std::array<int32_t, 3> saved{};
    std::string extra;
    if ((input >> saved[0] >> saved[1] >> saved[2]) && !(input >> extra) && validRgb(saved)) {
        *out = saved;
        return true;
    }
    return false;
}

inline std::string formatRgbProperty(const std::array<int32_t, 3>& rgb) {
    return std::to_string(rgb[0]) + " " + std::to_string(rgb[1]) + " " + std::to_string(rgb[2]);
}

inline bool isSupportedCcorrCaps(const mtk_drm_pq_caps_info& caps) {
    return caps.ccorr_caps.ccorr_bit == 13 && caps.ccorr_caps.ccorr_number == 1 &&
           caps.ccorr_caps.ccorr_linear == 1;
}

inline DRM_DISP_CCORR_COEF_T buildCcorrMatrix(const std::array<int32_t, 3>& rgb) {
    DRM_DISP_CCORR_COEF_T coefficients{};
    coefficients.hw_id = DRM_DISP_CCORR0;
    for (size_t i = 0; i < rgb.size(); ++i) {
        coefficients.coef[i][i] = static_cast<uint32_t>(rgb[i]);
    }
    return coefficients;
}

}
