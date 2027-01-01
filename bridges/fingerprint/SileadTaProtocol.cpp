/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#include "SileadTaProtocol.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <random>
#include <sys/stat.h>
#include <unistd.h>

namespace mindone {

namespace {
uint16_t readLe16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t readLe32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}
}

uint32_t SileadTplStore::calcChecksum(const uint8_t* data, size_t len) {
    if (data == nullptr || len == 0) return 0u;
    uint64_t sum = 0;
    for (size_t i = 0; i < len; ++i) {
        sum += data[i];
    }
    while ((sum >> 16) != 0) {
        sum = (sum & 0xffffu) + (sum >> 16);
    }
    return ~static_cast<uint32_t>(sum);
}

uint64_t SileadTplStore::bswap64(uint64_t v) {
    return __builtin_bswap64(v);
}

void SileadTplStore::setPath(const std::string& dir) {
    std::lock_guard<std::mutex> guard(lock_);
    if (!dir.empty()) {
        dir_ = dir;
        loaded_ = false;
    }
}

std::string SileadTplStore::path() const {
    std::lock_guard<std::mutex> guard(lock_);
    return dir_;
}

std::string SileadTplStore::joinPath(const std::string& name) const {
    if (dir_.empty()) return name;
    if (dir_.back() == '/') return dir_ + name;
    return dir_ + "/" + name;
}

bool SileadTplStore::ensureDirectory(const std::string& dir) {
    if (dir.empty()) return false;
    if (::access(dir.c_str(), F_OK) == 0) return true;
    std::string cur;
    for (size_t i = 0; i < dir.size(); ++i) {
        cur.push_back(dir[i]);
        if (dir[i] == '/' && cur.size() > 1) {
            if (::access(cur.c_str(), F_OK) != 0) {
                if (::mkdir(cur.c_str(), 0755) != 0 && errno != EEXIST) return false;
            }
        }
    }
    if (::access(cur.c_str(), F_OK) != 0) {
        if (::mkdir(cur.c_str(), 0755) != 0 && errno != EEXIST) return false;
    }
    return true;
}

