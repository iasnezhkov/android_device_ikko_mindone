// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>

namespace aidl::android::hardware::gnss {

struct IGnss {
    static constexpr int32_t ERROR_GENERIC = 5;
};

}

namespace ndk {

class ScopedAStatus {
public:
    static ScopedAStatus ok() { return ScopedAStatus(true, 0); }
    static ScopedAStatus fromServiceSpecificError(int32_t code) { return ScopedAStatus(false, code); }
    bool isOk() const { return ok_; }
    int32_t getServiceSpecificError() const { return code_; }

private:
    ScopedAStatus(bool ok, int32_t code) : ok_(ok), code_(code) {}
    bool ok_;
    int32_t code_;
};

}
