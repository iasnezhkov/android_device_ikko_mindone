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
                 "                    OUT_FENCE_PTR and reports fence signalling latency\n");
}

}

int main(int argc, char** argv) {
    std::string device = "/dev/dri/card0";
    bool json = false;
    bool test_atomic = false;
    bool present_test = false;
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
            test_atomic = false;
            present_test = false;
        } else if (arg == "--test-atomic") {
            test_atomic = true;
        } else if (arg == "--present-test") {
            present_test = true;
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
    if (present_test) {
        ok = mindone::kms::runPresentTest(device, frames, &report, &tests, &error);
    } else if (test_atomic) {
        ok = mindone::kms::runAtomicTests(device, planes, &report, &tests, &error);
    } else {
        ok = mindone::kms::probeDevice(device, &report, &error);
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
