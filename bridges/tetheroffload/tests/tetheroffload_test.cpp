/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#include "FlowParser.h"
#include <arpa/inet.h>
#include <linux/netlink.h>
#include <linux/netfilter/nfnetlink.h>
#include <linux/netfilter/nfnetlink_conntrack.h>
#include <netinet/in.h>
#include <cassert>
#include <cstring>
#include <iostream>
#include <vector>

namespace {
using mindone::bridges::tetheroffload::Flow;
using mindone::bridges::tetheroffload::contains;
using mindone::bridges::tetheroffload::isApOffloadInterface;
using mindone::bridges::tetheroffload::isVpnInterfaceName;
using mindone::bridges::tetheroffload::kTcpConntrackEstablished;
using mindone::bridges::tetheroffload::parseFlow;

void appendAttr(std::vector<uint8_t>& buf, uint16_t type, const void* data, size_t len) {
    nlattr h{};
    h.nla_type = type;
    h.nla_len = static_cast<uint16_t>(sizeof(h) + len);
    size_t start = buf.size();
    buf.resize(start + NLA_ALIGN(h.nla_len), 0);
    memcpy(buf.data() + start, &h, sizeof(h));
    if (len) memcpy(buf.data() + start + sizeof(h), data, len);
}

std::vector<uint8_t> buildTuple(int family, const std::array<uint8_t, 16>& src,
                                const std::array<uint8_t, 16>& dst, uint8_t proto,
                                uint16_t sport, uint16_t dport) {
    std::vector<uint8_t> ip;
    bool v4 = family == AF_INET;
    appendAttr(ip, v4 ? CTA_IP_V4_SRC : CTA_IP_V6_SRC, src.data(), v4 ? 4 : 16);
    appendAttr(ip, v4 ? CTA_IP_V4_DST : CTA_IP_V6_DST, dst.data(), v4 ? 4 : 16);

    std::vector<uint8_t> l4;
    appendAttr(l4, CTA_PROTO_NUM, &proto, 1);
    appendAttr(l4, CTA_PROTO_SRC_PORT, &sport, 2);
    appendAttr(l4, CTA_PROTO_DST_PORT, &dport, 2);

    std::vector<uint8_t> tuple;
    appendAttr(tuple, CTA_TUPLE_IP | NLA_F_NESTED, ip.data(), ip.size());
    appendAttr(tuple, CTA_TUPLE_PROTO | NLA_F_NESTED, l4.data(), l4.size());
    return tuple;
}

std::vector<uint8_t> buildCtMsg(int family, uint8_t cmd, const std::array<uint8_t, 16>& src,
                                const std::array<uint8_t, 16>& dst,
                                const std::array<uint8_t, 16>& pub, uint8_t proto,
                                uint16_t sport, uint16_t dport, uint32_t timeout,
                                uint32_t status, uint32_t mark, bool withMark,
                                uint8_t tcpState = 0, bool withTcpState = false) {
    std::vector<uint8_t> msg(NLMSG_LENGTH(sizeof(nfgenmsg)), 0);
    nlmsghdr h{};
    h.nlmsg_type = static_cast<uint16_t>((NFNL_SUBSYS_CTNETLINK << 8) | cmd);
    nfgenmsg gen{};
    gen.nfgen_family = static_cast<uint8_t>(family);
    gen.version = NFNETLINK_V0;
    memcpy(msg.data() + NLMSG_HDRLEN, &gen, sizeof(gen));

    auto orig = buildTuple(family, src, dst, proto, sport, dport);
    appendAttr(msg, CTA_TUPLE_ORIG | NLA_F_NESTED, orig.data(), orig.size());
    if (cmd == IPCTNL_MSG_CT_NEW) {
        auto reply = buildTuple(family, dst, pub, proto, dport, sport);
        appendAttr(msg, CTA_TUPLE_REPLY | NLA_F_NESTED, reply.data(), reply.size());
        uint32_t beTimeout = htonl(timeout);
        uint32_t beStatus = htonl(status);
        appendAttr(msg, CTA_TIMEOUT, &beTimeout, sizeof(beTimeout));
        appendAttr(msg, CTA_STATUS, &beStatus, sizeof(beStatus));
    }
    if (withTcpState) {
        std::vector<uint8_t> tcpInfo, protoInfo;
        appendAttr(tcpInfo, CTA_PROTOINFO_TCP_STATE, &tcpState, sizeof(tcpState));
        appendAttr(protoInfo, CTA_PROTOINFO_TCP | NLA_F_NESTED, tcpInfo.data(), tcpInfo.size());
        appendAttr(msg, CTA_PROTOINFO | NLA_F_NESTED, protoInfo.data(), protoInfo.size());
    }
    if (withMark) {
        uint32_t beMark = htonl(mark);
        appendAttr(msg, CTA_MARK, &beMark, sizeof(beMark));
    }
    h.nlmsg_len = static_cast<uint32_t>(msg.size());
    memcpy(msg.data(), &h, sizeof(h));
    return msg;
}
}

