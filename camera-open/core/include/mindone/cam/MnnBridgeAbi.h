/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MINDONE_MNN_BRIDGE_ABI_VERSION 1U

typedef struct MindoneMnnModel MindoneMnnModel;

typedef struct MindoneMnnIoInfo {
    size_t input_elems;
    size_t output_elems;
    int32_t input_dims[4];
    int32_t output_dims[4];
    int32_t input_is_nhwc;
    int32_t is_float32;
} MindoneMnnIoInfo;

typedef uint32_t (*MindoneMnnAbiVersionFn)(void);
typedef MindoneMnnModel* (*MindoneMnnModelLoadFn)(const uint8_t* model_buf, size_t model_bytes,
                                                  int32_t try_opencl, const char* cache_path,
                                                  uint32_t threads, int32_t* out_using_opencl);
typedef void (*MindoneMnnModelDestroyFn)(MindoneMnnModel* model);
typedef int32_t (*MindoneMnnModelResize4dFn)(MindoneMnnModel* model, int32_t n, int32_t c,
                                             int32_t h, int32_t w);
typedef int32_t (*MindoneMnnModelQueryIoFn)(MindoneMnnModel* model, MindoneMnnIoInfo* out_info);
typedef int32_t (*MindoneMnnModelRunF32Fn)(MindoneMnnModel* model, const float* in_data,
                                           size_t in_elems, float* out_data, size_t out_elems,
                                           int32_t use_nhwc);
typedef void (*MindoneMnnModelUpdateCacheFn)(MindoneMnnModel* model);

#ifdef __cplusplus
}
#endif
