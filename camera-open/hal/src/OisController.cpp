/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/hal/OisController.h"

#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace mindone::cam::hal {

namespace {

uint64_t nowBoottimeNs() {
#if defined(CLOCK_BOOTTIME)
    struct timespec ts{};
    if (clock_gettime(CLOCK_BOOTTIME, &ts) == 0) {
        return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL +
               static_cast<uint64_t>(ts.tv_nsec);
    }
#endif
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

std::string trimWhitespace(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) {
        ++a;
    }
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) {
        --b;
    }
    return s.substr(a, b - a);
}

bool readFileText(const std::string& path, std::string* out) {
    std::ifstream f(path);
    if (!f.is_open()) {
        return false;
    }
    std::ostringstream oss;
    oss << f.rdbuf();
    *out = oss.str();
    return true;
}

bool writeFileText(const std::string& path, const std::string& value) {
    std::ofstream f(path, std::ios::trunc);
    if (!f.is_open()) {
        return false;
    }
    f << value;
    f.flush();
    return f.good();
}

bool parseSignedInt(const std::string& v, int64_t* out) {
    if (v.empty()) return false;
    char* end = nullptr;
    long long parsed = std::strtoll(v.c_str(), &end, 0);
    if (end == v.c_str() || *end != '\0') return false;
    *out = static_cast<int64_t>(parsed);
    return true;
}

bool parseUnsignedInt(const std::string& v, uint64_t* out) {
    if (v.empty()) return false;
    char* end = nullptr;
    unsigned long long parsed = std::strtoull(v.c_str(), &end, 0);
    if (end == v.c_str() || *end != '\0') return false;
    *out = static_cast<uint64_t>(parsed);
    return true;
}

}

OisController::OisController(std::string sysfs_root, float rad_per_lsb)
    : sysfs_root_(std::move(sysfs_root)), rad_per_lsb_(rad_per_lsb) {}

bool OisController::isAvailable() const {
    std::string mode_path = sysfs_root_ + "/mode";
    std::error_code ec;
    if (!std::filesystem::exists(mode_path, ec) || ec) {
        return false;
    }
    return ::access(mode_path.c_str(), R_OK | W_OK) == 0;
}

const char* OisController::modeToSysfsString(OisRequestMode mode) {
    switch (mode) {
        case OisRequestMode::Off:
            return "off";
        case OisRequestMode::Center:
            return "center";
        case OisRequestMode::StabilizeStill:
        case OisRequestMode::StabilizeVideo:
            return "ois";
    }
    return "off";
}

uint8_t OisController::toAndroidOisMode(OisRequestMode mode) {
    switch (mode) {
        case OisRequestMode::StabilizeStill:
        case OisRequestMode::StabilizeVideo:
            return 1U;
        case OisRequestMode::Off:
        case OisRequestMode::Center:
            return 0U;
    }
    return 0U;
}

Status OisController::setModeString(const std::string& mode_str) {
    OisRequestMode mapped = OisRequestMode::Off;
    bool allow_center_fallback = false;
    if (mode_str == "off") {
        mapped = OisRequestMode::Off;
    } else if (mode_str == "center") {
        mapped = OisRequestMode::Center;
    } else if (mode_str == "lock") {
        mapped = OisRequestMode::Center;
        allow_center_fallback = true;
    } else if (mode_str == "ois") {
        mapped = OisRequestMode::StabilizeStill;
    } else {
        return Status::Error(ErrorCode::InvalidArgument, "unsupported OIS mode: " + mode_str);
    }

    std::lock_guard<std::mutex> lock(mu_);
    std::string path = sysfs_root_ + "/mode";
    if (!writeFileText(path, mode_str + "\n")) {
        if (allow_center_fallback && writeFileText(path, "center\n")) {
            current_mode_ = mapped;
            return Status::Ok();
        }
        return Status::Error(ErrorCode::IoError, "failed writing OIS mode to " + path);
    }
    current_mode_ = mapped;
    return Status::Ok();
}

