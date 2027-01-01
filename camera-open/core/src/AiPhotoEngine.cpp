/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/AiPhotoEngine.h"
#include "mindone/cam/MnnBridgeAbi.h"
#include "mindone/cam/TileWorkerPool.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <shared_mutex>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#if defined(__linux__) || defined(__APPLE__)
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#if defined(__ANDROID__)
#include <sys/system_properties.h>
#endif

#if defined(MINDONE_ENABLE_MNN)
#include <MNN/ErrorCode.hpp>
#include <MNN/Interpreter.hpp>
#include <MNN/MNNDefine.h>
#include <MNN/Tensor.hpp>
#endif

namespace mindone::cam {

namespace {

namespace fs = std::filesystem;

bool allowBridgeEnvOverride() {
#if defined(__ANDROID__)
    char prop[PROP_VALUE_MAX] = {};
    if (__system_property_get("ro.debuggable", prop) > 0 && prop[0] == '1' && prop[1] == '\0') {
        return true;
    }
    char btype[PROP_VALUE_MAX] = {};
    if (__system_property_get("ro.build.type", btype) > 0 &&
        (std::strcmp(btype, "userdebug") == 0 || std::strcmp(btype, "eng") == 0)) {
        return true;
    }
    return false;
#else
    return true;
#endif
}

bool parseJsonBool(const std::string& text, const std::string& key, bool* out) {
    const std::string needle = "\"" + key + "\"";
    size_t pos = text.find(needle);
    if (pos == std::string::npos) return false;
    pos = text.find(':', pos + needle.size());
    if (pos == std::string::npos) return false;
    ++pos;
    while (pos < text.size() &&
           (text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\r' || text[pos] == '\n')) {
        ++pos;
    }
    if (text.compare(pos, 4, "true") == 0) {
        *out = true;
        return true;
    }
    if (text.compare(pos, 5, "false") == 0) {
        *out = false;
        return true;
    }
    return false;
}

bool parseJsonFloat(const std::string& text, const std::string& key, float* out) {
    const std::string needle = "\"" + key + "\"";
    size_t pos = text.find(needle);
    if (pos == std::string::npos) return false;
    pos = text.find(':', pos + needle.size());
    if (pos == std::string::npos) return false;
    ++pos;
    while (pos < text.size() &&
           (text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\r' || text[pos] == '\n')) {
        ++pos;
    }
    char* end = nullptr;
    float v = std::strtof(text.c_str() + pos, &end);
    if (end == text.c_str() + pos || !std::isfinite(v)) return false;
    *out = v;
    return true;
}

bool isSafeDirPath(const std::string& p) {
    if (p.empty() || p.size() > 512U) return false;
    if (p.find('\0') != std::string::npos) return false;
    std::filesystem::path fp(p);
    for (const auto& part : fp) {
        if (part == "..") return false;
    }
    return true;
}

bool readRegularFileNoFollow(const std::string& path, size_t max_bytes, std::vector<uint8_t>* out) {
    if (!out || path.empty()) return false;
    out->clear();
#if defined(__linux__) || defined(__APPLE__)
    int flags = O_RDONLY | O_CLOEXEC;
#if defined(O_NOFOLLOW)
    flags |= O_NOFOLLOW;
#endif
    int fd = ::open(path.c_str(), flags);
    if (fd < 0) return false;
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        static_cast<uint64_t>(st.st_size) > static_cast<uint64_t>(max_bytes)) {
        ::close(fd);
        return false;
    }
    const size_t total = static_cast<size_t>(st.st_size);
    out->resize(total);
    size_t done = 0;
    while (done < total) {
        ssize_t n = ::read(fd, out->data() + done, total - done);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            ::close(fd);
            out->clear();
            return false;
        }
        done += static_cast<size_t>(n);
    }
    ::close(fd);
    return true;
#else
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    std::streamsize sz = f.tellg();
    if (sz < 0 || static_cast<size_t>(sz) > max_bytes) return false;
    f.seekg(0, std::ios::beg);
    out->resize(static_cast<size_t>(sz));
    if (sz > 0 && !f.read(reinterpret_cast<char*>(out->data()), sz)) {
        out->clear();
        return false;
    }
    return true;
#endif
}

bool parseJsonString(const std::string& text, const std::string& key, std::string* out) {
    const std::string needle = "\"" + key + "\"";
    size_t pos = text.find(needle);
    if (pos == std::string::npos) return false;
    pos = text.find(':', pos + needle.size());
    if (pos == std::string::npos) return false;
    ++pos;
    while (pos < text.size() &&
           (text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\r' || text[pos] == '\n')) {
        ++pos;
    }
    if (pos >= text.size() || text[pos] != '"') return false;
    size_t q1 = text.find('"', pos + 1);
    if (q1 == std::string::npos) return false;
    *out = text.substr(pos + 1, q1 - pos - 1);
    return true;
}

float smoothstep01(float edge0, float edge1, float x) {
    if (edge1 <= edge0) return x >= edge1 ? 1.0f : 0.0f;
    float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

void boxBlur2D(const std::vector<float>& src, uint32_t w, uint32_t h, int radius,
               std::vector<float>* tmp, std::vector<float>* dst) {
    tmp->assign(static_cast<size_t>(w) * h, 0.0f);
    dst->assign(static_cast<size_t>(w) * h, 0.0f);
    const float inv = 1.0f / static_cast<float>(2 * radius + 1);
    for (uint32_t y = 0; y < h; ++y) {
        const float* srow = src.data() + static_cast<size_t>(y) * w;
        float* trow = tmp->data() + static_cast<size_t>(y) * w;
        for (uint32_t x = 0; x < w; ++x) {
            float acc = 0.0f;
            for (int dx = -radius; dx <= radius; ++dx) {
                int sx = std::clamp(static_cast<int>(x) + dx, 0, static_cast<int>(w) - 1);
                acc += srow[sx];
            }
            trow[x] = acc * inv;
        }
    }
    for (uint32_t y = 0; y < h; ++y) {
        float* drow = dst->data() + static_cast<size_t>(y) * w;
        for (uint32_t x = 0; x < w; ++x) {
            float acc = 0.0f;
            for (int dy = -radius; dy <= radius; ++dy) {
                int sy = std::clamp(static_cast<int>(y) + dy, 0, static_cast<int>(h) - 1);
                acc += (*tmp)[static_cast<size_t>(sy) * w + x];
            }
            drow[x] = acc * inv;
        }
    }
}

#if defined(MINDONE_ENABLE_MNN)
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

bool ensureOpenClBackendLoaded() {
#if defined(__ANDROID__)
    static std::once_flag once;
    static bool loaded = false;
    std::call_once(once, []() {
        void* h = dlopen("/vendor/lib64/libMNN_CL.so", RTLD_NOW | RTLD_GLOBAL);
        if (!h) {
            h = dlopen("libMNN_CL.so", RTLD_NOW | RTLD_GLOBAL);
        }
        loaded = (h != nullptr);
    });
    return loaded;
#else
    return false;
#endif
}
#endif

bool loadBasisLutsBinary(const std::string& path, uint32_t* out_num, uint32_t* out_dim,
                         std::vector<float>* out_data) {
    std::vector<uint8_t> raw;
    if (!readRegularFileNoFollow(path, 64U * 1024U * 1024U, &raw) || raw.size() < 12U) {
        return false;
    }
    uint32_t num_luts = 0;
    uint32_t dim = 0;
    std::memcpy(&num_luts, raw.data() + 4U, sizeof(num_luts));
    std::memcpy(&dim, raw.data() + 8U, sizeof(dim));
    if (std::memcmp(raw.data(), "MLUT", 4) != 0 || num_luts == 0U || num_luts > 16U ||
        dim < 2U || dim > 65U) {
        return false;
    }
    const size_t total = static_cast<size_t>(num_luts) * dim * dim * dim * 3U;
    if (raw.size() != 12U + total * sizeof(float)) {
        return false;
    }
    out_data->resize(total);
    std::memcpy(out_data->data(), raw.data() + 12U, total * sizeof(float));
    for (float v : *out_data) {
        if (!std::isfinite(v)) {
            out_data->clear();
            return false;
        }
    }
    *out_num = num_luts;
    *out_dim = dim;
    return true;
}

bool loadC5ReferenceHistsBinary(const std::string& path, uint32_t* out_m_minus_1,
                                std::vector<float>* out_data) {
    std::vector<uint8_t> raw;
    if (!readRegularFileNoFollow(path, 16U * 1024U * 1024U, &raw) || raw.size() < 12U) {
        return false;
    }
    uint32_t count = 0;
    uint32_t hist_dim = 0;
    std::memcpy(&count, raw.data() + 4U, sizeof(count));
    std::memcpy(&hist_dim, raw.data() + 8U, sizeof(hist_dim));
    if (std::memcmp(raw.data(), "C5HS", 4) != 0 || count == 0U || count > 16U || hist_dim != 64U) {
        return false;
    }
    const size_t total = static_cast<size_t>(count) * 2U * 64U * 64U;
    if (raw.size() != 12U + total * sizeof(float)) {
        return false;
    }
    out_data->resize(total);
    std::memcpy(out_data->data(), raw.data() + 12U, total * sizeof(float));
    for (float v : *out_data) {
        if (!std::isfinite(v)) {
            out_data->clear();
            return false;
        }
    }
    *out_m_minus_1 = count;
    return true;
}

float estimateCctFromWb(const SensorProfile& profile, const std::array<float, 3>& wb) {
    const float target_rg = wb[0] / std::max(wb[1], 1e-4f);
    const float target_bg = wb[2] / std::max(wb[1], 1e-4f);
    float best_cct = 5000.0f;
    float best_err = 1e9f;
    for (int cct = 2400; cct <= 8000; cct += 100) {
        auto w = profile.interpolateWbGains(static_cast<float>(cct));
        const float dr = std::log(std::max(w[0], 0.1f) / std::max(target_rg, 0.1f));
        const float db = std::log(std::max(w[2], 0.1f) / std::max(target_bg, 0.1f));
        const float err = dr * dr + db * db;
        if (err < best_err) {
            best_err = err;
            best_cct = static_cast<float>(cct);
        }
    }
    return best_cct;
}

}

struct AiPhotoEngine::Impl {
    mutable std::shared_mutex lifecycle_mu;
    mutable std::mutex stats_mu;
    mutable std::mutex pmrid_mu;
    mutable std::mutex lut_mu;
    mutable std::mutex c5_mu;
    mutable std::mutex sci_mu;
    mutable std::mutex selfie_mu;
    TileWorkerPool pool{0};
    AiPhotoStats stats{};
    uint32_t lut_num = 0;
    uint32_t lut_dim = 0;
    std::vector<float> lut_basis;
    uint32_t c5_ref_count = 0;
    std::vector<float> c5_ref_hists;
    std::vector<float> pmrid_out_acc;
    std::vector<float> pmrid_w_acc;
    std::vector<float> pmrid_in_buf;
    std::vector<float> pmrid_out_buf;

#if !defined(MINDONE_ENABLE_MNN)
    struct MnnBridgeLib {
        void* handle = nullptr;
        MindoneMnnAbiVersionFn abi_version = nullptr;
        MindoneMnnModelLoadFn model_load = nullptr;
        MindoneMnnModelDestroyFn model_destroy = nullptr;
        MindoneMnnModelResize4dFn model_resize_4d = nullptr;
        MindoneMnnModelQueryIoFn model_query_io = nullptr;
        MindoneMnnModelRunF32Fn model_run_f32 = nullptr;
        MindoneMnnModelUpdateCacheFn model_update_cache = nullptr;

        bool isLoaded() const { return handle != nullptr && model_load != nullptr; }

        void unload() {
#if defined(__linux__) || defined(__APPLE__)
            if (handle) {
                ::dlclose(handle);
            }
#endif
            handle = nullptr;
            abi_version = nullptr;
            model_load = nullptr;
            model_destroy = nullptr;
            model_resize_4d = nullptr;
            model_query_io = nullptr;
            model_run_f32 = nullptr;
            model_update_cache = nullptr;
        }

        bool tryOpenPath(const char* lib_path) {
#if defined(__linux__) || defined(__APPLE__)
            if (!lib_path || lib_path[0] == '\0') {
                return false;
            }
            void* h = ::dlopen(lib_path, RTLD_NOW | RTLD_LOCAL);
            if (!h) {
                return false;
            }
            auto f_ver = reinterpret_cast<MindoneMnnAbiVersionFn>(
                ::dlsym(h, "mindone_mnn_bridge_abi_version"));
            auto f_load = reinterpret_cast<MindoneMnnModelLoadFn>(
                ::dlsym(h, "mindone_mnn_model_load"));
            auto f_destroy = reinterpret_cast<MindoneMnnModelDestroyFn>(
                ::dlsym(h, "mindone_mnn_model_destroy"));
            auto f_resize = reinterpret_cast<MindoneMnnModelResize4dFn>(
                ::dlsym(h, "mindone_mnn_model_resize_4d"));
            auto f_query = reinterpret_cast<MindoneMnnModelQueryIoFn>(
                ::dlsym(h, "mindone_mnn_model_query_io"));
            auto f_run = reinterpret_cast<MindoneMnnModelRunF32Fn>(
                ::dlsym(h, "mindone_mnn_model_run_f32"));
            auto f_cache = reinterpret_cast<MindoneMnnModelUpdateCacheFn>(
                ::dlsym(h, "mindone_mnn_model_update_cache"));
            if (!f_ver || !f_load || !f_destroy || !f_resize || !f_query || !f_run || !f_cache ||
                f_ver() != MINDONE_MNN_BRIDGE_ABI_VERSION) {
                ::dlclose(h);
                return false;
            }
            handle = h;
            abi_version = f_ver;
            model_load = f_load;
            model_destroy = f_destroy;
            model_resize_4d = f_resize;
            model_query_io = f_query;
            model_run_f32 = f_run;
            model_update_cache = f_cache;
            return true;
#else
            (void)lib_path;
            return false;
#endif
        }

        bool loadDefault() {
            unload();
            if (allowBridgeEnvOverride()) {
                const char* env_path = std::getenv("MINDONE_MNN_BRIDGE_PATH");
                if (env_path && env_path[0] != '\0') {
                    if (!isSafeDirPath(env_path)) {
                        return false;
                    }
                    return tryOpenPath(env_path);
                }
            }
            if (tryOpenPath("/vendor/lib64/libmindone_mnn_bridge.so")) {
                return true;
            }
#if !defined(__ANDROID__)
            if (tryOpenPath("libmindone_mnn_bridge.so")) {
                return true;
            }
#endif
            return false;
        }

        ~MnnBridgeLib() { unload(); }
    };

    MnnBridgeLib bridge;
#endif

    struct MnnModelHandle {
#if defined(MINDONE_ENABLE_MNN)
        std::unique_ptr<MNN::Interpreter> net;
        MNN::Session* sess = nullptr;
        MNN::Tensor* input = nullptr;
        MNN::Tensor* output = nullptr;
        std::unique_ptr<MNN::Tensor> host_in;
        std::unique_ptr<MNN::Tensor> host_out;
        int32_t cached_use_nhwc = -1;
        std::string cache_path;
#else
        const MnnBridgeLib* lib = nullptr;
        MindoneMnnModel* model = nullptr;
#endif
        uint32_t active_tile = 256U;
        bool dynamic_resize_failed = false;
        bool using_opencl = false;

        bool isLoaded() const {
#if defined(MINDONE_ENABLE_MNN)
            return net != nullptr && sess != nullptr && input != nullptr && output != nullptr;
#else
            return lib != nullptr && lib->isLoaded() && model != nullptr;
#endif
        }

        void reset() {
#if defined(MINDONE_ENABLE_MNN)
            host_in.reset();
            host_out.reset();
            cached_use_nhwc = -1;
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
            cache_path.clear();
#else
            if (model && lib && lib->model_destroy) {
                lib->model_destroy(model);
            }
            model = nullptr;
            lib = nullptr;
#endif
            active_tile = 256U;
            dynamic_resize_failed = false;
            using_opencl = false;
        }

        bool resize4d(int32_t n, int32_t c, int32_t h, int32_t w) {
            if (!isLoaded() || n <= 0 || c <= 0 || h <= 0 || w <= 0) {
                return false;
            }
#if defined(MINDONE_ENABLE_MNN)
            host_in.reset();
            host_out.reset();
            cached_use_nhwc = -1;
            net->resizeTensor(input, {n, c, h, w});
            net->resizeSession(sess);
            return input->width() == w && input->height() == h && output->width() == w &&
                   output->height() == h;
#else
            return lib->model_resize_4d(model, n, c, h, w) == 0;
#endif
        }

        bool queryIo(MindoneMnnIoInfo* out_info) const {
            if (!isLoaded() || !out_info) {
                return false;
            }
#if defined(MINDONE_ENABLE_MNN)
            std::memset(out_info, 0, sizeof(*out_info));
            const int in_e = input->elementSize();
            const int out_e = output->elementSize();
            if (in_e < 0 || out_e < 0) {
                return false;
            }
            out_info->input_elems = static_cast<size_t>(in_e);
            out_info->output_elems = static_cast<size_t>(out_e);
            out_info->input_dims[0] = input->batch();
            out_info->input_dims[1] = input->channel();
            out_info->input_dims[2] = input->height();
            out_info->input_dims[3] = input->width();
            out_info->output_dims[0] = output->batch();
            out_info->output_dims[1] = output->channel();
            out_info->output_dims[2] = output->height();
            out_info->output_dims[3] = output->width();
            out_info->input_is_nhwc =
                (input->getDimensionType() == MNN::Tensor::TENSORFLOW) ? 1 : 0;
            const auto in_ty = input->getType();
            const auto out_ty = output->getType();
            out_info->is_float32 = (in_ty.code == halide_type_float && in_ty.bits == 32 &&
                                    in_ty.lanes == 1 && out_ty.code == halide_type_float &&
                                    out_ty.bits == 32 && out_ty.lanes == 1)
                                       ? 1
                                       : 0;
            return true;
#else
            return lib->model_query_io(model, out_info) == 0;
#endif
        }

        bool runF32(const float* in_data, size_t in_elems, float* out_data, size_t out_elems,
                    bool use_nhwc) {
            if (!isLoaded() || !in_data || !out_data) {
                return false;
            }
#if defined(MINDONE_ENABLE_MNN)
            const int32_t norm_nhwc = use_nhwc ? 1 : 0;
            if (!host_in || !host_out || cached_use_nhwc != norm_nhwc) {
                const auto dt = norm_nhwc ? MNN::Tensor::TENSORFLOW : MNN::Tensor::CAFFE;
                host_in.reset(new MNN::Tensor(input, dt));
                host_out.reset(new MNN::Tensor(output, dt));
                cached_use_nhwc = norm_nhwc;
            }
            if (!isFloat32TensorWithAtLeast(host_in.get(), in_elems) ||
                !isFloat32TensorWithAtLeast(host_out.get(), out_elems)) {
                return false;
            }
            std::memcpy(host_in->host<float>(), in_data, in_elems * sizeof(float));
            input->copyFromHostTensor(host_in.get());
            if (net->runSession(sess) != MNN::NO_ERROR) {
                return false;
            }
            output->copyToHostTensor(host_out.get());
            std::memcpy(out_data, host_out->host<float>(), out_elems * sizeof(float));
            return true;
#else
            return lib->model_run_f32(model, in_data, in_elems, out_data, out_elems,
                                      use_nhwc ? 1 : 0) == 0;
#endif
        }

        void updateCache() {
            if (!isLoaded()) {
                return;
            }
#if defined(MINDONE_ENABLE_MNN)
            if (using_opencl && !cache_path.empty()) {
                net->updateCacheFile(sess);
            }
#else
            if (using_opencl) {
                lib->model_update_cache(model);
            }
#endif
        }

        ~MnnModelHandle() { reset(); }
    };

    MnnModelHandle pmrid;
    MnnModelHandle ia3dlut;
    MnnModelHandle c5_awb;
    MnnModelHandle sci;
    MnnModelHandle selfie;

    bool loadMnnModel(const std::string& path, bool try_opencl, const std::string& cache_path,
                      uint32_t threads, MnnModelHandle* out) {
        out->reset();
        std::vector<uint8_t> model_buf;
        if (!readRegularFileNoFollow(path, 64U * 1024U * 1024U, &model_buf) ||
            model_buf.empty()) {
            return false;
        }
#if defined(MINDONE_ENABLE_MNN)
        std::unique_ptr<MNN::Interpreter> net(
            MNN::Interpreter::createFromBuffer(model_buf.data(), model_buf.size()));
        if (!net) {
            return false;
        }
        bool use_cl = false;
        if (try_opencl) {
            use_cl = ensureOpenClBackendLoaded();
        }
        if (use_cl && !cache_path.empty() && isSafeDirPath(cache_path)) {
            std::error_code ec;
            const auto parent = fs::path(cache_path).parent_path();
            if (!parent.empty()) {
                fs::create_directories(parent, ec);
            }
            net->setCacheFile(cache_path.c_str());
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
            return false;
        }
        auto inputs = net->getSessionInputAll(sess);
        auto outputs = net->getSessionOutputAll(sess);
        if (inputs.empty() || outputs.empty()) {
            net->releaseSession(sess);
            return false;
        }
        int active_be[4] = {0, 0, 0, 0};
        net->getSessionInfo(sess, MNN::Interpreter::BACKENDS, active_be);
        out->net = std::move(net);
        out->sess = sess;
        out->input = inputs.begin()->second;
        out->output = outputs.begin()->second;
        out->using_opencl = (active_be[0] == static_cast<int>(MNN_FORWARD_OPENCL));
        if (out->using_opencl && !cache_path.empty()) {
            out->cache_path = cache_path;
            out->net->updateCacheFile(out->sess);
        }
        return true;
#else
        if (!bridge.isLoaded()) {
            return false;
        }
        const char* safe_cache =
            (!cache_path.empty() && isSafeDirPath(cache_path)) ? cache_path.c_str() : "";
        int32_t active_cl = 0;
        MindoneMnnModel* m =
            bridge.model_load(model_buf.data(), model_buf.size(), try_opencl ? 1 : 0, safe_cache,
                              threads, &active_cl);
        if (!m) {
            return false;
        }
        out->lib = &bridge;
        out->model = m;
        out->using_opencl = (active_cl != 0);
        return true;
#endif
    }
};

Status AiPhotoConfig::loadJsonOverride(const std::string& path, AiPhotoConfig* cfg) {
    if (!cfg) {
        return Status::Error(ErrorCode::InvalidArgument, "null AiPhotoConfig");
    }
    std::vector<uint8_t> raw;
    if (!readRegularFileNoFollow(path, 65536U, &raw)) {
        return Status::Error(ErrorCode::IoError, "cannot open ai override json");
    }
    std::string text(reinterpret_cast<const char*>(raw.data()), raw.size());
    std::string next_model_dir;
    if (parseJsonString(text, "model_dir", &next_model_dir) && isSafeDirPath(next_model_dir)) {
        cfg->model_dir = next_model_dir;
    }
    std::string next_cache_dir;
    if (parseJsonString(text, "cache_dir", &next_cache_dir) && isSafeDirPath(next_cache_dir)) {
        cfg->cache_dir = next_cache_dir;
    }
    (void)parseJsonBool(text, "enable_pmrid", &cfg->enable_pmrid);
    (void)parseJsonBool(text, "enable_ia3dlut", &cfg->enable_ia3dlut);
    (void)parseJsonBool(text, "enable_c5_awb", &cfg->enable_c5_awb);
    (void)parseJsonBool(text, "enable_sci_night", &cfg->enable_sci_night);
    (void)parseJsonBool(text, "enable_selfie_mask", &cfg->enable_selfie_mask);
    (void)parseJsonBool(text, "pmrid_use_opencl", &cfg->pmrid_use_opencl);
    (void)parseJsonFloat(text, "pmrid_min_gain", &cfg->pmrid_min_gain);
    (void)parseJsonFloat(text, "pmrid_min_gain_50mp", &cfg->pmrid_min_gain_50mp);
    (void)parseJsonFloat(text, "pmrid_strength", &cfg->pmrid_strength);
    (void)parseJsonFloat(text, "ia3dlut_blend", &cfg->ia3dlut_blend);
    (void)parseJsonFloat(text, "c5_awb_blend", &cfg->c5_awb_blend);
    (void)parseJsonFloat(text, "sci_max_strength", &cfg->sci_max_strength);
    (void)parseJsonFloat(text, "sci_min_illum", &cfg->sci_min_illum);
    cfg->pmrid_min_gain = std::clamp(cfg->pmrid_min_gain, 1.0f, 64.0f);
    cfg->pmrid_min_gain_50mp = std::clamp(cfg->pmrid_min_gain_50mp, 1.0f, 64.0f);
    cfg->pmrid_strength = std::clamp(cfg->pmrid_strength, 0.0f, 1.0f);
    cfg->ia3dlut_blend = std::clamp(cfg->ia3dlut_blend, 0.0f, 1.0f);
    cfg->c5_awb_blend = std::clamp(cfg->c5_awb_blend, 0.0f, 1.0f);
    cfg->sci_max_strength = std::clamp(cfg->sci_max_strength, 0.0f, 1.0f);
    cfg->sci_min_illum = std::clamp(cfg->sci_min_illum, 0.10f, 0.85f);
    return Status::Ok();
}

AiPhotoEngine::AiPhotoEngine() : impl_(std::make_unique<Impl>()) {}
AiPhotoEngine::~AiPhotoEngine() { shutdown(); }

Status AiPhotoEngine::initialize(const AiPhotoConfig& cfg) {
    std::unique_lock<std::shared_mutex> lock(impl_->lifecycle_mu);
    std::lock_guard<std::mutex> stats_lock(impl_->stats_mu);
    impl_->pmrid.reset();
    impl_->ia3dlut.reset();
    impl_->c5_awb.reset();
    impl_->sci.reset();
    impl_->selfie.reset();
#if !defined(MINDONE_ENABLE_MNN)
    impl_->bridge.unload();
#endif
    cfg_ = cfg;
    impl_->stats = {};
    impl_->lut_basis.clear();
    impl_->lut_num = 0;
    impl_->lut_dim = 0;
    impl_->c5_ref_hists.clear();
    impl_->c5_ref_count = 0;

#if defined(MINDONE_ENABLE_MNN)
    impl_->stats.mnn_compiled = true;
    const bool runtime_ready = true;
#else
    impl_->stats.mnn_compiled = false;
    bool runtime_ready = false;
#endif
    const std::string& md = cfg_.model_dir;
    std::error_code md_ec;
    if (!md.empty() && fs::exists(md, md_ec) && !md_ec) {
#if !defined(MINDONE_ENABLE_MNN)
        runtime_ready = impl_->bridge.loadDefault();
        impl_->stats.mnn_bridge_loaded = runtime_ready;
#endif
        if (runtime_ready) {
            if (cfg_.enable_pmrid) {
                const std::string cache =
                    cfg_.cache_dir.empty() ? "" : (cfg_.cache_dir + "/pmrid_cl_buf.cache");
                impl_->stats.pmrid_loaded =
                    impl_->loadMnnModel(md + "/pmrid_256_fp16.mnn", cfg_.pmrid_use_opencl, cache,
                                        cfg_.cpu_threads, &impl_->pmrid);
                impl_->stats.pmrid_using_opencl = impl_->pmrid.using_opencl;
            }
            if (cfg_.enable_ia3dlut) {
                if (loadBasisLutsBinary(md + "/ia3dlut_basis.bin", &impl_->lut_num, &impl_->lut_dim,
                                        &impl_->lut_basis)) {
                    impl_->stats.ia3dlut_loaded = impl_->loadMnnModel(
                        md + "/ia3dlut_256_fp16.mnn", false, "", cfg_.cpu_threads, &impl_->ia3dlut);
                }
            }
            if (cfg_.enable_c5_awb) {
                (void)loadC5ReferenceHistsBinary(md + "/c5_imx766_hists.bin", &impl_->c5_ref_count,
                                                 &impl_->c5_ref_hists);
                impl_->stats.c5_awb_loaded = impl_->loadMnnModel(
                    md + "/c5_awb_fp16.mnn", false, "", cfg_.cpu_threads, &impl_->c5_awb);
            }
            if (cfg_.enable_sci_night) {
                impl_->stats.sci_loaded = impl_->loadMnnModel(
                    md + "/sci_256_fp16.mnn", false, "", cfg_.cpu_threads, &impl_->sci);
            }
            if (cfg_.enable_selfie_mask) {
                impl_->stats.selfie_loaded = impl_->loadMnnModel(
                    md + "/selfie_segmenter_fp16.mnn", false, "", cfg_.cpu_threads, &impl_->selfie);
            }
        }
    }
    return Status::Ok();
}

void AiPhotoEngine::shutdown() {
    if (!impl_) return;
    std::unique_lock<std::shared_mutex> lock(impl_->lifecycle_mu);
    std::lock_guard<std::mutex> stats_lock(impl_->stats_mu);
    impl_->pmrid.reset();
    impl_->ia3dlut.reset();
    impl_->c5_awb.reset();
    impl_->sci.reset();
    impl_->selfie.reset();
#if !defined(MINDONE_ENABLE_MNN)
    impl_->bridge.unload();
#endif
    impl_->stats = {};
}

AiPhotoConfig AiPhotoEngine::config() const {
    std::shared_lock<std::shared_mutex> lock(impl_->lifecycle_mu);
    return cfg_;
}

AiPhotoStats AiPhotoEngine::stats() const {
    std::shared_lock<std::shared_mutex> life_lock(impl_->lifecycle_mu);
    std::lock_guard<std::mutex> stats_lock(impl_->stats_mu);
    return impl_->stats;
}

bool AiPhotoEngine::shouldRunPmrid(uint32_t width, uint32_t height, float analog_gain,
                                   bool night_mode) const {
    std::shared_lock<std::shared_mutex> lock(impl_->lifecycle_mu);
    if (!cfg_.enable_pmrid || !impl_->stats.pmrid_loaded) {
        return false;
    }
    if (night_mode) {
        return true;
    }
    const bool is_50mp = (width >= 6000U || height >= 4500U);
    float thresh = is_50mp ? cfg_.pmrid_min_gain_50mp : cfg_.pmrid_min_gain;
    if (!impl_->stats.pmrid_using_opencl) {
        thresh = std::max(thresh, 16.0f);
    }
    return analog_gain >= thresh;
}

void AiPhotoEngine::downsampleRgbBilinear(const RgbImageU8& src, uint32_t dst_w, uint32_t dst_h,
                                          std::vector<float>* out_nchw_rgb) {
    if (!out_nchw_rgb) {
        return;
    }
    out_nchw_rgb->assign(static_cast<size_t>(3U) * dst_w * dst_h, 0.0f);
    if (!src.valid() || dst_w == 0U || dst_h == 0U) {
        return;
    }
    const float sx = static_cast<float>(src.width) / static_cast<float>(dst_w);
    const float sy = static_cast<float>(src.height) / static_cast<float>(dst_h);
    const size_t plane = static_cast<size_t>(dst_w) * dst_h;
    constexpr float inv255 = 1.0f / 255.0f;
    for (uint32_t y = 0; y < dst_h; ++y) {
        const float fy = (static_cast<float>(y) + 0.5f) * sy - 0.5f;
        const uint32_t y0 = static_cast<uint32_t>(std::clamp(static_cast<int>(std::floor(fy)), 0,
                                                             static_cast<int>(src.height) - 1));
        const uint32_t y1 = std::min(y0 + 1U, src.height - 1U);
        const float ty = std::clamp(fy - static_cast<float>(y0), 0.0f, 1.0f);
        for (uint32_t x = 0; x < dst_w; ++x) {
            const float fx = (static_cast<float>(x) + 0.5f) * sx - 0.5f;
            const uint32_t x0 = static_cast<uint32_t>(std::clamp(static_cast<int>(std::floor(fx)), 0,
                                                                 static_cast<int>(src.width) - 1));
            const uint32_t x1 = std::min(x0 + 1U, src.width - 1U);
            const float tx = std::clamp(fx - static_cast<float>(x0), 0.0f, 1.0f);
            const size_t i00 = (static_cast<size_t>(y0) * src.width + x0) * 3U;
            const size_t i10 = (static_cast<size_t>(y0) * src.width + x1) * 3U;
            const size_t i01 = (static_cast<size_t>(y1) * src.width + x0) * 3U;
            const size_t i11 = (static_cast<size_t>(y1) * src.width + x1) * 3U;
            const size_t di = static_cast<size_t>(y) * dst_w + x;
            for (uint32_t c = 0; c < 3U; ++c) {
                const float top = static_cast<float>(src.rgb[i00 + c]) * (1.0f - tx) +
                                  static_cast<float>(src.rgb[i10 + c]) * tx;
                const float bot = static_cast<float>(src.rgb[i01 + c]) * (1.0f - tx) +
                                  static_cast<float>(src.rgb[i11 + c]) * tx;
                (*out_nchw_rgb)[static_cast<size_t>(c) * plane + di] =
                    (top * (1.0f - ty) + bot * ty) * inv255;
            }
        }
    }
}

void AiPhotoEngine::buildC5LogUvHistogram(const RawImage& raw,
                                         std::vector<float>* out_hist_2ch_64x64) {
    if (!out_hist_2ch_64x64) {
        return;
    }
    constexpr uint32_t kDim = 64U;
    constexpr size_t kBins = static_cast<size_t>(kDim) * kDim;
    out_hist_2ch_64x64->assign(kBins * 2U, 0.0f);
    const uint32_t pitch = raw.is_quad_bayer ? 4U : 2U;
    const uint32_t delta = raw.is_quad_bayer ? 2U : 1U;
    if (!raw.valid() || raw.width < pitch * 4U || raw.height < pitch * 4U) {
        return;
    }
    const uint32_t qw = raw.width / pitch;
    const uint32_t qh = raw.height / pitch;
    const uint32_t step = std::max<uint32_t>(1U, std::min(qw, qh) / 128U);
    const float bl_r = raw.black_level[0];
    const float bl_g = 0.5f * (raw.black_level[1] + raw.black_level[2]);
    const float bl_b = raw.black_level[3];
    const float sat_lim = raw.white_level * 0.94f;
    const float min_sig = std::max(8.0f, (raw.white_level - bl_g) * 0.004f);

    uint32_t r_dx = 0U, r_dy = 0U, b_dx = delta, b_dy = delta;
    uint32_t g0_dx = delta, g0_dy = 0U, g1_dx = 0U, g1_dy = delta;
    switch (raw.cfa) {
        case CfaPattern::Rggb:
            break;
        case CfaPattern::Grbg:
            r_dx = delta; r_dy = 0U; b_dx = 0U; b_dy = delta;
            g0_dx = 0U; g0_dy = 0U; g1_dx = delta; g1_dy = delta;
            break;
        case CfaPattern::Gbrg:
            r_dx = 0U; r_dy = delta; b_dx = delta; b_dy = 0U;
            g0_dx = 0U; g0_dy = 0U; g1_dx = delta; g1_dy = delta;
            break;
        case CfaPattern::Bggr:
            r_dx = delta; r_dy = delta; b_dx = 0U; b_dy = 0U;
            break;
    }

    constexpr float kBound = 2.85f;
    constexpr float kScale = static_cast<float>(kDim - 1U) / (2.0f * kBound);
    float* h_raw = out_hist_2ch_64x64->data();
    float* h_edge = h_raw + kBins;
    RawImage::ScopedCpuReadSync cpu_sync(raw.pixels.empty() ? &raw : nullptr);

    auto sampleRgb = [&](uint32_t qx, uint32_t qy, float* r, float* g, float* b) -> bool {
        const uint32_t x = qx * pitch;
        const uint32_t y = qy * pitch;
        const uint16_t pr = raw.samplePixel(x + r_dx, y + r_dy);
        const uint16_t pg0 = raw.samplePixel(x + g0_dx, y + g0_dy);
        const uint16_t pg1 = raw.samplePixel(x + g1_dx, y + g1_dy);
        const uint16_t pb = raw.samplePixel(x + b_dx, y + b_dy);
        if (static_cast<float>(pr) >= sat_lim || static_cast<float>(pg0) >= sat_lim ||
            static_cast<float>(pg1) >= sat_lim || static_cast<float>(pb) >= sat_lim) {
            return false;
        }
        *r = static_cast<float>(pr) - bl_r;
        *g = 0.5f * (static_cast<float>(pg0) + static_cast<float>(pg1)) - bl_g;
        *b = static_cast<float>(pb) - bl_b;
        return (*r > min_sig && *g > min_sig && *b > min_sig);
    };

    for (uint32_t qy = 0; qy + step < qh; qy += step) {
        for (uint32_t qx = 0; qx + step < qw; qx += step) {
            float r = 0.0f, g = 0.0f, b = 0.0f;
            if (!sampleRgb(qx, qy, &r, &g, &b)) {
                continue;
            }
            const float u = std::log(g / r);
            const float v = std::log(g / b);
            const int bu = std::clamp(static_cast<int>(std::lround((u + kBound) * kScale)), 0,
                                      static_cast<int>(kDim - 1U));
            const int bv = std::clamp(static_cast<int>(std::lround((v + kBound) * kScale)), 0,
                                      static_cast<int>(kDim - 1U));
            const float intensity = std::sqrt(r * r + g * g + b * b);
            const size_t bi = static_cast<size_t>(bu) * kDim + static_cast<size_t>(bv);
            h_raw[bi] += intensity;

            float rx = 0.0f, gx = 0.0f, bx = 0.0f;
            float ry = 0.0f, gy = 0.0f, by = 0.0f;
            if (sampleRgb(qx + step, qy, &rx, &gx, &bx) &&
                sampleRgb(qx, qy + step, &ry, &gy, &by)) {
                const float eg = std::hypot(gx - g, gy - g);
                h_edge[bi] += eg;
            }
        }
    }

    for (size_t ch = 0; ch < 2U; ++ch) {
        float* hp = out_hist_2ch_64x64->data() + ch * kBins;
        double sum = 0.0;
        for (size_t i = 0; i < kBins; ++i) {
            hp[i] = std::sqrt(std::max(hp[i], 0.0f));
            sum += static_cast<double>(hp[i]);
        }
        if (sum > 1e-6) {
            const float inv = static_cast<float>(1.0 / sum);
            for (size_t i = 0; i < kBins; ++i) {
                hp[i] *= inv;
            }
        }
    }
}

void AiPhotoEngine::blendBasisLuts(const float* basis_luts, uint32_t num_luts, uint32_t dim,
                                   const float* weights, const Lut3D* base_lut, float blend,
                                   Lut3D* out_lut) {
    if (!basis_luts || !weights || !out_lut || num_luts == 0U || num_luts > 16U ||
        dim < 2U || dim > 65U) {
        return;
    }
    const size_t stride = static_cast<size_t>(dim) * dim * dim * 3U;
    out_lut->size = dim;
    out_lut->table.assign(stride, 0.0f);
    for (uint32_t k = 0; k < num_luts; ++k) {
        const float wk = std::isfinite(weights[k]) ? std::clamp(weights[k], -4.0f, 4.0f) : 0.0f;
        const float* src = basis_luts + static_cast<size_t>(k) * stride;
        for (size_t i = 0; i < stride; ++i) {
            out_lut->table[i] += wk * src[i];
        }
    }
    const float b_clamped = std::isfinite(blend) ? std::clamp(blend, 0.0f, 1.0f) : 0.0f;
    if (b_clamped >= 0.999f) {
        for (size_t i = 0; i < stride; ++i) {
            out_lut->table[i] = std::clamp(out_lut->table[i], 0.0f, 1.0f);
        }
        return;
    }
    const bool has_base = (base_lut != nullptr && base_lut->valid());
    const float inv_d = 1.0f / static_cast<float>(dim - 1U);
    const float inv_b = 1.0f - b_clamped;
    for (uint32_t b = 0; b < dim; ++b) {
        for (uint32_t g = 0; g < dim; ++g) {
            for (uint32_t r = 0; r < dim; ++r) {
                const size_t idx = ((static_cast<size_t>(b) * dim + g) * dim + r) * 3U;
                Vec3f bv{static_cast<float>(r) * inv_d, static_cast<float>(g) * inv_d,
                         static_cast<float>(b) * inv_d};
                if (has_base) {
                    if (base_lut->size == dim) {
                        bv = {base_lut->table[idx + 0U], base_lut->table[idx + 1U],
                              base_lut->table[idx + 2U]};
                    } else {
                        bv = base_lut->sampleTetrahedral(bv);
                    }
                }
                const float ar = std::clamp(out_lut->table[idx + 0U], 0.0f, 1.0f);
                const float ag = std::clamp(out_lut->table[idx + 1U], 0.0f, 1.0f);
                const float ab = std::clamp(out_lut->table[idx + 2U], 0.0f, 1.0f);
                out_lut->table[idx + 0U] = std::clamp(bv.x * inv_b + ar * b_clamped, 0.0f, 1.0f);
                out_lut->table[idx + 1U] = std::clamp(bv.y * inv_b + ag * b_clamped, 0.0f, 1.0f);
                out_lut->table[idx + 2U] = std::clamp(bv.z * inv_b + ab * b_clamped, 0.0f, 1.0f);
            }
        }
    }
}

void AiPhotoEngine::anchorAndBlendPredictedLut(const float* basis_luts, uint32_t num_luts,
                                               uint32_t dim, const float* weights,
                                               const Lut3D* base_lut, float blend,
                                               Lut3D* out_lut) {
    if (!basis_luts || !weights || !out_lut || num_luts == 0U || num_luts > 16U || dim < 2U ||
        dim > 65U) {
        return;
    }
    const size_t stride = static_cast<size_t>(dim) * dim * dim * 3U;
    out_lut->size = dim;
    out_lut->table.assign(stride, 0.0f);
    for (uint32_t k = 0; k < num_luts; ++k) {
        const float wk = std::isfinite(weights[k]) ? std::clamp(weights[k], -4.0f, 4.0f) : 0.0f;
        const float* src = basis_luts + static_cast<size_t>(k) * stride;
        for (size_t i = 0; i < stride; ++i) {
            const float sv = std::isfinite(src[i]) ? src[i] : 0.0f;
            out_lut->table[i] += wk * sv;
        }
    }
    const size_t w_idx =
        ((static_cast<size_t>(dim - 1U) * dim + (dim - 1U)) * dim + (dim - 1U)) * 3U;
    const float wr = std::isfinite(out_lut->table[w_idx + 0U]) ? out_lut->table[w_idx + 0U] : 1.0f;
    const float wg = std::isfinite(out_lut->table[w_idx + 1U]) ? out_lut->table[w_idx + 1U] : 1.0f;
    const float wb = std::isfinite(out_lut->table[w_idx + 2U]) ? out_lut->table[w_idx + 2U] : 1.0f;
    const float w_luma = 0.2126f * wr + 0.7152f * wg + 0.0722f * wb;
    float gain_r = 1.0f;
    float gain_g = 1.0f;
    float gain_b = 1.0f;
    if (std::isfinite(w_luma) && w_luma > 0.25f) {
        const float s_gain = std::clamp(1.0f / w_luma, 0.78f, 1.45f);
        gain_r = 0.70f * s_gain + 0.30f * std::clamp(1.0f / std::max(wr, 0.25f), 0.78f, 1.45f);
        gain_g = 0.70f * s_gain + 0.30f * std::clamp(1.0f / std::max(wg, 0.25f), 0.78f, 1.45f);
        gain_b = 0.70f * s_gain + 0.30f * std::clamp(1.0f / std::max(wb, 0.25f), 0.78f, 1.45f);
    }
    const float b_clamped = std::isfinite(blend) ? std::clamp(blend, 0.0f, 1.0f) : 0.0f;
    const bool has_base = (base_lut != nullptr && base_lut->valid());
    const float inv_d = 1.0f / static_cast<float>(dim - 1U);
    for (uint32_t b = 0; b < dim; ++b) {
        for (uint32_t g = 0; g < dim; ++g) {
            for (uint32_t r = 0; r < dim; ++r) {
                const size_t idx = ((static_cast<size_t>(b) * dim + g) * dim + r) * 3U;
                const float rf = static_cast<float>(r) * inv_d;
                const float gf = static_cast<float>(g) * inv_d;
                const float bf = static_cast<float>(b) * inv_d;
                Vec3f bv{rf, gf, bf};
                if (has_base) {
                    if (base_lut->size == dim) {
                        bv = {base_lut->table[idx + 0U], base_lut->table[idx + 1U],
                              base_lut->table[idx + 2U]};
                    } else {
                        bv = base_lut->sampleTetrahedral(bv);
                    }
                }
                const float in_luma = 0.2126f * rf + 0.7152f * gf + 0.0722f * bf;
                const float base_luma = 0.2126f * bv.x + 0.7152f * bv.y + 0.0722f * bv.z;
                const float toe_w = smoothstep01(0.02f, 0.20f, in_luma);
                const float raw_r = std::isfinite(out_lut->table[idx + 0U])
                                        ? out_lut->table[idx + 0U] * gain_r
                                        : bv.x;
                const float raw_g = std::isfinite(out_lut->table[idx + 1U])
                                        ? out_lut->table[idx + 1U] * gain_g
                                        : bv.y;
                const float raw_b = std::isfinite(out_lut->table[idx + 2U])
                                        ? out_lut->table[idx + 2U] * gain_b
                                        : bv.z;
                float ar = std::clamp(raw_r, 0.0f, 1.0f);
                float ag = std::clamp(raw_g, 0.0f, 1.0f);
                float ab = std::clamp(raw_b, 0.0f, 1.0f);
                if (toe_w < 0.999f && base_luma > 1e-4f) {
                    const float pred_luma = 0.2126f * ar + 0.7152f * ag + 0.0722f * ab;
                    const float min_luma = base_luma * (0.90f - 0.25f * toe_w);
                    if (pred_luma < min_luma) {
                        const float raw_lift =
                            std::clamp((min_luma - pred_luma) / std::max(base_luma - pred_luma, 1e-4f),
                                       0.0f, 1.0f);
                        const float lift_t = raw_lift * (1.0f - toe_w);
                        ar = std::clamp(ar + (bv.x - ar) * lift_t, 0.0f, 1.0f);
                        ag = std::clamp(ag + (bv.y - ag) * lift_t, 0.0f, 1.0f);
                        ab = std::clamp(ab + (bv.z - ab) * lift_t, 0.0f, 1.0f);
                    }
                }
                const float b_local = b_clamped * (0.35f + 0.65f * toe_w);
                const float inv_bl = 1.0f - b_local;
                out_lut->table[idx + 0U] = std::clamp(bv.x * inv_bl + ar * b_local, 0.0f, 1.0f);
                out_lut->table[idx + 1U] = std::clamp(bv.y * inv_bl + ag * b_local, 0.0f, 1.0f);
                out_lut->table[idx + 2U] = std::clamp(bv.z * inv_bl + ab * b_local, 0.0f, 1.0f);
            }
        }
    }
}

void AiPhotoEngine::buildFastThumbnail256FromRaw(const RawImage& raw, const SensorProfile& profile,
                                                 const LinearIspConfig& cfg, RgbImageU8* out_256) {
    if (!out_256) {
        return;
    }
    out_256->width = 256U;
    out_256->height = 256U;
    out_256->rgb.assign(256U * 256U * 3U, 0U);
    if (!raw.valid() || raw.width < 4U || raw.height < 4U) {
        return;
    }
    const uint32_t step = raw.is_quad_bayer ? 4U : 2U;
    const uint32_t qw = std::max(1U, raw.width / step);
    const uint32_t qh = std::max(1U, raw.height / step);
    const float wl = std::max(raw.white_level, 2.0f);
    std::array<float, 4> bl{};
    std::array<float, 4> inv_span{};
    for (uint32_t c = 0; c < 4U; ++c) {
        bl[c] = std::isfinite(raw.black_level[c]) ? raw.black_level[c] : 0.0f;
        inv_span[c] = 1.0f / std::max(wl - bl[c], 1.0f);
    }
    const uint8_t ch00 = cfaChannelAt(raw.cfa, 0U, 0U);
    const uint8_t ch10 = cfaChannelAt(raw.cfa, 1U, 0U);
    const uint8_t ch01 = cfaChannelAt(raw.cfa, 0U, 1U);
    const uint8_t ch11 = cfaChannelAt(raw.cfa, 1U, 1U);
    const std::array<float, 3> wb = {
        (std::isfinite(cfg.wb_gains[0]) && cfg.wb_gains[0] > 0.05f) ? cfg.wb_gains[0] : 1.0f,
        (std::isfinite(cfg.wb_gains[1]) && cfg.wb_gains[1] > 0.05f) ? cfg.wb_gains[1] : 1.0f,
        (std::isfinite(cfg.wb_gains[2]) && cfg.wb_gains[2] > 0.05f) ? cfg.wb_gains[2] : 1.0f,
    };
    const auto ccm = profile.interpolateCcm(
        std::isfinite(cfg.cct_kelvin) ? cfg.cct_kelvin : 5200.0f);
    const float ev_scale =
        std::isfinite(cfg.exposure_ev_offset)
            ? std::pow(2.0f, std::clamp(cfg.exposure_ev_offset, -4.0f, 4.0f))
            : 1.0f;
    const uint32_t off = raw.is_quad_bayer ? 2U : 1U;
    const bool use_lsc = cfg.enable_lsc && profile.default_lsc.valid();
    auto sampleLsc = [&](float nx, float ny, uint8_t ch) -> float {
        if (!use_lsc) {
            return 1.0f;
        }
        return profile.default_lsc.sample(nx, ny, ch);
    };

    std::vector<float> lin(256U * 256U * 3U, 0.0f);
    RawImage::ScopedCpuReadSync cpu_sync(raw.pixels.empty() ? &raw : nullptr);
    double log_sum = 0.0;
    size_t log_cnt = 0;
    for (uint32_t dy = 0; dy < 256U; ++dy) {
        const float ny = static_cast<float>(dy) * (1.0f / 255.0f);
        const uint32_t qy = std::min((dy * qh) / 256U, qh - 1U);
        const uint32_t sy = qy * step;
        for (uint32_t dx = 0; dx < 256U; ++dx) {
            const float nx = static_cast<float>(dx) * (1.0f / 255.0f);
            const uint32_t qx = std::min((dx * qw) / 256U, qw - 1U);
            const uint32_t sx = qx * step;
            float vals[4] = {};
            vals[ch00] =
                std::max(static_cast<float>(raw.samplePixel(sx, sy)) - bl[ch00], 0.0f) *
                inv_span[ch00] * sampleLsc(nx, ny, ch00);
            vals[ch10] =
                std::max(static_cast<float>(raw.samplePixel(sx + off, sy)) - bl[ch10], 0.0f) *
                inv_span[ch10] * sampleLsc(nx, ny, ch10);
            vals[ch01] =
                std::max(static_cast<float>(raw.samplePixel(sx, sy + off)) - bl[ch01], 0.0f) *
                inv_span[ch01] * sampleLsc(nx, ny, ch01);
            vals[ch11] =
                std::max(static_cast<float>(raw.samplePixel(sx + off, sy + off)) - bl[ch11], 0.0f) *
                inv_span[ch11] * sampleLsc(nx, ny, ch11);
            const float rc = vals[0] * wb[0] * ev_scale;
            const float gc = 0.5f * (vals[1] + vals[2]) * wb[1] * ev_scale;
            const float bc = vals[3] * wb[2] * ev_scale;
            const float r = std::max(ccm.m[0] * rc + ccm.m[1] * gc + ccm.m[2] * bc, 0.0f);
            const float g = std::max(ccm.m[3] * rc + ccm.m[4] * gc + ccm.m[5] * bc, 0.0f);
            const float b = std::max(ccm.m[6] * rc + ccm.m[7] * gc + ccm.m[8] * bc, 0.0f);
            const size_t oi = (static_cast<size_t>(dy) * 256U + dx) * 3U;
            lin[oi + 0U] = r;
            lin[oi + 1U] = g;
            lin[oi + 2U] = b;
            const float yv = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            if (yv > 1e-4f) {
                log_sum += std::log(static_cast<double>(yv));
                ++log_cnt;
            }
        }
    }
    float ae_gain = 1.0f;
    if (cfg.enable_auto_exposure && log_cnt > 0U) {
        const float gmean = static_cast<float>(std::exp(log_sum / static_cast<double>(log_cnt)));
        ae_gain = std::clamp(0.18f / std::max(gmean, 1e-3f), 0.5f, 4.0f);
    }
    auto srgbOetf = [](float x) -> uint8_t {
        const float c = std::clamp(x, 0.0f, 1.0f);
        const float s = (c <= 0.0031308f) ? (12.92f * c) : (1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f);
        return static_cast<uint8_t>(std::clamp(s * 255.0f + 0.5f, 0.0f, 255.0f));
    };
    for (size_t i = 0; i < 256U * 256U; ++i) {
        const size_t oi = i * 3U;
        const float r = lin[oi + 0U] * ae_gain;
        const float g = lin[oi + 1U] * ae_gain;
        const float b = lin[oi + 2U] * ae_gain;
        const float mr = r / (1.0f + 0.25f * r);
        const float mg = g / (1.0f + 0.25f * g);
        const float mb = b / (1.0f + 0.25f * b);
        out_256->rgb[oi + 0U] = srgbOetf(mr);
        out_256->rgb[oi + 1U] = srgbOetf(mg);
        out_256->rgb[oi + 2U] = srgbOetf(mb);
    }
}

void AiPhotoEngine::computeAnalyticalIllumination256(const RgbImageU8& srgb,
                                                     std::vector<float>* out_illum_256_rgb) {
    if (!out_illum_256_rgb) {
        return;
    }
    constexpr uint32_t kS = 256U;
    std::vector<float> nchw;
    downsampleRgbBilinear(srgb, kS, kS, &nchw);
    const size_t plane = static_cast<size_t>(kS) * kS;
    std::vector<float> max_c(plane, 0.0f);
    for (size_t i = 0; i < plane; ++i) {
        const float r = nchw[i];
        const float g = nchw[plane + i];
        const float b = nchw[2U * plane + i];
        max_c[i] = std::max(r, std::max(g, b));
    }
    std::vector<float> tmp, b_small, b_large;
    boxBlur2D(max_c, kS, kS, 4, &tmp, &b_small);
    boxBlur2D(max_c, kS, kS, 14, &tmp, &b_large);
    out_illum_256_rgb->resize(plane * 3U);
    for (size_t i = 0; i < plane; ++i) {
        const float env = 0.55f * b_small[i] + 0.45f * b_large[i];
        const float illum = std::clamp(std::pow(std::max(env, 0.01f), 0.72f), 0.15f, 1.0f);
        (*out_illum_256_rgb)[i * 3U + 0U] = illum;
        (*out_illum_256_rgb)[i * 3U + 1U] = illum;
        (*out_illum_256_rgb)[i * 3U + 2U] = illum;
    }
}

void AiPhotoEngine::applyIlluminationMapSrgb(RgbImageU8* srgb, const float* illum_rgb, uint32_t mw,
                                             uint32_t mh, float strength, float min_illum) {
    if (!srgb || !srgb->valid() || !illum_rgb || mw < 2U || mh < 2U) {
        return;
    }
    const float str = std::clamp(strength, 0.0f, 1.0f);
    if (str <= 1e-4f) {
        return;
    }
    const float floor_i = std::clamp(min_illum, 0.10f, 0.85f);
    const uint32_t w = srgb->width;
    const uint32_t h = srgb->height;
    const float sx = static_cast<float>(mw - 1U) / static_cast<float>(std::max(w - 1U, 1U));
    const float sy = static_cast<float>(mh - 1U) / static_cast<float>(std::max(h - 1U, 1U));
    constexpr float inv255 = 1.0f / 255.0f;

    TileWorkerPool& pool = TileWorkerPool::sharedBackground();
    pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
        for (uint32_t y = y0; y < y1; ++y) {
            const float fy = static_cast<float>(y) * sy;
            const uint32_t my0 = std::min(static_cast<uint32_t>(fy), mh - 1U);
            const uint32_t my1 = std::min(my0 + 1U, mh - 1U);
            const float ty = fy - static_cast<float>(my0);
            uint8_t* row = srgb->rgb.data() + static_cast<size_t>(y) * w * 3U;
            for (uint32_t x = 0; x < w; ++x) {
                const float fx = static_cast<float>(x) * sx;
                const uint32_t mx0 = std::min(static_cast<uint32_t>(fx), mw - 1U);
                const uint32_t mx1 = std::min(mx0 + 1U, mw - 1U);
                const float tx = fx - static_cast<float>(mx0);
                const size_t i00 = (static_cast<size_t>(my0) * mw + mx0) * 3U;
                const size_t i10 = (static_cast<size_t>(my0) * mw + mx1) * 3U;
                const size_t i01 = (static_cast<size_t>(my1) * mw + mx0) * 3U;
                const size_t i11 = (static_cast<size_t>(my1) * mw + mx1) * 3U;
                const float r = static_cast<float>(row[x * 3U + 0U]) * inv255;
                const float g = static_cast<float>(row[x * 3U + 1U]) * inv255;
                const float b = static_cast<float>(row[x * 3U + 2U]) * inv255;
                const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                const float sh_w = smoothstep01(0.015f, 0.085f, lum);
                const float hi_taper = 1.0f - smoothstep01(0.45f, 0.85f, lum);
                const float w_eff = str * sh_w * hi_taper;
                float rgb_in[3] = {r, g, b};
                for (uint32_t c = 0; c < 3U; ++c) {
                    const float p00 = std::isfinite(illum_rgb[i00 + c]) ? illum_rgb[i00 + c] : 1.0f;
                    const float p10 = std::isfinite(illum_rgb[i10 + c]) ? illum_rgb[i10 + c] : 1.0f;
                    const float p01 = std::isfinite(illum_rgb[i01 + c]) ? illum_rgb[i01 + c] : 1.0f;
                    const float p11 = std::isfinite(illum_rgb[i11 + c]) ? illum_rgb[i11 + c] : 1.0f;
                    const float top = p00 + (p10 - p00) * tx;
                    const float bot = p01 + (p11 - p01) * tx;
                    const float il = std::max(floor_i, top + (bot - top) * ty);
                    const float lifted = std::clamp(rgb_in[c] / il, 0.0f, 1.0f);
                    const float blended = rgb_in[c] * (1.0f - w_eff) + lifted * w_eff;
                    row[x * 3U + c] = static_cast<uint8_t>(
                        std::isfinite(blended)
                            ? std::clamp(static_cast<int>(std::lround(blended * 255.0f)), 0, 255)
                            : 0);
                }
            }
        }
    });
}

Status AiPhotoEngine::denoiseBayerPmrid(RawImage* raw, const SensorProfile& profile,
                                        float effective_iso, float strength) {
    (void)profile;
    if (!raw || !raw->hasUnpackedRaw16() || raw->is_quad_bayer || (raw->width & 1U) != 0U ||
        (raw->height & 1U) != 0U) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid Bayer RAW for PMRID");
    }
    if (!std::isfinite(effective_iso)) {
        return Status::Error(ErrorCode::InvalidArgument, "non-finite ISO for PMRID");
    }

