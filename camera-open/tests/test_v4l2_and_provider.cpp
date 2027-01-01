/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/AiPhotoEngine.h"
#include "mindone/cam/Imx766Profile.h"
#include "mindone/cam/IspPipeline.h"
#include "mindone/cam/JpegEncoder.h"
#include "mindone/cam/RawUnpacker.h"
#include "mindone/cam/gpu/VulkanIspPipeline.h"
#include "mindone/cam/hal/CameraProviderAidl.h"
#include "mindone/cam/hal/CameraSessionCore.h"
#include "mindone/cam/hal/CrosGrallocNv12Probe.h"
#include "mindone/cam/hal/HallFlipMonitor.h"
#include "mindone/cam/hal/HfImuPoller.h"
#include "mindone/cam/hal/OisController.h"
#include "mindone/cam/hal/V4l2CaptureBackend.h"

#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

using namespace mindone::cam;
using namespace mindone::cam::gpu;
using namespace mindone::cam::hal;

int g_checks = 0;

void failAt(const char* expr, int line) {
    std::cerr << "CHECK failed at line " << line << ": " << expr << "\n";
    std::abort();
}

#define CHECK(expr)                    \
    do {                               \
        if (!(expr)) {                 \
            failAt(#expr, __LINE__);   \
        }                              \
        ++g_checks;                    \
    } while (0)

struct TempDir {
    std::filesystem::path dir;
    explicit TempDir(const std::string& tag) {
        std::error_code ec;
        auto base = std::filesystem::temp_directory_path(ec);
        if (ec || base.empty()) {
            base = std::filesystem::current_path(ec);
        }
        dir = base / ("mindone_stage2_" + tag + "_" + std::to_string(static_cast<long>(::getpid())));
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir, ec);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

void writeFile(const std::filesystem::path& p, const std::string& data) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(data.data(), static_cast<std::streamsize>(data.size()));
    f.flush();
}

void writeRaw10Pattern(uint8_t* dst, size_t dst_cap, uint32_t width, uint32_t height,
                       uint32_t stride, uint32_t frame_seed) {
    std::vector<uint16_t> pixels(static_cast<size_t>(width) * height);
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            uint16_t v = static_cast<uint16_t>(
                128U + ((x * 5U + y * 3U + frame_seed * 11U) & 0x2FFU));
            pixels[static_cast<size_t>(y) * width + x] = std::min<uint16_t>(v, 1023U);
        }
    }
    std::vector<uint8_t> packed;
    CHECK(packMtkRaw10(pixels.data(), width, height, &packed).ok());
    const uint32_t row_bytes = (width / 4U) * 5U;
    std::memset(dst, 0, dst_cap);
    for (uint32_t y = 0; y < height; ++y) {
        size_t dst_off = static_cast<size_t>(y) * stride;
        if (dst_off + row_bytes <= dst_cap) {
            std::memcpy(dst + dst_off, packed.data() + static_cast<size_t>(y) * row_bytes,
                        row_bytes);
        }
    }
}

class MockMindOneKernelDriver : public V4l2FdOps {
  public:
    enum class NodeKind {
        Media,
        Sensor,
        Seninf,
        CamsvRaw,
        CamsvPdaf,
        CamARaw,
        Vcm,
        Flash,
    };

    struct LinkRecord {
        struct media_link_desc desc{};
    };

    struct VideoNodeState {
        uint32_t width = 4096;
        uint32_t height = 3072;
        uint32_t bpl = 5120;
        uint32_t sizeimage = 5120U * 3072U;
        uint32_t pixelformat = V4L2_PIX_FMT_SRGGB10P;
        uint32_t memory = V4L2_MEMORY_MMAP;
        bool streaming = false;
        uint32_t sequence = 0;
        std::vector<std::vector<uint8_t>> mmap_storage;
        std::vector<int> dmabuf_fds;
        std::deque<uint32_t> queued;
    };

    MockMindOneKernelDriver() {
        auto addEnt = [&](uint32_t id, const char* name, uint32_t type, uint16_t pads,
                          uint16_t links, uint32_t major, uint32_t minor, const std::string& path) {
            struct media_entity_desc e{};
            e.id = id;
            std::strncpy(e.name, name, sizeof(e.name) - 1U);
            e.type = type;
            e.pads = pads;
            e.links = links;
            e.dev.major = major;
            e.dev.minor = minor;
            entities_.push_back(e);
            dev_map_[(static_cast<uint64_t>(major) << 32ULL) | minor] = path;
        };

        addEnt(1, "mindone-imx766 4-0010", MEDIA_ENT_F_CAM_SENSOR, 1, 1, 81, 10, "/dev/v4l-subdev0");
        addEnt(2, "mtk-seninf-isp6s", MEDIA_ENT_F_VID_IF_BRIDGE, 4, 3, 81, 12, "/dev/v4l-subdev2");
        addEnt(3, "mtk-camsv-raw", MEDIA_ENT_F_IO_V4L, 1, 0, 81, 0, "/dev/video0");
        addEnt(4, "mtk-camsv-pdaf", MEDIA_ENT_F_IO_V4L, 1, 0, 81, 1, "/dev/video1");
        addEnt(5, "mtk-cam-raw-a", MEDIA_ENT_F_IO_V4L, 1, 0, 81, 2, "/dev/video2");
        addEnt(6, "dw9800w-vcm 4-000c", MEDIA_ENT_F_LENS, 0, 0, 81, 11, "/dev/v4l-subdev1");
        addEnt(7, "mindone-flash-gpio", MEDIA_ENT_F_FLASH, 0, 0, 81, 13, "/dev/v4l-subdev3");

        auto addLink = [&](uint32_t src_e, uint16_t src_p, uint32_t dst_e, uint16_t dst_p,
                           uint32_t flags) {
            LinkRecord lr;
            lr.desc.source.entity = src_e;
            lr.desc.source.index = src_p;
            lr.desc.source.flags = MEDIA_PAD_FL_SOURCE;
            lr.desc.sink.entity = dst_e;
            lr.desc.sink.index = dst_p;
            lr.desc.sink.flags = MEDIA_PAD_FL_SINK;
            lr.desc.flags = flags;
            links_.push_back(lr);
        };
        addLink(1, 0, 2, 0, MEDIA_LNK_FL_ENABLED | MEDIA_LNK_FL_IMMUTABLE);
        addLink(2, 1, 3, 0, MEDIA_LNK_FL_ENABLED);
        addLink(2, 2, 4, 0, MEDIA_LNK_FL_ENABLED);
        addLink(2, 3, 5, 0, 0);

        cama_state_.width = 8192;
        cama_state_.height = 6144;
        cama_state_.bpl = 10240;
        cama_state_.sizeimage = 10240U * 6144U;
        pdaf_state_.width = 2560;
        pdaf_state_.height = 768;
        pdaf_state_.bpl = 2560;
        pdaf_state_.sizeimage = 2560U * 768U;
        pdaf_state_.pixelformat = V4L2_META_FMT_MTK_PDAF;
    }

    int open(const char* path, int) override {
        std::lock_guard<std::mutex> lock(mu_);
        last_errno_ = 0;
        NodeKind kind;
        if (std::strcmp(path, "/dev/media0") == 0) {
            kind = NodeKind::Media;
        } else if (std::strcmp(path, "/dev/v4l-subdev0") == 0) {
            kind = NodeKind::Sensor;
        } else if (std::strcmp(path, "/dev/v4l-subdev2") == 0) {
            kind = NodeKind::Seninf;
        } else if (std::strcmp(path, "/dev/video0") == 0) {
            kind = NodeKind::CamsvRaw;
        } else if (std::strcmp(path, "/dev/video1") == 0) {
            kind = NodeKind::CamsvPdaf;
        } else if (std::strcmp(path, "/dev/video2") == 0) {
            kind = NodeKind::CamARaw;
        } else if (std::strcmp(path, "/dev/v4l-subdev1") == 0) {
            kind = NodeKind::Vcm;
        } else if (std::strcmp(path, "/dev/v4l-subdev3") == 0) {
            kind = NodeKind::Flash;
        } else {
            last_errno_ = ENOENT;
            return -1;
        }
        int fd = next_fd_++;
        open_fds_[fd] = kind;
        if (kind == NodeKind::Media) {
            open_media_calls_++;
        } else if (kind == NodeKind::Sensor) {
            open_sensor_calls_++;
        } else if (kind == NodeKind::CamsvRaw) {
            open_raw_calls_++;
        } else if (kind == NodeKind::Vcm) {
            open_vcm_calls_++;
        }
        return fd;
    }

    int close(int fd) override {
        std::lock_guard<std::mutex> lock(mu_);
        last_errno_ = 0;
        auto eit = exported_dmabuf_fds_.find(fd);
        if (eit != exported_dmabuf_fds_.end()) {
            exported_dmabuf_fds_.erase(eit);
            expbuf_close_calls_++;
            return 0;
        }
        auto it = open_fds_.find(fd);
        if (it == open_fds_.end()) {
            last_errno_ = EBADF;
            return -1;
        }
        if (it->second == NodeKind::Vcm) {
            close_vcm_calls_++;
        }
        open_fds_.erase(it);
        return 0;
    }

    int ioctl(int fd, unsigned long request, void* arg) override {
        std::lock_guard<std::mutex> lock(mu_);
        last_errno_ = 0;
        if (request == DMA_BUF_IOCTL_SYNC &&
            (dmabuf_backing_.find(fd) != dmabuf_backing_.end() ||
             exported_dmabuf_fds_.find(fd) != exported_dmabuf_fds_.end())) {
            auto* sync = static_cast<struct dma_buf_sync*>(arg);
            if (!sync) {
                last_errno_ = EINVAL;
                return -1;
            }
            dmabuf_sync_log_.push_back({fd, sync->flags});
            return 0;
        }
        auto it = open_fds_.find(fd);
        if (it == open_fds_.end()) {
            last_errno_ = EBADF;
            return -1;
        }
        switch (it->second) {
            case NodeKind::Media:
                return handleMediaIoctl(request, arg);
            case NodeKind::Sensor:
                return handleSensorIoctl(request, arg);
            case NodeKind::Seninf:
                return handleSeninfIoctl(request, arg);
            case NodeKind::CamsvRaw:
                return handleVideoIoctl(&raw_state_, false, false, request, arg);
            case NodeKind::CamARaw:
                return handleVideoIoctl(&cama_state_, false, true, request, arg);
            case NodeKind::CamsvPdaf:
                return handleVideoIoctl(&pdaf_state_, true, false, request, arg);
            case NodeKind::Vcm:
                return handleVcmIoctl(request, arg);
            case NodeKind::Flash:
                return handleFlashIoctl(request, arg);
        }
        last_errno_ = ENOTTY;
        return -1;
    }

    int poll(struct pollfd* fds, unsigned long nfds, int) override {
        {
            std::unique_lock<std::mutex> block_lock(poll_gate_mu_);
            if (block_video_poll_) {
                poll_waiting_ = true;
                poll_gate_cv_.notify_all();
                poll_gate_cv_.wait(block_lock, [this]() { return !block_video_poll_; });
                poll_waiting_ = false;
            }
        }
        std::lock_guard<std::mutex> lock(mu_);
        last_errno_ = 0;
        if (inject_poll_timeout_) {
            inject_poll_timeout_ = false;
            return 0;
        }
        if (inject_poll_err_) {
            inject_poll_err_ = false;
            if (nfds > 0U) {
                fds[0].revents = POLLERR | POLLHUP;
            }
            return 1;
        }
        int ready = 0;
        for (unsigned long i = 0; i < nfds; ++i) {
            fds[i].revents = 0;
            auto it = open_fds_.find(fds[i].fd);
            if (it == open_fds_.end()) {
                fds[i].revents = POLLNVAL;
                ready++;
                continue;
            }
            if ((fds[i].events & POLLPRI) != 0 && frame_sync_subscribed_ &&
                it->second == NodeKind::Sensor) {
                fds[i].revents |= POLLPRI;
                pending_frame_sync_ = true;
                ready++;
            }
            if ((fds[i].events & POLLIN) != 0) {
                if (it->second == NodeKind::CamsvRaw && raw_state_.streaming &&
                    !raw_state_.queued.empty()) {
                    fds[i].revents |= POLLIN;
                    ready++;
                } else if (it->second == NodeKind::CamARaw && cama_state_.streaming &&
                           !cama_state_.queued.empty()) {
                    fds[i].revents |= POLLIN;
                    ready++;
                } else if (it->second == NodeKind::CamsvPdaf && pdaf_state_.streaming &&
                           !pdaf_state_.queued.empty()) {
                    pdaf_poll_count_++;
                    if (inject_pdaf_poll_err_) {
                        inject_pdaf_poll_err_ = false;
                        fds[i].revents |= (POLLERR | POLLHUP);
                    } else {
                        fds[i].revents |= POLLIN;
                    }
                    ready++;
                }
            }
        }
        return ready;
    }

    void* mmap(void*, size_t length, int, int, int fd, off_t offset) override {
        std::lock_guard<std::mutex> lock(mu_);
        last_errno_ = 0;
        auto it = open_fds_.find(fd);
        if (it == open_fds_.end()) {
            last_errno_ = EBADF;
            return MAP_FAILED;
        }
        VideoNodeState* st = videoStateForKind(it->second);
        if (!st) {
            last_errno_ = EINVAL;
            return MAP_FAILED;
        }
        uint32_t idx = static_cast<uint32_t>(offset / 0x1000000LL);
        if (idx >= st->mmap_storage.size() || st->mmap_storage[idx].size() < length) {
            last_errno_ = EINVAL;
            return MAP_FAILED;
        }
        void* ptr = st->mmap_storage[idx].data();
        active_mmaps_[ptr] = length;
        total_mmap_calls_++;
        return ptr;
    }

    int munmap(void* addr, size_t) override {
        std::lock_guard<std::mutex> lock(mu_);
        last_errno_ = 0;
        auto it = active_mmaps_.find(addr);
        if (it == active_mmaps_.end()) {
            last_errno_ = EINVAL;
            return -1;
        }
        active_mmaps_.erase(it);
        return 0;
    }

    int lastErrno() const override {
        std::lock_guard<std::mutex> lock(mu_);
        return last_errno_;
    }

    std::string resolveDevNode(uint32_t major, uint32_t minor) const override {
        std::lock_guard<std::mutex> lock(mu_);
        auto it = dev_map_.find((static_cast<uint64_t>(major) << 32ULL) | minor);
        return it == dev_map_.end() ? std::string{} : it->second;
    }

    int64_t boottimeMinusMonotonicNs() const override {
        std::lock_guard<std::mutex> lock(mu_);
        return boottime_delta_ns_;
    }

    void pauseVideoPoll(bool pause) {
        {
            std::lock_guard<std::mutex> lock(poll_gate_mu_);
            block_video_poll_ = pause;
        }
        poll_gate_cv_.notify_all();
    }

