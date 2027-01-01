/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "TkTeecClient.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace mindone {

enum class SileadTaCmd : uint32_t {
    kModeDownload = 0x01u,
    kCaptureImg = 0x02u,
    kAuthStart = 0x04u,
    kAuthStep = 0x05u,
    kAuthEnd = 0x06u,
    kEnrollStart = 0x07u,
    kEnrollStep = 0x08u,
    kEnrollEnd = 0x09u,
    kInit = 0x0eu,
    kDeinit = 0x0fu,
    kSetGid = 0x10u,
    kLoadUserDb = 0x11u,
    kFpRemove = 0x12u,
    kGetDbCount = 0x13u,
    kGetFingerprints = 0x14u,
    kLoadEnrollChallenge = 0x15u,
    kSetEnrollChallenge = 0x16u,
    kVerifyEnrollChallenge = 0x17u,
    kLoadAuthId = 0x18u,
    kGetAuthObj = 0x19u,
    kUpdateCfg = 0x1au,
    kInit2 = 0x1bu,
    kLoadTemplate = 0x1cu,
    kSaveTemplate = 0x1du,
    kUpdateTemplate = 0x1eu,
    kSetLogMode = 0x1fu,
    kSetSpiDev = 0x20u,
    kGetFingerStatus = 0x22u,
    kGetConfig = 0x23u,
    kGetEnrollNum = 0x24u,
    kSendCmdWithBuf = 0x28u,
    kCalibrate = 0x36u,
    kCalibrate2 = 0x37u,
    kCheckEsd = 0x38u,
    kGetOtp = 0x39u,
    kGetVersions = 0x50u,
    kGetChipId = 0x51u,
    kSendCmdWithBufGet = 0x59u,
};

inline constexpr uint32_t kSileadSubCmdPwdnNotify = 0x0000u;
inline constexpr uint32_t kSileadSubCmdTouchInfo = 0x0001u;
inline constexpr uint32_t kSileadSubCmdSyncTime = 0x1003u;
inline constexpr uint32_t kSileadSubCmdPostInit = 0x1005u;
inline constexpr uint32_t kSileadSubCmdAuthTplUpd = 0x1011u;
inline constexpr uint32_t kSileadSubCmdNarrowMode = 0x1013u;
inline constexpr uint32_t kSileadSubCmdVersionExt = 0x1014u;
inline constexpr uint32_t kSileadSubCmdSyncTplPull = 0x1020u;
inline constexpr uint32_t kSileadSubCmdSyncTplAck = 0x1021u;

inline constexpr uint32_t kSileadSetGidMagic = 0xfdcau;
inline constexpr uint32_t kSileadDefaultTplMaxSize = 0x7d000u;
inline constexpr uint32_t kSileadMinValidFid = 0x80u;
inline constexpr size_t kSileadMaxTplSlots = 10u;
inline constexpr size_t kSileadHatSize = 69u;

inline constexpr uint8_t kSileadModeWaitUp = 0u;
inline constexpr uint8_t kSileadModeWaitDown = 1u;
inline constexpr uint8_t kSileadModeNav = 2u;
inline constexpr uint8_t kSileadModeNormal = 3u;
inline constexpr uint8_t kSileadModeWaitIrq = 4u;
inline constexpr uint8_t kSileadModeDeepSleep = 5u;

inline constexpr uint32_t kSileadFeatStoreNormal = 1u << 0;
inline constexpr uint32_t kSileadFeatTplUpdate = 1u << 1;
inline constexpr uint32_t kSileadFeatReinitAfterIrq = 1u << 2;
inline constexpr uint32_t kSileadFeatCalEnable = 1u << 3;
inline constexpr uint32_t kSileadFeatCalWaitFingerUp = 1u << 4;
inline constexpr uint32_t kSileadFeatCal2Enable = 1u << 5;
inline constexpr uint32_t kSileadFeatPollFingerStatus = 1u << 6;
inline constexpr uint32_t kSileadFeatPwdnBeforeWait = 1u << 7;
inline constexpr uint32_t kSileadFeatPwdnFlag = 1u << 8;
inline constexpr uint32_t kSileadFeatIsOptic = 1u << 9;
inline constexpr uint32_t kSileadFeatUnsupportEsd = 1u << 11;
inline constexpr uint32_t kSileadFeatPostInit1005 = 1u << 12;