    std::shared_lock<std::shared_mutex> life_lock(impl_->lifecycle_mu);
    std::lock_guard<std::mutex> lock(impl_->pmrid_mu);
    const float str = (std::isfinite(strength) && strength >= 0.0f)
                          ? std::clamp(strength, 0.0f, 1.0f)
                          : std::clamp(cfg_.pmrid_strength, 0.0f, 1.0f);
    if (str <= 1e-4f) {
        return Status::Ok();
    }
    if (!impl_->stats.pmrid_loaded || !impl_->pmrid.isLoaded()) {
        return Status::Error(ErrorCode::UnsupportedFormat, "PMRID MNN model not loaded");
    }
    auto t0 = std::chrono::steady_clock::now();

    const uint32_t w = raw->width;
    const uint32_t h = raw->height;
    const uint32_t qw = w / 2U;
    const uint32_t qh = h / 2U;
    const float iso = std::clamp(effective_iso, 50.0f, 12800.0f);

    const float k = 0.0005995267f * iso + 0.00868861f;
    const float sigma = 7.11772e-7f * iso * iso + 6.514934e-4f * iso + 0.11492713f;
    constexpr float anchor = 1600.0f;
    const float ka = 0.0005995267f * anchor + 0.00868861f;
    const float sa = 7.11772e-7f * anchor * anchor + 6.514934e-4f * anchor + 0.11492713f;
    const float cvt_k = ka / std::max(k, 1e-6f);
    const float cvt_b = (sigma / (k * k) - sa / (ka * ka)) * ka;