    bool waitUntilPollBlocked(int timeout_ms) {
        std::unique_lock<std::mutex> lock(poll_gate_mu_);
        return poll_gate_cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                                      [this]() { return poll_waiting_; });
    }

    void registerExternalDmaBuf(int dmabuf_fd, uint8_t* backing, size_t len) {
        std::lock_guard<std::mutex> lock(mu_);
        dmabuf_backing_[dmabuf_fd] = {backing, len};
    }

    size_t openFdCount() const {
        std::lock_guard<std::mutex> lock(mu_);
        return open_fds_.size();
    }

    size_t activeMmapCount() const {
        std::lock_guard<std::mutex> lock(mu_);
        return active_mmaps_.size();
    }

    uint32_t totalMmapCalls() const {
        std::lock_guard<std::mutex> lock(mu_);
        return total_mmap_calls_;
    }

    bool linkEnabled(uint32_t src_e, uint16_t src_p, uint32_t dst_e) const {
        std::lock_guard<std::mutex> lock(mu_);
        for (const auto& lk : links_) {
            if (lk.desc.source.entity == src_e && lk.desc.source.index == src_p &&
                lk.desc.sink.entity == dst_e) {
                return (lk.desc.flags & MEDIA_LNK_FL_ENABLED) != 0U;
            }
        }
        return false;
    }

    void setVideoSequence(uint32_t seq) {
        std::lock_guard<std::mutex> lock(mu_);
        raw_state_.sequence = seq;
    }

    bool selection_returns_enotty_ = false;
    bool inject_poll_timeout_ = false;
    bool inject_poll_err_ = false;
    bool inject_pdaf_poll_err_ = false;
    bool inject_dqbuf_epipe_ = false;
    bool inject_buf_flag_error_ = false;
    uint32_t inject_buf_flag_error_count_ = 0;
    std::vector<NodeKind> streamon_order_;
    bool fail_s_fmt_video_ = false;
    int fail_querybuf_on_index_ = -1;
    int fail_qbuf_on_index_ = -1;
    uint32_t buf_timestamp_flags_ = V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC;
    int64_t boottime_delta_ns_ = 0LL;

    uint32_t setup_link_calls_ = 0;
    uint32_t open_media_calls_ = 0;
    uint32_t open_sensor_calls_ = 0;
    uint32_t open_raw_calls_ = 0;
    uint32_t open_vcm_calls_ = 0;
    uint32_t close_vcm_calls_ = 0;
    uint32_t enum_entities_calls_ = 0;
    uint32_t sensor_s_fmt_calls_ = 0;
    uint32_t sensor_g_fmt_calls_ = 0;
    uint32_t sensor_s_sel_calls_ = 0;
    uint32_t sensor_s_fi_calls_ = 0;
    uint32_t seninf_s_fmt_calls_ = 0;
    uint32_t qbuf_calls_ = 0;
    uint32_t qbuf_no_cache_inval_calls_ = 0;
    uint32_t qbuf_without_no_cache_inval_calls_ = 0;
    uint32_t last_video_reqbufs_flags_ = 0xFFFFFFFFU;
    uint32_t dqbuf_calls_ = 0;
    uint32_t pdaf_dqbuf_calls_ = 0;
    uint32_t pdaf_poll_count_ = 0;
    bool enable_expbuf_ = false;
    uint32_t expbuf_calls_ = 0;
    uint32_t expbuf_close_calls_ = 0;
    uint32_t qbuf_after_streamoff_calls_ = 0;
    bool saw_video_streamoff_ = false;
    bool fail_next_video_streamon_ = false;
    uint32_t raw_seq_offset_ = 0;
    std::deque<suseconds_t> pdaf_ts_queue_us_;
    uint32_t dqevent_calls_ = 0;
    uint32_t reqbufs_zero_calls_ = 0;
    uint32_t last_sensor_w_ = 0;
    uint32_t last_sensor_h_ = 0;
    uint32_t last_sensor_code_ = MEDIA_BUS_FMT_SRGGB10_1X10;
    bool sensor_hflip_ = false;
    bool sensor_vflip_ = false;
    struct v4l2_rect last_crop_{};
    int32_t last_vblank_ = -1;
    int32_t last_exposure_ = -1;
    int32_t last_gain_64_ = -1;
    int32_t last_focus_code_ = -1;
    int32_t last_flash_mode_ = -1;
    int32_t last_flash_source_ = -1;
    int32_t last_flash_timeout_us_ = -1;
    uint32_t flash_strobe_triggers_ = 0;
    bool link_order_conflict_seen_ = false;
    bool dmabuf_qbuf_verified_ = false;
    bool frame_sync_subscribed_ = false;
    std::vector<std::pair<int, uint64_t>> dmabuf_sync_log_;

  private:
    VideoNodeState* videoStateForKind(NodeKind k) {
        if (k == NodeKind::CamsvRaw) return &raw_state_;
        if (k == NodeKind::CamARaw) return &cama_state_;
        if (k == NodeKind::CamsvPdaf) return &pdaf_state_;
        return nullptr;
    }

    int handleMediaIoctl(unsigned long request, void* arg) {
        if (request == MEDIA_IOC_DEVICE_INFO) {
            auto* info = static_cast<struct media_device_info*>(arg);
            std::memset(info, 0, sizeof(*info));
            std::strncpy(info->driver, "mtk-isp6s-v4l2", sizeof(info->driver) - 1U);
            std::strncpy(info->model, "mtk-isp6s-mindone", sizeof(info->model) - 1U);
            return 0;
        }
        if (request == MEDIA_IOC_ENUM_ENTITIES) {
            enum_entities_calls_++;
            auto* ent = static_cast<struct media_entity_desc*>(arg);
            bool next = (ent->id & MEDIA_ENT_ID_FLAG_NEXT) != 0U;
            uint32_t base_id = ent->id & ~MEDIA_ENT_ID_FLAG_NEXT;
            for (const auto& e : entities_) {
                if ((next && e.id > base_id) || (!next && e.id == base_id)) {
                    *ent = e;
                    return 0;
                }
            }
            last_errno_ = EINVAL;
            return -1;
        }
        if (request == MEDIA_IOC_ENUM_LINKS) {
            auto* le = static_cast<struct media_links_enum*>(arg);
            size_t lidx = 0;
            for (const auto& lk : links_) {
                if (lk.desc.source.entity == le->entity && le->links) {
                    le->links[lidx++] = lk.desc;
                }
            }
            if (le->pads) {
                for (const auto& e : entities_) {
                    if (e.id == le->entity) {
                        for (uint16_t p = 0; p < e.pads; ++p) {
                            le->pads[p].entity = e.id;
                            le->pads[p].index = p;
                            le->pads[p].flags = (p == 0 && e.id != 1U) ? MEDIA_PAD_FL_SINK
                                                                       : MEDIA_PAD_FL_SOURCE;
                        }
                    }
                }
            }
            return 0;
        }
        if (request == MEDIA_IOC_SETUP_LINK) {
            auto* req = static_cast<struct media_link_desc*>(arg);
            for (auto& lk : links_) {
                if (lk.desc.source.entity == req->source.entity &&
                    lk.desc.source.index == req->source.index &&
                    lk.desc.sink.entity == req->sink.entity &&
                    lk.desc.sink.index == req->sink.index) {
                    if ((lk.desc.flags & MEDIA_LNK_FL_IMMUTABLE) != 0U) {
                        last_errno_ = EINVAL;
                        return -1;
                    }
                    bool enabling_cama =
                        (lk.desc.sink.entity == 5U) && ((req->flags & MEDIA_LNK_FL_ENABLED) != 0U);
                    bool enabling_raw =
                        (lk.desc.sink.entity == 3U) && ((req->flags & MEDIA_LNK_FL_ENABLED) != 0U);
                    if (enabling_cama && rawLinkEnabledUnlocked()) {
                        link_order_conflict_seen_ = true;
                        last_errno_ = EBUSY;
                        return -1;
                    }
                    if (enabling_raw && camaLinkEnabledUnlocked()) {
                        link_order_conflict_seen_ = true;
                        last_errno_ = EBUSY;
                        return -1;
                    }
                    lk.desc.flags = req->flags;
                    setup_link_calls_++;
                    return 0;
                }
            }
            last_errno_ = EINVAL;
            return -1;
        }
        last_errno_ = ENOTTY;
        return -1;
    }

    bool rawLinkEnabledUnlocked() const {
        for (const auto& lk : links_) {
            if (lk.desc.sink.entity == 3U) return (lk.desc.flags & MEDIA_LNK_FL_ENABLED) != 0U;
        }
        return false;
    }

    bool camaLinkEnabledUnlocked() const {
        for (const auto& lk : links_) {
            if (lk.desc.sink.entity == 5U) return (lk.desc.flags & MEDIA_LNK_FL_ENABLED) != 0U;
        }
        return false;
    }

    uint32_t flipCodeUnlocked() const {
        static constexpr uint32_t kCodes[4] = {
            MEDIA_BUS_FMT_SRGGB10_1X10,
            MEDIA_BUS_FMT_SGRBG10_1X10,
            MEDIA_BUS_FMT_SGBRG10_1X10,
            MEDIA_BUS_FMT_SBGGR10_1X10,
        };
        const unsigned idx = (sensor_hflip_ ? 1U : 0U) | (sensor_vflip_ ? 2U : 0U);
        return kCodes[idx];
    }

    int handleSensorIoctl(unsigned long request, void* arg) {
        if (request == VIDIOC_SUBDEV_S_FMT) {
            auto* fmt = static_cast<struct v4l2_subdev_format*>(arg);
            sensor_s_fmt_calls_++;
            last_sensor_w_ = fmt->format.width;
            last_sensor_h_ = fmt->format.height;
            last_sensor_code_ = flipCodeUnlocked();
            fmt->format.code = last_sensor_code_;
            return 0;
        }
        if (request == VIDIOC_SUBDEV_G_FMT) {
            auto* fmt = static_cast<struct v4l2_subdev_format*>(arg);
            sensor_g_fmt_calls_++;
            fmt->format.width = last_sensor_w_;
            fmt->format.height = last_sensor_h_;
            fmt->format.code = last_sensor_code_;
            return 0;
        }
        if (request == VIDIOC_SUBDEV_S_SELECTION) {
            if (selection_returns_enotty_) {
                last_errno_ = ENOTTY;
                return -1;
            }
            auto* sel = static_cast<struct v4l2_subdev_selection*>(arg);
            sensor_s_sel_calls_++;
            last_crop_ = sel->r;
            return 0;
        }
        if (request == VIDIOC_SUBDEV_S_FRAME_INTERVAL) {
            sensor_s_fi_calls_++;
            return 0;
        }
        if (request == VIDIOC_S_EXT_CTRLS) {
            auto* ext = static_cast<struct v4l2_ext_controls*>(arg);
            for (uint32_t i = 0; i < ext->count; ++i) {
                switch (ext->controls[i].id) {
                    case V4L2_CID_VBLANK:
                        last_vblank_ = ext->controls[i].value;
                        break;
                    case V4L2_CID_EXPOSURE:
                        last_exposure_ = ext->controls[i].value;
                        break;
                    case V4L2_CID_ANALOGUE_GAIN:
                        last_gain_64_ = ext->controls[i].value;
                        break;
                    case V4L2_CID_HFLIP:
                        sensor_hflip_ = (ext->controls[i].value != 0);
                        last_sensor_code_ = flipCodeUnlocked();
                        break;
                    case V4L2_CID_VFLIP:
                        sensor_vflip_ = (ext->controls[i].value != 0);
                        last_sensor_code_ = flipCodeUnlocked();
                        break;
                    default:
                        break;
                }
            }
            return 0;
        }
        if (request == VIDIOC_G_EXT_CTRLS) {
            auto* ext = static_cast<struct v4l2_ext_controls*>(arg);
            for (uint32_t i = 0; i < ext->count; ++i) {
                if (ext->controls[i].id == V4L2_CID_HBLANK) {
                    ext->controls[i].value = 19328;
                }
            }
            return 0;
        }
        if (request == VIDIOC_SUBSCRIBE_EVENT) {
            auto* sub = static_cast<struct v4l2_event_subscription*>(arg);
            if (sub->type == V4L2_EVENT_FRAME_SYNC) {
                frame_sync_subscribed_ = true;
                return 0;
            }
            last_errno_ = EINVAL;
            return -1;
        }
        if (request == VIDIOC_UNSUBSCRIBE_EVENT) {
            frame_sync_subscribed_ = false;
            pending_frame_sync_ = false;
            return 0;
        }
        if (request == VIDIOC_DQEVENT) {
            if (!pending_frame_sync_) {
                last_errno_ = ENOENT;
                return -1;
            }
            auto* ev = static_cast<struct v4l2_event*>(arg);
            std::memset(ev, 0, sizeof(*ev));
            ev->type = V4L2_EVENT_FRAME_SYNC;
            ev->u.frame_sync.frame_sequence = ++frame_sync_seq_;
            ev->sequence = frame_sync_seq_;
            ev->timestamp.tv_sec = 10;
            ev->timestamp.tv_nsec = static_cast<long>(frame_sync_seq_ * 33333333ULL);
            pending_frame_sync_ = false;
            dqevent_calls_++;
            return 0;
        }
        last_errno_ = ENOTTY;
        return -1;
    }

    int handleSeninfIoctl(unsigned long request, void* arg) {
        if (request == VIDIOC_SUBDEV_S_FMT) {
            (void)arg;
            seninf_s_fmt_calls_++;
            return 0;
        }
        last_errno_ = ENOTTY;
        return -1;
    }

    int handleVcmIoctl(unsigned long request, void* arg) {
        if (request == VIDIOC_S_EXT_CTRLS) {
            auto* ext = static_cast<struct v4l2_ext_controls*>(arg);
            for (uint32_t i = 0; i < ext->count; ++i) {
                if (ext->controls[i].id == V4L2_CID_FOCUS_ABSOLUTE) {
                    last_focus_code_ = ext->controls[i].value;
                }
            }
            return 0;
        }
        last_errno_ = ENOTTY;
        return -1;
    }

    int handleFlashIoctl(unsigned long request, void* arg) {
        if (request == VIDIOC_S_EXT_CTRLS) {
            auto* ext = static_cast<struct v4l2_ext_controls*>(arg);
            for (uint32_t i = 0; i < ext->count; ++i) {
                switch (ext->controls[i].id) {
                    case V4L2_CID_FLASH_LED_MODE:
                        last_flash_mode_ = ext->controls[i].value;
                        break;
                    case V4L2_CID_FLASH_STROBE_SOURCE:
                        last_flash_source_ = ext->controls[i].value;
                        break;
                    case V4L2_CID_FLASH_TIMEOUT:
                        last_flash_timeout_us_ = ext->controls[i].value;
                        break;
                    case V4L2_CID_FLASH_STROBE:
                        flash_strobe_triggers_++;
                        break;
                    default:
                        break;
                }
            }
            return 0;
        }
        last_errno_ = ENOTTY;
        return -1;
    }

    int handleVideoIoctl(VideoNodeState* st, bool is_meta, bool is_cama, unsigned long request,
                         void* arg) {
        if (request == VIDIOC_S_FMT) {
            auto* fmt = static_cast<struct v4l2_format*>(arg);
            if (is_meta) {
                if (fmt->type != V4L2_BUF_TYPE_META_CAPTURE) {
                    last_errno_ = EINVAL;
                    return -1;
                }
                fmt->fmt.meta.dataformat = V4L2_META_FMT_MTK_PDAF;
                uint32_t sz = fmt->fmt.meta.buffersize ? fmt->fmt.meta.buffersize : 1280U * 288U;
                st->sizeimage = sz;
                fmt->fmt.meta.buffersize = sz;
                return 0;
            }
            if (fmt->type != V4L2_BUF_TYPE_VIDEO_CAPTURE) {
                last_errno_ = EINVAL;
                return -1;
            }
            if (fail_s_fmt_video_) {
                fail_s_fmt_video_ = false;
                last_errno_ = EIO;
                return -1;
            }
            uint32_t w = (fmt->fmt.pix.width + 3U) & ~3U;
            uint32_t h = (fmt->fmt.pix.height + 1U) & ~1U;
            uint32_t bpl = (((w / 4U) * 5U) + 15U) & ~15U;
            st->width = w;
            st->height = h;
            st->bpl = bpl;
            st->sizeimage = bpl * h;
            st->pixelformat = V4L2_PIX_FMT_SRGGB10P;
            fmt->fmt.pix.width = w;
            fmt->fmt.pix.height = h;
            fmt->fmt.pix.bytesperline = bpl;
            fmt->fmt.pix.sizeimage = st->sizeimage;
            fmt->fmt.pix.pixelformat = V4L2_PIX_FMT_SRGGB10P;
            return 0;
        }
        if (request == VIDIOC_REQBUFS) {
            auto* req = static_cast<struct v4l2_requestbuffers*>(arg);
            st->queued.clear();
            st->mmap_storage.clear();
            st->dmabuf_fds.clear();
            if (req->count == 0U) {
                if (!is_meta) {
                    reqbufs_zero_calls_++;
                }
                return 0;
            }
            if (req->count < 3U) {
                req->count = 3U;
            }
            st->memory = req->memory;
            if (!is_meta) {
                saw_video_streamoff_ = false;
                last_video_reqbufs_flags_ = req->flags;
            }
            if (req->memory == V4L2_MEMORY_MMAP) {
                st->mmap_storage.resize(req->count);
                for (auto& buf : st->mmap_storage) {
                    buf.assign(st->sizeimage, 0U);
                }
            } else if (req->memory == V4L2_MEMORY_DMABUF) {
                st->dmabuf_fds.assign(req->count, -1);
            } else {
                last_errno_ = EINVAL;
                return -1;
            }
            return 0;
        }
        if (request == VIDIOC_QUERYBUF) {
            auto* b = static_cast<struct v4l2_buffer*>(arg);
            if (!is_meta && fail_querybuf_on_index_ >= 0 &&
                static_cast<int>(b->index) == fail_querybuf_on_index_) {
                fail_querybuf_on_index_ = -1;
                last_errno_ = EINVAL;
                return -1;
            }
            if (b->index >= st->mmap_storage.size()) {
                last_errno_ = EINVAL;
                return -1;
            }
            b->length = static_cast<uint32_t>(st->mmap_storage[b->index].size());
            b->m.offset = b->index * 0x1000000U;
            return 0;
        }
        if (request == VIDIOC_EXPBUF) {
            if (is_meta || !enable_expbuf_) {
                last_errno_ = ENOTTY;
                return -1;
            }
            auto* eb = static_cast<struct v4l2_exportbuffer*>(arg);
            if (!eb || eb->type != V4L2_BUF_TYPE_VIDEO_CAPTURE ||
                eb->index >= st->mmap_storage.size()) {
                last_errno_ = EINVAL;
                return -1;
            }
            int efd = next_fd_++;
            exported_dmabuf_fds_[efd] = eb->index;
            eb->fd = efd;
            expbuf_calls_++;
            return 0;
        }
        if (request == VIDIOC_QBUF) {
            auto* b = static_cast<struct v4l2_buffer*>(arg);
            if (!is_meta && saw_video_streamoff_) {
                qbuf_after_streamoff_calls_++;
            }
            if (!is_meta && fail_qbuf_on_index_ >= 0 &&
                static_cast<int>(b->index) == fail_qbuf_on_index_) {
                fail_qbuf_on_index_ = -1;
                last_errno_ = EINVAL;
                return -1;
            }
            if (st->memory == V4L2_MEMORY_DMABUF) {
                if (b->index >= st->dmabuf_fds.size() || b->m.fd < 0) {
                    last_errno_ = EINVAL;
                    return -1;
                }
                st->dmabuf_fds[b->index] = b->m.fd;
                dmabuf_qbuf_verified_ = true;
            } else if (b->index >= st->mmap_storage.size()) {
                last_errno_ = EINVAL;
                return -1;
            }
            st->queued.push_back(b->index);
            qbuf_calls_++;
            if (!is_meta) {
                if ((b->flags & V4L2_BUF_FLAG_NO_CACHE_INVALIDATE) != 0U) {
                    qbuf_no_cache_inval_calls_++;
                } else {
                    qbuf_without_no_cache_inval_calls_++;
                }
            }
            return 0;
        }
        if (request == VIDIOC_STREAMON) {
            if (!is_meta && fail_next_video_streamon_) {
                fail_next_video_streamon_ = false;
                last_errno_ = EIO;
                return -1;
            }
            if (is_cama && raw_state_.streaming) {
                last_errno_ = EBUSY;
                return -1;
            }
            if (!is_cama && !is_meta && cama_state_.streaming) {
                last_errno_ = EBUSY;
                return -1;
            }
            if (st->queued.size() < 2U) {
                last_errno_ = EINVAL;
                return -1;
            }
            st->streaming = true;
            streamon_order_.push_back(is_meta ? NodeKind::CamsvPdaf
                                              : (is_cama ? NodeKind::CamARaw : NodeKind::CamsvRaw));
            return 0;
        }
        if (request == VIDIOC_STREAMOFF) {
            st->streaming = false;
            st->queued.clear();
            if (!is_meta) {
                saw_video_streamoff_ = true;
            }
            return 0;
        }
        if (request == VIDIOC_DQBUF) {
            if (!is_meta && inject_dqbuf_epipe_) {
                inject_dqbuf_epipe_ = false;
                last_errno_ = EPIPE;
                return -1;
            }
            if (!st->streaming || st->queued.empty()) {
                last_errno_ = EAGAIN;
                return -1;
            }
            auto* b = static_cast<struct v4l2_buffer*>(arg);
            uint32_t idx = st->queued.front();
            st->queued.pop_front();
            const uint32_t hw_seq = st->sequence;
            st->sequence++;
            b->index = idx;
            b->sequence = is_meta ? hw_seq : (hw_seq + raw_seq_offset_);
            b->bytesused = st->sizeimage;
            b->flags = buf_timestamp_flags_;
            b->timestamp.tv_sec = 10;
            if (is_meta && !pdaf_ts_queue_us_.empty()) {
                b->timestamp.tv_usec = pdaf_ts_queue_us_.front();
                pdaf_ts_queue_us_.pop_front();
            } else {
                b->timestamp.tv_usec = static_cast<suseconds_t>(st->sequence * 33333U);
            }
            if (!is_meta && (inject_buf_flag_error_ || inject_buf_flag_error_count_ > 0U)) {
                if (inject_buf_flag_error_) {
                    inject_buf_flag_error_ = false;
                } else {
                    inject_buf_flag_error_count_--;
                }
                b->flags |= V4L2_BUF_FLAG_ERROR;
                dqbuf_calls_++;
                return 0;
            }

            if (is_meta) {
                auto& buf = st->mmap_storage[idx];
                for (size_t i = 0; i < buf.size(); ++i) {
                    buf[i] = static_cast<uint8_t>((i * 7U + st->sequence) & 0xFFU);
                }
                pdaf_dqbuf_calls_++;
            } else if (st->memory == V4L2_MEMORY_MMAP) {
                auto& buf = st->mmap_storage[idx];
                writeRaw10Pattern(buf.data(), buf.size(), st->width, st->height, st->bpl,
                                  st->sequence);
            } else if (st->memory == V4L2_MEMORY_DMABUF) {
                int dmabuf_fd = st->dmabuf_fds[idx];
                auto bit = dmabuf_backing_.find(dmabuf_fd);
                if (bit != dmabuf_backing_.end()) {
                    writeRaw10Pattern(bit->second.first, bit->second.second, st->width, st->height,
                                      st->bpl, st->sequence);
                }
            }
            dqbuf_calls_++;
            return 0;
        }
        last_errno_ = ENOTTY;
        return -1;
    }

    mutable std::mutex mu_;
    int next_fd_ = 100;
    int last_errno_ = 0;
    std::vector<struct media_entity_desc> entities_;
    std::vector<LinkRecord> links_;
    std::unordered_map<uint64_t, std::string> dev_map_;
    std::unordered_map<int, NodeKind> open_fds_;
    std::unordered_map<int, uint32_t> exported_dmabuf_fds_;
    std::unordered_map<void*, size_t> active_mmaps_;
    std::unordered_map<int, std::pair<uint8_t*, size_t>> dmabuf_backing_;
    VideoNodeState raw_state_;
    VideoNodeState cama_state_;
    VideoNodeState pdaf_state_;
    uint32_t total_mmap_calls_ = 0;
    uint32_t frame_sync_seq_ = 0;
    bool pending_frame_sync_ = false;
    std::mutex poll_gate_mu_;
    std::condition_variable poll_gate_cv_;
    bool block_video_poll_ = false;
    bool poll_waiting_ = false;
};

void testV4l2MediaController12MpAnd50MpMmap() {
    auto profile = createImx766MindOneProfile();
    auto mock = std::make_shared<MockMindOneKernelDriver>();

    V4l2DevicePaths paths;
    paths.buffer_count = 4;
    paths.memory_mode = V4l2MemoryMode::Mmap;
    paths.subscribe_frame_sync = true;

    {
        V4l2CaptureBackend backend(paths, mock);
        CHECK(backend.open(profile).ok());

        V4l2MediaTopology topo = backend.mediaTopology();
        CHECK(topo.media_model == "mtk-isp6s-mindone");
        CHECK(topo.sensor_entity_id == 1U);
        CHECK(topo.seninf_entity_id == 2U);
        CHECK(topo.raw_entity_id == 3U);
        CHECK(topo.pdaf_entity_id == 4U);
        CHECK(topo.cama_entity_id == 5U);
        CHECK(topo.vcm_entity_id == 6U);
        CHECK(topo.flash_entity_id == 7U);

        SensorMode mode12 = profile.modes[0];
        mode12.width = 64;
        mode12.height = 48;
        mode12.pdaf_width_bytes = 64;
        mode12.pdaf_height_lines = 16;
        CHECK(backend.configureMode(mode12).ok());
        CHECK(!mock->link_order_conflict_seen_);
        CHECK(mock->linkEnabled(2, 1, 3));
        CHECK(mock->linkEnabled(2, 2, 4));
        CHECK(!mock->linkEnabled(2, 3, 5));
        CHECK(mock->sensor_s_fmt_calls_ == 1U);
        CHECK(mock->sensor_s_sel_calls_ == 1U);
        CHECK(mock->sensor_s_fi_calls_ == 1U);
        CHECK(mock->seninf_s_fmt_calls_ >= 2U);
        CHECK(mock->last_sensor_w_ == 64U && mock->last_sensor_h_ == 48U);
        CHECK(mock->last_sensor_code_ == MEDIA_BUS_FMT_SRGGB10_1X10);
        CHECK(mock->frame_sync_subscribed_);
        CHECK(backend.negotiatedFormat().fourcc == V4L2_PIX_FMT_SRGGB10P);
        CHECK(backend.negotiatedFormat().pdaf_enabled);
        CHECK(!backend.negotiatedFormat().uses_cam_a_bypass);

        CHECK(backend.startStreaming().ok());
        CapturedFrame f1;
        CHECK(backend.dequeueFrame(&f1).ok());
        CHECK(f1.raw.valid() && f1.raw.width == 64U && f1.raw.height == 48U);
        CHECK(f1.raw.pixels[0] == 139U);
        CHECK(f1.pdaf.valid());
        CHECK(mock->dqevent_calls_ >= 1U);
        CHECK(backend.lastFrameSyncSequence() >= 1U);
        CHECK(f1.sof_boottime_ns == 10000000000ULL + 33333333ULL);

        CHECK(backend.applyExposure(15000000ULL, 4.5f, 33333333ULL).ok());
        CHECK(mock->last_exposure_ > 30);
        CHECK(mock->last_gain_64_ == 288);
        CHECK(mock->last_vblank_ >= 0);

        CHECK(backend.moveTo(412U).ok());
        CHECK(mock->last_focus_code_ == 412);
        CHECK(backend.currentCode() == 412U);

        CHECK(backend.setTorch(true).ok());
        CHECK(mock->last_flash_mode_ == V4L2_FLASH_LED_MODE_TORCH);
        CHECK(backend.setTorch(false).ok());
        CHECK(mock->last_flash_mode_ == V4L2_FLASH_LED_MODE_NONE);
        CHECK(backend.armStrobe(250U).ok());
        CHECK(mock->last_flash_mode_ == V4L2_FLASH_LED_MODE_FLASH);
        CHECK(mock->last_flash_source_ == V4L2_FLASH_STROBE_SOURCE_EXTERNAL);
        CHECK(mock->last_flash_timeout_us_ == 250000);
        CHECK(mock->flash_strobe_triggers_ == 1U);

        SensorMode mode50 = profile.modes[4];
        mode50.width = 128;
        mode50.height = 96;
        mode50.is_quad_bayer = true;
        mode50.has_pdaf = false;
        CHECK(backend.configureMode(mode50).ok());
        CHECK(!mock->link_order_conflict_seen_);
        CHECK(!mock->linkEnabled(2, 1, 3));
        CHECK(!mock->linkEnabled(2, 2, 4));
        CHECK(mock->linkEnabled(2, 3, 5));
        CHECK(backend.negotiatedFormat().uses_cam_a_bypass);
        CHECK(!backend.negotiatedFormat().pdaf_enabled);

        CHECK(backend.startStreaming().ok());
        CapturedFrame f50;
        CHECK(backend.dequeueFrame(&f50).ok());
        CHECK(f50.raw.valid() && f50.raw.width == 128U && f50.raw.height == 96U &&
              f50.raw.is_quad_bayer);
        CHECK(backend.stopStreaming().ok());
        backend.close();
    }

    CHECK(mock->openFdCount() == 0U);
    CHECK(mock->activeMmapCount() == 0U);
}

void testV4l2DmaBufZeroCopyAndFlushRestart() {
    auto profile = createImx766MindOneProfile();
    auto mock = std::make_shared<MockMindOneKernelDriver>();

    SensorMode mode = profile.modes[0];
    mode.width = 64;
    mode.height = 48;
    mode.has_pdaf = false;
    V4l2NegotiatedFormat expected = V4l2CaptureBackend::computeFormatForMode(mode);

    std::vector<std::vector<uint8_t>> dmabuf_mem(4, std::vector<uint8_t>(expected.image_size, 0U));
    std::vector<V4l2DmaBufSlot> slots;
    for (uint32_t i = 0; i < 4U; ++i) {
        int fake_fd = 500 + static_cast<int>(i);
        mock->registerExternalDmaBuf(fake_fd, dmabuf_mem[i].data(), dmabuf_mem[i].size());
        slots.push_back({fake_fd, dmabuf_mem[i].data(), dmabuf_mem[i].size()});
    }

    V4l2DevicePaths paths;
    paths.memory_mode = V4l2MemoryMode::DmaBuf;
    paths.dmabuf_slots = slots;

    {
        V4l2CaptureBackend backend(paths, mock);
        CHECK(backend.open(profile).ok());
        CHECK(backend.configureMode(mode).ok());
        CHECK(backend.negotiatedFormat().memory_mode == V4l2MemoryMode::DmaBuf);
        CHECK(mock->dmabuf_qbuf_verified_);
        CHECK(mock->totalMmapCalls() == 0U);

        CHECK(backend.startStreaming().ok());
        CapturedFrame f1;
        CHECK(backend.dequeueFrame(&f1).ok());
        CHECK(f1.raw.valid() && f1.raw.pixels[0] == 139U);

        CHECK(backend.stopStreaming().ok());
        CHECK(!backend.isStreaming());
        CHECK(backend.startStreaming().ok());
        CapturedFrame f2;
        CHECK(backend.dequeueFrame(&f2).ok());
        CHECK(f2.raw.valid() && f2.raw.pixels[0] == 150U);

        backend.close();
    }

    CHECK(mock->openFdCount() == 0U);
    CHECK(mock->activeMmapCount() == 0U);
}

