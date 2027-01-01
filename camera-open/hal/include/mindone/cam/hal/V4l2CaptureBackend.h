/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "Interfaces.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>

#if defined(__linux__)
#include <linux/dma-buf.h>
#include <linux/media.h>
#include <linux/v4l2-controls.h>
#include <linux/v4l2-mediabus.h>
#include <linux/v4l2-subdev.h>
#include <linux/videodev2.h>
#else

#ifndef MEDIA_ENT_F_BASE
#define MEDIA_ENT_F_BASE 0x00000000U
#define MEDIA_ENT_F_OLD_BASE 0x00010000U
#define MEDIA_ENT_F_OLD_SUBDEV_BASE 0x00020000U
#define MEDIA_ENT_F_IO_V4L (MEDIA_ENT_F_OLD_BASE + 1U)
#define MEDIA_ENT_F_CAM_SENSOR (MEDIA_ENT_F_OLD_SUBDEV_BASE + 1U)
#define MEDIA_ENT_F_FLASH (MEDIA_ENT_F_OLD_SUBDEV_BASE + 2U)
#define MEDIA_ENT_F_LENS (MEDIA_ENT_F_OLD_SUBDEV_BASE + 3U)
#define MEDIA_ENT_F_VID_IF_BRIDGE (MEDIA_ENT_F_BASE + 0x5002U)
#define MEDIA_ENT_ID_FLAG_NEXT (1U << 31U)
#define MEDIA_PAD_FL_SINK (1U << 0U)
#define MEDIA_PAD_FL_SOURCE (1U << 1U)
#define MEDIA_LNK_FL_ENABLED (1U << 0U)
#define MEDIA_LNK_FL_IMMUTABLE (1U << 1U)
#define MEDIA_LNK_FL_DYNAMIC (1U << 2U)
#endif

struct media_device_info {
    char driver[16];
    char model[32];
    char serial[40];
    char bus_info[32];
    uint32_t media_version;
    uint32_t hw_revision;
    uint32_t driver_version;
    uint32_t reserved[31];
};

struct media_entity_desc {
    uint32_t id;
    char name[32];
    uint32_t type;
    uint32_t revision;
    uint32_t flags;
    uint32_t group_id;
    uint16_t pads;
    uint16_t links;
    uint32_t reserved[4];
    union {
        struct {
            uint32_t major;
            uint32_t minor;
        } dev;
        uint8_t raw[184];
    };
};

struct media_pad_desc {
    uint32_t entity;
    uint16_t index;
    uint32_t flags;
    uint32_t reserved[2];
};

struct media_link_desc {
    struct media_pad_desc source;
    struct media_pad_desc sink;
    uint32_t flags;
    uint32_t reserved[2];
};

struct media_links_enum {
    uint32_t entity;
    struct media_pad_desc* pads;
    struct media_link_desc* links;
    uint32_t reserved[4];
};

#define MEDIA_IOC_DEVICE_INFO _IOWR('|', 0x00, struct media_device_info)
#define MEDIA_IOC_ENUM_ENTITIES _IOWR('|', 0x01, struct media_entity_desc)
#define MEDIA_IOC_ENUM_LINKS _IOWR('|', 0x02, struct media_links_enum)
#define MEDIA_IOC_SETUP_LINK _IOWR('|', 0x03, struct media_link_desc)

#define v4l2_fourcc(a, b, c, d)                                                                 \
    ((static_cast<uint32_t>(static_cast<uint8_t>(a))) |                                         \
     (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 8U) |                                   \
     (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 16U) |                                  \
     (static_cast<uint32_t>(static_cast<uint8_t>(d)) << 24U))

#define V4L2_PIX_FMT_SRGGB10P v4l2_fourcc('p', 'R', 'A', 'A')
#define V4L2_PIX_FMT_SRGGB10 v4l2_fourcc('R', 'G', '1', '0')

#define MEDIA_BUS_FMT_FIXED 0x0001U
#define MEDIA_BUS_FMT_SBGGR10_1X10 0x3007U
#define MEDIA_BUS_FMT_SGRBG10_1X10 0x300aU
#define MEDIA_BUS_FMT_SGBRG10_1X10 0x300eU
#define MEDIA_BUS_FMT_SRGGB10_1X10 0x300fU

