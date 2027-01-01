/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#define LOG_TAG "mindone.sensors.hf"

#include "HfManagerClient.h"

#if defined(MINDONE_HF_RUST_WIRE)
#include "HfRustCore.h"
#endif

#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <cerrno>
#include <cstring>
#include <ctime>

#include <log/log.h>

namespace mindone {
namespace hf {

namespace {

constexpr const char* kDevPath = "/dev/hf_manager";
constexpr int kOpenRetries = 20;
constexpr int kOpenRetryDelayMs = 100;

int64_t nowMs() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

}

HfManagerClient::~HfManagerClient() {
    if (fd_ >= 0) ::close(fd_);
}

bool HfManagerClient::open() {
    for (int attempt = 0; attempt < kOpenRetries; ++attempt) {
        fd_ = ::open(kDevPath, O_RDWR | O_CLOEXEC);
        if (fd_ >= 0) {
            if (attempt > 0) {
                ALOGI("%s appeared after %d ms", kDevPath, attempt * kOpenRetryDelayMs);
            }
            return true;
        }
        if (errno != ENOENT && errno != EACCES) {
            ALOGE("open(%s) failed: %s", kDevPath, strerror(errno));
            return false;
        }
        usleep(kOpenRetryDelayMs * 1000);
    }
    ALOGE("%s never appeared after %d ms - hf_manager.ko not loaded?", kDevPath,
          kOpenRetries * kOpenRetryDelayMs);
    return false;
}

bool HfManagerClient::queryReady() {
    ioctl_packet packet{};
    packet.sensor_type = SENSOR_TYPE_INVALID;
    if (::ioctl(fd_, HF_MANAGER_REQUEST_READY_STATUS, &packet) < 0) {
        ALOGE("HF_MANAGER_REQUEST_READY_STATUS failed: %s", strerror(errno));
        return false;
    }
    return packet.status;
}

bool HfManagerClient::queryRegistered(uint8_t sensorType) {
    ioctl_packet packet{};
    packet.sensor_type = sensorType;
    if (::ioctl(fd_, HF_MANAGER_REQUEST_REGISTER_STATUS, &packet) < 0) {
        return false;
    }
    return packet.status;
}

bool HfManagerClient::querySensorInfo(uint8_t sensorType, sensor_info* out) {
#if defined(MINDONE_HF_RUST_WIRE)
    if (out == nullptr) return false;
#endif
    ioctl_packet packet{};
    packet.sensor_type = sensorType;
    if (::ioctl(fd_, HF_MANAGER_REQUEST_SENSOR_INFO, &packet) < 0) {
        return false;
    }
    static_assert(sizeof(sensor_info) <= sizeof(packet.byte),
                  "sensor_info must fit in ioctl_packet.byte[64]");
#if defined(MINDONE_HF_RUST_WIRE)
    mindone_hf_decoded_info decoded{};
    const int32_t status = mindone_hf_decode_info(reinterpret_cast<const uint8_t*>(packet.byte),
                                                sizeof(sensor_info), &decoded);
    if (status != 0 || decoded.sensor_type != sensorType) return false;
    sensor_info result{};
    result.sensor_type = static_cast<uint8_t>(decoded.sensor_type);
    result.gain = decoded.gain;
    memcpy(result.name, decoded.name, sizeof(result.name));
    memcpy(result.vendor, decoded.vendor, sizeof(result.vendor));
    *out = result;
#else
    memcpy(out, packet.byte, sizeof(sensor_info));
#endif
    return true;
}

int HfManagerClient::countRegisteredSensors() {
    int count = 0;
    for (int t = 1; t < SENSOR_TYPE_SENSOR_MAX; ++t) {
        if (queryRegistered(static_cast<uint8_t>(t))) ++count;
    }
    return count;
}

bool HfManagerClient::waitUntilReady(int timeoutMs, int pollIntervalMs) {
    const int64_t deadline = nowMs() + timeoutMs;
    int lastCount = -1;
    int stableHits = 0;
    while (nowMs() < deadline) {
        bool ready = queryReady();
        int count = countRegisteredSensors();
        ALOGI("hf_manager readiness poll: ready=%d registered_count=%d", ready, count);
        if (ready && count > 0) {
            if (count == lastCount) {
                if (++stableHits >= 2) {
                    ALOGI("hf_manager ready: %d sensors registered", count);
                    return true;
                }
            } else {
                lastCount = count;
                stableHits = 1;
            }
        } else {
            lastCount = -1;
            stableHits = 0;
        }
        usleep(pollIntervalMs * 1000);
    }
    ALOGE("hf_manager NOT ready after %dms (last count=%d) - proceeding anyway, "
          "getSensorsList() may be incomplete",
          timeoutMs, lastCount);
    return false;
}

bool HfManagerClient::setEnable(uint8_t sensorType, bool enabled, int64_t delayNs,
                                 int64_t latencyNs) {
    hf_manager_cmd cmd{};
#if defined(MINDONE_HF_RUST_WIRE)
    const int32_t encoded = mindone_hf_enable_command(sensorType, enabled ? 1 : 0, delayNs,
                                                     latencyNs, reinterpret_cast<uint8_t*>(&cmd),
                                                     sizeof(cmd));
    if (encoded != 0) return false;
#else
    cmd.sensor_type = sensorType;
    cmd.action = enabled ? HF_MANAGER_SENSOR_ENABLE : HF_MANAGER_SENSOR_DISABLE;
    cmd.down_sample = 0;
    hf_manager_batch batch{delayNs, latencyNs};
    cmd.length = sizeof(batch);
    memcpy(cmd.data, &batch, sizeof(batch));
#endif
    ssize_t n = ::write(fd_, &cmd, sizeof(cmd));
    if (n < 0) {
        ALOGE("hf_manager write(ENABLE type=%u en=%d) failed: %s", sensorType, enabled,
              strerror(errno));
        return false;
    }
    return true;
}

bool HfManagerClient::requestFlush(uint8_t sensorType) {
    hf_manager_cmd cmd{};
#if defined(MINDONE_HF_RUST_WIRE)
    const int32_t encoded = mindone_hf_flush_command(sensorType, reinterpret_cast<uint8_t*>(&cmd),
                                                    sizeof(cmd));
    if (encoded != 0) return false;
#else
    cmd.sensor_type = sensorType;
    cmd.action = HF_MANAGER_SENSOR_FLUSH;
    cmd.down_sample = 0;
    cmd.length = 0;
#endif
    ssize_t n = ::write(fd_, &cmd, sizeof(cmd));
    if (n < 0) {
        ALOGE("hf_manager write(FLUSH type=%u) failed: %s", sensorType, strerror(errno));
        return false;
    }
    return true;
}

bool HfManagerClient::configCalibration(uint8_t sensorType, const void* data, uint8_t length) {
    hf_manager_cmd cmd{};
    if (length > sizeof(cmd.data)) {
        ALOGE("hf_manager configCalibration(type=%u): length=%u exceeds cmd.data (%zu)",
              sensorType, length, sizeof(cmd.data));
        return false;
    }
#if defined(MINDONE_HF_RUST_WIRE)
    const int32_t encoded = mindone_hf_calibration_command(sensorType,
                                                          static_cast<const uint8_t*>(data),
                                                          length, reinterpret_cast<uint8_t*>(&cmd),
                                                          sizeof(cmd));
    if (encoded != 0) return false;
#else
    cmd.sensor_type = sensorType;
    cmd.action = HF_MANAGER_SENSOR_CONFIG_CALI;
    cmd.down_sample = 0;
    cmd.length = length;
    if (length > 0) memcpy(cmd.data, data, length);
#endif
    ssize_t n = ::write(fd_, &cmd, sizeof(cmd));
    if (n < 0) {
        ALOGE("hf_manager write(CONFIG_CALI type=%u length=%u) failed: %s", sensorType, length,
              strerror(errno));
        return false;
    }
    return true;
}

bool HfManagerClient::setRawData(uint8_t sensorType, bool enable) {
    hf_manager_cmd cmd{};
#if defined(MINDONE_HF_RUST_WIRE)
    const int32_t encoded = mindone_hf_raw_data_command(
            sensorType, enable ? 1 : 0, reinterpret_cast<uint8_t*>(&cmd), sizeof(cmd));
    if (encoded != 0) return false;
#else
    cmd.sensor_type = sensorType;
    cmd.action = HF_MANAGER_SENSOR_RAWDATA;
    cmd.down_sample = 0;
    cmd.length = 1;
    cmd.data[0] = enable ? 1 : 0;
#endif
    ssize_t n = ::write(fd_, &cmd, sizeof(cmd));
    if (n < 0) {
        ALOGE("hf_manager write(RAWDATA type=%u en=%d) failed: %s", sensorType, enable,
              strerror(errno));
        return false;
    }
    return true;
}

namespace {
bool requestCaliData(int fd, unsigned int ioctlCmd, uint8_t sensorType, bool enable,
                      const char* what) {
    ioctl_packet packet{};
    packet.sensor_type = sensorType;
    packet.status = enable;
    if (::ioctl(fd, ioctlCmd, &packet) < 0) {
        ALOGE("hf_manager %s(type=%u, enable=%d) failed: %s", what, sensorType, enable,
              strerror(errno));
        return false;
    }
    return true;
}
}

bool HfManagerClient::requestBiasReports(uint8_t sensorType, bool enable) {
    return requestCaliData(fd_, HF_MANAGER_REQUEST_BIAS_DATA, sensorType, enable,
                            "REQUEST_BIAS_DATA");
}

bool HfManagerClient::requestCaliReports(uint8_t sensorType, bool enable) {
    return requestCaliData(fd_, HF_MANAGER_REQUEST_CALI_DATA, sensorType, enable,
                            "REQUEST_CALI_DATA");
}

bool HfManagerClient::requestTempReports(uint8_t sensorType, bool enable) {
    return requestCaliData(fd_, HF_MANAGER_REQUEST_TEMP_DATA, sensorType, enable,
                            "REQUEST_TEMP_DATA");
}

bool HfManagerClient::waitAndReadEvents(int timeoutMs, std::vector<hf_manager_event>* out,
                                        int wakeFd) {
    out->clear();
    struct pollfd pfds[2]{};
    pfds[0].fd = fd_;
    pfds[0].events = POLLIN;
    nfds_t nfds = 1;
    if (wakeFd >= 0) {
        pfds[1].fd = wakeFd;
        pfds[1].events = POLLIN;
        nfds = 2;
    }
    int r = ::poll(pfds, nfds, timeoutMs);
    if (r < 0) {
        if (errno == EINTR) return true;
        ALOGE("poll(hf_manager) failed: %s", strerror(errno));
        return false;
    }
    if (r == 0) return true;
    if (nfds == 2) {
        if (pfds[1].revents & POLLIN) {
            uint8_t drain[64];
            while (::read(wakeFd, drain, sizeof(drain)) > 0) {
            }
        } else if (pfds[1].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            ALOGE("poll(hf_manager wake) returned error revents=0x%x", pfds[1].revents);
            return false;
        }
    }
    if (pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
        ALOGE("poll(hf_manager) returned error revents=0x%x", pfds[0].revents);
        return false;
    }
    if (!(pfds[0].revents & POLLIN)) return true;

    constexpr size_t kBatch = 64;
    constexpr size_t kMaxEvents = 128;
    constexpr size_t kMaxReads = 16;
    if (readBuf_.size() < kBatch) {
        readBuf_.resize(kBatch);
    }
    for (size_t reads = 0; reads < kMaxReads && out->size() < kMaxEvents; ++reads) {
        size_t capacity = kMaxEvents - out->size();
        if (capacity > kBatch) capacity = kBatch;
        const size_t bytes = capacity * sizeof(hf_manager_event);
        ssize_t n = ::read(fd_, readBuf_.data(), bytes);
        if (n < 0) {
            if (errno == EINTR) continue;
            ALOGE("read(hf_manager) failed: %s", strerror(errno));
            out->clear();
            return false;
        }
        if (n == 0) break;
        if (static_cast<size_t>(n) > bytes ||
            static_cast<size_t>(n) % sizeof(hf_manager_event) != 0) {
            ALOGE("read(hf_manager) returned invalid record bytes: %zd", n);
            out->clear();
            return false;
        }
        size_t count = static_cast<size_t>(n) / sizeof(hf_manager_event);
#if defined(MINDONE_HF_RUST_WIRE)
        for (size_t index = 0; index < count; ++index) {
            mindone_hf_decoded_event decoded{};
            const int32_t status = mindone_hf_decode_event(
                    reinterpret_cast<const uint8_t*>(&readBuf_[index]), sizeof(hf_manager_event),
                    &decoded);
            if (status != 0) {
                ALOGE("hf_manager returned an invalid event: %d", status);
                out->clear();
                return false;
            }
            hf_manager_event event{};
            event.timestamp = decoded.timestamp_ns;
            event.sensor_type = static_cast<uint8_t>(decoded.sensor_type);
            event.accurancy = static_cast<uint8_t>(decoded.accuracy);
            event.action = static_cast<uint8_t>(decoded.action);
            for (size_t word = 0; word < 16; ++word) event.word[word] = decoded.words[word];
            out->push_back(event);
        }
#else
        out->insert(out->end(), readBuf_.begin(), readBuf_.begin() + count);
#endif
        if (count < capacity) break;
    }
    return true;
}

}
}