void testV4l2PollErrorsAndRecovery() {
    auto profile = createImx766MindOneProfile();
    auto mock = std::make_shared<MockMindOneKernelDriver>();
    mock->selection_returns_enotty_ = true;

    SensorMode mode = profile.modes[0];
    mode.width = 64;
    mode.height = 48;
    mode.has_pdaf = false;

    {
        V4l2CaptureBackend backend(V4l2DevicePaths{}, mock);
        CHECK(backend.open(profile).ok());
        CHECK(backend.configureMode(mode).ok());
        CHECK(backend.startStreaming().ok());

        mock->inject_poll_timeout_ = true;
        CapturedFrame f;
        Status st_to = backend.dequeueFrame(&f);
        CHECK(!st_to.ok() && st_to.code == ErrorCode::IoError);

        uint32_t qbuf_before = mock->qbuf_calls_;
        mock->inject_buf_flag_error_ = true;
        Status st_bflag_recover = backend.dequeueFrame(&f);
        CHECK(st_bflag_recover.ok());
        CHECK(f.raw.valid());
        CHECK(mock->qbuf_calls_ == qbuf_before + 2U);

        qbuf_before = mock->qbuf_calls_;
        mock->inject_buf_flag_error_count_ = 4U;
        Status st_bflag = backend.dequeueFrame(&f);
        CHECK(!st_bflag.ok() && st_bflag.code == ErrorCode::IoError);
        CHECK(mock->qbuf_calls_ == qbuf_before + 4U);

        mock->inject_dqbuf_epipe_ = true;
        Status st_epipe = backend.dequeueFrame(&f);
        CHECK(!st_epipe.ok() && st_epipe.code == ErrorCode::HardwareError);

        mock->inject_poll_err_ = true;
        Status st_perr = backend.dequeueFrame(&f);
        CHECK(!st_perr.ok() && st_perr.code == ErrorCode::HardwareError);

        CHECK(backend.dequeueFrame(&f).ok());
        CHECK(f.raw.valid());

        backend.close();
    }

    CHECK(mock->openFdCount() == 0U);
    CHECK(mock->activeMmapCount() == 0U);
}

void testOisControllerModesStatusAndTelemetry() {
    TempDir tmp("ois");
    writeFile(tmp.dir / "mode", "off\n");
    writeFile(tmp.dir / "status",
              "powered=1 ready=1 sensor_idx=0 chip_id=0x5a30 target=off active=off reg0a=0x0000 reg26=0x0000 boot_ms=120 err=0\n");
    writeFile(tmp.dir / "telemetry",
              "id=0x5a30 x=12 y=-9 gx=3 gy=-2 fx=0x00010001 fy=0x00020002 tick=42\n");

    OisController ctrl(tmp.dir.string());
    CHECK(ctrl.isAvailable());

    OisStatusSnapshot snap;
    CHECK(ctrl.readStatus(&snap).ok() && snap.powered && snap.ready && snap.chip_id == 0x5a30U);

    OisRawTelemetry tel;
    CHECK(ctrl.readTelemetry(&tel, 1000000ULL).ok() && tel.online && tel.px == 12 && tel.py == -9 &&
          tel.tick == 42U);

    std::string mode_rd;
    CHECK(ctrl.setAndroidOisMode(1U, false).ok());
    CHECK(ctrl.readModeString(&mode_rd).ok() && mode_rd == "ois");
    CHECK(OisController::toAndroidOisMode(ctrl.currentMode()) == 1U);

    CHECK(ctrl.setAndroidOisMode(0U, false).ok());
    CHECK(ctrl.readModeString(&mode_rd).ok() && mode_rd == "center");
    CHECK(OisController::toAndroidOisMode(ctrl.currentMode()) == 0U);

    CHECK(ctrl.setModeString("lock").ok());
    CHECK(ctrl.readModeString(&mode_rd).ok() && mode_rd == "lock");
}

void testEndToEndProviderFlipOisMultistreamHdrPlusEis() {
    TempDir tmp("provider_e2e");
    auto hall_path = tmp.dir / "hall_position";
    writeFile(hall_path, "1\n");

    auto ois_dir = tmp.dir / "ois";
    std::error_code ec;
    std::filesystem::create_directories(ois_dir, ec);
    writeFile(ois_dir / "mode", "off\n");
    writeFile(ois_dir / "status",
              "powered=1 ready=1 sensor_idx=0 chip_id=0x5a30 target=ois active=ois reg0a=0x0001 reg26=0x0000 boot_ms=550 err=0\n");
    writeFile(ois_dir / "telemetry",
              "id=0x5a30 r00=0x0001 r0a=0x0001 r19=0x0000 r26=0x0000 x=140 y=-95 gx=12 gy=-8 fx=0x00010001 fy=0x00020002 tick=1001\n");

    SensorProfile profile = createImx766MindOneProfile();
    for (auto& m : profile.modes) {
        m.width = 96;
        m.height = 64;
        m.is_quad_bayer = false;
        m.has_pdaf = true;
        m.pdaf_width_bytes = 64;
        m.pdaf_height_lines = 16;
    }
    SensorRegistry reg;
    reg.registerProfile(profile);

    auto mock_kernel = std::make_shared<MockMindOneKernelDriver>();
    auto backend = std::make_shared<V4l2CaptureBackend>(V4l2DevicePaths{}, mock_kernel);
    auto vk_isp = std::make_shared<VulkanIspPipeline>();
    CHECK(vk_isp->initialize().ok());
    auto ois = std::make_shared<OisController>(ois_dir.string());

    auto core = std::make_shared<CameraProviderCore>(reg, backend);
    core->setIspPipeline(vk_isp);
    core->setOisDriver(ois);

    int pipe_fds[2] = {-1, -1};
    CHECK(::pipe(pipe_fds) == 0);

    OpenCameraProviderService service(core);
    std::mutex cb_mu;
    std::condition_variable cb_cv;
    std::vector<std::pair<std::string, bool>> status_events;
    service.setStatusCallback([&](const std::string& aidl_name, bool present) {
        std::lock_guard<std::mutex> lock(cb_mu);
        status_events.push_back({aidl_name, present});
        cb_cv.notify_all();
    });

    CHECK(core->attachHallFlipMonitorWithFd(pipe_fds[0], hall_path.string()));
    CHECK(core->activeHallCameraId() == "0");
    {
        std::unique_lock<std::mutex> lock(cb_mu);
        bool init_seen = cb_cv.wait_for(lock, std::chrono::seconds(2), [&]() {
            return status_events.size() >= 1U;
        });
        CHECK(init_seen);
        CHECK(status_events[0].first == "device@1.1/internal/1" && !status_events[0].second);
    }
    CHECK(service.isCameraPresent("device@1.1/internal/0"));
    CHECK(!service.isCameraPresent("device@1.1/internal/1"));

    auto aidl_ids = service.getCameraIdList();
    CHECK(aidl_ids.size() == 2U);
    CHECK(aidl_ids[0] == "device@1.1/internal/0");
    CHECK(aidl_ids[1] == "device@1.1/internal/1");

    ProviderDeviceCost cost0;
    CHECK(service.getResourceCost("device@1.1/internal/0", &cost0).ok());
    CHECK(cost0.resource_cost == 100 && cost0.conflicting_devices.size() == 1U &&
          cost0.conflicting_devices[0] == "device@1.1/internal/1");

    std::shared_ptr<CameraSessionCore> front_denied;
    Status st_front_absent = service.openSession("device@1.1/internal/1", &front_denied);
    CHECK(!st_front_absent.ok() && st_front_absent.code == ErrorCode::Disconnected);

    std::shared_ptr<CameraSessionCore> rear_sess;
    CHECK(service.openSession("device@1.1/internal/0", &rear_sess).ok());
    CHECK(rear_sess != nullptr);

    std::shared_ptr<CameraSessionCore> dup_sess;
    Status st_busy = service.openSession("device@1.1/internal/0", &dup_sess);
    CHECK(!st_busy.ok() && st_busy.code == ErrorCode::Busy);

    std::vector<StreamConfig> multi_streams = {
        {1, 96, 64, StreamFormat::ImplementationDefined, StreamUseCase::Preview, false, false},
        {2, 96, 64, StreamFormat::Ycbcr420888, StreamUseCase::VideoRecord, false, false},
        {3, 96, 64, StreamFormat::Blob, StreamUseCase::StillCapture, false, false},
        {4, 96, 64, StreamFormat::JpegR, StreamUseCase::StillCapture, false, false},
        {5, 96, 64, StreamFormat::Raw16, StreamUseCase::StillCapture, false, false},
    };
    CHECK(service.isStreamCombinationSupported("device@1.1/internal/0", multi_streams));
    CHECK(rear_sess->configureStreams(multi_streams).ok());

    auto def_vid = service.buildDefaultRequest(RequestTemplateKind::VideoRecord);
    CHECK(def_vid.enable_video_eis && def_vid.android_ois_mode == 1);
    auto def_still = service.buildDefaultRequest(RequestTemplateKind::StillCapture);
    CHECK(def_still.is_still_capture && !def_still.enable_hdr_plus && def_still.hdr_burst_frames == 4U);
    auto def_manual = service.buildDefaultRequest(RequestTemplateKind::Manual);
    CHECK(def_manual.ae_off && def_manual.android_ois_mode == 0);

    uint64_t prev_ts = 0;
    for (uint32_t f = 1; f <= 4; ++f) {
        rear_sess->pushGyroSample({10000000000ULL + f * 33333333ULL, {0.03f, -0.02f, 0.01f}});
        CaptureRequest req = def_vid;
        req.frame_number = f;
        req.output_stream_ids = {1, 2};
        CaptureResult res;
        CHECK(rear_sess->processCaptureRequest(req, &res).ok());
        CHECK(res.used_video_eis);
        CHECK(res.reported_ois_mode == 1U);
        CHECK(res.sensor_timestamp_ns > prev_ts);
        CHECK(res.outputs.size() == 2U);
        CHECK(res.outputs[0].nv12.valid());
        CHECK(res.outputs[1].nv12.valid());
        prev_ts = res.sensor_timestamp_ns;
    }
    std::string ois_mode;
    CHECK(ois->readModeString(&ois_mode).ok() && ois_mode == "ois");
    CHECK(mock_kernel->last_exposure_ > 0);
    CHECK(mock_kernel->last_focus_code_ >= 0);

    CaptureRequest ois_off_req;
    ois_off_req.frame_number = 5;
    ois_off_req.android_ois_mode = 0;
    ois_off_req.output_stream_ids = {1};
    CaptureResult ois_off_res;
    CHECK(rear_sess->processCaptureRequest(ois_off_req, &ois_off_res).ok());
    CHECK(ois_off_res.reported_ois_mode == 0U);
    CHECK(ois->readModeString(&ois_mode).ok() && ois_mode == "center");

    CaptureRequest hdr_req = def_still;
    hdr_req.frame_number = 6;
    hdr_req.enable_hdr_plus = true;
    hdr_req.android_scene_mode = 18U;
    hdr_req.enable_video_eis = true;
    hdr_req.output_stream_ids = {1, 2, 3, 4, 5};
    CaptureResult hdr_res;
    CHECK(rear_sess->processCaptureRequest(hdr_req, &hdr_res).ok());
    CHECK(hdr_res.used_hdr_plus_burst);
    CHECK(hdr_res.hdr_frames_merged == 4U);
    CHECK(hdr_res.used_video_eis);
    CHECK(hdr_res.outputs.size() == 5U);
    CHECK(hdr_res.outputs[0].nv12.valid());
    CHECK(hdr_res.outputs[1].nv12.valid());
    ParsedJpegInfo jpeg_info;
    CHECK(inspectJpegContainer(hdr_res.outputs[2].jpeg_bytes, &jpeg_info).ok() && jpeg_info.valid &&
          jpeg_info.has_exif_app1);
    ParsedJpegInfo uhdr_info;
    CHECK(inspectJpegContainer(hdr_res.outputs[3].jpeg_bytes, &uhdr_info).ok() && uhdr_info.valid &&
          uhdr_info.has_mpf_app2 && uhdr_info.gainmap_valid);
    CHECK(hdr_res.outputs[4].raw_copy.valid());
    for (const auto& out_f : hdr_res.outputs) {
        CHECK(out_f.timestamp_ns == hdr_res.sensor_timestamp_ns);
    }

    CHECK(rear_sess->flush().ok());
    CHECK(rear_sess->state() == SessionState::Configured);
    CaptureRequest post_flush_req;
    post_flush_req.frame_number = 7;
    post_flush_req.output_stream_ids = {1};
    CaptureResult post_flush_res;
    CHECK(rear_sess->processCaptureRequest(post_flush_req, &post_flush_res).ok());
    CHECK(post_flush_res.outputs.size() == 1U && post_flush_res.outputs[0].nv12.valid());

    size_t events_before_flip = 0;
    {
        std::lock_guard<std::mutex> lock(cb_mu);
        events_before_flip = status_events.size();
    }
    writeFile(hall_path, "0\n");
    CHECK(::write(pipe_fds[1], "0\n", 2) == 2);

    {
        std::unique_lock<std::mutex> lock(cb_mu);
        bool flipped = cb_cv.wait_for(lock, std::chrono::seconds(2), [&]() {
            return status_events.size() >= events_before_flip + 2U;
        });
        CHECK(flipped);
        CHECK(status_events[events_before_flip].first == "device@1.1/internal/0" &&
              !status_events[events_before_flip].second);
        CHECK(status_events[events_before_flip + 1U].first == "device@1.1/internal/1" &&
              status_events[events_before_flip + 1U].second);
    }

    CHECK(rear_sess->state() == SessionState::Closed);
    CHECK(!service.isCameraPresent("device@1.1/internal/0"));
    CHECK(service.isCameraPresent("device@1.1/internal/1"));

    std::shared_ptr<CameraSessionCore> front_sess;
    CHECK(service.openSession("device@1.1/internal/1", &front_sess).ok());
    CHECK(front_sess->characteristics().facing_front);
    CHECK(front_sess->characteristics().sensor_orientation == 270);
    CHECK(front_sess->configureStreams({multi_streams[0]}).ok());
    CaptureRequest front_req;
    front_req.frame_number = 1;
    front_req.output_stream_ids = {1};
    CaptureResult front_res;
    CHECK(front_sess->processCaptureRequest(front_req, &front_res).ok());
    CHECK(front_res.outputs.size() == 1U && front_res.outputs[0].nv12.valid());

    service.closeSession("device@1.1/internal/1");
    CHECK(front_sess->state() == SessionState::Closed);
    core->flushWarmStandby();
    CHECK(ois->readModeString(&ois_mode).ok() && ois_mode == "off");

    core->detachHallFlipMonitor();
    ::close(pipe_fds[1]);
    front_sess.reset();
    rear_sess.reset();

    CHECK(mock_kernel->openFdCount() == 0U);
    CHECK(mock_kernel->activeMmapCount() == 0U);
}

void testV4l2AuditRegressions() {
    auto profile = createImx766MindOneProfile();
    SensorMode mode = profile.modes[0];
    mode.width = 64;
    mode.height = 48;
    mode.pdaf_width_bytes = 64;
    mode.pdaf_height_lines = 16;

    {
        auto mock = std::make_shared<MockMindOneKernelDriver>();
        mock->boottime_delta_ns_ = 123456000000LL;
        mock->buf_timestamp_flags_ = V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC;
        V4l2DevicePaths paths;
        paths.subscribe_frame_sync = false;

        V4l2CaptureBackend backend(paths, mock);
        CHECK(backend.open(profile).ok());
        CHECK(backend.configureMode(mode).ok());
        CHECK(backend.startStreaming().ok());

        CapturedFrame f1;
        CapturedFrame f2;
        CapturedFrame f3;
        CHECK(backend.dequeueFrame(&f1).ok());
        CHECK(backend.dequeueFrame(&f2).ok());
        CHECK(backend.dequeueFrame(&f3).ok());
        CHECK(f1.sequence == 1ULL && f2.sequence == 2ULL && f3.sequence == 3ULL);
        CHECK(f1.sof_boottime_ns == 10000000000ULL + 33333000ULL + 123456000000ULL);

        mock->buf_timestamp_flags_ = V4L2_BUF_FLAG_TIMESTAMP_UNKNOWN;
        CapturedFrame f4;
        CHECK(backend.dequeueFrame(&f4).ok());
        CHECK(f4.sequence == 4ULL);
        CHECK(f4.sof_boottime_ns == 10000000000ULL + 4ULL * 33333000ULL);
        CHECK(V4l2CaptureBackend::monotonicToBoottimeNs(
                  5000ULL, V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC, 9000LL) == 14000ULL);
        CHECK(V4l2CaptureBackend::monotonicToBoottimeNs(
                  5000ULL, V4L2_BUF_FLAG_TIMESTAMP_UNKNOWN, 9000LL) == 5000ULL);

        CHECK(backend.applyExposure(20000000ULL, 4.0f, 33333333ULL).ok());
        CHECK(backend.moveTo(512U).ok());
        CapturedFrame f5;
        CHECK(backend.dequeueFrame(&f5).ok());
        CHECK(f5.exposure_ns == 20000000ULL && std::abs(f5.analog_gain - 4.0f) < 1e-4f &&
              f5.vcm_code == 512U);

        CHECK(backend.applyExposure(10000000ULL, 1.0f, 33333333ULL).ok());
        CHECK(backend.moveTo(240U).ok());
        CapturedFrame f6;
        CHECK(backend.dequeueFrame(&f6).ok());
        CHECK(f6.exposure_ns == 10000000ULL && std::abs(f6.analog_gain - 1.0f) < 1e-4f &&
              f6.vcm_code == 240U);

        CHECK(backend.stopStreaming().ok());
        backend.close();
        CHECK(mock->openFdCount() == 0U && mock->activeMmapCount() == 0U);
    }

    {
        auto mock = std::make_shared<MockMindOneKernelDriver>();
        V4l2DevicePaths paths;
        paths.subscribe_frame_sync = false;
        paths.exposure_pipeline_lag_frames = 2U;
        V4l2CaptureBackend backend(paths, mock);
        CHECK(backend.open(profile).ok());
        SensorMode m0 = profile.modes[0];
        m0.width = 64;
        m0.height = 48;
        m0.is_quad_bayer = false;
        m0.has_pdaf = false;
        CHECK(backend.configureMode(m0).ok());
        CHECK(backend.applyExposure(10000000ULL, 1.0f, 33333333ULL).ok());
        CHECK(backend.startStreaming().ok());

        CapturedFrame l1, l2, l3, l4;
        CHECK(backend.dequeueFrame(&l1).ok());
        CHECK(l1.exposure_ns == 10000000ULL && std::abs(l1.analog_gain - 1.0f) < 1e-4f);
        CHECK(backend.applyExposure(25000000ULL, 4.0f, 33333333ULL).ok());
        CHECK(backend.dequeueFrame(&l2).ok());
        CHECK(l2.exposure_ns == 10000000ULL && std::abs(l2.analog_gain - 1.0f) < 1e-4f);
        CHECK(backend.dequeueFrame(&l3).ok());
        CHECK(l3.exposure_ns == 10000000ULL && std::abs(l3.analog_gain - 1.0f) < 1e-4f);
        CHECK(backend.dequeueFrame(&l4).ok());
        CHECK(l4.exposure_ns == 25000000ULL && std::abs(l4.analog_gain - 4.0f) < 1e-4f);

        CHECK(backend.stopStreaming().ok());
        backend.close();
    }

    {
        auto mock = std::make_shared<MockMindOneKernelDriver>();
        V4l2DevicePaths paths;
        paths.subscribe_frame_sync = false;
        V4l2CaptureBackend backend(paths, mock);
        CHECK(backend.open(profile).ok());

        struct FlipCase {
            bool hflip;
            bool vflip;
            uint32_t expected_mbus;
            CfaPattern expected_cfa;
        };
        const FlipCase cases[4] = {
            {false, false, MEDIA_BUS_FMT_SRGGB10_1X10, CfaPattern::Rggb},
            {true, false, MEDIA_BUS_FMT_SGRBG10_1X10, CfaPattern::Grbg},
            {false, true, MEDIA_BUS_FMT_SGBRG10_1X10, CfaPattern::Gbrg},
            {true, true, MEDIA_BUS_FMT_SBGGR10_1X10, CfaPattern::Bggr},
        };
        for (const auto& fc : cases) {
            uint32_t gfmt_before = mock->sensor_g_fmt_calls_;
            CHECK(backend.setFlipOrientation(fc.hflip, fc.vflip).ok());
            CHECK(mock->sensor_g_fmt_calls_ > gfmt_before);
            CHECK(backend.negotiatedFormat().mbus_code == fc.expected_mbus);
            CHECK(backend.configureMode(mode).ok());
            CHECK(backend.negotiatedFormat().mbus_code == fc.expected_mbus);
            CHECK(backend.startStreaming().ok());
            CapturedFrame f;
            CHECK(backend.dequeueFrame(&f).ok());
            CHECK(f.raw.cfa == fc.expected_cfa);
            CHECK(backend.stopStreaming().ok());
        }

        CHECK(backend.setFlipOrientation(true, true).ok());
        CHECK(backend.negotiatedFormat().mbus_code == MEDIA_BUS_FMT_SBGGR10_1X10);
        backend.close();

        auto shared_backend = std::make_shared<V4l2CaptureBackend>(paths, mock);
        LogicalCameraInfo rear{"0", profile.sensor_id, false, 90, true};
        CameraSessionCore sess(profile, rear, shared_backend);
        CHECK(sess.open().ok());
        CHECK(!mock->sensor_hflip_ && !mock->sensor_vflip_);
        CHECK(shared_backend->negotiatedFormat().mbus_code == MEDIA_BUS_FMT_SRGGB10_1X10);
        sess.close();
        CHECK(mock->openFdCount() == 0U && mock->activeMmapCount() == 0U);
    }

    {
        auto mock = std::make_shared<MockMindOneKernelDriver>();
        mock->fail_querybuf_on_index_ = 1;
        V4l2CaptureBackend backend(V4l2DevicePaths{}, mock);
        CHECK(backend.open(profile).ok());
        uint32_t req0_before = mock->reqbufs_zero_calls_;
        CHECK(!backend.configureMode(mode).ok());
        CHECK(mock->reqbufs_zero_calls_ > req0_before);
        CHECK(mock->activeMmapCount() == 0U);

        CHECK(backend.configureMode(mode).ok());
        mock->fail_s_fmt_video_ = true;
        CHECK(!backend.configureMode(mode).ok());
        Status st_start = backend.startStreaming();
        CHECK(!st_start.ok() && st_start.code == ErrorCode::InvalidState);
        backend.close();
        CHECK(mock->openFdCount() == 0U && mock->activeMmapCount() == 0U);
    }

    {
        auto mock = std::make_shared<MockMindOneKernelDriver>();
        SensorMode dm_mode = mode;
        dm_mode.has_pdaf = false;
        V4l2NegotiatedFormat expected = V4l2CaptureBackend::computeFormatForMode(dm_mode);
        std::vector<std::vector<uint8_t>> mem(4, std::vector<uint8_t>(expected.image_size, 0U));
        std::vector<V4l2DmaBufSlot> slots;
        for (uint32_t i = 0; i < 4U; ++i) {
            int fake_fd = 600 + static_cast<int>(i);
            mock->registerExternalDmaBuf(fake_fd, mem[i].data(), mem[i].size());
            slots.push_back({fake_fd, mem[i].data(), mem[i].size()});
        }
        V4l2DevicePaths paths;
        paths.memory_mode = V4l2MemoryMode::DmaBuf;
        paths.dmabuf_slots = slots;

        mock->fail_qbuf_on_index_ = 1;
        V4l2CaptureBackend backend(paths, mock);
        CHECK(backend.open(profile).ok());
        uint32_t req0_before = mock->reqbufs_zero_calls_;
        CHECK(!backend.configureMode(dm_mode).ok());
        CHECK(mock->reqbufs_zero_calls_ > req0_before);

        CHECK(backend.configureMode(dm_mode).ok());
        CHECK(backend.startStreaming().ok());
        mock->dmabuf_sync_log_.clear();
        CapturedFrame f;
        CHECK(backend.dequeueFrame(&f).ok());
        CHECK(mock->dmabuf_sync_log_.size() == 2U);
        CHECK(mock->dmabuf_sync_log_[0].first == 600);
        CHECK(mock->dmabuf_sync_log_[0].second == (DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ));
        CHECK(mock->dmabuf_sync_log_[1].first == 600);
        CHECK(mock->dmabuf_sync_log_[1].second == (DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ));
        backend.close();
        CHECK(mock->openFdCount() == 0U);
    }

    {
        auto mock = std::make_shared<MockMindOneKernelDriver>();
        V4l2DevicePaths paths;
        paths.subscribe_frame_sync = false;
        V4l2CaptureBackend backend(paths, mock);
        CHECK(backend.open(profile).ok());
        CHECK(backend.configureMode(mode).ok());
        CHECK(backend.startStreaming().ok());

        mock->setVideoSequence(2U);
        CapturedFrame f_sync;
        CHECK(backend.dequeueFrame(&f_sync).ok());
        CHECK(f_sync.sequence == 3ULL);
        CHECK(f_sync.pdaf.valid());
        CHECK(mock->pdaf_dqbuf_calls_ == 3U);

        mock->inject_pdaf_poll_err_ = true;
        uint32_t polls_before = mock->pdaf_poll_count_;
        CapturedFrame f_err;
        CHECK(backend.dequeueFrame(&f_err).ok());
        CHECK(mock->pdaf_poll_count_ == polls_before + 1U);
        CHECK(!f_err.pdaf.valid());

        uint32_t polls_after_disable = mock->pdaf_poll_count_;
        CapturedFrame f_after;
        CHECK(backend.dequeueFrame(&f_after).ok());
        CHECK(mock->pdaf_poll_count_ == polls_after_disable);
        CHECK(f_after.raw.valid());

        backend.close();
        CHECK(mock->openFdCount() == 0U && mock->activeMmapCount() == 0U);
    }
}