int main() {
    assert(isVpnInterfaceName("tun0"));
    assert(isVpnInterfaceName("tun1"));
    assert(isVpnInterfaceName("wg0"));
    assert(isVpnInterfaceName("ppp0"));
    assert(isVpnInterfaceName("ipsec0"));
    assert(isVpnInterfaceName("xfrm0"));
    assert(!isVpnInterfaceName("ccmni0"));
    assert(!isVpnInterfaceName("ap0"));
    assert(!isVpnInterfaceName("wlan0"));
    assert(!isVpnInterfaceName("epdg0"));
    assert(!isVpnInterfaceName(""));
    assert(!isVpnInterfaceName(nullptr));

    assert(isApOffloadInterface("ap0"));
    assert(isApOffloadInterface("ap1"));
    assert(isApOffloadInterface("ap12"));
    assert(!isApOffloadInterface("ap"));
    assert(!isApOffloadInterface("ap_br_wlan0"));
    assert(!isApOffloadInterface("ap_br_ap0"));
    assert(!isApOffloadInterface("wlan0"));
    assert(!isApOffloadInterface("ncm0"));
    assert(!isApOffloadInterface(nullptr));

    std::array<uint8_t, 16> src6{}, dst6{};
    assert(inet_pton(AF_INET6, "2001:db8:1::10", src6.data()) == 1);
    assert(inet_pton(AF_INET6, "2606:4700:4700::1111", dst6.data()) == 1);
    assert(contains("2001:db8:1::/64", AF_INET6, src6));
    assert(!contains("2001:db8:1::/64", AF_INET6, dst6));

    auto msgWithMark = buildCtMsg(AF_INET6, IPCTNL_MSG_CT_NEW, src6, dst6, src6, IPPROTO_TCP,
                                  htons(40000), htons(443), 300, 6, 0x00020064u, true);
    Flow f{};
    assert(parseFlow(msgWithMark.data(), msgWithMark.size(), &f));
    assert(f.family == AF_INET6);
    assert(f.proto == IPPROTO_TCP);
    assert(f.timeout == 300);
    assert(f.status == 6);
    assert(f.mark == 0x00020064u);
    assert(f.src == src6 && f.dst == dst6 && f.pub == src6);

    auto msgNoMark = buildCtMsg(AF_INET6, IPCTNL_MSG_CT_NEW, src6, dst6, src6, IPPROTO_UDP,
                                htons(50000), htons(53), 180, 2, 0, false);
    Flow f2{};
    assert(parseFlow(msgNoMark.data(), msgNoMark.size(), &f2));
    assert(f2.mark == 0);
    assert(f2.proto == IPPROTO_UDP);

    auto msgDel = buildCtMsg(AF_INET6, IPCTNL_MSG_CT_DELETE, src6, dst6, src6, IPPROTO_TCP,
                             htons(40000), htons(443), 0, 0, 0, false);
    Flow f3{};
    assert(parseFlow(msgDel.data(), msgDel.size(), &f3));
    assert(f3.destroy);

    auto badEsp = buildCtMsg(AF_INET6, IPCTNL_MSG_CT_NEW, src6, dst6, src6, IPPROTO_ESP,
                             htons(1), htons(1), 60, 2, 0, false);
    Flow f4{};
    assert(!parseFlow(badEsp.data(), badEsp.size(), &f4));

    auto tcpEst = buildCtMsg(AF_INET6, IPCTNL_MSG_CT_NEW, src6, dst6, src6, IPPROTO_TCP,
                             htons(40001), htons(443), 300, 6, 0, false,
                             kTcpConntrackEstablished, true);
    Flow f5{};
    assert(parseFlow(tcpEst.data(), tcpEst.size(), &f5));
    assert(f5.hasTcpState && f5.tcpState == kTcpConntrackEstablished);

    auto tcpFin = buildCtMsg(AF_INET6, IPCTNL_MSG_CT_NEW, src6, dst6, src6, IPPROTO_TCP,
                             htons(40002), htons(443), 120, 6, 0, false, 4, true);
    Flow f6{};
    assert(parseFlow(tcpFin.data(), tcpFin.size(), &f6));
    assert(f6.hasTcpState && f6.tcpState == 4);

    assert(!f.hasTcpState);

    std::cout << "PASS bridges/tetheroffload FlowParser CTA_MARK, TCP state, AP/VPN interface classification, and CIDR tests\n";
    return 0;
}
