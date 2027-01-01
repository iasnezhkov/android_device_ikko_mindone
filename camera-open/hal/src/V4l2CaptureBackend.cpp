/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/hal/V4l2CaptureBackend.h"
#include "mindone/cam/RawUnpacker.h"
#include "mindone/cam/TileWorkerPool.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/stat.h>
#if defined(__linux__)
#include <sys/sysmacros.h>
#else
#include <sys/types.h>
#endif
#include <unistd.h>

namespace mindone::cam::hal {

namespace {

namespace fs = std::filesystem;

constexpr uint32_t kSeninfPadSink = 0U;
constexpr uint32_t kSeninfPadSrcRaw = 1U;
constexpr uint32_t kSeninfPadSrcPdaf = 2U;
constexpr uint32_t kSeninfPadSrcCamA = 3U;
constexpr uint32_t kImx766MinShutter = 30U;
constexpr uint32_t kImx766MaxFll = 0xFFFCU;
constexpr uint32_t kImx766ShutterMargin = 48U;
constexpr uint32_t kImx766MinGain64 = 64U;
constexpr uint32_t kImx766MaxGainBinned64 = 4096U;
constexpr uint32_t kImx766MaxGainFull64 = 1024U;
constexpr uint32_t kDw9800wMaxFocus = 1023U;
constexpr uint32_t kFlashMinTimeoutUs = 50000U;
constexpr uint32_t kFlashMaxTimeoutUs = 1500000U;
constexpr uint32_t kMaxMediaEntities = 256U;

uint64_t monotonicBoottimeNs() {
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

bool containsSubstring(const char* haystack, const char* needle) {
    return haystack && needle && std::strstr(haystack, needle) != nullptr;
}

class PosixV4l2FdOps : public V4l2FdOps {
  public:
    int open(const char* path, int flags) override { return ::open(path, flags); }

    int close(int fd) override { return ::close(fd); }

    int ioctl(int fd, unsigned long request, void* arg) override {
#if defined(__ANDROID__)
        return ::ioctl(fd, static_cast<int>(request), arg);
#else
        return ::ioctl(fd, request, arg);
#endif
    }

    int poll(struct pollfd* fds, unsigned long nfds, int timeout_ms) override {
        return ::poll(fds, static_cast<nfds_t>(nfds), timeout_ms);
    }

    void* mmap(void* addr, size_t length, int prot, int flags, int fd, off_t offset) override {
        return ::mmap(addr, length, prot, flags, fd, offset);
    }

    int munmap(void* addr, size_t length) override { return ::munmap(addr, length); }

    int lastErrno() const override { return errno; }

    std::string resolveDevNode(uint32_t dev_major, uint32_t dev_minor) const override {
        if (dev_major == 0U && dev_minor == 0U) {
            return {};
        }
        std::string uevent =
            "/sys/dev/char/" + std::to_string(dev_major) + ":" + std::to_string(dev_minor) +
            "/uevent";
        std::error_code ec;
        if (fs::exists(uevent, ec) && !ec) {
            std::ifstream f(uevent);
            if (f.is_open()) {
                std::string line;
                while (std::getline(f, line)) {
                    constexpr const char* kPrefix = "DEVNAME=";
                    if (line.rfind(kPrefix, 0) == 0) {
                        std::string dev = line.substr(std::strlen(kPrefix));
                        while (!dev.empty() && (dev.back() == '\r' || dev.back() == '\n')) {
                            dev.pop_back();
                        }
                        if (!dev.empty()) {
                            return dev[0] == '/' ? dev : ("/dev/" + dev);
                        }
                    }
                }
            }
        }
        auto probePrefix = [&](const char* prefix, uint32_t limit) -> std::string {
            for (uint32_t i = 0; i < limit; ++i) {
                std::string cand = std::string(prefix) + std::to_string(i);
                struct stat st{};
                if (::stat(cand.c_str(), &st) == 0 && S_ISCHR(st.st_mode) &&
                    static_cast<uint32_t>(major(st.st_rdev)) == dev_major &&
                    static_cast<uint32_t>(minor(st.st_rdev)) == dev_minor) {
                    return cand;
                }
            }
            return {};
        };
        if (auto p = probePrefix("/dev/video", 32U); !p.empty()) {
            return p;
        }
        if (auto p = probePrefix("/dev/v4l-subdev", 32U); !p.empty()) {
            return p;
        }
        if (auto p = probePrefix("/dev/media", 8U); !p.empty()) {
            return p;
        }
        return {};
    }

    int64_t boottimeMinusMonotonicNs() const override {
#if defined(CLOCK_BOOTTIME) && defined(CLOCK_MONOTONIC)
        struct timespec mono_a{};
        struct timespec boot{};
        struct timespec mono_b{};
        if (clock_gettime(CLOCK_MONOTONIC, &mono_a) == 0 &&
            clock_gettime(CLOCK_BOOTTIME, &boot) == 0 &&
            clock_gettime(CLOCK_MONOTONIC, &mono_b) == 0) {
            const int64_t ma = static_cast<int64_t>(mono_a.tv_sec) * 1000000000LL +
                               static_cast<int64_t>(mono_a.tv_nsec);
            const int64_t bt = static_cast<int64_t>(boot.tv_sec) * 1000000000LL +
                               static_cast<int64_t>(boot.tv_nsec);
            const int64_t mb = static_cast<int64_t>(mono_b.tv_sec) * 1000000000LL +
                               static_cast<int64_t>(mono_b.tv_nsec);
            const int64_t mono_mid = ma + (mb - ma) / 2LL;
            const int64_t delta = bt - mono_mid;
            return delta > 0LL ? delta : 0LL;
        }
#endif
        return 0LL;
    }
};

void decodePdafMetaBufferImpl(const uint8_t* data, size_t bytes, uint32_t width_bytes,
                              uint32_t height_lines, const std::array<float, 4>& af_roi_norm,
                              PdafRoiSamples* out_pdaf, float dcc_coeff = 18.0f) {
    if (!data || !out_pdaf || bytes < 64U || width_bytes < 5U || height_lines < 4U) {
        return;
    }
    const uint32_t rows =
        std::min<uint32_t>(height_lines, static_cast<uint32_t>(bytes / width_bytes));
    if (rows < 4U) {
        return;
    }
    const uint32_t groups_per_row = width_bytes / 5U;
    const uint32_t raw_px_per_row = groups_per_row * 4U;
    const uint32_t pairs_per_row = raw_px_per_row / 2U;
    if (pairs_per_row < 16U) {
        return;
    }
    const float rx0 = std::isfinite(af_roi_norm[0]) ? std::clamp(af_roi_norm[0], 0.0f, 1.0f) : 0.30f;
    const float ry0 = std::isfinite(af_roi_norm[1]) ? std::clamp(af_roi_norm[1], 0.0f, 1.0f) : 0.30f;
    const float rx1 = std::clamp(std::isfinite(af_roi_norm[2]) ? af_roi_norm[2] : 0.70f, rx0, 1.0f);
    const float ry1 = std::clamp(std::isfinite(af_roi_norm[3]) ? af_roi_norm[3] : 0.70f, ry0, 1.0f);
    const uint32_t min_w = std::min<uint32_t>(48U, pairs_per_row);
    const uint32_t max_w = std::min<uint32_t>(256U, pairs_per_row);
    const uint32_t span_w = static_cast<uint32_t>(
        std::lround((rx1 - rx0) * static_cast<float>(pairs_per_row)));
    const uint32_t roi_w = std::clamp(span_w, min_w, max_w) & ~1U;
    const uint32_t min_h = std::min<uint32_t>(16U, rows);
    const uint32_t max_h = std::min<uint32_t>(128U, rows);
    const uint32_t span_h =
        static_cast<uint32_t>(std::lround((ry1 - ry0) * static_cast<float>(rows)));
    const uint32_t src_roi_h = std::clamp(span_h, min_h, max_h);
    const uint32_t y_stride = std::max<uint32_t>(1U, (src_roi_h + 31U) / 32U);
    const uint32_t roi_h = std::max<uint32_t>(4U, (src_roi_h + y_stride - 1U) / y_stride);
    const float cx = 0.5f * (rx0 + rx1);
    const float cy = 0.5f * (ry0 + ry1);
    const uint32_t max_x_start = pairs_per_row - roi_w;
    const uint32_t max_y_start = rows - src_roi_h;
    const int32_t raw_x_start =
        static_cast<int32_t>(std::lround(cx * static_cast<float>(pairs_per_row) -
                                         0.5f * static_cast<float>(roi_w)));
    const int32_t raw_y_start =
        static_cast<int32_t>(std::lround(cy * static_cast<float>(rows) -
                                         0.5f * static_cast<float>(src_roi_h)));
    const uint32_t x_pair_start = static_cast<uint32_t>(
        std::clamp(raw_x_start, 0, static_cast<int32_t>(max_x_start)));
    const uint32_t y_start = static_cast<uint32_t>(
        std::clamp(raw_y_start, 0, static_cast<int32_t>(max_y_start)));
    out_pdaf->width = roi_w;
    out_pdaf->height = roi_h;
    out_pdaf->dcc_coeff =
        (std::isfinite(dcc_coeff) && dcc_coeff >= 4.0f && dcc_coeff <= 60.0f) ? dcc_coeff : 18.0f;
    out_pdaf->left.resize(static_cast<size_t>(roi_w) * roi_h);
    out_pdaf->right.resize(static_cast<size_t>(roi_w) * roi_h);
    auto unpackRaw10At = [](const uint8_t* row, uint32_t px_idx) -> float {
        const uint32_t g = px_idx >> 2U;
        const uint32_t sub = px_idx & 3U;
        const size_t boff = static_cast<size_t>(g) * 5U;
        const uint16_t hi = static_cast<uint16_t>(row[boff + sub]);
        const uint16_t lo = static_cast<uint16_t>((row[boff + 4U] >> (sub * 2U)) & 3U);
        const uint16_t dn = static_cast<uint16_t>((hi << 2U) | lo);
        return static_cast<float>(dn) * (1.0f / 1023.0f);
    };
    for (uint32_t y = 0; y < roi_h; ++y) {
        const uint32_t src_y = std::min(y_start + y * y_stride, rows - 1U);
        const uint8_t* row_ptr = data + static_cast<size_t>(src_y) * width_bytes;
        for (uint32_t x = 0; x < roi_w; ++x) {
            const uint32_t px0 = (x_pair_start + x) * 2U;
            const size_t idx = static_cast<size_t>(y) * roi_w + x;
            out_pdaf->left[idx] = unpackRaw10At(row_ptr, px0);
            out_pdaf->right[idx] = unpackRaw10At(row_ptr, px0 + 1U);
        }
    }
}

class MediaControllerV4l2Transport : public IV4l2Transport {
  public:
    explicit MediaControllerV4l2Transport(std::shared_ptr<V4l2FdOps> fd_ops)
        : fd_ops_(std::move(fd_ops)) {}

    ~MediaControllerV4l2Transport() override { closeDevices(); }

    struct CachedEntityLinks {
        uint32_t entity_id = 0U;
        uint16_t pads = 0U;
        uint16_t links = 0U;
    };

    struct CachedTopologyEntry {
        std::string media_dev;
        std::string media_model;
        V4l2MediaTopology topology;
        std::vector<CachedEntityLinks> entity_links;
        bool valid = false;
    };

    static std::mutex& topologyCacheMutex() {
        static std::mutex mu;
        return mu;
    }

    static CachedTopologyEntry& topologyCacheEntry() {
        static CachedTopologyEntry entry;
        return entry;
    }

    bool canUseTopologyCache() const {
        return dynamic_cast<const PosixV4l2FdOps*>(fd_ops_.get()) != nullptr;
    }

    Status openDevices(const V4l2DevicePaths& paths) override {
        closeDevices();
        if (!fd_ops_) {
            return Status::Error(ErrorCode::HardwareError, "V4L2 fd ops not provided");
        }
        paths_ = paths;
        dmabuf_slots_ = paths.dmabuf_slots;
        topology_ = {};
        links_.clear();

        media_fd_ = fd_ops_->open(paths_.media_dev.c_str(), O_RDWR | O_CLOEXEC);
        if (media_fd_ < 0) {
            return Status::Error(ErrorCode::IoError,
                                 "failed opening media controller: " + paths_.media_dev);
        }

        struct media_device_info minfo{};
        if (fd_ops_->ioctl(media_fd_, MEDIA_IOC_DEVICE_INFO, &minfo) < 0) {
            closeDevices();
            return Status::Error(ErrorCode::HardwareError, "MEDIA_IOC_DEVICE_INFO failed");
        }
        minfo.driver[sizeof(minfo.driver) - 1U] = '\0';
        minfo.model[sizeof(minfo.model) - 1U] = '\0';
        topology_.media_model = minfo.model;
        uses_mtk_raw10_packing_ =
            containsSubstring(minfo.driver, "mtk-isp6s") ||
            containsSubstring(minfo.model, "mtk-isp6s");

        const bool use_cache = canUseTopologyCache();
        bool loaded_from_cache = false;
        std::vector<CachedEntityLinks> entity_links;
        if (use_cache) {
            std::lock_guard<std::mutex> lk(topologyCacheMutex());
            const auto& cached = topologyCacheEntry();
            if (cached.valid && cached.media_dev == paths_.media_dev &&
                cached.media_model == topology_.media_model) {
                topology_ = cached.topology;
                topology_.link_raw_enabled = false;
                topology_.link_pdaf_enabled = false;
                topology_.link_cama_enabled = false;
                entity_links = cached.entity_links;
                loaded_from_cache = true;
            }
        }
        if (loaded_from_cache) {
            Status lst = enumerateMediaLinks(entity_links);
            if (!lst.ok()) {
                loaded_from_cache = false;
                topology_ = {};
                topology_.media_model = minfo.model;
                links_.clear();
                entity_links.clear();
            }
        }
        if (!loaded_from_cache) {
            Status est = discoverTopology(&entity_links);
            if (!est.ok()) {
                closeDevices();
                return est;
            }
            if (use_cache) {
                std::lock_guard<std::mutex> lk(topologyCacheMutex());
                auto& cached = topologyCacheEntry();
                cached.media_dev = paths_.media_dev;
                cached.media_model = topology_.media_model;
                cached.topology = topology_;
                cached.topology.link_raw_enabled = false;
                cached.topology.link_pdaf_enabled = false;
                cached.topology.link_cama_enabled = false;
                cached.entity_links = entity_links;
                cached.valid = true;
            }
        }

        auto tryOpenNodes = [&]() -> bool {
            const std::string sensor_path =
                !topology_.sensor_dev_node.empty() ? topology_.sensor_dev_node : paths_.sensor_subdev;
            const std::string raw_path =
                !topology_.raw_dev_node.empty() ? topology_.raw_dev_node : paths_.raw_video_dev;
            sensor_fd_ = fd_ops_->open(sensor_path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
            if (sensor_fd_ < 0) {
                return false;
            }
            raw_fd_ = fd_ops_->open(raw_path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
            if (raw_fd_ < 0) {
                (void)fd_ops_->close(sensor_fd_);
                sensor_fd_ = -1;
                return false;
            }
            return true;
        };

        if (!tryOpenNodes()) {
            if (loaded_from_cache) {
                if (use_cache) {
                    std::lock_guard<std::mutex> lk(topologyCacheMutex());
                    topologyCacheEntry().valid = false;
                }
                topology_ = {};
                topology_.media_model = minfo.model;
                links_.clear();
                entity_links.clear();
                Status est = discoverTopology(&entity_links);
                if (!est.ok()) {
                    closeDevices();
                    return est;
                }
                if (use_cache) {
                    std::lock_guard<std::mutex> lk(topologyCacheMutex());
                    auto& cached = topologyCacheEntry();
                    cached.media_dev = paths_.media_dev;
                    cached.media_model = topology_.media_model;
                    cached.topology = topology_;
                    cached.topology.link_raw_enabled = false;
                    cached.topology.link_pdaf_enabled = false;
                    cached.topology.link_cama_enabled = false;
                    cached.entity_links = entity_links;
                    cached.valid = true;
                }
                if (!tryOpenNodes()) {
                    closeDevices();
                    return Status::Error(ErrorCode::IoError,
                                         "failed opening sensor or CAMSV RAW video node");
                }
            } else {
                closeDevices();
                return Status::Error(ErrorCode::IoError,
                                     "failed opening sensor or CAMSV RAW video node");
            }
        }

        const std::string seninf_path =
            !topology_.seninf_dev_node.empty() ? topology_.seninf_dev_node : paths_.seninf_subdev;
        const std::string vcm_path =
            !topology_.vcm_dev_node.empty() ? topology_.vcm_dev_node : paths_.vcm_subdev;
        const std::string flash_path =
            !topology_.flash_dev_node.empty() ? topology_.flash_dev_node : paths_.flash_subdev;

        if (!seninf_path.empty()) {
            seninf_fd_ = fd_ops_->open(seninf_path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        }
        if (!vcm_path.empty()) {
            vcm_fd_ = fd_ops_->open(vcm_path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        }
        if (!flash_path.empty()) {
            flash_fd_ = fd_ops_->open(flash_path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        }

        active_fd_ = raw_fd_;
        warm_standby_ = false;
        resumed_from_warm_standby_ = false;
        buffers_queued_ = false;
        pdaf_buffers_queued_ = false;
        has_last_exposure_ = false;
        has_last_vcm_ = false;
        return Status::Ok();
    }

    Status stopStreamsOnly() {
        invalidateLeaseGuard();
        Status final_st = Status::Ok();
        if (pdaf_streaming_ && pdaf_fd_ >= 0) {
            int mtype = static_cast<int>(V4L2_BUF_TYPE_META_CAPTURE);
            (void)fd_ops_->ioctl(pdaf_fd_, VIDIOC_STREAMOFF, &mtype);
            pdaf_streaming_ = false;
            pdaf_buffers_queued_ = false;
        }
        if (streaming_) {
            int type = static_cast<int>(V4L2_BUF_TYPE_VIDEO_CAPTURE);
            if (fd_ops_->ioctl(active_fd_, VIDIOC_STREAMOFF, &type) < 0) {
                final_st = Status::Error(ErrorCode::HardwareError, "VIDIOC_STREAMOFF failed");
            }
            streaming_ = false;
            buffers_queued_ = false;
        }
        unsubscribeFrameSync();
        return final_st;
    }

    Status enterWarmStandby() override {
        if (!fd_ops_ || media_fd_ < 0 || sensor_fd_ < 0 || raw_fd_ < 0) {
            return Status::Error(ErrorCode::InvalidState, "V4L2 devices not opened");
        }
        Status st = stopStreamsOnly();
        if (!st.ok()) {
            return st;
        }
        if (buffers_allocated_ && active_memory_type_ != V4L2_MEMORY_MMAP) {
            releaseAllBuffers();
        }
        if (vcm_fd_ >= 0) {
            (void)fd_ops_->close(vcm_fd_);
            vcm_fd_ = -1;
            has_last_vcm_ = false;
        }
        warm_standby_ = true;
        resumed_from_warm_standby_ = false;
        return Status::Ok();
    }

    Status resumeFromWarmStandby(const V4l2DevicePaths& paths) override {
        if (!fd_ops_ || media_fd_ < 0 || sensor_fd_ < 0 || raw_fd_ < 0) {
            return openDevices(paths);
        }
        paths_ = paths;
        if (!paths.dmabuf_slots.empty()) {
            dmabuf_slots_ = paths.dmabuf_slots;
        }
        const std::string vcm_path =
            !topology_.vcm_dev_node.empty() ? topology_.vcm_dev_node : paths_.vcm_subdev;
        if (vcm_fd_ < 0 && !vcm_path.empty()) {
            vcm_fd_ = fd_ops_->open(vcm_path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        }
        warm_standby_ = false;
        resumed_from_warm_standby_ = true;
        return Status::Ok();
    }

    bool isWarmStandby() const override { return warm_standby_; }

    Status negotiateFormat(const SensorMode& mode, V4l2NegotiatedFormat* out_fmt) override {
        if (!fd_ops_ || media_fd_ < 0 || sensor_fd_ < 0 || raw_fd_ < 0 || !out_fmt) {
            return Status::Error(ErrorCode::InvalidState, "V4L2 devices not opened");
        }
        const bool was_warm_resume = resumed_from_warm_standby_;
        resumed_from_warm_standby_ = false;
        if (streaming_) {
            Status sst = setStreaming(false);
            if (!sst.ok()) {
                return sst;
            }
        }
        const uint32_t cap_12m =
            (paths_.buffer_count > 8U) ? std::min<uint32_t>(paths_.buffer_count, 12U) : 7U;
        const uint32_t expected_mode_cap =
            (mode.width >= 8192U || mode.height >= 6144U)
                ? 5U
                : ((mode.width >= 4096U && mode.height >= 3072U)
                       ? (video_only_buffers_ ? 4U : cap_12m)
                       : (video_only_buffers_ ? 4U : paths_.buffer_count));
        const uint32_t expected_mmap_bufs =
            std::max<uint32_t>(std::min<uint32_t>(paths_.buffer_count, expected_mode_cap), 3U);
        const bool can_reuse_mmap =
            was_warm_resume && buffers_allocated_ && active_memory_type_ == V4L2_MEMORY_MMAP &&
            paths_.memory_mode == V4l2MemoryMode::Mmap &&
            allocated_non_coherent_ == !skip_cpu_cache_inval_ &&
            mapped_bufs_.size() >= expected_mmap_bufs &&
            active_mode_.id == mode.id && active_mode_.width == mode.width &&
            active_mode_.height == mode.height &&
            active_mode_.is_quad_bayer == mode.is_quad_bayer &&
            active_mode_.has_pdaf == mode.has_pdaf;
        if (can_reuse_mmap) {
            unsubscribeFrameSync();
            bool requeue_ok = true;
            if (!buffers_queued_) {
                for (uint32_t i = 0; i < static_cast<uint32_t>(mapped_bufs_.size()); ++i) {
                    struct v4l2_buffer qbuf{};
                    qbuf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
                    qbuf.memory = V4L2_MEMORY_MMAP;
                    qbuf.index = i;
                    qbuf.length = static_cast<uint32_t>(mapped_bufs_[i].len);
                    qbuf.flags = mmapQueueCacheFlags();
                    if (ioctlRetry(active_fd_, VIDIOC_QBUF, &qbuf) < 0) {
                        requeue_ok = false;
                        break;
                    }
                }
                if (requeue_ok && negotiated_.pdaf_enabled && pdaf_fd_ >= 0 &&
                    !pdaf_bufs_.empty() && !pdaf_buffers_queued_) {
                    for (uint32_t i = 0; i < static_cast<uint32_t>(pdaf_bufs_.size()); ++i) {
                        struct v4l2_buffer qbuf{};
                        qbuf.type = V4L2_BUF_TYPE_META_CAPTURE;
                        qbuf.memory = V4L2_MEMORY_MMAP;
                        qbuf.index = i;
                        qbuf.length = static_cast<uint32_t>(pdaf_bufs_[i].len);
                        if (ioctlRetry(pdaf_fd_, VIDIOC_QBUF, &qbuf) < 0) {
                            requeue_ok = false;
                            break;
                        }
                    }
                    if (requeue_ok) {
                        pdaf_buffers_queued_ = true;
                    }
                }
                if (requeue_ok) {
                    buffers_queued_ = true;
                }
            }
            if (requeue_ok) {
                if (active_mbus_code_ != 0U) {
                    negotiated_.mbus_code = active_mbus_code_;
                }
                if (paths_.subscribe_frame_sync) {
                    subscribeFrameSync();
                }
                *out_fmt = negotiated_;
                return Status::Ok();
            }
        }
        releaseAllBuffers();
        unsubscribeFrameSync();

        V4l2NegotiatedFormat expected = V4l2CaptureBackend::computeFormatForMode(mode);
        expected.memory_mode = paths_.memory_mode;
        expected.mbus_code = V4l2CaptureBackend::mbusCodeForCfa(mode.cfa);

        if (expected.uses_cam_a_bypass) {
            if (full_fd_ < 0) {
                const std::string cama_path = !topology_.cama_dev_node.empty()
                                                  ? topology_.cama_dev_node
                                                  : paths_.raw_full_dev;
                if (!cama_path.empty()) {
                    full_fd_ = fd_ops_->open(cama_path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
                }
            }
            if (full_fd_ < 0) {
                return Status::Error(ErrorCode::NotFound,
                                     "CAM_A 50MP V4L2 node unavailable: " + paths_.raw_full_dev);
            }
            active_fd_ = full_fd_;
            expected.pdaf_enabled = false;
        } else {
            active_fd_ = raw_fd_;
            if (expected.pdaf_enabled && pdaf_fd_ < 0) {
                const std::string pdaf_path = !topology_.pdaf_dev_node.empty()
                                                  ? topology_.pdaf_dev_node
                                                  : paths_.pdaf_meta_dev;
                if (!pdaf_path.empty()) {
                    pdaf_fd_ = fd_ops_->open(pdaf_path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
                }
            }
            if (pdaf_fd_ < 0) {
                expected.pdaf_enabled = false;
            }
        }

        Status lst = configureMediaLinks(expected.uses_cam_a_bypass, expected.pdaf_enabled);
        if (!lst.ok()) {
            return lst;
        }

        Status sst = configureSubdevs(mode, &expected);
        if (!sst.ok()) {
            return sst;
        }
        active_mbus_code_ = expected.mbus_code;

        struct v4l2_format fmt{};
        fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        fmt.fmt.pix.width = expected.width;
        fmt.fmt.pix.height = expected.height;
        fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_SRGGB10P;
        fmt.fmt.pix.bytesperline = expected.bytes_per_line;
        fmt.fmt.pix.sizeimage = expected.image_size;
        fmt.fmt.pix.field = V4L2_FIELD_NONE;
        fmt.fmt.pix.colorspace = V4L2_COLORSPACE_RAW;
        if (fd_ops_->ioctl(active_fd_, VIDIOC_S_FMT, &fmt) < 0) {
            return Status::Error(ErrorCode::HardwareError,
                                 "VIDIOC_S_FMT failed on V4L2 video node");
        }
        expected.width = fmt.fmt.pix.width;
        expected.height = fmt.fmt.pix.height;
        expected.bytes_per_line = fmt.fmt.pix.bytesperline;
        expected.image_size = fmt.fmt.pix.sizeimage;
        expected.fourcc = fmt.fmt.pix.pixelformat;

        if (expected.pdaf_enabled && pdaf_fd_ >= 0) {
            struct v4l2_format mfmt{};
            mfmt.type = V4L2_BUF_TYPE_META_CAPTURE;
            mfmt.fmt.meta.dataformat = V4L2_META_FMT_MTK_PDAF;
            mfmt.fmt.meta.buffersize = mode.pdaf_width_bytes * mode.pdaf_height_lines;
            if (fd_ops_->ioctl(pdaf_fd_, VIDIOC_S_FMT, &mfmt) < 0) {
                expected.pdaf_enabled = false;
            } else {
                pdaf_buffersize_ = mfmt.fmt.meta.buffersize;
            }
        } else {
            pdaf_buffersize_ = 0;
        }

        negotiated_ = expected;
        active_mode_ = mode;

        Status bst = allocateAndQueueVideoBuffers();
        if (!bst.ok()) {
            releaseAllBuffers();
            return bst;
        }
        negotiated_.buffer_count = active_buf_count_;

        if (negotiated_.pdaf_enabled && pdaf_fd_ >= 0) {
            Status pbst = allocateAndQueuePdafBuffers();
            if (!pbst.ok()) {
                releasePdafBuffers();
                negotiated_.pdaf_enabled = false;
            }
        }

        if (paths_.subscribe_frame_sync) {
            subscribeFrameSync();
        }

        *out_fmt = negotiated_;
        return Status::Ok();
    }

    Status setStreaming(bool enable) override {
        if (!fd_ops_ || active_fd_ < 0) {
            return Status::Error(ErrorCode::InvalidState, "V4L2 video fd not open");
        }
        if (enable) {
            if (streaming_) {
                return Status::Ok();
            }
            if (!buffers_allocated_) {
                Status bst = allocateAndQueueVideoBuffers();
                if (!bst.ok()) {
                    return bst;
                }
                if (negotiated_.pdaf_enabled && pdaf_fd_ >= 0) {
                    if (!allocateAndQueuePdafBuffers().ok()) {
                        releasePdafBuffers();
                        negotiated_.pdaf_enabled = false;
                    }
                }
                if (paths_.subscribe_frame_sync && !frame_sync_subscribed_) {
                    subscribeFrameSync();
                }
            } else if (!buffers_queued_ && active_memory_type_ == V4L2_MEMORY_MMAP &&
                       !mapped_bufs_.empty()) {
                for (uint32_t i = 0; i < static_cast<uint32_t>(mapped_bufs_.size()); ++i) {
                    struct v4l2_buffer qbuf{};
                    qbuf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
                    qbuf.memory = V4L2_MEMORY_MMAP;
                    qbuf.index = i;
                    qbuf.length = static_cast<uint32_t>(mapped_bufs_[i].len);
                    qbuf.flags = mmapQueueCacheFlags();
                    if (ioctlRetry(active_fd_, VIDIOC_QBUF, &qbuf) < 0) {
                        return Status::Error(ErrorCode::HardwareError, "re-queue VIDIOC_QBUF failed");
                    }
                }
                buffers_queued_ = true;
            }
            int type = static_cast<int>(V4L2_BUF_TYPE_VIDEO_CAPTURE);
            if (fd_ops_->ioctl(active_fd_, VIDIOC_STREAMON, &type) < 0) {
                return Status::Error(ErrorCode::HardwareError, "VIDIOC_STREAMON failed");
            }
            resetLeaseGuard();
            if (negotiated_.pdaf_enabled && pdaf_fd_ >= 0 && !pdaf_bufs_.empty()) {
                bool pdaf_ready = pdaf_buffers_queued_;
                if (!pdaf_ready) {
                    pdaf_ready = true;
                    for (uint32_t i = 0; i < static_cast<uint32_t>(pdaf_bufs_.size()); ++i) {
                        struct v4l2_buffer qbuf{};
                        qbuf.type = V4L2_BUF_TYPE_META_CAPTURE;
                        qbuf.memory = V4L2_MEMORY_MMAP;
                        qbuf.index = i;
                        qbuf.length = static_cast<uint32_t>(pdaf_bufs_[i].len);
                        if (ioctlRetry(pdaf_fd_, VIDIOC_QBUF, &qbuf) < 0) {
                            pdaf_ready = false;
                            break;
                        }
                    }
                    if (pdaf_ready) {
                        pdaf_buffers_queued_ = true;
                    }
                }
                if (pdaf_ready) {
                    int mtype = static_cast<int>(V4L2_BUF_TYPE_META_CAPTURE);
                    if (fd_ops_->ioctl(pdaf_fd_, VIDIOC_STREAMON, &mtype) == 0) {
                        pdaf_streaming_ = true;
                    }
                }
            }
            streaming_ = true;
            return Status::Ok();
        }

        Status final_st = stopStreamsOnly();
        releaseAllBuffers();
        return final_st;
    }

    Status pullFrame(const SensorProfile& profile, const SensorMode& mode, uint64_t seq,
                     CapturedFrame* out_frame) override {
        if (!fd_ops_ || active_fd_ < 0 || !out_frame || !streaming_ || !buffers_allocated_) {
            return Status::Error(ErrorCode::InvalidState, "V4L2 capture stream not active");
        }
        out_frame->raw.releaseBorrowed();

        auto requeueBuf = [&](struct v4l2_buffer& b) {
            b.flags = 0;
            if (active_memory_type_ == V4L2_MEMORY_DMABUF && b.index < dmabuf_slots_.size()) {
                b.m.fd = dmabuf_slots_[b.index].dmabuf_fd;
                b.length = static_cast<uint32_t>(dmabuf_slots_[b.index].length);
            } else if (active_memory_type_ == V4L2_MEMORY_MMAP) {
                b.flags |= mmapQueueCacheFlags();
            }
            (void)ioctlRetry(active_fd_, VIDIOC_QBUF, &b);
        };

        constexpr uint32_t kMaxErrorFrameRetries = 3U;
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(std::max(1, paths_.poll_timeout_ms));
        auto remainingTimeoutMs = [&]() -> int {
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                return 0;
            }
            const auto rem =
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
            return static_cast<int>(std::max<int64_t>(1, rem));
        };
        struct v4l2_buffer buf{};
        uint64_t event_sof_ns = 0;
        for (uint32_t err_attempt = 0; err_attempt <= kMaxErrorFrameRetries; ++err_attempt) {
            bool video_ready = false;
            bool include_pdaf = pdaf_streaming_ && pdaf_fd_ >= 0;
            for (int wake_iter = 0; wake_iter < 8 && !video_ready; ++wake_iter) {
                struct pollfd pfds[3]{};
                unsigned long nfds = 0;
                const unsigned long video_idx = nfds++;
                pfds[video_idx].fd = active_fd_;
                pfds[video_idx].events = POLLIN;

                int event_idx = -1;
                if (frame_sync_subscribed_ && event_fd_ >= 0) {
                    if (event_fd_ == active_fd_) {
                        pfds[video_idx].events |= POLLPRI;
                        event_idx = static_cast<int>(video_idx);
                    } else {
                        event_idx = static_cast<int>(nfds++);
                        pfds[event_idx].fd = event_fd_;
                        pfds[event_idx].events = POLLPRI;
                    }
                }

                int pdaf_idx = -1;
                if (include_pdaf) {
                    pdaf_idx = static_cast<int>(nfds++);
                    pfds[pdaf_idx].fd = pdaf_fd_;
                    pfds[pdaf_idx].events = POLLIN;
                }

                const int wait_ms = wake_iter == 0 && err_attempt == 0
                                        ? paths_.poll_timeout_ms
                                        : remainingTimeoutMs();
                if (wait_ms <= 0 && (wake_iter > 0 || err_attempt > 0)) {
                    return Status::Error(ErrorCode::IoError,
                                         "V4L2 poll timed out waiting for frame");
                }

                int prc = 0;
                do {
                    prc = fd_ops_->poll(pfds, nfds, wait_ms);
                } while (prc < 0 && fd_ops_->lastErrno() == EINTR);

                if (prc == 0) {
                    return Status::Error(ErrorCode::IoError,
                                         "V4L2 poll timed out waiting for frame");
                }
                if (prc < 0) {
                    int err = fd_ops_->lastErrno();
                    if (err == ENODEV || err == EPIPE) {
                        return Status::Error(ErrorCode::Disconnected,
                                             "V4L2 device disconnected in poll");
                    }
                    return Status::Error(ErrorCode::IoError, "V4L2 poll error");
                }

                if (event_idx >= 0 && (pfds[event_idx].revents & POLLPRI) != 0) {
                    for (int drain = 0; drain < 8; ++drain) {
                        struct v4l2_event ev{};
                        if (fd_ops_->ioctl(event_fd_, VIDIOC_DQEVENT, &ev) != 0) {
                            break;
                        }
                        if (ev.type == V4L2_EVENT_FRAME_SYNC) {
                            const uint64_t ts_ns =
                                static_cast<uint64_t>(ev.timestamp.tv_sec) * 1000000000ULL +
                                static_cast<uint64_t>(ev.timestamp.tv_nsec);
                            last_frame_sync_seq_ = ev.u.frame_sync.frame_sequence;
                            if (ts_ns > 0ULL) {
                                sof_ring_[sof_ring_next_ % sof_ring_.size()] = {
                                    ev.u.frame_sync.frame_sequence, ts_ns, true};
                                sof_ring_next_++;
                                event_sof_ns = ts_ns;
                            }
                        }
                    }
                }

                if (pdaf_idx >= 0) {
                    if ((pfds[pdaf_idx].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                        pdaf_streaming_ = false;
                        include_pdaf = false;
                    } else if ((pfds[pdaf_idx].revents & POLLIN) != 0 &&
                               (pfds[video_idx].revents & POLLIN) == 0) {
                        include_pdaf = false;
                    }
                }

                if ((pfds[video_idx].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                    return Status::Error(ErrorCode::HardwareError,
                                         "V4L2 video node reported POLLERR/POLLHUP");
                }
                if ((pfds[video_idx].revents & POLLIN) != 0) {
                    video_ready = true;
                }
            }

            if (!video_ready) {
                return Status::Error(ErrorCode::IoError,
                                     "V4L2 video frame not ready after event wakeup");
            }

            buf = {};
            buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            buf.memory = active_memory_type_;
            if (ioctlRetry(active_fd_, VIDIOC_DQBUF, &buf) < 0) {
                int err = fd_ops_->lastErrno();
                if (err == EPIPE) {
                    return Status::Error(ErrorCode::HardwareError,
                                         "VIDIOC_DQBUF broken pipe (EPIPE)");
                }
                if (err == ENODEV) {
                    return Status::Error(ErrorCode::Disconnected,
                                         "VIDIOC_DQBUF device removed (ENODEV)");
                }
                return Status::Error(ErrorCode::IoError, "VIDIOC_DQBUF failed");
            }

            if ((buf.flags & V4L2_BUF_FLAG_ERROR) != 0U) {
                requeueBuf(buf);
                if (pdaf_streaming_ && pdaf_fd_ >= 0) {
                    struct v4l2_buffer pbuf{};
                    pbuf.type = V4L2_BUF_TYPE_META_CAPTURE;
                    pbuf.memory = V4L2_MEMORY_MMAP;
                    if (ioctlRetry(pdaf_fd_, VIDIOC_DQBUF, &pbuf) == 0) {
                        pbuf.flags = 0;
                        (void)ioctlRetry(pdaf_fd_, VIDIOC_QBUF, &pbuf);
                    }
                }
                if (err_attempt < kMaxErrorFrameRetries) {
                    continue;
                }
                return Status::Error(ErrorCode::IoError, "V4L2 buffer flagged with hardware error");
            }
            break;
        }
        const int64_t boot_delta_ns = std::max<int64_t>(0LL, fd_ops_->boottimeMinusMonotonicNs());
        const uint32_t buf_flags = buf.flags;
        const uint32_t buf_sequence = buf.sequence;
        const uint64_t raw_buf_ts_ns =
            (buf.timestamp.tv_sec >= 0 && buf.timestamp.tv_usec >= 0)
                ? (static_cast<uint64_t>(buf.timestamp.tv_sec) * 1000000000ULL +
                   static_cast<uint64_t>(buf.timestamp.tv_usec) * 1000ULL)
                : 0ULL;

        const uint8_t* src_ptr = nullptr;
        size_t src_cap = 0;
        int sync_dmabuf_fd = -1;
        if (active_memory_type_ == V4L2_MEMORY_DMABUF) {
            if (buf.index >= dmabuf_slots_.size() || !dmabuf_slots_[buf.index].mapped_ptr) {
                requeueBuf(buf);
                return Status::Error(ErrorCode::HardwareError, "invalid V4L2 DMABUF slot index");
            }
            src_ptr = static_cast<const uint8_t*>(dmabuf_slots_[buf.index].mapped_ptr);
            src_cap = dmabuf_slots_[buf.index].length;
            sync_dmabuf_fd = dmabuf_slots_[buf.index].dmabuf_fd;
        } else {
            if (buf.index >= mapped_bufs_.size() || !mapped_bufs_[buf.index].addr) {
                requeueBuf(buf);
                return Status::Error(ErrorCode::HardwareError, "invalid V4L2 MMAP buffer index");
            }
            src_ptr = static_cast<const uint8_t*>(mapped_bufs_[buf.index].addr);
            src_cap = mapped_bufs_[buf.index].len;
        }

        const bool mmap_skipped_inval = false;
        const bool can_borrow_zero_copy =
            paths_.defer_raw10_unpack && uses_mtk_raw10_packing_ &&
            negotiated_.width >= 4U && negotiated_.height >= 4U &&
            (negotiated_.width % 4U) == 0U &&
            active_memory_type_ == V4L2_MEMORY_MMAP && buf.index < mapped_bufs_.size() &&
            mapped_bufs_[buf.index].expbuf_fd >= 0 && lease_guard_ != nullptr;

        const size_t min_stride = static_cast<size_t>(negotiated_.width / 4U) * 5U;
        const size_t stride =
            negotiated_.bytes_per_line >= min_stride ? negotiated_.bytes_per_line : min_stride;
        const size_t need_bytes = stride * static_cast<size_t>(negotiated_.height);
        size_t payload = buf.bytesused > 0U ? std::min<size_t>(buf.bytesused, src_cap) : src_cap;
        const bool will_borrow_zero_copy =
            can_borrow_zero_copy && (stride & 3U) == 0U && payload >= need_bytes;

        if (sync_dmabuf_fd < 0 && mmap_skipped_inval && !will_borrow_zero_copy) {
            sync_dmabuf_fd = mapped_bufs_[buf.index].expbuf_fd;
        }
        if (sync_dmabuf_fd >= 0) {
            struct dma_buf_sync sync_start{};
            sync_start.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ;
            (void)fd_ops_->ioctl(sync_dmabuf_fd, DMA_BUF_IOCTL_SYNC, &sync_start);
        }
        Status ust = Status::Ok();
        bool borrowed_zero_copy = false;
        if (paths_.defer_raw10_unpack && uses_mtk_raw10_packing_ &&
            negotiated_.width >= 4U && negotiated_.height >= 4U &&
            (negotiated_.width % 4U) == 0U && (stride & 3U) == 0U && payload >= need_bytes) {
            out_frame->raw.pixels.clear();
            out_frame->raw.packed_stride_bytes = static_cast<uint32_t>(stride);
            out_frame->raw.packed_is_mtk_raw10 = true;
            if (will_borrow_zero_copy) {
                out_frame->raw.packed_raw10.clear();
                out_frame->raw.borrowed_dmabuf_fd = mapped_bufs_[buf.index].expbuf_fd;
                out_frame->raw.borrowed_dmabuf_key =
                    (buffer_gen_ << 32U) | static_cast<uint64_t>(buf.index);
                out_frame->raw.borrowed_dmabuf_size = src_cap;
                out_frame->raw.borrowed_mapped_ptr = src_ptr;
                out_frame->raw.borrowed_needs_cpu_sync = mmap_skipped_inval;
                if (mmap_skipped_inval) {
                    auto ops = fd_ops_;
                    out_frame->raw.borrowed_cpu_sync_fn = [ops](int fd, bool start) {
                        struct dma_buf_sync s{};
                        s.flags = (start ? DMA_BUF_SYNC_START : DMA_BUF_SYNC_END) |
                                  DMA_BUF_SYNC_READ;
                        (void)ops->ioctl(fd, DMA_BUF_IOCTL_SYNC, &s);
                    };
                } else {
                    out_frame->raw.borrowed_cpu_sync_fn = nullptr;
                }
                struct v4l2_buffer qbuf = buf;
                qbuf.flags = mmapQueueCacheFlags();
                out_frame->raw.borrowed_lease =
                    std::make_shared<V4l2BufLease>(lease_guard_, fd_ops_, active_fd_, qbuf);
                borrowed_zero_copy = true;
            } else {
                if (out_frame->raw.packed_raw10.size() != need_bytes) {
                    out_frame->raw.packed_raw10.resize(need_bytes);
                }
                uint8_t* dst_ptr = out_frame->raw.packed_raw10.data();
                if (need_bytes >= 1048576U && negotiated_.height >= 256U) {
                    TileWorkerPool::shared().parallelFor(
                        0U, negotiated_.height, 256U, [&](uint32_t y0, uint32_t y1, uint32_t) {
                            const size_t off = static_cast<size_t>(y0) * stride;
                            const size_t len = static_cast<size_t>(y1 - y0) * stride;
                            std::memcpy(dst_ptr + off, src_ptr + off, len);
                        });
                } else {
                    std::memcpy(dst_ptr, src_ptr, need_bytes);
                }
            }
        } else {
            out_frame->raw.packed_raw10.clear();
            out_frame->raw.packed_stride_bytes = 0U;
            out_frame->raw.packed_is_mtk_raw10 = false;
            ust = uses_mtk_raw10_packing_
                      ? unpackMtkRaw10(src_ptr, payload, negotiated_.width, negotiated_.height,
                                       negotiated_.bytes_per_line, &out_frame->raw.pixels)
                      : unpackMipiRaw10(src_ptr, payload, negotiated_.width, negotiated_.height,
                                        negotiated_.bytes_per_line, &out_frame->raw.pixels);
        }
        if (sync_dmabuf_fd >= 0) {
            struct dma_buf_sync sync_end{};
            sync_end.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ;
            (void)fd_ops_->ioctl(sync_dmabuf_fd, DMA_BUF_IOCTL_SYNC, &sync_end);
        }
        if (!borrowed_zero_copy) {
            requeueBuf(buf);
        }
        if (!ust.ok()) {
            return ust;
        }

        out_frame->pdaf = {};
        if (pdaf_streaming_ && pdaf_fd_ >= 0) {
            const uint64_t half_frame_ns =
                (mode.max_fps > 0.0f)
                    ? static_cast<uint64_t>(500000000.0 /
                                            std::clamp<double>(mode.max_fps, 1.0, 240.0))
                    : 16000000ULL;
            const uint32_t max_drain =
                static_cast<uint32_t>(std::max<size_t>(pdaf_bufs_.size(), 4U)) + 4U;
            for (uint32_t attempt = 0; attempt < max_drain; ++attempt) {
                struct v4l2_buffer pbuf{};
                pbuf.type = V4L2_BUF_TYPE_META_CAPTURE;
                pbuf.memory = V4L2_MEMORY_MMAP;
                if (ioctlRetry(pdaf_fd_, VIDIOC_DQBUF, &pbuf) < 0) {
                    int perr = fd_ops_->lastErrno();
                    if (perr == ENODEV || perr == EPIPE) {
                        pdaf_streaming_ = false;
                    }
                    break;
                }
                const uint64_t pdaf_ts_ns =
                    (pbuf.timestamp.tv_sec >= 0 && pbuf.timestamp.tv_usec >= 0)
                        ? (static_cast<uint64_t>(pbuf.timestamp.tv_sec) * 1000000000ULL +
                           static_cast<uint64_t>(pbuf.timestamp.tv_usec) * 1000ULL)
                        : 0ULL;
                const bool stale = (raw_buf_ts_ns > 0ULL && pdaf_ts_ns > 0ULL)
                                       ? (pdaf_ts_ns + half_frame_ns < raw_buf_ts_ns)
                                       : (static_cast<int32_t>(pbuf.sequence - buf_sequence) < 0);
                if (!stale && pbuf.index < pdaf_bufs_.size() && pdaf_bufs_[pbuf.index].addr &&
                    (pbuf.flags & V4L2_BUF_FLAG_ERROR) == 0U) {
                    size_t plen = pbuf.bytesused > 0U
                                      ? std::min<size_t>(pbuf.bytesused, pdaf_bufs_[pbuf.index].len)
                                      : pdaf_bufs_[pbuf.index].len;
                    std::array<float, 4> roi_copy;
                    {
                        std::lock_guard<std::mutex> rlk(pdaf_roi_mu_);
                        roi_copy = pdaf_roi_norm_;
                    }
                    const float rx0 =
                        std::isfinite(roi_copy[0]) ? std::clamp(roi_copy[0], 0.0f, 1.0f) : 0.30f;
                    const float ry0 =
                        std::isfinite(roi_copy[1]) ? std::clamp(roi_copy[1], 0.0f, 1.0f) : 0.30f;
                    const float rx1 =
                        std::clamp(std::isfinite(roi_copy[2]) ? roi_copy[2] : 0.70f, rx0, 1.0f);
                    const float ry1 =
                        std::clamp(std::isfinite(roi_copy[3]) ? roi_copy[3] : 0.70f, ry0, 1.0f);
                    const std::array<float, 4> roi_safe = {rx0, ry0, rx1, ry1};
                    const float dcc_coeff =
                        profile.samplePdafDcc(0.5f * (rx0 + rx1), 0.5f * (ry0 + ry1));
                    decodePdafMetaBufferImpl(
                        static_cast<const uint8_t*>(pdaf_bufs_[pbuf.index].addr), plen,
                        mode.pdaf_width_bytes, mode.pdaf_height_lines, roi_safe,
                        &out_frame->pdaf, dcc_coeff);
                }
                pbuf.flags = 0;
#ifdef V4L2_BUF_FLAG_NO_CACHE_CLEAN
                pbuf.flags = V4L2_BUF_FLAG_NO_CACHE_CLEAN;
#endif
                (void)ioctlRetry(pdaf_fd_, VIDIOC_QBUF, &pbuf);
                if (!stale) {
                    break;
                }
            }
        }

        (void)seq;
        const uint64_t buf_ts_ns =
            V4l2CaptureBackend::monotonicToBoottimeNs(raw_buf_ts_ns, buf_flags, boot_delta_ns);
        uint64_t chosen_ev_ns = 0ULL;
        if (event_fd_ == active_fd_) {
            for (auto& entry : sof_ring_) {
                if (entry.valid && entry.seq == buf_sequence) {
                    chosen_ev_ns = entry.mono_ns;
                    entry.valid = false;
                    break;
                }
            }
        } else {
            chosen_ev_ns = event_sof_ns;
        }
        const uint64_t ev_boot_ns =
            chosen_ev_ns > 0ULL ? (chosen_ev_ns + static_cast<uint64_t>(boot_delta_ns)) : 0ULL;
        out_frame->sequence = static_cast<uint64_t>(buf_sequence) + 1ULL;
        out_frame->sof_boottime_ns = ev_boot_ns > 0ULL ? ev_boot_ns : buf_ts_ns;
        out_frame->mode_id = mode.id;
        out_frame->raw.width = negotiated_.width;
        out_frame->raw.height = negotiated_.height;
        const uint32_t bin_x =
            negotiated_.width > 0U ? std::max(1U, mode.crop.width / negotiated_.width) : 1U;
        const uint32_t bin_y =
            negotiated_.height > 0U ? std::max(1U, mode.crop.height / negotiated_.height) : 1U;
        out_frame->raw.sensor_full_width = std::max(negotiated_.width, profile.full_width / bin_x);
        out_frame->raw.sensor_full_height =
            std::max(negotiated_.height, profile.full_height / bin_y);
        out_frame->raw.sensor_crop_x = mode.crop.x / bin_x;
        out_frame->raw.sensor_crop_y = mode.crop.y / bin_y;
        out_frame->raw.bit_depth = mode.bit_depth;
        const uint32_t eff_mbus =
            negotiated_.mbus_code != 0U ? negotiated_.mbus_code : active_mbus_code_;
        out_frame->raw.cfa =
            eff_mbus != 0U ? V4l2CaptureBackend::cfaForMbusCode(eff_mbus, mode.cfa) : mode.cfa;
        out_frame->raw.is_quad_bayer = mode.is_quad_bayer;
        out_frame->raw.black_level = profile.black_level;
        out_frame->raw.white_level = profile.white_level;
        return Status::Ok();
    }

    Status applyExposure(const SensorMode& mode, uint64_t exposure_ns, float analog_gain,
                         uint64_t frame_duration_ns) override {
        if (!fd_ops_ || sensor_fd_ < 0) {
            return Status::Error(ErrorCode::InvalidState, "sensor subdev not open");
        }
        uint64_t line_ns = mode.line_time_ns;
        if (line_ns == 0ULL && mode.pclk_hz > 0ULL && mode.line_length > 0U) {
            line_ns = static_cast<uint64_t>(
                (static_cast<double>(mode.line_length) * 1e9) / static_cast<double>(mode.pclk_hz));
        }
        if (line_ns == 0ULL) {
            line_ns = 11349ULL;
        }

        uint64_t shutter_u64 = (exposure_ns + line_ns / 2ULL) / line_ns;
        shutter_u64 = std::clamp<uint64_t>(
            shutter_u64, kImx766MinShutter,
            static_cast<uint64_t>(kImx766MaxFll - kImx766ShutterMargin));
        uint32_t shutter = static_cast<uint32_t>(shutter_u64);
        uint32_t min_fll = mode.frame_length > mode.height ? mode.frame_length : mode.height + 92U;
        uint32_t target_fll = min_fll;
        if (frame_duration_ns > 0ULL) {
            uint64_t dur_u64 = std::min<uint64_t>(
                (frame_duration_ns + line_ns / 2ULL) / line_ns,
                static_cast<uint64_t>(kImx766MaxFll));
            target_fll = std::max(target_fll, static_cast<uint32_t>(dur_u64));
        }
        target_fll = std::max(target_fll, shutter + kImx766ShutterMargin);
        target_fll = std::min(target_fll, kImx766MaxFll);
        int32_t vblank =
            static_cast<int32_t>(target_fll > mode.height ? target_fll - mode.height : 0U);

        uint32_t max_gain_64 = mode.is_quad_bayer ? kImx766MaxGainFull64 : kImx766MaxGainBinned64;
        const float safe_gain = std::isfinite(analog_gain) ? analog_gain : 1.0f;
        uint32_t gain_64 = static_cast<uint32_t>(
            std::clamp<long>(std::lround(static_cast<double>(safe_gain) * 64.0),
                             static_cast<long>(kImx766MinGain64),
                             static_cast<long>(max_gain_64)));

        if (has_last_exposure_ && last_vblank_ == vblank && last_shutter_ == shutter &&
            last_gain_64_ == gain_64) {
            return Status::Ok();
        }

        struct v4l2_ext_control ctrls[3]{};
        ctrls[0].id = V4L2_CID_VBLANK;
        ctrls[0].value = vblank;
        ctrls[1].id = V4L2_CID_EXPOSURE;
        ctrls[1].value = static_cast<int32_t>(shutter);
        ctrls[2].id = V4L2_CID_ANALOGUE_GAIN;
        ctrls[2].value = static_cast<int32_t>(gain_64);

        struct v4l2_ext_controls ext{};
        ext.which = V4L2_CTRL_WHICH_CUR_VAL;
        ext.count = 3;
        ext.controls = ctrls;
        if (fd_ops_->ioctl(sensor_fd_, VIDIOC_S_EXT_CTRLS, &ext) < 0) {
            has_last_exposure_ = false;
            return Status::Error(ErrorCode::HardwareError, "sensor VIDIOC_S_EXT_CTRLS failed");
        }
        has_last_exposure_ = true;
        last_vblank_ = vblank;
        last_shutter_ = shutter;
        last_gain_64_ = gain_64;
        return Status::Ok();
    }

    Status moveVcm(uint16_t code) override {
        if (!fd_ops_ || vcm_fd_ < 0) {
            return Status::Error(ErrorCode::NotFound, "VCM subdev not open");
        }
        const uint16_t clamped = std::min<uint16_t>(code, kDw9800wMaxFocus);
        if (has_last_vcm_ && last_vcm_code_ == clamped) {
            return Status::Ok();
        }
        struct v4l2_ext_control ctrl{};
        ctrl.id = V4L2_CID_FOCUS_ABSOLUTE;
        ctrl.value = static_cast<int32_t>(clamped);
        struct v4l2_ext_controls ext{};
        ext.which = V4L2_CTRL_WHICH_CUR_VAL;
        ext.count = 1;
        ext.controls = &ctrl;
        if (fd_ops_->ioctl(vcm_fd_, VIDIOC_S_EXT_CTRLS, &ext) < 0) {
            has_last_vcm_ = false;
            return Status::Error(ErrorCode::HardwareError, "VCM VIDIOC_S_EXT_CTRLS failed");
        }
        has_last_vcm_ = true;
        last_vcm_code_ = clamped;
        return Status::Ok();
    }

    Status setTorchOnFd(int fd, bool enable) {
        struct v4l2_ext_control ctrl{};
        ctrl.id = V4L2_CID_FLASH_LED_MODE;
        ctrl.value = enable ? V4L2_FLASH_LED_MODE_TORCH : V4L2_FLASH_LED_MODE_NONE;
        struct v4l2_ext_controls ext{};
        ext.which = V4L2_CTRL_WHICH_CUR_VAL;
        ext.count = 1;
        ext.controls = &ctrl;
        if (fd_ops_->ioctl(fd, VIDIOC_S_EXT_CTRLS, &ext) < 0) {
            return Status::Error(ErrorCode::HardwareError, "flash torch VIDIOC_S_EXT_CTRLS failed");
        }
        return Status::Ok();
    }

    std::string resolveFlashPathOffline(const V4l2DevicePaths& paths) {
        if (!topology_.flash_dev_node.empty()) {
            return topology_.flash_dev_node;
        }
        if (fd_ops_ && !paths.media_dev.empty()) {
            int tmp_media = fd_ops_->open(paths.media_dev.c_str(), O_RDWR | O_CLOEXEC);
            if (tmp_media >= 0) {
                uint32_t next_id = MEDIA_ENT_ID_FLAG_NEXT;
                std::string found;
                for (uint32_t i = 0; i < kMaxMediaEntities; ++i) {
                    struct media_entity_desc ent{};
                    ent.id = next_id;
                    if (fd_ops_->ioctl(tmp_media, MEDIA_IOC_ENUM_ENTITIES, &ent) < 0) {
                        break;
                    }
                    ent.name[sizeof(ent.name) - 1U] = '\0';
                    next_id = ent.id | MEDIA_ENT_ID_FLAG_NEXT;
                    if (ent.type == MEDIA_ENT_F_FLASH || containsSubstring(ent.name, "flash")) {
                        found = fd_ops_->resolveDevNode(ent.dev.major, ent.dev.minor);
                        if (!found.empty()) {
                            break;
                        }
                    }
                }
                (void)fd_ops_->close(tmp_media);
                if (!found.empty()) {
                    return found;
                }
            }
        }
        return paths.flash_subdev;
    }

    Status setTorch(bool enable) override {
        if (!fd_ops_ || flash_fd_ < 0) {
            return Status::Error(ErrorCode::NotFound, "flash subdev not open");
        }
        return setTorchOnFd(flash_fd_, enable);
    }

    Status setTorchOffline(const V4l2DevicePaths& paths, bool enable) override {
        if (!fd_ops_) {
            return Status::Error(ErrorCode::HardwareError, "V4L2 fd ops not provided");
        }
        if (flash_fd_ >= 0) {
            return setTorchOnFd(flash_fd_, enable);
        }
        const std::string flash_path = resolveFlashPathOffline(paths);
        if (flash_path.empty()) {
            return Status::Error(ErrorCode::NotFound, "flash subdev path unavailable");
        }
        int tmp_fd = fd_ops_->open(flash_path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (tmp_fd < 0) {
            return Status::Error(ErrorCode::NotFound, "failed opening flash subdev: " + flash_path);
        }
        Status st = setTorchOnFd(tmp_fd, enable);
        (void)fd_ops_->close(tmp_fd);
        return st;
    }

    Status armStrobe(uint32_t duration_ms) override {
        if (!fd_ops_ || flash_fd_ < 0) {
            return Status::Error(ErrorCode::NotFound, "flash subdev not open");
        }
        uint32_t timeout_us = std::clamp<uint32_t>(duration_ms * 1000U, kFlashMinTimeoutUs,
                                                   kFlashMaxTimeoutUs);
        struct v4l2_ext_control ctrls[4]{};
        ctrls[0].id = V4L2_CID_FLASH_LED_MODE;
        ctrls[0].value = V4L2_FLASH_LED_MODE_FLASH;
        ctrls[1].id = V4L2_CID_FLASH_STROBE_SOURCE;
        ctrls[1].value = V4L2_FLASH_STROBE_SOURCE_EXTERNAL;
        ctrls[2].id = V4L2_CID_FLASH_TIMEOUT;
        ctrls[2].value = static_cast<int32_t>(timeout_us);
        ctrls[3].id = V4L2_CID_FLASH_STROBE;
        ctrls[3].value = 1;

        struct v4l2_ext_controls ext{};
        ext.which = V4L2_CTRL_WHICH_CUR_VAL;
        ext.count = 4;
        ext.controls = ctrls;
        if (fd_ops_->ioctl(flash_fd_, VIDIOC_S_EXT_CTRLS, &ext) < 0) {
            return Status::Error(ErrorCode::HardwareError, "flash strobe VIDIOC_S_EXT_CTRLS failed");
        }
        return Status::Ok();
    }

    Status setFlips(bool hflip, bool vflip) override {
        if (!fd_ops_ || sensor_fd_ < 0) {
            return Status::Error(ErrorCode::InvalidState, "sensor subdev not open");
        }
        if (has_last_flips_ && last_hflip_ == hflip && last_vflip_ == vflip) {
            return Status::Ok();
        }
        struct v4l2_ext_control ctrls[2]{};
        ctrls[0].id = V4L2_CID_HFLIP;
        ctrls[0].value = hflip ? 1 : 0;
        ctrls[1].id = V4L2_CID_VFLIP;
        ctrls[1].value = vflip ? 1 : 0;
        struct v4l2_ext_controls ext{};
        ext.which = V4L2_CTRL_WHICH_CUR_VAL;
        ext.count = 2;
        ext.controls = ctrls;
        if (fd_ops_->ioctl(sensor_fd_, VIDIOC_S_EXT_CTRLS, &ext) < 0) {
            has_last_flips_ = false;
            return Status::Error(ErrorCode::HardwareError, "sensor flip VIDIOC_S_EXT_CTRLS failed");
        }
        has_last_flips_ = true;
        last_hflip_ = hflip;
        last_vflip_ = vflip;
        struct v4l2_subdev_format gfmt{};
        gfmt.which = V4L2_SUBDEV_FORMAT_ACTIVE;
        gfmt.pad = 0;
        if (fd_ops_->ioctl(sensor_fd_, VIDIOC_SUBDEV_G_FMT, &gfmt) == 0 && gfmt.format.code != 0U) {
            active_mbus_code_ = gfmt.format.code;
            negotiated_.mbus_code = gfmt.format.code;
            if (!streaming_ && seninf_fd_ >= 0 && gfmt.format.width > 0U &&
                gfmt.format.height > 0U) {
                struct v4l2_subdev_format ifmt = gfmt;
                ifmt.pad = kSeninfPadSink;
                (void)fd_ops_->ioctl(seninf_fd_, VIDIOC_SUBDEV_S_FMT, &ifmt);
                struct v4l2_subdev_format ofmt = gfmt;
                ofmt.pad = negotiated_.uses_cam_a_bypass ? kSeninfPadSrcCamA : kSeninfPadSrcRaw;
                (void)fd_ops_->ioctl(seninf_fd_, VIDIOC_SUBDEV_S_FMT, &ofmt);
            }
        }
        return Status::Ok();
    }

    uint32_t activeMbusCode() const override {
        return negotiated_.mbus_code != 0U ? negotiated_.mbus_code : active_mbus_code_;
    }

    Status setDmaBufSlots(std::vector<V4l2DmaBufSlot> slots) override {
        if (streaming_) {
            return Status::Error(ErrorCode::InvalidState, "cannot swap DMABUF slots while streaming");
        }
        dmabuf_slots_ = std::move(slots);
        paths_.dmabuf_slots = dmabuf_slots_;
        if (!dmabuf_slots_.empty()) {
            paths_.memory_mode = V4l2MemoryMode::DmaBuf;
        }
        return Status::Ok();
    }

    V4l2MediaTopology topology() const override { return topology_; }

    uint32_t lastFrameSyncSequence() const override { return last_frame_sync_seq_; }

    std::vector<V4l2ExportedDmabuf> exportedVideoDmabufs() const override {
        std::vector<V4l2ExportedDmabuf> out;
        if (!buffers_allocated_ || active_memory_type_ != V4L2_MEMORY_MMAP ||
            !uses_mtk_raw10_packing_ || !paths_.defer_raw10_unpack || negotiated_.width < 4U ||
            negotiated_.height < 4U || (negotiated_.width % 4U) != 0U) {
            return out;
        }
        const size_t min_stride = static_cast<size_t>(negotiated_.width / 4U) * 5U;
        const size_t stride =
            negotiated_.bytes_per_line >= min_stride ? negotiated_.bytes_per_line : min_stride;
        if ((stride & 3U) != 0U) {
            return out;
        }
        const size_t req_bytes = ((stride * static_cast<size_t>(negotiated_.height)) + 3U) & ~3U;
        out.reserve(mapped_bufs_.size());
        for (uint32_t i = 0U; i < static_cast<uint32_t>(mapped_bufs_.size()); ++i) {
            if (mapped_bufs_[i].expbuf_fd >= 0 && mapped_bufs_[i].len >= req_bytes) {
                out.push_back({(buffer_gen_ << 32U) | static_cast<uint64_t>(i),
                               mapped_bufs_[i].expbuf_fd, mapped_bufs_[i].len, req_bytes});
            }
        }
        return out;
    }

    void closeDevices() override {
        if (streaming_) {
            (void)setStreaming(false);
        } else {
            unsubscribeFrameSync();
            releaseAllBuffers();
        }
        auto closeFd = [&](int& fd) {
            if (fd >= 0 && fd_ops_) {
                (void)fd_ops_->close(fd);
                fd = -1;
            }
        };
        closeFd(flash_fd_);
        closeFd(vcm_fd_);
        closeFd(pdaf_fd_);
        closeFd(full_fd_);
        closeFd(raw_fd_);
        closeFd(seninf_fd_);
        closeFd(sensor_fd_);
        closeFd(media_fd_);
        active_fd_ = -1;
        event_fd_ = -1;
        active_mbus_code_ = 0U;
        warm_standby_ = false;
        resumed_from_warm_standby_ = false;
        buffers_queued_ = false;
        pdaf_buffers_queued_ = false;
        has_last_exposure_ = false;
        has_last_vcm_ = false;
        has_last_flips_ = false;
        links_.clear();
    }

    void setPdafRoi(const std::array<float, 4>& roi_norm) override {
        std::lock_guard<std::mutex> rlk(pdaf_roi_mu_);
        pdaf_roi_norm_ = roi_norm;
    }

  private:
    std::mutex pdaf_roi_mu_;
    std::array<float, 4> pdaf_roi_norm_ = {0.30f, 0.30f, 0.70f, 0.70f};
    int ioctlRetry(int fd, unsigned long req, void* arg) {
        int rc = -1;
        do {
            rc = fd_ops_->ioctl(fd, req, arg);
        } while (rc < 0 && fd_ops_->lastErrno() == EINTR);
        return rc;
    }

    struct LeaseGuard {
        std::mutex mu;
        bool valid = true;
    };

    struct V4l2BufLease {
        std::shared_ptr<LeaseGuard> guard;
        std::shared_ptr<V4l2FdOps> ops;
        int fd = -1;
        struct v4l2_buffer qbuf{};

        V4l2BufLease(std::shared_ptr<LeaseGuard> g, std::shared_ptr<V4l2FdOps> o, int f,
                     const struct v4l2_buffer& b)
            : guard(std::move(g)), ops(std::move(o)), fd(f), qbuf(b) {}

        ~V4l2BufLease() {
            if (!guard || !ops || fd < 0) {
                return;
            }
            std::lock_guard<std::mutex> lk(guard->mu);
            if (!guard->valid) {
                return;
            }
            int rc = -1;
            do {
                rc = ops->ioctl(fd, VIDIOC_QBUF, &qbuf);
            } while (rc < 0 && ops->lastErrno() == EINTR);
        }
    };

    void invalidateLeaseGuard() {
        if (lease_guard_) {
            std::lock_guard<std::mutex> lk(lease_guard_->mu);
            lease_guard_->valid = false;
        }
        lease_guard_.reset();
    }

    void resetLeaseGuard() {
        invalidateLeaseGuard();
        lease_guard_ = std::make_shared<LeaseGuard>();
    }

    struct MappedBuf {
        void* addr = nullptr;
        size_t len = 0;
        int expbuf_fd = -1;
    };

    Status enumerateMediaLinks(const std::vector<CachedEntityLinks>& entity_links) {
        links_.clear();
        topology_.link_raw_enabled = false;
        topology_.link_pdaf_enabled = false;
        topology_.link_cama_enabled = false;
        for (const auto& ent : entity_links) {
            if (ent.links == 0U) {
                continue;
            }
            std::vector<struct media_pad_desc> pads(ent.pads);
            std::vector<struct media_link_desc> elinks(ent.links);
            struct media_links_enum lenum{};
            lenum.entity = ent.entity_id;
            lenum.pads = pads.empty() ? nullptr : pads.data();
            lenum.links = elinks.data();
            if (fd_ops_->ioctl(media_fd_, MEDIA_IOC_ENUM_LINKS, &lenum) == 0) {
                for (const auto& lk : elinks) {
                    if (lk.source.entity == ent.entity_id) {
                        links_.push_back(lk);
                        updateTopologyLinkFlag(lk);
                    }
                }
            } else {
                return Status::Error(ErrorCode::HardwareError, "MEDIA_IOC_ENUM_LINKS failed");
            }
        }
        return Status::Ok();
    }

    Status discoverTopology(std::vector<CachedEntityLinks>* out_entity_links = nullptr) {
        uint32_t next_id = MEDIA_ENT_ID_FLAG_NEXT;
        std::vector<CachedEntityLinks> entity_links;
        for (uint32_t i = 0; i < kMaxMediaEntities; ++i) {
            struct media_entity_desc ent{};
            ent.id = next_id;
            if (fd_ops_->ioctl(media_fd_, MEDIA_IOC_ENUM_ENTITIES, &ent) < 0) {
                int err = fd_ops_->lastErrno();
                if (err == EINVAL || err == ENOENT) {
                    break;
                }
                return Status::Error(ErrorCode::HardwareError, "MEDIA_IOC_ENUM_ENTITIES failed");
            }
            ent.name[sizeof(ent.name) - 1U] = '\0';
            entity_links.push_back(CachedEntityLinks{ent.id, ent.pads, ent.links});
            next_id = ent.id | MEDIA_ENT_ID_FLAG_NEXT;

            std::string resolved = fd_ops_->resolveDevNode(ent.dev.major, ent.dev.minor);
            if (ent.type == MEDIA_ENT_F_CAM_SENSOR || containsSubstring(ent.name, "imx766")) {
                topology_.sensor_entity_id = ent.id;
                topology_.sensor_dev_node = resolved;
            } else if (std::strcmp(ent.name, "mtk-seninf-isp6s") == 0 ||
                       ent.type == MEDIA_ENT_F_VID_IF_BRIDGE) {
                topology_.seninf_entity_id = ent.id;
                topology_.seninf_dev_node = resolved;
            } else if (std::strcmp(ent.name, "mtk-camsv-raw") == 0) {
                topology_.raw_entity_id = ent.id;
                topology_.raw_dev_node = resolved;
            } else if (std::strcmp(ent.name, "mtk-camsv-pdaf") == 0) {
                topology_.pdaf_entity_id = ent.id;
                topology_.pdaf_dev_node = resolved;
            } else if (std::strcmp(ent.name, "mtk-cam-raw-a") == 0) {
                topology_.cama_entity_id = ent.id;
                topology_.cama_dev_node = resolved;
            } else if (ent.type == MEDIA_ENT_F_LENS || containsSubstring(ent.name, "dw9800")) {
                topology_.vcm_entity_id = ent.id;
                topology_.vcm_dev_node = resolved;
            } else if (ent.type == MEDIA_ENT_F_FLASH || containsSubstring(ent.name, "flash")) {
                topology_.flash_entity_id = ent.id;
                topology_.flash_dev_node = resolved;
            }
        }

        if (entity_links.empty()) {
            return Status::Error(ErrorCode::NotFound, "no media entities discovered");
        }

        (void)enumerateMediaLinks(entity_links);
        if (out_entity_links) {
            *out_entity_links = std::move(entity_links);
        }
        return Status::Ok();
    }

    void updateTopologyLinkFlag(const struct media_link_desc& lk) {
        bool en = (lk.flags & MEDIA_LNK_FL_ENABLED) != 0U;
        if (lk.sink.entity == topology_.raw_entity_id && topology_.raw_entity_id != 0U) {
            topology_.link_raw_enabled = en;
        } else if (lk.sink.entity == topology_.pdaf_entity_id && topology_.pdaf_entity_id != 0U) {
            topology_.link_pdaf_enabled = en;
        } else if (lk.sink.entity == topology_.cama_entity_id && topology_.cama_entity_id != 0U) {
            topology_.link_cama_enabled = en;
        }
    }

    Status configureMediaLinks(bool uses_cam_a, bool pdaf_enabled) {
        if (topology_.seninf_entity_id == 0U || links_.empty()) {
            return Status::Ok();
        }
        auto wantEnable = [&](const struct media_link_desc& lk) -> int {
            if (lk.source.entity != topology_.seninf_entity_id) {
                return -1;
            }
            if ((lk.flags & MEDIA_LNK_FL_IMMUTABLE) != 0U) {
                return -1;
            }
            if ((topology_.raw_entity_id != 0U && lk.sink.entity == topology_.raw_entity_id) ||
                lk.source.index == kSeninfPadSrcRaw) {
                return uses_cam_a ? 0 : 1;
            }
            if ((topology_.pdaf_entity_id != 0U && lk.sink.entity == topology_.pdaf_entity_id) ||
                lk.source.index == kSeninfPadSrcPdaf) {
                return (!uses_cam_a && pdaf_enabled) ? 1 : 0;
            }
            if ((topology_.cama_entity_id != 0U && lk.sink.entity == topology_.cama_entity_id) ||
                lk.source.index == kSeninfPadSrcCamA) {
                return uses_cam_a ? 1 : 0;
            }
            return -1;
        };

        for (int pass = 0; pass < 2; ++pass) {
            const int target_state = pass;
            for (auto& lk : links_) {
                int want = wantEnable(lk);
                if (want != target_state) {
                    continue;
                }
                const bool currently_enabled = (lk.flags & MEDIA_LNK_FL_ENABLED) != 0U;
                if (currently_enabled == (want == 1)) {
                    updateTopologyLinkFlag(lk);
                    continue;
                }
                struct media_link_desc req = lk;
                if (want == 1) {
                    req.flags |= MEDIA_LNK_FL_ENABLED;
                } else {
                    req.flags &= ~MEDIA_LNK_FL_ENABLED;
                }
                if (fd_ops_->ioctl(media_fd_, MEDIA_IOC_SETUP_LINK, &req) < 0) {
                    return Status::Error(ErrorCode::HardwareError, "MEDIA_IOC_SETUP_LINK failed");
                }
                lk.flags = req.flags;
                updateTopologyLinkFlag(lk);
            }
        }
        return Status::Ok();
    }

    Status configureSubdevs(const SensorMode& mode, V4l2NegotiatedFormat* expected) {
        struct v4l2_subdev_format sfmt{};
        sfmt.which = V4L2_SUBDEV_FORMAT_ACTIVE;
        sfmt.pad = 0;
        sfmt.format.width = expected->width;
        sfmt.format.height = expected->height;
        sfmt.format.code = expected->mbus_code;
        sfmt.format.field = V4L2_FIELD_NONE;
        sfmt.format.colorspace = V4L2_COLORSPACE_RAW;
        if (fd_ops_->ioctl(sensor_fd_, VIDIOC_SUBDEV_S_FMT, &sfmt) < 0) {
            return Status::Error(ErrorCode::HardwareError, "sensor VIDIOC_SUBDEV_S_FMT failed");
        }
        has_last_exposure_ = false;
        if (sfmt.format.code != 0U) {
            expected->mbus_code = sfmt.format.code;
        }
        struct v4l2_subdev_format gfmt{};
        gfmt.which = V4L2_SUBDEV_FORMAT_ACTIVE;
        gfmt.pad = 0;
        if (fd_ops_->ioctl(sensor_fd_, VIDIOC_SUBDEV_G_FMT, &gfmt) == 0 && gfmt.format.code != 0U) {
            sfmt.format.code = gfmt.format.code;
            expected->mbus_code = gfmt.format.code;
        }

        if (mode.max_fps > 0.0f) {
            struct v4l2_subdev_frame_interval fi{};
            fi.pad = 0;
            fi.which = V4L2_SUBDEV_FORMAT_ACTIVE;
            fi.interval.numerator = 1000U;
            fi.interval.denominator =
                static_cast<uint32_t>(std::max<long>(1000L, std::lround(mode.max_fps * 1000.0f)));
            if (fd_ops_->ioctl(sensor_fd_, VIDIOC_SUBDEV_S_FRAME_INTERVAL, &fi) < 0) {
                int err = fd_ops_->lastErrno();
                if (err != ENOTTY && err != EOPNOTSUPP) {
                    return Status::Error(ErrorCode::HardwareError,
                                         "sensor VIDIOC_SUBDEV_S_FRAME_INTERVAL failed");
                }
            }
        }

        if (mode.crop.width > 0U && mode.crop.height > 0U) {
            struct v4l2_subdev_selection sel{};
            sel.which = V4L2_SUBDEV_FORMAT_ACTIVE;
            sel.pad = 0;
            sel.target = V4L2_SEL_TGT_CROP;
            sel.r.left = static_cast<int32_t>(mode.crop.x);
            sel.r.top = static_cast<int32_t>(mode.crop.y);
            sel.r.width = mode.crop.width;
            sel.r.height = mode.crop.height;
            if (fd_ops_->ioctl(sensor_fd_, VIDIOC_SUBDEV_S_SELECTION, &sel) < 0) {
                int err = fd_ops_->lastErrno();
                if (err != ENOTTY && err != EOPNOTSUPP) {
                    return Status::Error(ErrorCode::HardwareError,
                                         "sensor VIDIOC_SUBDEV_S_SELECTION failed");
                }
            }
        }

        if (seninf_fd_ >= 0) {
            struct v4l2_subdev_format ifmt = sfmt;
            ifmt.pad = kSeninfPadSink;
            if (fd_ops_->ioctl(seninf_fd_, VIDIOC_SUBDEV_S_FMT, &ifmt) < 0) {
                return Status::Error(ErrorCode::HardwareError,
                                     "seninf sink VIDIOC_SUBDEV_S_FMT failed");
            }
            struct v4l2_subdev_format ofmt = sfmt;
            ofmt.pad = expected->uses_cam_a_bypass ? kSeninfPadSrcCamA : kSeninfPadSrcRaw;
            if (fd_ops_->ioctl(seninf_fd_, VIDIOC_SUBDEV_S_FMT, &ofmt) < 0) {
                return Status::Error(ErrorCode::HardwareError,
                                     "seninf src VIDIOC_SUBDEV_S_FMT failed");
            }
            if (expected->pdaf_enabled) {
                struct v4l2_subdev_format pfmt{};
                pfmt.which = V4L2_SUBDEV_FORMAT_ACTIVE;
                pfmt.pad = kSeninfPadSrcPdaf;
                pfmt.format.width = mode.pdaf_width_bytes;
                pfmt.format.height = mode.pdaf_height_lines;
                pfmt.format.code = MEDIA_BUS_FMT_FIXED;
                pfmt.format.field = V4L2_FIELD_NONE;
                (void)fd_ops_->ioctl(seninf_fd_, VIDIOC_SUBDEV_S_FMT, &pfmt);
            }
        }
        return Status::Ok();
    }

    Status allocateAndQueueVideoBuffers() {
        releaseVideoBuffers();
        if (paths_.memory_mode == V4l2MemoryMode::DmaBuf) {
            if (dmabuf_slots_.size() < 3U) {
                return Status::Error(ErrorCode::InvalidArgument,
                                     "DMABUF mode requires at least 3 buffer slots");
            }
            for (const auto& slot : dmabuf_slots_) {
                if (slot.dmabuf_fd < 0 || slot.length < negotiated_.image_size) {
                    return Status::Error(ErrorCode::InvalidArgument, "invalid DMABUF slot");
                }
            }
            struct v4l2_requestbuffers req{};
            req.count = static_cast<uint32_t>(dmabuf_slots_.size());
            req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            req.memory = V4L2_MEMORY_DMABUF;
            if (fd_ops_->ioctl(active_fd_, VIDIOC_REQBUFS, &req) < 0 || req.count == 0U) {
                return Status::Error(ErrorCode::HardwareError, "DMABUF VIDIOC_REQBUFS failed");
            }
            uint32_t count = std::min<uint32_t>(req.count, static_cast<uint32_t>(dmabuf_slots_.size()));
            active_memory_type_ = V4L2_MEMORY_DMABUF;
            active_buf_count_ = count;
            buffers_allocated_ = true;
            for (uint32_t i = 0; i < count; ++i) {
                struct v4l2_buffer qbuf{};
                qbuf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
                qbuf.memory = V4L2_MEMORY_DMABUF;
                qbuf.index = i;
                qbuf.m.fd = dmabuf_slots_[i].dmabuf_fd;
                qbuf.length = static_cast<uint32_t>(dmabuf_slots_[i].length);
                if (ioctlRetry(active_fd_, VIDIOC_QBUF, &qbuf) < 0) {
                    releaseVideoBuffers();
                    return Status::Error(ErrorCode::HardwareError, "DMABUF VIDIOC_QBUF failed");
                }
            }
            buffers_queued_ = true;
            return Status::Ok();
        }

        const uint32_t cap_12m =
            (paths_.buffer_count > 8U) ? std::min<uint32_t>(paths_.buffer_count, 12U) : 7U;
        const uint32_t mode_cap =
            (active_mode_.width >= 8192U || active_mode_.height >= 6144U)
                ? 5U
                : ((active_mode_.width >= 4096U && active_mode_.height >= 3072U)
                       ? (video_only_buffers_ ? 4U : cap_12m)
                       : (video_only_buffers_ ? 4U : paths_.buffer_count));
        const uint32_t target_bufs = std::min<uint32_t>(paths_.buffer_count, mode_cap);
        struct v4l2_requestbuffers req{};
        req.count = std::max<uint32_t>(target_bufs, 3U);
        req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        req.memory = V4L2_MEMORY_MMAP;
        bool want_non_coherent = false;
#ifdef V4L2_MEMORY_FLAG_NON_COHERENT
        if (!skip_cpu_cache_inval_) {
            req.flags = V4L2_MEMORY_FLAG_NON_COHERENT;
            want_non_coherent = true;
        }
#endif
        allocated_non_coherent_ = false;
        if (fd_ops_->ioctl(active_fd_, VIDIOC_REQBUFS, &req) < 0 || req.count == 0U) {
            if (!want_non_coherent) {
                return Status::Error(ErrorCode::HardwareError, "MMAP VIDIOC_REQBUFS failed");
            }
            req = {};
            req.count = std::max<uint32_t>(target_bufs, 3U);
            req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            req.memory = V4L2_MEMORY_MMAP;
            if (fd_ops_->ioctl(active_fd_, VIDIOC_REQBUFS, &req) < 0 || req.count == 0U) {
                return Status::Error(ErrorCode::HardwareError, "MMAP VIDIOC_REQBUFS failed");
            }
        } else {
            allocated_non_coherent_ = want_non_coherent;
        }
        active_memory_type_ = V4L2_MEMORY_MMAP;
        active_buf_count_ = req.count;
        buffers_allocated_ = true;
        mapped_bufs_.resize(req.count);
        for (uint32_t i = 0; i < req.count; ++i) {
            struct v4l2_buffer qbuf{};
            qbuf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            qbuf.memory = V4L2_MEMORY_MMAP;
            qbuf.index = i;
            if (fd_ops_->ioctl(active_fd_, VIDIOC_QUERYBUF, &qbuf) < 0) {
                releaseVideoBuffers();
                return Status::Error(ErrorCode::HardwareError, "VIDIOC_QUERYBUF failed");
            }
            void* ptr = fd_ops_->mmap(nullptr, qbuf.length, PROT_READ | PROT_WRITE, MAP_SHARED,
                                      active_fd_, static_cast<off_t>(qbuf.m.offset));
            if (ptr == MAP_FAILED || ptr == nullptr) {
                releaseVideoBuffers();
                return Status::Error(ErrorCode::IoError, "mmap failed on V4L2 buffer");
            }
            int exp_fd = -1;
            struct v4l2_exportbuffer expbuf{};
            expbuf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            expbuf.index = i;
            expbuf.flags = O_CLOEXEC | O_RDWR;
            if (fd_ops_->ioctl(active_fd_, VIDIOC_EXPBUF, &expbuf) == 0 && expbuf.fd >= 0) {
                exp_fd = expbuf.fd;
            }
            mapped_bufs_[i] = {ptr, qbuf.length, exp_fd};
            qbuf.flags = mmapQueueCacheFlags();
            if (ioctlRetry(active_fd_, VIDIOC_QBUF, &qbuf) < 0) {
                releaseVideoBuffers();
                return Status::Error(ErrorCode::HardwareError, "initial VIDIOC_QBUF failed");
            }
        }
        ++buffer_gen_;
        buffers_queued_ = true;
        return Status::Ok();
    }

    Status allocateAndQueuePdafBuffers() {
        releasePdafBuffers();
        if (pdaf_fd_ < 0 || pdaf_buffersize_ == 0U) {
            return Status::Error(ErrorCode::InvalidState, "PDAF node not ready");
        }
        struct v4l2_requestbuffers req{};
        const uint32_t pdaf_target_bufs = std::min<uint32_t>(paths_.buffer_count, 4U);
        req.count = std::max<uint32_t>(pdaf_target_bufs, 3U);
        req.type = V4L2_BUF_TYPE_META_CAPTURE;
        req.memory = V4L2_MEMORY_MMAP;
#ifdef V4L2_MEMORY_FLAG_NON_COHERENT
        req.flags = V4L2_MEMORY_FLAG_NON_COHERENT;
#endif
        if (fd_ops_->ioctl(pdaf_fd_, VIDIOC_REQBUFS, &req) < 0 || req.count == 0U) {
            req = {};
            req.count = std::max<uint32_t>(pdaf_target_bufs, 3U);
            req.type = V4L2_BUF_TYPE_META_CAPTURE;
            req.memory = V4L2_MEMORY_MMAP;
            if (fd_ops_->ioctl(pdaf_fd_, VIDIOC_REQBUFS, &req) < 0 || req.count == 0U) {
                return Status::Error(ErrorCode::HardwareError, "PDAF VIDIOC_REQBUFS failed");
            }
        }
        pdaf_bufs_.resize(req.count);
        for (uint32_t i = 0; i < req.count; ++i) {
            struct v4l2_buffer qbuf{};
            qbuf.type = V4L2_BUF_TYPE_META_CAPTURE;
            qbuf.memory = V4L2_MEMORY_MMAP;
            qbuf.index = i;
            if (fd_ops_->ioctl(pdaf_fd_, VIDIOC_QUERYBUF, &qbuf) < 0) {
                releasePdafBuffers();
                return Status::Error(ErrorCode::HardwareError, "PDAF VIDIOC_QUERYBUF failed");
            }
            void* ptr = fd_ops_->mmap(nullptr, qbuf.length, PROT_READ | PROT_WRITE, MAP_SHARED,
                                      pdaf_fd_, static_cast<off_t>(qbuf.m.offset));
            if (ptr == MAP_FAILED || ptr == nullptr) {
                releasePdafBuffers();
                return Status::Error(ErrorCode::IoError, "mmap failed on PDAF buffer");
            }
            pdaf_bufs_[i] = {ptr, qbuf.length, -1};
            if (ioctlRetry(pdaf_fd_, VIDIOC_QBUF, &qbuf) < 0) {
                releasePdafBuffers();
                return Status::Error(ErrorCode::HardwareError, "PDAF VIDIOC_QBUF failed");
            }
        }
        pdaf_buffers_queued_ = true;
        return Status::Ok();
    }

    void releaseVideoBuffers() {
        invalidateLeaseGuard();
        for (auto& b : mapped_bufs_) {
            if (b.expbuf_fd >= 0 && fd_ops_) {
                (void)fd_ops_->close(b.expbuf_fd);
                b.expbuf_fd = -1;
            }
            if (b.addr && b.len > 0U && fd_ops_) {
                (void)fd_ops_->munmap(b.addr, b.len);
            }
        }
        mapped_bufs_.clear();
        if (buffers_allocated_ && active_fd_ >= 0 && fd_ops_) {
            struct v4l2_requestbuffers req{};
            req.count = 0;
            req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            req.memory = active_memory_type_;
            (void)fd_ops_->ioctl(active_fd_, VIDIOC_REQBUFS, &req);
        }
        ++buffer_gen_;
        buffers_allocated_ = false;
        buffers_queued_ = false;
        active_buf_count_ = 0;
    }

    void releasePdafBuffers() {
        bool had_bufs = !pdaf_bufs_.empty();
        for (auto& b : pdaf_bufs_) {
            if (b.addr && b.len > 0U && fd_ops_) {
                (void)fd_ops_->munmap(b.addr, b.len);
            }
        }
        pdaf_bufs_.clear();
        if (had_bufs && pdaf_fd_ >= 0 && fd_ops_) {
            struct v4l2_requestbuffers req{};
            req.count = 0;
            req.type = V4L2_BUF_TYPE_META_CAPTURE;
            req.memory = V4L2_MEMORY_MMAP;
            (void)fd_ops_->ioctl(pdaf_fd_, VIDIOC_REQBUFS, &req);
        }
        pdaf_buffers_queued_ = false;
    }

    void releaseAllBuffers() {
        releasePdafBuffers();
        releaseVideoBuffers();
    }

    void subscribeFrameSync() {
        unsubscribeFrameSync();
        if (!fd_ops_) {
            return;
        }
        struct v4l2_event_subscription sub{};
        sub.type = V4L2_EVENT_FRAME_SYNC;
        if (sensor_fd_ >= 0 && fd_ops_->ioctl(sensor_fd_, VIDIOC_SUBSCRIBE_EVENT, &sub) == 0) {
            event_fd_ = sensor_fd_;
            frame_sync_subscribed_ = true;
            return;
        }
        if (active_fd_ >= 0 && fd_ops_->ioctl(active_fd_, VIDIOC_SUBSCRIBE_EVENT, &sub) == 0) {
            event_fd_ = active_fd_;
            frame_sync_subscribed_ = true;
        }
    }

    void unsubscribeFrameSync() {
        if (frame_sync_subscribed_ && event_fd_ >= 0 && fd_ops_) {
            struct v4l2_event_subscription sub{};
            sub.type = V4L2_EVENT_FRAME_SYNC;
            (void)fd_ops_->ioctl(event_fd_, VIDIOC_UNSUBSCRIBE_EVENT, &sub);
        }
        frame_sync_subscribed_ = false;
        event_fd_ = -1;
        sof_ring_.fill({});
        sof_ring_next_ = 0U;
    }

    struct SofRingEntry {
        uint32_t seq = 0;
        uint64_t mono_ns = 0;
        bool valid = false;
    };

    std::shared_ptr<V4l2FdOps> fd_ops_;
    V4l2DevicePaths paths_;
    V4l2MediaTopology topology_;
    V4l2NegotiatedFormat negotiated_;
    SensorMode active_mode_;
    std::vector<struct media_link_desc> links_;
    std::vector<MappedBuf> mapped_bufs_;
    std::vector<MappedBuf> pdaf_bufs_;
    std::vector<V4l2DmaBufSlot> dmabuf_slots_;
    std::shared_ptr<LeaseGuard> lease_guard_;
    uint64_t buffer_gen_ = 1ULL;
    std::array<SofRingEntry, 8> sof_ring_{};
    size_t sof_ring_next_ = 0;
    uint32_t active_memory_type_ = V4L2_MEMORY_MMAP;
    uint32_t active_buf_count_ = 0;
    uint32_t pdaf_buffersize_ = 0;
    uint32_t last_frame_sync_seq_ = 0;
    uint32_t active_mbus_code_ = 0;
    uint32_t mmapQueueCacheFlags() const {
        uint32_t flags = 0U;
#ifdef V4L2_BUF_FLAG_NO_CACHE_CLEAN
        flags |= V4L2_BUF_FLAG_NO_CACHE_CLEAN;
#endif
#ifdef V4L2_BUF_FLAG_NO_CACHE_INVALIDATE
        if (skip_cpu_cache_inval_ && !allocated_non_coherent_) {
            flags |= V4L2_BUF_FLAG_NO_CACHE_INVALIDATE;
        }
#endif
        return flags;
    }

    void setVideoOnlyBuffers(bool video_only) override { video_only_buffers_ = video_only; }
    void setSkipCpuCacheInvalidate(bool skip_inval) override {
        skip_cpu_cache_inval_ = skip_inval;
    }

    bool buffers_allocated_ = false;
    bool allocated_non_coherent_ = false;
    bool buffers_queued_ = false;
    bool pdaf_buffers_queued_ = false;
    bool streaming_ = false;
    bool pdaf_streaming_ = false;
    bool frame_sync_subscribed_ = false;
    bool warm_standby_ = false;
    bool resumed_from_warm_standby_ = false;
    bool uses_mtk_raw10_packing_ = false;
    bool video_only_buffers_ = false;
    bool skip_cpu_cache_inval_ = false;
    bool has_last_exposure_ = false;
    int32_t last_vblank_ = 0;
    uint32_t last_shutter_ = 0U;
    uint32_t last_gain_64_ = 0U;
    bool has_last_vcm_ = false;
    uint16_t last_vcm_code_ = 0U;
    bool has_last_flips_ = false;
    bool last_hflip_ = false;
    bool last_vflip_ = false;
    int media_fd_ = -1;
    int sensor_fd_ = -1;
    int seninf_fd_ = -1;
    int raw_fd_ = -1;
    int full_fd_ = -1;
    int pdaf_fd_ = -1;
    int vcm_fd_ = -1;
    int flash_fd_ = -1;
    int active_fd_ = -1;
    int event_fd_ = -1;
};

}

std::shared_ptr<V4l2FdOps> createPosixV4l2FdOps() {
    return std::make_shared<PosixV4l2FdOps>();
}

std::shared_ptr<IV4l2Transport> V4l2CaptureBackend::createMediaControllerTransport(
    std::shared_ptr<V4l2FdOps> fd_ops) {
    if (!fd_ops) {
        fd_ops = createPosixV4l2FdOps();
    }
    return std::make_shared<MediaControllerV4l2Transport>(std::move(fd_ops));
}

V4l2CaptureBackend::V4l2CaptureBackend(V4l2DevicePaths paths,
                                       std::shared_ptr<IV4l2Transport> transport)
    : paths_(std::move(paths)), transport_(std::move(transport)) {
#if defined(__linux__)
    if (!transport_) {
        transport_ = createMediaControllerTransport(createPosixV4l2FdOps());
    }
#endif
}

V4l2CaptureBackend::V4l2CaptureBackend(V4l2DevicePaths paths, std::shared_ptr<V4l2FdOps> fd_ops)
    : paths_(std::move(paths)),
      transport_(fd_ops ? createMediaControllerTransport(std::move(fd_ops)) : nullptr) {}

V4l2CaptureBackend::~V4l2CaptureBackend() {
    close();
}

uint32_t V4l2CaptureBackend::mbusCodeForCfa(CfaPattern cfa) {
    switch (cfa) {
        case CfaPattern::Rggb:
            return MEDIA_BUS_FMT_SRGGB10_1X10;
        case CfaPattern::Grbg:
            return MEDIA_BUS_FMT_SGRBG10_1X10;
        case CfaPattern::Gbrg:
            return MEDIA_BUS_FMT_SGBRG10_1X10;
        case CfaPattern::Bggr:
            return MEDIA_BUS_FMT_SBGGR10_1X10;
    }
    return MEDIA_BUS_FMT_SRGGB10_1X10;
}

CfaPattern V4l2CaptureBackend::cfaForMbusCode(uint32_t mbus_code, CfaPattern fallback) {
    switch (mbus_code) {
        case MEDIA_BUS_FMT_SRGGB10_1X10:
            return CfaPattern::Rggb;
        case MEDIA_BUS_FMT_SGRBG10_1X10:
            return CfaPattern::Grbg;
        case MEDIA_BUS_FMT_SGBRG10_1X10:
            return CfaPattern::Gbrg;
        case MEDIA_BUS_FMT_SBGGR10_1X10:
            return CfaPattern::Bggr;
        default:
            return fallback;
    }
}

uint64_t V4l2CaptureBackend::monotonicToBoottimeNs(uint64_t timestamp_ns, uint32_t v4l2_buf_flags,
                                                   int64_t boottime_minus_monotonic_ns) {
    if ((v4l2_buf_flags & V4L2_BUF_FLAG_TIMESTAMP_MASK) == V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC &&
        boottime_minus_monotonic_ns > 0LL) {
        return timestamp_ns + static_cast<uint64_t>(boottime_minus_monotonic_ns);
    }
    return timestamp_ns;
}

V4l2NegotiatedFormat V4l2CaptureBackend::computeFormatForMode(const SensorMode& mode) {
    V4l2NegotiatedFormat fmt;
    fmt.width = mode.width;
    fmt.height = mode.height;
    uint32_t raw_row = (mode.width / 4U) * 5U;
    fmt.bytes_per_line = (raw_row + 15U) & ~15U;
    fmt.image_size = fmt.bytes_per_line * mode.height;
    fmt.fourcc = V4L2_PIX_FMT_SRGGB10P;
    fmt.mbus_code = mbusCodeForCfa(mode.cfa);
    fmt.uses_cam_a_bypass = (mode.width > 4096U || mode.is_quad_bayer);
    fmt.pdaf_enabled = !fmt.uses_cam_a_bypass && mode.has_pdaf && mode.pdaf_width_bytes > 0U &&
                       mode.pdaf_height_lines > 0U;
    return fmt;
}

Status V4l2CaptureBackend::open(const SensorProfile& profile) {
    std::lock_guard<std::mutex> lk(mu_);
    if (opened_) {
        return Status::Ok();
    }
    if (!transport_) {
        return Status::Error(ErrorCode::HardwareError,
                             "no V4L2 transport available on this platform");
    }
    if (warm_standby_) {
        Status rst = transport_->resumeFromWarmStandby(paths_);
        if (!rst.ok()) {
            transport_->closeDevices();
            warm_standby_ = false;
            configured_ = false;
            return rst;
        }
        profile_ = profile;
        opened_ = true;
        warm_standby_ = false;
        ++warm_reopen_count_;
        return Status::Ok();
    }
    Status st = transport_->openDevices(paths_);
    if (!st.ok()) {
        return st;
    }
    profile_ = profile;
    current_vcm_code_ = profile.vcm_gravity.infinity_code_horiz;
    opened_ = true;
    warm_standby_ = false;
    seq_ = 0;
    return Status::Ok();
}

Status V4l2CaptureBackend::configureModeLocked(const SensorMode& mode) {
    if (!opened_) {
        return Status::Error(ErrorCode::InvalidState, "backend not opened");
    }
    configured_ = false;
    if (streaming_) {
        Status stop_st = stopStreamingLocked();
        if (!stop_st.ok()) {
            return stop_st;
        }
    }
    V4l2NegotiatedFormat fmt;
    Status st = transport_->negotiateFormat(mode, &fmt);
    if (!st.ok()) {
        return st;
    }
    active_mode_ = mode;
    negotiated_ = fmt;
    uint32_t active_code = transport_->activeMbusCode();
    if (active_code != 0U) {
        negotiated_.mbus_code = active_code;
    }
    configured_ = true;
    return Status::Ok();
}

Status V4l2CaptureBackend::configureMode(const SensorMode& mode) {
    std::lock_guard<std::mutex> lk(mu_);
    return configureModeLocked(mode);
}

Status V4l2CaptureBackend::startStreaming() {
    std::lock_guard<std::mutex> lk(mu_);
    if (!opened_ || !configured_) {
        return Status::Error(ErrorCode::InvalidState, "backend not configured");
    }
    if (streaming_) {
        return Status::Ok();
    }
    Status st = transport_->setStreaming(true);
    if (!st.ok()) {
        return st;
    }
    streaming_ = true;
    return Status::Ok();
}

Status V4l2CaptureBackend::stopStreamingLocked() {
    if (!pending_exposures_.empty()) {
        last_exposure_ns_ = pending_exposures_.back().exposure_ns;
        last_analog_gain_ = pending_exposures_.back().analog_gain;
        pending_exposures_.clear();
    }
    if (!streaming_) {
        return Status::Ok();
    }
    Status st = transport_->setStreaming(false);
    streaming_ = false;
    return st;
}

Status V4l2CaptureBackend::stopStreaming() {
    std::lock_guard<std::mutex> lk(mu_);
    return stopStreamingLocked();
}

Status V4l2CaptureBackend::dequeueFrame(CapturedFrame* out_frame) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!streaming_ || !out_frame) {
        return Status::Error(ErrorCode::InvalidState, "backend not streaming");
    }
    Status st = transport_->pullFrame(profile_, active_mode_, ++seq_, out_frame);
    if (!st.ok()) {
        return st;
    }
    while (!pending_exposures_.empty() && pending_exposures_.front().apply_at_seq <= seq_) {
        last_exposure_ns_ = pending_exposures_.front().exposure_ns;
        last_analog_gain_ = pending_exposures_.front().analog_gain;
        pending_exposures_.pop_front();
    }
    out_frame->vcm_code = current_vcm_code_;
    out_frame->exposure_ns = last_exposure_ns_;
    out_frame->analog_gain = last_analog_gain_;
    return Status::Ok();
}

Status V4l2CaptureBackend::setMode(uint32_t mode_id, bool) {
    std::lock_guard<std::mutex> lk(mu_);
    const SensorMode* m = profile_.findMode(mode_id);
    if (!m) {
        return Status::Error(ErrorCode::NotFound, "unknown sensor mode id");
    }
    return configureModeLocked(*m);
}

Status V4l2CaptureBackend::applyExposure(uint64_t exposure_ns, float analog_gain,
                                         uint64_t frame_duration_ns) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!opened_ || !transport_) {
        return Status::Error(ErrorCode::InvalidState, "backend not opened");
    }
    Status st = transport_->applyExposure(active_mode_, exposure_ns, analog_gain, frame_duration_ns);
    if (st.ok()) {
        if (paths_.exposure_pipeline_lag_frames == 0U || !streaming_) {
            pending_exposures_.clear();
            last_exposure_ns_ = exposure_ns;
            last_analog_gain_ = analog_gain;
        } else {
            const uint64_t target_seq =
                seq_ + 1ULL + static_cast<uint64_t>(paths_.exposure_pipeline_lag_frames);
            if (!pending_exposures_.empty() && pending_exposures_.back().apply_at_seq == target_seq) {
                pending_exposures_.back().exposure_ns = exposure_ns;
                pending_exposures_.back().analog_gain = analog_gain;
            } else {
                pending_exposures_.push_back({target_seq, exposure_ns, analog_gain});
            }
        }
    }
    return st;
}

Status V4l2CaptureBackend::readTemperatureC(float* out_temp_c) {
    if (!out_temp_c) {
        return Status::Error(ErrorCode::InvalidArgument, "out_temp_c is null");
    }
    const std::string path = "/sys/devices/platform/soc/11eb1000.i2c/i2c-4/4-0010/temp_c";
    std::error_code ec;
    if (!fs::exists(path, ec) || ec) {
        *out_temp_c = 35.0f;
        return Status::Ok();
    }
    std::ifstream f(path);
    int temp_c = 35;
    if (f.is_open() && (f >> temp_c)) {
        *out_temp_c = static_cast<float>(temp_c);
        return Status::Ok();
    }
    *out_temp_c = 35.0f;
    return Status::Ok();
}

Status V4l2CaptureBackend::moveTo(uint16_t code) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!opened_ || !transport_) {
        return Status::Error(ErrorCode::InvalidState, "backend not opened");
    }
    uint16_t clamped = std::clamp(code, profile_.vcm_gravity.min_code, profile_.vcm_gravity.max_code);
    Status st = transport_->moveVcm(clamped);
    if (st.ok()) {
        current_vcm_code_ = clamped;
        last_vcm_move_ns_ = monotonicBoottimeNs();
    }
    return st;
}

Status V4l2CaptureBackend::setTorch(bool enable) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!transport_) {
        return Status::Error(ErrorCode::HardwareError, "no V4L2 transport available");
    }
    if (!opened_) {
        return transport_->setTorchOffline(paths_, enable);
    }
    return transport_->setTorch(enable);
}

Status V4l2CaptureBackend::armStrobe(uint32_t duration_ms) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!opened_ || !transport_) {
        return Status::Error(ErrorCode::InvalidState, "backend not opened");
    }
    return transport_->armStrobe(duration_ms);
}

Status V4l2CaptureBackend::setFlipOrientation(bool hflip, bool vflip) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!opened_ || !transport_) {
        return Status::Error(ErrorCode::InvalidState, "backend not opened");
    }
    Status st = transport_->setFlips(hflip, vflip);
    if (st.ok()) {
        uint32_t updated_code = transport_->activeMbusCode();
        if (updated_code != 0U) {
            negotiated_.mbus_code = updated_code;
        }
    }
    return st;
}