#define V4L2_BUF_TYPE_VIDEO_CAPTURE 1U
#define V4L2_BUF_TYPE_META_CAPTURE 13U
#define V4L2_MEMORY_MMAP 1U
#define V4L2_MEMORY_DMABUF 4U
#define V4L2_FIELD_NONE 1U
#define V4L2_COLORSPACE_RAW 11U
#define V4L2_QUANTIZATION_FULL_RANGE 1U
#define V4L2_XFER_FUNC_NONE 5U
#define V4L2_YCBCR_ENC_DEFAULT 0U
#define V4L2_BUF_FLAG_ERROR 0x00000040U
#define V4L2_BUF_FLAG_NO_CACHE_INVALIDATE 0x00000800U
#define V4L2_BUF_FLAG_NO_CACHE_CLEAN 0x00001000U
#define V4L2_BUF_FLAG_TIMESTAMP_MASK 0x0000e000U
#define V4L2_BUF_FLAG_TIMESTAMP_UNKNOWN 0x00000000U
#define V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC 0x00002000U
#define V4L2_BUF_FLAG_TIMESTAMP_COPY 0x00004000U
#define V4L2_MEMORY_FLAG_NON_COHERENT (1U << 0U)

struct dma_buf_sync {
    uint64_t flags;
};

#define DMA_BUF_SYNC_READ (1ULL << 0U)
#define DMA_BUF_SYNC_WRITE (2ULL << 0U)
#define DMA_BUF_SYNC_RW (DMA_BUF_SYNC_READ | DMA_BUF_SYNC_WRITE)
#define DMA_BUF_SYNC_START (0ULL << 2U)
#define DMA_BUF_SYNC_END (1ULL << 2U)
#define DMA_BUF_BASE 'b'
#define DMA_BUF_IOCTL_SYNC _IOW(DMA_BUF_BASE, 0, struct dma_buf_sync)

#define V4L2_SUBDEV_FORMAT_TRY 0U
#define V4L2_SUBDEV_FORMAT_ACTIVE 1U
#define V4L2_SEL_TGT_CROP 0x0000U
#define V4L2_SEL_TGT_CROP_DEFAULT 0x0001U
#define V4L2_SEL_TGT_CROP_BOUNDS 0x0002U
#define V4L2_SEL_TGT_NATIVE_SIZE 0x0003U

#define V4L2_CTRL_CLASS_USER 0x00980000U
#define V4L2_CTRL_CLASS_CAMERA 0x009a0000U
#define V4L2_CTRL_CLASS_FLASH 0x009c0000U
#define V4L2_CTRL_CLASS_IMAGE_SOURCE 0x009e0000U
#define V4L2_CID_BASE (V4L2_CTRL_CLASS_USER | 0x900U)
#define V4L2_CID_CAMERA_CLASS_BASE (V4L2_CTRL_CLASS_CAMERA | 0x900U)
#define V4L2_CID_FLASH_CLASS_BASE (V4L2_CTRL_CLASS_FLASH | 0x900U)
#define V4L2_CID_IMAGE_SOURCE_CLASS_BASE (V4L2_CTRL_CLASS_IMAGE_SOURCE | 0x900U)
#define V4L2_CID_EXPOSURE (V4L2_CID_BASE + 17U)
#define V4L2_CID_HFLIP (V4L2_CID_BASE + 20U)
#define V4L2_CID_VFLIP (V4L2_CID_BASE + 21U)
#define V4L2_CID_FOCUS_ABSOLUTE (V4L2_CID_CAMERA_CLASS_BASE + 10U)
#define V4L2_CID_FLASH_LED_MODE (V4L2_CID_FLASH_CLASS_BASE + 1U)
#define V4L2_CID_FLASH_STROBE_SOURCE (V4L2_CID_FLASH_CLASS_BASE + 2U)
#define V4L2_CID_FLASH_STROBE (V4L2_CID_FLASH_CLASS_BASE + 3U)
#define V4L2_CID_FLASH_STROBE_STOP (V4L2_CID_FLASH_CLASS_BASE + 4U)
#define V4L2_CID_FLASH_TIMEOUT (V4L2_CID_FLASH_CLASS_BASE + 6U)
#define V4L2_CID_VBLANK (V4L2_CID_IMAGE_SOURCE_CLASS_BASE + 1U)
#define V4L2_CID_HBLANK (V4L2_CID_IMAGE_SOURCE_CLASS_BASE + 2U)
#define V4L2_CID_ANALOGUE_GAIN (V4L2_CID_IMAGE_SOURCE_CLASS_BASE + 3U)
#define V4L2_CTRL_WHICH_CUR_VAL 0U

