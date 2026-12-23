/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/hal/MtkIsp6sLegacyBackend.h"

#include "mindone/cam/RawUnpacker.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

#if defined(__linux__)
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace mindone::cam::hal {

namespace {

namespace fs = std::filesystem;

[[maybe_unused]] constexpr uint32_t kCamABaseAddr = 0x1A030000U;
constexpr uint32_t kCamsv2BaseAddr = 0x1A092000U;
constexpr uint32_t kCamsv3BaseAddr = 0x1A093000U;
constexpr uint32_t kCsi2DtRaw10 = 0x2BU;
constexpr uint32_t kCsi2DtPdaf = 0x30U;

uint64_t monotonicNs() {
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

uint64_t boottimeNs() {
#if defined(CLOCK_BOOTTIME)
    struct timespec ts {};
    if (clock_gettime(CLOCK_BOOTTIME, &ts) == 0) {
        return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL +
               static_cast<uint64_t>(ts.tv_nsec);
    }
#endif
    return monotonicNs();
}

#if defined(__linux__)

template <typename Arg>
int ioctlRetry(int fd, unsigned long req, Arg arg) {
    int rc = -1;
    do {
#if defined(__ANDROID__)
        rc = ::ioctl(fd, static_cast<int>(req), arg);
#else
        rc = ::ioctl(fd, req, arg);
#endif
    } while (rc < 0 && errno == EINTR);
    return rc;
}

void ioBarrier() {
#if defined(__aarch64__)
    asm volatile("dsb sy" ::: "memory");
#else
    std::atomic_thread_fence(std::memory_order_seq_cst);
#endif
}

uint32_t mmioRead32(volatile uint8_t* base, uint32_t offset) {
    ioBarrier();
    uint32_t v = *reinterpret_cast<volatile uint32_t*>(base + offset);
    ioBarrier();
    return v;
}

void mmioWrite32(volatile uint8_t* base, uint32_t offset, uint32_t val) {
    ioBarrier();
    *reinterpret_cast<volatile uint32_t*>(base + offset) = val;
    ioBarrier();
}

struct AfMotorNameRaw {
    uint8_t uMotorName[32];
};

constexpr unsigned long kAfIocMoveTo = _IOW('A', 1, uint32_t);
constexpr unsigned long kAfIocSetDrvName = _IOW('A', 10, AfMotorNameRaw);
constexpr unsigned long kAfIocSetDrvInit = _IOW('A', 16, uint32_t);

struct DmaHeapAllocationDataRaw {
    uint64_t len;
    uint32_t fd;
    uint32_t fd_flags;
    uint64_t heap_flags;
};

struct DmaBufSyncRaw {
    uint64_t flags;
};

constexpr unsigned long kDmaHeapIocAlloc = _IOWR('H', 0x0, DmaHeapAllocationDataRaw);
constexpr unsigned long kDmaBufIocSync = _IOW('b', 0, DmaBufSyncRaw);
constexpr uint64_t kDmaBufSyncRead = (1ULL << 0);
constexpr uint64_t kDmaBufSyncStart = (0ULL << 2);
constexpr uint64_t kDmaBufSyncEnd = (1ULL << 2);

struct CamMemDevIonNodeRaw {
    int32_t memID;
    uint64_t dma_pa;
    char username[64];
    bool need_sec_handle;
    uint32_t sec_handle;
};

constexpr unsigned long kCamMemIonMapPa = _IOWR('I', 0, CamMemDevIonNodeRaw);
constexpr unsigned long kCamMemIonUnmapPa = _IOW('I', 1, CamMemDevIonNodeRaw);
constexpr unsigned long kCamMemPowerCtrl = _IOW('I', 3, int32_t);

struct CamCalInfoRaw {
    uint32_t u4Offset;
    uint32_t u4Length;
    uint32_t sensorID;
    uint32_t deviceID;
    uint8_t* pu1Params;
};

constexpr unsigned long kCamCalIocGRead = _IOWR('i', 5, CamCalInfoRaw);

struct AcdkSensorMclkRaw {
    uint8_t on;
    uint32_t freq;
    uint8_t TG;
};

constexpr unsigned long kSeninfIocSetMclkPll = _IOWR('s', 60, AcdkSensorMclkRaw);
constexpr unsigned long kSeninfIocDfsUpdate = _IOWR('s', 95, uint32_t);

struct AcdkSensorFeatureControlRaw {
    uint32_t InvokeCamera;
    uint32_t FeatureId;
    uint8_t* pFeaturePara;
    uint32_t* pFeatureParaLen;
};

struct AcdkSensorExposureWindowRaw {
    uint16_t GrabStartX;
    uint16_t GrabStartY;
    uint16_t ExposureWindowWidth;
    uint16_t ExposureWindowHeight;
    uint16_t ImageTargetWidth;
    uint16_t ImageTargetHeight;
    uint16_t ExposurePixel;
    uint16_t CurrentExposurePixel;
    uint16_t ExposureLine;
    uint16_t ZoomFactor;
};

struct AcdkSensorConfigRaw {
    uint32_t SensorImageMirror;
    int32_t EnableShutterTansfer;
    int32_t EnableFlashlightTansfer;
    uint32_t SensorOperationMode;
    uint16_t ImageTargetWidth;
    uint16_t ImageTargetHeight;
    uint16_t CaptureShutter;
    uint16_t FlashlightDuty;
    uint16_t FlashlightOffset;
    uint16_t FlashlightShutFactor;
    uint16_t FlashlightMinShutter;
    uint32_t MetaMode;
    uint32_t DefaultPclk;
    uint32_t Pixels;
    uint32_t Lines;
    uint32_t Shutter;
    uint32_t FrameLines;
};

struct AcdkSensorControlRaw {
    uint32_t InvokeCamera;
    uint32_t ScenarioId;
    AcdkSensorExposureWindowRaw* pImageWindow;
    AcdkSensorConfigRaw* pSensorConfigData;
};

constexpr unsigned long kImgSensorIocFeatureControl =
    _IOWR('i', 15, AcdkSensorFeatureControlRaw);
constexpr unsigned long kImgSensorIocControl = _IOWR('i', 20, AcdkSensorControlRaw);

constexpr uint32_t kSensorFeatureSetEshutter = 3004U;
constexpr uint32_t kSensorFeatureSetGain = 3006U;
constexpr uint32_t kSensorFeatureGetRegister = 3012U;
constexpr uint32_t kSensorFeatureSetTestPattern = 3043U;
constexpr uint32_t kSensorFeatureGetTemperatureValue = 3063U;
constexpr uint32_t kSensorFeatureSetStreamingSuspend = 3103U;
constexpr uint32_t kSensorFeatureSetStreamingResume = 3104U;
constexpr uint32_t kSensorFeatureOpen = 3105U;
constexpr uint32_t kSensorFeatureClose = 3106U;
constexpr uint32_t kSensorFeatureSetDriver = 3107U;

constexpr uint32_t kScenarioPreview = 0U;
constexpr uint32_t kScenarioVideo = 2U;
constexpr uint32_t kScenarioHighSpeedVideo = 3U;
constexpr uint32_t kScenarioCustom1 = 5U;
constexpr uint32_t kScenarioCustom2 = 6U;

struct IspIrqTimeRaw {
    uint32_t tLastSig_sec;
    uint32_t tLastSig_usec;
    uint32_t tMark2WaitSig_sec;
    uint32_t tMark2WaitSig_usec;
    uint32_t tLastSig2GetSig_sec;
    uint32_t tLastSig2GetSig_usec;
    int32_t passedbySigcnt;
};

struct IspWaitIrqStRaw {
    uint32_t Clear;
    uint32_t St_type;
    uint32_t Status;
    int32_t UserKey;
    uint32_t Timeout;
    IspIrqTimeRaw TimeInfo;
};

struct IspWaitIrqRaw {
    uint32_t Type;
    uint32_t bDumpReg;
    IspWaitIrqStRaw EventInfo;
};

struct IspClearIrqStRaw {
    int32_t UserKey;
    uint32_t St_type;
    uint32_t Status;
};

struct IspClearIrqRaw {
    uint32_t Type;
    IspClearIrqStRaw EventInfo;
};

struct IspRegisterUserKeyRaw {
    int32_t userKey;
    char userName[32];
};

constexpr unsigned long kIspResetByHwModule = _IOW('k', 0, unsigned long);
constexpr unsigned long kIspWaitIrq = _IOW('k', 3, IspWaitIrqRaw);
constexpr unsigned long kIspClearIrq = _IOW('k', 4, IspClearIrqRaw);
constexpr unsigned long kIspRegisterIrqUserKey = _IOR('k', 14, IspRegisterUserKeyRaw);
constexpr unsigned long kIspPowerCtrl = _IOWR('k', 50, unsigned int*);

constexpr uint32_t kIspCamAIdx = 7U;
constexpr uint32_t kIspCamsv0Idx = 10U;
constexpr uint32_t kIspCamsv1Idx = 11U;
constexpr uint32_t kIspIrqTypeCamA = 0U;
constexpr uint32_t kIspIrqTypeCamsv0 = 3U;
constexpr uint32_t kIspIrqTypeCamsv1 = 4U;
constexpr uint32_t kIspIrqClearNone = 0U;
constexpr uint32_t kIspIrqClearWait = 1U;
constexpr uint32_t kIspStSignalInt = 0U;
constexpr uint32_t kIspStDmaInt = 1U;

constexpr uint32_t kSeninfMapBaseReg = 0x1A004000U;
constexpr uint32_t kCamAInnerBaseAddr = 0x1A038000U;
constexpr uint32_t kSeninfMapLenReg = 0xA000U;
constexpr uint32_t kSeninfMapBaseAna = 0x11C80000U;
constexpr uint32_t kSeninfMapLenAna = 0x10000U;
constexpr uint32_t kIspRegRange = 0x8000U;
constexpr uint32_t kIspsvRegRange = 0x1000U;

constexpr uint32_t kSeninfCsiPort = 1U;
constexpr uint32_t kSeninfIdx = 2U;
constexpr uint32_t kSeninfPortStride = 0x1000U;
constexpr uint32_t kSeninfTopMuxCtrl0 = 0x0010U;
constexpr uint32_t kSeninfTopPhyCtlCsi0 = 0x0060U;
constexpr uint32_t kSeninfRegCtrl = 0x0200U;
constexpr uint32_t kSeninfRegCsi2Ctrl = 0x0210U;
constexpr uint32_t kSeninfCamMuxCtrl0 = 0x0400U;
constexpr uint32_t kSeninfCamMuxEn = 0x0410U;
constexpr uint32_t kSeninfCamMux0Opt = 0x0420U;
constexpr uint32_t kSeninfCamMuxIrqStatus = 0x04A8U;
constexpr uint32_t kSeninfCamMux0ChkCtl0 = 0x0500U;
constexpr uint32_t kSeninfCamMux0ChkRes = 0x0508U;
constexpr uint32_t kSeninfRegCsi2En = 0x0A00U;
constexpr uint32_t kSeninfRegCsi2Opt = 0x0A04U;
constexpr uint32_t kSeninfRegCsi2HdrMode0 = 0x0A08U;
constexpr uint32_t kSeninfRegCsi2ResyncCtrl = 0x0A10U;
constexpr uint32_t kSeninfRegCsi2S0DiCtrl = 0x0A20U;
constexpr uint32_t kSeninfRegCsi2S1DiCtrl = 0x0A24U;
constexpr uint32_t kSeninfRegCsi2S0ChCtrl = 0x0A60U;
constexpr uint32_t kSeninfRegCsi2S1ChCtrl = 0x0A64U;
constexpr uint32_t kSeninfCrcEccErr = 0x0AC8U;
constexpr uint32_t kSeninfCsi2PacketCnt = 0x0ADCU;
constexpr uint32_t kSeninfRegCsi2DgbCtrl = 0x0AE0U;
constexpr uint32_t kSeninfRegMuxCtrl0 = 0x0D00U;
constexpr uint32_t kSeninfRegMuxCtrl1 = 0x0D04U;
constexpr uint32_t kSeninfRegMuxCtrl2 = 0x0D08U;
constexpr uint32_t kSeninfRegMuxIrqStatus = 0x0D18U;
constexpr uint32_t kSeninfRegMuxSize = 0x0D30U;
constexpr uint32_t kSeninfRegMux1Ctrl0 = 0x1D00U;
constexpr uint32_t kSeninfRegMux1Ctrl1 = 0x1D04U;
constexpr uint32_t kSeninfRegMux1Ctrl2 = 0x1D08U;
constexpr uint32_t kSeninfRegMux1IrqStatus = 0x1D18U;
constexpr uint32_t kSeninfRegMux1Size = 0x1D30U;

constexpr uint32_t kMipiRxAnaPortStride = 0x4000U;
constexpr uint32_t kMipiRxAnaCsiAOff = 0x0000U;
constexpr uint32_t kMipiRxAnaCsiBOff = 0x1000U;
constexpr uint32_t kMipiRxAnaDphyOff = 0x2000U;
constexpr uint32_t kMipiRxAna00Csi = 0x0000U;
constexpr uint32_t kMipiRxAna04Csi = 0x0004U;
constexpr uint32_t kMipiRxAna08Csi = 0x0008U;
constexpr uint32_t kMipiRxAna0CCsi = 0x000CU;
constexpr uint32_t kMipiRxAna10Csi = 0x0010U;
constexpr uint32_t kMipiRxAna14Csi = 0x0014U;
constexpr uint32_t kMipiRxAna18Csi = 0x0018U;
constexpr uint32_t kMipiRxAna1CCsi = 0x001CU;
constexpr uint32_t kMipiRxAna20Csi = 0x0020U;
constexpr uint32_t kMipiRxAna24Csi = 0x0024U;
constexpr uint32_t kMipiRxAnaF0Csi = 0x00F0U;
constexpr uint32_t kMipiRxDphyLaneEn = 0x0000U;
constexpr uint32_t kMipiRxDphyLaneSel = 0x0004U;
constexpr uint32_t kMipiRxDphyTrail0 = 0x0010U;
constexpr uint32_t kMipiRxDphyTrail1 = 0x0014U;
constexpr uint32_t kMipiRxDphySettle0 = 0x0020U;
constexpr uint32_t kMipiRxDphySettle1 = 0x0024U;
constexpr uint32_t kMipiRxDphySettle2 = 0x0028U;
constexpr uint32_t kMipiRxDphySettle3 = 0x002CU;
constexpr uint32_t kSeninfDphySettleDef = 0x20U;
constexpr uint32_t kSeninfDphy4LaneSel = 0x80403102U;
constexpr uint32_t kSeninfDphy4LaneEn = 0x00000F01U;
constexpr uint32_t kSeninfAnaLanePwrMask = 0x003F0000U;
constexpr uint32_t kCamsvRegTgInterSt = 0x016CU;
constexpr uint32_t kCamARegTgInterSt = 0x1F3CU;

constexpr uint32_t kCamsvRegModuleEn = 0x0010U;
constexpr uint32_t kCamsvRegFmtSel = 0x0014U;
constexpr uint32_t kCamsvRegIntEn = 0x0018U;
constexpr uint32_t kCamsvRegIntStatus = 0x001CU;
constexpr uint32_t kCamsvRegSwCtl = 0x0020U;
constexpr uint32_t kCamsvRegFbcRcntInc = 0x002CU;
constexpr uint32_t kCamsvRegClkEn = 0x0030U;
constexpr uint32_t kCamsvRegPak = 0x004CU;
constexpr uint32_t kCamsvRegSpare0 = 0x0058U;
constexpr uint32_t kCamsvRegTgSenMode = 0x0130U;
constexpr uint32_t kCamsvRegTgVfCon = 0x0134U;
constexpr uint32_t kCamsvRegTgSenGrabPxl = 0x0138U;
constexpr uint32_t kCamsvRegTgSenGrabLin = 0x013CU;
constexpr uint32_t kCamsvRegImgoBaseAddr = 0x0420U;
constexpr uint32_t kCamsvRegImgoOfstAddr = 0x0428U;
constexpr uint32_t kCamsvRegImgoXsize = 0x0430U;
constexpr uint32_t kCamsvRegImgoYsize = 0x0434U;
constexpr uint32_t kCamsvRegImgoStride = 0x0438U;
constexpr uint32_t kCamsvRegImgoCon = 0x043CU;
constexpr uint32_t kCamsvRegImgoCon2 = 0x0440U;
constexpr uint32_t kCamsvRegImgoCon3 = 0x0444U;
constexpr uint32_t kCamsvRegImgoCrop = 0x0448U;
constexpr uint32_t kCamsvRegTgPathCfg = 0x02D0U;
constexpr uint32_t kCamsvRegDmaFhEn = 0x0800U;
constexpr uint32_t kCamsvRegFbcImgoCtl1 = 0x0A00U;
constexpr uint32_t kCamsvRegFbcImgoCtl2 = 0x0A04U;
constexpr uint32_t kCamsvImgoCon = 0x80000080U;
constexpr uint32_t kCamsvImgoCon2 = 0x00400030U;
constexpr uint32_t kCamsvImgoCon3 = 0x00200010U;
constexpr uint32_t kCamsvFbcEnable = (1U << 15) | (1U << 11) | (1U << 10);
constexpr uint32_t kCamsvTgSenModeTimeStp = (1U << 16);
constexpr uint32_t kCamsvIntVs1 = (1U << 0);
constexpr uint32_t kCamsvIntSwPass1Done = (1U << 12);

constexpr uint32_t kCamsvModTgEn = (1U << 0);
constexpr uint32_t kCamsvModPakEn = (1U << 2);
constexpr uint32_t kCamsvModImgoEn = (1U << 4);
constexpr uint32_t kCamsvModDbLoadSrc = (1U << 28);
constexpr uint32_t kCamsvModDbEn = (1U << 30);
constexpr uint32_t kCamsvFmtRaw8 = 0U;
constexpr uint32_t kCamsvFmtRaw10 = 1U;
constexpr uint32_t kCamsvPakRaw8 = 0x28U;
constexpr uint32_t kCamsvPakRaw10 = 0x29U;

constexpr uint32_t kCamsvIntExpdon = (1U << 3);
constexpr uint32_t kCamsvIntTgErr = (1U << 4);
constexpr uint32_t kCamsvIntTgGberr = (1U << 5);
constexpr uint32_t kCamsvIntSof = (1U << 6);
constexpr uint32_t kCamsvIntHwPass1Done = (1U << 11);
constexpr uint32_t kCamsvIntImgoErr = (1U << 16);
constexpr uint32_t kCamsvIntImgoOverrun = (1U << 17);
constexpr uint32_t kCamsvIntCaptureMask =
    kCamsvIntVs1 | kCamsvIntExpdon | kCamsvIntSof | kCamsvIntHwPass1Done | kCamsvIntSwPass1Done |
    kCamsvIntTgErr | kCamsvIntTgGberr | kCamsvIntImgoErr | kCamsvIntImgoOverrun;

constexpr uint32_t kCamARegCtlEn = 0x0004U;
constexpr uint32_t kCamARegCtlEn2 = 0x0008U;
constexpr uint32_t kCamARegCtlEn3 = 0x000CU;
constexpr uint32_t kCamARegCtlDmaEn = 0x0014U;
constexpr uint32_t kCamARegCtlDma2En = 0x0018U;
constexpr uint32_t kCamARegCtlSel = 0x0040U;
constexpr uint32_t kCamARegCtlSel2 = 0x0044U;
constexpr uint32_t kCamARegCtlFmtSel = 0x0048U;
constexpr uint32_t kCamARegCtlFmt2Sel = 0x004CU;
constexpr uint32_t kCamARegCtlMisc = 0x0054U;
constexpr uint32_t kCamARegCtlSwCtl = 0x007CU;
constexpr uint32_t kCamARegCtlTwinStatus = 0x00A8U;
constexpr uint32_t kCamARegCtlRawIntEn = 0x0100U;
constexpr uint32_t kCamARegCtlRawIntStatus = 0x0104U;
constexpr uint32_t kCamARegCtlRawInt2En = 0x0110U;
constexpr uint32_t kCamARegCtlRawInt2Status = 0x0114U;
constexpr uint32_t kCamARegCtlRawInt5En = 0x0140U;
constexpr uint32_t kCamARegCtlRawInt5Status = 0x0144U;
constexpr uint32_t kCamARegSepR1Ctl = 0x0380U;
constexpr uint32_t kCamARegSepR1Crop = 0x0384U;
constexpr uint32_t kCamARegSepR1Vsize = 0x0388U;
constexpr uint32_t kCamARegPakR1Cont = 0x0CC0U;
constexpr uint32_t kCamARegFbcImgoCtl1 = 0x0E00U;
constexpr uint32_t kCamARegTgSenMode = 0x1F00U;
constexpr uint32_t kCamARegTgVfCon = 0x1F04U;
constexpr uint32_t kCamARegTgSenGrabPxl = 0x1F08U;
constexpr uint32_t kCamARegTgSenGrabLin = 0x1F0CU;
constexpr uint32_t kCamARegCrpR3XPos = 0x2744U;
constexpr uint32_t kCamARegCrpR3YPos = 0x2748U;
constexpr uint32_t kCamARegImgoErrStat = 0x4068U;
constexpr uint32_t kCamARegDmaFhEn1 = 0x40BCU;
constexpr uint32_t kCamARegImgoBaseAddr = 0x4820U;
constexpr uint32_t kCamARegImgoOfstAddr = 0x4824U;
constexpr uint32_t kCamARegImgoDrs = 0x4828U;
constexpr uint32_t kCamARegImgoXsize = 0x482CU;
constexpr uint32_t kCamARegImgoYsize = 0x4830U;
constexpr uint32_t kCamARegImgoStride = 0x4834U;
constexpr uint32_t kCamARegImgoCon = 0x4838U;
constexpr uint32_t kCamARegImgoCon2 = 0x483CU;
constexpr uint32_t kCamARegImgoCon3 = 0x4840U;
constexpr uint32_t kCamARegImgoCrop = 0x4844U;

constexpr uint32_t kCamACtlEnMask = (1U << 0) | (1U << 1) | (1U << 2) | (1U << 19);
constexpr uint32_t kCamACtlDmaImgoR1 = (1U << 0);
constexpr uint32_t kCamACtlSelImgTg = (2U << 12);
constexpr uint32_t kCamACtlFmtRaw10P = (9U << 4) | (1U << 12);
constexpr uint32_t kCamACtlMiscDbEn = (1U << 4);
constexpr uint32_t kCamACtlMiscDbHold = (1U << 31);
constexpr uint32_t kCamASepR1SramDef = 0x000F0000U;
constexpr uint32_t kCamAIntSof = (1U << 6);
constexpr uint32_t kCamAIntCaptureMask =
    (1U << 3) | (1U << 4) | (1U << 5) | (1U << 6) | (1U << 23);
constexpr uint32_t kCamAInt2ImgoDone = (1U << 0);
constexpr uint32_t kCamAInt5ImgoErr = (1U << 0);

constexpr uint32_t kTgSenModeCmosEn = (1U << 0);
constexpr uint32_t kIsp6sImgoDrs = 0x84000400U;
constexpr uint32_t kIsp6sImgoCon = 0x80000600U;
constexpr uint32_t kIsp6sImgoCon2 = 0x03000300U;
constexpr uint32_t kIsp6sImgoCon3 = 0x01800180U;
constexpr uint32_t kIsp6sFbcReset = (1U << 8);

static_assert(sizeof(IspWaitIrqRaw) == 56U, "ISP_WAIT_IRQ_STRUCT ABI mismatch");
static_assert(sizeof(IspClearIrqRaw) == 16U, "ISP_CLEAR_IRQ_STRUCT ABI mismatch");
static_assert(sizeof(IspRegisterUserKeyRaw) == 36U, "ISP_REGISTER_USERKEY_STRUCT ABI mismatch");
static_assert(sizeof(AcdkSensorMclkRaw) == 12U, "ACDK_SENSOR_MCLK_STRUCT ABI mismatch");
#if defined(__LP64__)
static_assert(sizeof(CamMemDevIonNodeRaw) == 88U, "CAM_MEM_DEV_ION_NODE_STRUCT ABI mismatch");
static_assert(sizeof(CamCalInfoRaw) == 24U, "stCAM_CAL_INFO_STRUCT ABI mismatch");
static_assert(sizeof(AcdkSensorFeatureControlRaw) == 24U,
              "ACDK_SENSOR_FEATURECONTROL_STRUCT ABI mismatch");
static_assert(sizeof(AcdkSensorControlRaw) == 24U, "ACDK_SENSOR_CONTROL_STRUCT ABI mismatch");
#endif

std::string errnoMessage(const std::string& prefix, int err) {
    std::ostringstream oss;
    oss << prefix << " (errno=" << err << ": " << std::strerror(err) << ")";
    return oss.str();
}

uint32_t scenarioForMode(const SensorMode& mode) {
    switch (mode.id) {
        case 0U:
            return kScenarioPreview;
        case 1U:
            return kScenarioVideo;
        case 2U:
            return kScenarioCustom2;
        case 3U:
            return kScenarioHighSpeedVideo;
        case 4U:
            return kScenarioCustom1;
        default:
            return kScenarioPreview;
    }
}

class LinuxLegacyMtkTransport : public ILegacyMtkTransport {
  public:
    ~LinuxLegacyMtkTransport() override { closeNodes(); }

    Status openNodes(const LegacyMtkDevicePaths& paths) override {
        paths_ = paths;
        isp_fd_ = ::open(paths.isp_dev.c_str(), O_RDWR | O_CLOEXEC);
        int isp_err = isp_fd_ < 0 ? errno : 0;
        sensor_fd_ = ::open(paths.sensor_dev.c_str(), O_RDWR | O_CLOEXEC);
        int sensor_err = sensor_fd_ < 0 ? errno : 0;
        seninf_fd_ = ::open(paths.seninf_dev.c_str(), O_RDWR | O_CLOEXEC);
        int seninf_err = seninf_fd_ < 0 ? errno : 0;
        mem_fd_ = ::open(paths.mem_dev.c_str(), O_RDWR | O_CLOEXEC);
        af_fd_ = ::open(paths.af_dev.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (isp_fd_ < 0 || sensor_fd_ < 0 || seninf_fd_ < 0) {
            int err = isp_fd_ < 0 ? isp_err : (sensor_fd_ < 0 ? sensor_err : seninf_err);
            closeNodes();
            return Status::Error(ErrorCode::NotFound,
                                 errnoMessage("legacy MTK ISP6s nodes unavailable", err));
        }

        Status st = setMclk(true);
        if (!st.ok()) {
            closeNodes();
            return st;
        }

        st = probeAndOpenSensor();
        if (!st.ok()) {
            closeNodes();
            return st;
        }

        if (af_fd_ >= 0) {
            AfMotorNameRaw name{};
            const char drv[] = "DW9800WAF";
            std::copy_n(drv, sizeof(drv), reinterpret_cast<char*>(name.uMotorName));
            (void)ioctlRetry(af_fd_, kAfIocSetDrvName, &name);
            uint32_t init_flag = 1U;
            (void)ioctlRetry(af_fd_, kAfIocSetDrvInit, &init_flag);
        }

        return Status::Ok();
    }

    Status configureRoute(const SensorProfile& profile, const SensorMode& mode,
                          const LegacyCaptureRoute& route) override {
        configured_ = false;
        if (streaming_) {
            Status sst = setStreaming(false);
            if (!sst.ok()) {
                return sst;
            }
        }
        profile_ = profile;
        active_mode_ = mode;
        route_ = route;

        AcdkSensorExposureWindowRaw win{};
        win.ExposureWindowWidth = static_cast<uint16_t>(mode.width);
        win.ExposureWindowHeight = static_cast<uint16_t>(mode.height);
        win.ImageTargetWidth = static_cast<uint16_t>(mode.width);
        win.ImageTargetHeight = static_cast<uint16_t>(mode.height);

        AcdkSensorConfigRaw cfg{};
        cfg.ImageTargetWidth = static_cast<uint16_t>(mode.width);
        cfg.ImageTargetHeight = static_cast<uint16_t>(mode.height);

        AcdkSensorControlRaw ctrl{};
        ctrl.InvokeCamera = 0U;
        ctrl.ScenarioId = scenarioForMode(mode);
        ctrl.pImageWindow = &win;
        ctrl.pSensorConfigData = &cfg;
        if (ioctlRetry(sensor_fd_, kImgSensorIocControl, &ctrl) < 0) {
            return Status::Error(ErrorCode::HardwareError,
                                 errnoMessage("KDIMGSENSORIOC_X_CONTROL failed", errno));
        }

        uint64_t zero = 0ULL;
        (void)sensorFeatureControl(kSensorFeatureSetStreamingSuspend, &zero, sizeof(zero));

        if (test_pattern_enabled_) {
            uint64_t tp = 1ULL;
            (void)sensorFeatureControl(kSensorFeatureSetTestPattern, &tp, sizeof(tp));
        }

        Status bst = allocateDmaBufferPool(&dma_bufs_, route.image_size_bytes, "mindone_open_raw");
        if (!bst.ok()) {
            return bst;
        }
        if (route.pdaf_routed && !route.uses_cam_a_pure_raw && mode.pdaf_width_bytes > 0U &&
            mode.pdaf_height_lines > 0U) {
            const uint32_t pdaf_bytes = mode.pdaf_width_bytes * mode.pdaf_height_lines;
            Status pst = allocateDmaBufferPool(&pdaf_dma_bufs_, pdaf_bytes, "mindone_open_pd");
            if (!pst.ok()) {
                releaseDmaBufferPool(&pdaf_dma_bufs_);
            }
        } else {
            releaseDmaBufferPool(&pdaf_dma_bufs_);
        }
        configured_ = true;
        return Status::Ok();
    }

    Status setStreaming(bool enable) override {
        if (enable == streaming_) {
            return Status::Ok();
        }
        if (enable) {
            if (!configured_) {
                return Status::Error(ErrorCode::InvalidState, "legacy route not configured");
            }
            return startHardwareStreaming();
        }
        stopHardwareStreaming();
        return Status::Ok();
    }

    Status moveVcm(uint16_t code) override {
        if (af_fd_ < 0) {
            return Status::Error(ErrorCode::NotFound, "MAINAF device not open");
        }
        unsigned long target = static_cast<unsigned long>(std::min<uint16_t>(code, 1023U));
        if (ioctlRetry(af_fd_, kAfIocMoveTo, target) < 0) {
            return Status::Error(ErrorCode::HardwareError,
                                 errnoMessage("AFIOC_T_MOVETO failed", errno));
        }
        return Status::Ok();
    }

    Status readEeprom(uint16_t offset, size_t len, std::vector<uint8_t>* out) override {
        if (!out || len == 0) {
            return Status::Error(ErrorCode::InvalidArgument, "invalid EEPROM read request");
        }
        std::ifstream nvmem(paths_.nvmem_eeprom_path, std::ios::binary);
        if (nvmem.is_open()) {
            nvmem.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
            out->resize(len);
            nvmem.read(reinterpret_cast<char*>(out->data()), static_cast<std::streamsize>(len));
            if (nvmem.gcount() == static_cast<std::streamsize>(len)) {
                return Status::Ok();
            }
        }
        int eeprom_fd = ::open(paths_.eeprom_dev.c_str(), O_RDWR | O_CLOEXEC);
        if (eeprom_fd < 0) {
            return Status::Error(ErrorCode::NotFound,
                                 errnoMessage("EEPROM NVMEM and CAM_CAL_DRV unavailable", errno));
        }
        out->assign(len, 0U);
        CamCalInfoRaw req{};
        req.u4Offset = offset;
        req.u4Length = static_cast<uint32_t>(len);
        req.sensorID = sensor_id_ != 0U ? sensor_id_ : 0x0766U;
        req.deviceID = 1U;
        req.pu1Params = out->data();
        int ret = ioctlRetry(eeprom_fd, kCamCalIocGRead, &req);
        int saved_err = errno;
        ::close(eeprom_fd);
        if (ret < 0) {
            return Status::Error(ErrorCode::HardwareError,
                                 errnoMessage("CAM_CALIOC_G_READ failed", saved_err));
        }
        return Status::Ok();
    }

    Status setTestPattern(bool enable) override {
        test_pattern_enabled_ = enable;
        if (sensor_fd_ >= 0 && sensor_opened_) {
            uint64_t val = enable ? 1ULL : 0ULL;
            Status st = sensorFeatureControl(kSensorFeatureSetTestPattern, &val, sizeof(val));
            if (!st.ok()) {
                return st;
            }
        }
        return Status::Ok();
    }

    Status applyExposure(uint64_t exposure_ns, float analog_gain) override {
        if (sensor_fd_ < 0 || !sensor_opened_) {
            return Status::Error(ErrorCode::InvalidState, "sensor not open");
        }
        uint64_t line_time = active_mode_.line_time_ns > 0ULL ? active_mode_.line_time_ns : 11349ULL;
        uint64_t lines = std::clamp<uint64_t>(exposure_ns / line_time, 30ULL, 65000ULL);
        Status st = sensorFeatureControl(kSensorFeatureSetEshutter, &lines, sizeof(lines));
        if (!st.ok()) {
            return st;
        }
        const float safe_gain = std::isfinite(analog_gain) ? analog_gain : 1.0f;
        uint64_t gain_q6 = static_cast<uint64_t>(
            std::clamp(std::lround(static_cast<double>(safe_gain) * 64.0), 64L, 4096L));
        st = sensorFeatureControl(kSensorFeatureSetGain, &gain_q6, sizeof(gain_q6));
        if (!st.ok()) {
            return st;
        }
        current_exposure_ns_ = lines * line_time;
        current_analog_gain_ = static_cast<float>(gain_q6) / 64.0f;
        pending_exposure_ns_ = current_exposure_ns_;
        pending_analog_gain_ = current_analog_gain_;
        if (!streaming_) {
            exp_pipe_ns_[0] = pending_exposure_ns_;
            exp_pipe_ns_[1] = pending_exposure_ns_;
            exp_pipe_gain_[0] = pending_analog_gain_;
            exp_pipe_gain_[1] = pending_analog_gain_;
        }
        return Status::Ok();
    }

    Status queryDiagnostics(LegacySensorDiag* out_diag) override {
        if (!out_diag) {
            return Status::Error(ErrorCode::InvalidArgument, "out_diag is null");
        }
        *out_diag = {};
        out_diag->sensor_id = sensor_id_;
        out_diag->driver_name = driver_name_;
        out_diag->test_pattern_enabled = test_pattern_enabled_;
        if (!dma_bufs_.empty()) {
            out_diag->mapped_iova = dma_bufs_[0].iova;
            out_diag->mapped_size = dma_bufs_[0].alloc_size;
        }
        if (sensor_fd_ >= 0 && sensor_opened_) {
            uint32_t temp_raw = 0U;
            if (sensorFeatureControl(kSensorFeatureGetTemperatureValue, &temp_raw,
                                     sizeof(temp_raw))
                    .ok()) {
                out_diag->temperature_c = static_cast<float>(static_cast<int32_t>(temp_raw));
            }
        }
        if (seninf_regs_ != nullptr) {
            volatile uint8_t* pbase = seninf_regs_ + kSeninfIdx * kSeninfPortStride;
            uint32_t cam_mux = route_.uses_cam_a_pure_raw ? 0U : 5U;
            out_diag->seninf_crc_ecc_err = mmioRead32(pbase, kSeninfCrcEccErr);
            out_diag->seninf_pkt_cnt = mmioRead32(pbase, kSeninfCsi2PacketCnt);
            out_diag->seninf_mux_size = mmioRead32(seninf_regs_, kSeninfRegMuxSize);
            out_diag->cam_mux_chk_res =
                mmioRead32(seninf_regs_, kSeninfCamMux0ChkRes + cam_mux * 0x10U);
            out_diag->seninf_mux1_size = mmioRead32(seninf_regs_, kSeninfRegMux1Size);
            out_diag->cam_mux6_chk_res =
                mmioRead32(seninf_regs_, kSeninfCamMux0ChkRes + 6U * 0x10U);
            out_diag->pdaf_streaming = pdaf_streaming_;
        }
        return Status::Ok();
    }

    Status captureFrame(const SensorProfile& profile, const SensorMode& mode, uint64_t seq,
                        uint16_t vcm_code, CapturedFrame* out_frame) override {
        if (!streaming_ || !out_frame || !isp_regs_ || dma_bufs_.size() < kNumDmaBufs) {
            return Status::Error(ErrorCode::InvalidState, "legacy transport not streaming");
        }

        const uint32_t irq_type = route_.uses_cam_a_pure_raw ? kIspIrqTypeCamA : kIspIrqTypeCamsv0;
        const uint32_t done_st_type = route_.uses_cam_a_pure_raw ? kIspStDmaInt : kIspStSignalInt;
        const uint32_t done_bit =
            route_.uses_cam_a_pure_raw ? kCamAInt2ImgoDone : kCamsvIntHwPass1Done;
        const uint32_t sof_bit = route_.uses_cam_a_pure_raw ? kCamAIntSof : kCamsvIntSof;

        Status st = waitIspIrq(irq_type, done_st_type, done_bit, kIspIrqClearNone, 1500U);
        if (!st.ok()) {
            std::ostringstream diag;
            diag << st.message;
            if (isp_regs_ && route_.uses_cam_a_pure_raw) {
                DmaBufSyncRaw dbg_sync{kDmaBufSyncStart | kDmaBufSyncRead};
                (void)::ioctl(dma_bufs_[0].dmabuf_fd, kDmaBufIocSync, &dbg_sync);
                uint32_t nz = 0U;
                const uint8_t* b0 = dma_bufs_[0].cpu_ptr;
                const size_t nchk = std::min<size_t>(dma_bufs_[0].alloc_size, 1048576U);
                for (size_t k = 0; k < nchk; ++k) {
                    if (b0[k] != 0U) {
                        ++nz;
                    }
                }
                DmaBufSyncRaw dbg_end{kDmaBufSyncEnd | kDmaBufSyncRead};
                (void)::ioctl(dma_bufs_[0].dmabuf_fd, kDmaBufIocSync, &dbg_end);
                diag << " [int=0x" << std::hex << mmioRead32(isp_regs_, kCamARegCtlRawIntStatus)
                     << " int2=0x" << mmioRead32(isp_regs_, kCamARegCtlRawInt2Status)
                     << " int5=0x" << mmioRead32(isp_regs_, kCamARegCtlRawInt5Status)
                     << " imgo_err=0x" << mmioRead32(isp_regs_, kCamARegImgoErrStat)
                     << " tg_st=0x" << mmioRead32(isp_regs_, kCamARegTgInterSt)
                     << " en=0x" << mmioRead32(isp_regs_, kCamARegCtlEn)
                     << " dma=0x" << mmioRead32(isp_regs_, kCamARegCtlDmaEn)
                     << " sel=0x" << mmioRead32(isp_regs_, kCamARegCtlSel)
                     << " fmt=0x" << mmioRead32(isp_regs_, kCamARegCtlFmtSel)
                     << " fh=0x" << mmioRead32(isp_regs_, kCamARegDmaFhEn1)
                     << " nz=" << std::dec << nz;
                void* ip = ::mmap(nullptr, kIspRegRange, PROT_READ | PROT_WRITE, MAP_SHARED,
                                  isp_fd_, static_cast<off_t>(kCamAInnerBaseAddr));
                if (ip != MAP_FAILED) {
                    volatile uint8_t* inr = static_cast<volatile uint8_t*>(ip);
                    diag << " in_en=0x" << std::hex << mmioRead32(inr, kCamARegCtlEn)
                         << " in_dma=0x" << mmioRead32(inr, kCamARegCtlDmaEn)
                         << " in_base=0x" << mmioRead32(inr, kCamARegImgoBaseAddr)
                         << " in_xs=0x" << mmioRead32(inr, kCamARegImgoXsize)
                         << " in_ys=0x" << mmioRead32(inr, kCamARegImgoYsize);
                    ::munmap(ip, kIspRegRange);
                }
                diag << "]";
            } else if (isp_regs_) {
                DmaBufSyncRaw dbg_sync{kDmaBufSyncStart | kDmaBufSyncRead};
                (void)::ioctl(dma_bufs_[0].dmabuf_fd, kDmaBufIocSync, &dbg_sync);
                uint32_t nz = 0U;
                size_t last_nz = 0U;
                const uint8_t* b0 = dma_bufs_[0].cpu_ptr;
                const size_t nchk = std::min<size_t>(dma_bufs_[0].alloc_size, 1048576U);
                for (size_t k = 0; k < nchk; ++k) {
                    if (b0[k] != 0U) {
                        ++nz;
                        last_nz = k;
                    }
                }
                DmaBufSyncRaw dbg_end{kDmaBufSyncEnd | kDmaBufSyncRead};
                (void)::ioctl(dma_bufs_[0].dmabuf_fd, kDmaBufIocSync, &dbg_end);
                diag << " [sv_st=0x" << std::hex << mmioRead32(isp_regs_, kCamsvRegIntStatus)
                     << " mod=0x" << mmioRead32(isp_regs_, kCamsvRegModuleEn)
                     << " ien=0x" << mmioRead32(isp_regs_, kCamsvRegIntEn)
                     << " clk=0x" << mmioRead32(isp_regs_, kCamsvRegClkEn)
                     << " pak=0x" << mmioRead32(isp_regs_, kCamsvRegPak)
                     << " sen=0x" << mmioRead32(isp_regs_, kCamsvRegTgSenMode)
                     << " vf=0x" << mmioRead32(isp_regs_, kCamsvRegTgVfCon)
                     << " tg68=0x" << mmioRead32(isp_regs_, 0x0168U)
                     << " tg_st=0x" << mmioRead32(isp_regs_, kCamsvRegTgInterSt)
                     << " d400=0x" << mmioRead32(isp_regs_, 0x0400U)
                     << " d404=0x" << mmioRead32(isp_regs_, 0x0404U)
                     << " d418=0x" << mmioRead32(isp_regs_, 0x0418U)
                     << " base=0x" << mmioRead32(isp_regs_, kCamsvRegImgoBaseAddr)
                     << " fbc1=0x" << mmioRead32(isp_regs_, kCamsvRegFbcImgoCtl1)
                     << " fbc2=0x" << mmioRead32(isp_regs_, kCamsvRegFbcImgoCtl2)
                     << " nz=" << std::dec << nz << " last_nz=" << last_nz
                     << " b0=" << std::hex << static_cast<uint32_t>(b0[0]) << ","
                     << static_cast<uint32_t>(b0[1]) << "," << static_cast<uint32_t>(b0[2]) << ","
                     << static_cast<uint32_t>(b0[3]);
                if (seninf_regs_) {
                    volatile uint8_t* pbase = seninf_regs_ + kSeninfIdx * kSeninfPortStride;
                    diag << " pkt=0x" << mmioRead32(pbase, kSeninfCsi2PacketCnt)
                         << " mux_irq=0x" << mmioRead32(seninf_regs_, kSeninfRegMuxIrqStatus)
                         << " cm_irq=0x" << mmioRead32(seninf_regs_, kSeninfCamMuxIrqStatus)
                         << " mux_sz=0x" << mmioRead32(seninf_regs_, kSeninfRegMuxSize);
                }
                diag << "]";
            }
            return Status::Error(st.code, diag.str());
        }
        const uint32_t ready_buf = active_buf_;
        const uint64_t frame_ts = last_sof_ns_ != 0ULL ? last_sof_ns_ : boottimeNs();

        bool pdaf_ready = false;
        uint32_t ready_pdaf_buf = pdaf_active_buf_;
        if (pdaf_streaming_ && pdaf_dma_bufs_.size() >= kNumDmaBufs) {
            if (waitIspIrq(kIspIrqTypeCamsv1, kIspStSignalInt, kCamsvIntHwPass1Done,
                           kIspIrqClearNone, 300U)
                    .ok()) {
                pdaf_ready = true;
                ready_pdaf_buf = pdaf_active_buf_;
            }
        }

        st = waitIspIrq(irq_type, kIspStSignalInt, sof_bit, kIspIrqClearNone, 1500U);
        if (!st.ok()) {
            return st;
        }
        last_sof_ns_ = boottimeNs();

        const uint32_t next_shadow = (shadow_buf_ + 1U) % kNumDmaBufs;
        writeImgoBaseAddr(dma_bufs_[next_shadow].iova);
        active_buf_ = shadow_buf_;
        shadow_buf_ = next_shadow;

        if (pdaf_streaming_ && pdaf_dma_bufs_.size() >= kNumDmaBufs) {
            if (waitIspIrq(kIspIrqTypeCamsv1, kIspStSignalInt, kCamsvIntSof, kIspIrqClearNone,
                           300U)
                    .ok()) {
                const uint32_t next_pdaf_shadow = (pdaf_shadow_buf_ + 1U) % kNumDmaBufs;
                writePdafImgoBaseAddr(pdaf_dma_bufs_[next_pdaf_shadow].iova);
                pdaf_active_buf_ = pdaf_shadow_buf_;
                pdaf_shadow_buf_ = next_pdaf_shadow;
            }
        }

        const DmaBuffer& buf = dma_bufs_[ready_buf];
        DmaBufSyncRaw sync_start{kDmaBufSyncStart | kDmaBufSyncRead};
        (void)ioctlRetry(buf.dmabuf_fd, kDmaBufIocSync, &sync_start);

        RawImage& raw = out_frame->raw;
        raw.width = mode.width;
        raw.height = mode.height;
        const uint32_t bin_x = mode.width > 0U ? std::max(1U, mode.crop.width / mode.width) : 1U;
        const uint32_t bin_y = mode.height > 0U ? std::max(1U, mode.crop.height / mode.height) : 1U;
        raw.sensor_full_width = std::max(mode.width, profile.full_width / bin_x);
        raw.sensor_full_height = std::max(mode.height, profile.full_height / bin_y);
        raw.sensor_crop_x = mode.crop.x / bin_x;
        raw.sensor_crop_y = mode.crop.y / bin_y;
        raw.bit_depth = mode.bit_depth;
        raw.cfa = mode.cfa;
        raw.is_quad_bayer = false;
        raw.black_level = profile.black_level;
        raw.white_level = profile.white_level;

        Status ust = unpackMtkRaw10(buf.cpu_ptr, route_.image_size_bytes, mode.width, mode.height,
                                    route_.bytes_per_line, &raw.pixels);

        DmaBufSyncRaw sync_end{kDmaBufSyncEnd | kDmaBufSyncRead};
        (void)ioctlRetry(buf.dmabuf_fd, kDmaBufIocSync, &sync_end);

        if (!ust.ok()) {
            return ust;
        }

        out_frame->sequence = seq;
        out_frame->sof_boottime_ns = frame_ts;
        out_frame->mode_id = mode.id;
        out_frame->vcm_code = vcm_code;
        out_frame->exposure_ns = exp_pipe_ns_[0];
        out_frame->analog_gain = exp_pipe_gain_[0];
        exp_pipe_ns_[0] = exp_pipe_ns_[1];
        exp_pipe_ns_[1] = pending_exposure_ns_;
        exp_pipe_gain_[0] = exp_pipe_gain_[1];
        exp_pipe_gain_[1] = pending_analog_gain_;
        out_frame->accel_mps2 = {0.0f, 9.81f, 0.0f};
        out_frame->gyro_rps = {0.0f, 0.0f, 0.0f};
        out_frame->pdaf = {};
        if (pdaf_ready && ready_pdaf_buf < pdaf_dma_bufs_.size()) {
            const DmaBuffer& pbuf = pdaf_dma_bufs_[ready_pdaf_buf];
            const size_t plen =
                static_cast<size_t>(mode.pdaf_width_bytes) * mode.pdaf_height_lines;
            DmaBufSyncRaw ps_start{kDmaBufSyncStart | kDmaBufSyncRead};
            (void)ioctlRetry(pbuf.dmabuf_fd, kDmaBufIocSync, &ps_start);
#if !defined(__ANDROID__)
            if (!pdaf_dumped_once_) {
                if (const char* dump_path = std::getenv("MINDONE_DUMP_PDAF_PATH");
                    dump_path && dump_path[0] != '\0') {
                    std::ofstream df(dump_path, std::ios::binary | std::ios::trunc);
                    if (df.is_open()) {
                        df.write(reinterpret_cast<const char*>(pbuf.cpu_ptr),
                                 static_cast<std::streamsize>(
                                     std::min<size_t>(plen, pbuf.alloc_size)));
                        pdaf_dumped_once_ = true;
                    }
                }
            }
#endif
            decodePdafCenterRoi(pbuf.cpu_ptr, std::min<size_t>(plen, pbuf.alloc_size),
                                mode.pdaf_width_bytes, mode.pdaf_height_lines, &out_frame->pdaf);
            DmaBufSyncRaw ps_end{kDmaBufSyncEnd | kDmaBufSyncRead};
            (void)ioctlRetry(pbuf.dmabuf_fd, kDmaBufIocSync, &ps_end);
        }
        return Status::Ok();
    }

    void closeNodes() override {
        if (streaming_) {
            stopHardwareStreaming();
        }
        releaseDmaBufferPool(&dma_bufs_);
        releaseDmaBufferPool(&pdaf_dma_bufs_);
        unmapHardware();
        if (sensor_fd_ >= 0 && sensor_opened_) {
            uint64_t zero = 0ULL;
            (void)sensorFeatureControl(kSensorFeatureSetStreamingSuspend, &zero, sizeof(zero));
            (void)sensorFeatureControl(kSensorFeatureClose, &zero, sizeof(zero));
            sensor_opened_ = false;
        }
        if (seninf_fd_ >= 0 && mclk_enabled_) {
            (void)setMclk(false);
        }
        auto closeFd = [](int& fd) {
            if (fd >= 0) {
                ::close(fd);
                fd = -1;
            }
        };
        closeFd(af_fd_);
        closeFd(mem_fd_);
        closeFd(seninf_fd_);
        closeFd(sensor_fd_);
        closeFd(isp_fd_);
        irq_user_key_ = -1;
        configured_ = false;
        streaming_ = false;
    }

  private:
    static constexpr uint32_t kNumDmaBufs = 3U;

    struct DmaBuffer {
        int dmabuf_fd = -1;
        uint8_t* cpu_ptr = nullptr;
        uint32_t alloc_size = 0;
        uint64_t iova = 0;
        bool iova_mapped = false;
    };

    Status setMclk(bool enable) {
        if (seninf_fd_ < 0) {
            return Status::Error(ErrorCode::InvalidState, "seninf fd not open");
        }
        AcdkSensorMclkRaw mclk{};
        mclk.on = enable ? 1U : 0U;
        mclk.freq = 24U;
        mclk.TG = 0U;
        if (ioctlRetry(seninf_fd_, kSeninfIocSetMclkPll, &mclk) < 0) {
            return Status::Error(ErrorCode::HardwareError,
                                 errnoMessage("KDSENINFIOC_X_SET_MCLK_PLL failed", errno));
        }
        mclk_enabled_ = enable;
        return Status::Ok();
    }

    Status sensorFeatureControl(uint32_t feature_id, void* para, uint32_t para_len) {
        if (sensor_fd_ < 0) {
            return Status::Error(ErrorCode::InvalidState, "kd_camera_hw not open");
        }
        uint32_t len = para_len;
        AcdkSensorFeatureControlRaw req{};
        req.InvokeCamera = 0U;
        req.FeatureId = feature_id;
        req.pFeaturePara = static_cast<uint8_t*>(para);
        req.pFeatureParaLen = &len;
        if (ioctlRetry(sensor_fd_, kImgSensorIocFeatureControl, &req) < 0) {
            std::ostringstream oss;
            oss << "KDIMGSENSORIOC_X_FEATURECONCTROL id=" << feature_id;
            return Status::Error(ErrorCode::HardwareError, errnoMessage(oss.str(), errno));
        }
        return Status::Ok();
    }

    Status probeAndOpenSensor() {
        std::array<uint8_t, 64> drv_buf{};
        Status st = sensorFeatureControl(kSensorFeatureSetDriver, drv_buf.data(),
                                         static_cast<uint32_t>(drv_buf.size()));
        if (!st.ok()) {
            return st;
        }
        std::memcpy(&sensor_id_, drv_buf.data(), sizeof(uint32_t));
        char name_buf[33]{};
        std::memcpy(name_buf, drv_buf.data() + sizeof(uint32_t), 32U);
        driver_name_ = name_buf;
        if (sensor_id_ == 0U) {
            return Status::Error(ErrorCode::NotFound,
                                 "SENSOR_FEATURE_SET_DRIVER returned empty sensor id");
        }

        uint64_t dummy = 0ULL;
        st = sensorFeatureControl(kSensorFeatureOpen, &dummy, sizeof(dummy));
        if (!st.ok()) {
            return st;
        }
        sensor_opened_ = true;
        return Status::Ok();
    }

    static void decodePdafCenterRoi(const uint8_t* data, size_t len, uint32_t stride_bytes,
                                    uint32_t height_lines, PdafRoiSamples* out) {
        if (!data || !out || stride_bytes < 40U || height_lines < 8U ||
            len < static_cast<size_t>(stride_bytes) * height_lines) {
            return;
        }
        const uint32_t groups = stride_bytes / 5U;
        const uint32_t total_px = groups * 4U;
        const uint32_t total_pairs = total_px / 2U;
        if (total_pairs < 32U) {
            return;
        }
        const uint32_t roi_w = std::min<uint32_t>(128U, total_pairs & ~1U);
        const uint32_t roi_h = std::min<uint32_t>(64U, height_lines);
        const uint32_t pair_x0 = ((total_pairs - roi_w) / 2U) & ~1U;
        const uint32_t row_y0 = (height_lines - roi_h) / 2U;
        out->width = roi_w;
        out->height = roi_h;
        out->dcc_coeff = 18.0f;
        out->left.resize(static_cast<size_t>(roi_w) * roi_h);
        out->right.resize(static_cast<size_t>(roi_w) * roi_h);
        constexpr float kPdafBlack = 64.0f;
        constexpr float kInvSpan = 1.0f / (1023.0f - kPdafBlack);
        for (uint32_t ry = 0; ry < roi_h; ++ry) {
            const uint8_t* row = data + static_cast<size_t>(row_y0 + ry) * stride_bytes;
            const size_t dst_row = static_cast<size_t>(ry) * roi_w;
            for (uint32_t rx = 0; rx < roi_w; rx += 2U) {
                const uint32_t grp = (pair_x0 + rx) / 2U;
                const uint8_t* g = row + static_cast<size_t>(grp) * 5U;
                const uint8_t lsb = g[4];
                const uint16_t p0 =
                    static_cast<uint16_t>((static_cast<uint16_t>(g[0]) << 2U) | (lsb & 0x03U));
                const uint16_t p1 =
                    static_cast<uint16_t>((static_cast<uint16_t>(g[1]) << 2U) | ((lsb >> 2U) & 0x03U));
                const uint16_t p2 =
                    static_cast<uint16_t>((static_cast<uint16_t>(g[2]) << 2U) | ((lsb >> 4U) & 0x03U));
                const uint16_t p3 =
                    static_cast<uint16_t>((static_cast<uint16_t>(g[3]) << 2U) | ((lsb >> 6U) & 0x03U));
                out->left[dst_row + rx] = std::max(0.0f, static_cast<float>(p0) - kPdafBlack) * kInvSpan;
                out->right[dst_row + rx] = std::max(0.0f, static_cast<float>(p1) - kPdafBlack) * kInvSpan;
                out->left[dst_row + rx + 1U] = std::max(0.0f, static_cast<float>(p2) - kPdafBlack) * kInvSpan;
                out->right[dst_row + rx + 1U] = std::max(0.0f, static_cast<float>(p3) - kPdafBlack) * kInvSpan;
            }
        }
    }

    bool wantPdaf() const {
        return route_.pdaf_routed && !route_.uses_cam_a_pure_raw && camsv3_regs_ != nullptr &&
               pdaf_dma_bufs_.size() == kNumDmaBufs && active_mode_.pdaf_width_bytes > 0U &&
               active_mode_.pdaf_height_lines > 0U;
    }

    Status allocateDmaBufferPool(std::vector<DmaBuffer>* pool, uint32_t image_size_bytes,
                                 const char* tag) {
        if (!pool || mem_fd_ < 0) {
            return Status::Error(ErrorCode::NotFound, "/dev/camera-mem not open");
        }
        constexpr uint32_t kMaxDmaImageBytes = 256U * 1024U * 1024U;
        if (image_size_bytes == 0U || image_size_bytes > kMaxDmaImageBytes) {
            return Status::Error(ErrorCode::InvalidArgument, "DMA image buffer size out of bounds");
        }
        const uint32_t alloc_size = (image_size_bytes + 4095U) & ~4095U;
        if (pool->size() == kNumDmaBufs && (*pool)[0].alloc_size == alloc_size) {
            return Status::Ok();
        }
        releaseDmaBufferPool(pool);

        int heap_fd = ::open(paths_.dma_heap_dev.c_str(), O_RDWR | O_CLOEXEC);
        if (heap_fd < 0) {
            heap_fd = ::open(paths_.dma_heap_fallback_dev.c_str(), O_RDWR | O_CLOEXEC);
        }
        if (heap_fd < 0) {
            return Status::Error(ErrorCode::NotFound,
                                 errnoMessage("DMA heap open failed", errno));
        }

        pool->reserve(kNumDmaBufs);
        for (uint32_t i = 0; i < kNumDmaBufs; ++i) {
            DmaHeapAllocationDataRaw alloc{};
            alloc.len = alloc_size;
            alloc.fd_flags = O_RDWR | O_CLOEXEC;
            alloc.heap_flags = 0U;
            if (ioctlRetry(heap_fd, kDmaHeapIocAlloc, &alloc) < 0) {
                int err = errno;
                ::close(heap_fd);
                releaseDmaBufferPool(pool);
                return Status::Error(ErrorCode::HardwareError,
                                     errnoMessage("DMA_HEAP_IOCTL_ALLOC failed", err));
            }
            DmaBuffer b;
            b.dmabuf_fd = static_cast<int>(alloc.fd);
            b.alloc_size = alloc_size;

            void* mapped = ::mmap(nullptr, alloc_size, PROT_READ | PROT_WRITE, MAP_SHARED,
                                  b.dmabuf_fd, 0);
            if (mapped == MAP_FAILED) {
                int err = errno;
                ::close(b.dmabuf_fd);
                ::close(heap_fd);
                releaseDmaBufferPool(pool);
                return Status::Error(ErrorCode::HardwareError,
                                     errnoMessage("dma-buf mmap failed", err));
            }
            b.cpu_ptr = static_cast<uint8_t*>(mapped);

            CamMemDevIonNodeRaw node{};
            node.memID = b.dmabuf_fd;
            const size_t tlen = std::min<size_t>(std::strlen(tag), sizeof(node.username) - 1U);
            std::copy_n(tag, tlen, node.username);
            node.username[tlen] = '\0';
            node.need_sec_handle = false;
            if (ioctlRetry(mem_fd_, kCamMemIonMapPa, &node) < 0 || node.dma_pa == 0ULL) {
                int err = errno;
                ::munmap(b.cpu_ptr, b.alloc_size);
                ::close(b.dmabuf_fd);
                ::close(heap_fd);
                releaseDmaBufferPool(pool);
                return Status::Error(ErrorCode::HardwareError,
                                     errnoMessage("CAM_MEM_ION_MAP_PA failed", err));
            }
            b.iova = node.dma_pa;
            b.iova_mapped = true;
            pool->push_back(b);
        }
        ::close(heap_fd);
        return Status::Ok();
    }

    void releaseDmaBufferPool(std::vector<DmaBuffer>* pool) {
        if (!pool) {
            return;
        }
        for (auto& b : *pool) {
            if (b.iova_mapped && mem_fd_ >= 0 && b.dmabuf_fd >= 0) {
                CamMemDevIonNodeRaw node{};
                node.memID = b.dmabuf_fd;
                node.dma_pa = b.iova;
                (void)ioctlRetry(mem_fd_, kCamMemIonUnmapPa, &node);
                b.iova_mapped = false;
            }
            if (b.cpu_ptr != nullptr && b.alloc_size > 0U) {
                ::munmap(b.cpu_ptr, b.alloc_size);
                b.cpu_ptr = nullptr;
            }
            if (b.dmabuf_fd >= 0) {
                ::close(b.dmabuf_fd);
                b.dmabuf_fd = -1;
            }
        }
        pool->clear();
    }

    Status mapHardware() {
        if (seninf_regs_ == nullptr) {
            void* p = ::mmap(nullptr, kSeninfMapLenReg, PROT_READ | PROT_WRITE, MAP_SHARED,
                             seninf_fd_, static_cast<off_t>(kSeninfMapBaseReg));
            if (p == MAP_FAILED) {
                return Status::Error(ErrorCode::HardwareError,
                                     errnoMessage("mmap SENINF regs failed", errno));
            }
            seninf_regs_ = static_cast<volatile uint8_t*>(p);
        }
        if (ana_regs_ == nullptr) {
            void* p = ::mmap(nullptr, kSeninfMapLenAna, PROT_READ | PROT_WRITE, MAP_SHARED,
                             seninf_fd_, static_cast<off_t>(kSeninfMapBaseAna));
            if (p == MAP_FAILED) {
                return Status::Error(ErrorCode::HardwareError,
                                     errnoMessage("mmap MIPI_RX ANA regs failed", errno));
            }
            ana_regs_ = static_cast<volatile uint8_t*>(p);
        }
        const uint32_t target_base = route_.uses_cam_a_pure_raw ? kCamABaseAddr : kCamsv2BaseAddr;
        const size_t target_len = route_.uses_cam_a_pure_raw ? kIspRegRange : kIspsvRegRange;
        if (isp_regs_ != nullptr && (isp_mapped_base_ != target_base || isp_mapped_len_ != target_len)) {
            ::munmap(const_cast<uint8_t*>(isp_regs_), isp_mapped_len_);
            isp_regs_ = nullptr;
            isp_mapped_base_ = 0U;
            isp_mapped_len_ = 0U;
        }
        if (isp_regs_ == nullptr) {
            void* p = ::mmap(nullptr, target_len, PROT_READ | PROT_WRITE, MAP_SHARED, isp_fd_,
                             static_cast<off_t>(target_base));
            if (p == MAP_FAILED) {
                return Status::Error(ErrorCode::HardwareError,
                                     errnoMessage("mmap camera-isp regs failed", errno));
            }
            isp_regs_ = static_cast<volatile uint8_t*>(p);
            isp_mapped_base_ = target_base;
            isp_mapped_len_ = target_len;
        }
        if (route_.pdaf_routed && !route_.uses_cam_a_pure_raw && camsv3_regs_ == nullptr) {
            void* p = ::mmap(nullptr, kIspsvRegRange, PROT_READ | PROT_WRITE, MAP_SHARED, isp_fd_,
                             static_cast<off_t>(kCamsv3BaseAddr));
            if (p != MAP_FAILED) {
                camsv3_regs_ = static_cast<volatile uint8_t*>(p);
            }
        }
        return Status::Ok();
    }

    void unmapHardware() {
        if (camsv3_regs_ != nullptr) {
            ::munmap(const_cast<uint8_t*>(camsv3_regs_), kIspsvRegRange);
            camsv3_regs_ = nullptr;
        }
        if (isp_regs_ != nullptr && isp_mapped_len_ > 0U) {
            ::munmap(const_cast<uint8_t*>(isp_regs_), isp_mapped_len_);
            isp_regs_ = nullptr;
            isp_mapped_base_ = 0U;
            isp_mapped_len_ = 0U;
        }
        if (ana_regs_ != nullptr) {
            ::munmap(const_cast<uint8_t*>(ana_regs_), kSeninfMapLenAna);
            ana_regs_ = nullptr;
        }
        if (seninf_regs_ != nullptr) {
            ::munmap(const_cast<uint8_t*>(seninf_regs_), kSeninfMapLenReg);
            seninf_regs_ = nullptr;
        }
    }

    void programMipiPhy(bool enable) {
        if (!ana_regs_) {
            return;
        }
        volatile uint8_t* port_base = ana_regs_ + kSeninfCsiPort * kMipiRxAnaPortStride;
        volatile uint8_t* csi_a = port_base + kMipiRxAnaCsiAOff;
        volatile uint8_t* csi_b = port_base + kMipiRxAnaCsiBOff;
        volatile uint8_t* dphy = port_base + kMipiRxAnaDphyOff;

        for (volatile uint8_t* phya : {csi_a, csi_b}) {
            uint32_t v = mmioRead32(phya, kMipiRxAna20Csi);
            v &= ~kSeninfAnaLanePwrMask;
            mmioWrite32(phya, kMipiRxAna20Csi, v);

            v = mmioRead32(phya, kMipiRxAna00Csi);
            v &= ~((1U << 0) | (1U << 1));
            mmioWrite32(phya, kMipiRxAna00Csi, v);
        }
        ::usleep(220);

        if (!enable) {
            uint32_t v = mmioRead32(dphy, kMipiRxDphyLaneEn);
            v &= ~kSeninfDphy4LaneEn;
            mmioWrite32(dphy, kMipiRxDphyLaneEn, v);
            return;
        }

        for (volatile uint8_t* phya : {csi_a, csi_b}) {
            uint32_t v = mmioRead32(phya, kMipiRxAna00Csi) | (1U << 0);
            mmioWrite32(phya, kMipiRxAna00Csi, v);
        }
        ::usleep(40);

        for (volatile uint8_t* phya : {csi_a, csi_b}) {
            uint32_t v = mmioRead32(phya, kMipiRxAna00Csi) | (1U << 1);
            mmioWrite32(phya, kMipiRxAna00Csi, v);
        }
        ::usleep(5);

        for (volatile uint8_t* phya : {csi_a, csi_b}) {
            uint32_t v = mmioRead32(phya, kMipiRxAna20Csi) | kSeninfAnaLanePwrMask;
            mmioWrite32(phya, kMipiRxAna20Csi, v);
        }
        ::usleep(5);
        uint32_t val = 0U;

        for (volatile uint8_t* phya : {csi_a, csi_b}) {
            uint32_t r04 = mmioRead32(phya, kMipiRxAna04Csi);
            r04 = (r04 & ~0x00070F77U) | 0x00020844U;
            mmioWrite32(phya, kMipiRxAna04Csi, r04);

            uint32_t r08 = mmioRead32(phya, kMipiRxAna08Csi);
            r08 = (r08 & ~0x77031F1FU) | 0x44001010U;
            mmioWrite32(phya, kMipiRxAna08Csi, r08);

            mmioWrite32(phya, kMipiRxAna0CCsi,
                        (mmioRead32(phya, kMipiRxAna0CCsi) & ~0x1F1FU) | 0x1010U);
            mmioWrite32(phya, kMipiRxAna10Csi,
                        (mmioRead32(phya, kMipiRxAna10Csi) & ~0x1F1FU) | 0x1010U);
            mmioWrite32(phya, kMipiRxAna14Csi,
                        (mmioRead32(phya, kMipiRxAna14Csi) & ~0xFF7FU) | 0x0077U);
            mmioWrite32(phya, kMipiRxAna18Csi,
                        (mmioRead32(phya, kMipiRxAna18Csi) & ~0x3F00003FU) | 0x09U);
            mmioWrite32(phya, kMipiRxAna1CCsi,
                        mmioRead32(phya, kMipiRxAna1CCsi) & ~0x3F000000U);
            mmioWrite32(phya, kMipiRxAna24Csi,
                        (mmioRead32(phya, kMipiRxAna24Csi) & 0x0000FFFFU) | 0x30030000U);
            mmioWrite32(phya, kMipiRxAnaF0Csi,
                        (mmioRead32(phya, kMipiRxAnaF0Csi) & ~0x30000U) | 0x20000U);
            mmioWrite32(phya, kMipiRxAna00Csi,
                        mmioRead32(phya, kMipiRxAna00Csi) & ~((1U << 21) | (1U << 22)));
        }

        val = mmioRead32(csi_a, kMipiRxAna00Csi);
        val &= ~((1U << 20) | 0x7000U);
        val |= 0x4700U;
        mmioWrite32(csi_a, kMipiRxAna00Csi, val);

        val = mmioRead32(csi_b, kMipiRxAna00Csi);
        val &= ~((1U << 20) | 0x7000U);
        val |= 0x0700U;
        mmioWrite32(csi_b, kMipiRxAna00Csi, val);

        mmioWrite32(csi_a, kMipiRxAna14Csi,
                    (mmioRead32(csi_a, kMipiRxAna14Csi) & ~0xFF7FU) | 0x0047U);
        mmioWrite32(csi_b, kMipiRxAna14Csi,
                    (mmioRead32(csi_b, kMipiRxAna14Csi) & ~0xFF7FU) | 0x0047U);

        mmioWrite32(dphy, kMipiRxDphyTrail0, mmioRead32(dphy, kMipiRxDphyTrail0) & ~0x00FF0000U);
        mmioWrite32(dphy, kMipiRxDphyTrail1, mmioRead32(dphy, kMipiRxDphyTrail1) & ~0x00FF0000U);

        const uint32_t settle = (kSeninfDphySettleDef << 16) | 0x1702U;
        for (uint32_t off : {kMipiRxDphySettle0, kMipiRxDphySettle1, kMipiRxDphySettle2,
                             kMipiRxDphySettle3}) {
            mmioWrite32(dphy, off, (mmioRead32(dphy, off) & ~0x00FFFFFFU) | settle);
        }

        val = mmioRead32(dphy, kMipiRxDphyLaneSel);
        val = (val & ~0x80777707U) | kSeninfDphy4LaneSel;
        mmioWrite32(dphy, kMipiRxDphyLaneSel, val);
        val = mmioRead32(dphy, kMipiRxDphyLaneEn);
        val &= ~(1U << 1);
        val |= kSeninfDphy4LaneEn;
        mmioWrite32(dphy, kMipiRxDphyLaneEn, val);
        mmioWrite32(dphy, kMipiRxDphyLaneSel,
                    mmioRead32(dphy, kMipiRxDphyLaneSel) | 0x80000000U);
    }

    void programCamMux(uint32_t cam_mux, uint32_t src_mux, uint32_t dt, uint32_t width,
                       uint32_t height, bool enable) {
        if (!seninf_regs_) {
            return;
        }
        const uint32_t ctrl_off = kSeninfCamMuxCtrl0 + 4U * (cam_mux / 4U);
        const uint32_t shift = (cam_mux % 4U) * 8U;
        uint32_t ctrl_val = mmioRead32(seninf_regs_, ctrl_off);
        ctrl_val &= ~(0x0FU << shift);
        ctrl_val |= (enable ? (src_mux & 0x0FU) : 0x0FU) << shift;
        mmioWrite32(seninf_regs_, ctrl_off, ctrl_val);

        if (enable) {
            const uint32_t opt_val = (1U << 0) | (1U << 1) | ((dt & 0x3FU) << 16);
            mmioWrite32(seninf_regs_, kSeninfCamMux0Opt + cam_mux * 4U, opt_val);
            mmioWrite32(seninf_regs_, kSeninfCamMux0ChkCtl0 + cam_mux * 0x10U, 0U);
            (void)width;
            (void)height;
            mmioWrite32(seninf_regs_, kSeninfCamMuxIrqStatus, 0x3U << (cam_mux * 2U));
            const uint32_t en_val = mmioRead32(seninf_regs_, kSeninfCamMuxEn) | (1U << cam_mux);
            mmioWrite32(seninf_regs_, kSeninfCamMuxEn, en_val);
        } else {
            const uint32_t en_val = mmioRead32(seninf_regs_, kSeninfCamMuxEn) & ~(1U << cam_mux);
            mmioWrite32(seninf_regs_, kSeninfCamMuxEn, en_val);
            mmioWrite32(seninf_regs_, kSeninfCamMux0Opt + cam_mux * 4U, 0U);
            mmioWrite32(seninf_regs_, kSeninfCamMux0ChkCtl0 + cam_mux * 0x10U, 0U);
        }
    }

    void programSeninf(bool enable) {
        if (!seninf_regs_) {
            return;
        }
        volatile uint8_t* pbase = seninf_regs_ + kSeninfIdx * kSeninfPortStride;
        const uint32_t top_phy_off = kSeninfTopPhyCtlCsi0 + kSeninfCsiPort * 4U;
        if (!enable) {
            programCamMux(0U, 0U, 0U, 0U, 0U, false);
            programCamMux(2U, 0U, 0U, 0U, 0U, false);
            programCamMux(3U, 0U, 0U, 0U, 0U, false);
            programCamMux(5U, 0U, 0U, 0U, 0U, false);
            programCamMux(6U, 0U, 0U, 0U, 0U, false);
            mmioWrite32(seninf_regs_, kSeninfRegMuxCtrl0,
                        mmioRead32(seninf_regs_, kSeninfRegMuxCtrl0) & ~1U);
            mmioWrite32(seninf_regs_, kSeninfRegMux1Ctrl0,
                        mmioRead32(seninf_regs_, kSeninfRegMux1Ctrl0) & ~1U);
            mmioWrite32(pbase, kSeninfRegCsi2S0DiCtrl, 0U);
            mmioWrite32(pbase, kSeninfRegCsi2S1DiCtrl, 0U);
            mmioWrite32(pbase, kSeninfRegCsi2S1ChCtrl,
                        mmioRead32(pbase, kSeninfRegCsi2S1ChCtrl) & ~(1U << 9));
            mmioWrite32(pbase, kSeninfRegCsi2En, 0U);
            mmioWrite32(pbase, kSeninfRegCsi2Ctrl,
                        mmioRead32(pbase, kSeninfRegCsi2Ctrl) & ~1U);
            mmioWrite32(pbase, kSeninfRegCtrl, mmioRead32(pbase, kSeninfRegCtrl) & ~1U);
            programMipiPhy(false);
            return;
        }

        const bool use_pdaf = wantPdaf();
        uint32_t top_phy = mmioRead32(seninf_regs_, top_phy_off);
        top_phy &= ~0x303U;
        top_phy |= 0x1U;
        mmioWrite32(seninf_regs_, top_phy_off, top_phy);

        programMipiPhy(true);
        mmioWrite32(pbase, kSeninfCrcEccErr, 0xFFFFFFFFU);
        mmioWrite32(seninf_regs_, kSeninfRegMuxIrqStatus, 0xFFFFFFFFU);
        mmioWrite32(seninf_regs_, kSeninfRegMux1IrqStatus, 0xFFFFFFFFU);
        mmioWrite32(seninf_regs_, kSeninfCamMuxIrqStatus, 0xFFFFFFFFU);

        mmioWrite32(pbase, kSeninfRegCsi2DgbCtrl,
                    mmioRead32(pbase, kSeninfRegCsi2DgbCtrl) | (1U << 17));
        mmioWrite32(pbase, kSeninfRegCsi2ResyncCtrl,
                    mmioRead32(pbase, kSeninfRegCsi2ResyncCtrl) | (1U << 8));
        mmioWrite32(pbase, kSeninfRegCsi2Opt, mmioRead32(pbase, kSeninfRegCsi2Opt) & ~1U);
        mmioWrite32(pbase, kSeninfRegCsi2HdrMode0,
                    mmioRead32(pbase, kSeninfRegCsi2HdrMode0) & ~0x7FFU);
        mmioWrite32(pbase, kSeninfRegCsi2En, 0x0FU);

        const uint32_t s0_di = (1U << 0) | (1U << 4) | ((route_.csi2_raw_dt & 0x3FU) << 16);
        mmioWrite32(pbase, kSeninfRegCsi2S0DiCtrl, s0_di);
        mmioWrite32(pbase, kSeninfRegCsi2S0ChCtrl,
                    mmioRead32(pbase, kSeninfRegCsi2S0ChCtrl) | (1U << 8));
        if (use_pdaf) {
            const uint32_t s1_di = (1U << 0) | (1U << 4) | ((route_.csi2_pdaf_dt & 0x3FU) << 16);
            mmioWrite32(pbase, kSeninfRegCsi2S1DiCtrl, s1_di);
            mmioWrite32(pbase, kSeninfRegCsi2S1ChCtrl,
                        mmioRead32(pbase, kSeninfRegCsi2S1ChCtrl) | (1U << 9));
        } else {
            mmioWrite32(pbase, kSeninfRegCsi2S1DiCtrl, 0U);
            mmioWrite32(pbase, kSeninfRegCsi2S1ChCtrl,
                        mmioRead32(pbase, kSeninfRegCsi2S1ChCtrl) & ~(1U << 9));
        }

        mmioWrite32(pbase, kSeninfRegCsi2Ctrl, mmioRead32(pbase, kSeninfRegCsi2Ctrl) | 1U);
        mmioWrite32(pbase, kSeninfRegCtrl, mmioRead32(pbase, kSeninfRegCtrl) | 1U);

        uint32_t top_mux = mmioRead32(seninf_regs_, kSeninfTopMuxCtrl0);
        top_mux = (top_mux & ~0x0FU) | (kSeninfIdx & 0x0FU);
        if (use_pdaf) {
            top_mux = (top_mux & ~0x0F00U) | ((kSeninfIdx & 0x0FU) << 8);
        }
        mmioWrite32(seninf_regs_, kSeninfTopMuxCtrl0, top_mux);

        mmioWrite32(seninf_regs_, kSeninfRegMuxCtrl1,
                    (mmioRead32(seninf_regs_, kSeninfRegMuxCtrl1) & ~0x30FU) | 0x108U);
        mmioWrite32(seninf_regs_, kSeninfRegMuxCtrl2,
                    mmioRead32(seninf_regs_, kSeninfRegMuxCtrl2) & ~0x30000U);
        uint32_t mux0 = mmioRead32(seninf_regs_, kSeninfRegMuxCtrl0);
        mmioWrite32(seninf_regs_, kSeninfRegMuxCtrl0, mux0 | 0x6U);
        mmioWrite32(seninf_regs_, kSeninfRegMuxCtrl0, (mux0 & ~0x6U) | 1U);

        if (use_pdaf) {
            mmioWrite32(seninf_regs_, kSeninfRegMux1Ctrl1,
                        (mmioRead32(seninf_regs_, kSeninfRegMux1Ctrl1) & ~0x30FU) | 0x109U);
            mmioWrite32(seninf_regs_, kSeninfRegMux1Ctrl2,
                        mmioRead32(seninf_regs_, kSeninfRegMux1Ctrl2) & ~0x30000U);
            uint32_t mux1 = mmioRead32(seninf_regs_, kSeninfRegMux1Ctrl0);
            mmioWrite32(seninf_regs_, kSeninfRegMux1Ctrl0, mux1 | 0x6U);
            mmioWrite32(seninf_regs_, kSeninfRegMux1Ctrl0, (mux1 & ~0x6U) | 1U);
        } else {
            mmioWrite32(seninf_regs_, kSeninfRegMux1Ctrl0,
                        mmioRead32(seninf_regs_, kSeninfRegMux1Ctrl0) & ~1U);
        }

        if (route_.uses_cam_a_pure_raw) {
            programCamMux(2U, 0U, 0U, 0U, 0U, false);
            programCamMux(3U, 0U, 0U, 0U, 0U, false);
            programCamMux(5U, 0U, 0U, 0U, 0U, false);
            programCamMux(6U, 0U, 0U, 0U, 0U, false);
            programCamMux(0U, 0U, route_.csi2_raw_dt, active_mode_.width, active_mode_.height,
                          true);
        } else {
            programCamMux(0U, 0U, 0U, 0U, 0U, false);
            programCamMux(2U, 0U, 0U, 0U, 0U, false);
            programCamMux(3U, 0U, 0U, 0U, 0U, false);
            programCamMux(5U, 0U, route_.csi2_raw_dt, active_mode_.width, active_mode_.height,
                          true);
            if (use_pdaf) {
                programCamMux(6U, 1U, route_.csi2_pdaf_dt, active_mode_.pdaf_width_bytes,
                              active_mode_.pdaf_height_lines, true);
            } else {
                programCamMux(6U, 0U, 0U, 0U, 0U, false);
            }
        }
    }

    void resetIspHwLocal() {
        if (!isp_regs_) {
            return;
        }
        if (route_.uses_cam_a_pure_raw) {
            mmioWrite32(isp_regs_, kCamARegCtlSwCtl, 0U);
            mmioWrite32(isp_regs_, kCamARegCtlSwCtl, 1U);
            for (int i = 0; i < 500; ++i) {
                if ((mmioRead32(isp_regs_, kCamARegCtlSwCtl) & 0x2U) == 0x2U) {
                    break;
                }
                ::usleep(10);
            }
            mmioWrite32(isp_regs_, kCamARegCtlSwCtl, 4U);
            mmioWrite32(isp_regs_, kCamARegCtlSwCtl, 0U);
            return;
        }
        mmioWrite32(isp_regs_, kCamsvRegSwCtl, 0U);
        mmioWrite32(isp_regs_, kCamsvRegSwCtl, 1U);
        for (int i = 0; i < 500; ++i) {
            if ((mmioRead32(isp_regs_, kCamsvRegSwCtl) & 0x3U) == 0x3U) {
                break;
            }
            ::usleep(10);
        }
        mmioWrite32(isp_regs_, kCamsvRegSwCtl, 4U);
        mmioWrite32(isp_regs_, kCamsvRegSwCtl, 0U);
    }

    void writeImgoBaseAddr(uint64_t iova) {
        const uint32_t lo = static_cast<uint32_t>(iova & 0xFFFFFFFFULL);
        if (route_.uses_cam_a_pure_raw) {
            mmioWrite32(isp_regs_, kCamARegImgoBaseAddr, lo);
            mmioWrite32(isp_regs_, kCamARegImgoOfstAddr, 0U);
        } else {
            mmioWrite32(isp_regs_, kCamsvRegImgoBaseAddr, lo);
            mmioWrite32(isp_regs_, kCamsvRegImgoOfstAddr, 0U);
            mmioWrite32(isp_regs_, kCamsvRegFbcRcntInc,
                        mmioRead32(isp_regs_, kCamsvRegFbcRcntInc) | 1U);
        }
    }

    void resetCamsv3Local() {
        if (!camsv3_regs_) {
            return;
        }
        mmioWrite32(camsv3_regs_, kCamsvRegSwCtl, 0U);
        mmioWrite32(camsv3_regs_, kCamsvRegSwCtl, 1U);
        for (int i = 0; i < 500; ++i) {
            if ((mmioRead32(camsv3_regs_, kCamsvRegSwCtl) & 0x3U) == 0x3U) {
                break;
            }
            ::usleep(10);
        }
        mmioWrite32(camsv3_regs_, kCamsvRegSwCtl, 4U);
        mmioWrite32(camsv3_regs_, kCamsvRegSwCtl, 0U);
    }

    void writePdafImgoBaseAddr(uint64_t iova) {
        if (!camsv3_regs_) {
            return;
        }
        const uint32_t lo = static_cast<uint32_t>(iova & 0xFFFFFFFFULL);
        mmioWrite32(camsv3_regs_, kCamsvRegImgoBaseAddr, lo);
        mmioWrite32(camsv3_regs_, kCamsvRegImgoOfstAddr, 0U);
        mmioWrite32(camsv3_regs_, kCamsvRegFbcRcntInc,
                    mmioRead32(camsv3_regs_, kCamsvRegFbcRcntInc) | 1U);
    }

    void programCamsv3Start() {
        if (!wantPdaf()) {
            return;
        }
        resetCamsv3Local();
        mmioWrite32(camsv3_regs_, kCamsvRegIntEn, 0U);
        mmioWrite32(camsv3_regs_, kCamsvRegSpare0,
                    mmioRead32(camsv3_regs_, kCamsvRegSpare0) & ~0x80U);
        mmioWrite32(camsv3_regs_, kCamsvRegClkEn,
                    mmioRead32(camsv3_regs_, kCamsvRegClkEn) | 0x8005U);
        const uint32_t mod_no_db =
            kCamsvModTgEn | kCamsvModPakEn | kCamsvModImgoEn | kCamsvModDbLoadSrc;
        mmioWrite32(camsv3_regs_, kCamsvRegModuleEn, mod_no_db);
        mmioWrite32(camsv3_regs_, kCamsvRegFmtSel, kCamsvFmtRaw8);
        mmioWrite32(camsv3_regs_, kCamsvRegPak, kCamsvPakRaw8);
        mmioWrite32(camsv3_regs_, kCamsvRegTgPathCfg,
                    (mmioRead32(camsv3_regs_, kCamsvRegTgPathCfg) & ~0x001F0000U) | 0x000E0000U);
        mmioWrite32(camsv3_regs_, kCamsvRegDmaFhEn, 0U);
        mmioWrite32(camsv3_regs_, kCamsvRegTgSenGrabPxl, active_mode_.pdaf_width_bytes << 16);
        mmioWrite32(camsv3_regs_, kCamsvRegTgSenGrabLin, active_mode_.pdaf_height_lines << 16);
        mmioWrite32(camsv3_regs_, kCamsvRegTgSenMode, kCamsvTgSenModeTimeStp | (1U << 1));
        mmioWrite32(camsv3_regs_, kCamsvRegImgoOfstAddr, 0U);
        mmioWrite32(camsv3_regs_, kCamsvRegImgoXsize, active_mode_.pdaf_width_bytes - 1U);
        mmioWrite32(camsv3_regs_, kCamsvRegImgoYsize, active_mode_.pdaf_height_lines - 1U);
        mmioWrite32(camsv3_regs_, kCamsvRegImgoStride,
                    (active_mode_.pdaf_width_bytes & 0xFFFFU) | (1U << 27) | (0x03U << 16));
        mmioWrite32(camsv3_regs_, kCamsvRegImgoCon, kCamsvImgoCon);
        mmioWrite32(camsv3_regs_, kCamsvRegImgoCon2, kCamsvImgoCon2);
        mmioWrite32(camsv3_regs_, kCamsvRegImgoCon3, kCamsvImgoCon3);
        mmioWrite32(camsv3_regs_, kCamsvRegImgoCrop, 0U);
        mmioWrite32(camsv3_regs_, kCamsvRegFbcImgoCtl1, kIsp6sFbcReset);
        mmioWrite32(camsv3_regs_, kCamsvRegFbcImgoCtl1, kCamsvFbcEnable);
        writePdafImgoBaseAddr(pdaf_dma_bufs_[0].iova);
        mmioWrite32(camsv3_regs_, kCamsvRegModuleEn, mod_no_db | kCamsvModDbEn);
        (void)mmioRead32(camsv3_regs_, kCamsvRegIntStatus);
        mmioWrite32(camsv3_regs_, kCamsvRegIntEn, kCamsvIntCaptureMask);
        mmioWrite32(camsv3_regs_, kCamsvRegTgSenMode,
                    kCamsvTgSenModeTimeStp | kTgSenModeCmosEn | (1U << 1));
        mmioWrite32(camsv3_regs_, kCamsvRegTgVfCon, 1U);
    }

    void programCamsv3Stop() {
        if (!camsv3_regs_ || !pdaf_isp_powered_) {
            return;
        }
        mmioWrite32(camsv3_regs_, kCamsvRegIntEn, 0U);
        mmioWrite32(camsv3_regs_, kCamsvRegTgVfCon,
                    mmioRead32(camsv3_regs_, kCamsvRegTgVfCon) & ~1U);
        mmioWrite32(camsv3_regs_, kCamsvRegTgSenMode,
                    mmioRead32(camsv3_regs_, kCamsvRegTgSenMode) & ~kTgSenModeCmosEn);
        mmioWrite32(camsv3_regs_, kCamsvRegModuleEn, 0U);
        (void)mmioRead32(camsv3_regs_, kCamsvRegIntStatus);
        resetCamsv3Local();
    }

    void programIspStart() {
        resetIspHwLocal();
        if (route_.uses_cam_a_pure_raw) {
            mmioWrite32(isp_regs_, kCamARegCtlRawIntEn, 0U);
            mmioWrite32(isp_regs_, kCamARegCtlRawInt2En, 0U);
            mmioWrite32(isp_regs_, kCamARegCtlRawInt5En, 0U);
            mmioWrite32(isp_regs_, kCamARegCtlMisc,
                        mmioRead32(isp_regs_, kCamARegCtlMisc) &
                            ~(kCamACtlMiscDbEn | kCamACtlMiscDbHold));
            mmioWrite32(isp_regs_, kCamARegCtlTwinStatus, 0U);
            mmioWrite32(isp_regs_, kCamARegCtlSel, kCamACtlSelImgTg);
            mmioWrite32(isp_regs_, kCamARegCtlSel2, 0U);
            mmioWrite32(isp_regs_, kCamARegCtlFmtSel,
                        kCamACtlFmtRaw10P | (1U << 10) | (1U << 22));
            mmioWrite32(isp_regs_, kCamARegCtlFmt2Sel, 0U);
            mmioWrite32(isp_regs_, kCamARegCtlEn, kCamACtlEnMask);
            mmioWrite32(isp_regs_, kCamARegCtlEn2, 0U);
            mmioWrite32(isp_regs_, kCamARegCtlEn3, 0U);
            mmioWrite32(isp_regs_, kCamARegCtlDmaEn, kCamACtlDmaImgoR1);
            mmioWrite32(isp_regs_, kCamARegCtlDma2En, 0U);
            mmioWrite32(isp_regs_, kCamARegDmaFhEn1, 0U);
            mmioWrite32(isp_regs_, kCamARegPakR1Cont,
                        (mmioRead32(isp_regs_, kCamARegPakR1Cont) & ~(0x1FU << 16)) | (9U << 16));
            mmioWrite32(isp_regs_, kCamARegSepR1Ctl, kCamASepR1SramDef);
            mmioWrite32(isp_regs_, kCamARegSepR1Crop, (active_mode_.width - 1U) << 16);
            mmioWrite32(isp_regs_, kCamARegSepR1Vsize, active_mode_.height);
            mmioWrite32(isp_regs_, kCamARegCrpR3XPos, (active_mode_.width - 1U) << 16);
            mmioWrite32(isp_regs_, kCamARegCrpR3YPos, (active_mode_.height - 1U) << 16);
            mmioWrite32(isp_regs_, kCamARegTgSenGrabPxl, active_mode_.width << 16);
            mmioWrite32(isp_regs_, kCamARegTgSenGrabLin, active_mode_.height << 16);
            mmioWrite32(isp_regs_, kCamARegTgSenMode, kCamsvTgSenModeTimeStp | (1U << 1));
            mmioWrite32(isp_regs_, kCamARegImgoOfstAddr, 0U);
            mmioWrite32(isp_regs_, kCamARegImgoXsize, route_.bytes_per_line - 1U);
            mmioWrite32(isp_regs_, kCamARegImgoYsize, active_mode_.height - 1U);
            mmioWrite32(isp_regs_, kCamARegImgoStride, route_.bytes_per_line);
            mmioWrite32(isp_regs_, kCamARegImgoDrs, kIsp6sImgoDrs);
            mmioWrite32(isp_regs_, kCamARegImgoCon, kIsp6sImgoCon);
            mmioWrite32(isp_regs_, kCamARegImgoCon2, kIsp6sImgoCon2);
            mmioWrite32(isp_regs_, kCamARegImgoCon3, kIsp6sImgoCon3);
            mmioWrite32(isp_regs_, kCamARegImgoCrop, 0U);
            mmioWrite32(isp_regs_, kCamARegFbcImgoCtl1, kIsp6sFbcReset);
            mmioWrite32(isp_regs_, kCamARegFbcImgoCtl1, 0U);
            writeImgoBaseAddr(dma_bufs_[0].iova);
            mmioWrite32(isp_regs_, kCamARegCtlMisc,
                        (mmioRead32(isp_regs_, kCamARegCtlMisc) & ~kCamACtlMiscDbHold) |
                            kCamACtlMiscDbEn);
            (void)mmioRead32(isp_regs_, kCamARegCtlRawIntStatus);
            (void)mmioRead32(isp_regs_, kCamARegCtlRawInt2Status);
            (void)mmioRead32(isp_regs_, kCamARegCtlRawInt5Status);
            mmioWrite32(isp_regs_, kCamARegCtlRawIntEn, kCamAIntCaptureMask);
            mmioWrite32(isp_regs_, kCamARegCtlRawInt2En, kCamAInt2ImgoDone);
            mmioWrite32(isp_regs_, kCamARegCtlRawInt5En, kCamAInt5ImgoErr);
            mmioWrite32(isp_regs_, kCamARegTgSenMode,
                        kCamsvTgSenModeTimeStp | kTgSenModeCmosEn | (1U << 1));
            mmioWrite32(isp_regs_, kCamARegTgVfCon, 1U);
            return;
        }

        mmioWrite32(isp_regs_, kCamsvRegIntEn, 0U);
        mmioWrite32(isp_regs_, kCamsvRegSpare0, mmioRead32(isp_regs_, kCamsvRegSpare0) & ~0x80U);
        mmioWrite32(isp_regs_, kCamsvRegClkEn, mmioRead32(isp_regs_, kCamsvRegClkEn) | 0x8005U);
        const uint32_t mod_no_db =
            kCamsvModTgEn | kCamsvModPakEn | kCamsvModImgoEn | kCamsvModDbLoadSrc;
        mmioWrite32(isp_regs_, kCamsvRegModuleEn, mod_no_db);
        mmioWrite32(isp_regs_, kCamsvRegFmtSel, kCamsvFmtRaw10);
        mmioWrite32(isp_regs_, kCamsvRegPak, kCamsvPakRaw10);
        mmioWrite32(isp_regs_, kCamsvRegTgPathCfg,
                    (mmioRead32(isp_regs_, kCamsvRegTgPathCfg) & ~0x001F0000U) | 0x000E0000U);
        mmioWrite32(isp_regs_, kCamsvRegDmaFhEn, 0U);
        mmioWrite32(isp_regs_, kCamsvRegTgSenGrabPxl, active_mode_.width << 16);
        mmioWrite32(isp_regs_, kCamsvRegTgSenGrabLin, active_mode_.height << 16);
        mmioWrite32(isp_regs_, kCamsvRegTgSenMode, kCamsvTgSenModeTimeStp | (1U << 1));
        mmioWrite32(isp_regs_, kCamsvRegImgoOfstAddr, 0U);
        mmioWrite32(isp_regs_, kCamsvRegImgoXsize, route_.bytes_per_line - 1U);
        mmioWrite32(isp_regs_, kCamsvRegImgoYsize, active_mode_.height - 1U);
        mmioWrite32(isp_regs_, kCamsvRegImgoStride,
                    (route_.bytes_per_line & 0xFFFFU) | (1U << 27) | (0x03U << 16));
        mmioWrite32(isp_regs_, kCamsvRegImgoCon, kCamsvImgoCon);
        mmioWrite32(isp_regs_, kCamsvRegImgoCon2, kCamsvImgoCon2);
        mmioWrite32(isp_regs_, kCamsvRegImgoCon3, kCamsvImgoCon3);
        mmioWrite32(isp_regs_, kCamsvRegImgoCrop, 0U);
        mmioWrite32(isp_regs_, kCamsvRegFbcImgoCtl1, kIsp6sFbcReset);
        mmioWrite32(isp_regs_, kCamsvRegFbcImgoCtl1, kCamsvFbcEnable);
        writeImgoBaseAddr(dma_bufs_[0].iova);
        mmioWrite32(isp_regs_, kCamsvRegModuleEn, mod_no_db | kCamsvModDbEn);
        (void)mmioRead32(isp_regs_, kCamsvRegIntStatus);
        mmioWrite32(isp_regs_, kCamsvRegIntEn, kCamsvIntCaptureMask);
        mmioWrite32(isp_regs_, kCamsvRegTgSenMode,
                    kCamsvTgSenModeTimeStp | kTgSenModeCmosEn | (1U << 1));
        mmioWrite32(isp_regs_, kCamsvRegTgVfCon, 1U);
    }

    void programIspStop() {
        if (!isp_regs_ || !isp_powered_) {
            return;
        }
        if (route_.uses_cam_a_pure_raw) {
            mmioWrite32(isp_regs_, kCamARegCtlRawIntEn, 0U);
            mmioWrite32(isp_regs_, kCamARegCtlRawInt2En, 0U);
            mmioWrite32(isp_regs_, kCamARegCtlRawInt5En, 0U);
            mmioWrite32(isp_regs_, kCamARegTgVfCon, mmioRead32(isp_regs_, kCamARegTgVfCon) & ~1U);
            mmioWrite32(isp_regs_, kCamARegTgSenMode,
                        mmioRead32(isp_regs_, kCamARegTgSenMode) & ~kTgSenModeCmosEn);
            mmioWrite32(isp_regs_, kCamARegCtlDmaEn, 0U);
            mmioWrite32(isp_regs_, kCamARegCtlEn, 0U);
            (void)mmioRead32(isp_regs_, kCamARegCtlRawIntStatus);
            (void)mmioRead32(isp_regs_, kCamARegCtlRawInt2Status);
            (void)mmioRead32(isp_regs_, kCamARegCtlRawInt5Status);
            resetIspHwLocal();
            return;
        }
        mmioWrite32(isp_regs_, kCamsvRegIntEn, 0U);
        mmioWrite32(isp_regs_, kCamsvRegTgVfCon, mmioRead32(isp_regs_, kCamsvRegTgVfCon) & ~1U);
        mmioWrite32(isp_regs_, kCamsvRegTgSenMode,
                    mmioRead32(isp_regs_, kCamsvRegTgSenMode) & ~kTgSenModeCmosEn);
        mmioWrite32(isp_regs_, kCamsvRegModuleEn, 0U);
        (void)mmioRead32(isp_regs_, kCamsvRegIntStatus);
        resetIspHwLocal();
    }

    Status waitIspIrq(uint32_t irq_type, uint32_t st_type, uint32_t status_bit, uint32_t clear_mode,
                      uint32_t timeout_ms) {
        IspWaitIrqRaw req{};
        req.Type = irq_type;
        req.bDumpReg = 0U;
        req.EventInfo.Clear = clear_mode;
        req.EventInfo.St_type = st_type;
        req.EventInfo.Status = status_bit;
        req.EventInfo.UserKey = irq_user_key_;
        req.EventInfo.Timeout = timeout_ms;
        for (int attempt = 0; attempt < 3; ++attempt) {
            if (::ioctl(isp_fd_, kIspWaitIrq, &req) == 0) {
                return Status::Ok();
            }
            if (errno == EINTR) {
                continue;
            }
            std::ostringstream oss;
            oss << "ISP_WAIT_IRQ type=" << irq_type << " st=" << st_type << " bit=0x" << std::hex
                << status_bit;
            return Status::Error(ErrorCode::IoError, errnoMessage(oss.str(), errno));
        }
        return Status::Error(ErrorCode::IoError, "ISP_WAIT_IRQ interrupted");
    }

    void clearIspIrq(uint32_t irq_type, uint32_t st_type, uint32_t mask) {
        IspClearIrqRaw clr{};
        clr.Type = irq_type;
        clr.EventInfo.UserKey = irq_user_key_;
        clr.EventInfo.St_type = st_type;
        clr.EventInfo.Status = mask;
        (void)ioctlRetry(isp_fd_, kIspClearIrq, &clr);
    }

    Status startHardwareStreaming() {
        if (dma_bufs_.size() < 2U) {
            return Status::Error(ErrorCode::InvalidState, "legacy DMA buffer pool not allocated");
        }
        Status mst = mapHardware();
        if (!mst.ok()) {
            return mst;
        }

        uint32_t dfs_mhz = route_.uses_cam_a_pure_raw ? 624U : 392U;
        (void)ioctlRetry(seninf_fd_, kSeninfIocDfsUpdate, &dfs_mhz);

        if (mem_fd_ >= 0) {
            int32_t pwr = 1;
            if (ioctlRetry(mem_fd_, kCamMemPowerCtrl, &pwr) == 0) {
                cam_mem_powered_ = true;
            }
        }

        const uint32_t hw_node = route_.uses_cam_a_pure_raw ? kIspCamAIdx : kIspCamsv0Idx;
        uint32_t pwrctl[2] = {hw_node, 1U};
        if (ioctlRetry(isp_fd_, kIspPowerCtrl, pwrctl) < 0) {
            int err = errno;
            stopHardwareStreaming();
            return Status::Error(ErrorCode::HardwareError,
                                 errnoMessage("ISP_POWER_CTRL(on) failed", err));
        }
        isp_powered_node_ = hw_node;
        isp_powered_ = true;

        uint32_t reset_node = hw_node;
        (void)ioctlRetry(isp_fd_, kIspResetByHwModule, &reset_node);

        const bool use_pdaf = wantPdaf();
        if (use_pdaf) {
            uint32_t pdaf_pwr[2] = {kIspCamsv1Idx, 1U};
            if (ioctlRetry(isp_fd_, kIspPowerCtrl, pdaf_pwr) == 0) {
                pdaf_isp_powered_ = true;
                uint32_t pdaf_rst = kIspCamsv1Idx;
                (void)ioctlRetry(isp_fd_, kIspResetByHwModule, &pdaf_rst);
            }
        }

        if (irq_user_key_ < 0) {
            IspRegisterUserKeyRaw reg{};
            const char uname[] = "mindone_open";
            std::copy_n(uname, sizeof(uname), reg.userName);
            if (ioctlRetry(isp_fd_, kIspRegisterIrqUserKey, &reg) < 0 || reg.userKey < 0) {
                int err = errno;
                stopHardwareStreaming();
                return Status::Error(ErrorCode::HardwareError,
                                     errnoMessage("ISP_REGISTER_IRQ_USER_KEY failed", err));
            }
            irq_user_key_ = reg.userKey;
        }

        programSeninf(true);
        programIspStart();
        if (use_pdaf && pdaf_isp_powered_) {
            programCamsv3Start();
        }

        const uint32_t irq_type = route_.uses_cam_a_pure_raw ? kIspIrqTypeCamA : kIspIrqTypeCamsv0;
        clearIspIrq(irq_type, kIspStSignalInt, 0xFFFFFFFFU);
        if (route_.uses_cam_a_pure_raw) {
            clearIspIrq(irq_type, kIspStDmaInt, 0xFFFFFFFFU);
        }
        if (use_pdaf && pdaf_isp_powered_) {
            clearIspIrq(kIspIrqTypeCamsv1, kIspStSignalInt, 0xFFFFFFFFU);
        }

        (void)applyExposure(pending_exposure_ns_, pending_analog_gain_);
        exp_pipe_ns_[0] = pending_exposure_ns_;
        exp_pipe_ns_[1] = pending_exposure_ns_;
        exp_pipe_gain_[0] = pending_analog_gain_;
        exp_pipe_gain_[1] = pending_analog_gain_;

        uint64_t resume_shutter = 0ULL;
        Status rst =
            sensorFeatureControl(kSensorFeatureSetStreamingResume, &resume_shutter, sizeof(resume_shutter));
        if (!rst.ok()) {
            stopHardwareStreaming();
            return rst;
        }

        const uint32_t sof_bit = route_.uses_cam_a_pure_raw ? kCamAIntSof : kCamsvIntSof;
        Status wst = waitIspIrq(irq_type, kIspStSignalInt, sof_bit, kIspIrqClearWait, 1500U);
        if (!wst.ok()) {
            std::ostringstream diag;
            diag << wst.message;
            if (seninf_regs_) {
                volatile uint8_t* pbase = seninf_regs_ + kSeninfIdx * kSeninfPortStride;
                diag << " [pkt=0x" << std::hex << mmioRead32(pbase, kSeninfCsi2PacketCnt)
                     << " csi_irq=0x" << mmioRead32(pbase, kSeninfCrcEccErr)
                     << " mux_sz=0x" << mmioRead32(seninf_regs_, kSeninfRegMuxSize)
                     << " cm0=0x" << mmioRead32(seninf_regs_, kSeninfCamMux0ChkRes)
                     << " cm2=0x" << mmioRead32(seninf_regs_, kSeninfCamMux0ChkRes + 0x20U)
                     << " cm3=0x" << mmioRead32(seninf_regs_, kSeninfCamMux0ChkRes + 0x30U)
                     << " top_csi=0x"
                     << mmioRead32(seninf_regs_, kSeninfTopPhyCtlCsi0 + kSeninfCsiPort * 4U);
                if (ana_regs_) {
                    volatile uint8_t* pb = ana_regs_ + kSeninfCsiPort * kMipiRxAnaPortStride;
                    diag << " ana00=0x" << mmioRead32(pb, kMipiRxAna00Csi)
                         << " dphy=0x" << mmioRead32(pb + kMipiRxAnaDphyOff, kMipiRxDphyLaneEn)
                         << " lsel=0x" << mmioRead32(pb + kMipiRxAnaDphyOff, kMipiRxDphyLaneSel);
                }
            }
            if (isp_regs_) {
                const uint32_t st_off =
                    route_.uses_cam_a_pure_raw ? kCamARegCtlRawIntStatus : kCamsvRegIntStatus;
                const uint32_t tg_off =
                    route_.uses_cam_a_pure_raw ? kCamARegTgInterSt : kCamsvRegTgInterSt;
                diag << " isp_st=0x" << std::hex << mmioRead32(isp_regs_, st_off)
                     << " tg_st=0x" << mmioRead32(isp_regs_, tg_off);
            }
            auto readReg = [&](uint32_t addr) -> int {
                uint32_t pair[2] = {addr, 0U};
                if (!sensorFeatureControl(kSensorFeatureGetRegister, pair, sizeof(pair)).ok()) {
                    return -1;
                }
                return static_cast<int>(pair[1]);
            };
            int r0100 = readReg(0x0100U);
            int r0114 = readReg(0x0114U);
            int r0005a = readReg(0x0005U);
            ::usleep(80000);
            int r0005b = readReg(0x0005U);
            diag << " s0100=0x" << std::hex << r0100 << " s0114=0x" << r0114
                 << " fcnt=" << std::dec << r0005a << "->" << r0005b;
            diag << "]";
            stopHardwareStreaming();
            return Status::Error(wst.code, diag.str());
        }
        last_sof_ns_ = boottimeNs();
        writeImgoBaseAddr(dma_bufs_[1].iova);
        active_buf_ = 0U;
        shadow_buf_ = 1U;
        pdaf_streaming_ = false;
        pdaf_dumped_once_ = false;
        if (use_pdaf && pdaf_isp_powered_) {
            if (waitIspIrq(kIspIrqTypeCamsv1, kIspStSignalInt, kCamsvIntSof, kIspIrqClearNone,
                           600U)
                    .ok()) {
                writePdafImgoBaseAddr(pdaf_dma_bufs_[1].iova);
                pdaf_active_buf_ = 0U;
                pdaf_shadow_buf_ = 1U;
                pdaf_streaming_ = true;
            }
        }
        streaming_ = true;
        return Status::Ok();
    }

    void stopHardwareStreaming() {
        uint64_t zero = 0ULL;
        if (sensor_fd_ >= 0 && sensor_opened_) {
            (void)sensorFeatureControl(kSensorFeatureSetStreamingSuspend, &zero, sizeof(zero));
        }
        programCamsv3Stop();
        programIspStop();
        if (pdaf_isp_powered_ && isp_fd_ >= 0) {
            uint32_t pdaf_pwr[2] = {kIspCamsv1Idx, 0U};
            (void)ioctlRetry(isp_fd_, kIspPowerCtrl, pdaf_pwr);
            pdaf_isp_powered_ = false;
        }
        if (isp_powered_ && isp_fd_ >= 0) {
            uint32_t pwrctl[2] = {isp_powered_node_, 0U};
            (void)ioctlRetry(isp_fd_, kIspPowerCtrl, pwrctl);
            isp_powered_ = false;
        }
        programSeninf(false);
        if (cam_mem_powered_ && mem_fd_ >= 0) {
            int32_t pwr = 0;
            (void)ioctlRetry(mem_fd_, kCamMemPowerCtrl, &pwr);
            cam_mem_powered_ = false;
        }
        pdaf_streaming_ = false;
        streaming_ = false;
    }

    LegacyMtkDevicePaths paths_;
    SensorProfile profile_;
    SensorMode active_mode_;
    LegacyCaptureRoute route_;
    std::vector<DmaBuffer> dma_bufs_;
    std::vector<DmaBuffer> pdaf_dma_bufs_;
    int isp_fd_ = -1;
    int sensor_fd_ = -1;
    int seninf_fd_ = -1;
    int mem_fd_ = -1;
    int af_fd_ = -1;
    volatile uint8_t* seninf_regs_ = nullptr;
    volatile uint8_t* ana_regs_ = nullptr;
    volatile uint8_t* isp_regs_ = nullptr;
    volatile uint8_t* camsv3_regs_ = nullptr;
    uint32_t isp_mapped_base_ = 0U;
    size_t isp_mapped_len_ = 0U;
    int32_t irq_user_key_ = -1;
    uint32_t sensor_id_ = 0U;
    std::string driver_name_;
    uint32_t isp_powered_node_ = kIspCamsv0Idx;
    uint32_t active_buf_ = 0U;
    uint32_t shadow_buf_ = 1U;
    uint32_t pdaf_active_buf_ = 0U;
    uint32_t pdaf_shadow_buf_ = 1U;
    uint64_t last_sof_ns_ = 0ULL;
    uint64_t current_exposure_ns_ = 20000000ULL;
    float current_analog_gain_ = 4.0f;
    uint64_t pending_exposure_ns_ = 20000000ULL;
    float pending_analog_gain_ = 4.0f;
    uint64_t exp_pipe_ns_[2] = {20000000ULL, 20000000ULL};
    float exp_pipe_gain_[2] = {4.0f, 4.0f};
    bool mclk_enabled_ = false;
    bool sensor_opened_ = false;
    bool cam_mem_powered_ = false;
    bool isp_powered_ = false;
    bool pdaf_isp_powered_ = false;
    bool configured_ = false;
    bool streaming_ = false;
    bool pdaf_streaming_ = false;
    bool pdaf_dumped_once_ = false;
    bool test_pattern_enabled_ = false;
};
#endif

class SyntheticLegacyMtkTransport : public ILegacyMtkTransport {
  public:
    SyntheticLegacyMtkTransport(uint32_t sim_w, uint32_t sim_h, uint16_t focus_vcm)
        : sim_w_(std::max(sim_w, 32U) & ~3U),
          sim_h_(std::max(sim_h, 32U) & ~3U),
          true_focus_vcm_(focus_vcm) {}

    Status openNodes(const LegacyMtkDevicePaths&) override {
        opened_ = true;
        return Status::Ok();
    }

    Status configureRoute(const SensorProfile&, const SensorMode& mode,
                          const LegacyCaptureRoute& route) override {
        active_mode_ = mode;
        route_ = route;
        return Status::Ok();
    }

    Status setStreaming(bool enable) override {
        streaming_ = enable;
        return Status::Ok();
    }

    Status moveVcm(uint16_t code) override {
        vcm_code_ = std::min<uint16_t>(code, 1023U);
        return Status::Ok();
    }

    Status readEeprom(uint16_t offset, size_t len, std::vector<uint8_t>* out) override {
        if (!out || len == 0) {
            return Status::Error(ErrorCode::InvalidArgument, "invalid EEPROM read request");
        }
        out->resize(len);
        for (size_t i = 0; i < len; ++i) {
            (*out)[i] = static_cast<uint8_t>((offset + i * 17U) & 0xFFU);
        }
        return Status::Ok();
    }

    Status setTestPattern(bool enable) override {
        test_pattern_ = enable;
        return Status::Ok();
    }

    Status applyExposure(uint64_t exposure_ns, float analog_gain) override {
        exposure_ns_ = exposure_ns;
        analog_gain_ = analog_gain;
        return Status::Ok();
    }

    Status queryDiagnostics(LegacySensorDiag* out_diag) override {
        if (!out_diag) {
            return Status::Error(ErrorCode::InvalidArgument, "out_diag is null");
        }
        *out_diag = {};
        out_diag->sensor_id = 0x0766U;
        out_diag->driver_name = "synthetic_imx766";
        out_diag->temperature_c = 34.0f;
        out_diag->test_pattern_enabled = test_pattern_;
        return Status::Ok();
    }

    Status captureFrame(const SensorProfile& profile, const SensorMode& mode, uint64_t seq,
                        uint16_t vcm_code, CapturedFrame* out_frame) override {
        if (!opened_ || !streaming_ || !out_frame) {
            return Status::Error(ErrorCode::InvalidState, "synthetic transport not streaming");
        }
        vcm_code_ = vcm_code;
        out_frame->sequence = seq;
        out_frame->sof_boottime_ns = 1000000000ULL + seq * 33333333ULL;
        out_frame->mode_id = mode.id;
        out_frame->vcm_code = vcm_code_;
        out_frame->exposure_ns = exposure_ns_;
        out_frame->analog_gain = analog_gain_;
        out_frame->accel_mps2 = {0.0f, 9.81f, 0.0f};
        out_frame->gyro_rps = {0.01f * std::sin(static_cast<float>(seq) * 0.7f),
                               0.01f * std::cos(static_cast<float>(seq) * 0.5f), 0.0f};

        RawImage& raw = out_frame->raw;
        raw.width = sim_w_;
        raw.height = sim_h_;
        raw.sensor_full_width = sim_w_;
        raw.sensor_full_height = sim_h_;
        raw.bit_depth = mode.bit_depth;
        raw.cfa = mode.cfa;
        raw.is_quad_bayer = false;
        raw.black_level = profile.black_level;
        raw.white_level = profile.white_level;
        raw.pixels.resize(static_cast<size_t>(sim_w_) * sim_h_);

        float defocus =
            std::abs(static_cast<float>(vcm_code_) - static_cast<float>(true_focus_vcm_)) / 90.0f;
        float contrast = 1.0f / (1.0f + defocus * defocus);
        float shift_x = 0.25f * std::sin(static_cast<float>(seq) * 1.1f);
        float shift_y = 0.25f * std::cos(static_cast<float>(seq) * 0.9f);

        for (uint32_t y = 0; y < sim_h_; ++y) {
            for (uint32_t x = 0; x < sim_w_; ++x) {
                float sig = raw.black_level[0];
                if (test_pattern_) {
                    uint32_t bar = (x * 8U) / std::max(sim_w_, 1U);
                    uint8_t color = cfaColorAt(raw.cfa, x, y, raw.is_quad_bayer);
                    float level = ((bar >> color) & 1U) ? 720.0f : 80.0f;
                    sig = raw.black_level[0] + level;
                } else {
                    float fx = static_cast<float>(x) + shift_x;
                    float fy = static_cast<float>(y) + shift_y;
                    float pattern =
                        0.5f + 0.35f * contrast * std::sin(fx * 0.45f) * std::cos(fy * 0.35f);
                    uint32_t h_state =
                        static_cast<uint32_t>(seq * 747796405U + y * 2891336453U + x * 1664525U);
                    h_state ^= (h_state >> 16U);
                    float noise = (static_cast<float>(h_state & 0xFFU) / 255.0f - 0.5f) * 18.0f;
                    uint8_t color = cfaColorAt(raw.cfa, x, y, raw.is_quad_bayer);
                    float ch_scale = (color == 0) ? 0.52f : ((color == 2) ? 0.62f : 1.0f);
                    sig = raw.black_level[0] + pattern * ch_scale * 760.0f + noise;
                }
                raw.pixels[static_cast<size_t>(y) * sim_w_ + x] = static_cast<uint16_t>(
                    std::clamp(std::lround(sig), 0L, static_cast<long>(raw.white_level)));
            }
        }

        PdafRoiSamples& pdaf = out_frame->pdaf;
        pdaf.width = 64;
        pdaf.height = 12;
        pdaf.dcc_coeff = 20.0f;
        pdaf.left.resize(static_cast<size_t>(pdaf.width) * pdaf.height);
        pdaf.right.resize(static_cast<size_t>(pdaf.width) * pdaf.height);
        float phase_px =
            std::clamp((static_cast<float>(true_focus_vcm_) - static_cast<float>(vcm_code_)) / 20.0f,
                       -8.0f, 8.0f);
        for (uint32_t y = 0; y < pdaf.height; ++y) {
            for (uint32_t x = 0; x < pdaf.width; ++x) {
                float fx = static_cast<float>(x);
                auto s = [](float t) {
                    return 0.5f + 0.35f * std::sin(t * 0.28f) + 0.14f * std::cos(t * 0.63f);
                };
                pdaf.left[static_cast<size_t>(y) * pdaf.width + x] = s(fx);
                pdaf.right[static_cast<size_t>(y) * pdaf.width + x] = s(fx - phase_px);
            }
        }
        return Status::Ok();
    }

    void closeNodes() override {
        streaming_ = false;
        opened_ = false;
    }

  private:
    uint32_t sim_w_;
    uint32_t sim_h_;
    uint16_t true_focus_vcm_;
    uint16_t vcm_code_ = 240;
    uint64_t exposure_ns_ = 10000000ULL;
    float analog_gain_ = 1.5f;
    SensorMode active_mode_;
    LegacyCaptureRoute route_;
    bool opened_ = false;
    bool streaming_ = false;
    bool test_pattern_ = false;
};

}

MtkIsp6sLegacyBackend::MtkIsp6sLegacyBackend(LegacyMtkDevicePaths paths,
                                             std::shared_ptr<ILegacyMtkTransport> transport)
    : paths_(std::move(paths)), transport_(std::move(transport)) {
#if defined(__linux__)
    if (!transport_) {
        transport_ = std::make_shared<LinuxLegacyMtkTransport>();
    }
#endif
}

MtkIsp6sLegacyBackend::~MtkIsp6sLegacyBackend() {
    close();
}

LegacyCaptureRoute MtkIsp6sLegacyBackend::computeRouteForMode(const SensorMode& mode) {
    LegacyCaptureRoute route;
    route.uses_cam_a_pure_raw = false;
    route.raw_hw_base = kCamsv2BaseAddr;
    route.pdaf_hw_base = kCamsv3BaseAddr;
    route.csi2_raw_dt = kCsi2DtRaw10;
    route.csi2_pdaf_dt = kCsi2DtPdaf;
    uint32_t raw_row = (mode.width / 4U) * 5U;
    route.bytes_per_line = (raw_row + 15U) & ~15U;
    route.image_size_bytes = route.bytes_per_line * mode.height;
    route.pdaf_routed = mode.has_pdaf && mode.pdaf_width_bytes > 0 && mode.pdaf_height_lines > 0;
    return route;
}

HardwareProbeReport MtkIsp6sLegacyBackend::probeHardware(const LegacyMtkDevicePaths& paths) {
    HardwareProbeReport rep;
    auto checkPath = [&](const std::string& p) -> bool {
        if (p.empty()) return false;
        std::error_code ec;
        bool ex = fs::exists(p, ec);
        if (ex) {
            rep.discovered_nodes.push_back(p);
        }
        return ex;
    };

    rep.v4l2_media_present = checkPath(paths.v4l2_media_dev);
    rep.v4l2_raw_present = checkPath(paths.v4l2_raw_dev);
    rep.v4l2_pdaf_present = checkPath(paths.v4l2_pdaf_dev);
    rep.v4l2_full_present = checkPath(paths.v4l2_full_dev);
    rep.legacy_sensor_present = checkPath(paths.sensor_dev);
    rep.legacy_seninf_present = checkPath(paths.seninf_dev);
    rep.legacy_isp_present = checkPath(paths.isp_dev);
    rep.legacy_mem_present = checkPath(paths.mem_dev);
    rep.legacy_af_present = checkPath(paths.af_dev);
    rep.legacy_eeprom_present = checkPath(paths.eeprom_dev);
    rep.nvmem_eeprom_present = checkPath(paths.nvmem_eeprom_path);
    rep.ois_sysfs_present = checkPath(paths.ois_sysfs_dir);
    rep.hall_sysfs_present = checkPath(paths.hall_sysfs_path);

    if (rep.hall_sysfs_present) {
        std::ifstream hf(paths.hall_sysfs_path);
        int32_t pos = -1;
        if (hf >> pos) {
            rep.hall_position = pos;
        }
    }

    if (rep.v4l2_media_present && rep.v4l2_raw_present) {
        rep.recommended_backend = "v4l2";
    } else if (rep.legacy_isp_present && rep.legacy_sensor_present) {
        rep.recommended_backend = "legacy_mtk_isp6s";
    } else {
        rep.recommended_backend = "synthetic";
    }
    return rep;
}

std::shared_ptr<ILegacyMtkTransport> MtkIsp6sLegacyBackend::createSyntheticTransport(
    uint32_t sim_width, uint32_t sim_height, uint16_t true_focus_vcm) {
    return std::make_shared<SyntheticLegacyMtkTransport>(sim_width, sim_height, true_focus_vcm);
}

Status MtkIsp6sLegacyBackend::open(const SensorProfile& profile) {
    std::lock_guard<std::mutex> lk(mu_);
    if (opened_) {
        return Status::Ok();
    }
    if (!transport_) {
        return Status::Error(ErrorCode::HardwareError,
                             "no legacy MTK transport available on this host");
    }
    Status st = transport_->openNodes(paths_);
    if (!st.ok()) {
        return st;
    }
    profile_ = profile;
    current_vcm_code_ = profile.vcm_gravity.infinity_code_horiz;
    opened_ = true;
    seq_ = 0;
    return Status::Ok();
}

Status MtkIsp6sLegacyBackend::configureModeLocked(const SensorMode& mode) {
    if (!opened_) {
        return Status::Error(ErrorCode::InvalidState, "legacy backend not opened");
    }
    configured_ = false;
    if (streaming_) {
        Status sst = stopStreamingLocked();
        if (!sst.ok()) {
            return sst;
        }
    }
    LegacyCaptureRoute route = computeRouteForMode(mode);
    Status st = transport_->configureRoute(profile_, mode, route);
    if (!st.ok()) {
        configured_ = false;
        return st;
    }
    active_mode_ = mode;
    route_ = route;
    configured_ = true;
    return Status::Ok();
}

Status MtkIsp6sLegacyBackend::configureMode(const SensorMode& mode) {
    std::lock_guard<std::mutex> lk(mu_);
    return configureModeLocked(mode);
}

Status MtkIsp6sLegacyBackend::startStreaming() {
    std::lock_guard<std::mutex> lk(mu_);
    if (!opened_ || !configured_) {
        return Status::Error(ErrorCode::InvalidState, "legacy backend not configured");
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

Status MtkIsp6sLegacyBackend::stopStreamingLocked() {
    if (!streaming_) {
        return Status::Ok();
    }
    Status st = transport_->setStreaming(false);
    streaming_ = false;
    return st;
}

Status MtkIsp6sLegacyBackend::stopStreaming() {
    std::lock_guard<std::mutex> lk(mu_);
    return stopStreamingLocked();
}

Status MtkIsp6sLegacyBackend::dequeueFrame(CapturedFrame* out_frame) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!streaming_ || !out_frame) {
        return Status::Error(ErrorCode::InvalidState, "legacy backend not streaming");
    }
    return transport_->captureFrame(profile_, active_mode_, ++seq_, current_vcm_code_, out_frame);
}

Status MtkIsp6sLegacyBackend::moveTo(uint16_t code) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!opened_) {
        return Status::Error(ErrorCode::InvalidState, "legacy backend not opened");
    }
    uint16_t clamped = std::clamp(code, profile_.vcm_gravity.min_code, profile_.vcm_gravity.max_code);
    Status st = transport_->moveVcm(clamped);
    if (!st.ok()) {
        return st;
    }
    current_vcm_code_ = clamped;
    last_vcm_move_ns_ = boottimeNs();
    return Status::Ok();
}

Status MtkIsp6sLegacyBackend::readEeprom(uint16_t offset, size_t len, std::vector<uint8_t>* out) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!opened_) {
        return Status::Error(ErrorCode::InvalidState, "legacy backend not opened");
    }
    return transport_->readEeprom(offset, len, out);
}