Status V4l2CaptureBackend::setDmaBufSlots(std::vector<V4l2DmaBufSlot> slots) {
    std::lock_guard<std::mutex> lk(mu_);
    paths_.dmabuf_slots = slots;
    if (!slots.empty()) {
        paths_.memory_mode = V4l2MemoryMode::DmaBuf;
    }
    if (transport_) {
        return transport_->setDmaBufSlots(std::move(slots));
    }
    return Status::Ok();
}

V4l2MediaTopology V4l2CaptureBackend::mediaTopology() const {
    std::lock_guard<std::mutex> lk(mu_);
    return transport_ ? transport_->topology() : V4l2MediaTopology{};
}

uint32_t V4l2CaptureBackend::lastFrameSyncSequence() const {
    std::lock_guard<std::mutex> lk(mu_);
    return transport_ ? transport_->lastFrameSyncSequence() : 0U;
}

std::vector<V4l2ExportedDmabuf> V4l2CaptureBackend::exportedVideoDmabufs() const {
    std::lock_guard<std::mutex> lk(mu_);
    return transport_ ? transport_->exportedVideoDmabufs() : std::vector<V4l2ExportedDmabuf>{};
}

Status V4l2CaptureBackend::enterWarmStandby() {
    std::lock_guard<std::mutex> lk(mu_);
    if (!opened_) {
        return Status::Ok();
    }
    if (!transport_) {
        streaming_ = false;
        opened_ = false;
        configured_ = false;
        warm_standby_ = false;
        return Status::Ok();
    }
    Status st = transport_->enterWarmStandby();
    streaming_ = false;
    if (!st.ok()) {
        transport_->closeDevices();
        opened_ = false;
        configured_ = false;
        warm_standby_ = false;
        return st;
    }
    opened_ = false;
    configured_ = false;
    warm_standby_ = true;
    return Status::Ok();
}

