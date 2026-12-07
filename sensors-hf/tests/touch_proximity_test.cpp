/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "TouchProximity.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

int g_failures = 0;

void check(bool ok, const char* expr, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(x) check((x), #x, __LINE__)

bool writeText(const std::string& path, const char* content) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    const size_t len = std::strlen(content);
    const ssize_t n = ::write(fd, content, len);
    ::close(fd);
    return n == static_cast<ssize_t>(len);
}

std::string readText(const std::string& path) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return "";
    char buf[128];
    const ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
    ::close(fd);
    if (n <= 0) return "";
    buf[n] = '\0';
    return std::string(buf);
}

void test_parse_state() {
    using mindone::sensors::TouchProximity;
    TouchProximity::Sample s{};

    CHECK(TouchProximity::parseState("0 123456789\n", &s));
    CHECK(s.near && s.timestampNs == 123456789LL);
    CHECK(TouchProximity::distanceCm(s.near) == 0.0f);

    CHECK(TouchProximity::parseState("1 987654321000\n", &s));
    CHECK(!s.near && s.timestampNs == 987654321000LL);
    CHECK(TouchProximity::distanceCm(s.near) == 5.0f);

    CHECK(TouchProximity::parseState("1\n", &s));
    CHECK(!s.near && s.timestampNs == 0);

    CHECK(TouchProximity::parseState("0", &s));
    CHECK(s.near && s.timestampNs == 0);

    CHECK(!TouchProximity::parseState(nullptr, &s));
    CHECK(!TouchProximity::parseState("0 10", nullptr));
    CHECK(!TouchProximity::parseState("", &s));
    CHECK(!TouchProximity::parseState("2 100\n", &s));
    CHECK(!TouchProximity::parseState("1 -5\n", &s));
    CHECK(!TouchProximity::parseState("1 100 garbage\n", &s));
    CHECK(!TouchProximity::parseState("abc\n", &s));
}

void test_sysfs_io() {
    using mindone::sensors::TouchProximity;
    char dirTpl[] = "/tmp/mindone-touch-prox-XXXXXX";
    char* dir = ::mkdtemp(dirTpl);
    CHECK(dir != nullptr);
    if (dir == nullptr) return;

    const std::string enablePath = std::string(dir) + "/hyn_prox_enable";
    const std::string statePath = std::string(dir) + "/hyn_prox_state";
    TouchProximity prox(enablePath, statePath);
    CHECK(!prox.probe());

    CHECK(writeText(enablePath, "0\n"));
    CHECK(writeText(statePath, "1 1000000\n"));
    CHECK(prox.probe());

    CHECK(prox.setEnabled(true));
    CHECK(readText(enablePath) == "1\n");

    const int fd = prox.openStateFd();
    CHECK(fd >= 0);

    TouchProximity::Sample s{};
    CHECK(prox.readStateFd(fd, &s));
    CHECK(!s.near && s.timestampNs == 1000000LL);

    CHECK(writeText(statePath, "0 2000000\n"));
    CHECK(prox.readStateFd(fd, &s));
    CHECK(s.near && s.timestampNs == 2000000LL);

    CHECK(writeText(statePath, "1 3000000\n"));
    CHECK(prox.readStateFd(fd, &s));
    CHECK(!s.near && s.timestampNs == 3000000LL);

    CHECK(prox.setEnabled(false));
    CHECK(readText(enablePath) == "0\n");

    ::close(fd);
    ::unlink(enablePath.c_str());
    ::unlink(statePath.c_str());
    ::rmdir(dir);
}

}

int main() {
    test_parse_state();
    test_sysfs_io();
    if (g_failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("touch_proximity_test: PASS\n");
    return 0;
}