Status MtkIsp6sLegacyBackend::setTestPattern(bool enable) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!opened_) {
        return Status::Error(ErrorCode::InvalidState, "legacy backend not opened");
    }
    return transport_->setTestPattern(enable);
}

Status MtkIsp6sLegacyBackend::setMode(uint32_t mode_id, bool fast_switch) {
    (void)fast_switch;
    std::lock_guard<std::mutex> lk(mu_);
    if (!opened_) {
        return Status::Error(ErrorCode::InvalidState, "legacy backend not opened");
    }
    const SensorMode* mode = profile_.findMode(mode_id);
    if (!mode) {
        return Status::Error(ErrorCode::InvalidArgument, "unknown mode id");
    }
    return configureModeLocked(*mode);
}

Status MtkIsp6sLegacyBackend::applyExposureLocked(uint64_t exposure_ns, float analog_gain) {
    if (!opened_) {
        return Status::Error(ErrorCode::InvalidState, "legacy backend not opened");
    }
    return transport_->applyExposure(exposure_ns, analog_gain);
}

Status MtkIsp6sLegacyBackend::applyExposure(uint64_t exposure_ns, float analog_gain,
                                            uint64_t frame_duration_ns) {
    (void)frame_duration_ns;
    std::lock_guard<std::mutex> lk(mu_);
    return applyExposureLocked(exposure_ns, analog_gain);
}