    const std::array<uint8_t, 4> cfa_map = {
        cfaChannelAt(raw->cfa, 0U, 0U),
        cfaChannelAt(raw->cfa, 1U, 0U),
        cfaChannelAt(raw->cfa, 0U, 1U),
        cfaChannelAt(raw->cfa, 1U, 1U),
    };
    float bl[4] = {};
    float inv_span[4] = {};
    float span[4] = {};
    for (uint32_t c = 0; c < 4U; ++c) {
        bl[c] = raw->black_level[cfa_map[c]];
        span[c] = std::max(raw->white_level - bl[c], 1.0f);
        inv_span[c] = 1.0f / span[c];
    }
    const float v_nom = std::max(raw->white_level - 0.25f * (bl[0] + bl[1] + bl[2] + bl[3]), 1.0f);
    constexpr float kPedestal = 0.015f;
    const float fwd_scale = cvt_k * 256.0f;
    const float fwd_bias = (cvt_b / v_nom) * 256.0f + kPedestal * fwd_scale;
    const float inv_scale = 1.0f / (256.0f * cvt_k);
    const float inv_bias = -cvt_b / (cvt_k * v_nom) - kPedestal;

    constexpr uint32_t kPad = 16U;
    auto& mh = impl_->pmrid;
    const uint32_t want_tile = (mh.using_opencl && qw >= 528U && qh >= 528U) ? 528U : 256U;
    if (mh.active_tile != want_tile) {
        if (want_tile == 528U && !mh.dynamic_resize_failed) {
            if (mh.resize4d(1, 4, static_cast<int32_t>(want_tile),
                            static_cast<int32_t>(want_tile))) {
                mh.active_tile = want_tile;
                mh.updateCache();
            } else {
                mh.dynamic_resize_failed = true;
                (void)mh.resize4d(1, 4, 256, 256);
                mh.active_tile = 256U;
            }
        } else if (want_tile == 256U && mh.active_tile != 256U) {
            if (mh.resize4d(1, 4, 256, 256)) {
                mh.active_tile = 256U;
            }
        }
    }
    const uint32_t tile_sz = mh.active_tile;
    const uint32_t dc_grid = 8U;
    MindoneMnnIoInfo io{};
    if (!mh.queryIo(&io) || !io.is_float32 || tile_sz < dc_grid || (tile_sz % dc_grid) != 0U ||
        io.input_dims[3] != static_cast<int32_t>(tile_sz) ||
        io.input_dims[2] != static_cast<int32_t>(tile_sz) ||
        io.output_dims[3] != static_cast<int32_t>(tile_sz) ||
        io.output_dims[2] != static_cast<int32_t>(tile_sz)) {
        return Status::Error(ErrorCode::HardwareError, "PMRID MNN tile dimensions mismatch");
    }
    const uint32_t tile_step = tile_sz - kPad;
    const uint32_t dc_cell = tile_sz / dc_grid;
    const float inv_dc_area = 1.0f / static_cast<float>(dc_cell * dc_cell);
    const float inv_dc_cell = 1.0f / static_cast<float>(dc_cell);
    const size_t tile_plane = static_cast<size_t>(tile_sz) * tile_sz;
    const size_t tile_elems = 4U * tile_plane;
    if (io.input_elems < tile_elems || io.output_elems < tile_elems) {
        return Status::Error(ErrorCode::HardwareError, "PMRID MNN tensor shape or dtype mismatch");
    }

