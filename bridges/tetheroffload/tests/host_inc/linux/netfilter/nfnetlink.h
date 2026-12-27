/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include <cstdint>
struct nfgenmsg {
    uint8_t nfgen_family;
    uint8_t version;
    uint16_t res_id;
};
#define NFNETLINK_V0 0
#define NFNL_SUBSYS_CTNETLINK 1