Status MtkIsp6sLegacyBackend::readTemperatureC(float* out_temp_c) {
    if (!out_temp_c) {
        return Status::Error(ErrorCode::InvalidArgument, "out_temp_c is null");
    }
    std::lock_guard<std::mutex> lk(mu_);
    LegacySensorDiag diag;
    Status st = queryDiagnosticsLocked(&diag);
    if (!st.ok()) {
        return st;
    }
    *out_temp_c = diag.temperature_c;
    return Status::Ok();
}

Status MtkIsp6sLegacyBackend::applyExposure(uint64_t exposure_ns, float analog_gain) {
    std::lock_guard<std::mutex> lk(mu_);
    return applyExposureLocked(exposure_ns, analog_gain);
}

Status MtkIsp6sLegacyBackend::queryDiagnosticsLocked(LegacySensorDiag* out_diag) const {
    if (!opened_ || !transport_) {
        return Status::Error(ErrorCode::InvalidState, "legacy backend not opened");
    }
    return transport_->queryDiagnostics(out_diag);
}

Status MtkIsp6sLegacyBackend::queryDiagnostics(LegacySensorDiag* out_diag) const {
    std::lock_guard<std::mutex> lk(mu_);
    return queryDiagnosticsLocked(out_diag);
}

void MtkIsp6sLegacyBackend::close() {
    std::lock_guard<std::mutex> lk(mu_);
    if (streaming_) {
        (void)stopStreamingLocked();
    }
    if (opened_ && transport_) {
        transport_->closeNodes();
    }
    opened_ = false;
    configured_ = false;
}

}
