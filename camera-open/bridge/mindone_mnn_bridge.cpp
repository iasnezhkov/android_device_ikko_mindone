/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/MnnBridgeAbi.h"

#include <MNN/ErrorCode.hpp>
#include <MNN/Interpreter.hpp>
#include <MNN/MNNDefine.h>
#include <MNN/Tensor.hpp>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>

#if defined(__ANDROID__)
#include <dlfcn.h>
#endif

#define MINDONE_MNN_EXPORT __attribute__((visibility("default")))

namespace {

bool isFloat32TensorWithAtLeast(const MNN::Tensor* t, size_t min_elems) {
    if (!t || !t->host<void>()) {
        return false;
    }
    const auto ty = t->getType();
    if (ty.code != halide_type_float || ty.bits != 32 || ty.lanes != 1) {
        return false;
    }
    const int elems = t->elementSize();
    const int bytes = t->size();
    return elems >= 0 && bytes >= 0 && static_cast<size_t>(elems) >= min_elems &&
           static_cast<size_t>(bytes) >= min_elems * sizeof(float);
}

void tryLoadOpenClPlugin() {
#if defined(__ANDROID__)
    static std::once_flag once;
    std::call_once(once, []() {
        void* h = dlopen("/vendor/lib64/libMNN_CL.so", RTLD_NOW | RTLD_GLOBAL);
        if (!h) {
            (void)dlopen("libMNN_CL.so", RTLD_NOW | RTLD_GLOBAL);
        }
    });
#endif
}

}

struct MindoneMnnModel {
    std::unique_ptr<MNN::Interpreter> net;
    MNN::Session* sess = nullptr;
    MNN::Tensor* input = nullptr;
    MNN::Tensor* output = nullptr;
    std::unique_ptr<MNN::Tensor> host_in;
    std::unique_ptr<MNN::Tensor> host_out;
    int32_t cached_use_nhwc = -1;
    std::string cache_path;
    bool using_opencl = false;

    ~MindoneMnnModel() {
        host_in.reset();
        host_out.reset();
        if (net && sess) {
            if (using_opencl && !cache_path.empty()) {
                net->updateCacheFile(sess);
            }
            net->releaseSession(sess);
        }
        sess = nullptr;
        input = nullptr;
        output = nullptr;
        net.reset();
    }
};