bool SileadTplStore::isSafeTemplateFilename(const char (&raw)[64]) {
    size_t len = 0;
    while (len < sizeof(raw) && raw[len] != '\0') {
        ++len;
    }
    if (len == 0 || len == sizeof(raw)) return false;
    if (raw[0] == '.') return false;
    for (size_t i = 0; i < len; ++i) {
        const char c = raw[i];
        if (c == '/' || c == '\\') return false;
        if (c == '.' && i + 1 < len && raw[i + 1] == '.') return false;
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                        (c >= 'A' && c <= 'Z') || c == '.' || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

bool SileadTplStore::writeFileAtomic(const std::string& path, const uint8_t* data, size_t len) {
    if (path.empty() || data == nullptr || len == 0) return false;
    const std::string bak = path + ".bak";
    const int fd = ::open(bak.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    size_t written = 0;
    while (written < len) {
        const ssize_t n = ::write(fd, data + written, len - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            ::unlink(bak.c_str());
            return false;
        }
        if (n == 0) {
            ::close(fd);
            ::unlink(bak.c_str());
            return false;
        }
        written += static_cast<size_t>(n);
    }
    int syncRc = 0;
    do {
        syncRc = ::fsync(fd);
    } while (syncRc < 0 && errno == EINTR);
    if (syncRc != 0) {
        ::close(fd);
        ::unlink(bak.c_str());
        return false;
    }
    if (::close(fd) != 0) {
        ::unlink(bak.c_str());
        return false;
    }
    if (::rename(bak.c_str(), path.c_str()) != 0) {
        ::unlink(bak.c_str());
        return false;
    }
    const size_t slash = path.find_last_of('/');
    const std::string parentDir = (slash == std::string::npos)
                                          ? "."
                                          : (slash == 0 ? "/" : path.substr(0, slash));
    const int dirFd = ::open(parentDir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dirFd >= 0) {
        int dirSyncRc = 0;
        do {
            dirSyncRc = ::fsync(dirFd);
        } while (dirSyncRc < 0 && errno == EINTR);
        ::close(dirFd);
    }
    return true;
}

uint64_t SileadTplStore::generateNonZeroDbId(uint64_t previous) const {
    std::random_device rd;
    for (int i = 0; i < 16; ++i) {
        const uint64_t hi = static_cast<uint64_t>(rd());
        const uint64_t lo = static_cast<uint64_t>(rd());
        const uint64_t val = (hi << 32) | lo;
        if (val != 0 && val != previous) return val;
    }
    return previous == 1u ? 2u : 1u;
}

int32_t SileadTplStore::findSlotLocked(uint32_t fid) const {
    for (size_t i = 0; i < kSileadMaxTplSlots; ++i) {
        if (index_.entries[i].fid == fid) return static_cast<int32_t>(i);
    }
    return -1;
}

uint32_t SileadTplStore::nextFidLocked() const {
    std::random_device rd;
    for (int tries = 0; tries < 256; ++tries) {
        const uint32_t a = rd();
        const uint32_t b = rd();
        const uint32_t candidate = (a ^ b) | 0x7f000000u;
        if (candidate >= kSileadMinValidFid && findSlotLocked(candidate) < 0) {
            return candidate;
        }
    }
    for (uint32_t c = 0x7f000001u; c < 0x7f001000u; ++c) {
        if (findSlotLocked(c) < 0) return c;
    }
    return 0x7f000001u;
}

int32_t SileadTplStore::writeIndexLocked() {
    if (!ensureDirectory(dir_)) return kSlErrStoOp;
    index_.initialized = 1u;
    index_.checksum = calcChecksum(reinterpret_cast<const uint8_t*>(&index_),
                                   offsetof(TplIndex, checksum));
    const std::string indexPath = joinPath("silead.tpl");
    if (!writeFileAtomic(indexPath, reinterpret_cast<const uint8_t*>(&index_), sizeof(index_))) {
        return kSlErrStoOp;
    }
    return kSlSuccess;
}

int32_t SileadTplStore::ensureLoadedLocked(bool readOnly) {
    if (loaded_) return kSlSuccess;
    std::memset(&index_, 0, sizeof(index_));

    const std::string indexPath = joinPath("silead.tpl");
    const int idxFd = ::open(indexPath.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    FILE* fp = idxFd >= 0 ? ::fdopen(idxFd, "rb") : nullptr;
    if (fp == nullptr) {
        if (idxFd >= 0) ::close(idxFd);
        index_.initialized = 1u;
        index_.dbId = readOnly ? 0u : generateNonZeroDbId(0u);
        loaded_ = true;
        if (!readOnly) {
            writeIndexLocked();
        }
        return kSlSuccess;
    }

    std::vector<uint8_t> raw(sizeof(TplIndex), 0u);
    const size_t n = std::fread(raw.data(), 1, raw.size(), fp);
    std::fclose(fp);

    if (n == sizeof(TplIndex)) {
        TplIndex candidate{};
        std::memcpy(&candidate, raw.data(), sizeof(TplIndex));
        const uint32_t expected = calcChecksum(reinterpret_cast<const uint8_t*>(&candidate),
                                               offsetof(TplIndex, checksum));
        if (candidate.checksum == expected) {
            index_ = candidate;
            uint32_t activeCount = 0;
            for (size_t i = 0; i < kSileadMaxTplSlots; ++i) {
                if (!isSafeTemplateFilename(index_.entries[i].filename)) {
                    std::memset(index_.entries[i].filename, 0, sizeof(index_.entries[i].filename));
                }
                if (index_.entries[i].fid >= kSileadMinValidFid) ++activeCount;
            }
            index_.count = activeCount;
            index_.initialized = 1u;
            loaded_ = true;
            return kSlSuccess;
        }
    } else if (n == sizeof(LegacyTplIndex)) {
        LegacyTplIndex legacy{};
        std::memcpy(&legacy, raw.data(), sizeof(LegacyTplIndex));
        const uint32_t expected = calcChecksum(reinterpret_cast<const uint8_t*>(&legacy),
                                               offsetof(LegacyTplIndex, checksum));
        if (legacy.checksum == expected) {
            std::memcpy(index_.entries, legacy.entries, sizeof(index_.entries));
            index_.count = legacy.count;
            index_.initialized = 1u;
            index_.dbId = readOnly ? 0u : generateNonZeroDbId(0u);
            uint32_t activeCount = 0;
            for (size_t i = 0; i < kSileadMaxTplSlots; ++i) {
                if (!isSafeTemplateFilename(index_.entries[i].filename)) {
                    std::memset(index_.entries[i].filename, 0, sizeof(index_.entries[i].filename));
                }
                if (index_.entries[i].fid >= kSileadMinValidFid) ++activeCount;
            }
            index_.count = activeCount;
            loaded_ = true;
            if (!readOnly) {
                writeIndexLocked();
            }
            return kSlSuccess;
        }
    }

    std::memset(&index_, 0, sizeof(index_));
    index_.initialized = 1u;
    index_.dbId = readOnly ? 0u : generateNonZeroDbId(0u);
    loaded_ = true;
    if (!readOnly) {
        writeIndexLocked();
    }
    return kSlSuccess;
}

int32_t SileadTplStore::loadIndex(bool readOnly) {
    std::lock_guard<std::mutex> guard(lock_);
    loaded_ = false;
    return ensureLoadedLocked(readOnly);
}

std::vector<uint32_t> SileadTplStore::getIdList(bool reload) {
    std::lock_guard<std::mutex> guard(lock_);
    if (reload) loaded_ = false;
    ensureLoadedLocked(false);
    std::vector<uint32_t> ids;
    for (size_t i = 0; i < kSileadMaxTplSlots; ++i) {
        if (index_.entries[i].fid >= kSileadMinValidFid) {
            ids.push_back(index_.entries[i].fid);
        }
    }
    return ids;
}

int32_t SileadTplStore::loadTemplate(uint32_t fid, std::vector<uint8_t>& out, uint32_t maxSize) {
    std::lock_guard<std::mutex> guard(lock_);
    const int32_t loadRc = ensureLoadedLocked(false);
    if (loadRc < 0) return loadRc;

    const int32_t slot = findSlotLocked(fid);
    if (slot < 0) return kSlErrStoOp;

    TplEntry& entry = index_.entries[slot];
    const uint32_t prevFails = entry.failCount;
    const uint32_t readLen = std::min(entry.size, maxSize);
    if (readLen == 0 || !isSafeTemplateFilename(entry.filename)) {
        ++entry.failCount;
    } else {
        const std::string filePath = joinPath(entry.filename);
        const int tplFd = ::open(filePath.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        FILE* fp = tplFd >= 0 ? ::fdopen(tplFd, "rb") : nullptr;
        if (fp != nullptr) {
            out.assign(readLen, 0u);
            size_t totalRead = 0;
            while (totalRead < readLen) {
                const size_t got = std::fread(out.data() + totalRead, 1, readLen - totalRead, fp);
                if (got == 0) break;
                totalRead += got;
            }
            std::fclose(fp);
            if (totalRead == readLen) {
                const uint32_t cs = calcChecksum(out.data(), out.size());
                if (cs == entry.checksum) {
                    entry.failCount = 0u;
                    if (prevFails != 0u) {
                        writeIndexLocked();
                    }
                    return static_cast<int32_t>(readLen);
                }
            }
        } else if (tplFd >= 0) {
            ::close(tplFd);
        }
        ++entry.failCount;
    }

    if (entry.failCount >= 5u) {
        if (isSafeTemplateFilename(entry.filename)) {
            ::unlink(joinPath(entry.filename).c_str());
        }
        std::memset(&entry, 0, sizeof(entry));
        if (index_.count > 0) --index_.count;
    }
    writeIndexLocked();
    out.clear();
    return kSlErrStoOp;
}

int32_t SileadTplStore::saveTemplate(const uint8_t* data, uint32_t len, uint64_t secId,
                                     uint32_t& fidInOut) {
    if (data == nullptr || len == 0) return kSlErrBadParams;
    std::lock_guard<std::mutex> guard(lock_);
    const int32_t loadRc = ensureLoadedLocked(false);
    if (loadRc < 0) return loadRc;

    uint32_t fid = fidInOut;
    if (fid < kSileadMinValidFid) {
        fid = nextFidLocked();
    }
    if (findSlotLocked(fid) >= 0) {
        return kSlErrStoOp;
    }

    int32_t targetSlot = -1;
    int32_t evictSlot = -1;
    uint32_t maxFail = 0;
    for (size_t i = 0; i < kSileadMaxTplSlots; ++i) {
        if (index_.entries[i].fid < kSileadMinValidFid) {
            targetSlot = static_cast<int32_t>(i);
            break;
        }
        if (index_.entries[i].failCount > maxFail) {
            maxFail = index_.entries[i].failCount;
            evictSlot = static_cast<int32_t>(i);
        }
    }

    bool evicting = false;
    std::string evictedFile;
    if (targetSlot < 0) {
        if (evictSlot < 0) return kSlErrStoOp;
        targetSlot = evictSlot;
        evicting = true;
        if (isSafeTemplateFilename(index_.entries[targetSlot].filename)) {
            evictedFile = joinPath(index_.entries[targetSlot].filename);
        }
    }

    if (!ensureDirectory(dir_)) return kSlErrStoOp;

    TplEntry nextEntry{};
    nextEntry.fid = fid;
    nextEntry.size = len;
    std::snprintf(nextEntry.filename, sizeof(nextEntry.filename), "f%d.dat",
                  static_cast<int32_t>(fid));
    nextEntry.checksum = calcChecksum(data, len);
    nextEntry.failCount = 0u;
    nextEntry.secId = secId;

    const std::string tplPath = joinPath(nextEntry.filename);
    if (!writeFileAtomic(tplPath, data, len)) {
        return kSlErrStoOp;
    }

    const TplEntry backupEntry = index_.entries[targetSlot];
    const uint64_t prevDbId = index_.dbId;
    const uint32_t prevCount = index_.count;
    index_.dbId = generateNonZeroDbId(prevDbId);
    index_.entries[targetSlot] = nextEntry;
    if (!evicting) {
        ++index_.count;
    }

    if (writeIndexLocked() < 0) {
        ::unlink(tplPath.c_str());
        index_.entries[targetSlot] = backupEntry;
        index_.dbId = prevDbId;
        index_.count = prevCount;
        return kSlErrStoOp;
    }

    if (evicting && !evictedFile.empty() && evictedFile != tplPath) {
        ::unlink(evictedFile.c_str());
    }

    fidInOut = fid;
    return kSlSuccess;
}

int32_t SileadTplStore::updateTemplate(uint32_t fid, const uint8_t* data, uint32_t len) {
    if (data == nullptr || len == 0) return kSlErrBadParams;
    std::lock_guard<std::mutex> guard(lock_);
    const int32_t loadRc = ensureLoadedLocked(false);
    if (loadRc < 0) return loadRc;

    const int32_t slot = findSlotLocked(fid);
    if (slot < 0) return kSlErrStoOp;

    const uint32_t cs = calcChecksum(data, len);
    TplEntry& entry = index_.entries[slot];
    if (entry.checksum == cs && entry.size == len) {
        return kSlSuccess;
    }

    if (!isSafeTemplateFilename(entry.filename) ||
        !writeFileAtomic(joinPath(entry.filename), data, len)) {
        return kSlErrStoOp;
    }

    entry.size = len;
    entry.checksum = cs;
    writeIndexLocked();
    return static_cast<int32_t>(len);
}

int32_t SileadTplStore::removeTemplate(uint32_t fid) {
    std::lock_guard<std::mutex> guard(lock_);
    const int32_t loadRc = ensureLoadedLocked(false);
    if (loadRc < 0) return loadRc;

    const int32_t slot = findSlotLocked(fid);
    if (slot < 0) return kSlSuccess;

    const TplEntry backup = index_.entries[slot];
    std::memset(&index_.entries[slot], 0, sizeof(TplEntry));
    if (index_.count > 0) --index_.count;

    if (writeIndexLocked() < 0) {
        index_.entries[slot] = backup;
        ++index_.count;
        return kSlErrStoOp;
    }

    if (isSafeTemplateFilename(backup.filename)) {
        ::unlink(joinPath(backup.filename).c_str());
    }
    return kSlSuccess;
}

int32_t SileadTplStore::removeAll() {
    std::lock_guard<std::mutex> guard(lock_);
    const int32_t loadRc = ensureLoadedLocked(false);
    if (loadRc < 0) return loadRc;

    for (size_t i = 0; i < kSileadMaxTplSlots; ++i) {
        if (isSafeTemplateFilename(index_.entries[i].filename)) {
            ::unlink(joinPath(index_.entries[i].filename).c_str());
        }
    }
    ::unlink(joinPath("silead.tpl").c_str());
    std::memset(&index_, 0, sizeof(index_));
    loaded_ = false;
    return kSlSuccess;
}

int32_t SileadTplStore::incFailCount(uint32_t fid) {
    std::lock_guard<std::mutex> guard(lock_);
    const int32_t loadRc = ensureLoadedLocked(false);
    if (loadRc < 0) return loadRc;

    const int32_t slot = findSlotLocked(fid);
    if (slot < 0) return kSlErrStoOp;

    TplEntry& entry = index_.entries[slot];
    ++entry.failCount;
    if (entry.failCount >= 5u) {
        if (isSafeTemplateFilename(entry.filename)) {
            ::unlink(joinPath(entry.filename).c_str());
        }
        std::memset(&entry, 0, sizeof(entry));
        if (index_.count > 0) --index_.count;
    }
    return writeIndexLocked();
}

uint64_t SileadTplStore::loadDbId() {
    std::lock_guard<std::mutex> guard(lock_);
    if (ensureLoadedLocked(false) < 0) return 0u;
    return index_.dbId;
}

uint64_t SileadTplStore::rotateDbId() {
    std::lock_guard<std::mutex> guard(lock_);
    if (ensureLoadedLocked(false) < 0) return 0u;
    const uint64_t prevDbId = index_.dbId;
    index_.dbId = generateNonZeroDbId(prevDbId);
    if (writeIndexLocked() < 0) {
        index_.dbId = prevDbId;
        return 0u;
    }
    return index_.dbId;
}

uint64_t SileadTplStore::getSecId(uint32_t fid) {
    std::lock_guard<std::mutex> guard(lock_);
    if (ensureLoadedLocked(false) < 0) return 0u;
    const int32_t slot = findSlotLocked(fid);
    if (slot < 0) return 0u;
    return index_.entries[slot].secId;
}

uint64_t SileadTplStore::getPrimarySecId() {
    std::lock_guard<std::mutex> guard(lock_);
    if (ensureLoadedLocked(true) < 0) return 0u;
    for (size_t i = 0; i < kSileadMaxTplSlots; ++i) {
        if (index_.entries[i].fid >= kSileadMinValidFid && index_.entries[i].secId != 0u) {
            return index_.entries[i].secId;
        }
    }
    return 0u;
}

size_t SileadTplStore::countTemplates() {
    std::lock_guard<std::mutex> guard(lock_);
    if (ensureLoadedLocked(true) < 0) return 0u;
    size_t used = 0u;
    for (size_t i = 0; i < kSileadMaxTplSlots; ++i) {
        if (index_.entries[i].fid >= kSileadMinValidFid) ++used;
    }
    return used;
}

SileadTaProtocol::SileadTaProtocol(ITkTeecTransport& transport) : transport_(transport) {}

uint64_t SileadTaProtocol::currentTimeMs() {
    timespec ts{};
    if (::clock_gettime(CLOCK_REALTIME, &ts) != 0) return 0u;
    return static_cast<uint64_t>(ts.tv_sec) * 1000u + static_cast<uint64_t>(ts.tv_nsec) / 1000000u;
}

uint64_t SileadTaProtocol::monotonicTimeMs() {
    timespec ts{};
#ifdef CLOCK_BOOTTIME
    if (::clock_gettime(CLOCK_BOOTTIME, &ts) == 0) {
        return static_cast<uint64_t>(ts.tv_sec) * 1000u + static_cast<uint64_t>(ts.tv_nsec) / 1000000u;
    }
#endif
    if (::clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0u;
    return static_cast<uint64_t>(ts.tv_sec) * 1000u + static_cast<uint64_t>(ts.tv_nsec) / 1000000u;
}

bool SileadTaProtocol::openSession() {
    if (!transport_.openSession(kSileadTaUuid)) {
        return false;
    }
    syncTimestamp(currentTimeMs());
    return true;
}

void SileadTaProtocol::closeSession() {
    if (transport_.isOpen()) {
        deinit();
        transport_.closeSession();
    }
}

int32_t SileadTaProtocol::syncTimestamp(uint64_t msec) {
    uint64_t payload = msec;
    uint32_t len = sizeof(payload);
    uint32_t status = 0;
    return sendCmdWithBufGet(kSileadSubCmdSyncTime, reinterpret_cast<uint8_t*>(&payload),
                             len, &status);
}

int32_t SileadTaProtocol::setSpiDev(const std::string& spiDev) {
    if (spiDev.empty()) return kSlErrBadParams;
    std::vector<uint8_t> buf(spiDev.begin(), spiDev.end());
    return TkTeecClient::sendModified(transport_, static_cast<uint32_t>(SileadTaCmd::kSetSpiDev),
                                      buf.data(), static_cast<uint32_t>(buf.size()), 0u, 0u, 0u);
}

int32_t SileadTaProtocol::init(const std::array<uint8_t, 48>& cfg, TaInitInfo& out) {
    out = {};
    if (cfg[8] != 0) {
        const size_t devLen = ::strnlen(reinterpret_cast<const char*>(cfg.data() + 8), 16);
        if (devLen > 0) {
            setSpiDev(std::string(reinterpret_cast<const char*>(cfg.data() + 8), devLen));
        }
    }

    const uint32_t v1 = (static_cast<uint32_t>(cfg[0]) << 24) |
                        (static_cast<uint32_t>(cfg[1]) << 16) |
                        static_cast<uint32_t>(readLe16(cfg.data() + 2));
    const uint32_t v2 = readLe32(cfg.data() + 4);
    const uint32_t v3 = (static_cast<uint32_t>(readLe16(cfg.data() + 26)) >> 1) |
                        (static_cast<uint32_t>(cfg[25]) << 16);
    const uint32_t v4 = readLe32(cfg.data() + 28);

    uint32_t outV2 = 0;
    uint32_t outV3 = 0;
    uint32_t outV4 = 0;
    const int32_t rc = TkTeecClient::sendNormal(transport_, static_cast<uint32_t>(SileadTaCmd::kInit),
                                                v1, v2, v3, v4, &outV2, &outV3, &outV4);
    if (rc >= 0) {
        out.chipId = outV2;
        out.subId = outV3;
        out.vid = outV4 & 0x7fffffffu;
        out.flag = (outV4 >> 31) & 1u;
    }
    return rc;
}

int32_t SileadTaProtocol::deinit() {
    return TkTeecClient::sendNormal(transport_, static_cast<uint32_t>(SileadTaCmd::kDeinit),
                                    0u, 0u, 0u, 0u);
}

int32_t SileadTaProtocol::init2(TaInit2Info& out, const char* tag) {
    out = {};
    if (tag == nullptr || tag[0] == '\0') return kSlErrBadParams;
    const size_t len = std::strlen(tag);
    std::vector<uint8_t> buf(tag, tag + len);
    uint32_t rawFeature = 0;
    uint32_t tplMax = 0;
    const int32_t rc = TkTeecClient::sendModified(transport_, static_cast<uint32_t>(SileadTaCmd::kInit2),
                                                  buf.data(), static_cast<uint32_t>(buf.size()),
                                                  0u, 0u, 0u, &rawFeature, &tplMax);
    if (rc >= 0) {
        out.feature = rawFeature & 0x7fffffffu;
        out.keymasterInTa = (rawFeature & 0x80000000u) != 0;
        out.tplMaxSize = tplMax;
        if ((out.feature & kSileadFeatStoreNormal) != 0 && out.tplMaxSize == 0) {
            out.tplMaxSize = kSileadDefaultTplMaxSize;
        }
    }
    return rc;
}

int32_t SileadTaProtocol::updateCfg(const uint8_t* data, uint32_t len) {
    if (data == nullptr || len == 0) return kSlErrBadParams;
    std::vector<uint8_t> copy(data, data + len);
    return TkTeecClient::sendModified(transport_, static_cast<uint32_t>(SileadTaCmd::kUpdateCfg),
                                      copy.data(), len, 0u, 0u, 0u);
}

int32_t SileadTaProtocol::getConfig(std::vector<uint8_t>& out, uint32_t maxLen) {
    if (maxLen == 0 || maxLen > kSileadTaMaxBufSize) return kSlErrBadParams;
    out.assign(maxLen, 0u);
    uint32_t actualLen = maxLen;
    const int32_t rc = TkTeecClient::sendModified(transport_, static_cast<uint32_t>(SileadTaCmd::kGetConfig),
                                                  out.data(), maxLen, 1u, 0u, 0u, &actualLen);
    if (rc < 0) {
        out.clear();
        return rc;
    }
    if (actualLen > maxLen) actualLen = maxLen;
    out.resize(actualLen);
    return rc;
}

int32_t SileadTaProtocol::getVersions(TaVersions& out) {
    out = {};
    return TkTeecClient::sendNormal(transport_, static_cast<uint32_t>(SileadTaCmd::kGetVersions),
                                    0u, 0u, 0u, 0u, &out.algoVer, &out.taVer);
}

int32_t SileadTaProtocol::getChipId(TaChipId& out) {
    out = {};
    return TkTeecClient::sendNormal(transport_, static_cast<uint32_t>(SileadTaCmd::kGetChipId),
                                    0u, 0u, 0u, 0u, &out.chipId, &out.subId);
}

int32_t SileadTaProtocol::setLogMode(uint8_t mode, uint8_t level) {
    return TkTeecClient::sendNormal(transport_, static_cast<uint32_t>(SileadTaCmd::kSetLogMode),
                                    mode, level, 0u, 0u);
}

int32_t SileadTaProtocol::modeDownload(uint8_t mode, uint8_t charging) {
    const uint32_t v1 = static_cast<uint32_t>(mode) |
                        (charging != 0 ? (static_cast<uint32_t>(charging) << 8) : 0u);
    return TkTeecClient::sendNormal(transport_, static_cast<uint32_t>(SileadTaCmd::kModeDownload),
                                    v1, 0u, 0u, 0u);
}

int32_t SileadTaProtocol::checkEsd() {
    return TkTeecClient::sendNormal(transport_, static_cast<uint32_t>(SileadTaCmd::kCheckEsd),
                                    0u, 0u, 0u, 0u);
}

int32_t SileadTaProtocol::getFingerStatus(TaFingerStatus& out) {
    out = {};
    return TkTeecClient::sendNormal(transport_, static_cast<uint32_t>(SileadTaCmd::kGetFingerStatus),
                                    0u, 0u, 0u, 0u, &out.status, &out.flags);
}

int32_t SileadTaProtocol::getOtp(TaOtpInfo& out) {
    out = {};
    return TkTeecClient::sendNormal(transport_, static_cast<uint32_t>(SileadTaCmd::kGetOtp),
                                    0u, 0u, 0u, 0u, &out.word0, &out.word1, &out.word2);
}

int32_t SileadTaProtocol::calibrate(std::vector<uint8_t>* inOutCfg) {
    uint8_t fallback[4]{};
    void* ptr = fallback;
    uint32_t len = sizeof(fallback);
    if (inOutCfg != nullptr && !inOutCfg->empty()) {
        ptr = inOutCfg->data();
        len = static_cast<uint32_t>(inOutCfg->size());
    }
    return TkTeecClient::sendModified(transport_, static_cast<uint32_t>(SileadTaCmd::kCalibrate),
                                      ptr, len, 2u, 0u, 0u);
}

int32_t SileadTaProtocol::calibrate2() {
    return TkTeecClient::sendNormal(transport_, static_cast<uint32_t>(SileadTaCmd::kCalibrate2),
                                    0u, 0u, 0u, 0u);
}

int32_t SileadTaProtocol::loadEnrollChallenge(uint64_t& outChallenge) {
    outChallenge = 0u;
    uint32_t hi = 0;
    uint32_t lo = 0;
    const int32_t rc = TkTeecClient::sendNormal(
            transport_, static_cast<uint32_t>(SileadTaCmd::kLoadEnrollChallenge),
            0u, 0u, 0u, 0u, &hi, &lo);
    if (rc >= 0) {
        outChallenge = (static_cast<uint64_t>(hi) << 32) | static_cast<uint64_t>(lo);
    }
    return rc;
}

int32_t SileadTaProtocol::setEnrollChallenge() {
    return TkTeecClient::sendNormal(transport_, static_cast<uint32_t>(SileadTaCmd::kSetEnrollChallenge),
                                    0u, 0u, 0u, 0u);
}

int32_t SileadTaProtocol::verifyEnrollChallenge(const std::array<uint8_t, kSileadHatSize>& hatBytes) {
    std::array<uint8_t, kSileadHatSize> copy = hatBytes;
    return TkTeecClient::sendModified(transport_,
                                      static_cast<uint32_t>(SileadTaCmd::kVerifyEnrollChallenge),
                                      copy.data(), static_cast<uint32_t>(copy.size()),
                                      0u, 0u, 0u);
}

int32_t SileadTaProtocol::getEnrollNum(uint32_t& outNum) {
    outNum = 0u;
    return TkTeecClient::sendNormal(transport_, static_cast<uint32_t>(SileadTaCmd::kGetEnrollNum),
                                    0u, 0u, 0u, 0u, &outNum);
}

int32_t SileadTaProtocol::enrollStart() {
    syncTimestamp(currentTimeMs());
    return TkTeecClient::sendNormal(transport_, static_cast<uint32_t>(SileadTaCmd::kEnrollStart),
                                    0u, 0u, 0u, 0u);
}

int32_t SileadTaProtocol::captureImg(uint32_t type, uint32_t retryIdx) {
    return TkTeecClient::sendNormal(transport_, static_cast<uint32_t>(SileadTaCmd::kCaptureImg),
                                    type, retryIdx, 0u, 0u);
}

int32_t SileadTaProtocol::enrollStep(uint32_t& outRemaining) {
    return TkTeecClient::sendNormal(transport_, static_cast<uint32_t>(SileadTaCmd::kEnrollStep),
                                    0u, 0u, 0u, 0u, &outRemaining);
}

int32_t SileadTaProtocol::enrollEnd(int32_t cancelFlag, uint32_t& fidInOut) {
    uint32_t fidOut = fidInOut;
    const int32_t rc = TkTeecClient::sendNormal(
            transport_, static_cast<uint32_t>(SileadTaCmd::kEnrollEnd),
            static_cast<uint32_t>(cancelFlag), fidInOut, 0u, 0u, &fidOut);
    if (rc >= 0) {
        fidInOut = fidOut;
    }
    return rc;
}

int32_t SileadTaProtocol::authStart() {
    return TkTeecClient::sendNormal(transport_, static_cast<uint32_t>(SileadTaCmd::kAuthStart),
                                    0u, 0u, 0u, 0u);
}

int32_t SileadTaProtocol::authStep(uint64_t opId, uint32_t step, uint32_t flags,
                                   TaAuthStepResult& out) {
    out = {};
    const uint32_t hi = static_cast<uint32_t>(opId >> 32);
    const uint32_t lo = static_cast<uint32_t>(opId & 0xffffffffu);
    return TkTeecClient::sendNormal(transport_, static_cast<uint32_t>(SileadTaCmd::kAuthStep),
                                    hi, lo, step, flags, &out.fid, &out.stopRetry);
}

int32_t SileadTaProtocol::authEnd() {
    return TkTeecClient::sendNormal(transport_, static_cast<uint32_t>(SileadTaCmd::kAuthEnd),
                                    0u, 0u, 0u, 0u);
}

int32_t SileadTaProtocol::loadAuthId(uint64_t& outRawAuthId) {
    outRawAuthId = 0u;
    uint32_t hi = 0;
    uint32_t lo = 0;
    const int32_t rc = TkTeecClient::sendNormal(
            transport_, static_cast<uint32_t>(SileadTaCmd::kLoadAuthId),
            0u, 0u, 0u, 0u, &hi, &lo);
    if (rc >= 0) {
        outRawAuthId = (static_cast<uint64_t>(hi) << 32) | static_cast<uint64_t>(lo);
    }
    return rc;
}

int32_t SileadTaProtocol::getAuthObj(std::array<uint8_t, kSileadHatSize>& hatInOut) {
    return TkTeecClient::sendModified(transport_, static_cast<uint32_t>(SileadTaCmd::kGetAuthObj),
                                      hatInOut.data(), static_cast<uint32_t>(hatInOut.size()),
                                      2u, 0u, 0u);
}

int32_t SileadTaProtocol::setGid(uint32_t gid) {
    return TkTeecClient::sendNormal(transport_, static_cast<uint32_t>(SileadTaCmd::kSetGid),
                                    gid, kSileadSetGidMagic, 0u, 0u);
}

int32_t SileadTaProtocol::loadUserDb(const std::string& storePath, uint32_t* outVal) {
    if (storePath.empty()) return kSlErrBadParams;
    std::vector<uint8_t> buf(storePath.begin(), storePath.end());
    return TkTeecClient::sendModified(transport_, static_cast<uint32_t>(SileadTaCmd::kLoadUserDb),
                                      buf.data(), static_cast<uint32_t>(buf.size()),
                                      0u, 0u, 0u, outVal);
}

int32_t SileadTaProtocol::fpRemove(uint32_t fid) {
    return TkTeecClient::sendNormal(transport_, static_cast<uint32_t>(SileadTaCmd::kFpRemove),
                                    fid, 0u, 0u, 0u);
}

int32_t SileadTaProtocol::getDbCount(int32_t& outCount) {
    outCount = 0;
    const int32_t rc = TkTeecClient::sendNormal(
            transport_, static_cast<uint32_t>(SileadTaCmd::kGetDbCount), 0u, 0u, 0u, 0u);
    if (rc >= 0) {
        outCount = rc;
    }
    return rc;
}

int32_t SileadTaProtocol::getFingerprints(std::vector<uint32_t>& outIds, uint32_t maxCount) {
    outIds.clear();
    if (maxCount == 0 || maxCount > (kSileadTaMaxBufSize / sizeof(uint32_t))) {
        return kSlErrBadParams;
    }
    std::vector<uint32_t> buf(maxCount, 0u);
    uint32_t actualCount = 0u;
    const int32_t rc = TkTeecClient::sendModified(
            transport_, static_cast<uint32_t>(SileadTaCmd::kGetFingerprints),
            buf.data(), static_cast<uint32_t>(buf.size() * sizeof(uint32_t)),
            1u, 0u, 0u, &actualCount);
    if (rc < 0) {
        return rc;
    }
    const uint32_t clamped = std::min(actualCount, maxCount);
    outIds.assign(buf.begin(), buf.begin() + clamped);
    return static_cast<int32_t>(clamped);
}

int32_t SileadTaProtocol::loadTemplate(uint32_t fid, const uint8_t* data, uint32_t len) {
    if (data == nullptr || len == 0 || len > kSileadTaMaxBufSize) return kSlErrBadParams;
    std::vector<uint8_t> copy(data, data + len);
    return TkTeecClient::sendModified(transport_, static_cast<uint32_t>(SileadTaCmd::kLoadTemplate),
                                      copy.data(), len, 0u, fid, 0u);
}

int32_t SileadTaProtocol::saveTemplate(std::vector<uint8_t>& outTpl, uint32_t maxSize) {
    if (maxSize == 0 || maxSize > kSileadTaMaxBufSize) return kSlErrBadParams;
    outTpl.assign(maxSize, 0u);
    uint32_t actualLen = maxSize;
    const int32_t rc = TkTeecClient::sendModified(
            transport_, static_cast<uint32_t>(SileadTaCmd::kSaveTemplate),
            outTpl.data(), maxSize, 1u, 0u, 0u, &actualLen);
    if (rc < 0) {
        outTpl.clear();
        return rc;
    }
    if (actualLen > maxSize) actualLen = maxSize;
    outTpl.resize(actualLen);
    return rc;
}

int32_t SileadTaProtocol::updateTemplate(std::vector<uint8_t>& outTpl, uint32_t& outFid,
                                         uint32_t maxSize) {
    outFid = 0u;
    if (maxSize == 0 || maxSize > kSileadTaMaxBufSize) return kSlErrBadParams;
    outTpl.assign(maxSize, 0u);
    uint32_t actualLen = maxSize;
    const int32_t rc = TkTeecClient::sendModified(
            transport_, static_cast<uint32_t>(SileadTaCmd::kUpdateTemplate),
            outTpl.data(), maxSize, 1u, 0u, 0u, &actualLen, &outFid);
    if (rc < 0) {
        outTpl.clear();
        return rc;
    }
    if (actualLen > maxSize) actualLen = maxSize;
    outTpl.resize(actualLen);
    return rc;
}

int32_t SileadTaProtocol::sendCmdWithBuf(uint32_t subcmd, const uint8_t* buf, uint32_t len) {
    uint8_t fallback = 0u;
    std::vector<uint8_t> copy;
    void* ptr = &fallback;
    uint32_t sendLen = 1u;
    if (buf != nullptr && len > 0) {
        copy.assign(buf, buf + len);
        ptr = copy.data();
        sendLen = len;
    }
    return TkTeecClient::sendModified(transport_,
                                      static_cast<uint32_t>(SileadTaCmd::kSendCmdWithBuf),
                                      ptr, sendLen, 0u, subcmd, 0u);
}

int32_t SileadTaProtocol::sendCmdWithBufGet(uint32_t subcmd, uint8_t* buf, uint32_t& lenInOut,
                                            uint32_t* outStatus) {
    if (buf == nullptr || lenInOut == 0 || lenInOut > kSileadTaMaxBufSize) {
        return kSlErrBadParams;
    }
    const uint32_t inLen = lenInOut;
    return TkTeecClient::sendModified(
            transport_, static_cast<uint32_t>(SileadTaCmd::kSendCmdWithBufGet),
            buf, inLen, 4u, subcmd, 0u, &lenInOut, outStatus);
}

}