inline constexpr int32_t kSlSuccess = 0;
inline constexpr int32_t kSlErrBadParams = -1000;
inline constexpr int32_t kSlErrOutOfMemory = -1001;
inline constexpr int32_t kSlErrDevIoctl = -1002;
inline constexpr int32_t kSlErrInvalidChallenge = -1004;
inline constexpr int32_t kSlErrUntrustedEnroll = -1005;
inline constexpr int32_t kSlErrInvalidHatVersion = -1006;
inline constexpr int32_t kSlErrConfigInvalid = -1007;
inline constexpr int32_t kSlErrDevOpen = -1008;
inline constexpr int32_t kSlErrTaOpen = -1009;
inline constexpr int32_t kSlErrTaSend = -1010;
inline constexpr int32_t kSlErrTaOp = -1013;
inline constexpr int32_t kSlErrStoOp = -1016;
inline constexpr int32_t kSlErrEnrollDuplicate = -1017;
inline constexpr int32_t kSlErrMoveTooFast = -1018;
inline constexpr int32_t kSlErrDetectNoFinger = -1019;
inline constexpr int32_t kSlErrSameArea = -1020;
inline constexpr int32_t kSlErrQualityFailed = -1021;
inline constexpr int32_t kSlErrCoverAreaFailed = -1022;
inline constexpr int32_t kSlErrQualityCoverAreaFailed = -1023;
inline constexpr int32_t kSlErrFakeFinger = -1024;
inline constexpr int32_t kSlErrGainImproveTimeout = -1025;
inline constexpr int32_t kSlErrSpiTimeout = -1026;
inline constexpr int32_t kSlErrCanceled = -1030;
inline constexpr int32_t kSlErrAuthMismatch = -1031;
inline constexpr int32_t kSlErrTemplateInvalid = -1032;
inline constexpr int32_t kSlErrTemplateFull = -1033;
inline constexpr int32_t kSlErrDetectedEsd = -1035;
inline constexpr int32_t kSlErrIntInvalid = -1036;
inline constexpr int32_t kSlErrDetectedMistouch = -1069;

struct TaInitInfo {
    uint32_t chipId = 0;
    uint32_t subId = 0;
    uint32_t vid = 0;
    uint32_t flag = 0;
};

struct TaInit2Info {
    uint32_t feature = 0;
    uint32_t tplMaxSize = 0;
    bool keymasterInTa = false;
};

struct TaVersions {
    uint32_t taVer = 0;
    uint32_t algoVer = 0;
};

struct TaChipId {
    uint32_t chipId = 0;
    uint32_t subId = 0;
};

struct TaAuthStepResult {
    uint32_t fid = 0;
    uint32_t stopRetry = 0;
};

struct TaFingerStatus {
    uint32_t status = 0;
    uint32_t flags = 0;
};

struct TaOtpInfo {
    uint32_t word0 = 0;
    uint32_t word1 = 0;
    uint32_t word2 = 0;
};

struct TaSyncTplHeader {
    uint32_t fid = 0;
    uint32_t tplSize = 0;
    uint32_t sidHi = 0;
    uint32_t sidLo = 0;
    uint32_t reserveNum = 0;
    uint32_t status = 0;
    uint32_t headerOffset = 0;
    uint32_t maxTplSize = 0;
    uint64_t payloadPtr = 0;
};

static_assert(sizeof(TaSyncTplHeader) == 40);

struct TplEntry {
    uint32_t fid;
    uint32_t size;
    char filename[64];
    uint32_t checksum;
    uint32_t failCount;
    uint64_t secId;
    uint64_t reserved;
};

struct TplIndex {
    uint64_t dbId;
    TplEntry entries[kSileadMaxTplSlots];
    uint8_t reserved[32];
    uint32_t count;
    uint32_t initialized;
    uint32_t reserved2;
    uint32_t checksum;
};

struct LegacyTplIndex {
    uint8_t entries[sizeof(TplEntry) * kSileadMaxTplSlots];
    uint32_t count;
    uint32_t initialized;
    uint32_t checksum;
};

static_assert(sizeof(TplEntry) == 96);
static_assert(sizeof(TplIndex) == 1016);
static_assert(sizeof(LegacyTplIndex) == 972);
static_assert(offsetof(LegacyTplIndex, count) == 0x3c0);
static_assert(offsetof(LegacyTplIndex, initialized) == 0x3c4);
static_assert(offsetof(LegacyTplIndex, checksum) == 0x3c8);
static_assert(offsetof(TplEntry, fid) == 0x00);
static_assert(offsetof(TplEntry, size) == 0x04);
static_assert(offsetof(TplEntry, filename) == 0x08);
static_assert(offsetof(TplEntry, checksum) == 0x48);
static_assert(offsetof(TplEntry, failCount) == 0x4c);
static_assert(offsetof(TplEntry, secId) == 0x50);
static_assert(offsetof(TplEntry, reserved) == 0x58);
static_assert(offsetof(TplIndex, dbId) == 0x000);
static_assert(offsetof(TplIndex, entries) == 0x008);
static_assert(offsetof(TplIndex, count) == 0x3e8);
static_assert(offsetof(TplIndex, initialized) == 0x3ec);
static_assert(offsetof(TplIndex, checksum) == 0x3f4);

