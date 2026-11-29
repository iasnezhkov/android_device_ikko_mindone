// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mindone::se_codec {

using Bytes = std::vector<uint8_t>;

struct ParsedApdu {
    int channel = 0;
    uint8_t cla = 0;
    uint8_t ins = 0;
    uint8_t p1 = 0;
    uint8_t p2 = 0;
    int p3 = -1;
    std::string dataHex;
};

inline std::string hex(const Bytes& bytes) {
    std::string out;
    out.reserve(bytes.size() * 2);
    for (uint8_t b : bytes) {
        out += "0123456789ABCDEF"[b >> 4];
        out += "0123456789ABCDEF"[b & 15];
    }
    return out;
}

inline bool unhex(const std::string& text, Bytes* out) {
    out->clear();
    if (text.size() % 2) return false;
    auto digit = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    out->reserve(text.size() / 2);
    for (size_t i = 0; i < text.size(); i += 2) {
        int a = digit(text[i]), b = digit(text[i + 1]);
        if (a < 0 || b < 0) {
            out->clear();
            return false;
        }
        out->push_back(static_cast<uint8_t>((a << 4) | b));
    }
    return true;
}

inline bool isValidAid(const Bytes& aid) {
    return aid.empty() || (aid.size() >= 5 && aid.size() <= 16);
}

inline int decodeChannelFromCla(uint8_t cla) {
    return (cla & 0x40) ? 4 + (cla & 15) : (cla & 3);
}

inline bool parseApduFrame(const Bytes& data, ParsedApdu* out) {
    if (!out || data.size() < 4 || data.size() > 261) return false;
    if (data[1] == 0x70) return false;
    ParsedApdu parsed;
    parsed.channel = decodeChannelFromCla(data[0]);
    parsed.cla = data[0];
    parsed.ins = data[1];
    parsed.p1 = data[2];
    parsed.p2 = data[3];
    parsed.p3 = data.size() == 4 ? -1 : data[4];
    if (data.size() > 5) {
        size_t lc = data[4];
        if (lc == 0 || (data.size() != 5 + lc && data.size() != 6 + lc)) return false;
        parsed.dataHex = hex(Bytes(data.begin() + 5, data.end()));
    }
    *out = std::move(parsed);
    return true;
}

inline Bytes buildSelectAidApdu(const Bytes& aid, uint8_t p2) {
    Bytes select{0x00, 0xa4, 0x04, p2, static_cast<uint8_t>(aid.size())};
    select.insert(select.end(), aid.begin(), aid.end());
    return select;
}

inline bool needsGetResponse(uint8_t sw1) {
    return sw1 == 0x61 || sw1 == 0x9f;
}

}
