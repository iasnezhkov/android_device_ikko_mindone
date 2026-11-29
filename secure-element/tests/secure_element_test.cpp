// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#include "ApduCodec.h"

#include <cassert>

using namespace mindone::se_codec;

int main() {
    assert(hex({}) == "");
    assert(hex({0x00, 0x0a, 0xfe, 0xff}) == "000AFEFF");

    Bytes decoded;
    assert(unhex("", &decoded) && decoded.empty());
    assert(unhex("00aBfF", &decoded) && decoded == Bytes({0x00, 0xab, 0xff}));
    assert(!unhex("0", &decoded) && decoded.empty());
    assert(!unhex("0g", &decoded) && decoded.empty());
    assert(!unhex("zz", &decoded) && decoded.empty());

    assert(isValidAid({}));
    assert(!isValidAid({1, 2, 3, 4}));
    assert(isValidAid({1, 2, 3, 4, 5}));
    assert(isValidAid(Bytes(16, 0xaa)));
    assert(!isValidAid(Bytes(17, 0xaa)));

    assert(decodeChannelFromCla(0x00) == 0);
    assert(decodeChannelFromCla(0x03) == 3);
    assert(decodeChannelFromCla(0x82) == 2);
    assert(decodeChannelFromCla(0x40) == 4);
    assert(decodeChannelFromCla(0x4f) == 19);
    assert(decodeChannelFromCla(0xc5) == 9);

    ParsedApdu p;
    assert(!parseApduFrame({0x00, 0xa4, 0x04}, &p));
    assert(!parseApduFrame(Bytes(262, 0x01), &p));
    assert(!parseApduFrame({0x00, 0x70, 0x00, 0x00}, &p));

    assert(parseApduFrame({0x00, 0xa4, 0x04, 0x00}, &p));
    assert(p.channel == 0 && p.cla == 0x00 && p.ins == 0xa4 && p.p3 == -1 && p.dataHex.empty());

    assert(parseApduFrame({0x01, 0xc0, 0x00, 0x00, 0x10}, &p));
    assert(p.channel == 1 && p.p3 == 0x10 && p.dataHex.empty());

    assert(parseApduFrame({0x42, 0xa4, 0x04, 0x00, 0x02, 0xde, 0xad}, &p));
    assert(p.channel == 6 && p.p3 == 2 && p.dataHex == "DEAD");

    assert(parseApduFrame({0x00, 0xa4, 0x04, 0x00, 0x02, 0xca, 0xfe, 0x00}, &p));
    assert(p.channel == 0 && p.p3 == 2 && p.dataHex == "CAFE00");

    assert(!parseApduFrame({0x00, 0xa4, 0x04, 0x00, 0x00, 0x01}, &p));
    assert(!parseApduFrame({0x00, 0xa4, 0x04, 0x00, 0x03, 0x01, 0x02}, &p));

    Bytes sel = buildSelectAidApdu({0xa0, 0x00, 0x00, 0x01, 0x51}, 0x0c);
    assert(sel == Bytes({0x00, 0xa4, 0x04, 0x0c, 0x05, 0xa0, 0x00, 0x00, 0x01, 0x51}));
    assert(parseApduFrame(sel, &p) && p.dataHex == "A000000151");

    assert(needsGetResponse(0x61));
    assert(needsGetResponse(0x9f));
    assert(!needsGetResponse(0x90));
    assert(!needsGetResponse(0x6a));

    return 0;
}
