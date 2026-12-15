/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/hal/V4l2CaptureBackend.h"
#include "mindone/cam/RawUnpacker.h"

#include <algorithm>
#include <cstring>

#if defined(__linux__)
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace mindone::cam::hal {

namespace {

constexpr uint32_t kFourccSrggb10p = 0x41415270U;

#if defined(__linux__)
class LinuxV4l2Transport : public IV4l2Transport {
  public:
    ~LinuxV4l2Transport() override { closeDevices(); }

    Status openDevices(const V4l2DevicePaths& paths) override {
        closeDevices();
        paths_ = paths;
        video_fd_ = ::open(paths.raw_video_dev.c_str(), O_RDWR | O_NONBLOCK);
        if (video_fd_ < 0) {
            return Status::Error(ErrorCode::IoError,
                                 "failed opening V4L2 video device: " + paths.raw_video_dev);
        }
        full_video_fd_ = ::open(paths.raw_full_dev.c_str(), O_RDWR | O_NONBLOCK);
        pdaf_fd_ = ::open(paths.pdaf_meta_dev.c_str(), O_RDWR | O_NONBLOCK);
        active_fd_ = video_fd_;
        return Status::Ok();
    }

    Status negotiateFormat(const SensorMode& mode, V4l2NegotiatedFormat* out_fmt) override {
        if (video_fd_ < 0 || !out_fmt) {
            return Status::Error(ErrorCode::InvalidState, "V4L2 video fd not open");
        }
        releaseBuffers();
        V4l2NegotiatedFormat expected = V4l2CaptureBackend::computeFormatForMode(mode);
        if (expected.uses_cam_a_bypass) {
            if (full_video_fd_ < 0) {
                return Status::Error(ErrorCode::NotFound,
                                     "CAM_A 50MP V4L2 node unavailable: " + paths_.raw_full_dev);
            }
            active_fd_ = full_video_fd_;
        } else {
            active_fd_ = video_fd_;
        }

        struct v4l2_format fmt{};
        fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        fmt.fmt.pix.width = expected.width;
        fmt.fmt.pix.height = expected.height;
        fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_SRGGB10P;
        fmt.fmt.pix.bytesperline = expected.bytes_per_line;
        fmt.fmt.pix.sizeimage = expected.image_size;
        fmt.fmt.pix.field = V4L2_FIELD_NONE;
        if (::ioctl(active_fd_, VIDIOC_S_FMT, &fmt) < 0) {
            return Status::Error(ErrorCode::HardwareError, "VIDIOC_S_FMT failed on V4L2 video node");
        }
        expected.width = fmt.fmt.pix.width;
        expected.height = fmt.fmt.pix.height;
        expected.bytes_per_line = fmt.fmt.pix.bytesperline;
        expected.image_size = fmt.fmt.pix.sizeimage;
        expected.fourcc = fmt.fmt.pix.pixelformat;

        struct v4l2_requestbuffers req{};
        req.count = 4;
        req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        req.memory = V4L2_MEMORY_MMAP;
        if (::ioctl(active_fd_, VIDIOC_REQBUFS, &req) < 0 || req.count == 0) {
            return Status::Error(ErrorCode::HardwareError, "VIDIOC_REQBUFS failed");
        }
        mapped_bufs_.resize(req.count);
        for (uint32_t i = 0; i < req.count; ++i) {
            struct v4l2_buffer qbuf{};
            qbuf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            qbuf.memory = V4L2_MEMORY_MMAP;
            qbuf.index = i;
            if (::ioctl(active_fd_, VIDIOC_QUERYBUF, &qbuf) < 0) {
                releaseBuffers();
                return Status::Error(ErrorCode::HardwareError, "VIDIOC_QUERYBUF failed");
            }
            void* ptr = ::mmap(nullptr, qbuf.length, PROT_READ | PROT_WRITE, MAP_SHARED,
                               active_fd_, static_cast<off_t>(qbuf.m.offset));
            if (ptr == MAP_FAILED) {
                releaseBuffers();
                return Status::Error(ErrorCode::IoError, "mmap failed on V4L2 buffer");
            }
            mapped_bufs_[i] = {ptr, qbuf.length};
            if (::ioctl(active_fd_, VIDIOC_QBUF, &qbuf) < 0) {
                releaseBuffers();
                return Status::Error(ErrorCode::HardwareError, "initial VIDIOC_QBUF failed");
            }
        }

        *out_fmt = expected;
        negotiated_ = expected;
        return Status::Ok();
    }

    Status setStreaming(bool enable) override {
        if (active_fd_ < 0) {
            return Status::Error(ErrorCode::InvalidState, "V4L2 video fd not open");
        }
        enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        unsigned long req = enable ? VIDIOC_STREAMON : VIDIOC_STREAMOFF;
        if (::ioctl(active_fd_, req, &type) < 0) {
            return Status::Error(ErrorCode::HardwareError,
                                 enable ? "VIDIOC_STREAMON failed" : "VIDIOC_STREAMOFF failed");
        }
        if (!enable) {
            releaseBuffers();
        }
        return Status::Ok();
    }

    Status pullFrame(const SensorProfile& profile, const SensorMode& mode,
                     uint64_t seq, CapturedFrame* out_frame) override {
        if (active_fd_ < 0 || !out_frame || mapped_bufs_.empty()) {
            return Status::Error(ErrorCode::InvalidState, "V4L2 video fd not ready");
        }
        struct pollfd pfd{};
        pfd.fd = active_fd_;
        pfd.events = POLLIN;
        int prc = ::poll(&pfd, 1, 2000);
        if (prc <= 0) {
            return Status::Error(ErrorCode::IoError, "V4L2 poll timed out waiting for frame");
        }

        struct v4l2_buffer buf{};
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        if (::ioctl(active_fd_, VIDIOC_DQBUF, &buf) < 0) {
            return Status::Error(ErrorCode::IoError, "VIDIOC_DQBUF failed");
        }
        if (buf.index >= mapped_bufs_.size() || !mapped_bufs_[buf.index].addr) {
            (void)::ioctl(active_fd_, VIDIOC_QBUF, &buf);
            return Status::Error(ErrorCode::HardwareError, "invalid V4L2 buffer index");
        }

        const auto& mb = mapped_bufs_[buf.index];
        size_t payload = buf.bytesused > 0 ? std::min<size_t>(buf.bytesused, mb.len) : mb.len;
        Status ust = unpackMipiRaw10(static_cast<const uint8_t*>(mb.addr), payload,
                                     negotiated_.width, negotiated_.height,
                                     negotiated_.bytes_per_line, &out_frame->raw.pixels);
        (void)::ioctl(active_fd_, VIDIOC_QBUF, &buf);
        if (!ust.ok()) {
            return ust;
        }

        out_frame->sequence = seq;
        out_frame->sof_boottime_ns =
            static_cast<uint64_t>(buf.timestamp.tv_sec) * 1000000000ULL +
            static_cast<uint64_t>(buf.timestamp.tv_usec) * 1000ULL;
        out_frame->mode_id = mode.id;
        out_frame->raw.width = negotiated_.width;
        out_frame->raw.height = negotiated_.height;
        out_frame->raw.bit_depth = mode.bit_depth;
        out_frame->raw.cfa = mode.cfa;
        out_frame->raw.is_quad_bayer = mode.is_quad_bayer;
        out_frame->raw.black_level = profile.black_level;
        out_frame->raw.white_level = profile.white_level;
        return Status::Ok();
    }

    void closeDevices() override {
        releaseBuffers();
        auto closeFd = [](int& fd) {
            if (fd >= 0) {
                ::close(fd);
                fd = -1;
            }
        };
        closeFd(pdaf_fd_);
        closeFd(full_video_fd_);
        closeFd(video_fd_);
        active_fd_ = -1;
    }

  private:
    struct MappedBuf {
        void* addr = nullptr;
        size_t len = 0;
    };

    void releaseBuffers() {
        for (auto& b : mapped_bufs_) {
            if (b.addr && b.len > 0) {
                ::munmap(b.addr, b.len);
            }
        }
        mapped_bufs_.clear();
        if (active_fd_ >= 0) {
            struct v4l2_requestbuffers req{};
            req.count = 0;
            req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            req.memory = V4L2_MEMORY_MMAP;
            (void)::ioctl(active_fd_, VIDIOC_REQBUFS, &req);
        }
    }

    V4l2DevicePaths paths_;
    V4l2NegotiatedFormat negotiated_;
    std::vector<MappedBuf> mapped_bufs_;
    int video_fd_ = -1;
    int full_video_fd_ = -1;
    int pdaf_fd_ = -1;
    int active_fd_ = -1;
};
#endif

}

V4l2CaptureBackend::V4l2CaptureBackend(V4l2DevicePaths paths,
                                       std::shared_ptr<IV4l2Transport> transport)
    : paths_(std::move(paths)), transport_(std::move(transport)) {
#if defined(__linux__)
    if (!transport_) {
        transport_ = std::make_shared<LinuxV4l2Transport>();
    }
#endif
}

V4l2CaptureBackend::~V4l2CaptureBackend() {
    close();
}

V4l2NegotiatedFormat V4l2CaptureBackend::computeFormatForMode(const SensorMode& mode) {
    V4l2NegotiatedFormat fmt;
    fmt.width = mode.width;
    fmt.height = mode.height;
    uint32_t raw_row = (mode.width / 4U) * 5U;
    fmt.bytes_per_line = (raw_row + 15U) & ~15U;
    fmt.image_size = fmt.bytes_per_line * mode.height;
    fmt.fourcc = kFourccSrggb10p;
    fmt.uses_cam_a_bypass = (mode.width > 4096U || mode.is_quad_bayer);
    fmt.pdaf_enabled = mode.has_pdaf && mode.pdaf_width_bytes > 0 && mode.pdaf_height_lines > 0;
    return fmt;
}

Status V4l2CaptureBackend::open(const SensorProfile& profile) {
    if (opened_) {
        return Status::Ok();
    }
    if (!transport_) {
        return Status::Error(ErrorCode::HardwareError,
                             "no V4L2 transport available on this platform");
    }
    Status st = transport_->openDevices(paths_);
    if (!st.ok()) {
        return st;
    }
    profile_ = profile;
    opened_ = true;
    seq_ = 0;
    return Status::Ok();
}

Status V4l2CaptureBackend::configureMode(const SensorMode& mode) {
    if (!opened_) {
        return Status::Error(ErrorCode::InvalidState, "backend not opened");
    }
    if (streaming_) {
        Status stop_st = stopStreaming();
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
    configured_ = true;
    return Status::Ok();
}

Status V4l2CaptureBackend::startStreaming() {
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

Status V4l2CaptureBackend::stopStreaming() {
    if (!streaming_) {
        return Status::Ok();
    }
    Status st = transport_->setStreaming(false);
    streaming_ = false;
    return st;
}

Status V4l2CaptureBackend::dequeueFrame(CapturedFrame* out_frame) {
    if (!streaming_ || !out_frame) {
        return Status::Error(ErrorCode::InvalidState, "backend not streaming");
    }
    Status st = transport_->pullFrame(profile_, active_mode_, ++seq_, out_frame);
    if (!st.ok()) {
        return st;
    }
    return Status::Ok();
}

void V4l2CaptureBackend::close() {
    if (streaming_) {
        stopStreaming();
    }
    if (opened_ && transport_) {
        transport_->closeDevices();
    }
    opened_ = false;
    configured_ = false;
}

}
