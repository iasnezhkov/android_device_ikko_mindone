/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#include "TkTeecClient.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <utility>

namespace mindone {

TkShmHandle::TkShmHandle(int fd, void* data, size_t size, uint32_t flags,
                         std::function<void(void*, size_t)> unmapFn,
                         std::function<void(int)> closeFn)
    : fd_(fd),
      data_(data),
      size_(size),
      flags_(flags),
      unmapFn_(std::move(unmapFn)),
      closeFn_(std::move(closeFn)) {}

TkShmHandle::~TkShmHandle() {
    reset();
}

TkShmHandle::TkShmHandle(TkShmHandle&& other) noexcept
    : fd_(std::exchange(other.fd_, -1)),
      data_(std::exchange(other.data_, nullptr)),
      size_(std::exchange(other.size_, 0)),
      flags_(std::exchange(other.flags_, 0)),
      unmapFn_(std::move(other.unmapFn_)),
      closeFn_(std::move(other.closeFn_)) {}

TkShmHandle& TkShmHandle::operator=(TkShmHandle&& other) noexcept {
    if (this != &other) {
        reset();
        fd_ = std::exchange(other.fd_, -1);
        data_ = std::exchange(other.data_, nullptr);
        size_ = std::exchange(other.size_, 0);
        flags_ = std::exchange(other.flags_, 0);
        unmapFn_ = std::move(other.unmapFn_);
        closeFn_ = std::move(other.closeFn_);
    }
    return *this;
}

void TkShmHandle::reset() {
    if (data_ != nullptr && size_ > 0 && unmapFn_) {
        unmapFn_(data_, size_);
    }
    data_ = nullptr;
    size_ = 0;
    flags_ = 0;
    if (fd_ >= 0 && closeFn_) {
        closeFn_(fd_);
    }
    fd_ = -1;
}

TkIoOps TkTeecClient::defaultIoOps() {
    TkIoOps ops;
    ops.openFn = [](const char* path, int flags) { return ::open(path, flags); };
    ops.closeFn = [](int fd) { return ::close(fd); };
    ops.ioctlFn = [](int fd, unsigned long req, void* arg) {
        int rc;
        do {
            rc = ::ioctl(fd, req, arg);
        } while (rc < 0 && errno == EINTR);
        return rc;
    };
    ops.mmapFn = [](size_t size, int fd) -> void* {
        void* p = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        return p == MAP_FAILED ? nullptr : p;
    };
    ops.munmapFn = [](void* p, size_t size) {
        if (p != nullptr && size > 0) {
            ::munmap(p, size);
        }
    };
    return ops;
}

TkTeecClient::TkTeecClient(std::string devPath)
    : TkTeecClient(std::move(devPath), defaultIoOps()) {}

TkTeecClient::TkTeecClient(std::string devPath, TkIoOps ops)
    : devPath_(std::move(devPath)), ops_(std::move(ops)) {}

TkTeecClient::~TkTeecClient() {
    closeSession();
}

bool TkTeecClient::openSession(const TeecUuid& uuid) {
    closeSession();

    const int ctx = ops_.openFn(devPath_.c_str(), O_RDONLY | O_CLOEXEC);
    if (ctx < 0) {
        lastErr_ = kTeecErrorCommunication;
        lastOrigin_ = kTeecOriginComms;
        return false;
    }

    uint32_t features = 0;
    if (ops_.ioctlFn(ctx, kTeeQueryDrvFeatureIoc, &features) == 0) {
        drvFeatures_ = features;
    } else {
        drvFeatures_ = 0;
    }

    TeecOperation emptyOp{};
    TeeCmdIo cmd{};
    cmd.cmd = kTeecLoginPublic;
    cmd.fdSess = -1;
    cmd.uuid = &uuid;
    cmd.data = nullptr;
    cmd.dataSize = 0;
    cmd.op = &emptyOp;

    const int ioctlRc = ops_.ioctlFn(ctx, kTeeOpenSessionIoc, &cmd);
    if (ioctlRc != 0 || cmd.err != kTeecSuccess || cmd.fdSess <= 0) {
        lastErr_ = (ioctlRc == 0 && cmd.err != kTeecSuccess) ? cmd.err : kTeecErrorCommunication;
        lastOrigin_ = (ioctlRc == 0 && cmd.origin != 0) ? cmd.origin : kTeecOriginComms;
        if (ioctlRc == 0 && cmd.fdSess > 0) {
            ops_.closeFn(cmd.fdSess);
        }
        ops_.closeFn(ctx);
        return false;
    }

    ctxFd_ = ctx;
    sessFd_ = cmd.fdSess;
    lastErr_ = kTeecSuccess;
    lastOrigin_ = cmd.origin;
    return true;
}

void TkTeecClient::closeSession() {
    if (sessFd_ >= 0) {
        ops_.closeFn(sessFd_);
        sessFd_ = -1;
    }
    if (ctxFd_ >= 0) {
        ops_.closeFn(ctxFd_);
        ctxFd_ = -1;
    }
    drvFeatures_ = 0;
}

uint32_t TkTeecClient::invokeCommand(uint32_t cmdId, TeecOperation& op, uint32_t* outOrigin) {
    if (sessFd_ < 0) {
        lastErr_ = kTeecErrorBadState;
        lastOrigin_ = kTeecOriginApi;
        if (outOrigin != nullptr) *outOrigin = lastOrigin_;
        return lastErr_;
    }

    TeeCmdIo cmd{};
    cmd.cmd = cmdId;
    cmd.fdSess = -1;
    cmd.uuid = nullptr;
    cmd.data = nullptr;
    cmd.dataSize = 0;
    cmd.op = &op;

    if (ops_.ioctlFn(sessFd_, kTeeInvokeCommandIoc, &cmd) != 0) {
        lastErr_ = kTeecErrorGeneric;
        lastOrigin_ = kTeecOriginComms;
        if (outOrigin != nullptr) *outOrigin = lastOrigin_;
        return lastErr_;
    }

    lastErr_ = cmd.err;
    lastOrigin_ = cmd.origin;
    if (outOrigin != nullptr) *outOrigin = cmd.origin;
    return cmd.err;
}

uint32_t TkTeecClient::requestCancellation(TeecOperation& op) {
    if (sessFd_ < 0) {
        return kTeecErrorBadState;
    }

    TeeCmdIo cmd{};
    cmd.fdSess = -1;
    cmd.op = &op;
    if (ops_.ioctlFn(sessFd_, kTeeRequestCancellationIoc, &cmd) != 0) {
        return kTeecErrorGeneric;
    }
    return cmd.err;
}

TkShmHandle TkTeecClient::allocateSharedMemory(size_t size, uint32_t flags) {
    if (ctxFd_ < 0 || size == 0 || size > kSileadTaMaxBufSize) {
        return {};
    }

    TeeShmIo shm{};
    shm.buffer = nullptr;
    shm.size = static_cast<uint32_t>(size);
    shm.flags = flags;
    shm.fdShm = 0;
    shm.registered = 0;

    if (ops_.ioctlFn(ctxFd_, kTeeAllocShmIoc, &shm) != 0 || shm.fdShm <= 0) {
        return {};
    }

    void* mapped = ops_.mmapFn(size, shm.fdShm);
    if (mapped == nullptr) {
        ops_.closeFn(shm.fdShm);
        return {};
    }

    return TkShmHandle(shm.fdShm, mapped, size, flags, ops_.munmapFn, ops_.closeFn);
}

int32_t TkTeecClient::sendNormal(ITkTeecTransport& transport, uint32_t cmd,
                                 uint32_t v1, uint32_t v2, uint32_t v3, uint32_t v4,
                                 uint32_t* outV2, uint32_t* outV3, uint32_t* outV4) {
    if (!transport.isOpen()) {
        return kSileadErrTaSendFailed;
    }

    TeecOperation op{};
    op.paramTypes = kSileadNormalParamTypes;
    op.params[0].value.a = v1;
    op.params[0].value.b = v2;
    op.params[1].value.a = v3;
    op.params[1].value.b = v4;

    if (transport.invokeCommand(cmd, op) != kTeecSuccess) {
        return kSileadErrTaSendFailed;
    }

    if (outV2 != nullptr) *outV2 = op.params[0].value.b;
    if (outV3 != nullptr) *outV3 = op.params[1].value.a;
    if (outV4 != nullptr) *outV4 = op.params[1].value.b;
    return static_cast<int32_t>(op.params[0].value.a);
}

int32_t TkTeecClient::sendModified(ITkTeecTransport& transport, uint32_t cmd,
                                   void* buf, uint32_t len, uint32_t dir,
                                   uint32_t v1, uint32_t v2,
                                   uint32_t* outV2, uint32_t* outV3) {
    if (!transport.isOpen()) {
        return kSileadErrTaSendFailed;
    }
    if (buf == nullptr || len == 0 || len > kSileadTaMaxBufSize) {
        return kSileadErrBadParams;
    }

    if (dir != 0u && dir != 2u && dir != 4u) {
        std::memset(buf, 0, len);
    }

    TeecOperation op{};
    op.paramTypes = (dir == 0u) ? kSileadModifiedInputParamTypes : kSileadModifiedInoutParamTypes;
    op.params[0].value.a = v1;
    op.params[0].value.b = v2;
    op.params[2].tmpref.buffer = buf;
    op.params[2].tmpref.size = len;

    if (transport.invokeCommand(cmd, op) != kTeecSuccess) {
        return kSileadErrTaSendFailed;
    }

    const int32_t rc = static_cast<int32_t>(op.params[0].value.a);
    if (rc >= 0 || dir == 3u || dir == 4u) {
        if (outV2 != nullptr) *outV2 = op.params[0].value.b;
        if (outV3 != nullptr) *outV3 = op.params[1].value.a;
    }
    return rc;
}

}
