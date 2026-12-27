/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
enum cntl_msg_types {
    IPCTNL_MSG_CT_NEW = 0,
    IPCTNL_MSG_CT_GET = 1,
    IPCTNL_MSG_CT_DELETE = 2,
};
enum ctattr_type {
    CTA_UNSPEC = 0,
    CTA_TUPLE_ORIG = 1,
    CTA_TUPLE_REPLY = 2,
    CTA_STATUS = 3,
    CTA_PROTOINFO = 4,
    CTA_TIMEOUT = 7,
    CTA_MARK = 8,
    CTA_ID = 12,
    CTA_ZONE = 18,
};
enum ctattr_tuple {
    CTA_TUPLE_UNSPEC = 0,
    CTA_TUPLE_IP = 1,
    CTA_TUPLE_PROTO = 2,
};
enum ctattr_ip {
    CTA_IP_UNSPEC = 0,
    CTA_IP_V4_SRC = 1,
    CTA_IP_V4_DST = 2,
    CTA_IP_V6_SRC = 3,
    CTA_IP_V6_DST = 4,
};
enum ctattr_l4proto {
    CTA_PROTO_UNSPEC = 0,
    CTA_PROTO_NUM = 1,
    CTA_PROTO_SRC_PORT = 2,
    CTA_PROTO_DST_PORT = 3,
};
enum ctattr_protoinfo {
    CTA_PROTOINFO_UNSPEC = 0,
    CTA_PROTOINFO_TCP = 1,
};
enum ctattr_protoinfo_tcp {
    CTA_PROTOINFO_TCP_UNSPEC = 0,
    CTA_PROTOINFO_TCP_STATE = 1,
};