void V4l2CaptureBackend::closeNow() {
    std::lock_guard<std::mutex> lk(mu_);
    if (streaming_) {
        (void)stopStreamingLocked();
    }
    if ((opened_ || warm_standby_) && transport_) {
        transport_->closeDevices();
    }
    opened_ = false;
    configured_ = false;
    warm_standby_ = false;
}

void V4l2CaptureBackend::close() {
    closeNow();
}

Status V4l2CaptureBackend::readEeprom(uint32_t offset, uint32_t length,
                                      std::vector<uint8_t>* out) const {
    if (!out || length == 0U || length > 65536U || offset > 65536U - length) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid EEPROM read range");
    }
    std::string primary;
    {
        std::lock_guard<std::mutex> lk(mu_);
        primary = paths_.eeprom_sysfs_path;
    }
    static constexpr const char* kDefaultEepromPath =
        "/sys/devices/platform/soc/11eb1000.i2c/i2c-4/4-0010/eeprom";
    const bool allow_nvmem_fallback = primary.empty() || primary == kDefaultEepromPath;
    const char* candidates[2] = {
        primary.empty() ? nullptr : primary.c_str(),
        allow_nvmem_fallback ? "/sys/bus/nvmem/devices/4-0050/nvmem" : nullptr,
    };
    int fd = -1;
    for (const char* path : candidates) {
        if (!path || !path[0]) {
            continue;
        }
        int open_flags = O_RDONLY | O_CLOEXEC;
#ifdef O_NOFOLLOW
        open_flags |= O_NOFOLLOW;
#endif
        fd = ::open(path, open_flags);
        if (fd >= 0) {
            break;
        }
    }
    if (fd < 0) {
        return Status::Error(ErrorCode::IoError, "failed opening V4L2 EEPROM sysfs");
    }
    std::vector<uint8_t> buf(length);
    size_t done = 0U;
    while (done < length) {
        const ssize_t n =
            ::pread(fd, buf.data() + done, length - done, static_cast<off_t>(offset + done));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            ::close(fd);
            return Status::Error(ErrorCode::IoError, "failed reading V4L2 EEPROM sysfs");
        }
        if (n == 0) {
            break;
        }
        done += static_cast<size_t>(n);
    }
    ::close(fd);
    if (done == 0U) {
        return Status::Error(ErrorCode::IoError, "empty V4L2 EEPROM sysfs read");
    }
    buf.resize(done);
    *out = std::move(buf);
    return Status::Ok();
}