    auto& out_acc = impl_->pmrid_out_acc;
    auto& w_acc = impl_->pmrid_w_acc;
    out_acc.assign(static_cast<size_t>(qw) * qh * 4U, 0.0f);
    w_acc.assign(static_cast<size_t>(qw) * qh, 0.0f);
    impl_->pmrid_in_buf.resize(tile_elems);
    impl_->pmrid_out_buf.resize(tile_elems);

    std::vector<float> taper(tile_sz, 1.0f);
    for (uint32_t i = 0; i < tile_sz; ++i) {
        float wt = 1.0f;
        if (i < kPad) {
            wt = 0.5f - 0.5f * std::cos(3.14159265f * (static_cast<float>(i) + 0.5f) /
                                        static_cast<float>(kPad));
        } else if (i >= tile_sz - kPad) {
            const uint32_t d = tile_sz - 1U - i;
            wt = 0.5f - 0.5f * std::cos(3.14159265f * (static_cast<float>(d) + 0.5f) /
                                        static_cast<float>(kPad));
        }
        taper[i] = std::max(wt, 1e-3f);
    }

    float* in_ptr = impl_->pmrid_in_buf.data();
    float* out_ptr = impl_->pmrid_out_buf.data();
    std::vector<float> in_dc(static_cast<size_t>(dc_grid) * dc_grid * 4U, 0.0f);
    std::vector<float> dc_err(static_cast<size_t>(dc_grid) * dc_grid * 4U, 0.0f);

