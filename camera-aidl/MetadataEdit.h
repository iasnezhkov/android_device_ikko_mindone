/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <system/camera_metadata.h>

#include <cstdint>
#include <cstring>
#include <memory>
#include <type_traits>
#include <vector>

extern "C" {
ANDROID_API metadata_vendor_id_t get_camera_metadata_vendor_id(const camera_metadata_t* meta);
ANDROID_API void set_camera_metadata_vendor_id(camera_metadata_t* meta, metadata_vendor_id_t id);
}

namespace mindone::camera {

using Metadata = std::unique_ptr<camera_metadata_t, decltype(&free_camera_metadata)>;

template <class T>
constexpr int metadataEntryType() {
    if constexpr (std::is_same_v<T, uint8_t>) {
        return TYPE_BYTE;
    } else if constexpr (std::is_same_v<T, int32_t>) {
        return TYPE_INT32;
    } else if constexpr (std::is_same_v<T, float>) {
        return TYPE_FLOAT;
    } else if constexpr (std::is_same_v<T, int64_t>) {
        return TYPE_INT64;
    } else if constexpr (std::is_same_v<T, double>) {
        return TYPE_DOUBLE;
    } else if constexpr (std::is_same_v<T, camera_metadata_rational_t>) {
        return TYPE_RATIONAL;
    } else {
        return -1;
    }
}

template <class T>
std::vector<T> values(const camera_metadata_t* metadata, uint32_t tag) {
    constexpr int expectedType = metadataEntryType<T>();
    static_assert(expectedType >= 0, "unsupported camera metadata value type");
    camera_metadata_ro_entry_t entry;
    if (find_camera_metadata_ro_entry(metadata, tag, &entry) != 0) return {};
    if (entry.type != expectedType) return {};
    if (entry.count == 0) return {};
    std::vector<T> out(entry.count);
    std::memcpy(out.data(), entry.data.u8, entry.count * sizeof(T));
    return out;
}

inline bool store(camera_metadata_t* metadata, uint32_t tag, const void* data, size_t count) {
    camera_metadata_entry_t entry;
    if (find_camera_metadata_entry(metadata, tag, &entry) == 0) {
        if (count == 0) return delete_camera_metadata_entry(metadata, entry.index) == 0;
        return update_camera_metadata_entry(metadata, entry.index, data, count, nullptr) == 0;
    }
    if (count == 0) return true;
    constexpr uint32_t kVendorTagStart = 0x80000000U;
    metadata_vendor_id_t savedVendor = CAMERA_METADATA_INVALID_VENDOR_ID;
    bool clearedVendor = false;
    if (tag >= kVendorTagStart) {
        savedVendor = get_camera_metadata_vendor_id(metadata);
        if (savedVendor != CAMERA_METADATA_INVALID_VENDOR_ID) {
            set_camera_metadata_vendor_id(metadata, CAMERA_METADATA_INVALID_VENDOR_ID);
            clearedVendor = true;
        }
    }
    const bool ok = add_camera_metadata_entry(metadata, tag, data, count) == 0;
    if (clearedVendor) {
        set_camera_metadata_vendor_id(metadata, savedVendor);
    }
    return ok;
}

inline std::vector<uint64_t> aligned(const std::vector<uint8_t>& bytes) {
    std::vector<uint64_t> copy((bytes.size() + 7) / 8);
    std::memcpy(copy.data(), bytes.data(), bytes.size());
    return copy;
}

template <class T>
std::vector<T> peek(const std::vector<uint8_t>& bytes, uint32_t tag) {
    if (bytes.empty()) return {};
    auto copy = aligned(bytes);
    const auto* metadata = reinterpret_cast<const camera_metadata_t*>(copy.data());
    size_t size = bytes.size();
    if (validate_camera_metadata_structure(metadata, &size) != 0) return {};
    return values<T>(metadata, tag);
}

class MetadataView {
public:
    explicit MetadataView(const std::vector<uint8_t>& bytes) {
        if (bytes.empty()) return;
        copy_ = aligned(bytes);
        const auto* candidate = reinterpret_cast<const camera_metadata_t*>(copy_.data());
        size_t size = bytes.size();
        if (validate_camera_metadata_structure(candidate, &size) != 0) return;
        metadata_ = candidate;
    }

    bool valid() const { return metadata_ != nullptr; }

    template <class T>
    std::vector<T> read(uint32_t tag) const {
        if (metadata_ == nullptr) return {};
        return values<T>(metadata_, tag);
    }

private:
    std::vector<uint64_t> copy_;
    const camera_metadata_t* metadata_ = nullptr;
};

template <class Edit>
bool editMetadata(std::vector<uint8_t>* bytes, size_t extraEntries, size_t extraData, Edit edit) {
    Metadata metadata(nullptr, free_camera_metadata);
    if (bytes->empty()) {
        if (extraEntries == 0) return false;
        metadata.reset(allocate_camera_metadata(extraEntries, extraData));
        if (!metadata) return false;
    } else {
        auto copy = aligned(*bytes);
        const auto* source = reinterpret_cast<const camera_metadata_t*>(copy.data());
        size_t size = bytes->size();
        if (validate_camera_metadata_structure(source, &size) != 0) return false;
        metadata.reset(allocate_camera_metadata(get_camera_metadata_entry_count(source) + extraEntries,
                                                get_camera_metadata_data_count(source) + extraData));
        if (!metadata || append_camera_metadata(metadata.get(), source) != 0) return false;
    }
    if (!edit(metadata.get())) return false;
    Metadata compact(clone_camera_metadata(metadata.get()), free_camera_metadata);
    if (!compact) return false;
    const auto* raw = reinterpret_cast<const uint8_t*>(compact.get());
    bytes->assign(raw, raw + get_camera_metadata_size(compact.get()));
    return true;
}

}