void testOfflineTorchAndAsyncProviderCallbacks() {
    TempDir tmp("async_cb_torch");
    auto hall_path = tmp.dir / "hall_position";
    writeFile(hall_path, "1\n");

    auto mock = std::make_shared<MockMindOneKernelDriver>();
    auto backend = std::make_shared<V4l2CaptureBackend>(V4l2DevicePaths{}, mock);
    auto core = std::make_shared<CameraProviderCore>(SensorRegistry::createDefault(), backend);

    int pipe_fds[2] = {-1, -1};
    CHECK(::pipe(pipe_fds) == 0);
    CHECK(core->attachHallFlipMonitorWithFd(pipe_fds[0], hall_path.string()));

    {
        OpenCameraProviderService service(core);

        CHECK(service.getTorchStrengthLevel("device@1.1/internal/0") == 0);
        Status bad_zero = service.turnOnTorchWithStrengthLevel("device@1.1/internal/0", 0);
        CHECK(!bad_zero.ok() && bad_zero.code == ErrorCode::InvalidArgument);
        Status bad_neg = service.turnOnTorchWithStrengthLevel("device@1.1/internal/0", -1);
        CHECK(!bad_neg.ok() && bad_neg.code == ErrorCode::InvalidArgument);
        Status bad_hi = service.turnOnTorchWithStrengthLevel("device@1.1/internal/0", 2);
        CHECK(!bad_hi.ok() && bad_hi.code == ErrorCode::InvalidArgument);

        std::mutex cb_mu;
        std::condition_variable cb_cv;
        std::vector<std::pair<std::string, bool>> status_events;
        std::vector<std::pair<std::string, TorchModeState>> torch_events;
        std::thread::id caller_tid = std::this_thread::get_id();
        std::thread::id status_cb_tid;
        std::thread::id torch_cb_tid;

        {
            std::lock_guard<std::mutex> hold_lock(cb_mu);
            service.setStatusCallback([&](const std::string& aidl_name, bool present) {
                std::lock_guard<std::mutex> inner_lock(cb_mu);
                status_cb_tid = std::this_thread::get_id();
                status_events.push_back({aidl_name, present});
                cb_cv.notify_all();
            });
            service.setTorchStatusCallback([&](const std::string& aidl_name, TorchModeState st) {
                std::lock_guard<std::mutex> inner_lock(cb_mu);
                torch_cb_tid = std::this_thread::get_id();
                torch_events.push_back({aidl_name, st});
                cb_cv.notify_all();
            });
        }

        {
            std::unique_lock<std::mutex> lock(cb_mu);
            bool got_init = cb_cv.wait_for(lock, std::chrono::seconds(2),
                                           [&]() { return !status_events.empty(); });
            CHECK(got_init);
            CHECK(status_cb_tid != caller_tid);
            CHECK(status_events[0].first == "device@1.1/internal/1" && !status_events[0].second);
        }

        CHECK(service.setTorchMode("device@1.1/internal/0", true).ok());
        CHECK(mock->last_flash_mode_ == V4L2_FLASH_LED_MODE_TORCH);
        CHECK(mock->openFdCount() == 0U);
        CHECK(service.getTorchStrengthLevel("device@1.1/internal/0") == 1);

        CHECK(service.setTorchMode("device@1.1/internal/0", false).ok());
        CHECK(mock->last_flash_mode_ == V4L2_FLASH_LED_MODE_NONE);
        CHECK(mock->openFdCount() == 0U);
        CHECK(service.getTorchStrengthLevel("device@1.1/internal/0") == 0);

        CHECK(service.turnOnTorchWithStrengthLevel("device@1.1/internal/0", 1).ok());
        CHECK(service.getTorchStrengthLevel("device@1.1/internal/0") == 1);

        std::shared_ptr<CameraSessionCore> sess;
        CHECK(service.openSession("device@1.1/internal/0", &sess).ok());
        CHECK(service.getTorchStrengthLevel("device@1.1/internal/0") == 0);
        Status busy_torch = service.setTorchMode("device@1.1/internal/0", true);
        CHECK(!busy_torch.ok() && busy_torch.code == ErrorCode::Busy);

        service.closeSession("device@1.1/internal/0");
        sess.reset();

        {
            std::unique_lock<std::mutex> lock(cb_mu);
            bool got_torch = cb_cv.wait_for(lock, std::chrono::seconds(2), [&]() {
                return torch_events.size() >= 5U;
            });
            CHECK(got_torch);
            CHECK(torch_cb_tid != caller_tid);
            CHECK(torch_events[0].second == TorchModeState::AvailableOn);
            CHECK(torch_events[1].second == TorchModeState::AvailableOff);
            CHECK(torch_events[2].second == TorchModeState::AvailableOn);
            CHECK(torch_events[3].second == TorchModeState::NotAvailable);
            CHECK(torch_events[4].second == TorchModeState::AvailableOff);
        }
    }

    writeFile(hall_path, "0\n");
    CHECK(::write(pipe_fds[1], "0\n", 2) == 2);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    core->flushWarmStandby();
    core->detachHallFlipMonitor();
    ::close(pipe_fds[1]);
    CHECK(mock->openFdCount() == 0U);
}

void testAsyncSessionNonBlockingFlushErrorsAndFences() {
    SensorProfile profile = createImx766MindOneProfile();
    for (auto& m : profile.modes) {
        m.width = 64;
        m.height = 48;
        m.is_quad_bayer = false;
        m.has_pdaf = false;
    }

    auto mock = std::make_shared<MockMindOneKernelDriver>();
    V4l2DevicePaths paths;
    paths.subscribe_frame_sync = false;
    auto backend = std::make_shared<V4l2CaptureBackend>(paths, mock);
    LogicalCameraInfo rear{"0", profile.sensor_id, false, 90, true};
    auto core_sess = std::make_shared<CameraSessionCore>(profile, rear, backend);
    CHECK(core_sess->open().ok());
    std::vector<StreamConfig> streams = {
        {1, 64, 48, StreamFormat::ImplementationDefined, StreamUseCase::Preview, false, false},
        {2, 64, 48, StreamFormat::Ycbcr420888, StreamUseCase::VideoRecord, false, false},
    };
    CHECK(core_sess->configureStreams(streams).ok());

    std::mutex ev_mu;
    std::condition_variable ev_cv;
    std::vector<AsyncNotifyEvent> notifies;
    std::vector<AsyncCaptureResultEvent> results;
    std::atomic<int> fail_fence_fd{-1};

    AsyncCaptureSession async_sess(
        core_sess,
        [&](const AsyncNotifyEvent& ev) {
            std::lock_guard<std::mutex> lock(ev_mu);
            notifies.push_back(ev);
            ev_cv.notify_all();
        },
        [&](AsyncCaptureResultEvent res) {
            std::lock_guard<std::mutex> lock(ev_mu);
            results.push_back(std::move(res));
            ev_cv.notify_all();
        },
        [&](int fd, int) -> int { return fd == fail_fence_fd.load() ? -1 : 0; });

    mock->pauseVideoPoll(true);
    for (uint32_t fn = 10; fn <= 12; ++fn) {
        AsyncCaptureJob job;
        job.request.frame_number = fn;
        job.request.output_stream_ids = {1};
        job.buffers.push_back({1, static_cast<int64_t>(fn), static_cast<int>(1000 + fn)});
        CHECK(async_sess.submitRequest(std::move(job)).ok());
    }
    CHECK(mock->waitUntilPollBlocked(2000));

    std::thread unblocker([&]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        mock->pauseVideoPoll(false);
    });
    CHECK(async_sess.flush().ok());
    unblocker.join();

    {
        std::unique_lock<std::mutex> lock(ev_mu);
        bool got_all =
            ev_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return results.size() >= 3U; });
        CHECK(got_all);
        bool saw_11_err = false;
        bool saw_12_err = false;
        for (const auto& r : results) {
            CHECK(r.input_stream_id == -1 && r.input_buffer_id == 0);
            if (r.frame_number == 11U) {
                CHECK(r.buffers.size() == 1U && !r.buffers[0].ok &&
                      r.buffers[0].release_fence_fd == 1011);
                saw_11_err = true;
            }
            if (r.frame_number == 12U) {
                CHECK(r.buffers.size() == 1U && !r.buffers[0].ok &&
                      r.buffers[0].release_fence_fd == 1012);
                saw_12_err = true;
            }
        }
        CHECK(saw_11_err && saw_12_err);
        notifies.clear();
        results.clear();
    }

    mock->inject_dqbuf_epipe_ = true;
    {
        AsyncCaptureJob job;
        job.request.frame_number = 20;
        job.request.output_stream_ids = {1};
        job.buffers.push_back({1, 200, 2020});
        CHECK(async_sess.submitRequest(std::move(job)).ok());

        std::unique_lock<std::mutex> lock(ev_mu);
        bool got =
            ev_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return results.size() >= 1U; });
        CHECK(got);
        CHECK(!notifies.empty() && notifies[0].kind == AsyncNotifyKind::ErrorRequest &&
              notifies[0].frame_number == 20U);
        CHECK(results[0].frame_number == 20U && results[0].input_stream_id == -1 &&
              results[0].input_buffer_id == 0);
        CHECK(results[0].buffers.size() == 1U && !results[0].buffers[0].ok &&
              results[0].buffers[0].release_fence_fd == 2020);
        notifies.clear();
        results.clear();
    }

    fail_fence_fd.store(3031);
    {
        AsyncCaptureJob job;
        job.request.frame_number = 22;
        job.request.output_stream_ids = {1, 2};
        job.buffers.push_back({1, 221, 3031});
        job.buffers.push_back({2, 222, 3032});
        CHECK(async_sess.submitRequest(std::move(job)).ok());

        std::unique_lock<std::mutex> lock(ev_mu);
        bool got =
            ev_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return results.size() >= 1U; });
        CHECK(got);
        bool saw_shutter = false;
        bool saw_buf_err = false;
        for (const auto& n : notifies) {
            if (n.kind == AsyncNotifyKind::Shutter && n.frame_number == 22U) {
                saw_shutter = true;
            }
            if (n.kind == AsyncNotifyKind::ErrorBuffer && n.frame_number == 22U &&
                n.error_stream_id == 1) {
                saw_buf_err = true;
            }
        }
        CHECK(saw_shutter && saw_buf_err);
        CHECK(results[0].frame_number == 22U && results[0].input_stream_id == -1 &&
              results[0].input_buffer_id == 0 && results[0].buffers.size() == 2U);
        CHECK(!results[0].buffers[0].ok && results[0].buffers[0].release_fence_fd == 3031);
        CHECK(results[0].buffers[1].ok && results[0].buffers[1].release_fence_fd == -1);
    }

    async_sess.close();
    CHECK(async_sess.isClosed());
    CHECK(mock->openFdCount() == 0U && mock->activeMmapCount() == 0U);
}

void testFastFlipWarmStandbySkipsReopenAndReinit() {
    TempDir tmp("warm_flip");
    auto hall_path = tmp.dir / "hall_position";
    writeFile(hall_path, "1\n");
    auto ois_dir = tmp.dir / "ois";
    std::filesystem::create_directories(ois_dir);
    writeFile(ois_dir / "mode", "off\n");

    SensorProfile profile = createImx766MindOneProfile();
    for (auto& m : profile.modes) {
        m.width = 64;
        m.height = 48;
        m.is_quad_bayer = false;
        m.has_pdaf = false;
    }
    SensorRegistry reg;
    reg.registerProfile(profile);

    auto mock = std::make_shared<MockMindOneKernelDriver>();
    V4l2DevicePaths paths;
    paths.subscribe_frame_sync = false;
    auto backend = std::make_shared<V4l2CaptureBackend>(paths, mock);
    auto ois = std::make_shared<OisController>(ois_dir.string());
    auto core = std::make_shared<CameraProviderCore>(reg, backend);
    core->setOisDriver(ois);
    core->setWarmStandbyMs(150U);

    int pipe_fds[2] = {-1, -1};
    CHECK(::pipe(pipe_fds) == 0);
    CHECK(core->attachHallFlipMonitorWithFd(pipe_fds[0], hall_path.string()));

    std::mutex cb_mu;
    std::condition_variable cb_cv;
    size_t presence_count = 0;
    core->setPresenceCallback([&](const std::string&, bool) {
        std::lock_guard<std::mutex> lock(cb_mu);
        presence_count++;
        cb_cv.notify_all();
    });

    std::vector<StreamConfig> streams = {
        {1, 64, 48, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false},
    };
    std::shared_ptr<CameraSessionCore> sess;
    CHECK(core->openSession("0", &sess).ok());
    CHECK(sess->configureStreams(streams).ok());
    CaptureRequest req;
    req.frame_number = 1;
    req.output_stream_ids = {1};
    CaptureResult res;
    CHECK(sess->processCaptureRequest(req, &res).ok());
    CHECK(res.outputs.size() == 1U && res.outputs[0].nv12.valid());

    const uint32_t base_media_opens = mock->open_media_calls_;
    const uint32_t base_sensor_opens = mock->open_sensor_calls_;
    const uint32_t base_raw_opens = mock->open_raw_calls_;
    const uint32_t base_enum_entities = mock->enum_entities_calls_;
    const uint32_t base_req0 = mock->reqbufs_zero_calls_;
    const uint32_t base_vcm_opens = mock->open_vcm_calls_;
    const uint32_t base_vcm_closes = mock->close_vcm_calls_;

    for (uint32_t i = 0; i < 20U; ++i) {
        const bool to_front = (i % 2U == 0U);
        const std::string next_id = to_front ? "1" : "0";
        const char* val = to_front ? "0\n" : "1\n";
        size_t before_events = 0;
        {
            std::lock_guard<std::mutex> lock(cb_mu);
            before_events = presence_count;
        }
        writeFile(hall_path, val);
        CHECK(::write(pipe_fds[1], val, 2) == 2);
        {
            std::unique_lock<std::mutex> lock(cb_mu);
            bool ok = cb_cv.wait_for(lock, std::chrono::seconds(2),
                                     [&]() { return presence_count >= before_events + 2U; });
            CHECK(ok);
        }
        CHECK(sess->state() == SessionState::Closed);
        CHECK(core->isWarmStandby());
        core->closeSession(to_front ? "0" : "1");
        CHECK(core->isWarmStandby());
        std::string ois_mode;
        CHECK(ois->readModeString(&ois_mode).ok() && ois_mode == "center");
        CHECK(mock->close_vcm_calls_ == base_vcm_closes + i + 1U);

        sess.reset();
        CHECK(core->openSession(next_id, &sess).ok());
        CHECK(!core->isWarmStandby());
        CHECK(mock->open_vcm_calls_ == base_vcm_opens + i + 1U);
        CHECK(sess->configureStreams(streams).ok());
        req.frame_number = i + 2U;
        CHECK(sess->processCaptureRequest(req, &res).ok());
        CHECK(res.outputs.size() == 1U && res.outputs[0].nv12.valid());
    }

    CHECK(mock->open_media_calls_ == base_media_opens);
    CHECK(mock->open_sensor_calls_ == base_sensor_opens);
    CHECK(mock->open_raw_calls_ == base_raw_opens);
    CHECK(mock->enum_entities_calls_ == base_enum_entities);
    CHECK(mock->reqbufs_zero_calls_ == base_req0);
    CHECK(backend->warmReopenCount() == 20U);

    core->closeSession("0");
    sess.reset();
    core->flushWarmStandby();
    core->detachHallFlipMonitor();
    ::close(pipe_fds[1]);
    CHECK(mock->openFdCount() == 0U && mock->activeMmapCount() == 0U);
}

