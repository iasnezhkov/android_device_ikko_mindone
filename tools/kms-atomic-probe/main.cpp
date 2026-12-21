/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "kms_probe_device.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

void usage() {
    std::fprintf(stderr,
                 "usage: kms-atomic-probe [--device PATH] [--json] [MODE]\n"
                 "  --device PATH     DRM node, default /dev/dri/card0\n"
                 "  --json            machine readable output instead of human text\n"
                 "  --planes N        plane count ceiling for --test-atomic, default 6\n"
                 "  --frames N        frame count for --present-test, default 16\n"
                 "modes:\n"
                 "  --info            default, read only, safe while SurfaceFlinger runs:\n"
                 "                    sets UNIVERSAL_PLANES and ATOMIC client caps, then lists\n"
                 "                    connectors, CRTCs, modes with exact Hz, planes, formats\n"
                 "                    and every plane/CRTC/connector property\n"
                 "  --test-atomic     needs DRM master, allocates linear XR24 dumb scanout\n"
                 "                    framebuffers and runs DRM_MODE_ATOMIC_TEST_ONLY for\n"
                 "                    1..N planes with FB_ID, SRC_* and CRTC_* set, the\n"
                 "                    standard properties and a MODE_ID switch, without\n"
                 "                    mutating display state\n"
                 "  --present-test    needs DRM master, runs real DRM_MODE_ATOMIC_NONBLOCK with\n"
                 "                    OUT_FENCE_PTR and reports fence signalling latency\n"
                 "  --present-planes  needs DRM master, commits 1..N real OVL planes with mapped\n"
                 "                    XR24/AR24/AB24 FBs, alpha, blend modes, sub-rects and disable\n"
                 "  --present-mode-switch needs DRM master, live 96<->60Hz MODE_ID switch + Hz timing\n"
                 "  --present-active-cycle needs DRM master, ACTIVE 1->0->1->0 power cycle test\n"
                 "  --present-dmabuf  needs DRM master, DMA-BUF heap PRIME_FD_TO_HANDLE -> ADDFB2\n"
                 "  --afbc-check      needs DRM master, verifies IN_FORMATS AFBC 32x8 allowlist,\n"
                 "                    ADDFB2 modifier sizing and ATOMIC_TEST_ONLY AFBC matrix\n"
                 "  --scale-check     needs DRM master, verifies DISP_RSZ0 ONE_SCALING positive and\n"
                 "                    negative ATOMIC_TEST_ONLY matrix on plane 0 and 5-window cap\n"
                 "  --ctm-check       needs DRM master, verifies CRTC CTM, no GAMMA_LUT, YUV color\n"
                 "                    properties and plane rotation ATOMIC_TEST_ONLY matrix\n");
}

}

int main(int argc, char** argv) {
    std::string device = "/dev/dri/card0";
    bool json = false;
    enum class RunMode {
        Info,
        TestAtomic,
        Present,
        PresentPlanes,
        PresentModeSwitch,
        PresentActiveCycle,
        PresentDmabuf,
        AfbcCheck,
        ScaleCheck,
        CtmCheck,
    };
    RunMode run_mode = RunMode::Info;
    uint32_t planes = 6U;
    uint32_t frames = 16U;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--device" && i + 1 < argc) {
            device = argv[++i];
        } else if (arg == "--json") {
            json = true;
        } else if (arg == "--planes" && i + 1 < argc) {
            planes = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (arg == "--frames" && i + 1 < argc) {
            frames = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (arg == "--info") {
            run_mode = RunMode::Info;
        } else if (arg == "--test-atomic") {
            run_mode = RunMode::TestAtomic;
        } else if (arg == "--present-test") {
            run_mode = RunMode::Present;
        } else if (arg == "--present-planes") {
            run_mode = RunMode::PresentPlanes;
        } else if (arg == "--present-mode-switch") {
            run_mode = RunMode::PresentModeSwitch;
        } else if (arg == "--present-active-cycle") {
            run_mode = RunMode::PresentActiveCycle;
        } else if (arg == "--present-dmabuf") {
            run_mode = RunMode::PresentDmabuf;
        } else if (arg == "--afbc-check") {
            run_mode = RunMode::AfbcCheck;
        } else if (arg == "--scale-check") {
            run_mode = RunMode::ScaleCheck;
        } else if (arg == "--ctm-check") {
            run_mode = RunMode::CtmCheck;
        } else if (arg == "-h" || arg == "--help") {
            usage();
            return 2;
        } else {
            std::fprintf(stderr, "unknown argument: %s\n", arg.c_str());
            usage();
            return 2;
        }
    }

    if (!mindone::kms::probeSupported()) {
        std::fprintf(stderr, "kms-atomic-probe: no Linux DRM UAPI on this build host\n");
        return 1;
    }

    mindone::kms::ProbeReport report;
    std::vector<mindone::kms::AtomicTestCase> tests;
    std::string error;
    bool ok = false;
    switch (run_mode) {
        case RunMode::Present:
            ok = mindone::kms::runPresentTest(device, frames, &report, &tests, &error);
            break;
        case RunMode::PresentPlanes:
            ok = mindone::kms::runPresentPlanesTest(device, planes, frames, &report, &tests,
                                                    &error);
            break;
        case RunMode::PresentModeSwitch:
            ok = mindone::kms::runModeSwitchPresentTest(device, frames, &report, &tests, &error);
            break;
        case RunMode::PresentActiveCycle:
            ok = mindone::kms::runActiveCycleTest(device, &report, &tests, &error);
            break;
        case RunMode::PresentDmabuf:
            ok = mindone::kms::runDmabufPresentTest(device, frames, &report, &tests, &error);
            break;
        case RunMode::AfbcCheck:
            ok = mindone::kms::runAfbcCheck(device, &report, &tests, &error);
            break;
        case RunMode::ScaleCheck:
            ok = mindone::kms::runScaleCheck(device, &report, &tests, &error);
            break;
        case RunMode::CtmCheck:
            ok = mindone::kms::runCtmCheck(device, &report, &tests, &error);
            break;
        case RunMode::TestAtomic:
            ok = mindone::kms::runAtomicTests(device, planes, &report, &tests, &error);
            break;
        case RunMode::Info:
            ok = mindone::kms::probeDevice(device, &report, &error);
            break;
    }
    if (!ok) {
        std::fprintf(stderr, "kms-atomic-probe: %s\n", error.c_str());
        return 1;
    }

    const std::string out = json ? mindone::kms::formatJson(report, tests)
                                 : mindone::kms::formatHuman(report, tests);
    std::fputs(out.c_str(), stdout);
    if (json) {
        std::fputc('\n', stdout);
    }

    for (const auto& t : tests) {
        if (!t.ok) {
            return 1;
        }
    }
    return 0;
}