#define V4L2_FLASH_LED_MODE_NONE 0
#define V4L2_FLASH_LED_MODE_FLASH 1
#define V4L2_FLASH_LED_MODE_TORCH 2
#define V4L2_FLASH_STROBE_SOURCE_SOFTWARE 0
#define V4L2_FLASH_STROBE_SOURCE_EXTERNAL 1

#define V4L2_EVENT_FRAME_SYNC 4U

struct v4l2_rect {
    int32_t left;
    int32_t top;
    uint32_t width;
    uint32_t height;
};

struct v4l2_fract {
    uint32_t numerator;
    uint32_t denominator;
};

struct v4l2_mbus_framefmt {
    uint32_t width;
    uint32_t height;
    uint32_t code;
    uint32_t field;
    uint32_t colorspace;
    uint16_t ycbcr_enc;
    uint16_t quantization;
    uint16_t xfer_func;
    uint16_t flags;
    uint16_t reserved[10];
};

struct v4l2_subdev_format {
    uint32_t which;
    uint32_t pad;
    struct v4l2_mbus_framefmt format;
    uint32_t stream;
    uint32_t reserved[7];
};

struct v4l2_subdev_selection {
    uint32_t which;
    uint32_t pad;
    uint32_t target;
    uint32_t flags;
    struct v4l2_rect r;
    uint32_t stream;
    uint32_t reserved[7];
};

struct v4l2_subdev_frame_interval {
    uint32_t pad;
    struct v4l2_fract interval;
    uint32_t stream;
    uint32_t which;
    uint32_t reserved[7];
};

struct v4l2_pix_format {
    uint32_t width;
    uint32_t height;
    uint32_t pixelformat;
    uint32_t field;
    uint32_t bytesperline;
    uint32_t sizeimage;
    uint32_t colorspace;
    uint32_t priv;
    uint32_t flags;
    uint32_t ycbcr_enc;
    uint32_t quantization;
    uint32_t xfer_func;
};

struct v4l2_meta_format {
    uint32_t dataformat;
    uint32_t buffersize;
};

struct v4l2_format {
    uint32_t type;
    union {
        struct v4l2_pix_format pix;
        struct v4l2_meta_format meta;
        uint8_t raw_data[200];
    } fmt;
};

struct v4l2_requestbuffers {
    uint32_t count;
    uint32_t type;
    uint32_t memory;
    uint32_t capabilities;
    uint8_t flags;
    uint8_t reserved[3];
};

struct v4l2_timecode {
    uint32_t type;
    uint32_t flags;
    uint8_t frames;
    uint8_t seconds;
    uint8_t minutes;
    uint8_t hours;
    uint8_t userbits[4];
};

struct v4l2_buffer {
    uint32_t index;
    uint32_t type;
    uint32_t bytesused;
    uint32_t flags;
    uint32_t field;
    struct timeval timestamp;
    struct v4l2_timecode timecode;
    uint32_t sequence;
    uint32_t memory;
    union {
        uint32_t offset;
        unsigned long userptr;
        int32_t fd;
    } m;
    uint32_t length;
    uint32_t reserved2;
    int32_t request_fd;
};

struct v4l2_ext_control {
    uint32_t id;
    uint32_t size;
    uint32_t reserved2[1];
    union {
        int32_t value;
        int64_t value64;
        void* ptr;
    };
};

struct v4l2_ext_controls {
    uint32_t which;
    uint32_t count;
    uint32_t error_idx;
    int32_t request_fd;
    uint32_t reserved[1];
    struct v4l2_ext_control* controls;
};

struct v4l2_event_frame_sync {
    uint32_t frame_sequence;
};

struct v4l2_event {
    uint32_t type;
    union {
        struct v4l2_event_frame_sync frame_sync;
        uint8_t data[64];
    } u;
    uint32_t pending;
    uint32_t sequence;
    struct timespec timestamp;
    uint32_t id;
    uint32_t reserved[8];
};