void V4l2CaptureBackend::setPdafRoi(const std::array<float, 4>& roi_norm) {
    std::shared_ptr<IV4l2Transport> tr;
    {
        std::lock_guard<std::mutex> lk(mu_);
        tr = transport_;
    }
    if (tr) {
        tr->setPdafRoi(roi_norm);
    }
}

void V4l2CaptureBackend::setVideoOnlyBuffers(bool video_only) {
    std::shared_ptr<IV4l2Transport> tr;
    {
        std::lock_guard<std::mutex> lk(mu_);
        tr = transport_;
    }
    if (tr) {
        tr->setVideoOnlyBuffers(video_only);
    }
}

void V4l2CaptureBackend::setSkipCpuCacheInvalidate(bool skip_inval) {
    std::shared_ptr<IV4l2Transport> tr;
    {
        std::lock_guard<std::mutex> lk(mu_);
        tr = transport_;
    }
    if (tr) {
        tr->setSkipCpuCacheInvalidate(skip_inval);
    }
}

void V4l2CaptureBackend::updateProfile(const SensorProfile& profile) {
    std::lock_guard<std::mutex> lk(mu_);
    profile_ = profile;
}

void V4l2CaptureBackend::decodePdafMetaBuffer(const uint8_t* data, size_t bytes,
                                              uint32_t width_bytes, uint32_t height_lines,
                                              const std::array<float, 4>& af_roi_norm,
                                              PdafRoiSamples* out_pdaf, float dcc_coeff) {
    decodePdafMetaBufferImpl(data, bytes, width_bytes, height_lines, af_roi_norm, out_pdaf,
                             dcc_coeff);
}

}
