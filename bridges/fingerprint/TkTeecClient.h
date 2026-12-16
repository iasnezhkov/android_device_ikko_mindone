/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

#ifdef __linux__
#include <linux/ioctl.h>
#endif

namespace mindone {

inline constexpr uint32_t kTeecParamNone = 0x0u;
inline constexpr uint32_t kTeecParamValueInput = 0x1u;
inline constexpr uint32_t kTeecParamValueOutput = 0x2u;
inline constexpr uint32_t kTeecParamValueInout = 0x3u;
inline constexpr uint32_t kTeecParamMemrefTempInput = 0x5u;
inline constexpr uint32_t kTeecParamMemrefTempOutput = 0x6u;
inline constexpr uint32_t kTeecParamMemrefTempInout = 0x7u;
inline constexpr uint32_t kTeecParamMemrefWhole = 0xcu;
inline constexpr uint32_t kTeecParamMemrefPartialInput = 0xdu;
inline constexpr uint32_t kTeecParamMemrefPartialOutput = 0xeu;
inline constexpr uint32_t kTeecParamMemrefPartialInout = 0xfu;

inline constexpr uint32_t kTeecMemInput = 0x1u;
inline constexpr uint32_t kTeecMemOutput = 0x2u;
inline constexpr uint32_t kTeecLoginPublic = 0x0u;

inline constexpr uint32_t kTeecSuccess = 0x00000000u;
inline constexpr uint32_t kTeecErrorGeneric = 0xffff0000u;
inline constexpr uint32_t kTeecErrorBadParameters = 0xffff0006u;
inline constexpr uint32_t kTeecErrorBadState = 0xffff0007u;
inline constexpr uint32_t kTeecErrorOutOfMemory = 0xffff000cu;
inline constexpr uint32_t kTeecErrorCommunication = 0xffff000eu;

inline constexpr uint32_t kTeecOriginApi = 0x1u;
inline constexpr uint32_t kTeecOriginComms = 0x2u;
inline constexpr uint32_t kTeecOriginTee = 0x3u;
inline constexpr uint32_t kTeecOriginTrustedApp = 0x4u;

inline constexpr uint32_t kSileadTaMaxBufSize = 0xff000u;
inline constexpr int32_t kSileadErrBadParams = -1000;
inline constexpr int32_t kSileadErrTaSendFailed = -1010;

constexpr uint32_t makeTeecParamTypes(uint32_t t0, uint32_t t1, uint32_t t2, uint32_t t3) {
    return (t0 & 0xfu) | ((t1 & 0xfu) << 4) | ((t2 & 0xfu) << 8) | ((t3 & 0xfu) << 12);
}

inline constexpr uint32_t kSileadNormalParamTypes =
        makeTeecParamTypes(kTeecParamValueInout, kTeecParamValueInout, kTeecParamNone, kTeecParamNone);
inline constexpr uint32_t kSileadModifiedInputParamTypes =
        makeTeecParamTypes(kTeecParamValueInout, kTeecParamValueOutput, kTeecParamMemrefTempInput, kTeecParamNone);
inline constexpr uint32_t kSileadModifiedInoutParamTypes =
        makeTeecParamTypes(kTeecParamValueInout, kTeecParamValueOutput, kTeecParamMemrefTempInout, kTeecParamNone);

static_assert(kSileadNormalParamTypes == 0x0033u);
static_assert(kSileadModifiedInputParamTypes == 0x0523u);
static_assert(kSileadModifiedInoutParamTypes == 0x0723u);

struct TeecUuid {
    uint32_t timeLow;
    uint16_t timeMid;
    uint16_t timeHiAndVersion;
    uint8_t clockSeqAndNode[8];
};

inline constexpr TeecUuid kSileadTaUuid{
        0x511ead0au,
        0x0000u,
        0x0000u,
        {0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u},
};

struct TeecSharedMemory {
    union {
        void* buffer;
        uint64_t paddingPtr;
    };
    union {
        size_t size;
        uint64_t paddingSz;
    };
    uint32_t flags;
    uint32_t reserved;
    union {
        int32_t fd;
        void* ptr;
        uint64_t paddingD;
    } d;
    uint64_t registered;
};

struct TeecTempMemoryReference {
    union {
        void* buffer;
        uint64_t paddingPtr;
    };
    union {
        size_t size;
        uint64_t paddingSz;
    };
};

struct TeecRegisteredMemoryReference {
    union {
        TeecSharedMemory* parent;
        uint64_t paddingPtr;
    };
    union {
        size_t size;
        uint64_t paddingSz;
    };
    union {
        size_t offset;
        uint64_t paddingOff;
    };
};

struct TeecValue {
    uint32_t a;
    uint32_t b;
};

union TeecParameter {
    TeecTempMemoryReference tmpref;
    TeecRegisteredMemoryReference memref;
    TeecValue value;
};

struct TeecOperation {
    uint32_t started;
    uint32_t paramTypes;
    TeecParameter params[4];
    union {
        void* session;
        uint64_t paddingPtr;
    };
    TeecSharedMemory memRefs[4];
    uint64_t flags;
};

struct TeeCmdIo {
    uint32_t err;
    uint32_t origin;
    uint32_t cmd;
    int32_t fdSess;
    union {
        const TeecUuid* uuid;
        uint64_t paddingUuid;
    };
    union {
        void* data;
        uint64_t paddingData;
    };
    union {
        TeecOperation* op;
        uint64_t paddingOp;
    };
    uint32_t dataSize;
    int32_t reserved;
};

struct TeeShmIo {
    union {
        void* buffer;
        void* paddr;
        uint64_t paddingBuf;
    };
    uint32_t size;
    uint32_t flags;
    int32_t fdShm;
    uint32_t registered;
};

static_assert(sizeof(TeecUuid) == 16);
static_assert(sizeof(TeecTempMemoryReference) == 16);
static_assert(sizeof(TeecRegisteredMemoryReference) == 24);
static_assert(sizeof(TeecValue) == 8);
static_assert(sizeof(TeecParameter) == 24);
static_assert(sizeof(TeecSharedMemory) == 40);
static_assert(sizeof(TeecOperation) == 280);
static_assert(sizeof(TeeCmdIo) == 48);
static_assert(sizeof(TeeShmIo) == 24);

static_assert(offsetof(TeecOperation, started) == 0x00);
static_assert(offsetof(TeecOperation, paramTypes) == 0x04);
static_assert(offsetof(TeecOperation, params) == 0x08);
static_assert(offsetof(TeecOperation, session) == 0x68);
static_assert(offsetof(TeecOperation, memRefs) == 0x70);
static_assert(offsetof(TeecOperation, flags) == 0x110);

static_assert(offsetof(TeeCmdIo, err) == 0x00);
static_assert(offsetof(TeeCmdIo, origin) == 0x04);
static_assert(offsetof(TeeCmdIo, cmd) == 0x08);
static_assert(offsetof(TeeCmdIo, fdSess) == 0x0c);
static_assert(offsetof(TeeCmdIo, uuid) == 0x10);
static_assert(offsetof(TeeCmdIo, data) == 0x18);
static_assert(offsetof(TeeCmdIo, op) == 0x20);
static_assert(offsetof(TeeCmdIo, dataSize) == 0x28);

static_assert(offsetof(TeeShmIo, buffer) == 0x00);
static_assert(offsetof(TeeShmIo, size) == 0x08);
static_assert(offsetof(TeeShmIo, flags) == 0x0c);
static_assert(offsetof(TeeShmIo, fdShm) == 0x10);
static_assert(offsetof(TeeShmIo, registered) == 0x14);

inline constexpr unsigned long kTeeQueryDrvFeatureIoc = 0x800474b7ul;
inline constexpr unsigned long kTeeOpenSessionIoc = 0xc03074a1ul;
inline constexpr unsigned long kTeeInvokeCommandIoc = 0xc03074a3ul;
inline constexpr unsigned long kTeeRequestCancellationIoc = 0xc03074a4ul;
inline constexpr unsigned long kTeeAllocShmIoc = 0xc01874a5ul;

#ifdef __linux__
static_assert(kTeeQueryDrvFeatureIoc == _IOR('t', 183, uint32_t));
static_assert(kTeeOpenSessionIoc == _IOWR('t', 161, TeeCmdIo));
static_assert(kTeeInvokeCommandIoc == _IOWR('t', 163, TeeCmdIo));
static_assert(kTeeRequestCancellationIoc == _IOWR('t', 164, TeeCmdIo));
static_assert(kTeeAllocShmIoc == _IOWR('t', 165, TeeShmIo));
#endif

class TkShmHandle {
  public:
    TkShmHandle() = default;
    TkShmHandle(int fd, void* data, size_t size, uint32_t flags,
                std::function<void(void*, size_t)> unmapFn,
                std::function<void(int)> closeFn);
    ~TkShmHandle();

