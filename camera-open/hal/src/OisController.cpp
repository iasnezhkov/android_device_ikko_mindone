/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/hal/OisController.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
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

OisController::~OisController() {
    stopPolling();
}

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
            last_mode_str_ = "center";
            return Status::Ok();
        }
        return Status::Error(ErrorCode::IoError, "failed writing OIS mode to " + path);
    }
    current_mode_ = mapped;
    last_mode_str_ = mode_str;
    return Status::Ok();
}

void OisController::invalidateModeCache() {
    std::lock_guard<std::mutex> lock(mu_);
    last_mode_str_.clear();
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
    if (last_mode_str_ == mode_str) {
        current_mode_ = mode;
        return Status::Ok();
    }
    std::string path = sysfs_root_ + "/mode";
    if (!writeFileText(path, mode_str + "\n")) {
        return Status::Error(ErrorCode::IoError, "failed writing OIS mode to " + path);
    }
    current_mode_ = mode;
    last_mode_str_ = mode_str;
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

Status OisController::parseTelemetryText(std::string_view text, uint64_t timestamp_ns,
                                         OisRawTelemetry* out_telemetry) {
    if (!out_telemetry) {
        return Status::Error(ErrorCode::InvalidArgument, "out_telemetry is null");
    }
    *out_telemetry = {};
    out_telemetry->timestamp_ns = timestamp_ns > 0ULL ? timestamp_ns : nowBoottimeNs();

    const char* p = text.data();
    const char* end = p + text.size();
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) {
        ++p;
    }
    while (end > p && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) {
        --end;
    }
    if (p == end || (static_cast<size_t>(end - p) == 7U && std::memcmp(p, "offline", 7U) == 0)) {
        out_telemetry->online = false;
        return Status::Ok();
    }

    auto parseI64 = [](const char* vs, const char* ve, int64_t* out_v) -> bool {
        if (vs >= ve) {
            return false;
        }
        char tmp[32];
        const size_t n = static_cast<size_t>(ve - vs);
        if (n >= sizeof(tmp)) {
            return false;
        }
        std::memcpy(tmp, vs, n);
        tmp[n] = '\0';
        char* ep = nullptr;
        errno = 0;
        long long v = std::strtoll(tmp, &ep, 0);
        if (errno != 0 || ep != tmp + n) {
            return false;
        }
        *out_v = static_cast<int64_t>(v);
        return true;
    };
    auto parseU64 = [](const char* vs, const char* ve, uint64_t* out_v) -> bool {
        if (vs >= ve || *vs == '-') {
            return false;
        }
        char tmp[32];
        const size_t n = static_cast<size_t>(ve - vs);
        if (n >= sizeof(tmp)) {
            return false;
        }
        std::memcpy(tmp, vs, n);
        tmp[n] = '\0';
        char* ep = nullptr;
        errno = 0;
        unsigned long long v = std::strtoull(tmp, &ep, 0);
        if (errno != 0 || ep != tmp + n) {
            return false;
        }
        *out_v = static_cast<uint64_t>(v);
        return true;
    };

    bool has_x = false;
    bool has_y = false;
    bool has_tick = false;
    while (p < end) {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) {
            ++p;
        }
        const char* ts = p;
        while (p < end && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
            ++p;
        }
        const char* te = p;
        const char* eq = static_cast<const char*>(std::memchr(ts, '=', static_cast<size_t>(te - ts)));
        if (!eq || eq == ts || eq + 1 >= te) {
            continue;
        }
        const size_t klen = static_cast<size_t>(eq - ts);
        const char* vs = eq + 1;
        int64_t sv = 0;
        uint64_t uv = 0;
        if (klen == 2U && std::memcmp(ts, "id", 2U) == 0 && parseU64(vs, te, &uv)) {
            out_telemetry->chip_id = static_cast<uint16_t>(uv & 0xFFFFU);
        } else if (((klen == 1U && ts[0] == 'x') || (klen == 2U && std::memcmp(ts, "px", 2U) == 0)) &&
                   parseI64(vs, te, &sv)) {
            out_telemetry->px = static_cast<int16_t>(std::clamp<int64_t>(sv, -32768, 32767));
            has_x = true;
        } else if (((klen == 1U && ts[0] == 'y') || (klen == 2U && std::memcmp(ts, "py", 2U) == 0)) &&
                   parseI64(vs, te, &sv)) {
            out_telemetry->py = static_cast<int16_t>(std::clamp<int64_t>(sv, -32768, 32767));
            has_y = true;
        } else if (klen == 2U && std::memcmp(ts, "gx", 2U) == 0 && parseI64(vs, te, &sv)) {
            out_telemetry->gx = static_cast<int16_t>(std::clamp<int64_t>(sv, -32768, 32767));
        } else if (klen == 2U && std::memcmp(ts, "gy", 2U) == 0 && parseI64(vs, te, &sv)) {
            out_telemetry->gy = static_cast<int16_t>(std::clamp<int64_t>(sv, -32768, 32767));
        } else if (klen == 2U && std::memcmp(ts, "fx", 2U) == 0 && parseU64(vs, te, &uv)) {
            out_telemetry->fx = static_cast<uint32_t>(uv & 0xFFFFFFFFULL);
        } else if (klen == 2U && std::memcmp(ts, "fy", 2U) == 0 && parseU64(vs, te, &uv)) {
            out_telemetry->fy = static_cast<uint32_t>(uv & 0xFFFFFFFFULL);
        } else if (klen == 4U && std::memcmp(ts, "tick", 4U) == 0 && parseU64(vs, te, &uv)) {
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

void OisController::pushRingSample(const OisRawTelemetry& sample) {
    const size_t head = ring_head_.load(std::memory_order_relaxed);
    const size_t next = (head + 1U) & (kRingCapacity - 1U);
    if (next == ring_tail_.load(std::memory_order_acquire)) {
        dropped_samples_.fetch_add(1ULL, std::memory_order_relaxed);
        return;
    }
    ring_[head] = sample;
    ring_head_.store(next, std::memory_order_release);
}

void OisController::pollLoop(uint32_t target_hz) {
    const uint32_t clamped_hz = std::clamp(target_hz, 10U, 500U);
    const auto period = std::chrono::microseconds(1000000U / clamped_hz);
    const std::string pos_path = sysfs_root_ + "/pos_xy";
    const std::string tel_path = sysfs_root_ + "/telemetry";
    int poll_fd = ::open(pos_path.c_str(), O_RDONLY | O_CLOEXEC);
    bool using_pos = (poll_fd >= 0);
    if (poll_fd < 0) {
        poll_fd = ::open(tel_path.c_str(), O_RDONLY | O_CLOEXEC);
    }
    char buf[256];
    auto next_tick = std::chrono::steady_clock::now();
    while (poll_running_.load(std::memory_order_acquire)) {
        OisRawTelemetry raw;
        Status st;
        if (poll_fd >= 0) {
            const ssize_t n = ::pread(poll_fd, buf, sizeof(buf) - 1U, 0);
            if (n > 0) {
                buf[n] = '\0';
                st = parseTelemetryText(std::string_view(buf, static_cast<size_t>(n)), 0ULL, &raw);
            } else {
                ::close(poll_fd);
                poll_fd = -1;
                st = Status::Error(ErrorCode::IoError, "OIS pread failed");
            }
        } else {
            poll_fd = ::open(pos_path.c_str(), O_RDONLY | O_CLOEXEC);
            using_pos = (poll_fd >= 0);
            if (poll_fd < 0) {
                poll_fd = ::open(tel_path.c_str(), O_RDONLY | O_CLOEXEC);
            }
            if (poll_fd >= 0) {
                const ssize_t n = ::pread(poll_fd, buf, sizeof(buf) - 1U, 0);
                if (n > 0) {
                    buf[n] = '\0';
                    st = parseTelemetryText(std::string_view(buf, static_cast<size_t>(n)), 0ULL,
                                            &raw);
                } else {
                    ::close(poll_fd);
                    poll_fd = -1;
                    st = Status::Error(ErrorCode::IoError, "OIS pread failed");
                }
            } else {
                st = readTelemetry(&raw, 0ULL);
            }
        }
        (void)using_pos;
        total_reads_.fetch_add(1ULL, std::memory_order_relaxed);
        if (st.ok()) {
            if (raw.online) {
                online_samples_.fetch_add(1ULL, std::memory_order_relaxed);
                pushRingSample(raw);
            }
        } else {
            error_reads_.fetch_add(1ULL, std::memory_order_relaxed);
        }
        next_tick += period;
        auto now = std::chrono::steady_clock::now();
        if (next_tick > now) {
            std::this_thread::sleep_until(next_tick);
        } else {
            next_tick = now;
        }
    }
    if (poll_fd >= 0) {
        ::close(poll_fd);
    }
}

Status OisController::startPolling(uint32_t target_hz) {
    std::lock_guard<std::mutex> lock(mu_);
    if (poll_running_.load(std::memory_order_acquire) || poll_thread_.joinable()) {
        return Status::Ok();
    }
    ring_head_.store(0U, std::memory_order_relaxed);
    ring_tail_.store(0U, std::memory_order_relaxed);
    total_reads_.store(0ULL, std::memory_order_relaxed);
    online_samples_.store(0ULL, std::memory_order_relaxed);
    error_reads_.store(0ULL, std::memory_order_relaxed);
    dropped_samples_.store(0ULL, std::memory_order_relaxed);
    poll_start_ns_.store(nowBoottimeNs(), std::memory_order_release);
    poll_running_.store(true, std::memory_order_release);
    poll_thread_ = std::thread(&OisController::pollLoop, this, target_hz);
    return Status::Ok();
}

void OisController::stopPolling() {
    std::thread to_join;
    {
        std::lock_guard<std::mutex> lock(mu_);
        poll_running_.store(false, std::memory_order_release);
        if (poll_thread_.joinable()) {
            to_join = std::move(poll_thread_);
        }
    }
    if (to_join.joinable()) {
        to_join.join();
    }
}

bool OisController::isPolling() const {
    return poll_running_.load(std::memory_order_acquire);
}

size_t OisController::drainTelemetry(std::vector<OisRawTelemetry>* out_samples) {
    std::lock_guard<std::mutex> lock(drain_mu_);
    size_t count = 0U;
    size_t tail = ring_tail_.load(std::memory_order_relaxed);
    const size_t head = ring_head_.load(std::memory_order_acquire);
    while (tail != head) {
        if (out_samples) {
            out_samples->push_back(ring_[tail]);
        }
        tail = (tail + 1U) & (kRingCapacity - 1U);
        ++count;
    }
    ring_tail_.store(tail, std::memory_order_release);
    return count;
}

size_t OisController::feedEisFromRing(VideoEisPipeline* eis) {
    std::vector<OisRawTelemetry> batch;
    batch.reserve(64U);
    size_t n = drainTelemetry(&batch);
    if (eis) {
        for (const auto& s : batch) {
            if (s.online) {
                eis->pushOisSample(toEisSample(s, rad_per_lsb_));
            }
        }
    }
    return n;
}

OisPollStats OisController::pollStats() const {
    OisPollStats stats;
    stats.total_reads = total_reads_.load(std::memory_order_relaxed);
    stats.online_samples = online_samples_.load(std::memory_order_relaxed);
    stats.error_reads = error_reads_.load(std::memory_order_relaxed);
    stats.dropped_samples = dropped_samples_.load(std::memory_order_relaxed);
    const uint64_t now = nowBoottimeNs();
    const uint64_t start_ns = poll_start_ns_.load(std::memory_order_acquire);
    if (start_ns > 0ULL && now > start_ns) {
        double sec = static_cast<double>(now - start_ns) * 1e-9;
        if (sec > 0.0) {
            stats.effective_hz = static_cast<double>(stats.total_reads) / sec;
        }
    }
    return stats;
}

}