Status OisController::setAndroidOisMode(uint8_t android_ois_mode, bool video_active) {
    if (android_ois_mode == 1U) {
        return setMode(video_active ? OisRequestMode::StabilizeVideo
                                    : OisRequestMode::StabilizeStill);
    }
    return setMode(OisRequestMode::Center);
}

Status OisController::setMode(OisRequestMode mode) {
    const std::string mode_str = modeToSysfsString(mode);
    std::lock_guard<std::mutex> lock(mu_);
    std::string path = sysfs_root_ + "/mode";
    if (!writeFileText(path, mode_str + "\n")) {
        return Status::Error(ErrorCode::IoError, "failed writing OIS mode to " + path);
    }
    current_mode_ = mode;
    return Status::Ok();
}

OisRequestMode OisController::currentMode() const {
    std::lock_guard<std::mutex> lock(mu_);
    return current_mode_;
}

Status OisController::readModeString(std::string* out_mode) const {
    if (!out_mode) {
        return Status::Error(ErrorCode::InvalidArgument, "out_mode is null");
    }
    std::string text;
    std::string path = sysfs_root_ + "/mode";
    if (!readFileText(path, &text)) {
        return Status::Error(ErrorCode::IoError, "failed reading OIS mode from " + path);
    }
    *out_mode = trimWhitespace(text);
    return Status::Ok();
}

Status OisController::parseStatusText(const std::string& text, OisStatusSnapshot* out_status) {
    if (!out_status) {
        return Status::Error(ErrorCode::InvalidArgument, "out_status is null");
    }
    *out_status = {};
    std::istringstream iss(text);
    std::string tok;
    bool saw_field = false;
    while (iss >> tok) {
        size_t eq = tok.find('=');
        if (eq == std::string::npos || eq == 0 || eq + 1 >= tok.size()) {
            continue;
        }
        std::string key = tok.substr(0, eq);
        std::string val = tok.substr(eq + 1);
        int64_t sv = 0;
        uint64_t uv = 0;
        if (key == "powered" && parseSignedInt(val, &sv)) {
            out_status->powered = (sv != 0);
            saw_field = true;
        } else if (key == "ready" && parseSignedInt(val, &sv)) {
            out_status->ready = (sv != 0);
            saw_field = true;
        } else if (key == "sensor_idx" && parseSignedInt(val, &sv)) {
            out_status->sensor_idx = static_cast<int32_t>(sv);
            saw_field = true;
        } else if (key == "chip_id" && parseUnsignedInt(val, &uv)) {
            out_status->chip_id = static_cast<uint16_t>(uv & 0xFFFFU);
            saw_field = true;
        } else if (key == "target") {
            out_status->target_mode = val;
            saw_field = true;
        } else if (key == "active") {
            out_status->active_mode = val;
            saw_field = true;
        } else if (key == "reg0a" && parseUnsignedInt(val, &uv)) {
            out_status->reg0a = static_cast<uint16_t>(uv & 0xFFFFU);
            saw_field = true;
        } else if (key == "reg26" && parseUnsignedInt(val, &uv)) {
            out_status->reg26 = static_cast<uint16_t>(uv & 0xFFFFU);
            saw_field = true;
        } else if (key == "boot_ms" && parseSignedInt(val, &sv)) {
            out_status->boot_ms = sv;
            saw_field = true;
        } else if (key == "err" && parseSignedInt(val, &sv)) {
            out_status->last_err = static_cast<int32_t>(sv);
            saw_field = true;
        }
    }
    if (!saw_field) {
        return Status::Error(ErrorCode::UnsupportedFormat, "unrecognized OIS status format");
    }
    return Status::Ok();
}

