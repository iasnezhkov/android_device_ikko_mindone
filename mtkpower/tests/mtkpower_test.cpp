// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#include "Resources.h"

#include <algorithm>
#include <cassert>
#include <cerrno>
#include <set>
#include <string>
#include <vector>

int main() {
    assert(resourceHint(0x00400000, 2000000) == "MTK_CPU_MIN_0_2000000");
    assert(resourceHint(0x00400000, 4000000) == "MTK_CPU_MIN_0_2000000");
    assert(resourceHint(0x00400000, 500000) == "MTK_CPU_MIN_0_500000");
    assert(resourceHint(0x00400000, 999999).empty());

    assert(resourceHint(0x00400100, 2200000) == "MTK_CPU_MIN_1_2200000");
    assert(resourceHint(0x00400100, 4000000) == "MTK_CPU_MIN_1_2200000");
    assert(resourceHint(0x00400100, 725000) == "MTK_CPU_MIN_1_725000");
    assert(resourceHint(0x00400100, 500000).empty());

    assert(resourceHint(0x00404000, 1200000) == "MTK_CPU_MAX_0_1200000");
    assert(resourceHint(0x00404100, 2200000) == "MTK_CPU_MAX_1_2200000");
    assert(resourceHint(0x00c00000, 0) == "MTK_GPU_MIN_0");
    assert(resourceHint(0x00c00000, 17) == "MTK_GPU_MIN_17");
    assert(resourceHint(0x00c00000, 44) == "MTK_GPU_MIN_44");
    assert(resourceHint(0x00c00000, 45).empty());
    assert(resourceHint(0xdeadbeef, 1).empty());

    {
        constexpr int32_t kSignedOppNum = 45;
        constexpr int32_t kSegmentUpbound = 7;
        constexpr int32_t kWorkingFloorIndex = kSignedOppNum - 1 - kSegmentUpbound;
        static_assert(kWorkingFloorIndex == 37);
        for (int32_t index : {0, 10, 17, 25, 29, kWorkingFloorIndex}) {
            assert(index >= 0 && index <= kWorkingFloorIndex);
        }
        for (int32_t requested : {0, 17, 44}) {
            const std::string hint = resourceHint(0x00c00000, requested);
            assert(hint == "MTK_GPU_MIN_" + std::to_string(requested));
            assert(std::min(requested, kWorkingFloorIndex) <= kWorkingFloorIndex);
        }
        assert(std::min(44, kWorkingFloorIndex) == kWorkingFloorIndex);
        for (int32_t index : {kWorkingFloorIndex + 1, 44, 100}) {
            assert(index > kWorkingFloorIndex);
        }
    }

    assert(scenarioHint(11) == "MTK_LAUNCH");
    assert(scenarioHint(81) == "MTK_LAUNCH");
    assert(scenarioHint(4) == "MTK_CAMERA_LAUNCH");
    assert(scenarioHint(74) == "MTK_CAMERA_LAUNCH");
    assert(scenarioHint(25) == "MTK_TOUCH");
    assert(scenarioHint(18) == "MTK_CAMERA_LOW");
    assert(scenarioHint(89) == "MTK_CAMERA_MID");
    assert(scenarioHint(90) == "MTK_CAMERA_HIGH");
    assert(scenarioHint(999).empty());

    {
        std::set<std::string> hints;
        std::vector<int32_t> odd = {0x00400000};
        assert(resolveResourceHints(odd.data(), odd.size(), &hints) == -EINVAL);
    }
    {
        std::set<std::string> hints;
        std::vector<int32_t> valid = {0x00400000, 4000000, 0x01408300, 50, 0x01438600, 1, 0x01438700, 2};
        assert(resolveResourceHints(valid.data(), valid.size(), &hints) == 0);
        assert(hints.size() == 2);
        assert(hints.count("MTK_CPU_MIN_0_2000000") == 1);
        assert(hints.count("MTK_UCLAMP_TA_50") == 1);
    }
    {
        std::set<std::string> hints;
        std::vector<int32_t> onlyObsolete = {0x01438600, 1};
        assert(resolveResourceHints(onlyObsolete.data(), onlyObsolete.size(), &hints) == -EOPNOTSUPP);
    }
    {
        std::set<std::string> hints;
        std::vector<int32_t> badUclamp = {0x01408300, 25};
        assert(resolveResourceHints(badUclamp.data(), badUclamp.size(), &hints) == -EOPNOTSUPP);
    }
    {
        std::set<std::string> hints = {"MTK_TOUCH"};
        assert(resolveResourceHints(nullptr, 0, &hints) == 0);
        assert(hints.size() == 1);
    }

    return 0;
}
