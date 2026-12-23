/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#include "SileadDevice.h"
#include "SileadTaProtocol.h"
#include "TkKeyMintHatVerifier.h"
#include "TkTeecClient.h"

#include <array>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

namespace {
uint64_t bootClockNowMs() {
    struct timespec ts {};
#if defined(CLOCK_BOOTTIME)
    if (::clock_gettime(CLOCK_BOOTTIME, &ts) == 0) {
        return static_cast<uint64_t>(ts.tv_sec) * 1000ull +
               static_cast<uint64_t>(ts.tv_nsec) / 1000000ull;
    }
#endif
    if (::clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        return static_cast<uint64_t>(ts.tv_sec) * 1000ull +
               static_cast<uint64_t>(ts.tv_nsec) / 1000000ull;
    }
    return 0ull;
}

void writeU64Be(uint8_t* dst, uint64_t v) {
    for (int i = 7; i >= 0; --i) {
        dst[7 - i] = static_cast<uint8_t>((v >> (i * 8)) & 0xFFu);
    }
}

void usage(const char* argv0) {
    std::fprintf(stderr,
                 "usage: %s [--dev /dev/silead_fp] [--tee /dev/tkcoredrv] "
                 "[--store-path /data/vendor_de/0/fpdata] [--gid 0] [--no-hw-reset] "
                 "[--hw-probe] [--probe-hat-verify] [--hat-hex 138HEX]\n",
                 argv0);
}

bool decodeHex69(const std::string& hex, std::array<uint8_t, mindone::kHwAuthTokenSize>& out) {
    if (hex.size() != mindone::kHwAuthTokenSize * 2u) return false;
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < mindone::kHwAuthTokenSize; ++i) {
        const int hi = nib(hex[i * 2u]);
        const int lo = nib(hex[i * 2u + 1u]);
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}
}

