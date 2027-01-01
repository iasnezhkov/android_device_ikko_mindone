// Copyright 2021 The Chromium Authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#define LOG_TAG "NalParser"

#include <algorithm>
#include <limits>

#include <v4l2_codec2/common/NalParser.h>

#include <media/stagefright/foundation/ABitReader.h>

namespace android {

NalParser::NalParser(const uint8_t* data, size_t length)
      : mCurrNalDataPos(data), mDataEnd(data + length) {
    mNextNalStartCodePos = findNextStartCodePos();
}

bool NalParser::locateNextNal() {
    if (mNextNalStartCodePos == mDataEnd) return false;
    mCurrNalDataPos = mNextNalStartCodePos + kNalStartCodeLength;
    mNextNalStartCodePos = findNextStartCodePos();
    return true;
}

const uint8_t* NalParser::data() const {
    return mCurrNalDataPos;
}

size_t NalParser::length() const {
    if (mNextNalStartCodePos == mDataEnd) return mDataEnd - mCurrNalDataPos;
    size_t length = mNextNalStartCodePos - mCurrNalDataPos;

    return (length > 0 && *(mNextNalStartCodePos - 1) == 0x00) ? length - 1 : length;
}

const uint8_t* NalParser::findNextStartCodePos() const {
    return std::search(mCurrNalDataPos, mDataEnd, kNalStartCode,
                       kNalStartCode + kNalStartCodeLength);
}

bool NalParser::parseUE(ABitReader* br, uint32_t* val) {
    uint32_t numZeroes = 0;
    uint32_t bit;
    if (!br->getBitsGraceful(1, &bit)) return false;
    while (bit == 0) {
        ++numZeroes;
        if (numZeroes > 31u) return false;
        if (!br->getBitsGraceful(1, &bit)) return false;
    }
    uint32_t suffix = 0;
    if (numZeroes > 0 && !br->getBitsGraceful(numZeroes, &suffix)) return false;
    const uint64_t codeNum = ((uint64_t{1} << numZeroes) - 1u) + suffix;
    if (codeNum > std::numeric_limits<uint32_t>::max()) return false;
    *val = static_cast<uint32_t>(codeNum);
    return true;
}

bool NalParser::parseSE(ABitReader* br, int32_t* val) {
    uint32_t codeNum;
    if (!parseUE(br, &codeNum)) return false;
    if (codeNum == std::numeric_limits<uint32_t>::max()) return false;
    *val = (codeNum & 1u) ? static_cast<int32_t>((static_cast<uint64_t>(codeNum) + 1u) >> 1)
                          : -static_cast<int32_t>(codeNum >> 1);
    return true;
}

}
