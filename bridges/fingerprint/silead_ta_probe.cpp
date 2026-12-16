/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#include "SileadDevice.h"
#include "SileadTaProtocol.h"
#include "TkTeecClient.h"

#include <array>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {
void usage(const char* argv0) {
    std::fprintf(stderr,
                 "usage: %s [--dev /dev/silead_fp] [--tee /dev/tkcoredrv] "
                 "[--store-path /data/vendor_de/0/fpdata] [--gid 0] [--no-hw-reset]\n",
                 argv0);
}
}

int main(int argc, char** argv) {
    std::string devPath = "/dev/silead_fp";
    std::string teePath = "/dev/tkcoredrv";
    std::string storePath = "/data/vendor_de/0/fpdata";
    uint32_t gid = 0u;
    bool doHwReset = true;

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
        } else if (std::strcmp(argv[i], "-h") == 0 || std::strcmp(argv[i], "--help") == 0) {
            usage(argv[0]);
            return 0;
        } else {
            usage(argv[0]);
            return 2;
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

    ta.closeSession();
    dev.close();
    return 0;
}