void testWarmStandbyHardPowerOffAfterIdleTimeout() {
    TempDir tmp("warm_timeout");
    auto ois_dir = tmp.dir / "ois";
    std::filesystem::create_directories(ois_dir);
    writeFile(ois_dir / "mode", "off\n");

    SensorProfile profile = createImx766MindOneProfile();
    for (auto& m : profile.modes) {
        m.width = 64;
        m.height = 48;
        m.is_quad_bayer = false;
        m.has_pdaf = false;
    }
    SensorRegistry reg;
    reg.registerProfile(profile);

    auto mock = std::make_shared<MockMindOneKernelDriver>();
    V4l2DevicePaths paths;
    paths.subscribe_frame_sync = false;
    auto backend = std::make_shared<V4l2CaptureBackend>(paths, mock);
    auto ois = std::make_shared<OisController>(ois_dir.string());
    auto core = std::make_shared<CameraProviderCore>(reg, backend);
    core->setOisDriver(ois);
    core->setWarmStandbyMs(120U);

    std::vector<StreamConfig> streams = {
        {1, 64, 48, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false},
    };
    std::shared_ptr<CameraSessionCore> sess;
    CHECK(core->openSession("1", &sess).ok());
    CHECK(sess->configureStreams(streams).ok());
    CaptureRequest req;
    req.frame_number = 1;
    req.output_stream_ids = {1};
    CaptureResult res;
    CHECK(sess->processCaptureRequest(req, &res).ok());

    const uint32_t req0_before = mock->reqbufs_zero_calls_;
    const uint32_t media_opens_before = mock->open_media_calls_;
    core->closeSession("1");
    sess.reset();
    CHECK(core->isWarmStandby());

    for (int i = 0; i < 50 && core->isWarmStandby(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK(!core->isWarmStandby());
    CHECK(mock->openFdCount() == 0U);
    CHECK(mock->activeMmapCount() == 0U);
    CHECK(mock->reqbufs_zero_calls_ > req0_before);
    std::string ois_mode;
    CHECK(ois->readModeString(&ois_mode).ok() && ois_mode == "off");

    CHECK(core->openSession("1", &sess).ok());
    CHECK(mock->open_media_calls_ == media_opens_before + 1U);
    core->closeSession("1");
    sess.reset();
    core->flushWarmStandby();
    CHECK(mock->openFdCount() == 0U && mock->activeMmapCount() == 0U);
}

void testWarmStandbyDestructorAndTorchFlush() {
    TempDir tmp("warm_dtor_torch");
    auto ois_dir = tmp.dir / "ois";
    std::filesystem::create_directories(ois_dir);
    writeFile(ois_dir / "mode", "off\n");

    SensorProfile profile = createImx766MindOneProfile();
    for (auto& m : profile.modes) {
        m.width = 64;
        m.height = 48;
        m.is_quad_bayer = false;
        m.has_pdaf = false;
    }
    SensorRegistry reg;
    reg.registerProfile(profile);

    auto mock = std::make_shared<MockMindOneKernelDriver>();
    V4l2DevicePaths paths;
    paths.subscribe_frame_sync = false;
    auto backend = std::make_shared<V4l2CaptureBackend>(paths, mock);
    auto ois = std::make_shared<OisController>(ois_dir.string());

    {
        auto core = std::make_shared<CameraProviderCore>(reg, backend);
        core->setOisDriver(ois);
        core->setWarmStandbyMs(5000U);

        std::shared_ptr<CameraSessionCore> sess;
        CHECK(core->openSession("0", &sess).ok());
        core->closeSession("0");
        sess.reset();
        CHECK(core->isWarmStandby());

        CHECK(core->setTorchMode("0", true).ok());
        CHECK(!core->isWarmStandby());
        CHECK(mock->last_flash_mode_ == V4L2_FLASH_LED_MODE_TORCH);
        CHECK(mock->openFdCount() == 0U);
        std::string ois_mode;
        CHECK(ois->readModeString(&ois_mode).ok() && ois_mode == "off");
        CHECK(core->setTorchMode("0", false).ok());

        CHECK(core->openSession("0", &sess).ok());
        core->closeSession("0");
        sess.reset();
        CHECK(core->isWarmStandby());
    }

    CHECK(mock->openFdCount() == 0U);
    CHECK(mock->activeMmapCount() == 0U);
    std::string ois_mode;
    CHECK(ois->readModeString(&ois_mode).ok() && ois_mode == "off");
}

void testV4l2EepromReadAndBoundaryChecks() {
    TempDir tmp("v4l2_eeprom");
    auto ee_path = tmp.dir / "eeprom";
    std::string blob(8192U, '\0');
    for (size_t i = 0; i < blob.size(); ++i) {
        blob[i] = static_cast<char>((i * 37U + 11U) & 0xFFU);
    }
    writeFile(ee_path, blob);

    auto mock = std::make_shared<MockMindOneKernelDriver>();
    V4l2DevicePaths paths;
    paths.eeprom_sysfs_path = ee_path.string();
    V4l2CaptureBackend backend(paths, mock);

    std::vector<uint8_t> full;
    CHECK(backend.readEeprom(0U, 8192U, &full).ok());
    CHECK(full.size() == 8192U);
    CHECK(full[0] == static_cast<uint8_t>(blob[0]));
    CHECK(full[4095] == static_cast<uint8_t>(blob[4095]));
    CHECK(full[8191] == static_cast<uint8_t>(blob[8191]));

    std::vector<uint8_t> slice;
    CHECK(backend.readEeprom(256U, 64U, &slice).ok());
    CHECK(slice.size() == 64U);
    CHECK(std::memcmp(slice.data(), blob.data() + 256U, 64U) == 0);

    std::vector<uint8_t> oob;
    CHECK(!backend.readEeprom(8192U, 16U, &oob).ok());
    CHECK(!backend.readEeprom(0U, 0U, &oob).ok());

    V4l2DevicePaths missing_paths;
    missing_paths.eeprom_sysfs_path = (tmp.dir / "missing_eeprom").string();
    V4l2CaptureBackend missing_backend(missing_paths, mock);
    CHECK(!missing_backend.readEeprom(0U, 64U, &oob).ok());
}

class MockHfImuIo final : public IHfImuIo {
  public:
    bool existsAndAccessible(const std::string&) const override { return available_; }

    int openDevice(const std::string&) override {
        if (!available_) {
            return -1;
        }
        std::lock_guard<std::mutex> lock(mu_);
        ++open_calls_;
        return 42;
    }

    void closeDevice(int fd) override {
        if (fd >= 0) {
            std::lock_guard<std::mutex> lock(mu_);
            ++close_calls_;
        }
    }

    bool querySensorInfo(int fd, uint8_t sensor_type, HfSensorInfo* out_info) override {
        if (fd < 0 || !out_info ||
            (sensor_type != kHfSensorTypeGyroscope && sensor_type != kHfSensorTypeAccelerometer)) {
            return false;
        }
        HfSensorInfo info{};
        info.sensor_type = sensor_type;
        info.gain = (sensor_type == kHfSensorTypeAccelerometer) ? accel_gain_ : gain_;
        *out_info = info;
        return true;
    }

    bool writeCmd(int fd, const HfManagerCmd& cmd) override {
        if (fd < 0) {
            return false;
        }
        std::lock_guard<std::mutex> lock(mu_);
        cmds_.push_back(cmd);
        return true;
    }

    int pollReadable(int fd, int, int) override {
        if (fd < 0) {
            return -1;
        }
        std::unique_lock<std::mutex> lock(mu_);
        if (!queue_.empty()) {
            return 1;
        }
        cv_.wait_for(lock, std::chrono::milliseconds(5));
        return queue_.empty() ? 0 : 1;
    }

    ssize_t readEvents(int fd, HfManagerEvent* buf, size_t max_events) override {
        if (fd < 0 || !buf || max_events == 0U) {
            return -1;
        }
        std::lock_guard<std::mutex> lock(mu_);
        size_t n = std::min(max_events, queue_.size());
        for (size_t i = 0; i < n; ++i) {
            buf[i] = queue_.front();
            queue_.pop_front();
        }
        return static_cast<ssize_t>(n);
    }

    void pushEvent(const HfManagerEvent& ev) {
        {
            std::lock_guard<std::mutex> lock(mu_);
            queue_.push_back(ev);
        }
        cv_.notify_all();
    }

    bool available_ = true;
    uint32_t gain_ = 1000000U;
    uint32_t accel_gain_ = 1000U;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::deque<HfManagerEvent> queue_;
    std::vector<HfManagerCmd> cmds_;
    uint32_t open_calls_ = 0U;
    uint32_t close_calls_ = 0U;
};

void testHfImuPollerAndHybridVideoEis() {
    CHECK(HfImuPoller::isWriteCmdSuccess(0));
    CHECK(HfImuPoller::isWriteCmdSuccess(static_cast<ssize_t>(sizeof(HfManagerCmd))));
    CHECK(!HfImuPoller::isWriteCmdSuccess(-1));
    CHECK(!HfImuPoller::isWriteCmdSuccess(1));

    const Vec3f dev{0.25f, -0.15f, 0.05f};
    const Vec3f rot90 = HfImuPoller::rotateDeviceGyroToCameraFrame(dev, 90);
    CHECK(std::abs(rot90.x - 0.15f) < 1e-6f);
    CHECK(std::abs(rot90.y + 0.25f) < 1e-6f);
    CHECK(std::abs(rot90.z + 0.05f) < 1e-6f);
    const Vec3f rot0 = HfImuPoller::rotateDeviceGyroToCameraFrame(dev, 0);
    CHECK(std::abs(rot0.x - 0.25f) < 1e-6f && std::abs(rot0.y - 0.15f) < 1e-6f &&
          std::abs(rot0.z + 0.05f) < 1e-6f);
    const Vec3f rot180 = HfImuPoller::rotateDeviceGyroToCameraFrame(dev, 180);
    CHECK(std::abs(rot180.x + 0.25f) < 1e-6f && std::abs(rot180.y + 0.15f) < 1e-6f &&
          std::abs(rot180.z + 0.05f) < 1e-6f);
    const Vec3f rot270 = HfImuPoller::rotateDeviceGyroToCameraFrame(dev, 270);
    CHECK(std::abs(rot270.x + 0.15f) < 1e-6f && std::abs(rot270.y - 0.25f) < 1e-6f &&
          std::abs(rot270.z + 0.05f) < 1e-6f);

    auto mock_io = std::make_shared<MockHfImuIo>();
    auto imu = std::make_shared<HfImuPoller>("/dev/hf_manager", mock_io);
    CHECK(imu->isAvailable());
    CHECK(!imu->isPolling());

    {
        std::thread t1([&]() {
            for (int k = 0; k < 20; ++k) {
                (void)imu->startPolling(200U, [](const ImuGyroSample&) {});
                imu->stopPolling();
            }
        });
        std::thread t2([&]() {
            for (int k = 0; k < 20; ++k) {
                (void)imu->startPolling(200U, [](const ImuGyroSample&) {});
                imu->stopPolling();
            }
        });
        t1.join();
        t2.join();
        imu->stopPolling();
        CHECK(!imu->isPolling());
    }

    {
        std::lock_guard<std::mutex> lock(mock_io->mu_);
        CHECK(mock_io->open_calls_ == mock_io->close_calls_);
        mock_io->open_calls_ = 0U;
        mock_io->close_calls_ = 0U;
        mock_io->cmds_.clear();
    }

    std::mutex cb_mu;
    std::vector<ImuGyroSample> received;
    CHECK(imu->startPolling(200U, [&](const ImuGyroSample& s) {
        std::lock_guard<std::mutex> lock(cb_mu);
        received.push_back(s);
    }).ok());
    CHECK(imu->isPolling());

    HfManagerEvent noise_ev{};
    noise_ev.timestamp = 100000000LL;
    noise_ev.sensor_type = 1U;
    noise_ev.action = kHfEventActionData;
    noise_ev.word[0] = 999999;
    mock_io->pushEvent(noise_ev);

    HfManagerEvent flush_ev{};
    flush_ev.timestamp = 105000000LL;
    flush_ev.sensor_type = kHfSensorTypeGyroscope;
    flush_ev.action = 1U;
    mock_io->pushEvent(flush_ev);

    HfManagerEvent gyro_ev{};
    gyro_ev.timestamp = 110000000LL;
    gyro_ev.sensor_type = kHfSensorTypeGyroscope;
    gyro_ev.action = kHfEventActionData;
    gyro_ev.word[0] = 250000;
    gyro_ev.word[1] = -150000;
    gyro_ev.word[2] = 50000;
    mock_io->pushEvent(gyro_ev);

    for (int i = 0; i < 40 && imu->deliveredSamples() == 0U; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    imu->stopPolling();
    CHECK(!imu->isPolling());
    CHECK(imu->deliveredSamples() == 1U);
    {
        std::lock_guard<std::mutex> lock(cb_mu);
        CHECK(received.size() == 1U);
        CHECK(received[0].timestamp_ns == 110000000ULL);
        CHECK(std::abs(received[0].angular_vel_rps.x - 0.25f) < 1e-5f);
        CHECK(std::abs(received[0].angular_vel_rps.y + 0.15f) < 1e-5f);
        CHECK(std::abs(received[0].angular_vel_rps.z - 0.05f) < 1e-5f);
    }
    {
        std::lock_guard<std::mutex> lock(mock_io->mu_);
        CHECK(mock_io->open_calls_ == 1U && mock_io->close_calls_ == 1U);
        CHECK(mock_io->cmds_.size() == 2U);
        CHECK(mock_io->cmds_[0].sensor_type == kHfSensorTypeGyroscope);
        CHECK(mock_io->cmds_[0].action_bits == kHfActionEnable);
        HfManagerBatch b{};
        std::memcpy(&b, mock_io->cmds_[0].data, sizeof(b));
        CHECK(b.delay == 5000000LL && b.latency == 0LL);
        CHECK(mock_io->cmds_[1].action_bits == kHfActionDisable);
    }

    SensorProfile profile = createImx766MindOneProfile();
    for (auto& m : profile.modes) {
        m.width = 64;
        m.height = 48;
        m.is_quad_bayer = false;
        m.has_pdaf = false;
    }
    SensorRegistry reg;
    reg.registerProfile(profile);
    auto mock_drv = std::make_shared<MockMindOneKernelDriver>();
    V4l2DevicePaths paths;
    paths.subscribe_frame_sync = false;
    auto backend = std::make_shared<V4l2CaptureBackend>(paths, mock_drv);
    TempDir ois_tmp("imu_ois_test");
    auto ois_dir = ois_tmp.dir / "ois";
    std::filesystem::create_directories(ois_dir);
    writeFile(ois_dir / "mode", "off\n");
    writeFile(ois_dir / "pos_xy", "10 -20\n");
    auto ois = std::make_shared<OisController>(ois_dir.string());

    auto core = std::make_shared<CameraProviderCore>(reg, backend);
    core->setWarmStandbyMs(0U);
    core->setOisDriver(ois);
    core->setImuGyroDriver(imu);
    CHECK(core->imuGyroDriver() == imu);

    std::shared_ptr<CameraSessionCore> sess;
    CHECK(core->openSession("0", &sess).ok());
    std::vector<StreamConfig> photo_streams = {
        {1, 64, 48, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false},
        {3, 64, 48, StreamFormat::Blob, StreamUseCase::StillCapture, false, false},
    };
    CHECK(sess->configureStreams(photo_streams).ok());
    CHECK(!imu->isPolling());
    CHECK(!ois->isPolling());

    std::vector<StreamConfig> video_streams = {
        {1, 64, 48, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false},
        {2, 64, 48, StreamFormat::Ycbcr420888, StreamUseCase::VideoRecord, false, false},
    };
    CHECK(sess->configureStreams(video_streams).ok());
    CHECK(!imu->isPolling());
    CHECK(!ois->isPolling());

    CaptureRequest no_eis_req;
    no_eis_req.frame_number = 0;
    no_eis_req.enable_video_eis = false;
    no_eis_req.android_video_stabilization_mode = 0;
    no_eis_req.output_stream_ids = {1, 2};
    CaptureResult no_eis_res;
    CHECK(sess->processCaptureRequest(no_eis_req, &no_eis_res).ok());
    CHECK(!no_eis_res.used_video_eis);
    CHECK(!imu->isPolling());
    CHECK(!ois->isPolling());

    CaptureRequest req;
    req.frame_number = 1;
    req.enable_video_eis = true;
    req.output_stream_ids = {1, 2};
    CaptureResult res;
    CHECK(sess->processCaptureRequest(req, &res).ok());
    CHECK(imu->isPolling());
    CHECK(ois->isPolling());
    CHECK(res.used_video_eis);
    CHECK(res.applied_video_stabilization_mode == 1U);

    for (int k = 0; k < 4; ++k) {
        HfManagerEvent ev{};
        ev.timestamp = 200000000LL + k * 5000000LL;
        ev.sensor_type = kHfSensorTypeGyroscope;
        ev.action = kHfEventActionData;
        ev.word[0] = 100000;
        ev.word[1] = -80000;
        ev.word[2] = 20000;
        mock_io->pushEvent(ev);
    }
    for (int i = 0; i < 40 && imu->deliveredSamples() < 5U; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(imu->deliveredSamples() >= 5U);

    CHECK(sess->flush().ok());
    CHECK(!imu->isPolling());
    CHECK(!ois->isPolling());

    req.frame_number = 2;
    CHECK(sess->processCaptureRequest(req, &res).ok());
    CHECK(imu->isPolling());
    CHECK(ois->isPolling());

    CHECK(sess->configureStreams(photo_streams).ok());
    CHECK(!imu->isPolling());
    CHECK(!ois->isPolling());

    StaticCameraCharacteristics chars;
    CHECK(core->getCharacteristics("0", &chars).ok());
    CHECK(chars.available_video_stabilization_modes == std::vector<uint8_t>({0U, 1U, 2U}));

    CaptureRequest prev_stab_req;
    prev_stab_req.frame_number = 3;
    prev_stab_req.android_video_stabilization_mode = 2;
    prev_stab_req.output_stream_ids = {1};
    CaptureResult prev_stab_res;
    CHECK(sess->processCaptureRequest(prev_stab_req, &prev_stab_res).ok());
    CHECK(imu->isPolling());
    CHECK(ois->isPolling());
    CHECK(prev_stab_res.used_video_eis);
    CHECK(prev_stab_res.applied_video_stabilization_mode == 2U);

    CaptureRequest still_req;
    still_req.frame_number = 4;
    still_req.is_still_capture = true;
    still_req.android_video_stabilization_mode = 0;
    still_req.output_stream_ids = {3};
    CaptureResult still_res;
    CHECK(sess->processCaptureRequest(still_req, &still_res).ok());
    CHECK(imu->isPolling());
    CHECK(ois->isPolling());
    CHECK(!still_res.used_video_eis);
    CHECK(still_res.applied_video_stabilization_mode == 0U);

    CaptureRequest unknown_req;
    unknown_req.frame_number = 5;
    unknown_req.android_video_stabilization_mode = 9;
    unknown_req.output_stream_ids = {1};
    CaptureResult unknown_res;
    CHECK(sess->processCaptureRequest(unknown_req, &unknown_res).ok());
    CHECK(!imu->isPolling());
    CHECK(!ois->isPolling());
    CHECK(!unknown_res.used_video_eis);
    CHECK(unknown_res.applied_video_stabilization_mode == 0U);

    CaptureRequest reenable_req;
    reenable_req.frame_number = 6;
    reenable_req.android_video_stabilization_mode = 2;
    reenable_req.output_stream_ids = {1};
    CaptureResult reenable_res;
    CHECK(sess->processCaptureRequest(reenable_req, &reenable_res).ok());
    CHECK(imu->isPolling());
    CHECK(ois->isPolling());
    CHECK(reenable_res.used_video_eis);
    CHECK(reenable_res.applied_video_stabilization_mode == 2U);

    CHECK(sess->flush().ok());
    CHECK(!imu->isPolling());
    CHECK(!ois->isPolling());

    CaptureRequest off_req;
    off_req.frame_number = 7;
    off_req.android_video_stabilization_mode = 0;
    off_req.output_stream_ids = {1};
    CaptureResult off_res;
    CHECK(sess->processCaptureRequest(off_req, &off_res).ok());
    CHECK(!imu->isPolling());
    CHECK(!ois->isPolling());
    CHECK(!off_res.used_video_eis);
    CHECK(off_res.applied_video_stabilization_mode == 0U);

    core->closeSession("0");
    std::shared_ptr<CameraSessionCore> sess1;
    CHECK(core->openSession("1", &sess1).ok());
    CHECK(sess1->configureStreams(video_streams).ok());
    CHECK(!imu->isPolling());
    CHECK(!ois->isPolling());

    CaptureRequest sess1_eis_req;
    sess1_eis_req.frame_number = 1;
    sess1_eis_req.android_video_stabilization_mode = 2;
    sess1_eis_req.output_stream_ids = {1};
    CaptureResult sess1_eis_res;
    CHECK(sess1->processCaptureRequest(sess1_eis_req, &sess1_eis_res).ok());
    CHECK(imu->isPolling());
    CHECK(ois->isPolling());
    CHECK(sess1_eis_res.used_video_eis);

    sess.reset();
    CHECK(imu->isPolling());
    CHECK(ois->isPolling());

    core->closeSession("1");
    sess1.reset();
    CHECK(!imu->isPolling());
    CHECK(!ois->isPolling());
    {
        std::lock_guard<std::mutex> lock(mock_io->mu_);
        CHECK(mock_io->open_calls_ == mock_io->close_calls_);
    }
}

void testAsyncStillWorkerNonBlockingPreviewAndFlush() {
    SensorProfile profile = createImx766MindOneProfile();
    for (auto& m : profile.modes) {
        m.width = 64;
        m.height = 48;
        m.is_quad_bayer = false;
        m.has_pdaf = false;
    }

    auto mock = std::make_shared<MockMindOneKernelDriver>();
    V4l2DevicePaths paths;
    paths.subscribe_frame_sync = false;
    auto backend = std::make_shared<V4l2CaptureBackend>(paths, mock);
    LogicalCameraInfo rear{"0", profile.sensor_id, false, 90, true};
    auto core_sess = std::make_shared<CameraSessionCore>(profile, rear, backend);
    CHECK(core_sess->open().ok());
    std::vector<StreamConfig> streams = {
        {1, 64, 48, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false},
        {3, 64, 48, StreamFormat::Blob, StreamUseCase::StillCapture, false, false},
    };
    CHECK(core_sess->configureStreams(streams).ok());

    std::mutex ev_mu;
    std::condition_variable ev_cv;
    std::vector<AsyncNotifyEvent> notifies;
    std::vector<AsyncCaptureResultEvent> results;

    AsyncCaptureSession async_sess(
        core_sess,
        [&](const AsyncNotifyEvent& ev) {
            std::lock_guard<std::mutex> lock(ev_mu);
            notifies.push_back(ev);
            ev_cv.notify_all();
        },
        [&](AsyncCaptureResultEvent res) {
            std::lock_guard<std::mutex> lock(ev_mu);
            results.push_back(std::move(res));
            ev_cv.notify_all();
        });

    for (uint32_t fn = 1; fn <= 3; ++fn) {
        AsyncCaptureJob job;
        job.request.frame_number = fn;
        job.request.output_stream_ids = {1};
        job.buffers.push_back({1, static_cast<int64_t>(fn), -1});
        CHECK(async_sess.submitRequest(std::move(job)).ok());
    }
    {
        AsyncCaptureJob still_job;
        still_job.request.frame_number = 4;
        still_job.request.is_still_capture = true;
        still_job.request.enable_hdr_plus = true;
        still_job.request.hdr_burst_frames = 3;
        still_job.request.output_stream_ids = {3};
        still_job.buffers.push_back({3, 400, -1});
        CHECK(async_sess.submitRequest(std::move(still_job)).ok());
    }
    for (uint32_t fn = 5; fn <= 7; ++fn) {
        AsyncCaptureJob job;
        job.request.frame_number = fn;
        job.request.output_stream_ids = {1};
        job.buffers.push_back({1, static_cast<int64_t>(fn), -1});
        CHECK(async_sess.submitRequest(std::move(job)).ok());
    }

    {
        std::unique_lock<std::mutex> lock(ev_mu);
        bool done = ev_cv.wait_for(lock, std::chrono::seconds(5), [&]() {
            bool saw_still_buf = false;
            bool saw_frame7 = false;
            for (const auto& r : results) {
                if (r.frame_number == 4U && r.partial_result == 0U && !r.buffers.empty()) {
                    saw_still_buf = true;
                }
                if (r.frame_number == 7U && r.partial_result == 1U && !r.buffers.empty()) {
                    saw_frame7 = true;
                }
            }
            return saw_still_buf && saw_frame7;
        });
        CHECK(done);

        std::vector<uint32_t> shutter_order;
        for (const auto& n : notifies) {
            if (n.kind == AsyncNotifyKind::Shutter) {
                shutter_order.push_back(n.frame_number);
            }
        }
        CHECK(shutter_order.size() == 7U);
        for (size_t i = 0; i < shutter_order.size(); ++i) {
            CHECK(shutter_order[i] == static_cast<uint32_t>(i + 1U));
        }

        bool saw_meta4 = false;
        bool saw_buf4_jpeg = false;
        for (const auto& r : results) {
            if (r.frame_number == 4U && r.partial_result == 1U) {
                saw_meta4 = true;
                CHECK(r.buffers.empty());
            }
            if (r.frame_number == 4U && r.partial_result == 0U) {
                saw_buf4_jpeg = true;
                CHECK(r.buffers.size() == 1U && r.buffers[0].stream_id == 3 && r.buffers[0].ok);
                CHECK(r.core_result.outputs.size() == 1U &&
                      !r.core_result.outputs[0].jpeg_bytes.empty());
            }
        }
        CHECK(saw_meta4 && saw_buf4_jpeg);
    }

    CHECK(async_sess.flush().ok());

    {
        std::lock_guard<std::mutex> lock(ev_mu);
        notifies.clear();
        results.clear();
    }
    mock->pauseVideoPoll(true);
    {
        AsyncCaptureJob req_a;
        req_a.request.frame_number = 20;
        req_a.request.is_still_capture = true;
        req_a.request.output_stream_ids = {3};
        req_a.buffers.push_back({3, 2000, -1});
        CHECK(async_sess.submitRequest(std::move(req_a)).ok());
        AsyncCaptureJob req_b;
        req_b.request.frame_number = 21;
        req_b.request.is_still_capture = true;
        req_b.request.output_stream_ids = {3};
        req_b.buffers.push_back({3, 2001, -1});
        CHECK(async_sess.submitRequest(std::move(req_b)).ok());
    }
    CHECK(mock->waitUntilPollBlocked(2000));
    std::thread unblock_flush([&]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        mock->pauseVideoPoll(false);
    });
    CHECK(async_sess.flush().ok());
    unblock_flush.join();
    {
        std::lock_guard<std::mutex> lock(ev_mu);
        std::vector<uint32_t> stream3_frames;
        for (const auto& r : results) {
            for (const auto& b : r.buffers) {
                if (b.stream_id == 3) {
                    stream3_frames.push_back(r.frame_number);
                }
            }
        }
        CHECK(stream3_frames.size() == 2U);
        CHECK(stream3_frames[0] == 20U && stream3_frames[1] == 21U);
    }

    async_sess.close();
}

void testPdafStreamonRollbackRetryAndTimestampMatch() {
    auto profile = createImx766MindOneProfile();
    auto mock = std::make_shared<MockMindOneKernelDriver>();

    V4l2DevicePaths paths;
    paths.buffer_count = 4;
    paths.memory_mode = V4l2MemoryMode::Mmap;
    paths.subscribe_frame_sync = false;

    V4l2CaptureBackend backend(paths, mock);
    CHECK(backend.open(profile).ok());
    SensorMode mode12 = profile.modes[0];
    mode12.width = 64;
    mode12.height = 48;
    mode12.pdaf_width_bytes = 64;
    mode12.pdaf_height_lines = 16;
    CHECK(backend.configureMode(mode12).ok());

    mock->streamon_order_.clear();
    mock->fail_next_video_streamon_ = true;
    CHECK(!backend.startStreaming().ok());
    CHECK(mock->streamon_order_.empty());
    CHECK(backend.startStreaming().ok());
    CHECK(mock->streamon_order_.size() == 2U);
    CHECK(mock->streamon_order_[0] == MockMindOneKernelDriver::NodeKind::CamsvRaw);
    CHECK(mock->streamon_order_[1] == MockMindOneKernelDriver::NodeKind::CamsvPdaf);

    mock->raw_seq_offset_ = 5U;
    mock->pdaf_ts_queue_us_.push_back(1000);
    mock->pdaf_ts_queue_us_.push_back(33333);
    CapturedFrame frame{};
    CHECK(backend.dequeueFrame(&frame).ok());
    CHECK(frame.pdaf.valid());
    CHECK(mock->pdaf_dqbuf_calls_ == 2U);

    CHECK(backend.stopStreaming().ok());
    backend.close();
}

void testDeferredPackedRaw10AndSquareVideoMode() {
    auto profile = createImx766MindOneProfile();
    auto mock_drv = std::make_shared<MockMindOneKernelDriver>();

    V4l2DevicePaths paths;
    paths.buffer_count = 4;
    paths.memory_mode = V4l2MemoryMode::Mmap;
    paths.subscribe_frame_sync = false;
    paths.defer_raw10_unpack = true;

    SensorProfile small_prof = profile;
    for (auto& m : small_prof.modes) {
        m.width = 64;
        m.height = 48;
        m.is_quad_bayer = false;
        m.has_pdaf = false;
    }

    V4l2CaptureBackend backend(paths, mock_drv);
    CHECK(backend.open(small_prof).ok());
    CHECK(backend.configureMode(small_prof.modes[0]).ok());
    CHECK(backend.startStreaming().ok());
    CapturedFrame packed_frame{};
    CHECK(backend.dequeueFrame(&packed_frame).ok());
    CHECK(packed_frame.raw.valid());
    CHECK(packed_frame.raw.pixels.empty());
    CHECK(packed_frame.raw.hasPackedMtkRaw10());

    RawImage unpacked_ref = packed_frame.raw;
    CHECK(ensureUnpackedRaw16(&unpacked_ref).ok());
    CHECK(unpacked_ref.pixels.size() == 64U * 48U);
    for (uint32_t y = 0; y < 48U; ++y) {
        for (uint32_t x = 0; x < 64U; ++x) {
            CHECK(packed_frame.raw.samplePixel(x, y) ==
                  unpacked_ref.pixels[static_cast<size_t>(y) * 64U + x]);
        }
    }

    StatsGrid stats_packed = extractStatsGridFromRaw(packed_frame.raw, 8, 6, &small_prof.default_lsc);
    StatsGrid stats_unpacked = extractStatsGridFromRaw(unpacked_ref, 8, 6, &small_prof.default_lsc);
    CHECK(stats_packed.cols == stats_unpacked.cols && stats_packed.rows == stats_unpacked.rows);
    CHECK(stats_packed.linear_rgb.size() == stats_unpacked.linear_rgb.size());
    for (size_t i = 0; i < stats_packed.linear_rgb.size(); ++i) {
        CHECK(std::fabs(stats_packed.linear_rgb[i].x - stats_unpacked.linear_rgb[i].x) < 1e-5f);
        CHECK(std::fabs(stats_packed.linear_rgb[i].y - stats_unpacked.linear_rgb[i].y) < 1e-5f);
        CHECK(std::fabs(stats_packed.linear_rgb[i].z - stats_unpacked.linear_rgb[i].z) < 1e-5f);
        CHECK(std::fabs(stats_packed.sharpness[i] - stats_unpacked.sharpness[i]) < 1e-5f);
    }

    std::vector<float> hist_packed;
    std::vector<float> hist_unpacked;
    AiPhotoEngine::buildC5LogUvHistogram(packed_frame.raw, &hist_packed);
    AiPhotoEngine::buildC5LogUvHistogram(unpacked_ref, &hist_unpacked);
    CHECK(hist_packed.size() == hist_unpacked.size() && !hist_packed.empty());
    for (size_t i = 0; i < hist_packed.size(); ++i) {
        CHECK(std::fabs(hist_packed[i] - hist_unpacked[i]) < 1e-5f);
    }

    LinearIspConfig thumb_cfg{};
    RgbImageU8 thumb_packed;
    RgbImageU8 thumb_unpacked;
    AiPhotoEngine::buildFastThumbnail256FromRaw(packed_frame.raw, small_prof, thumb_cfg,
                                                &thumb_packed);
    AiPhotoEngine::buildFastThumbnail256FromRaw(unpacked_ref, small_prof, thumb_cfg,
                                                &thumb_unpacked);
    CHECK(thumb_packed.valid() && thumb_packed.rgb == thumb_unpacked.rgb);

    CHECK(!packed_frame.raw.hasUnpackedRaw16());
    CHECK(unpacked_ref.hasUnpackedRaw16());
    {
        LinearIspPipeline cpu_isp;
        RgbImageU8 dummy_srgb;
        CHECK(!cpu_isp.process(packed_frame.raw, small_prof, thumb_cfg, nullptr, &dummy_srgb).ok());
        DngMetadata dng_meta{};
        CHECK(!writeDngFile("/tmp/mindone_should_not_exist.dng", packed_frame.raw, dng_meta).ok());
    }

    std::vector<const RawImage*> burst_packed = {&packed_frame.raw, &packed_frame.raw};
    CHECK(selectSharpestReferenceFrame(burst_packed) == 0U);
    CHECK(backend.stopStreaming().ok());
    backend.close();

    SensorRegistry reg;
    reg.registerProfile(small_prof);
    auto mock_drv2 = std::make_shared<MockMindOneKernelDriver>();
    auto backend2 = std::make_shared<V4l2CaptureBackend>(paths, mock_drv2);
    auto core = std::make_shared<CameraProviderCore>(reg, backend2);
    core->setWarmStandbyMs(0U);
    std::shared_ptr<CameraSessionCore> sess;
    CHECK(core->openSession("0", &sess).ok());

    std::vector<StreamConfig> photo_streams = {
        {1, 64, 48, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false},
        {2, 64, 48, StreamFormat::Blob, StreamUseCase::StillCapture, false, false},
        {3, 64, 48, StreamFormat::Raw16, StreamUseCase::StillCapture, false, false},
    };
    CHECK(sess->configureStreams(photo_streams).ok());
    for (uint32_t fn = 1; fn <= 6; ++fn) {
        CaptureRequest req;
        req.frame_number = fn;
        req.output_stream_ids = {1};
        CaptureResult res;
        CHECK(sess->processCaptureRequest(req, &res).ok());
        CHECK(res.outputs.size() == 1U && res.outputs[0].nv12.valid());
    }
    CHECK(sess->zslBufferedFrames() == 3U);

    CaptureRequest still_req;
    still_req.frame_number = 7;
    still_req.is_still_capture = true;
    still_req.enable_hdr_plus = true;
    still_req.hdr_burst_frames = 4;
    still_req.output_stream_ids = {1, 2, 3};
    CaptureResult still_res;
    CHECK(sess->processCaptureRequest(still_req, &still_res).ok());
    CHECK(still_res.used_hdr_plus_burst && still_res.hdr_frames_merged == 4U);
    bool got_jpeg = false;
    bool got_raw16 = false;
    for (const auto& out : still_res.outputs) {
        if (out.format == StreamFormat::Blob && out.jpeg_bytes.size() > 100U) {
            got_jpeg = true;
        }
        if (out.format == StreamFormat::Raw16 && out.raw_copy.pixels.size() == 64U * 48U) {
            got_raw16 = true;
        }
    }
    CHECK(got_jpeg && got_raw16);
    core->closeSession("0");

    SensorRegistry full_reg;
    full_reg.registerProfile(profile);
    auto mock_drv3 = std::make_shared<MockMindOneKernelDriver>();
    auto backend3 = std::make_shared<V4l2CaptureBackend>(paths, mock_drv3);
    auto core3 = std::make_shared<CameraProviderCore>(full_reg, backend3);
    core3->setWarmStandbyMs(0U);
    std::shared_ptr<CameraSessionCore> sess3;
    CHECK(core3->openSession("0", &sess3).ok());

    std::vector<StreamConfig> sq_video = {
        {1, 1080, 1240, StreamFormat::ImplementationDefined, StreamUseCase::Preview, false, false},
        {2, 1080, 1240, StreamFormat::ImplementationDefined, StreamUseCase::VideoRecord, false,
         false},
    };
    CHECK(sess3->configureStreams(sq_video).ok());
    CHECK(sess3->activeMode().id == 0U);
    CHECK(sess3->activeMode().width == 4096U && sess3->activeMode().height == 3072U);

    std::vector<StreamConfig> wide_video = {
        {1, 1920, 1080, StreamFormat::ImplementationDefined, StreamUseCase::Preview, false, false},
        {2, 1920, 1080, StreamFormat::ImplementationDefined, StreamUseCase::VideoRecord, false,
         false},
    };
    CHECK(sess3->configureStreams(wide_video).ok());
    CHECK(sess3->activeMode().id == 2U);
    CHECK(sess3->activeMode().width == 2048U && sess3->activeMode().height == 1152U);

    std::vector<StreamConfig> qhd_video = {
        {1, 1920, 1080, StreamFormat::ImplementationDefined, StreamUseCase::Preview, false, false},
        {2, 2560, 1440, StreamFormat::ImplementationDefined, StreamUseCase::VideoRecord, false,
         false},
    };
    CHECK(sess3->configureStreams(qhd_video).ok());
    CHECK(sess3->activeMode().id == 1U);
    CHECK(sess3->activeMode().width == 4096U && sess3->activeMode().height == 2304U);
    core3->closeSession("0");
}

void testV4l2ExpbufZeroCopyLeaseAndLifetime() {
    auto profile = createImx766MindOneProfile();
    SensorProfile small_prof = profile;
    for (auto& m : small_prof.modes) {
        m.width = 64;
        m.height = 48;
        m.is_quad_bayer = false;
        m.has_pdaf = false;
    }

    auto mock = std::make_shared<MockMindOneKernelDriver>();
    mock->enable_expbuf_ = true;

    V4l2DevicePaths paths;
    paths.buffer_count = 4;
    paths.memory_mode = V4l2MemoryMode::Mmap;
    paths.subscribe_frame_sync = false;
    paths.defer_raw10_unpack = true;

    {
        V4l2CaptureBackend backend(paths, mock);
        CHECK(backend.open(small_prof).ok());
        CHECK(backend.configureMode(small_prof.modes[0]).ok());
        CHECK(mock->expbuf_calls_ == 4U);
        CHECK(backend.startStreaming().ok());

        const uint32_t qbuf_before = mock->qbuf_calls_;
        CapturedFrame held{};
        {
            CapturedFrame f1{};
            CHECK(backend.dequeueFrame(&f1).ok());
            CHECK(f1.raw.valid());
            CHECK(f1.raw.hasBorrowedDmabuf());
            CHECK(f1.raw.packed_raw10.empty());
            CHECK(f1.raw.pixels.empty());
            CHECK(f1.raw.borrowed_dmabuf_fd >= 0);
            CHECK(f1.raw.borrowed_dmabuf_key != 0ULL);
            CHECK(f1.raw.samplePixel(0U, 0U) == 139U);
            CHECK(mock->qbuf_calls_ == qbuf_before);
        }
        CHECK(mock->qbuf_calls_ == qbuf_before + 1U);

        CHECK(backend.dequeueFrame(&held).ok());
        CHECK(held.raw.hasBorrowedDmabuf());
        CHECK(backend.stopStreaming().ok());
        backend.close();
        CHECK(mock->expbuf_close_calls_ == 4U);
        CHECK(mock->openFdCount() == 0U);
        held.raw.releaseBorrowed();
        CHECK(mock->qbuf_after_streamoff_calls_ == 0U);
    }

    {
        auto mock_sync = std::make_shared<MockMindOneKernelDriver>();
        mock_sync->enable_expbuf_ = true;
        V4l2CaptureBackend backend(paths, mock_sync);
        backend.setSkipCpuCacheInvalidate(true);
        CHECK(backend.open(small_prof).ok());
        CHECK(backend.configureMode(small_prof.modes[0]).ok());
        CHECK(backend.startStreaming().ok());

        CapturedFrame f1{};
        CHECK(backend.dequeueFrame(&f1).ok());
        CHECK(f1.raw.hasBorrowedDmabuf());
        CHECK(!f1.raw.borrowed_needs_cpu_sync);
        CHECK(mock_sync->dmabuf_sync_log_.empty());

        f1.raw.borrowed_needs_cpu_sync = true;
        f1.raw.borrowed_cpu_sync_fn = [mock_sync](int fd, bool start) {
            struct dma_buf_sync s{};
            s.flags = (start ? DMA_BUF_SYNC_START : DMA_BUF_SYNC_END) | DMA_BUF_SYNC_READ;
            (void)mock_sync->ioctl(fd, DMA_BUF_IOCTL_SYNC, &s);
        };

        StatsGrid sg = extractStatsGridFromRaw(f1.raw, 8, 6, &small_prof.default_lsc, true);
        CHECK(sg.valid());
        CHECK(mock_sync->dmabuf_sync_log_.size() == 2U);
        CHECK(mock_sync->dmabuf_sync_log_[0].first == f1.raw.borrowed_dmabuf_fd);
        CHECK(mock_sync->dmabuf_sync_log_[0].second == (DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ));
        CHECK(mock_sync->dmabuf_sync_log_[1].first == f1.raw.borrowed_dmabuf_fd);
        CHECK(mock_sync->dmabuf_sync_log_[1].second == (DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ));

        CHECK(ensureUnpackedRaw16(&f1.raw).ok());
        CHECK(mock_sync->dmabuf_sync_log_.size() == 4U);
        CHECK(mock_sync->dmabuf_sync_log_[2].second == (DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ));
        CHECK(mock_sync->dmabuf_sync_log_[3].second == (DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ));

        f1.raw.releaseBorrowed();
        CHECK(!f1.raw.borrowed_needs_cpu_sync);
        CHECK(backend.stopStreaming().ok());
        backend.close();
    }

    auto mock_sess = std::make_shared<MockMindOneKernelDriver>();
    mock_sess->enable_expbuf_ = true;
    SensorRegistry reg;
    reg.registerProfile(small_prof);
    auto backend_sess = std::make_shared<V4l2CaptureBackend>(paths, mock_sess);
    auto core = std::make_shared<CameraProviderCore>(reg, backend_sess);
    core->setWarmStandbyMs(0U);
    std::shared_ptr<CameraSessionCore> sess;
    CHECK(core->openSession("0", &sess).ok());

    std::vector<StreamConfig> vid_streams = {
        {1, 64, 48, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false},
        {2, 64, 48, StreamFormat::Ycbcr420888, StreamUseCase::VideoRecord, false, false, 30},
    };
    CHECK(sess->configureStreams(vid_streams).ok());
    CHECK(mock_sess->expbuf_calls_ == 4U);
    for (uint32_t fn = 1; fn <= 6; ++fn) {
        CaptureRequest req;
        req.frame_number = fn;
        req.output_stream_ids = {1, 2};
        CaptureResult res;
        CHECK(sess->processCaptureRequest(req, &res).ok());
        CHECK(res.outputs.size() == 2U);
    }
    CHECK(sess->zslBufferedFrames() == 0U);

    std::vector<StreamConfig> photo_streams = {
        {1, 64, 48, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false},
        {2, 64, 48, StreamFormat::Blob, StreamUseCase::StillCapture, false, false},
    };
    CHECK(sess->configureStreams(photo_streams).ok());
    for (uint32_t fn = 7; fn <= 12; ++fn) {
        CaptureRequest req;
        req.frame_number = fn;
        req.output_stream_ids = {1};
        CaptureResult res;
        CHECK(sess->processCaptureRequest(req, &res).ok());
    }
    CHECK(sess->zslBufferedFrames() == 3U);
    core->closeSession("0");
    CHECK(mock_sess->expbuf_close_calls_ == mock_sess->expbuf_calls_);
    CHECK(mock_sess->qbuf_after_streamoff_calls_ == 0U);
    CHECK(mock_sess->openFdCount() == 0U);

    V4l2DevicePaths zc_paths = paths;
    zc_paths.buffer_count = 8;
    auto mock_zsl = std::make_shared<MockMindOneKernelDriver>();
    mock_zsl->enable_expbuf_ = true;
    auto backend_zsl = std::make_shared<V4l2CaptureBackend>(zc_paths, mock_zsl);
    auto core_zsl = std::make_shared<CameraProviderCore>(reg, backend_zsl);
    core_zsl->setWarmStandbyMs(0U);
    std::shared_ptr<CameraSessionCore> sess_zsl;
    CHECK(core_zsl->openSession("0", &sess_zsl).ok());
    CHECK(sess_zsl->configureStreams(photo_streams).ok());
    CHECK(mock_zsl->expbuf_calls_ == 8U);
    for (uint32_t fn = 1; fn <= 12; ++fn) {
        CaptureRequest req;
        req.frame_number = fn;
        req.output_stream_ids = {1};
        CaptureResult res;
        CHECK(sess_zsl->processCaptureRequest(req, &res).ok());
        CHECK(res.outputs.size() == 1U && res.outputs[0].nv12.valid());
    }
    CHECK(sess_zsl->zslBufferedFrames() == 4U);
    CHECK(mock_zsl->dqbuf_calls_ == 12U);
    CHECK(mock_zsl->qbuf_calls_ == 16U);

    CaptureRequest burst_req;
    burst_req.frame_number = 13;
    burst_req.is_still_capture = true;
    burst_req.enable_hdr_plus = true;
    burst_req.hdr_burst_frames = 4;
    burst_req.output_stream_ids = {1, 2};
    CaptureResult burst_res;
    CHECK(sess_zsl->processCaptureRequest(burst_req, &burst_res).ok());
    CHECK(mock_zsl->dqbuf_calls_ == 13U);
    CHECK(burst_res.used_hdr_plus_burst && burst_res.hdr_frames_merged == 4U);
    bool got_zsl_jpeg = false;
    for (const auto& out : burst_res.outputs) {
        if (out.format == StreamFormat::Blob && out.jpeg_bytes.size() > 100U) {
            got_zsl_jpeg = true;
        }
    }
    CHECK(got_zsl_jpeg);
    core_zsl->closeSession("0");
    CHECK(mock_zsl->expbuf_close_calls_ == mock_zsl->expbuf_calls_);
    CHECK(mock_zsl->qbuf_after_streamoff_calls_ == 0U);
    CHECK(mock_zsl->openFdCount() == 0U);

    SensorProfile prof_12m = profile;
    for (auto& m : prof_12m.modes) {
        m.has_pdaf = false;
    }
    SensorRegistry full_reg_12m;
    full_reg_12m.registerProfile(prof_12m);
    auto mock_12m = std::make_shared<MockMindOneKernelDriver>();
    mock_12m->enable_expbuf_ = true;
    auto backend_12m = std::make_shared<V4l2CaptureBackend>(zc_paths, mock_12m);
    auto core_12m = std::make_shared<CameraProviderCore>(full_reg_12m, backend_12m);
    core_12m->setWarmStandbyMs(0U);
    std::shared_ptr<CameraSessionCore> sess_12m;
    CHECK(core_12m->openSession("0", &sess_12m).ok());
    std::vector<StreamConfig> photo_12m_streams = {
        {1, 128, 96, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false},
        {2, 4096, 3072, StreamFormat::Blob, StreamUseCase::StillCapture, false, false},
    };
    CHECK(sess_12m->configureStreams(photo_12m_streams).ok());
    CHECK(sess_12m->activeMode().id == 0U);
    CHECK(mock_12m->expbuf_calls_ == 7U);
    for (uint32_t fn = 1; fn <= 5; ++fn) {
        CaptureRequest req;
        req.frame_number = fn;
        req.output_stream_ids = {1};
        CaptureResult res;
        CHECK(sess_12m->processCaptureRequest(req, &res).ok());
        CHECK(res.outputs.size() == 1U && res.outputs[0].nv12.valid());
    }
    CHECK(sess_12m->zslBufferedFrames() == 4U);
    CHECK(mock_12m->dqbuf_calls_ == 5U);
    CHECK(mock_12m->qbuf_calls_ == 8U);
    core_12m->closeSession("0");
    CHECK(mock_12m->expbuf_close_calls_ == mock_12m->expbuf_calls_);
    CHECK(mock_12m->openFdCount() == 0U);

    SensorRegistry full_reg_snap;
    full_reg_snap.registerProfile(profile);
    auto mock_snap = std::make_shared<MockMindOneKernelDriver>();
    auto backend_snap = std::make_shared<V4l2CaptureBackend>(zc_paths, mock_snap);
    auto core_snap = std::make_shared<CameraProviderCore>(full_reg_snap, backend_snap);
    core_snap->setWarmStandbyMs(0U);
    std::shared_ptr<CameraSessionCore> sess_snap;
    CHECK(core_snap->openSession("0", &sess_snap).ok());
    sess_snap->setPreferNv12Preview(true);
    std::vector<StreamConfig> video_with_blob = {
        {1, 1920, 1080, StreamFormat::ImplementationDefined, StreamUseCase::Preview, false, false},
        {2, 1920, 1080, StreamFormat::ImplementationDefined, StreamUseCase::VideoRecord, false,
         false, 30},
        {3, 4096, 3072, StreamFormat::Blob, StreamUseCase::StillCapture, false, false},
    };
    CHECK(sess_snap->configureStreams(video_with_blob).ok());
    CHECK(sess_snap->activeMode().id == 1U);

    mindone::cam::gpu::DirectNv12DmabufTarget zc_t{};
    CHECK(!zc_t.valid());
    zc_t.key = (1ULL << 63U) | 7ULL;
    zc_t.dmabuf_fd = 3;
    zc_t.buf_size = 1920ULL * 1088ULL * 3ULL / 2ULL;
    zc_t.y_offset = 0U;
    zc_t.y_stride = 1920U;
    zc_t.uv_offset = 1920U * 1088U;
    zc_t.uv_stride = 1920U;
    CHECK(zc_t.valid());
    zc_t.uv_stride = 1984U;
    CHECK(!zc_t.valid());

    bool direct_target_probed = false;
    bool direct_sink_fallback_called = false;
    CaptureRequest fb_req;
    fb_req.frame_number = 1;
    fb_req.output_stream_ids = {1};
    fb_req.acquire_direct_nv12_target = [&](int32_t sid, uint32_t w, uint32_t h,
                                            CaptureRequest::DirectNv12OutputTarget* out_t,
                                            bool* fence_failed) -> bool {
        CHECK(sid == 1 && w == 1920U && h == 1080U);
        if (fence_failed) {
            *fence_failed = false;
        }
        direct_target_probed = true;
        out_t->key = (1ULL << 63U) | 9ULL;
        out_t->dmabuf_fd = 0;
        out_t->buf_size = 4096ULL * 1024ULL;
        out_t->y_offset = 0U;
        out_t->y_stride = 1920U;
        out_t->uv_offset = 1920U * 1088U;
        out_t->uv_stride = 1920U;
        return true;
    };
    fb_req.direct_yuv_sink = [&](int32_t sid, const uint8_t* sy, const uint8_t* suv, uint32_t pitch,
                                 uint32_t w, uint32_t h) -> bool {
        CHECK(sid == 1 && sy != nullptr && suv != nullptr && pitch >= w && w == 1920U &&
              h == 1080U);
        direct_sink_fallback_called = true;
        return true;
    };
    CaptureResult fb_res;
    CHECK(sess_snap->processCaptureRequest(fb_req, &fb_res).ok());
    CHECK(direct_target_probed && direct_sink_fallback_called);
    CHECK(fb_res.outputs.size() == 1U && fb_res.outputs[0].written_direct);

    bool sink_called_on_fence_fail = false;
    CaptureRequest ff_req;
    ff_req.frame_number = 2;
    ff_req.output_stream_ids = {1};
    ff_req.acquire_direct_nv12_target = [&](int32_t, uint32_t, uint32_t,
                                            CaptureRequest::DirectNv12OutputTarget*,
                                            bool* fence_failed) -> bool {
        if (fence_failed) {
            *fence_failed = true;
        }
        return false;
    };
    ff_req.direct_yuv_sink = [&](int32_t, const uint8_t*, const uint8_t*, uint32_t, uint32_t,
                                 uint32_t) -> bool {
        sink_called_on_fence_fail = true;
        return true;
    };
    CaptureResult ff_res;
    CHECK(sess_snap->processCaptureRequest(ff_req, &ff_res).ok());
    CHECK(!sink_called_on_fence_fail);
    CHECK(ff_res.outputs.size() == 1U && ff_res.outputs[0].written_direct);
    sess_snap->invalidateImportedDmabuf((1ULL << 63U) | 9ULL);
    core_snap->closeSession("0");
}

void testVideoOnlyBufferBudgetCacheHintAndShaders() {
    SensorProfile profile = createImx766MindOneProfile();
    auto mock_drv = std::make_shared<MockMindOneKernelDriver>();
    V4l2DevicePaths paths;
    paths.subscribe_frame_sync = false;
    auto backend = std::make_shared<V4l2CaptureBackend>(paths, mock_drv);
    CHECK(backend->open(profile).ok());

    SensorMode m12 = profile.modes[0];
    m12.width = 4096;
    m12.height = 3072;
    m12.is_quad_bayer = false;
    m12.has_pdaf = false;

    backend->setVideoOnlyBuffers(false);
    CHECK(backend->configureMode(m12).ok());
    CHECK(backend->negotiatedFormat().buffer_count == 7U);
    CHECK((mock_drv->last_video_reqbufs_flags_ & V4L2_MEMORY_FLAG_NON_COHERENT) != 0U);

    backend->setVideoOnlyBuffers(true);
    backend->setSkipCpuCacheInvalidate(true);
    mock_drv->qbuf_no_cache_inval_calls_ = 0U;
    mock_drv->qbuf_without_no_cache_inval_calls_ = 0U;
    CHECK(backend->configureMode(m12).ok());
    CHECK(backend->negotiatedFormat().buffer_count == 4U);
    CHECK((mock_drv->last_video_reqbufs_flags_ & V4L2_MEMORY_FLAG_NON_COHERENT) == 0U);
    CHECK(mock_drv->qbuf_no_cache_inval_calls_ == 4U);
    CHECK(mock_drv->qbuf_without_no_cache_inval_calls_ == 0U);

    CHECK(backend->startStreaming().ok());
    CapturedFrame f;
    CHECK(backend->dequeueFrame(&f).ok());
    f.raw.releaseBorrowed();
    CHECK(mock_drv->qbuf_no_cache_inval_calls_ == 5U);
    CHECK(mock_drv->qbuf_without_no_cache_inval_calls_ == 0U);
    CHECK(backend->stopStreaming().ok());

    backend->setSkipCpuCacheInvalidate(false);
    backend->setVideoOnlyBuffers(false);
    mock_drv->qbuf_no_cache_inval_calls_ = 0U;
    mock_drv->qbuf_without_no_cache_inval_calls_ = 0U;
    CHECK(backend->configureMode(m12).ok());
    CHECK((mock_drv->last_video_reqbufs_flags_ & V4L2_MEMORY_FLAG_NON_COHERENT) != 0U);
    CHECK(mock_drv->qbuf_no_cache_inval_calls_ == 0U);
    CHECK(mock_drv->qbuf_without_no_cache_inval_calls_ == 7U);
    CHECK(backend->startStreaming().ok());
    backend->setSkipCpuCacheInvalidate(true);
    CapturedFrame f_nc;
    CHECK(backend->dequeueFrame(&f_nc).ok());
    f_nc.raw.releaseBorrowed();
    CHECK(mock_drv->qbuf_no_cache_inval_calls_ == 0U);
    CHECK(mock_drv->qbuf_without_no_cache_inval_calls_ == 8U);
    backend->setSkipCpuCacheInvalidate(false);
    CHECK(backend->stopStreaming().ok());
    backend->close();

    auto mock_10 = std::make_shared<MockMindOneKernelDriver>();
    V4l2DevicePaths paths10;
    paths10.subscribe_frame_sync = false;
    paths10.buffer_count = 10U;
    auto backend10 = std::make_shared<V4l2CaptureBackend>(paths10, mock_10);
    CHECK(backend10->open(profile).ok());
    CHECK(backend10->configureMode(m12).ok());
    CHECK(backend10->negotiatedFormat().buffer_count == 10U);
    backend10->close();

    gpu::VulkanIspConfig vcfg;
    vcfg.force_cpu_fallback = true;
    vcfg.shader_search_dirs = {MINDONE_TEST_SHADER_DIR};
    vcfg.require_all_shaders = true;
    gpu::VulkanIspPipeline vk_pipe(vcfg);
    CHECK(vk_pipe.initialize().ok());
    const auto shaders = vk_pipe.loadedShaders();
    CHECK(shaders.size() == 9U);
    bool found_vid = false;
    bool found_scale = false;
    bool found_bokeh = false;
    for (const auto& sh : shaders) {
        CHECK(sh.valid());
        if (sh.name == "video_isp_eis") {
            found_vid = true;
        }
        if (sh.name == "nv12_scale_convert") {
            found_scale = true;
        }
        if (sh.name == "portrait_bokeh") {
            found_bokeh = true;
        }
    }
    CHECK(found_vid && found_scale && found_bokeh);
    vk_pipe.shutdown();
}

void testAsyncZslZeroCopyHandoffAndCacheHint() {
    SensorProfile profile = createImx766MindOneProfile();
    for (auto& m : profile.modes) {
        m.width = 64U;
        m.height = 48U;
        m.is_quad_bayer = false;
        m.has_pdaf = false;
    }
    SensorRegistry reg;
    reg.registerProfile(profile);
    auto mock_drv = std::make_shared<MockMindOneKernelDriver>();
    mock_drv->enable_expbuf_ = true;
    V4l2DevicePaths paths;
    paths.subscribe_frame_sync = false;
    paths.buffer_count = 10U;
    auto backend = std::make_shared<V4l2CaptureBackend>(paths, mock_drv);
    auto core = std::make_shared<CameraProviderCore>(reg, backend);
    core->setWarmStandbyMs(0U);

    std::shared_ptr<CameraSessionCore> sess;
    CHECK(core->openSession("0", &sess).ok());
    std::vector<StreamConfig> streams = {
        {1, 64, 48, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false},
        {2, 64, 48, StreamFormat::Blob, StreamUseCase::StillCapture, false, false},
    };
    CHECK(sess->configureStreams(streams).ok());

    std::mutex cb_mu;
    std::condition_variable cb_cv;
    uint32_t preview_done = 0U;
    bool still_done = false;
    size_t still_jpeg_bytes = 0U;
    AsyncCaptureSession async_sess(
        sess,
        [](const AsyncNotifyEvent&) {},
        [&](AsyncCaptureResultEvent ev) {
            std::lock_guard<std::mutex> lock(cb_mu);
            for (const auto& out : ev.core_result.outputs) {
                if (out.stream_id == 1) {
                    preview_done++;
                } else if (out.stream_id == 2) {
                    still_done = true;
                    still_jpeg_bytes = out.jpeg_bytes.size();
                }
            }
            cb_cv.notify_all();
        });

    for (uint32_t fn = 1; fn <= 4; ++fn) {
        AsyncCaptureJob job;
        job.request.frame_number = fn;
        job.request.af_mode = AfMode::Off;
        job.request.output_stream_ids = {1};
        job.buffers = {{1, static_cast<int64_t>(fn), -1}};
        CHECK(async_sess.submitRequest(std::move(job)).ok());
    }
    {
        AsyncCaptureJob still_job;
        still_job.request.frame_number = 5;
        still_job.request.af_mode = AfMode::Off;
        still_job.request.is_still_capture = true;
        still_job.request.output_stream_ids = {1, 2};
        still_job.buffers = {{1, 5, -1}, {2, 105, -1}};
        CHECK(async_sess.submitRequest(std::move(still_job)).ok());
    }
    for (uint32_t fn = 6; fn <= 9; ++fn) {
        AsyncCaptureJob job;
        job.request.frame_number = fn;
        job.request.af_mode = AfMode::Off;
        job.request.output_stream_ids = {1};
        job.buffers = {{1, static_cast<int64_t>(fn), -1}};
        CHECK(async_sess.submitRequest(std::move(job)).ok());
    }

    {
        std::unique_lock<std::mutex> lock(cb_mu);
        CHECK(cb_cv.wait_for(lock, std::chrono::seconds(10), [&]() {
            return still_done && preview_done >= 9U;
        }));
    }
    CHECK(still_jpeg_bytes > 100U);
    CHECK(mock_drv->qbuf_after_streamoff_calls_ == 0U);
    async_sess.close();
    sess.reset();
    core->closeSession("0");
    CHECK(mock_drv->expbuf_close_calls_ == mock_drv->expbuf_calls_);
    CHECK(mock_drv->openFdCount() == 0U);

    {
        ZslRingBuffer zsl(4);
        std::vector<uint8_t> dummy_buf(4096U, 0U);
        auto mat = std::make_shared<CapturedFrame>();
        mat->sequence = 1;
        zsl.push(mat);
        for (uint64_t k = 101ULL; k <= 103ULL; ++k) {
            auto bf = std::make_shared<CapturedFrame>();
            bf->sequence = k;
            bf->raw.borrowed_dmabuf_fd = static_cast<int>(k);
            bf->raw.borrowed_dmabuf_key = k;
            bf->raw.borrowed_dmabuf_size = dummy_buf.size();
            bf->raw.borrowed_mapped_ptr = dummy_buf.data();
            bf->raw.borrowed_lease = std::make_shared<int>(1);
            zsl.push(bf);
        }
        const auto all_keys = zsl.borrowedDmabufKeys(false);
        const auto excl_keys = zsl.borrowedDmabufKeys(true);
        CHECK(all_keys.size() == 3U && excl_keys.size() == 3U);
        CHECK(excl_keys[0] == 101ULL && excl_keys[1] == 102ULL && excl_keys[2] == 103ULL);

        auto bf4 = std::make_shared<CapturedFrame>();
        bf4->sequence = 104ULL;
        bf4->raw.borrowed_dmabuf_fd = 104;
        bf4->raw.borrowed_dmabuf_key = 104ULL;
        bf4->raw.borrowed_dmabuf_size = dummy_buf.size();
        bf4->raw.borrowed_mapped_ptr = dummy_buf.data();
        bf4->raw.borrowed_lease = std::make_shared<int>(1);
        zsl.push(bf4);
        const auto full_all = zsl.borrowedDmabufKeys(false);
        const auto full_excl = zsl.borrowedDmabufKeys(true);
        CHECK(full_all.size() == 4U && full_excl.size() == 3U);
        CHECK(full_excl[0] == 102ULL && full_excl[1] == 103ULL && full_excl[2] == 104ULL);
    }

    class GatedStillIsp : public IIspPipeline {
      public:
        Status process(const RawImage& raw, const SensorProfile& prof, const LinearIspConfig& cfg,
                       RgbImageF32* out_linear, RgbImageU8* out_srgb) override {
            {
                std::unique_lock<std::mutex> lk(mu);
                if (arm_gate) {
                    arm_gate = false;
                    in_isp = true;
                    cv.notify_all();
                    cv.wait(lk, [&]() { return release_gate; });
                    in_isp = false;
                }
            }
            return inner.process(raw, prof, cfg, out_linear, out_srgb);
        }
        void arm() {
            std::lock_guard<std::mutex> lk(mu);
            arm_gate = true;
            in_isp = false;
            release_gate = false;
        }
        bool waitEntered(int ms) {
            std::unique_lock<std::mutex> lk(mu);
            return cv.wait_for(lk, std::chrono::milliseconds(ms), [&]() { return in_isp; });
        }
        void release() {
            {
                std::lock_guard<std::mutex> lk(mu);
                release_gate = true;
            }
            cv.notify_all();
        }
        LinearIspPipeline inner;
        std::mutex mu;
        std::condition_variable cv;
        bool arm_gate = false;
        bool in_isp = false;
        bool release_gate = true;
    };

    {
        SensorProfile mres_prof = createImx766MindOneProfile();
        mres_prof.full_width = 128U;
        mres_prof.full_height = 96U;
        mres_prof.binned_width = 64U;
        mres_prof.binned_height = 48U;
        for (auto& m : mres_prof.modes) {
            if (m.is_quad_bayer) {
                m.width = 128U;
                m.height = 96U;
                m.crop = {0U, 0U, 128U, 96U};
            } else {
                m.width = 64U;
                m.height = 48U;
                m.crop = {0U, 0U, 128U, 96U};
            }
            m.has_pdaf = false;
        }
        SensorRegistry mreg;
        mreg.registerProfile(mres_prof);
        auto mdrv = std::make_shared<MockMindOneKernelDriver>();
        mdrv->enable_expbuf_ = true;
        V4l2DevicePaths mpaths;
        mpaths.subscribe_frame_sync = false;
        mpaths.buffer_count = 10U;
        auto mbk = std::make_shared<V4l2CaptureBackend>(mpaths, mdrv);
        auto mcore = std::make_shared<CameraProviderCore>(mreg, mbk);
        mcore->setWarmStandbyMs(0U);
        auto gated_isp = std::make_shared<GatedStillIsp>();
        mcore->setIspPipeline(gated_isp);

        std::shared_ptr<CameraSessionCore> msess;
        CHECK(mcore->openSession("0", &msess).ok());
        std::vector<StreamConfig> mstreams = {
            {1, 64, 48, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false},
            {2, 64, 48, StreamFormat::Blob, StreamUseCase::StillCapture, false, false},
            {3, 128, 96, StreamFormat::Blob, StreamUseCase::StillCapture, true, false},
        };
        CHECK(msess->configureStreams(mstreams).ok());

        std::mutex mcb_mu;
        std::condition_variable mcb_cv;
        bool still12_done = false;
        bool still50_done = false;
        size_t still50_bytes = 0U;
        AsyncCaptureSession masync(
            msess,
            [](const AsyncNotifyEvent&) {},
            [&](AsyncCaptureResultEvent ev) {
                std::lock_guard<std::mutex> lock(mcb_mu);
                for (const auto& out : ev.core_result.outputs) {
                    if (out.stream_id == 2 && out.jpeg_bytes.size() > 100U) {
                        still12_done = true;
                    } else if (out.stream_id == 3) {
                        still50_done = true;
                        still50_bytes = out.jpeg_bytes.size();
                    }
                }
                mcb_cv.notify_all();
            });

        for (uint32_t fn = 1; fn <= 3; ++fn) {
            AsyncCaptureJob job;
            job.request.frame_number = fn;
            job.request.af_mode = AfMode::Off;
            job.request.output_stream_ids = {1};
            job.buffers = {{1, static_cast<int64_t>(fn), -1}};
            CHECK(masync.submitRequest(std::move(job)).ok());
        }
        gated_isp->arm();
        {
            AsyncCaptureJob s12;
            s12.request.frame_number = 4;
            s12.request.af_mode = AfMode::Off;
            s12.request.is_still_capture = true;
            s12.request.output_stream_ids = {1, 2};
            s12.buffers = {{1, 4, -1}, {2, 104, -1}};
            CHECK(masync.submitRequest(std::move(s12)).ok());
        }
        CHECK(gated_isp->waitEntered(5000));

        {
            AsyncCaptureJob s50;
            s50.request.frame_number = 5;
            s50.request.af_mode = AfMode::Off;
            s50.request.is_still_capture = true;
            s50.request.request_max_resolution = true;
            s50.request.output_stream_ids = {3};
            s50.buffers = {{3, 105, -1}};
            CHECK(masync.submitRequest(std::move(s50)).ok());
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        CHECK(!mdrv->saw_video_streamoff_);
        gated_isp->release();
        {
            std::unique_lock<std::mutex> lock(mcb_mu);
            CHECK(mcb_cv.wait_for(lock, std::chrono::seconds(10), [&]() {
                return still12_done && still50_done;
            }));
        }
        CHECK(still50_bytes > 100U);
        CHECK(mdrv->qbuf_after_streamoff_calls_ == 0U);

        gated_isp->arm();
        {
            AsyncCaptureJob s12_leave;
            s12_leave.request.frame_number = 6;
            s12_leave.request.af_mode = AfMode::Off;
            s12_leave.request.is_still_capture = true;
            s12_leave.request.output_stream_ids = {1, 2};
            s12_leave.buffers = {{1, 6, -1}, {2, 106, -1}};
            CHECK(masync.submitRequest(std::move(s12_leave)).ok());
        }
        CHECK(gated_isp->waitEntered(5000));

        std::atomic<bool> close_done{false};
        std::thread close_th([&]() {
            mcore->closeSession("0");
            close_done.store(true, std::memory_order_release);
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        CHECK(!close_done.load(std::memory_order_acquire));
        CHECK(mdrv->activeMmapCount() > 0U);
        gated_isp->release();
        close_th.join();
        CHECK(close_done.load(std::memory_order_acquire));
        CHECK(mdrv->qbuf_after_streamoff_calls_ == 0U);

        masync.close();
        msess.reset();
        mcore->flushWarmStandby();
        CHECK(mdrv->expbuf_close_calls_ == mdrv->expbuf_calls_);
        CHECK(mdrv->openFdCount() == 0U);
        CHECK(mdrv->activeMmapCount() == 0U);
    }
}

void testCrosGrallocNv12Probe() {
    auto makeHandle = [](int num_fds, uint32_t num_planes, uint32_t w, uint32_t h, uint32_t fmt,
                         uint64_t mod, uint32_t y_stride, uint32_t uv_stride, uint32_t y_off,
                         uint32_t uv_off, uint64_t res_sz, uint64_t tot_sz, uint32_t magic) {
        std::array<int, kCrosGrallocHandleWords> data{};
        data.fill(0);
        for (int i = 0; i < kCrosGrallocMaxFds; ++i) {
            data[i] = (i < num_fds) ? (10 + i) : -1;
        }
        data[kCrosGrallocStridesWord + 0] = static_cast<int>(y_stride);
        data[kCrosGrallocStridesWord + 1] = static_cast<int>(uv_stride);
        data[kCrosGrallocOffsetsWord + 0] = static_cast<int>(y_off);
        data[kCrosGrallocOffsetsWord + 1] = static_cast<int>(uv_off);
        data[kCrosGrallocWidthWord] = static_cast<int>(w);
        data[kCrosGrallocHeightWord] = static_cast<int>(h);
        data[kCrosGrallocFormatWord] = static_cast<int>(fmt);
        data[kCrosGrallocModifierLoWord] = static_cast<int>(mod & 0xFFFFFFFFULL);
        data[kCrosGrallocModifierHiWord] = static_cast<int>((mod >> 32U) & 0xFFFFFFFFULL);
        data[kCrosGrallocMagicWord] = static_cast<int>(magic);
        data[kCrosGrallocNumPlanesWord] = static_cast<int>(num_planes);
        data[kCrosGrallocReservedSizeLoWord] = static_cast<int>(res_sz & 0xFFFFFFFFULL);
        data[kCrosGrallocReservedSizeHiWord] = static_cast<int>((res_sz >> 32U) & 0xFFFFFFFFULL);
        data[kCrosGrallocTotalSizeLoWord] = static_cast<int>(tot_sz & 0xFFFFFFFFULL);
        data[kCrosGrallocTotalSizeHiWord] = static_cast<int>((tot_sz >> 32U) & 0xFFFFFFFFULL);
        return data;
    };

    const uint32_t w = 1920U;
    const uint32_t h = 1080U;
    const uint32_t y_stride = 1920U;
    const uint32_t uv_off = y_stride * h;
    const uint64_t buf_sz = static_cast<uint64_t>(y_stride) * h * 3ULL / 2ULL;

    auto h3 = makeHandle(3, 2U, w, h, kDrmFormatNv12, 0ULL, y_stride, y_stride, 0U, uv_off, 4096ULL,
                         buf_sz + 4096ULL, kCrosGrallocMagic);
    CHECK(effectiveNv12PlaneFdCount(h3.data(), 3, kCrosGrallocHandleWords - 3) == 2);
    uint32_t yo = 1U, ys = 0U, uvo = 0U, uvs = 0U;
    CHECK(tryParseCrosGrallocNv12Layout(h3.data(), 3, kCrosGrallocHandleWords - 3, w, h, buf_sz,
                                        &yo, &ys, &uvo, &uvs));
    CHECK(yo == 0U && ys == y_stride && uvo == uv_off && uvs == y_stride);

    auto h2 = makeHandle(2, 2U, w, h, kDrmFormatNv12, 0ULL, y_stride, y_stride, 0U, uv_off, 0ULL,
                         buf_sz, kCrosGrallocMagic);
    CHECK(effectiveNv12PlaneFdCount(h2.data(), 2, kCrosGrallocHandleWords - 2) == 2);
    CHECK(tryParseCrosGrallocNv12Layout(h2.data(), 2, kCrosGrallocHandleWords - 2, w, h, buf_sz,
                                        &yo, &ys, &uvo, &uvs));

    auto h_afbc = makeHandle(3, 2U, w, h, kDrmFormatNv12, 0x0800000000000001ULL, y_stride, y_stride,
                             0U, uv_off, 4096ULL, buf_sz + 4096ULL, kCrosGrallocMagic);
    CHECK(!tryParseCrosGrallocNv12Layout(h_afbc.data(), 3, kCrosGrallocHandleWords - 3, w, h,
                                         buf_sz, &yo, &ys, &uvo, &uvs));

    auto h_yv12 = makeHandle(4, 3U, w, h, 0x32315659U, 0ULL, y_stride, y_stride, 0U, uv_off, 4096ULL,
                             buf_sz + 4096ULL, kCrosGrallocMagic);
    CHECK(effectiveNv12PlaneFdCount(h_yv12.data(), 4, kCrosGrallocHandleWords - 4) == 3);
    CHECK(!tryParseCrosGrallocNv12Layout(h_yv12.data(), 4, kCrosGrallocHandleWords - 4, w, h,
                                         buf_sz, &yo, &ys, &uvo, &uvs));

    auto h_bad_magic = makeHandle(3, 2U, w, h, kDrmFormatNv12, 0ULL, y_stride, y_stride, 0U, uv_off,
                                  4096ULL, buf_sz + 4096ULL, 0x12345678U);
    CHECK(effectiveNv12PlaneFdCount(h_bad_magic.data(), 3, kCrosGrallocHandleWords - 3) == 3);
    CHECK(!tryParseCrosGrallocNv12Layout(h_bad_magic.data(), 3, kCrosGrallocHandleWords - 3, w, h,
                                         buf_sz, &yo, &ys, &uvo, &uvs));

    CHECK(!tryParseCrosGrallocNv12Layout(h3.data(), 3, kCrosGrallocHandleWords - 3, w, h,
                                         buf_sz - 4096ULL, &yo, &ys, &uvo, &uvs));
}

void testVulkanStillAndHdrFlushAbort() {
    SensorProfile profile = createImx766MindOneProfile();
    gpu::VulkanIspConfig vcfg;
    vcfg.force_cpu_fallback = true;
    vcfg.shader_search_dirs = {MINDONE_TEST_SHADER_DIR};
    gpu::VulkanIspPipeline vk_pipe(vcfg);
    CHECK(vk_pipe.initialize().ok());

    RawImage raw;
    raw.width = 64U;
    raw.height = 64U;
    raw.bit_depth = 10U;
    raw.cfa = CfaPattern::Rggb;
    raw.black_level = {64.0f, 64.0f, 64.0f, 64.0f};
    raw.white_level = 1023.0f;
    raw.pixels.assign(64U * 64U, 256U);

    LinearIspConfig icfg;
    RgbImageU8 srgb;
    std::atomic<bool> abort_flag{true};
    Status pst = vk_pipe.processWithAbort(raw, profile, icfg, nullptr, &srgb, &abort_flag);
    CHECK(!pst.ok() && pst.code == ErrorCode::InvalidState);

    std::vector<const RawImage*> burst{&raw, &raw};
    BurstAlignConfig bcfg;
    BurstMergeResult mres;
    Status mst = vk_pipe.mergeHdrPlusBurstRaw(burst, profile, bcfg, &mres, nullptr, &abort_flag);
    CHECK(!mst.ok() && mst.code == ErrorCode::InvalidState);

    Status hst = vk_pipe.processHdrPlusBurst(burst, profile, bcfg, icfg, nullptr, &srgb, nullptr,
                                             &abort_flag);
    CHECK(!hst.ok() && hst.code == ErrorCode::InvalidState);
    vk_pipe.shutdown();
}

void testWarmFlipThreeASeedAndAsyncAiPrewarm() {
    SensorProfile profile = createImx766MindOneProfile();
    for (auto& m : profile.modes) {
        m.width = 64;
        m.height = 48;
        m.is_quad_bayer = false;
        m.has_pdaf = false;
    }
    SensorRegistry reg;
    reg.registerProfile(profile);

    class WarmSeedTransport : public IV4l2Transport {
      public:
        Status openDevices(const V4l2DevicePaths&) override { return Status::Ok(); }
        Status negotiateFormat(const SensorMode& mode, V4l2NegotiatedFormat* out_fmt) override {
            *out_fmt = V4l2CaptureBackend::computeFormatForMode(mode);
            return Status::Ok();
        }
        Status setStreaming(bool) override { return Status::Ok(); }
        Status enterWarmStandby() override {
            warm_ = true;
            return Status::Ok();
        }
        Status resumeFromWarmStandby(const V4l2DevicePaths&) override {
            warm_ = false;
            return Status::Ok();
        }
        bool isWarmStandby() const override { return warm_; }
        Status applyExposure(const SensorMode&, uint64_t exp_ns, float gain, uint64_t) override {
            last_exp_ns = exp_ns;
            last_gain = gain;
            return Status::Ok();
        }
        Status pullFrame(const SensorProfile& prof, const SensorMode& mode, uint64_t seq,
                         CapturedFrame* out_frame) override {
            out_frame->sequence = seq;
            out_frame->sof_boottime_ns = 3000000000ULL + seq * 33333333ULL;
            out_frame->mode_id = mode.id;
            out_frame->vcm_code = 250U;
            out_frame->exposure_ns = last_exp_ns;
            out_frame->analog_gain = last_gain;
            out_frame->raw.width = 64;
            out_frame->raw.height = 48;
            out_frame->raw.bit_depth = 10;
            out_frame->raw.cfa = prof.cfa;
            out_frame->raw.black_level = prof.black_level;
            out_frame->raw.white_level = prof.white_level;
            out_frame->raw.pixels.resize(64U * 48U);
            for (uint32_t y = 0; y < 48U; ++y) {
                for (uint32_t x = 0; x < 64U; ++x) {
                    const uint8_t ch = cfaChannelAt(prof.cfa, x, y);
                    const float lin = (ch == 0U) ? 0.25f : (ch == 3U ? 0.08f : 0.22f);
                    const float dn = prof.black_level[ch] + lin * (prof.white_level - prof.black_level[ch]);
                    out_frame->raw.pixels[static_cast<size_t>(y) * 64U + x] =
                        static_cast<uint16_t>(std::clamp(std::lround(dn), 0L, 1023L));
                }
            }
            return Status::Ok();
        }
        void closeDevices() override { warm_ = false; }

        bool warm_ = false;
        uint64_t last_exp_ns = 20000000ULL;
        float last_gain = 3.0f;
    };

    auto tr = std::make_shared<WarmSeedTransport>();
    auto backend = std::make_shared<V4l2CaptureBackend>(V4l2DevicePaths{}, tr);
    auto core = std::make_shared<CameraProviderCore>(reg, backend);
    core->setWarmStandbyMs(5000U);

    std::thread prewarm_th([core]() { core->prewarmAiEngine(); });

    std::vector<StreamConfig> streams = {
        {1, 64, 48, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false},
    };
    std::shared_ptr<CameraSessionCore> s0;
    CHECK(core->openSession("0", &s0).ok());
    CHECK(s0->configureStreams(streams).ok());
    CaptureRequest req;
    req.af_mode = AfMode::Off;
    req.output_stream_ids = {1};
    CaptureResult res0;
    for (uint32_t f = 1; f <= 6; ++f) {
        req.frame_number = f;
        CHECK(s0->processCaptureRequest(req, &res0).ok());
    }
    const float warm_wb_b = res0.three_a.wb_gains[2];
    const uint64_t warm_exp = res0.three_a.target_exposure_ns;
    CHECK(warm_wb_b > 2.2f);

    tr->last_exp_ns = 10000000ULL;
    tr->last_gain = 1.0f;
    core->closeSession("0");
    s0.reset();
    CHECK(core->isWarmStandby());

    std::shared_ptr<CameraSessionCore> s1;
    CHECK(core->openSession("1", &s1).ok());
    CHECK(s1->configureStreams(streams).ok());
    CHECK(tr->last_exp_ns == warm_exp);
    CaptureResult res1;
    req.frame_number = 1;
    CHECK(s1->processCaptureRequest(req, &res1).ok());
    CHECK(std::fabs(res1.three_a.wb_gains[2] - warm_wb_b) < 0.25f);
    CHECK(res1.three_a.awb_state == AwbState::Converged);

    prewarm_th.join();
    CHECK(core->aiEngine() != nullptr);
    CHECK(s1->aiEngine() == core->aiEngine());

    core->closeSession("1");
    s1.reset();
    core->flushWarmStandby();

    std::shared_ptr<CameraSessionCore> s2;
    CHECK(core->openSession("0", &s2).ok());
    CHECK(s2->aiEngine() == core->aiEngine());
    CHECK(!s2->warmThreeASeed().valid);
    core->closeSession("0");
    s2.reset();
    core->flushWarmStandby();
}

void testDailyUsabilitySessionOisAccelZslBurstAndPrewarm() {
    auto profile = createImx766MindOneProfile();
    SensorProfile small_prof = profile;
    for (auto& m : small_prof.modes) {
        m.width = 64;
        m.height = 48;
        m.is_quad_bayer = false;
        m.has_pdaf = false;
    }

    {
        auto mock_io = std::make_shared<MockHfImuIo>();
        HfImuPoller poller("/dev/hf_manager", mock_io);
        poller.setEnableAccelerometer(true);
        CHECK(poller.isAccelerometerEnabled());
        uint32_t gyro_cb = 0U;
        CHECK(poller.startPolling(50U, [&](const ImuGyroSample&) { ++gyro_cb; }).ok());
        HfManagerEvent aev{};
        aev.timestamp = 2000000000ULL;
        aev.sensor_type = kHfSensorTypeAccelerometer;
        aev.action = kHfEventActionData;
        aev.word[0] = 0;
        aev.word[1] = 0;
        aev.word[2] = 9810;
        mock_io->pushEvent(aev);
        for (int i = 0; i < 60 && !poller.latestAccelMps2(nullptr); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        Vec3f acc{};
        CHECK(poller.latestAccelMps2(&acc));
        CHECK(std::fabs(acc.z - 9.81f) < 0.05f);
        CHECK(poller.deliveredSamples() == 0U);
        CHECK(gyro_cb == 0U);
        poller.stopPolling();
        bool saw_accel_enable = false;
        {
            std::lock_guard<std::mutex> lock(mock_io->mu_);
            for (const auto& cmd : mock_io->cmds_) {
                if (cmd.sensor_type == kHfSensorTypeAccelerometer &&
                    (cmd.action_bits & 0x0FU) == kHfActionEnable) {
                    saw_accel_enable = true;
                }
            }
        }
        CHECK(saw_accel_enable);
    }

    {
        const std::filesystem::path ois_dir =
            std::filesystem::temp_directory_path() /
            ("mindone_ois_daily_" + std::to_string(static_cast<long>(::getpid())));
        std::error_code ec;
        std::filesystem::remove_all(ois_dir, ec);
        std::filesystem::create_directories(ois_dir, ec);
        writeFile(ois_dir / "mode", "off\n");
        writeFile(ois_dir / "status", "powered=1 ready=1 chip_id=0x5a30 active=ois err=0\n");

        SensorRegistry reg;
        reg.registerProfile(small_prof);
        auto mock_drv = std::make_shared<MockMindOneKernelDriver>();
        mock_drv->enable_expbuf_ = true;
        V4l2DevicePaths paths;
        paths.buffer_count = 6U;
        paths.memory_mode = V4l2MemoryMode::Mmap;
        paths.subscribe_frame_sync = false;
        paths.defer_raw10_unpack = true;
        auto backend = std::make_shared<V4l2CaptureBackend>(paths, mock_drv);
        auto ois = std::make_shared<OisController>(ois_dir.string());
        auto core = std::make_shared<CameraProviderCore>(reg, backend);
        core->setWarmStandbyMs(0U);
        core->setOisDriver(ois);
        core->prewarmDefaultLook();

        std::shared_ptr<CameraSessionCore> sess;
        CHECK(core->openSession("0", &sess).ok());
        std::vector<StreamConfig> photo_streams = {
            {1, 64, 48, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false},
            {2, 64, 48, StreamFormat::Blob, StreamUseCase::StillCapture, false, false},
        };
        CHECK(sess->configureStreams(photo_streams).ok());
        CHECK(mock_drv->expbuf_calls_ == 6U);

        for (uint32_t fn = 1; fn <= 6; ++fn) {
            CaptureRequest req;
            req.frame_number = fn;
            req.af_mode = AfMode::Auto;
            req.af_trigger = (fn == 3U);
            req.output_stream_ids = {1};
            CaptureResult res;
            CHECK(sess->processCaptureRequest(req, &res).ok());
            if (fn == 3U) {
                std::string om;
                CHECK(ois->readModeString(&om).ok() && om == "ois");
            }
        }
        CHECK(sess->zslBufferedFrames() == 3U);

        CHECK(backend->applyExposure(10000000ULL, 3.5f, 0ULL).ok());
        CaptureRequest mid_still;
        mid_still.frame_number = 7;
        mid_still.is_still_capture = true;
        mid_still.output_stream_ids = {1, 2};
        CaptureResult mid_res;
        CHECK(sess->processCaptureRequest(mid_still, &mid_res).ok());
        CHECK(!mid_res.used_hdr_plus_burst);

        CHECK(backend->applyExposure(20000000ULL, 5.0f, 0ULL).ok());
        const uint32_t dq_before = mock_drv->dqbuf_calls_;
        CaptureRequest hi_still;
        hi_still.frame_number = 8;
        hi_still.is_still_capture = true;
        hi_still.output_stream_ids = {1, 2};
        CaptureResult hi_res;
        CHECK(sess->processCaptureRequest(hi_still, &hi_res).ok());
        CHECK(hi_res.used_hdr_plus_burst);
        CHECK(hi_res.hdr_frames_merged <= 4U && hi_res.hdr_frames_merged >= 2U);
        CHECK(mock_drv->dqbuf_calls_ == dq_before + 1U);

        core->closeSession("0");
        sess.reset();
        std::string om_closed;
        CHECK(ois->readModeString(&om_closed).ok() && om_closed == "off");
        CHECK(mock_drv->expbuf_close_calls_ == mock_drv->expbuf_calls_);
        CHECK(mock_drv->openFdCount() == 0U);
        std::filesystem::remove_all(ois_dir, ec);
    }

    {
        class LateLookHandoffTransport : public IV4l2Transport {
          public:
            Status openDevices(const V4l2DevicePaths&) override {
                if (provider && !injected) {
                    injected = true;
                    LookPreset late_look;
                    late_look.name = "late_prewarm";
                    late_look.saturation = 1.12f;
                    provider->setDefaultLookPreset(late_look);
                }
                return Status::Ok();
            }
            Status negotiateFormat(const SensorMode& mode, V4l2NegotiatedFormat* out_fmt) override {
                *out_fmt = V4l2CaptureBackend::computeFormatForMode(mode);
                return Status::Ok();
            }
            Status setStreaming(bool) override { return Status::Ok(); }
            Status pullFrame(const SensorProfile& prof, const SensorMode& mode, uint64_t seq,
                             CapturedFrame* out_frame) override {
                out_frame->sequence = seq;
                out_frame->sof_boottime_ns = 3000000000ULL + seq * 33333333ULL;
                out_frame->mode_id = mode.id;
                out_frame->vcm_code = 250U;
                out_frame->exposure_ns = 10000000ULL;
                out_frame->analog_gain = 1.0f;
                out_frame->raw.width = 64U;
                out_frame->raw.height = 48U;
                out_frame->raw.bit_depth = 10U;
                out_frame->raw.cfa = prof.cfa;
                out_frame->raw.black_level = prof.black_level;
                out_frame->raw.white_level = prof.white_level;
                out_frame->raw.pixels.assign(64U * 48U, 300U);
                return Status::Ok();
            }
            void closeDevices() override {}
            CameraProviderCore* provider = nullptr;
            bool injected = false;
        };

        SensorRegistry reg;
        reg.registerProfile(small_prof);
        auto tr = std::make_shared<LateLookHandoffTransport>();
        auto bk = std::make_shared<V4l2CaptureBackend>(V4l2DevicePaths{}, tr);
        auto core = std::make_shared<CameraProviderCore>(reg, bk);
        core->setWarmStandbyMs(0U);
        tr->provider = core.get();
        std::shared_ptr<CameraSessionCore> sess;
        CHECK(core->openSession("0", &sess).ok());
        CHECK(tr->injected);
        CHECK(sess->hasDefaultLookPreset());
        core->closeSession("0");
        sess.reset();
    }

    {
        class FlickerHysteresisTransport : public IV4l2Transport {
          public:
            Status openDevices(const V4l2DevicePaths&) override { return Status::Ok(); }
            Status negotiateFormat(const SensorMode& mode, V4l2NegotiatedFormat* out_fmt) override {
                *out_fmt = V4l2CaptureBackend::computeFormatForMode(mode);
                return Status::Ok();
            }
            Status setStreaming(bool) override { return Status::Ok(); }
            Status pullFrame(const SensorProfile& prof, const SensorMode& mode, uint64_t seq,
                             CapturedFrame* out_frame) override {
                out_frame->sequence = seq;
                out_frame->sof_boottime_ns = 4000000000ULL + seq * 33333333ULL;
                out_frame->mode_id = mode.id;
                out_frame->vcm_code = 250U;
                out_frame->exposure_ns = 4000000ULL;
                out_frame->analog_gain = 1.0f;
                out_frame->raw.width = 128U;
                out_frame->raw.height = 128U;
                out_frame->raw.bit_depth = 10U;
                out_frame->raw.cfa = prof.cfa;
                out_frame->raw.black_level = prof.black_level;
                out_frame->raw.white_level = prof.white_level;
                out_frame->raw.pixels.resize(128U * 128U);
                constexpr double kReadoutS = 0.032;
                constexpr double kTwoPi = 6.28318530717958647692;
                for (uint32_t y = 0; y < 128U; ++y) {
                    const double t = (static_cast<double>(y) / 127.0) * kReadoutS;
                    const double mod =
                        (mains_hz > 0.0) ? (1.0 + 0.16 * std::sin(kTwoPi * (2.0 * mains_hz) * t))
                                         : 1.0;
                    const uint16_t dn = static_cast<uint16_t>(
                        std::clamp(std::lround(64.0 + 0.30 * mod * (1023.0 - 64.0)), 64L, 1023L));
                    for (uint32_t x = 0; x < 128U; ++x) {
                        out_frame->raw.pixels[static_cast<size_t>(y) * 128U + x] = dn;
                    }
                }
                return Status::Ok();
            }
            void closeDevices() override {}
            double mains_hz = 0.0;
        };

        SensorProfile flicker_prof = profile;
        for (auto& m : flicker_prof.modes) {
            m.width = 128U;
            m.height = 128U;
            m.readout_time_ns = 32000000ULL;
            m.is_quad_bayer = false;
            m.has_pdaf = false;
        }
        SensorRegistry reg;
        reg.registerProfile(flicker_prof);
        auto tr = std::make_shared<FlickerHysteresisTransport>();
        auto bk = std::make_shared<V4l2CaptureBackend>(V4l2DevicePaths{}, tr);
        auto core = std::make_shared<CameraProviderCore>(reg, bk);
        core->setWarmStandbyMs(5000U);

        std::shared_ptr<CameraSessionCore> s0;
        CHECK(core->openSession("0", &s0).ok());
        std::vector<StreamConfig> streams = {
            {1, 128, 128, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false},
        };
        CHECK(s0->configureStreams(streams).ok());

        CaptureRequest req;
        req.af_mode = AfMode::Off;
        req.android_antibanding_mode = 3;
        req.antiflicker_hz = 50U;
        req.output_stream_ids = {1};
        CaptureResult res;

        tr->mains_hz = 60.0;
        req.frame_number = 1;
        CHECK(s0->processCaptureRequest(req, &res).ok());
        CHECK(res.three_a.active_antiflicker_hz == 50U);

        tr->mains_hz = 0.0;
        for (uint32_t fn = 2; fn <= 6; ++fn) {
            req.frame_number = fn;
            CHECK(s0->processCaptureRequest(req, &res).ok());
            CHECK(res.three_a.active_antiflicker_hz == 50U);
        }

        tr->mains_hz = 60.0;
        for (uint32_t fn = 7; fn <= 9; ++fn) {
            req.frame_number = fn;
            CHECK(s0->processCaptureRequest(req, &res).ok());
        }
        CHECK(res.three_a.active_antiflicker_hz == 60U);
        CHECK(s0->warmThreeASeed().active_antiflicker_hz == 60U);

        core->closeSession("0");
        s0.reset();
        CHECK(core->isWarmStandby());

        tr->mains_hz = 0.0;
        std::shared_ptr<CameraSessionCore> s1;
        CHECK(core->openSession("1", &s1).ok());
        CHECK(s1->configureStreams(streams).ok());
        req.frame_number = 1;
        CHECK(s1->processCaptureRequest(req, &res).ok());
        CHECK(res.three_a.active_antiflicker_hz == 60U);

        core->closeSession("1");
        s1.reset();
        core->flushWarmStandby();
    }
}

}

int main() {
    testV4l2MediaController12MpAnd50MpMmap();
    testV4l2EepromReadAndBoundaryChecks();
    testV4l2DmaBufZeroCopyAndFlushRestart();
    testV4l2PollErrorsAndRecovery();
    testOisControllerModesStatusAndTelemetry();
    testHfImuPollerAndHybridVideoEis();
    testEndToEndProviderFlipOisMultistreamHdrPlusEis();
    testV4l2AuditRegressions();
    testOfflineTorchAndAsyncProviderCallbacks();
    testAsyncSessionNonBlockingFlushErrorsAndFences();
    testAsyncStillWorkerNonBlockingPreviewAndFlush();
    testPdafStreamonRollbackRetryAndTimestampMatch();
    testFastFlipWarmStandbySkipsReopenAndReinit();
    testWarmStandbyHardPowerOffAfterIdleTimeout();
    testWarmStandbyDestructorAndTorchFlush();
    testDeferredPackedRaw10AndSquareVideoMode();
    testV4l2ExpbufZeroCopyLeaseAndLifetime();
    testVideoOnlyBufferBudgetCacheHintAndShaders();
    testAsyncZslZeroCopyHandoffAndCacheHint();
    testCrosGrallocNv12Probe();
    testVulkanStillAndHdrFlushAbort();
    testWarmFlipThreeASeedAndAsyncAiPrewarm();
    testDailyUsabilitySessionOisAccelZslBurstAndPrewarm();
    std::cout << "test_v4l2_and_provider: ALL PASSED (" << g_checks << " checks)\n";
    return 0;
}
