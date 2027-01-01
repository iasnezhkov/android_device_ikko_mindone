// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#include "CalibrationLogic.h"

#include <array>
#include <cassert>

using namespace mindone;

int main() {
    assert(validRgb({0, 0, 0}));
    assert(validRgb({2048, 2048, 2048}));
    assert(validRgb({1024, 512, 2048}));
    assert(!validRgb({-1, 2048, 2048}));
    assert(!validRgb({2048, 2049, 2048}));
    assert(!validRgb({2048, 2048, -100}));

    std::array<int32_t, 3> parsed{};
    assert(parseRgbProperty("2048 1800 1600", &parsed));
    assert(parsed == (std::array<int32_t, 3>{2048, 1800, 1600}));
    assert(formatRgbProperty(parsed) == "2048 1800 1600");

    assert(!parseRgbProperty("2048 1800", &parsed));
    assert(!parseRgbProperty("2048 1800 1600 extra", &parsed));
    assert(!parseRgbProperty("2048 2049 1600", &parsed));
    assert(!parseRgbProperty("abc 1800 1600", &parsed));
    assert(!parseRgbProperty("", &parsed));

    mtk_drm_pq_caps_info okCaps{{13, 1, 1}};
    assert(isSupportedCcorrCaps(okCaps));
    assert(!isSupportedCcorrCaps(mtk_drm_pq_caps_info{{12, 1, 1}}));
    assert(!isSupportedCcorrCaps(mtk_drm_pq_caps_info{{13, 2, 1}}));
    assert(!isSupportedCcorrCaps(mtk_drm_pq_caps_info{{13, 1, 0}}));

    const auto mat = buildCcorrMatrix({1000, 1500, 2000});
    assert(mat.hw_id == DRM_DISP_CCORR0);
    assert(mat.coef[0][0] == 1000 && mat.coef[1][1] == 1500 && mat.coef[2][2] == 2000);
    assert(mat.coef[0][1] == 0 && mat.coef[0][2] == 0);
    assert(mat.coef[1][0] == 0 && mat.coef[1][2] == 0);
    assert(mat.coef[2][0] == 0 && mat.coef[2][1] == 0);
    assert(mat.offset[0] == 0 && mat.offset[1] == 0 && mat.offset[2] == 0);
    assert(mat.FinalBacklight == 0 && mat.silky_bright_flag == 0);

    assert(isTransientEventError(ENOBUFS));
    assert(isTransientEventError(EINTR));
    assert(isTransientEventError(EAGAIN));
    assert(isTransientEventError(EWOULDBLOCK));
    assert(isTransientEventError(ENOMEM));
    assert(!isTransientEventError(EBADF));
    assert(!isTransientEventError(ENOTCONN));
    assert(!isTransientEventError(EINVAL));
    assert(!isTransientEventError(0));

    return 0;
}