class SileadTplStore {
  public:
    static uint32_t calcChecksum(const uint8_t* data, size_t len);
    static uint64_t bswap64(uint64_t v);

    void setPath(const std::string& dir);
    std::string path() const;

    int32_t loadIndex(bool readOnly = false);
    std::vector<uint32_t> getIdList(bool reload = false);
    int32_t loadTemplate(uint32_t fid, std::vector<uint8_t>& out, uint32_t maxSize);
    int32_t saveTemplate(const uint8_t* data, uint32_t len, uint64_t secId, uint32_t& fidInOut);
    int32_t updateTemplate(uint32_t fid, const uint8_t* data, uint32_t len);
    int32_t removeTemplate(uint32_t fid);
    int32_t removeAll();
    int32_t incFailCount(uint32_t fid);
    uint64_t loadDbId();
    uint64_t rotateDbId();
    uint64_t getSecId(uint32_t fid);
    uint64_t getPrimarySecId();
    size_t countTemplates();
    static bool isSafeTemplateFilename(const char (&raw)[64]);
    static bool writeFileAtomic(const std::string& path, const uint8_t* data, size_t len);
    static bool ensureDirectory(const std::string& dir);

  private:
    std::string joinPath(const std::string& name) const;
    int32_t ensureLoadedLocked(bool readOnly = false);
    int32_t writeIndexLocked();
    int32_t findSlotLocked(uint32_t fid) const;
    uint32_t nextFidLocked() const;
    uint64_t generateNonZeroDbId(uint64_t previous) const;

    mutable std::mutex lock_;
    std::string dir_ = "/data/silead/fp/";
    TplIndex index_{};
    bool loaded_ = false;
};

class SileadTaProtocol {
  public:
    explicit SileadTaProtocol(ITkTeecTransport& transport);

    bool openSession();
    void closeSession();
    bool isOpen() const { return transport_.isOpen(); }

    int32_t syncTimestamp(uint64_t msec);
    int32_t setSpiDev(const std::string& spiDev);
    int32_t init(const std::array<uint8_t, 48>& cfg, TaInitInfo& out);
    int32_t deinit();
    int32_t init2(TaInit2Info& out, const char* tag = "silead@fp");
    int32_t updateCfg(const uint8_t* data, uint32_t len);
    int32_t getConfig(std::vector<uint8_t>& out, uint32_t maxLen = 16384u);
    int32_t getVersions(TaVersions& out);
    int32_t getChipId(TaChipId& out);
    int32_t setLogMode(uint8_t mode, uint8_t level);
    int32_t modeDownload(uint8_t mode, uint8_t charging = 0u);
    int32_t checkEsd();
    int32_t getFingerStatus(TaFingerStatus& out);
    int32_t getOtp(TaOtpInfo& out);
    int32_t calibrate(std::vector<uint8_t>* inOutCfg);
    int32_t calibrate2();

    int32_t loadEnrollChallenge(uint64_t& outChallenge);
    int32_t setEnrollChallenge();
    int32_t verifyEnrollChallenge(const std::array<uint8_t, kSileadHatSize>& hatBytes);
    int32_t getEnrollNum(uint32_t& outNum);
    int32_t enrollStart();
    int32_t captureImg(uint32_t type, uint32_t retryIdx);
    int32_t enrollStep(uint32_t& outRemaining);
    int32_t enrollEnd(int32_t cancelFlag, uint32_t& fidInOut);

    int32_t authStart();
    int32_t authStep(uint64_t opId, uint32_t step, uint32_t flags, TaAuthStepResult& out);
    int32_t authEnd();
    int32_t loadAuthId(uint64_t& outRawAuthId);
    int32_t getAuthObj(std::array<uint8_t, kSileadHatSize>& hatInOut);

    int32_t setGid(uint32_t gid);
    int32_t loadUserDb(const std::string& storePath, uint32_t* outVal = nullptr);
    int32_t fpRemove(uint32_t fid);
    int32_t getDbCount(int32_t& outCount);
    int32_t getFingerprints(std::vector<uint32_t>& outIds, uint32_t maxCount = 10u);

    int32_t loadTemplate(uint32_t fid, const uint8_t* data, uint32_t len);
    int32_t saveTemplate(std::vector<uint8_t>& outTpl, uint32_t maxSize);
    int32_t updateTemplate(std::vector<uint8_t>& outTpl, uint32_t& outFid, uint32_t maxSize);

    int32_t sendCmdWithBuf(uint32_t subcmd, const uint8_t* buf, uint32_t len);
    int32_t sendCmdWithBufGet(uint32_t subcmd, uint8_t* buf, uint32_t& lenInOut,
                              uint32_t* outStatus = nullptr);

    static uint64_t currentTimeMs();
    static uint64_t monotonicTimeMs();

  private:
    ITkTeecTransport& transport_;
};

}
