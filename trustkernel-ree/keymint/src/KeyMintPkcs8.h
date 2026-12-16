/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "KeyMintTypes.h"

namespace mindone::keymint {

void cleanseBytes(void* ptr, size_t len);
void cleanseVector(std::vector<uint8_t>& buf);

class ScopedVectorCleanse {
  public:
    explicit ScopedVectorCleanse(std::vector<uint8_t>& buf) : buf_(buf) {}
    ~ScopedVectorCleanse() {
        cleanseVector(buf_);
    }
    ScopedVectorCleanse(const ScopedVectorCleanse&) = delete;
    ScopedVectorCleanse& operator=(const ScopedVectorCleanse&) = delete;

  private:
    std::vector<uint8_t>& buf_;
};

int32_t parsePkcs8RsaKey(const std::vector<uint8_t>& pkcs8_der, RsaKeyComponents* out);
int32_t parsePkcs8EcKey(const std::vector<uint8_t>& pkcs8_der, EcKeyComponents* out);

}