    std::vector<uint32_t> ty_list;
    for (uint32_t ty = 0; ty < qh; ty += tile_step) {
        const uint32_t y0 = (qh > tile_sz) ? std::min(ty, qh - tile_sz) : 0U;
        if (ty_list.empty() || ty_list.back() != y0) ty_list.push_back(y0);
        if (y0 + tile_sz >= qh) break;
    }
    std::vector<uint32_t> tx_list;
    for (uint32_t tx = 0; tx < qw; tx += tile_step) {
        const uint32_t x0 = (qw > tile_sz) ? std::min(tx, qw - tile_sz) : 0U;
        if (tx_list.empty() || tx_list.back() != x0) tx_list.push_back(x0);
        if (x0 + tile_sz >= qw) break;
    }

    for (uint32_t ty : ty_list) {
        for (uint32_t tx : tx_list) {
            impl_->pool.parallelFor(0U, dc_grid, 1U, [&](uint32_t by0, uint32_t by1, uint32_t) {
                std::array<float, 32> sum_row{};
                for (uint32_t by = by0; by < by1; ++by) {
                    sum_row.fill(0.0f);
                    for (uint32_t suby = 0; suby < dc_cell; ++suby) {
                        const uint32_t ly = by * dc_cell + suby;
                        const uint32_t sy = std::min(ty + ly, qh - 1U);
                        const uint16_t* r0 = raw->pixels.data() + static_cast<size_t>(sy * 2U) * w;
                        const uint16_t* r1 =
                            raw->pixels.data() + static_cast<size_t>(sy * 2U + 1U) * w;
                        const size_t t_row = static_cast<size_t>(ly) * tile_sz;
                        for (uint32_t gbx = 0; gbx < dc_grid; ++gbx) {
                            const uint32_t lx_base = gbx * dc_cell;
                            float s0 = 0.0f;
                            float s1 = 0.0f;
                            float s2 = 0.0f;
                            float s3 = 0.0f;
                            for (uint32_t subx = 0; subx < dc_cell; ++subx) {
                                const uint32_t lx = lx_base + subx;
                                const uint32_t sx = std::min(tx + lx, qw - 1U);
                                const uint32_t bx = sx * 2U;
                                const float p0 = std::clamp(
                                    (static_cast<float>(r0[bx]) - bl[0]) * inv_span[0], -0.05f,
                                    1.0f);
                                const float p1 = std::clamp(
                                    (static_cast<float>(r0[bx + 1U]) - bl[1]) * inv_span[1], -0.05f,
                                    1.0f);
                                const float p2 = std::clamp(
                                    (static_cast<float>(r1[bx]) - bl[2]) * inv_span[2], -0.05f,
                                    1.0f);
                                const float p3 = std::clamp(
                                    (static_cast<float>(r1[bx + 1U]) - bl[3]) * inv_span[3], -0.05f,
                                    1.0f);
                                const size_t ti = t_row + lx;
                                in_ptr[0U * tile_plane + ti] = p0 * fwd_scale + fwd_bias;
                                in_ptr[1U * tile_plane + ti] = p1 * fwd_scale + fwd_bias;
                                in_ptr[2U * tile_plane + ti] = p2 * fwd_scale + fwd_bias;
                                in_ptr[3U * tile_plane + ti] = p3 * fwd_scale + fwd_bias;
                                s0 += p0;
                                s1 += p1;
                                s2 += p2;
                                s3 += p3;
                            }
                            const size_t sbi = static_cast<size_t>(gbx) * 4U;
                            sum_row[sbi + 0U] += s0;
                            sum_row[sbi + 1U] += s1;
                            sum_row[sbi + 2U] += s2;
                            sum_row[sbi + 3U] += s3;
                        }
                    }
                    for (uint32_t gbx = 0; gbx < dc_grid; ++gbx) {
                        const size_t di = (static_cast<size_t>(by) * dc_grid + gbx) * 4U;
                        const size_t sbi = static_cast<size_t>(gbx) * 4U;
                        in_dc[di + 0U] = sum_row[sbi + 0U] * inv_dc_area;
                        in_dc[di + 1U] = sum_row[sbi + 1U] * inv_dc_area;
                        in_dc[di + 2U] = sum_row[sbi + 2U] * inv_dc_area;
                        in_dc[di + 3U] = sum_row[sbi + 3U] * inv_dc_area;
                    }
                }
            });

            if (!mh.runF32(in_ptr, tile_elems, out_ptr, tile_elems, false)) {
                return Status::Error(ErrorCode::HardwareError, "PMRID MNN inference failed");
            }

            impl_->pool.parallelFor(0U, dc_grid, 1U, [&](uint32_t by0, uint32_t by1, uint32_t) {
                std::array<float, 32> sum_row{};
                for (uint32_t by = by0; by < by1; ++by) {
                    sum_row.fill(0.0f);
                    for (uint32_t suby = 0; suby < dc_cell; ++suby) {
                        const uint32_t ly = by * dc_cell + suby;
                        const size_t t_row = static_cast<size_t>(ly) * tile_sz;
                        for (uint32_t gbx = 0; gbx < dc_grid; ++gbx) {
                            const uint32_t lx_base = gbx * dc_cell;
                            float s0 = 0.0f;
                            float s1 = 0.0f;
                            float s2 = 0.0f;
                            float s3 = 0.0f;
                            for (uint32_t subx = 0; subx < dc_cell; ++subx) {
                                const size_t ti = t_row + lx_base + subx;
                                const float o0 = out_ptr[0U * tile_plane + ti];
                                const float o1 = out_ptr[1U * tile_plane + ti];
                                const float o2 = out_ptr[2U * tile_plane + ti];
                                const float o3 = out_ptr[3U * tile_plane + ti];
                                if (std::isfinite(o0)) s0 += o0 * inv_scale + inv_bias;
                                if (std::isfinite(o1)) s1 += o1 * inv_scale + inv_bias;
                                if (std::isfinite(o2)) s2 += o2 * inv_scale + inv_bias;
                                if (std::isfinite(o3)) s3 += o3 * inv_scale + inv_bias;
                            }
                            const size_t sbi = static_cast<size_t>(gbx) * 4U;
                            sum_row[sbi + 0U] += s0;
                            sum_row[sbi + 1U] += s1;
                            sum_row[sbi + 2U] += s2;
                            sum_row[sbi + 3U] += s3;
                        }
                    }
                    for (uint32_t gbx = 0; gbx < dc_grid; ++gbx) {
                        const size_t di = (static_cast<size_t>(by) * dc_grid + gbx) * 4U;
                        const size_t sbi = static_cast<size_t>(gbx) * 4U;
                        for (uint32_t c = 0; c < 4U; ++c) {
                            const float out_m = sum_row[sbi + c] * inv_dc_area;
                            const float diff = in_dc[di + c] - out_m;
                            dc_err[di + c] =
                                std::isfinite(diff) ? std::clamp(diff, -0.020f, 0.020f) : 0.0f;
                        }
                    }
                }
            });

            std::vector<float> dc_tmp(dc_err.size(), 0.0f);
            for (int pass = 0; pass < 2; ++pass) {
                for (uint32_t gy = 0; gy < dc_grid; ++gy) {
                    for (uint32_t gx = 0; gx < dc_grid; ++gx) {
                        const uint32_t xm = (gx > 0U) ? (gx - 1U) : 0U;
                        const uint32_t xp = std::min(gx + 1U, dc_grid - 1U);
                        const size_t di = (static_cast<size_t>(gy) * dc_grid + gx) * 4U;
                        const size_t dl = (static_cast<size_t>(gy) * dc_grid + xm) * 4U;
                        const size_t dr = (static_cast<size_t>(gy) * dc_grid + xp) * 4U;
                        for (uint32_t c = 0; c < 4U; ++c) {
                            dc_tmp[di + c] =
                                0.25f * dc_err[dl + c] + 0.50f * dc_err[di + c] +
                                0.25f * dc_err[dr + c];
                        }
                    }
                }
                for (uint32_t gy = 0; gy < dc_grid; ++gy) {
                    const uint32_t ym = (gy > 0U) ? (gy - 1U) : 0U;
                    const uint32_t yp = std::min(gy + 1U, dc_grid - 1U);
                    for (uint32_t gx = 0; gx < dc_grid; ++gx) {
                        const size_t di = (static_cast<size_t>(gy) * dc_grid + gx) * 4U;
                        const size_t du = (static_cast<size_t>(ym) * dc_grid + gx) * 4U;
                        const size_t dd = (static_cast<size_t>(yp) * dc_grid + gx) * 4U;
                        for (uint32_t c = 0; c < 4U; ++c) {
                            dc_err[di + c] =
                                0.25f * dc_tmp[du + c] + 0.50f * dc_tmp[di + c] +
                                0.25f * dc_tmp[dd + c];
                        }
                    }
                }
            }

            impl_->pool.parallelFor(0U, tile_sz, 32U, [&](uint32_t ly0, uint32_t ly1, uint32_t) {
                for (uint32_t ly = ly0; ly < ly1; ++ly) {
                    const uint32_t sy = ty + ly;
                    if (sy >= qh) continue;
                    const float wy = (qh <= tile_sz || (ty == 0U && ly < kPad) ||
                                      (ty + tile_sz >= qh && ly >= tile_sz - kPad))
                                         ? 1.0f
                                         : taper[ly];
                    const float gfy =
                        std::clamp((static_cast<float>(ly) + 0.5f) * inv_dc_cell - 0.5f, 0.0f,
                                   static_cast<float>(dc_grid - 1U));
                    const uint32_t gy0 = static_cast<uint32_t>(gfy);
                    const uint32_t gy1 = std::min(gy0 + 1U, dc_grid - 1U);
                    const float gty = gfy - static_cast<float>(gy0);
                    const size_t t_row = static_cast<size_t>(ly) * tile_sz;
                    const size_t q_row = static_cast<size_t>(sy) * qw;
                    for (uint32_t lx = 0; lx < tile_sz; ++lx) {
                        const uint32_t sx = tx + lx;
                        if (sx >= qw) continue;
                        const float wx = (qw <= tile_sz || (tx == 0U && lx < kPad) ||
                                          (tx + tile_sz >= qw && lx >= tile_sz - kPad))
                                             ? 1.0f
                                             : taper[lx];
                        const float ww = wx * wy;
                        const float gfx =
                            std::clamp((static_cast<float>(lx) + 0.5f) * inv_dc_cell - 0.5f,
                                       0.0f, static_cast<float>(dc_grid - 1U));
                        const uint32_t gx0 = static_cast<uint32_t>(gfx);
                        const uint32_t gx1 = std::min(gx0 + 1U, dc_grid - 1U);
                        const float gtx = gfx - static_cast<float>(gx0);
                        const size_t d00 = (static_cast<size_t>(gy0) * dc_grid + gx0) * 4U;
                        const size_t d10 = (static_cast<size_t>(gy0) * dc_grid + gx1) * 4U;
                        const size_t d01 = (static_cast<size_t>(gy1) * dc_grid + gx0) * 4U;
                        const size_t d11 = (static_cast<size_t>(gy1) * dc_grid + gx1) * 4U;
                        const size_t ti = t_row + lx;
                        const size_t qo = q_row + sx;
                        w_acc[qo] += ww;
                        for (uint32_t c = 0; c < 4U; ++c) {
                            const float top =
                                dc_err[d00 + c] + (dc_err[d10 + c] - dc_err[d00 + c]) * gtx;
                            const float bot =
                                dc_err[d01 + c] + (dc_err[d11 + c] - dc_err[d01 + c]) * gtx;
                            const float dc = top + (bot - top) * gty;
                            const float raw_ov = out_ptr[c * tile_plane + ti];
                            const float dec = std::isfinite(raw_ov)
                                                  ? (raw_ov * inv_scale + inv_bias + dc)
                                                  : std::max(in_dc[d00 + c], 0.0f);
                            const float inv01 = std::isfinite(dec) ? std::clamp(dec, 0.0f, 1.0f)
                                                                   : 0.0f;
                            out_acc[qo * 4U + c] += inv01 * ww;
                        }
                    }
                }
            });
        }
    }

