/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <string>
#include <thread>
#include <vector>

#include "../MainProtocolFix.h"

namespace {

void check(bool condition, const char* expr, int line) {
    if (!condition) {
        fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        abort();
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

void testParseEs3gMask() {
    int mask = -1;
    CHECK(mindone::parseEs3gMask({"+ES3G: 1"}, &mask) && mask == 1);
    CHECK(mindone::parseEs3gMask({"+EIND: 128", "  +ES3G: 2  "}, &mask) && mask == 2);
    CHECK(mindone::parseEs3gMask({"+ES3G: 2,7"}, &mask) && mask == 2);
    CHECK(mindone::parseEs3gMask({"+ES3G:4, 3"}, &mask) && mask == 4);
    CHECK(mindone::parseEs3gMask({"+ES3G:8"}, &mask) && mask == 8);

    mask = 99;
    CHECK(!mindone::parseEs3gMask({}, &mask) && mask == 99);
    CHECK(!mindone::parseEs3gMask({"+ES3G:"}, &mask));
    CHECK(!mindone::parseEs3gMask({"+ES3G: 0"}, &mask));
    CHECK(!mindone::parseEs3gMask({"+ES3G: -1"}, &mask));
    CHECK(!mindone::parseEs3gMask({"+ES3G: 2abc"}, &mask));
    CHECK(!mindone::parseEs3gMask({"+ES3G: 999999999"}, &mask));
    CHECK(!mindone::parseEs3gMask({"AT+ES3G?"}, &mask));
    CHECK(!mindone::parseEs3gMask({"+ES3G: 2"}, nullptr));
}

void testNonSingleSimSkipped() {
    std::vector<std::string> cmds;
    std::vector<std::string> props;
    mindone::MainProtocolFixReport report;
    auto outcome = mindone::ensureSingleSimMainProtocol(
            false,
            [&](const char* cmd) {
                cmds.emplace_back(cmd);
                return mindone::AtResponse{mindone::AtStatus::kOk, {"+ES3G: 2"}};
            },
            [&](const char* val) { props.emplace_back(val); }, &report);
    CHECK(outcome == mindone::MainProtocolFixOutcome::kSkippedNonSingleSim);
    CHECK(cmds.empty());
    CHECK(props.empty());
}

void testAlreadySlot1SyncsSimSwitchWithoutAtWrites() {
    std::vector<std::string> cmds;
    std::vector<std::string> props;
    mindone::MainProtocolFixReport report;
    auto outcome = mindone::ensureSingleSimMainProtocol(
            true,
            [&](const char* cmd) {
                cmds.emplace_back(cmd);
                return mindone::AtResponse{mindone::AtStatus::kOk, {"+ES3G: 1"}};
            },
            [&](const char* val) { props.emplace_back(val); }, &report);
    CHECK(outcome == mindone::MainProtocolFixOutcome::kAlreadySlot1);
    CHECK(report.initial_mask == 1 && report.final_mask == 1);
    CHECK(cmds.size() == 1 && cmds[0] == "AT+ES3G?");
    CHECK(props.size() == 1 && props[0] == "1");
}

void testImmediateFixViaEs3gLte() {
    std::vector<std::string> cmds;
    std::vector<std::string> props;
    int mask = 2;
    mindone::MainProtocolFixReport report;
    auto outcome = mindone::ensureSingleSimMainProtocol(
            true,
            [&](const char* cmd) {
                cmds.emplace_back(cmd);
                if (strcmp(cmd, "AT+ES3G?") == 0) {
                    return mindone::AtResponse{mindone::AtStatus::kOk,
                                               {"+ES3G: " + std::to_string(mask)}};
                }
                if (strcmp(cmd, "AT+ES3G = 1,7") == 0) {
                    mask = 1;
                    return mindone::AtResponse{mindone::AtStatus::kOk, {}};
                }
                return mindone::AtResponse{mindone::AtStatus::kError, {}};
            },
            [&](const char* val) { props.emplace_back(val); }, &report);
    CHECK(outcome == mindone::MainProtocolFixOutcome::kFixedImmediate);
    CHECK(report.initial_mask == 2 && report.final_mask == 1);
    CHECK(cmds.size() == 3);
    CHECK(cmds[0] == "AT+ES3G?" && cmds[1] == "AT+ES3G = 1,7" && cmds[2] == "AT+ES3G?");
    CHECK(props.size() == 1 && props[0] == "1");
}

void testLegacyEs3gOkPendingRebootSkipsDssFallback() {
    std::vector<std::string> cmds;
    std::vector<std::string> props;
    mindone::MainProtocolFixReport report;
    auto outcome = mindone::ensureSingleSimMainProtocol(
            true,
            [&](const char* cmd) {
                cmds.emplace_back(cmd);
                if (strcmp(cmd, "AT+ES3G?") == 0) {
                    return mindone::AtResponse{mindone::AtStatus::kOk, {"+ES3G: 2"}};
                }
                if (strcmp(cmd, "AT+ES3G = 1,7") == 0) {
                    return mindone::AtResponse{mindone::AtStatus::kOk, {}};
                }
                return mindone::AtResponse{mindone::AtStatus::kError, {}};
            },
            [&](const char* val) { props.emplace_back(val); }, &report);
    CHECK(outcome == mindone::MainProtocolFixOutcome::kFixedPendingReboot);
    CHECK(report.initial_mask == 2 && report.final_mask == 2);
    CHECK(cmds.size() == 3);
    CHECK(cmds[0] == "AT+ES3G?" && cmds[1] == "AT+ES3G = 1,7" && cmds[2] == "AT+ES3G?");
    CHECK(props.size() == 1 && props[0] == "1");
}

void testDssNoResetFallbackUsesEpsmap() {
    std::vector<std::string> cmds;
    std::vector<std::string> props;
    int mask = 2;
    mindone::MainProtocolFixReport report;
    auto outcome = mindone::ensureSingleSimMainProtocol(
            true,
            [&](const char* cmd) {
                cmds.emplace_back(cmd);
                if (strcmp(cmd, "AT+ES3G?") == 0) {
                    return mindone::AtResponse{mindone::AtStatus::kOk,
                                               {"+ES3G: " + std::to_string(mask)}};
                }
                if (strcmp(cmd, "AT+ES3G = 1,7") == 0) {
                    return mindone::AtResponse{mindone::AtStatus::kError, {}};
                }
                if (strcmp(cmd, "AT+EPSMAP=1,7") == 0) {
                    mask = 1;
                    return mindone::AtResponse{mindone::AtStatus::kOk, {}};
                }
                return mindone::AtResponse{mindone::AtStatus::kOk, {}};
            },
            [&](const char* val) { props.emplace_back(val); }, &report);
    CHECK(outcome == mindone::MainProtocolFixOutcome::kFixedImmediate);
    CHECK(report.initial_mask == 2 && report.final_mask == 1);
    CHECK(cmds.size() == 7);
    CHECK(cmds[2] == "AT+EFUN=0,3" && cmds[3] == "AT+EBOOT=1" && cmds[4] == "AT+ESIMMAP=1" &&
          cmds[5] == "AT+EPSMAP=1,7" && cmds[6] == "AT+ES3G?");
    CHECK(props.size() == 1 && props[0] == "1");
}

void testPendingRebootFallbackToEs3g3g() {
    std::vector<std::string> cmds;
    std::vector<std::string> props;
    mindone::MainProtocolFixReport report;
    auto outcome = mindone::ensureSingleSimMainProtocol(
            true,
            [&](const char* cmd) {
                cmds.emplace_back(cmd);
                if (strcmp(cmd, "AT+ES3G?") == 0) {
                    return mindone::AtResponse{mindone::AtStatus::kOk, {"+ES3G: 2"}};
                }
                if (strcmp(cmd, "AT+ES3G = 1,7") == 0 || strcmp(cmd, "AT+ESIMMAP=1") == 0 ||
                    strcmp(cmd, "AT+EPSMAP=1,7") == 0) {
                    return mindone::AtResponse{mindone::AtStatus::kError, {}};
                }
                return mindone::AtResponse{mindone::AtStatus::kOk, {}};
            },
            [&](const char* val) { props.emplace_back(val); }, &report);
    CHECK(outcome == mindone::MainProtocolFixOutcome::kFixedPendingReboot);
    CHECK(report.initial_mask == 2 && report.final_mask == 2);
    CHECK(cmds.size() == 9);
    CHECK(cmds[5] == "AT+EPSMAP=1,7" && cmds[6] == "AT+ES3G = 1,7" && cmds[7] == "AT+ES3G = 1,3" &&
          cmds[8] == "AT+ES3G?");
    CHECK(props.size() == 1 && props[0] == "1");
}

void testQueryFailureNeverWrites() {
    for (mindone::AtStatus st :
         {mindone::AtStatus::kError, mindone::AtStatus::kTimeout, mindone::AtStatus::kIoError}) {
        std::vector<std::string> cmds;
        std::vector<std::string> props;
        auto outcome = mindone::ensureSingleSimMainProtocol(
                true,
                [&](const char* cmd) {
                    cmds.emplace_back(cmd);
                    return mindone::AtResponse{st, {}};
                },
                [&](const char* val) { props.emplace_back(val); });
        CHECK(outcome == mindone::MainProtocolFixOutcome::kQueryFailed);
        CHECK(cmds.size() == 1 && cmds[0] == "AT+ES3G?");
        CHECK(props.empty());
    }
}

void testImmediateResetDuringEs3gWriteSyncsSimSwitch() {
    std::vector<std::string> cmds;
    std::vector<std::string> props;
    auto outcome = mindone::ensureSingleSimMainProtocol(
            true,
            [&](const char* cmd) {
                cmds.emplace_back(cmd);
                if (strcmp(cmd, "AT+ES3G?") == 0) {
                    return mindone::AtResponse{mindone::AtStatus::kOk, {"+ES3G: 2"}};
                }
                return mindone::AtResponse{mindone::AtStatus::kIoError, {}};
            },
            [&](const char* val) { props.emplace_back(val); });
    CHECK(outcome == mindone::MainProtocolFixOutcome::kFixedPendingReboot);
    CHECK(cmds.size() == 2);
    CHECK(props.size() == 1 && props[0] == "1");
}

void testFallbackTransportFailureWithoutWriteReturnsWriteFailed() {
    std::vector<std::string> cmds;
    std::vector<std::string> props;
    auto outcome = mindone::ensureSingleSimMainProtocol(
            true,
            [&](const char* cmd) {
                cmds.emplace_back(cmd);
                if (strcmp(cmd, "AT+ES3G?") == 0) {
                    return mindone::AtResponse{mindone::AtStatus::kOk, {"+ES3G: 2"}};
                }
                if (strcmp(cmd, "AT+ES3G = 1,7") == 0) {
                    return mindone::AtResponse{mindone::AtStatus::kError, {}};
                }
                return mindone::AtResponse{mindone::AtStatus::kTimeout, {}};
            },
            [&](const char* val) { props.emplace_back(val); });
    CHECK(outcome == mindone::MainProtocolFixOutcome::kWriteFailed);
    CHECK(cmds.size() == 3 && cmds[2] == "AT+EFUN=0,3");
    CHECK(props.empty());
}

void testSendAtOnFdPosixExchange() {
    int sv[2] = {-1, -1};
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    CHECK(fcntl(sv[0], F_SETFL, O_NONBLOCK) == 0);

    const char* stale = "+STALE: 99\r\n";
    CHECK(write(sv[1], stale, strlen(stale)) == static_cast<ssize_t>(strlen(stale)));

    std::thread peer([fd = sv[1]]() {
        char buf[64] = {};
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        CHECK(n > 0 && strcmp(buf, "AT+ES3G?\r") == 0);
        const char* p1 = "AT+ES3G?\r\n+EIND: 128\r\n+ES3";
        const char* p2 = "G: 2\r\n\r\nOK\r\n";
        CHECK(write(fd, p1, strlen(p1)) == static_cast<ssize_t>(strlen(p1)));
        usleep(10000);
        CHECK(write(fd, p2, strlen(p2)) == static_cast<ssize_t>(strlen(p2)));

        memset(buf, 0, sizeof(buf));
        n = read(fd, buf, sizeof(buf) - 1);
        CHECK(n > 0 && strcmp(buf, "AT+ES3G = 1,7\r") == 0);
        const char* err = "+CME ERROR: 100\r\n";
        CHECK(write(fd, err, strlen(err)) == static_cast<ssize_t>(strlen(err)));

        memset(buf, 0, sizeof(buf));
        n = read(fd, buf, sizeof(buf) - 1);
        CHECK(n > 0);
        close(fd);
    });

    mindone::AtResponse r1 = mindone::sendAtOnFd(sv[0], "AT+ES3G?", 500);
    CHECK(r1.status == mindone::AtStatus::kOk);
    int mask = 0;
    CHECK(mindone::parseEs3gMask(r1.lines, &mask) && mask == 2);

    mindone::AtResponse r2 = mindone::sendAtOnFd(sv[0], "AT+ES3G = 1,7", 500);
    CHECK(r2.status == mindone::AtStatus::kError);

    mindone::AtResponse r3 = mindone::sendAtOnFd(sv[0], "AT+ESIMMAP=1", 500);
    CHECK(r3.status == mindone::AtStatus::kIoError);

    peer.join();
    close(sv[0]);

    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    CHECK(fcntl(sv[0], F_SETFL, O_NONBLOCK) == 0);
    mindone::AtResponse r4 = mindone::sendAtOnFd(sv[0], "AT+ES3G?", 60);
    CHECK(r4.status == mindone::AtStatus::kTimeout);
    close(sv[0]);
    close(sv[1]);
}

void testWaitForMuxPtyRecreate() {
    char dir_tmpl[] = "/tmp/mindone-es3g-XXXXXX";
    char* dir = mkdtemp(dir_tmpl);
    CHECK(dir != nullptr);
    const std::string link_path = std::string(dir) + "/pttycmd1";
    CHECK(symlink("/dev/null", link_path.c_str()) == 0);

    const mindone::MuxPtySnapshot before_snap = mindone::captureMuxPtySnapshot(link_path.c_str());
    CHECK(before_snap.valid);
    CHECK(before_snap.link_target == "/dev/null");

    std::thread replacer([link_path]() {
        usleep(20000);
        CHECK(unlink(link_path.c_str()) == 0);
        CHECK(symlink("/dev/zero", link_path.c_str()) == 0);
    });

    CHECK(mindone::waitForMuxPtyRecreate(link_path.c_str(), before_snap, 500));
    replacer.join();

    const mindone::MuxPtySnapshot after_snap = mindone::captureMuxPtySnapshot(link_path.c_str());
    CHECK(after_snap.valid);
    CHECK(after_snap.link_target == "/dev/zero");
    CHECK(!mindone::waitForMuxPtyRecreate(link_path.c_str(), after_snap, 30));

    CHECK(unlink(link_path.c_str()) == 0);
    CHECK(rmdir(dir) == 0);
}

}

int main() {
    testParseEs3gMask();
    testNonSingleSimSkipped();
    testAlreadySlot1SyncsSimSwitchWithoutAtWrites();
    testImmediateFixViaEs3gLte();
    testLegacyEs3gOkPendingRebootSkipsDssFallback();
    testDssNoResetFallbackUsesEpsmap();
    testPendingRebootFallbackToEs3g3g();
    testQueryFailureNeverWrites();
    testImmediateResetDuringEs3gWriteSyncsSimSwitch();
    testFallbackTransportFailureWithoutWriteReturnsWriteFailed();
    testSendAtOnFdPosixExchange();
    testWaitForMuxPtyRecreate();
    printf("MAIN_PROTOCOL_FIX_TESTS_PASS\n");
    return 0;
}
