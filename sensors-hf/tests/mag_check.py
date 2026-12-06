#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path


def make_log_shim():
    h = "#"
    return "\n".join([
        f"{h}pragma once",
        f"{h}define ALOGI(...) ((void)0)",
        f"{h}define ALOGW(...) ((void)0)",
        f"{h}define ALOGE(...) ((void)0)",
        f"{h}define ALOGD(...) ((void)0)",
        "",
    ])


def make_ioctl_shim():
    h = "#"
    return "\n".join([
        f"{h}pragma once",
        f"{h}define _IOC_NONE 0U",
        f"{h}define _IOC_WRITE 1U",
        f"{h}define _IOC_READ 2U",
        f"{h}define _IOC(d,t,n,s) (((d)<<30)|((s)<<16)|((t)<<8)|(n))",
        f"{h}define _IO(t,n) _IOC(0,(t),(n),0)",
        f"{h}define _IOW(t,n,s) _IOC(1,(t),(n),sizeof(s))",
        f"{h}define _IOR(t,n,s) _IOC(2,(t),(n),sizeof(s))",
        f"{h}define _IOWR(t,n,s) _IOC(3,(t),(n),sizeof(s))",
        "",
    ])


def make_sensor_type_shim():
    h = "#"
    return "\n".join([
        f"{h}pragma once",
        f"{h}include <cstdint>",
        "namespace aidl::android::hardware::sensors {",
        "enum class SensorType : int32_t {",
        "    ACCELEROMETER = 1,",
        "    MAGNETIC_FIELD = 2,",
        "    ORIENTATION = 3,",
        "    GYROSCOPE = 4,",
        "    LIGHT = 5,",
        "    PRESSURE = 6,",
        "    PROXIMITY = 8,",
        "    GRAVITY = 9,",
        "    LINEAR_ACCELERATION = 10,",
        "    ROTATION_VECTOR = 11,",
        "    RELATIVE_HUMIDITY = 12,",
        "    AMBIENT_TEMPERATURE = 13,",
        "    MAGNETIC_FIELD_UNCALIBRATED = 14,",
        "    GAME_ROTATION_VECTOR = 15,",
        "    GYROSCOPE_UNCALIBRATED = 16,",
        "    SIGNIFICANT_MOTION = 17,",
        "    STEP_DETECTOR = 18,",
        "    STEP_COUNTER = 19,",
        "    GEOMAGNETIC_ROTATION_VECTOR = 20,",
        "    HEART_RATE = 21,",
        "    TILT_DETECTOR = 22,",
        "    WAKE_GESTURE = 23,",
        "    GLANCE_GESTURE = 24,",
        "    PICK_UP_GESTURE = 25,",
        "    WRIST_TILT_GESTURE = 26,",
        "    DEVICE_ORIENTATION = 27,",
        "    POSE_6DOF = 28,",
        "    STATIONARY_DETECT = 29,",
        "    MOTION_DETECT = 30,",
        "    HEART_BEAT = 31,",
        "    LOW_LATENCY_OFFBODY_DETECT = 34,",
        "    ACCELEROMETER_UNCALIBRATED = 35,",
        "};",
        "}",
        "",
    ])


def make_sensor_info_shim():
    h = "#"
    return "\n".join([
        f"{h}pragma once",
        f"{h}include <cstdint>",
        f"{h}include <string>",
        f'{h}include "SensorType.h"',
        "namespace aidl::android::hardware::sensors {",
        "struct SensorInfo {",
        "    static constexpr int32_t SENSOR_FLAG_BITS_WAKE_UP = 1;",
        "    static constexpr int32_t SENSOR_FLAG_BITS_CONTINUOUS_MODE = 0;",
        "    static constexpr int32_t SENSOR_FLAG_BITS_ON_CHANGE_MODE = 2;",
        "    static constexpr int32_t SENSOR_FLAG_BITS_ONE_SHOT_MODE = 4;",
        "    static constexpr int32_t SENSOR_FLAG_BITS_SPECIAL_REPORTING_MODE = 6;",
        "    int32_t sensorHandle;",
        "    std::string name;",
        "    std::string vendor;",
        "    int32_t version;",
        "    SensorType type;",
        "    std::string typeAsString;",
        "    float maxRange;",
        "    float resolution;",
        "    float power;",
        "    int32_t minDelayUs;",
        "    int32_t fifoReservedEventCount;",
        "    int32_t fifoMaxEventCount;",
        "    std::string requiredPermission;",
        "    int32_t maxDelayUs;",
        "    int32_t flags;",
        "};",
        "}",
        "",
    ])


def main():
    parser = argparse.ArgumentParser(description="Host verification for MagCalibrator and SensorTypeMap")
    parser.add_argument("--cxx", default=os.environ.get("CXX", "clang++"))
    parser.add_argument("--spin-log", default="")
    args = parser.parse_args()

    source = Path(__file__).resolve().parent.parent
    repo = source.parents[3]
    spin_log = args.spin_log
    if not spin_log:
        candidate = repo / "logs/session-20261206/compass-spin/spin-nocase.txt"
        if candidate.is_file():
            spin_log = str(candidate)

    with tempfile.TemporaryDirectory(prefix="mindone-sensors-mag-") as directory:
        out = Path(directory)
        (out / "log").mkdir()
        (out / "log/log.h").write_text(make_log_shim())
        (out / "linux").mkdir()
        (out / "linux/ioctl.h").write_text(make_ioctl_shim())
        aidl_dir = out / "aidl/android/hardware/sensors"
        aidl_dir.mkdir(parents=True)
        (aidl_dir / "SensorType.h").write_text(make_sensor_type_shim())
        (aidl_dir / "SensorInfo.h").write_text(make_sensor_info_shim())
        binary = out / "mag_test"
        cmd = [
            args.cxx,
            "-std=c++17",
            "-O2",
            "-g",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-fsanitize=address,undefined",
            "-I", str(out),
            "-I", str(source),
            str(source / "MagCalibrator.cpp"),
            str(source / "NvcfgJson.cpp"),
            str(source / "SensorTypeMap.cpp"),
            str(source / "tests/mag.cpp"),
            "-o", str(binary),
        ]
        subprocess.run(cmd, check=True, timeout=60)
        (out / "nvcfg").mkdir()
        persist = out / "nvcfg/mag_bias_ap.json"
        run_cmd = [str(binary), str(persist)]
        if spin_log:
            run_cmd.append(spin_log)
        res = subprocess.run(run_cmd, check=False, capture_output=True, text=True, timeout=60)
        if res.stdout:
            sys.stdout.write(res.stdout)
        if res.stderr:
            sys.stderr.write(res.stderr)
        if res.returncode != 0:
            raise SystemExit(res.returncode)


if __name__ == "__main__":
    main()