    const float max_dn_f = std::clamp(raw->white_level, 1.0f, 65535.0f);
    const float inv_str = 1.0f - str;
    impl_->pool.parallelFor(0U, qh, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
        for (uint32_t y = y0; y < y1; ++y) {
            uint16_t* r0 = raw->pixels.data() + static_cast<size_t>(y * 2U) * w;
            uint16_t* r1 = raw->pixels.data() + static_cast<size_t>(y * 2U + 1U) * w;
            const size_t qrow = static_cast<size_t>(y) * qw;
            for (uint32_t x = 0; x < qw; ++x) {
                const size_t qo = qrow + x;
                const float inv_w = 1.0f / std::max(w_acc[qo], 1e-6f);
                const uint32_t bx = x * 2U;
                auto blendPix = [&](uint16_t orig, float denoised01, uint32_t ch) -> uint16_t {
                    if (!std::isfinite(denoised01)) {
                        return orig;
                    }
                    const float dn_den = denoised01 * span[ch] + bl[ch];
                    const float mixed = static_cast<float>(orig) * inv_str + dn_den * str;
                    return static_cast<uint16_t>(std::clamp(mixed + 0.5f, 0.0f, max_dn_f));
                };
                r0[bx] = blendPix(r0[bx], out_acc[qo * 4U + 0U] * inv_w, 0U);
                r0[bx + 1U] = blendPix(r0[bx + 1U], out_acc[qo * 4U + 1U] * inv_w, 1U);
                r1[bx] = blendPix(r1[bx], out_acc[qo * 4U + 2U] * inv_w, 2U);
                r1[bx + 1U] = blendPix(r1[bx + 1U], out_acc[qo * 4U + 3U] * inv_w, 3U);
            }
        }
    });

    if (static_cast<size_t>(qw) * qh > 2048U * 1536U) {
        std::vector<float>().swap(out_acc);
        std::vector<float>().swap(w_acc);
        std::vector<float>().swap(impl_->pmrid_in_buf);
        std::vector<float>().swap(impl_->pmrid_out_buf);
    }

    auto t1 = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> stats_lock(impl_->stats_mu);
        impl_->stats.last_pmrid_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    }
    return Status::Ok();
}