struct v4l2_event_subscription {
    uint32_t type;
    uint32_t id;
    uint32_t flags;
    uint32_t reserved[5];
};

struct v4l2_exportbuffer {
    uint32_t type;
    uint32_t index;
    uint32_t plane;
    uint32_t flags;
    int32_t fd;
    uint32_t reserved[11];
};

#define VIDIOC_G_FMT _IOWR('V', 4, struct v4l2_format)
#define VIDIOC_S_FMT _IOWR('V', 5, struct v4l2_format)
#define VIDIOC_REQBUFS _IOWR('V', 8, struct v4l2_requestbuffers)
#define VIDIOC_QUERYBUF _IOWR('V', 9, struct v4l2_buffer)
#define VIDIOC_QBUF _IOWR('V', 15, struct v4l2_buffer)
#define VIDIOC_EXPBUF _IOWR('V', 16, struct v4l2_exportbuffer)
#define VIDIOC_DQBUF _IOWR('V', 17, struct v4l2_buffer)
#define VIDIOC_STREAMON _IOW('V', 18, int)
#define VIDIOC_STREAMOFF _IOW('V', 19, int)
#define VIDIOC_G_EXT_CTRLS _IOWR('V', 71, struct v4l2_ext_controls)
#define VIDIOC_S_EXT_CTRLS _IOWR('V', 72, struct v4l2_ext_controls)
#define VIDIOC_DQEVENT _IOR('V', 89, struct v4l2_event)
#define VIDIOC_SUBSCRIBE_EVENT _IOW('V', 90, struct v4l2_event_subscription)
#define VIDIOC_UNSUBSCRIBE_EVENT _IOW('V', 91, struct v4l2_event_subscription)

#define VIDIOC_SUBDEV_G_FMT _IOWR('V', 4, struct v4l2_subdev_format)
#define VIDIOC_SUBDEV_S_FMT _IOWR('V', 5, struct v4l2_subdev_format)
#define VIDIOC_SUBDEV_G_FRAME_INTERVAL _IOWR('V', 21, struct v4l2_subdev_frame_interval)
#define VIDIOC_SUBDEV_S_FRAME_INTERVAL _IOWR('V', 22, struct v4l2_subdev_frame_interval)
#define VIDIOC_SUBDEV_G_SELECTION _IOWR('V', 61, struct v4l2_subdev_selection)
#define VIDIOC_SUBDEV_S_SELECTION _IOWR('V', 62, struct v4l2_subdev_selection)

#endif

#ifndef V4L2_META_FMT_MTK_PDAF
#define V4L2_META_FMT_MTK_PDAF 0x4644504DU
#endif