Status OisController::parseTelemetryText(const std::string& text, uint64_t timestamp_ns,
                                         OisRawTelemetry* out_telemetry) {
    if (!out_telemetry) {
        return Status::Error(ErrorCode::InvalidArgument, "out_telemetry is null");
    }
    *out_telemetry = {};
    out_telemetry->timestamp_ns = timestamp_ns > 0ULL ? timestamp_ns : nowBoottimeNs();

    std::string trimmed = trimWhitespace(text);
    if (trimmed.empty() || trimmed == "offline") {
        out_telemetry->online = false;
        return Status::Ok();
    }

    std::istringstream iss(trimmed);
    std::string tok;
    bool has_x = false;
    bool has_y = false;
    bool has_tick = false;
    while (iss >> tok) {
        size_t eq = tok.find('=');
        if (eq == std::string::npos || eq == 0 || eq + 1 >= tok.size()) {
            continue;
        }
        std::string key = tok.substr(0, eq);
        std::string val = tok.substr(eq + 1);
        int64_t sv = 0;
        uint64_t uv = 0;
        if (key == "id" && parseUnsignedInt(val, &uv)) {
            out_telemetry->chip_id = static_cast<uint16_t>(uv & 0xFFFFU);
        } else if ((key == "x" || key == "px") && parseSignedInt(val, &sv)) {
            out_telemetry->px = static_cast<int16_t>(std::clamp<int64_t>(sv, -32768, 32767));
            has_x = true;
        } else if ((key == "y" || key == "py") && parseSignedInt(val, &sv)) {
            out_telemetry->py = static_cast<int16_t>(std::clamp<int64_t>(sv, -32768, 32767));
            has_y = true;
        } else if (key == "gx" && parseSignedInt(val, &sv)) {
            out_telemetry->gx = static_cast<int16_t>(std::clamp<int64_t>(sv, -32768, 32767));
        } else if (key == "gy" && parseSignedInt(val, &sv)) {
            out_telemetry->gy = static_cast<int16_t>(std::clamp<int64_t>(sv, -32768, 32767));
        } else if (key == "fx" && parseUnsignedInt(val, &uv)) {
            out_telemetry->fx = static_cast<uint32_t>(uv & 0xFFFFFFFFULL);
        } else if (key == "fy" && parseUnsignedInt(val, &uv)) {
            out_telemetry->fy = static_cast<uint32_t>(uv & 0xFFFFFFFFULL);
        } else if (key == "tick" && parseUnsignedInt(val, &uv)) {
            out_telemetry->tick = static_cast<uint32_t>(uv & 0xFFFFFFFFULL);
            has_tick = true;
        }
    }
    if (!has_x || !has_y || !has_tick) {
        return Status::Error(ErrorCode::UnsupportedFormat, "incomplete OIS telemetry record");
    }
    out_telemetry->online = true;
    return Status::Ok();
}

Status OisController::readStatus(OisStatusSnapshot* out_status) const {
    std::string text;
    std::string path = sysfs_root_ + "/status";
    if (!readFileText(path, &text)) {
        return Status::Error(ErrorCode::IoError, "failed reading OIS status from " + path);
    }
    return parseStatusText(text, out_status);
}

Status OisController::readTelemetry(OisRawTelemetry* out_telemetry, uint64_t timestamp_ns) const {
    std::string text;
    std::string path = sysfs_root_ + "/telemetry";
    if (!readFileText(path, &text)) {
        return Status::Error(ErrorCode::IoError, "failed reading OIS telemetry from " + path);
    }
    return parseTelemetryText(text, timestamp_ns, out_telemetry);
}

OisTelemetrySample OisController::toEisSample(const OisRawTelemetry& raw, float rad_per_lsb) {
    OisTelemetrySample sample;
    sample.timestamp_ns = raw.timestamp_ns;
    sample.pos_x_rad = static_cast<float>(raw.px) * rad_per_lsb;
    sample.pos_y_rad = static_cast<float>(raw.py) * rad_per_lsb;
    return sample;
}

Status OisController::pollAndFeedEis(VideoEisPipeline* eis, uint64_t timestamp_ns,
                                     OisRawTelemetry* out_telemetry) const {
    OisRawTelemetry raw;
    Status st = readTelemetry(&raw, timestamp_ns);
    if (!st.ok()) {
        return st;
    }
    if (out_telemetry) {
        *out_telemetry = raw;
    }
    if (raw.online && eis) {
        eis->pushOisSample(toEisSample(raw, rad_per_lsb_));
    }
    return Status::Ok();
}

}