Status AiPhotoEngine::predictAdaptiveLut(const RgbImageU8& srgb_preview, const Lut3D* base_lut,
                                         float blend, Lut3D* out_lut) {
    if (!srgb_preview.valid() || !out_lut) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid input for predictAdaptiveLut");
    }
    std::shared_lock<std::shared_mutex> life_lock(impl_->lifecycle_mu);
    std::lock_guard<std::mutex> lock(impl_->lut_mu);
    if (!impl_->stats.ia3dlut_loaded || !impl_->ia3dlut.isLoaded() || impl_->lut_basis.empty()) {
        return Status::Error(ErrorCode::UnsupportedFormat, "IA-3DLUT model not loaded");
    }
    auto t0 = std::chrono::steady_clock::now();
    std::vector<float> nchw;
    downsampleRgbBilinear(srgb_preview, 256U, 256U, &nchw);

    auto& mh = impl_->ia3dlut;
    MindoneMnnIoInfo io{};
    if (!mh.queryIo(&io) || !io.is_float32 || io.input_elems < nchw.size() ||
        io.output_elems < 1U || io.output_elems > 1024U) {
        return Status::Error(ErrorCode::HardwareError, "IA-3DLUT MNN tensor shape or dtype mismatch");
    }
    std::vector<float> weights(io.output_elems, 0.0f);
    if (!mh.runF32(nchw.data(), nchw.size(), weights.data(), weights.size(), false)) {
        return Status::Error(ErrorCode::HardwareError, "IA-3DLUT MNN inference failed");
    }

    const uint32_t n_out = std::min<uint32_t>(impl_->lut_num,
                                              static_cast<uint32_t>(weights.size()));
    if (n_out == 0U) {
        return Status::Error(ErrorCode::HardwareError, "empty IA-3DLUT output");
    }
    const float b_eff = (blend >= 0.0f) ? blend : cfg_.ia3dlut_blend;
    anchorAndBlendPredictedLut(impl_->lut_basis.data(), n_out, impl_->lut_dim, weights.data(),
                               base_lut, b_eff, out_lut);
    auto t1 = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> stats_lock(impl_->stats_mu);
        impl_->stats.last_ia3dlut_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    }
    return Status::Ok();
}

std::array<float, 3> AiPhotoEngine::clampWbToPlanckianCorridor(const SensorProfile& profile,
                                                               const std::array<float, 3>& wb,
                                                               float max_log_dist) {
    const float rg = std::isfinite(wb[0]) ? std::clamp(wb[0], 0.85f, 4.80f) : 1.96f;
    const float bg = std::isfinite(wb[2]) ? std::clamp(wb[2], 0.85f, 4.80f) : 1.56f;
    if (profile.illuminants.empty()) {
        return {rg, 1.0f, bg};
    }
    const float qx = std::log(1.0f / rg);
    const float qy = std::log(1.0f / bg);
    float best_d2 = std::numeric_limits<float>::max();
    float proj_x = qx;
    float proj_y = qy;
    for (size_t i = 0; i < profile.illuminants.size(); ++i) {
        const auto& a = profile.illuminants[i];
        const float ax = std::log(std::max(a.wb_rg, 0.08f));
        const float ay = std::log(std::max(a.wb_bg, 0.08f));
        const float dax = qx - ax;
        const float day = qy - ay;
        const float da2 = dax * dax + day * day;
        if (da2 < best_d2) {
            best_d2 = da2;
            proj_x = ax;
            proj_y = ay;
        }
        if (i + 1U < profile.illuminants.size()) {
            const auto& b = profile.illuminants[i + 1U];
            const float bx = std::log(std::max(b.wb_rg, 0.08f));
            const float by = std::log(std::max(b.wb_bg, 0.08f));
            const float vx = bx - ax;
            const float vy = by - ay;
            const float len2 = vx * vx + vy * vy;
            if (len2 > 1e-6f) {
                const float t = std::clamp(((qx - ax) * vx + (qy - ay) * vy) / len2, 0.0f, 1.0f);
                const float px = ax + t * vx;
                const float py = ay + t * vy;
                const float ex = qx - px;
                const float ey = qy - py;
                const float d2 = ex * ex + ey * ey;
                if (d2 < best_d2) {
                    best_d2 = d2;
                    proj_x = px;
                    proj_y = py;
                }
            }
        }
    }
    const float max_d = std::clamp(max_log_dist, 0.02f, 0.50f);
    const float dist = std::sqrt(std::max(best_d2, 0.0f));
    float cx = qx;
    float cy = qy;
    if (dist > max_d && dist > 1e-6f) {
        const float s = max_d / dist;
        cx = proj_x + (qx - proj_x) * s;
        cy = proj_y + (qy - proj_y) * s;
    }
    const float out_rg = std::clamp(std::exp(-cx), 1.05f, 3.30f);
    const float out_bg = std::clamp(std::exp(-cy), 1.00f, 3.60f);
    return {out_rg, 1.0f, out_bg};
}

Status AiPhotoEngine::estimateNeuralAwb(const RawImage& raw, const SensorProfile& profile,
                                        std::array<float, 3>* out_wb, float* out_cct) {
    if (!raw.valid() || !out_wb) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid input for estimateNeuralAwb");
    }
    std::shared_lock<std::shared_mutex> life_lock(impl_->lifecycle_mu);
    std::lock_guard<std::mutex> lock(impl_->c5_mu);
    if (!impl_->stats.c5_awb_loaded || !impl_->c5_awb.isLoaded()) {
        return Status::Error(ErrorCode::UnsupportedFormat, "C5 AWB model not loaded");
    }
    auto t0 = std::chrono::steady_clock::now();
    std::vector<float> hist;
    buildC5LogUvHistogram(raw, &hist);

    auto& mh = impl_->c5_awb;
    MindoneMnnIoInfo io{};
    const size_t one_hist = hist.size();
    if (!mh.queryIo(&io) || !io.is_float32 || io.input_elems < one_hist ||
        io.input_elems > 16U * 1024U * 1024U || io.output_elems < 3U ||
        io.output_elems > 1024U) {
        return Status::Error(ErrorCode::HardwareError, "C5 AWB MNN tensor shape or dtype mismatch");
    }
    std::vector<float> in_buf(io.input_elems, 0.0f);
    std::memcpy(in_buf.data(), hist.data(), one_hist * sizeof(float));
    if (!impl_->c5_ref_hists.empty()) {
        const size_t copy_ref = std::min(io.input_elems - one_hist, impl_->c5_ref_hists.size());
        std::memcpy(in_buf.data() + one_hist, impl_->c5_ref_hists.data(), copy_ref * sizeof(float));
    } else {
        for (size_t off = one_hist; off + one_hist <= io.input_elems; off += one_hist) {
            std::memcpy(in_buf.data() + off, hist.data(), one_hist * sizeof(float));
        }
    }
    std::vector<float> out_buf(io.output_elems, 0.0f);
    if (!mh.runF32(in_buf.data(), in_buf.size(), out_buf.data(), out_buf.size(), false)) {
        return Status::Error(ErrorCode::HardwareError, "C5 AWB MNN inference failed");
    }
    const float ir = std::max(out_buf[0], 1e-4f);
    const float ig = std::max(out_buf[1], 1e-4f);
    const float ib = std::max(out_buf[2], 1e-4f);
    const float rg = std::clamp(ig / ir, 1.05f, 3.30f);
    const float bg = std::clamp(ig / ib, 1.00f, 3.60f);
    *out_wb = clampWbToPlanckianCorridor(profile, {rg, 1.0f, bg}, 0.14f);
    if (out_cct) {
        *out_cct = estimateCctFromWb(profile, *out_wb);
    }
    auto t1 = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> stats_lock(impl_->stats_mu);
        impl_->stats.last_c5_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    }
    return Status::Ok();
}

