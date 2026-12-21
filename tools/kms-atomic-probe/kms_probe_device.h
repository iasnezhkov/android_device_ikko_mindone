/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "kms_atomic_probe.h"

#include <string>
#include <vector>

namespace mindone::kms {

bool probeSupported();

bool probeDevice(const std::string& path, ProbeReport* out_report, std::string* out_error);

bool runAtomicTests(const std::string& path, uint32_t max_planes, ProbeReport* out_report,
                    std::vector<AtomicTestCase>* out_tests, std::string* out_error);

bool runPresentTest(const std::string& path, uint32_t frames, ProbeReport* out_report,
                    std::vector<AtomicTestCase>* out_tests, std::string* out_error);

bool runPresentPlanesTest(const std::string& path, uint32_t max_planes, uint32_t frames,
                          ProbeReport* out_report, std::vector<AtomicTestCase>* out_tests,
                          std::string* out_error);

bool runModeSwitchPresentTest(const std::string& path, uint32_t frames_per_mode,
                              ProbeReport* out_report, std::vector<AtomicTestCase>* out_tests,
                              std::string* out_error);

bool runActiveCycleTest(const std::string& path, ProbeReport* out_report,
                        std::vector<AtomicTestCase>* out_tests, std::string* out_error);

bool runDmabufPresentTest(const std::string& path, uint32_t frames, ProbeReport* out_report,
                          std::vector<AtomicTestCase>* out_tests, std::string* out_error);

bool runAfbcCheck(const std::string& path, ProbeReport* out_report,
                  std::vector<AtomicTestCase>* out_tests, std::string* out_error);

bool runScaleCheck(const std::string& path, ProbeReport* out_report,
                   std::vector<AtomicTestCase>* out_tests, std::string* out_error);

bool runCtmCheck(const std::string& path, ProbeReport* out_report,
                 std::vector<AtomicTestCase>* out_tests, std::string* out_error);

}
