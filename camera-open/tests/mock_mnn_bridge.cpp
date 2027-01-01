/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/MnnBridgeAbi.h"

#include <algorithm>
#include <cstring>
#include <new>

#define MINDONE_MOCK_EXPORT __attribute__((visibility("default")))

struct MindoneMnnModel {
    char tag = 0;
    int32_t w = 256;
    int32_t h = 256;
    int32_t c = 4;
    int32_t is_nhwc = 0;
    bool using_opencl = false;
    bool reject_resize = false;
    bool portrait_ellipse = false;
};

extern "C" {

MINDONE_MOCK_EXPORT uint32_t mindone_mnn_bridge_abi_version(void) {
    return MINDONE_MNN_BRIDGE_ABI_VERSION;
}

MINDONE_MOCK_EXPORT MindoneMnnModel* mindone_mnn_model_load(const uint8_t* model_buf,
                                                            size_t model_bytes, int32_t try_opencl,
                                                            const char* cache_path,
                                                            uint32_t threads,
                                                            int32_t* out_using_opencl) {
    (void)cache_path;
    (void)threads;
    if (out_using_opencl) {
        *out_using_opencl = 0;
    }
    if (!model_buf || model_bytes < 4U) {
        return nullptr;
    }
    auto* m = new (std::nothrow) MindoneMnnModel();
    if (!m) {
        return nullptr;
    }
    if (std::memcmp(model_buf, "PMRD", 4) == 0) {
        m->tag = 'P';
        m->c = 4;
        m->w = 256;
        m->h = 256;
        const bool force_cpu = (model_bytes >= 5U && model_buf[4] == 'C');
        m->using_opencl = (try_opencl != 0) && !force_cpu;
        m->reject_resize = (model_bytes >= 5U && model_buf[4] == 'F');
    } else if (std::memcmp(model_buf, "3DLT", 4) == 0) {
        m->tag = 'L';
        m->c = 3;
        m->w = 256;
        m->h = 256;
    } else if (std::memcmp(model_buf, "C5WB", 4) == 0) {
        m->tag = 'C';
        m->c = 2;
        m->w = 64;
        m->h = 64;
    } else if (std::memcmp(model_buf, "SCIN", 4) == 0) {
        m->tag = 'S';
        m->c = 3;
        m->w = 256;
        m->h = 256;
    } else if (std::memcmp(model_buf, "SELF", 4) == 0) {
        m->tag = 'F';
        m->c = 3;
        m->w = 256;
        m->h = 256;
        m->is_nhwc = 1;
        m->portrait_ellipse = (model_bytes >= 5U && model_buf[4] == 'P');
    } else {
        delete m;
        return nullptr;
    }
    if (out_using_opencl) {
        *out_using_opencl = m->using_opencl ? 1 : 0;
    }
    return m;
}

MINDONE_MOCK_EXPORT void mindone_mnn_model_destroy(MindoneMnnModel* model) {
    delete model;
}

MINDONE_MOCK_EXPORT int32_t mindone_mnn_model_resize_4d(MindoneMnnModel* model, int32_t n,
                                                        int32_t c, int32_t h, int32_t w) {
    if (!model || n != 1 || c <= 0 || h <= 0 || w <= 0) {
        return -1;
    }
    if (model->reject_resize && (w != 256 || h != 256)) {
        return -3;
    }
    model->c = c;
    model->h = h;
    model->w = w;
    return 0;
}

MINDONE_MOCK_EXPORT int32_t mindone_mnn_model_query_io(MindoneMnnModel* model,
                                                       MindoneMnnIoInfo* out_info) {
    if (!model || !out_info) {
        return -1;
    }
    std::memset(out_info, 0, sizeof(*out_info));
    out_info->is_float32 = 1;
    out_info->input_is_nhwc = model->is_nhwc;
    if (model->tag == 'P') {
        const size_t elems = static_cast<size_t>(model->c) * static_cast<size_t>(model->h) *
                             static_cast<size_t>(model->w);
        out_info->input_elems = elems;
        out_info->output_elems = elems;
        out_info->input_dims[0] = 1;
        out_info->input_dims[1] = model->c;
        out_info->input_dims[2] = model->h;
        out_info->input_dims[3] = model->w;
        out_info->output_dims[0] = 1;
        out_info->output_dims[1] = model->c;
        out_info->output_dims[2] = model->h;
        out_info->output_dims[3] = model->w;
    } else if (model->tag == 'L') {
        out_info->input_elems = 3U * 256U * 256U;
        out_info->output_elems = 2U;
        out_info->input_dims[0] = 1;
        out_info->input_dims[1] = 3;
        out_info->input_dims[2] = 256;
        out_info->input_dims[3] = 256;
        out_info->output_dims[0] = 1;
        out_info->output_dims[1] = 2;
    } else if (model->tag == 'C') {
        out_info->input_elems = 2U * 2U * 64U * 64U;
        out_info->output_elems = 3U;
        out_info->input_dims[0] = 1;
        out_info->input_dims[1] = 4;
        out_info->input_dims[2] = 64;
        out_info->input_dims[3] = 64;
        out_info->output_dims[0] = 1;
        out_info->output_dims[1] = 3;
    } else if (model->tag == 'S') {
        out_info->input_elems = 3U * 256U * 256U;
        out_info->output_elems = 3U * 256U * 256U;
        out_info->input_dims[0] = 1;
        out_info->input_dims[1] = 3;
        out_info->input_dims[2] = 256;
        out_info->input_dims[3] = 256;
        out_info->output_dims[0] = 1;
        out_info->output_dims[1] = 3;
        out_info->output_dims[2] = 256;
        out_info->output_dims[3] = 256;
    } else if (model->tag == 'F') {
        out_info->input_elems = 3U * 256U * 256U;
        out_info->output_elems = 256U * 256U;
        out_info->input_dims[0] = 1;
        out_info->input_dims[1] = 3;
        out_info->input_dims[2] = 256;
        out_info->input_dims[3] = 256;
        out_info->output_dims[0] = 1;
        out_info->output_dims[1] = 1;
        out_info->output_dims[2] = 256;
        out_info->output_dims[3] = 256;
    }
    return 0;
}

MINDONE_MOCK_EXPORT int32_t mindone_mnn_model_run_f32(MindoneMnnModel* model, const float* in_data,
                                                      size_t in_elems, float* out_data,
                                                      size_t out_elems, int32_t use_nhwc) {
    if (!model || !in_data || !out_data) {
        return -1;
    }
    if (model->tag == 'P') {
        if (in_elems != out_elems || in_elems == 0U) {
            return -2;
        }
        double sum = 0.0;
        for (size_t i = 0; i < in_elems; ++i) {
            sum += static_cast<double>(in_data[i]);
        }
        const float mean = static_cast<float>(sum / static_cast<double>(in_elems));
        for (size_t i = 0; i < out_elems; ++i) {
            out_data[i] = 0.5f * in_data[i] + 0.5f * mean;
        }
        return 0;
    }
    if (model->tag == 'L') {
        if (out_elems < 2U) {
            return -2;
        }
        out_data[0] = 0.25f;
        out_data[1] = 0.75f;
        return 0;
    }
    if (model->tag == 'C') {
        if (out_elems < 3U) {
            return -2;
        }
        out_data[0] = 0.44f;
        out_data[1] = 1.00f;
        out_data[2] = 0.47f;
        return 0;
    }
    if (model->tag == 'S') {
        for (size_t i = 0; i < out_elems; ++i) {
            out_data[i] = 0.40f;
        }
        return 0;
    }
    if (model->tag == 'F') {
        if (!use_nhwc) {
            return -3;
        }
        if (model->portrait_ellipse && out_elems >= 256U * 256U) {
            for (uint32_t y = 0; y < 256U; ++y) {
                const float dy = (static_cast<float>(y) - 128.0f) / 84.0f;
                for (uint32_t x = 0; x < 256U; ++x) {
                    const float dx = (static_cast<float>(x) - 128.0f) / 68.0f;
                    const float r2 = dx * dx + dy * dy;
                    out_data[static_cast<size_t>(y) * 256U + x] = (r2 <= 1.0f) ? 0.95f : 0.02f;
                }
            }
            return 0;
        }
        for (size_t i = 0; i < out_elems; ++i) {
            out_data[i] = 0.85f;
        }
        return 0;
    }
    return -4;
}

MINDONE_MOCK_EXPORT void mindone_mnn_model_update_cache(MindoneMnnModel* model) {
    (void)model;
}

}