    TkShmHandle(const TkShmHandle&) = delete;
    TkShmHandle& operator=(const TkShmHandle&) = delete;
    TkShmHandle(TkShmHandle&& other) noexcept;
    TkShmHandle& operator=(TkShmHandle&& other) noexcept;

    bool valid() const { return fd_ >= 0 && data_ != nullptr && size_ > 0; }
    int fd() const { return fd_; }
    void* data() { return data_; }
    const void* data() const { return data_; }
    size_t size() const { return size_; }
    uint32_t flags() const { return flags_; }
    void reset();

  private:
    int fd_ = -1;
    void* data_ = nullptr;
    size_t size_ = 0;
    uint32_t flags_ = 0;
    std::function<void(void*, size_t)> unmapFn_;
    std::function<void(int)> closeFn_;
};

class ITkTeecTransport {
  public:
    virtual ~ITkTeecTransport() = default;
    virtual bool openSession(const TeecUuid& uuid) = 0;
    virtual void closeSession() = 0;
    virtual bool isOpen() const = 0;
    virtual uint32_t invokeCommand(uint32_t cmdId, TeecOperation& op,
                                   uint32_t* outOrigin = nullptr) = 0;
    virtual uint32_t requestCancellation(TeecOperation& op) = 0;
};

struct TkIoOps {
    std::function<int(const char*, int)> openFn;
    std::function<int(int)> closeFn;
    std::function<int(int, unsigned long, void*)> ioctlFn;
    std::function<void*(size_t, int)> mmapFn;
    std::function<void(void*, size_t)> munmapFn;
};

class TkTeecClient : public ITkTeecTransport {
  public:
    explicit TkTeecClient(std::string devPath = "/dev/tkcoredrv");
    TkTeecClient(std::string devPath, TkIoOps ops);
    ~TkTeecClient() override;