int main(int argc, char** argv) {
    std::string devPath = "/dev/silead_fp";
    std::string teePath = "/dev/tkcoredrv";
    std::string storePath = "/data/vendor_de/0/fpdata";
    uint32_t gid = 0u;
    bool doHwReset = true;
    bool doHwProbe = false;
    bool doProbeHatVerify = false;
    std::string hatHex;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--dev") == 0 && i + 1 < argc) {
            devPath = argv[++i];
        } else if (std::strcmp(argv[i], "--tee") == 0 && i + 1 < argc) {
            teePath = argv[++i];
        } else if (std::strcmp(argv[i], "--store-path") == 0 && i + 1 < argc) {
            storePath = argv[++i];
        } else if (std::strcmp(argv[i], "--gid") == 0 && i + 1 < argc) {
            gid = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 0));
        } else if (std::strcmp(argv[i], "--no-hw-reset") == 0) {
            doHwReset = false;
        } else if (std::strcmp(argv[i], "--hw-probe") == 0) {
            doHwProbe = true;
        } else if (std::strcmp(argv[i], "--probe-hat-verify") == 0) {
            doProbeHatVerify = true;
        } else if (std::strcmp(argv[i], "--hat-hex") == 0 && i + 1 < argc) {
            hatHex = argv[++i];
        } else if (std::strcmp(argv[i], "-h") == 0 || std::strcmp(argv[i], "--help") == 0) {
            usage(argv[0]);
            return 0;
        } else {
            usage(argv[0]);
            return 2;
        }
    }

    if (doProbeHatVerify) {
        mindone::TkKeyMintHatVerifier kmVerifier(teePath);
        std::array<uint8_t, mindone::kHwAuthTokenSize> forged{};
        forged[9] = 1u;
        forged[28] = 1u;
        forged[37] = 0x5au;
        int32_t kmErr = 0;
        const auto forgedRes = kmVerifier.verify(forged, &kmErr);
        std::printf("KM_VERIFY_FORGED_ZERO_TS result=%d km_err=%d (expect %d rejected)\n",
                    static_cast<int>(forgedRes), kmErr,
                    static_cast<int>(mindone::HatValidationResult::kTeeRejected));
        bool hatVerifyOk = (forgedRes == mindone::HatValidationResult::kTeeRejected);

        std::array<uint8_t, mindone::kHwAuthTokenSize> forgedFresh = forged;
        const uint64_t nowMs = bootClockNowMs();
        writeU64Be(forgedFresh.data() + 29u, nowMs);
        int32_t freshErr = 0;
        const auto freshRes = kmVerifier.verify(forgedFresh, &freshErr);
        std::printf("KM_VERIFY_FORGED_FRESH_TS now_ms=%" PRIu64
                    " result=%d km_err=%d (expect %d rejected)\n",
                    nowMs, static_cast<int>(freshRes), freshErr,
                    static_cast<int>(mindone::HatValidationResult::kTeeRejected));
        if (freshRes != mindone::HatValidationResult::kTeeRejected) {
            hatVerifyOk = false;
        }

        if (!hatHex.empty()) {
            std::array<uint8_t, mindone::kHwAuthTokenSize> supplied{};
            if (!decodeHex69(hatHex, supplied)) {
                std::fprintf(stderr, "ERROR: --hat-hex must be 138 hex chars\n");
                return 2;
            }
            int32_t supErr = 0;
            const auto supRes = kmVerifier.verify(supplied, &supErr);
            std::printf("KM_VERIFY_SUPPLIED_HAT result=%d km_err=%d (expect %d ok)\n",
                        static_cast<int>(supRes), supErr,
                        static_cast<int>(mindone::HatValidationResult::kOk));
            if (supRes != mindone::HatValidationResult::kOk) {
                hatVerifyOk = false;
            }

            std::array<uint8_t, mindone::kHwAuthTokenSize> mutated = supplied;
            mutated[mindone::kHwAuthTokenSize - 1u] ^= 0x01u;
            int32_t mutErr = 0;
            const auto mutRes = kmVerifier.verify(mutated, &mutErr);
            std::printf("KM_VERIFY_MUTATED_MAC result=%d km_err=%d (expect %d rejected)\n",
                        static_cast<int>(mutRes), mutErr,
                        static_cast<int>(mindone::HatValidationResult::kTeeRejected));
            if (mutRes != mindone::HatValidationResult::kTeeRejected) {
                hatVerifyOk = false;
            }

            std::array<uint8_t, mindone::kHwAuthTokenSize> fpType = supplied;
            fpType[25] = 0u;
            fpType[26] = 0u;
            fpType[27] = 0u;
            fpType[28] = 2u;
            int32_t fpErr = 0;
            const auto fpRes = kmVerifier.verify(fpType, &fpErr);
            std::printf("KM_VERIFY_FP_AUTH_TYPE result=%d km_err=%d (expect %d rejected)\n",
                        static_cast<int>(fpRes), fpErr,
                        static_cast<int>(mindone::HatValidationResult::kTeeRejected));
            if (fpRes != mindone::HatValidationResult::kTeeRejected) {
                hatVerifyOk = false;
            }
        }
        if (!doHwProbe) {
            return hatVerifyOk ? 0 : 1;
        }
        if (!hatVerifyOk) {
            return 1;
        }
    }

    mindone::SileadDevice dev(devPath);
    if (!dev.open()) {
        std::fprintf(stderr, "ERROR: failed to open %s\n", devPath.c_str());
        return 1;
    }

    std::string devVer;
    dev.getVersion(devVer);
    std::array<uint8_t, 48> cfg{};
    if (!dev.getConfig(cfg)) {
        std::fprintf(stderr, "ERROR: SILFP_IOC_GET_CONFIG failed\n");
        return 1;
    }
    bool screenOn = false;
    const bool hasScreen = dev.getScreenStatus(screenOn);
    const bool charging = dev.isCharging();
    std::string spiDev(reinterpret_cast<const char*>(cfg.data() + 8),
                       ::strnlen(reinterpret_cast<const char*>(cfg.data() + 8), 16));

    std::printf("dev_path=%s\n", devPath.c_str());
    std::printf("dev_version=%s\n", devVer.c_str());
    std::printf("spi_dev=%s\n", spiDev.c_str());
    std::printf("screen_on=%d\n", hasScreen ? (screenOn ? 1 : 0) : -1);
    std::printf("charging=%d\n", charging ? 1 : 0);

    if (doHwReset) {
        dev.hwReset(0u);
    }

    mindone::TkTeecClient tee(teePath);
    mindone::SileadTaProtocol ta(tee);
    if (!ta.openSession()) {
        std::fprintf(stderr, "ERROR: failed to open Silead TA session on %s (err=0x%08x origin=%u)\n",
                     teePath.c_str(), tee.lastError(), tee.lastOrigin());
        return 1;
    }
    std::printf("tee_path=%s\n", teePath.c_str());
    std::printf("tee_drv_features=0x%08x\n", tee.driverFeatures());

    mindone::TaInitInfo initInfo{};
    const int32_t initRc = ta.init(cfg, initInfo);
    std::printf("INIT rc=%d chip_id=0x%08x sub_id=0x%08x vid=0x%08x flag=%u\n",
                initRc, initInfo.chipId, initInfo.subId, initInfo.vid, initInfo.flag);
    if (initRc < 0) {
        ta.closeSession();
        return 1;
    }

    mindone::TaInit2Info init2Info{};
    const int32_t init2Rc = ta.init2(init2Info);
    const bool storeNormal = (init2Info.feature & mindone::kSileadFeatStoreNormal) != 0;
    std::printf("INIT2 rc=%d feature=0x%08x store_normal=%d tpl_max_size=%u km_in_ta=%d\n",
                init2Rc, init2Info.feature, storeNormal ? 1 : 0, init2Info.tplMaxSize,
                init2Info.keymasterInTa ? 1 : 0);

    mindone::TaVersions vers{};
    const int32_t verRc = ta.getVersions(vers);
    std::printf("GET_VERSIONS rc=%d ta_ver=0x%08x algo_ver=0x%08x\n",
                verRc, vers.taVer, vers.algoVer);

    mindone::TaChipId chip{};
    const int32_t chipRc = ta.getChipId(chip);
    std::printf("GET_CHIPID rc=%d chip_id=0x%08x sub_id=0x%08x\n",
                chipRc, chip.chipId, chip.subId);

    const int32_t gidRc = ta.setGid(gid);
    std::printf("SET_GID(%u) rc=%d\n", gid, gidRc);

    uint32_t loadDbOut = 0u;
    const int32_t loadDbRc = ta.loadUserDb(storePath, &loadDbOut);
    std::printf("LOAD_USER_DB(%s) rc=%d out=0x%08x\n", storePath.c_str(), loadDbRc, loadDbOut);

    int32_t dbCount = 0;
    const int32_t countRc = ta.getDbCount(dbCount);
    std::printf("GET_DB_COUNT rc=%d count=%d\n", countRc, dbCount);

    std::vector<uint32_t> fids;
    const int32_t listRc = ta.getFingerprints(fids, 10u);
    std::printf("GET_FINGERPRINTS rc=%d count=%zu ids=", listRc, fids.size());
    for (size_t i = 0; i < fids.size(); ++i) {
        std::printf("%s0x%08x", i == 0 ? "" : ",", fids[i]);
    }
    std::printf("\n");

    uint64_t rawAuthId = 0u;
    const int32_t authIdRc = ta.loadAuthId(rawAuthId);
    const uint64_t swappedAuthId = mindone::SileadTplStore::bswap64(rawAuthId);
    std::printf("LOAD_AUTH_ID rc=%d raw=0x%016" PRIx64 " swapped=0x%016" PRIx64 "\n",
                authIdRc, rawAuthId, swappedAuthId);

    if (storeNormal) {
        mindone::SileadTplStore roStore;
        roStore.setPath(storePath);
        roStore.loadIndex(true);
        const std::vector<uint32_t> diskIds = roStore.getIdList(false);
        const uint64_t diskDbId = roStore.loadDbId();
        std::printf("REE_TPL_RO count=%zu db_id=0x%016" PRIx64 " ids=", diskIds.size(), diskDbId);
        for (size_t i = 0; i < diskIds.size(); ++i) {
            std::printf("%s0x%08x", i == 0 ? "" : ",", diskIds[i]);
        }
        std::printf("\n");
    }

    if (doHwProbe) {
        mindone::TaOtpInfo otp{};
        const int32_t otpRc = ta.getOtp(otp);
        std::printf("GET_OTP rc=%d w0=0x%08x w1=0x%08x w2=0x%08x\n",
                    otpRc, otp.word0, otp.word1, otp.word2);

        std::vector<uint8_t> taCfg;
        const int32_t cfgRc = ta.getConfig(taCfg, 16384u);
        std::printf("GET_CONFIG rc=%d bytes=%zu\n", cfgRc, taCfg.size());

        uint32_t enrollNum = 0u;
        const int32_t enNumRc = ta.getEnrollNum(enrollNum);
        std::printf("GET_ENROLL_NUM rc=%d num=%u\n", enNumRc, enrollNum);

        std::array<uint8_t, 64> verExtBuf{};
        uint32_t verExtLen = static_cast<uint32_t>(verExtBuf.size());
        uint32_t verExtStatus = 0u;
        const int32_t verExtRc =
            ta.sendCmdWithBufGet(mindone::kSileadSubCmdVersionExt, verExtBuf.data(), verExtLen,
                                 &verExtStatus);
        std::printf("VERSION_EXT rc=%d len=%u status=0x%08x\n", verExtRc, verExtLen, verExtStatus);

        uint64_t challenge = 0u;
        const int32_t chRc = ta.loadEnrollChallenge(challenge);
        std::printf("LOAD_ENROLL_CHALLENGE rc=%d challenge=0x%016" PRIx64 "\n", chRc, challenge);

        std::array<uint8_t, mindone::kSileadHatSize> badHat{};
        const int32_t badHatRc = ta.verifyEnrollChallenge(badHat);
        std::printf("VERIFY_INVALID_HAT rc=%d (expect<0)\n", badHatRc);

        const int32_t modeNormRc = ta.modeDownload(mindone::kSileadModeNormal, 0u);
        std::printf("MODE_DOWNLOAD(NORMAL) rc=%d\n", modeNormRc);

        const int32_t esdRc = ta.checkEsd();
        std::printf("CHECK_ESD rc=%d\n", esdRc);

        const int32_t authStartRc = ta.authStart();
        std::printf("AUTH_START rc=%d\n", authStartRc);

        mindone::TaFingerStatus fstat{};
        const int32_t fstatRc = ta.getFingerStatus(fstat);
        std::printf("GET_FINGER_STATUS rc=%d status=0x%08x flags=0x%08x\n",
                    fstatRc, fstat.status, fstat.flags);

        const int32_t capRc = ta.captureImg(0u, 0u);
        std::printf("CAPTURE_IMG_NOFINGER rc=%d (expect <0 nofinger, not -1026 SpiTimeout)\n",
                    capRc);

        const int32_t authEndRc = ta.authEnd();
        std::printf("AUTH_END rc=%d\n", authEndRc);

        const int32_t modeIrqRc = ta.modeDownload(mindone::kSileadModeWaitIrq, 0u);
        std::printf("MODE_DOWNLOAD(WAIT_IRQ) rc=%d\n", modeIrqRc);

        dev.hwReset(0);
        (void)ta.modeDownload(mindone::kSileadModeNormal, 0u);
        dev.clearIrq();
        const int32_t modeDownRc = ta.modeDownload(mindone::kSileadModeWaitDown, 0u);
        std::printf("MODE_DOWNLOAD(WAIT_DOWN) rc=%d\n", modeDownRc);

        dev.hwReset(0);
        (void)ta.modeDownload(mindone::kSileadModeNormal, 0u);
        dev.clearIrq();
        const int32_t modeUpRc = ta.modeDownload(mindone::kSileadModeWaitUp, 0u);
        std::printf("MODE_DOWNLOAD(WAIT_UP) rc=%d\n", modeUpRc);

        const uint8_t pwdnZero = 0u;
        const int32_t pwdnRc =
            ta.sendCmdWithBuf(mindone::kSileadSubCmdPwdnNotify, &pwdnZero, 1u);
        std::printf("PWDN_NOTIFY rc=%d\n", pwdnRc);

        const int32_t deinitRc = ta.deinit();
        std::printf("DEINIT rc=%d\n", deinitRc);
    }

    ta.closeSession();
    dev.close();
    return 0;
}