namespace mindone::cam::hal {

enum class V4l2MemoryMode : uint8_t {
    Mmap = 0,
    DmaBuf = 1,
};

struct V4l2DmaBufSlot {
    int dmabuf_fd = -1;
    void* mapped_ptr = nullptr;
    size_t length = 0;
};

struct V4l2ExportedDmabuf {
    uint64_t key = 0ULL;
    int dmabuf_fd = -1;
    size_t buf_size = 0U;
    size_t req_bytes = 0U;
};

struct V4l2DevicePaths {
    std::string media_dev = "/dev/media0";
    std::string raw_video_dev = "/dev/video0";
    std::string pdaf_meta_dev = "/dev/video1";
    std::string raw_full_dev = "/dev/video2";
    std::string sensor_subdev = "/dev/v4l-subdev0";
    std::string vcm_subdev = "/dev/v4l-subdev1";
    std::string seninf_subdev = "/dev/v4l-subdev2";
    std::string flash_subdev = "/dev/v4l-subdev3";
    std::string eeprom_sysfs_path =
        "/sys/devices/platform/soc/11eb1000.i2c/i2c-4/4-0010/eeprom";
    V4l2MemoryMode memory_mode = V4l2MemoryMode::Mmap;
    uint32_t buffer_count = 8;
    int poll_timeout_ms = 2000;
    bool subscribe_frame_sync = true;
    bool defer_raw10_unpack = false;
    uint8_t exposure_pipeline_lag_frames = 0;
    std::vector<V4l2DmaBufSlot> dmabuf_slots;
};

struct V4l2NegotiatedFormat {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t bytes_per_line = 0;
    uint32_t image_size = 0;
    uint32_t fourcc = 0;
    uint32_t mbus_code = 0;
    uint32_t buffer_count = 0;
    V4l2MemoryMode memory_mode = V4l2MemoryMode::Mmap;
    bool uses_cam_a_bypass = false;
    bool pdaf_enabled = false;
};

struct V4l2MediaTopology {
    std::string media_model;
    uint32_t sensor_entity_id = 0;
    uint32_t seninf_entity_id = 0;
    uint32_t raw_entity_id = 0;
    uint32_t pdaf_entity_id = 0;
    uint32_t cama_entity_id = 0;
    uint32_t vcm_entity_id = 0;
    uint32_t flash_entity_id = 0;
    std::string sensor_dev_node;
    std::string seninf_dev_node;
    std::string raw_dev_node;
    std::string pdaf_dev_node;
    std::string cama_dev_node;
    std::string vcm_dev_node;
    std::string flash_dev_node;
    bool link_raw_enabled = false;
    bool link_pdaf_enabled = false;
    bool link_cama_enabled = false;
};

class V4l2FdOps {
  public:
    virtual ~V4l2FdOps() = default;
    virtual int open(const char* path, int flags) = 0;
    virtual int close(int fd) = 0;
    virtual int ioctl(int fd, unsigned long request, void* arg) = 0;
    virtual int poll(struct pollfd* fds, unsigned long nfds, int timeout_ms) = 0;
    virtual void* mmap(void* addr, size_t length, int prot, int flags, int fd, off_t offset) = 0;
    virtual int munmap(void* addr, size_t length) = 0;
    virtual int lastErrno() const = 0;
    virtual std::string resolveDevNode(uint32_t major, uint32_t minor) const = 0;
    virtual int64_t boottimeMinusMonotonicNs() const { return 0LL; }
};

std::shared_ptr<V4l2FdOps> createPosixV4l2FdOps();

class IV4l2Transport {
  public:
    virtual ~IV4l2Transport() = default;
    virtual Status openDevices(const V4l2DevicePaths& paths) = 0;
    virtual Status negotiateFormat(const SensorMode& mode, V4l2NegotiatedFormat* out_fmt) = 0;
    virtual Status setStreaming(bool enable) = 0;
    virtual Status pullFrame(const SensorProfile& profile, const SensorMode& mode, uint64_t seq,
                             CapturedFrame* out_frame) = 0;
    virtual void closeDevices() = 0;
    virtual Status enterWarmStandby() { return setStreaming(false); }
    virtual Status resumeFromWarmStandby(const V4l2DevicePaths&) { return Status::Ok(); }
    virtual bool isWarmStandby() const { return false; }