extern "C" {

MINDONE_MNN_EXPORT uint32_t mindone_mnn_bridge_abi_version(void) {
    return MINDONE_MNN_BRIDGE_ABI_VERSION;
}

MINDONE_MNN_EXPORT MindoneMnnModel* mindone_mnn_model_load(const uint8_t* model_buf,
                                                           size_t model_bytes, int32_t try_opencl,
                                                           const char* cache_path, uint32_t threads,
                                                           int32_t* out_using_opencl) {
    if (out_using_opencl) {
        *out_using_opencl = 0;
    }
    if (!model_buf || model_bytes == 0U) {
        return nullptr;
    }
    std::unique_ptr<MNN::Interpreter> net(
        MNN::Interpreter::createFromBuffer(model_buf, model_bytes));
    if (!net) {
        return nullptr;
    }

    bool use_cl = (try_opencl != 0);
    if (use_cl) {
        tryLoadOpenClPlugin();
    }
    if (use_cl && cache_path && cache_path[0] != '\0') {
        std::error_code ec;
        const auto parent = std::filesystem::path(cache_path).parent_path();
        if (!parent.empty()) {
            std::filesystem::create_directories(parent, ec);
        }
        net->setCacheFile(cache_path);
    }

    MNN::ScheduleConfig scfg;
    scfg.type = use_cl ? MNN_FORWARD_OPENCL : MNN_FORWARD_CPU;
    scfg.numThread = static_cast<int>(std::clamp(threads, 1U, 8U));
    if (use_cl) {
        scfg.mode = static_cast<int>(MNN_GPU_MEMORY_BUFFER | MNN_GPU_TUNING_WIDE);
    }
    MNN::BackendConfig bcfg;
    bcfg.precision = MNN::BackendConfig::Precision_Low;
    bcfg.power = MNN::BackendConfig::Power_High;
    bcfg.memory = MNN::BackendConfig::Memory_Normal;
    scfg.backendConfig = &bcfg;

    MNN::Session* sess = net->createSession(scfg);
    if (!sess && use_cl) {
        use_cl = false;
        scfg.type = MNN_FORWARD_CPU;
        scfg.mode = 0;
        sess = net->createSession(scfg);
    }
    if (!sess) {
        return nullptr;
    }

    auto inputs = net->getSessionInputAll(sess);
    auto outputs = net->getSessionOutputAll(sess);
    if (inputs.empty() || outputs.empty()) {
        net->releaseSession(sess);
        return nullptr;
    }

    int active_be[4] = {0, 0, 0, 0};
    net->getSessionInfo(sess, MNN::Interpreter::BACKENDS, active_be);
    const bool active_opencl = (active_be[0] == static_cast<int>(MNN_FORWARD_OPENCL));

    auto* m = new (std::nothrow) MindoneMnnModel();
    if (!m) {
        net->releaseSession(sess);
        return nullptr;
    }
    m->net = std::move(net);
    m->sess = sess;
    m->input = inputs.begin()->second;
    m->output = outputs.begin()->second;
    m->using_opencl = active_opencl;
    if (active_opencl && cache_path && cache_path[0] != '\0') {
        m->cache_path = cache_path;
        m->net->updateCacheFile(m->sess);
    }
    if (out_using_opencl) {
        *out_using_opencl = active_opencl ? 1 : 0;
    }
    return m;
}

MINDONE_MNN_EXPORT void mindone_mnn_model_destroy(MindoneMnnModel* model) {
    delete model;
}

MINDONE_MNN_EXPORT int32_t mindone_mnn_model_resize_4d(MindoneMnnModel* model, int32_t n, int32_t c,
                                                       int32_t h, int32_t w) {
    if (!model || !model->net || !model->sess || !model->input || !model->output) {
        return -1;
    }
    if (n <= 0 || c <= 0 || h <= 0 || w <= 0) {
        return -2;
    }
    model->host_in.reset();
    model->host_out.reset();
    model->cached_use_nhwc = -1;
    model->net->resizeTensor(model->input, {n, c, h, w});
    model->net->resizeSession(model->sess);
    if (model->input->width() != w || model->input->height() != h || model->output->width() != w ||
        model->output->height() != h) {
        return -3;
    }
    return 0;
}

MINDONE_MNN_EXPORT int32_t mindone_mnn_model_query_io(MindoneMnnModel* model,
                                                      MindoneMnnIoInfo* out_info) {
    if (!model || !model->input || !model->output || !out_info) {
        return -1;
    }
    std::memset(out_info, 0, sizeof(*out_info));
    const int in_elems = model->input->elementSize();
    const int out_elems = model->output->elementSize();
    if (in_elems < 0 || out_elems < 0) {
        return -2;
    }
    out_info->input_elems = static_cast<size_t>(in_elems);
    out_info->output_elems = static_cast<size_t>(out_elems);
    out_info->input_dims[0] = model->input->batch();
    out_info->input_dims[1] = model->input->channel();
    out_info->input_dims[2] = model->input->height();
    out_info->input_dims[3] = model->input->width();
    out_info->output_dims[0] = model->output->batch();
    out_info->output_dims[1] = model->output->channel();
    out_info->output_dims[2] = model->output->height();
    out_info->output_dims[3] = model->output->width();
    out_info->input_is_nhwc =
        (model->input->getDimensionType() == MNN::Tensor::TENSORFLOW) ? 1 : 0;
    const auto in_ty = model->input->getType();
    const auto out_ty = model->output->getType();
    out_info->is_float32 = (in_ty.code == halide_type_float && in_ty.bits == 32 &&
                            in_ty.lanes == 1 && out_ty.code == halide_type_float &&
                            out_ty.bits == 32 && out_ty.lanes == 1)
                               ? 1
                               : 0;
    return 0;
}

MINDONE_MNN_EXPORT int32_t mindone_mnn_model_run_f32(MindoneMnnModel* model, const float* in_data,
                                                     size_t in_elems, float* out_data,
                                                     size_t out_elems, int32_t use_nhwc) {
    if (!model || !model->net || !model->sess || !model->input || !model->output || !in_data ||
        !out_data) {
        return -1;
    }
    const int32_t norm_nhwc = use_nhwc ? 1 : 0;
    if (!model->host_in || !model->host_out || model->cached_use_nhwc != norm_nhwc) {
        const auto dim_type = norm_nhwc ? MNN::Tensor::TENSORFLOW : MNN::Tensor::CAFFE;
        model->host_in.reset(new (std::nothrow) MNN::Tensor(model->input, dim_type));
        model->host_out.reset(new (std::nothrow) MNN::Tensor(model->output, dim_type));
        model->cached_use_nhwc = norm_nhwc;
    }
    if (!isFloat32TensorWithAtLeast(model->host_in.get(), in_elems) ||
        !isFloat32TensorWithAtLeast(model->host_out.get(), out_elems)) {
        return -2;
    }
    std::memcpy(model->host_in->host<float>(), in_data, in_elems * sizeof(float));
    model->input->copyFromHostTensor(model->host_in.get());
    const MNN::ErrorCode rc = model->net->runSession(model->sess);
    if (rc != MNN::NO_ERROR) {
        return -3;
    }
    model->output->copyToHostTensor(model->host_out.get());
    std::memcpy(out_data, model->host_out->host<float>(), out_elems * sizeof(float));
    return 0;
}

MINDONE_MNN_EXPORT void mindone_mnn_model_update_cache(MindoneMnnModel* model) {
    if (model && model->net && model->sess && model->using_opencl && !model->cache_path.empty()) {
        model->net->updateCacheFile(model->sess);
    }
}

}