    TkTeecClient(const TkTeecClient&) = delete;
    TkTeecClient& operator=(const TkTeecClient&) = delete;

    bool openSession(const TeecUuid& uuid) override;
    void closeSession() override;
    bool isOpen() const override { return ctxFd_ >= 0 && sessFd_ >= 0; }
    uint32_t invokeCommand(uint32_t cmdId, TeecOperation& op,
                           uint32_t* outOrigin = nullptr) override;
    uint32_t requestCancellation(TeecOperation& op) override;

    uint32_t driverFeatures() const { return drvFeatures_; }
    uint32_t lastError() const { return lastErr_; }
    uint32_t lastOrigin() const { return lastOrigin_; }

    TkShmHandle allocateSharedMemory(size_t size,
                                     uint32_t flags = kTeecMemInput | kTeecMemOutput);

    static int32_t sendNormal(ITkTeecTransport& transport, uint32_t cmd,
                              uint32_t v1, uint32_t v2, uint32_t v3, uint32_t v4,
                              uint32_t* outV2 = nullptr,
                              uint32_t* outV3 = nullptr,
                              uint32_t* outV4 = nullptr);

    static int32_t sendModified(ITkTeecTransport& transport, uint32_t cmd,
                                void* buf, uint32_t len, uint32_t dir,
                                uint32_t v1, uint32_t v2,
                                uint32_t* outV2 = nullptr,
                                uint32_t* outV3 = nullptr);

  private:
    static TkIoOps defaultIoOps();

    std::string devPath_;
    TkIoOps ops_;
    int ctxFd_ = -1;
    int sessFd_ = -1;
    uint32_t drvFeatures_ = 0;
    uint32_t lastErr_ = kTeecSuccess;
    uint32_t lastOrigin_ = kTeecOriginApi;
};

}