    virtual Status applyExposure(const SensorMode&, uint64_t, float, uint64_t) {
        return Status::Ok();
    }
    virtual Status moveVcm(uint16_t) { return Status::Ok(); }
    virtual Status setTorch(bool) { return Status::Ok(); }
    virtual Status setTorchOffline(const V4l2DevicePaths&, bool enable) { return setTorch(enable); }
    virtual Status armStrobe(uint32_t) { return Status::Ok(); }
    virtual Status setFlips(bool, bool) { return Status::Ok(); }
    virtual uint32_t activeMbusCode() const { return 0U; }
    virtual Status setDmaBufSlots(std::vector<V4l2DmaBufSlot>) { return Status::Ok(); }
    virtual void setPdafRoi(const std::array<float, 4>&) {}
    virtual void setVideoOnlyBuffers(bool) {}
    virtual void setSkipCpuCacheInvalidate(bool) {}
    virtual V4l2MediaTopology topology() const { return {}; }
    virtual uint32_t lastFrameSyncSequence() const { return 0; }
    virtual std::vector<V4l2ExportedDmabuf> exportedVideoDmabufs() const { return {}; }
};

class V4l2CaptureBackend : public ICaptureBackend,
                           public ISensorDriver,
                           public IActuatorDriver,
                           public IFlashDriver {
  public:
    explicit V4l2CaptureBackend(V4l2DevicePaths paths = {},
                                std::shared_ptr<IV4l2Transport> transport = nullptr);
    V4l2CaptureBackend(V4l2DevicePaths paths, std::shared_ptr<V4l2FdOps> fd_ops);
    ~V4l2CaptureBackend() override;

    Status open(const SensorProfile& profile) override;
    Status configureMode(const SensorMode& mode) override;
    Status startStreaming() override;
    Status stopStreaming() override;
    Status dequeueFrame(CapturedFrame* out_frame) override;
    void close() override;
    Status enterWarmStandby();
    void closeNow();
    bool isWarmStandby() const {
        std::lock_guard<std::mutex> lk(mu_);
        return warm_standby_;
    }
    uint64_t warmReopenCount() const {
        std::lock_guard<std::mutex> lk(mu_);
        return warm_reopen_count_;
    }
    bool isStreaming() const override {
        std::lock_guard<std::mutex> lk(mu_);
        return streaming_;
    }

    const SensorProfile& profile() const override { return profile_; }
    Status setMode(uint32_t mode_id, bool fast_switch) override;
    Status applyExposure(uint64_t exposure_ns, float analog_gain,
                         uint64_t frame_duration_ns) override;
    Status readTemperatureC(float* out_temp_c) override;

    Status moveTo(uint16_t code) override;
    uint16_t currentCode() const override {
        std::lock_guard<std::mutex> lk(mu_);
        return current_vcm_code_;
    }
    uint64_t lastMoveBoottimeNs() const override {
        std::lock_guard<std::mutex> lk(mu_);
        return last_vcm_move_ns_;
    }

    Status setTorch(bool enable) override;
    Status armStrobe(uint32_t duration_ms) override;

    Status setFlipOrientation(bool hflip, bool vflip);
    Status setDmaBufSlots(std::vector<V4l2DmaBufSlot> slots);
    void setPdafRoi(const std::array<float, 4>& roi_norm);
    void setVideoOnlyBuffers(bool video_only);
    void setSkipCpuCacheInvalidate(bool skip_inval);
    void updateProfile(const SensorProfile& profile);
    Status readEeprom(uint32_t offset, uint32_t length, std::vector<uint8_t>* out) const;

    static void decodePdafMetaBuffer(const uint8_t* data, size_t bytes, uint32_t width_bytes,
                                     uint32_t height_lines,
                                     const std::array<float, 4>& af_roi_norm,
                                     PdafRoiSamples* out_pdaf,
                                     float dcc_coeff = 18.0f);

    const V4l2NegotiatedFormat& negotiatedFormat() const { return negotiated_; }
    uint32_t requestedBufferCount() const {
        std::lock_guard<std::mutex> lk(mu_);
        return paths_.buffer_count;
    }
    V4l2MediaTopology mediaTopology() const;
    uint32_t lastFrameSyncSequence() const;
    std::vector<V4l2ExportedDmabuf> exportedVideoDmabufs() const;
    static V4l2NegotiatedFormat computeFormatForMode(const SensorMode& mode);
    static uint32_t mbusCodeForCfa(CfaPattern cfa);
    static CfaPattern cfaForMbusCode(uint32_t mbus_code, CfaPattern fallback = CfaPattern::Rggb);
    static uint64_t monotonicToBoottimeNs(uint64_t timestamp_ns, uint32_t v4l2_buf_flags,
                                          int64_t boottime_minus_monotonic_ns);
    static std::shared_ptr<IV4l2Transport> createMediaControllerTransport(
        std::shared_ptr<V4l2FdOps> fd_ops = nullptr);

  private:
    Status configureModeLocked(const SensorMode& mode);
    Status stopStreamingLocked();

    mutable std::mutex mu_;
    V4l2DevicePaths paths_;
    std::shared_ptr<IV4l2Transport> transport_;
    SensorProfile profile_;
    SensorMode active_mode_;
    V4l2NegotiatedFormat negotiated_;
    bool opened_ = false;
    bool configured_ = false;
    bool streaming_ = false;
    bool warm_standby_ = false;
    uint64_t warm_reopen_count_ = 0;
    uint64_t seq_ = 0;
    uint16_t current_vcm_code_ = 240;
    uint64_t last_vcm_move_ns_ = 0;
    struct PendingExposure {
        uint64_t apply_at_seq = 0;
        uint64_t exposure_ns = 10000000ULL;
        float analog_gain = 1.0f;
    };
    uint64_t last_exposure_ns_ = 10000000ULL;
    float last_analog_gain_ = 1.0f;
    std::deque<PendingExposure> pending_exposures_;
};

}