Status AiPhotoEngine::enhanceLowLightSci(RgbImageU8* srgb, float strength) {
    if (!srgb || !srgb->valid()) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid srgb for enhanceLowLightSci");
    }
    std::shared_lock<std::shared_mutex> life_lock(impl_->lifecycle_mu);
    const float str = (std::isfinite(strength) && strength >= 0.0f)
                          ? std::clamp(strength, 0.0f, 1.0f)
                          : std::clamp(cfg_.sci_max_strength, 0.0f, 1.0f);
    const float min_illum = cfg_.sci_min_illum;
    if (str <= 1e-4f) {
        return Status::Ok();
    }
    auto t0 = std::chrono::steady_clock::now();
    std::vector<float> illum_hwc(256U * 256U * 3U, 1.0f);
    bool used_mnn = false;

    {
        std::lock_guard<std::mutex> lock(impl_->sci_mu);
        if (impl_->stats.sci_loaded && impl_->sci.isLoaded()) {
            std::vector<float> nchw;
            downsampleRgbBilinear(*srgb, 256U, 256U, &nchw);
            auto& mh = impl_->sci;
            MindoneMnnIoInfo io{};
            constexpr size_t plane = 256U * 256U;
            if (mh.queryIo(&io) && io.is_float32 && io.input_elems >= nchw.size() &&
                io.output_elems >= 3U * plane) {
                std::vector<float> out_nchw(3U * plane, 1.0f);
                if (mh.runF32(nchw.data(), nchw.size(), out_nchw.data(), out_nchw.size(), false)) {
                    for (size_t i = 0; i < plane; ++i) {
                        illum_hwc[i * 3U + 0U] = out_nchw[0U * plane + i];
                        illum_hwc[i * 3U + 1U] = out_nchw[1U * plane + i];
                        illum_hwc[i * 3U + 2U] = out_nchw[2U * plane + i];
                    }
                    used_mnn = true;
                }
            }
        }
    }
    if (!used_mnn) {
        computeAnalyticalIllumination256(*srgb, &illum_hwc);
    }
    const float floor_i = std::clamp(min_illum, 0.10f, 0.85f);
    const uint32_t w = srgb->width;
    const uint32_t h = srgb->height;
    std::array<uint32_t, 256> luma_hist{};
    const uint32_t step_y = std::max(1U, h / 128U);
    const uint32_t step_x = std::max(1U, w / 128U);
    uint32_t hist_total = 0;
    for (uint32_t y = 0; y < h; y += step_y) {
        const uint8_t* rptr = srgb->rgb.data() + static_cast<size_t>(y) * w * 3U;
        for (uint32_t x = 0; x < w; x += step_x) {
            const uint32_t lv = (54U * rptr[x * 3U + 0U] + 183U * rptr[x * 3U + 1U] +
                                 19U * rptr[x * 3U + 2U]) >>
                                8U;
            luma_hist[lv]++;
            hist_total++;
        }
    }
    float scene_p50 = 0.25f;
    if (hist_total > 0U) {
        uint32_t acc = 0U;
        const uint32_t half = hist_total / 2U;
        for (uint32_t i = 0; i < 256U; ++i) {
            acc += luma_hist[i];
            if (acc >= half) {
                scene_p50 = static_cast<float>(i) * (1.0f / 255.0f);
                break;
            }
        }
    }
    const float str_eff = str * std::clamp(1.0f - smoothstep01(0.32f, 0.56f, scene_p50), 0.15f, 1.0f);

    const float sx = 255.0f / static_cast<float>(std::max(w - 1U, 1U));
    const float sy = 255.0f / static_cast<float>(std::max(h - 1U, 1U));
    std::array<uint32_t, 256> seg_bounds{};
    seg_bounds[0] = 0U;
    uint32_t cur_m = 0U;
    for (uint32_t x = 0; x < w; ++x) {
        const uint32_t m = std::min(static_cast<uint32_t>(static_cast<float>(x) * sx), 254U);
        while (cur_m < m) {
            ++cur_m;
            seg_bounds[cur_m] = x;
        }
    }
    while (cur_m < 255U) {
        ++cur_m;
        seg_bounds[cur_m] = w;
    }

    constexpr float inv255 = 1.0f / 255.0f;
    const float* ilp = illum_hwc.data();
    impl_->pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
        float row_inv_il[256U * 3U];
        for (uint32_t y = y0; y < y1; ++y) {
            const float fy = static_cast<float>(y) * sy;
            const uint32_t my0 = std::min(static_cast<uint32_t>(fy), 255U);
            const uint32_t my1 = std::min(my0 + 1U, 255U);
            const float ty = fy - static_cast<float>(my0);
            const float* r0 = ilp + static_cast<size_t>(my0) * 256U * 3U;
            const float* r1 = ilp + static_cast<size_t>(my1) * 256U * 3U;
            for (uint32_t m = 0; m < 256U * 3U; ++m) {
                const float v0 = std::isfinite(r0[m]) ? r0[m] : 1.0f;
                const float v1 = std::isfinite(r1[m]) ? r1[m] : 1.0f;
                const float il = std::max(floor_i, v0 + (v1 - v0) * ty);
                row_inv_il[m] = 1.0f / il;
            }
            uint8_t* row = srgb->rgb.data() + static_cast<size_t>(y) * w * 3U;
#if defined(__aarch64__)
            const float32x4_t v_inv255 = vdupq_n_f32(inv255);
            const float32x4_t v_255 = vdupq_n_f32(255.0f);
            const float32x4_t v_half = vdupq_n_f32(0.5f);
            const float32x4_t v_zero = vdupq_n_f32(0.0f);
            const float32x4_t v_one = vdupq_n_f32(1.0f);
            const float32x4_t v_two = vdupq_n_f32(2.0f);
            const float32x4_t v_three = vdupq_n_f32(3.0f);
            const float32x4_t v_lr = vdupq_n_f32(0.2126f);
            const float32x4_t v_lg = vdupq_n_f32(0.7152f);
            const float32x4_t v_lb = vdupq_n_f32(0.0722f);
            const float32x4_t v_sh_lo = vdupq_n_f32(0.015f);
            const float32x4_t v_sh_inv = vdupq_n_f32(1.0f / (0.085f - 0.015f));
            const float32x4_t v_hi_lo = vdupq_n_f32(0.45f);
            const float32x4_t v_hi_inv = vdupq_n_f32(1.0f / (0.85f - 0.45f));
            const float32x4_t v_str = vdupq_n_f32(str_eff);
            const float lane_idx_arr[4] = {0.0f, 1.0f, 2.0f, 3.0f};
            const float32x4_t v_0123 = vld1q_f32(lane_idx_arr);
            auto neonSmooth = [&](float32x4_t v, float32x4_t lo, float32x4_t inv_s) -> float32x4_t {
                float32x4_t t =
                    vminq_f32(vmaxq_f32(vmulq_f32(vsubq_f32(v, lo), inv_s), v_zero), v_one);
                return vmulq_f32(vmulq_f32(t, t), vsubq_f32(v_three, vmulq_f32(v_two, t)));
            };
            auto procQuad = [&](uint16x4_t rh, uint16x4_t gh, uint16x4_t bh, float32x4_t vir,
                                float32x4_t vig, float32x4_t vib) -> std::array<uint16x4_t, 3> {
                float32x4_t vr = vmulq_f32(vcvtq_f32_u32(vmovl_u16(rh)), v_inv255);
                float32x4_t vg = vmulq_f32(vcvtq_f32_u32(vmovl_u16(gh)), v_inv255);
                float32x4_t vb = vmulq_f32(vcvtq_f32_u32(vmovl_u16(bh)), v_inv255);
                float32x4_t lum = vmlaq_f32(vmlaq_f32(vmulq_f32(vr, v_lr), vg, v_lg), vb, v_lb);
                float32x4_t sh_w = neonSmooth(lum, v_sh_lo, v_sh_inv);
                float32x4_t hi_w = vsubq_f32(v_one, neonSmooth(lum, v_hi_lo, v_hi_inv));
                float32x4_t we = vmulq_f32(v_str, vmulq_f32(sh_w, hi_w));
                float32x4_t iwe = vsubq_f32(v_one, we);
                float32x4_t or_v =
                    vmlaq_f32(vmulq_f32(vr, iwe), vminq_f32(vmulq_f32(vr, vir), v_one), we);
                float32x4_t og_v =
                    vmlaq_f32(vmulq_f32(vg, iwe), vminq_f32(vmulq_f32(vg, vig), v_one), we);
                float32x4_t ob_v =
                    vmlaq_f32(vmulq_f32(vb, iwe), vminq_f32(vmulq_f32(vb, vib), v_one), we);
                uint16x4_t ro = vmovn_u32(vcvtq_u32_f32(
                    vminq_f32(vmaxq_f32(vmlaq_f32(v_half, or_v, v_255), v_zero), v_255)));
                uint16x4_t go = vmovn_u32(vcvtq_u32_f32(
                    vminq_f32(vmaxq_f32(vmlaq_f32(v_half, og_v, v_255), v_zero), v_255)));
                uint16x4_t bo = vmovn_u32(vcvtq_u32_f32(
                    vminq_f32(vmaxq_f32(vmlaq_f32(v_half, ob_v, v_255), v_zero), v_255)));
                return {ro, go, bo};
            };
#endif
            for (uint32_t m = 0; m < 255U; ++m) {
                uint32_t x = seg_bounds[m];
                const uint32_t x_end = seg_bounds[m + 1U];
                if (x >= x_end) {
                    continue;
                }
                const uint32_t m0 = m * 3U;
                const uint32_t m1 = (m + 1U) * 3U;
                const float ir0 = row_inv_il[m0 + 0U];
                const float ig0 = row_inv_il[m0 + 1U];
                const float ib0 = row_inv_il[m0 + 2U];
                const float dr = row_inv_il[m1 + 0U] - ir0;
                const float dg = row_inv_il[m1 + 1U] - ig0;
                const float db = row_inv_il[m1 + 2U] - ib0;
#if defined(__aarch64__)
                const float step_r = dr * sx;
                const float step_g = dg * sx;
                const float step_b = db * sx;
                const float tx0 = static_cast<float>(x) * sx - static_cast<float>(m);
                float32x4_t vir =
                    vmlaq_f32(vdupq_n_f32(ir0 + dr * tx0), v_0123, vdupq_n_f32(step_r));
                float32x4_t vig =
                    vmlaq_f32(vdupq_n_f32(ig0 + dg * tx0), v_0123, vdupq_n_f32(step_g));
                float32x4_t vib =
                    vmlaq_f32(vdupq_n_f32(ib0 + db * tx0), v_0123, vdupq_n_f32(step_b));
                const float32x4_t v_step4_r = vdupq_n_f32(step_r * 4.0f);
                const float32x4_t v_step4_g = vdupq_n_f32(step_g * 4.0f);
                const float32x4_t v_step4_b = vdupq_n_f32(step_b * 4.0f);
                for (; x + 16U <= x_end; x += 16U) {
                    uint8x16x3_t pix16 = vld3q_u8(row + x * 3U);
                    uint16x8_t r_lo = vmovl_u8(vget_low_u8(pix16.val[0]));
                    uint16x8_t g_lo = vmovl_u8(vget_low_u8(pix16.val[1]));
                    uint16x8_t b_lo = vmovl_u8(vget_low_u8(pix16.val[2]));
                    uint16x8_t r_hi = vmovl_u8(vget_high_u8(pix16.val[0]));
                    uint16x8_t g_hi = vmovl_u8(vget_high_u8(pix16.val[1]));
                    uint16x8_t b_hi = vmovl_u8(vget_high_u8(pix16.val[2]));
                    auto q0 = procQuad(vget_low_u16(r_lo), vget_low_u16(g_lo), vget_low_u16(b_lo),
                                       vir, vig, vib);
                    vir = vaddq_f32(vir, v_step4_r);
                    vig = vaddq_f32(vig, v_step4_g);
                    vib = vaddq_f32(vib, v_step4_b);
                    auto q1 = procQuad(vget_high_u16(r_lo), vget_high_u16(g_lo),
                                       vget_high_u16(b_lo), vir, vig, vib);
                    vir = vaddq_f32(vir, v_step4_r);
                    vig = vaddq_f32(vig, v_step4_g);
                    vib = vaddq_f32(vib, v_step4_b);
                    auto q2 = procQuad(vget_low_u16(r_hi), vget_low_u16(g_hi), vget_low_u16(b_hi),
                                       vir, vig, vib);
                    vir = vaddq_f32(vir, v_step4_r);
                    vig = vaddq_f32(vig, v_step4_g);
                    vib = vaddq_f32(vib, v_step4_b);
                    auto q3 = procQuad(vget_high_u16(r_hi), vget_high_u16(g_hi),
                                       vget_high_u16(b_hi), vir, vig, vib);
                    vir = vaddq_f32(vir, v_step4_r);
                    vig = vaddq_f32(vig, v_step4_g);
                    vib = vaddq_f32(vib, v_step4_b);
                    uint8x16x3_t out16;
                    out16.val[0] = vcombine_u8(vmovn_u16(vcombine_u16(q0[0], q1[0])),
                                               vmovn_u16(vcombine_u16(q2[0], q3[0])));
                    out16.val[1] = vcombine_u8(vmovn_u16(vcombine_u16(q0[1], q1[1])),
                                               vmovn_u16(vcombine_u16(q2[1], q3[1])));
                    out16.val[2] = vcombine_u8(vmovn_u16(vcombine_u16(q0[2], q1[2])),
                                               vmovn_u16(vcombine_u16(q2[2], q3[2])));
                    vst3q_u8(row + x * 3U, out16);
                }
#endif
                for (; x < x_end; ++x) {
                    const float tx = static_cast<float>(x) * sx - static_cast<float>(m);
                    const float r = static_cast<float>(row[x * 3U + 0U]) * inv255;
                    const float g = static_cast<float>(row[x * 3U + 1U]) * inv255;
                    const float b = static_cast<float>(row[x * 3U + 2U]) * inv255;
                    const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                    const float sh_w = smoothstep01(0.015f, 0.085f, lum);
                    const float hi_w = 1.0f - smoothstep01(0.45f, 0.85f, lum);
                    const float w_eff = str_eff * sh_w * hi_w;
                    const float inv_w = 1.0f - w_eff;
                    const float lr_v = std::min(r * (ir0 + dr * tx), 1.0f);
                    const float lg_v = std::min(g * (ig0 + dg * tx), 1.0f);
                    const float lb_v = std::min(b * (ib0 + db * tx), 1.0f);
                    const float br = r * inv_w + lr_v * w_eff;
                    const float bg = g * inv_w + lg_v * w_eff;
                    const float bb = b * inv_w + lb_v * w_eff;
                    row[x * 3U + 0U] = static_cast<uint8_t>(
                        std::isfinite(br) ? std::clamp(br * 255.0f + 0.5f, 0.0f, 255.0f) : 0.0f);
                    row[x * 3U + 1U] = static_cast<uint8_t>(
                        std::isfinite(bg) ? std::clamp(bg * 255.0f + 0.5f, 0.0f, 255.0f) : 0.0f);
                    row[x * 3U + 2U] = static_cast<uint8_t>(
                        std::isfinite(bb) ? std::clamp(bb * 255.0f + 0.5f, 0.0f, 255.0f) : 0.0f);
                }
            }
        }
    });
    auto t1 = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> stats_lock(impl_->stats_mu);
        impl_->stats.last_sci_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    }
    return Status::Ok();
}

Status AiPhotoEngine::segmentSelfieMask(const RgbImageU8& srgb_preview,
                                        std::vector<float>* out_mask_256) {
    if (!srgb_preview.valid() || !out_mask_256) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid input for segmentSelfieMask");
    }
    std::shared_lock<std::shared_mutex> life_lock(impl_->lifecycle_mu);
    std::lock_guard<std::mutex> lock(impl_->selfie_mu);
    if (!impl_->stats.selfie_loaded || !impl_->selfie.isLoaded()) {
        return Status::Error(ErrorCode::UnsupportedFormat, "selfie segmenter not loaded");
    }
    auto t0 = std::chrono::steady_clock::now();
    std::vector<float> nchw;
    downsampleRgbBilinear(srgb_preview, 256U, 256U, &nchw);
    auto& mh = impl_->selfie;
    MindoneMnnIoInfo io{};
    constexpr size_t plane = 256U * 256U;
    if (!mh.queryIo(&io) || !io.is_float32 || io.input_elems < 3U * plane ||
        io.output_elems < plane) {
        return Status::Error(ErrorCode::HardwareError,
                             "selfie segmenter tensor shape or dtype mismatch");
    }
    const bool is_nhwc = (io.input_is_nhwc != 0);
    std::vector<float> in_buf(3U * plane, 0.0f);
    if (is_nhwc) {
        for (size_t i = 0; i < plane; ++i) {
            in_buf[i * 3U + 0U] = nchw[0U * plane + i];
            in_buf[i * 3U + 1U] = nchw[1U * plane + i];
            in_buf[i * 3U + 2U] = nchw[2U * plane + i];
        }
    } else {
        std::memcpy(in_buf.data(), nchw.data(), nchw.size() * sizeof(float));
    }
    out_mask_256->assign(plane, 0.0f);
    if (!mh.runF32(in_buf.data(), in_buf.size(), out_mask_256->data(), plane, is_nhwc)) {
        out_mask_256->clear();
        return Status::Error(ErrorCode::HardwareError, "selfie segmenter MNN inference failed");
    }
    auto t1 = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> stats_lock(impl_->stats_mu);
        impl_->stats.last_selfie_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    }
    return Status::Ok();
}

}
