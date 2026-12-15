/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "kms_probe_device.h"

#include <cerrno>
#include <cstdio>
#include <cstring>

#if MINDONE_KMS_HAVE_DRM_UAPI
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#endif

namespace mindone::kms {

#if !MINDONE_KMS_HAVE_DRM_UAPI

bool probeSupported() {
    return false;
}

bool probeDevice(const std::string&, ProbeReport*, std::string* out_error) {
    if (out_error) {
        *out_error = "built without Linux DRM UAPI headers";
    }
    return false;
}

bool runAtomicTests(const std::string&, uint32_t, ProbeReport*, std::vector<AtomicTestCase>*,
                    std::string* out_error) {
    if (out_error) {
        *out_error = "built without Linux DRM UAPI headers";
    }
    return false;
}

bool runPresentTest(const std::string&, uint32_t, ProbeReport*, std::vector<AtomicTestCase>*,
                    std::string* out_error) {
    if (out_error) {
        *out_error = "built without Linux DRM UAPI headers";
    }
    return false;
}

#else

namespace {

class Fd {
  public:
    Fd() = default;
    explicit Fd(int fd) : fd_(fd) {}
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    ~Fd() {
        if (fd_ >= 0) {
            ::close(fd_);
        }
    }
    int get() const { return fd_; }
    bool valid() const { return fd_ >= 0; }
    void reset(int fd) {
        if (fd_ >= 0) {
            ::close(fd_);
        }
        fd_ = fd;
    }

  private:
    int fd_ = -1;
};

constexpr uint32_t kCursorFbSide = 64U;

class DumbFb {
  public:
    DumbFb() = default;
    DumbFb(const DumbFb&) = delete;
    DumbFb& operator=(const DumbFb&) = delete;
    ~DumbFb() { reset(); }

    bool create(int fd, uint32_t width, uint32_t height);
    void reset();

    uint32_t fbId() const { return fb_id_; }
    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    bool valid() const { return fb_id_ != 0U; }

  private:
    int fd_ = -1;
    uint32_t handle_ = 0U;
    uint32_t fb_id_ = 0U;
    uint32_t width_ = 0U;
    uint32_t height_ = 0U;
};

int xioctl(int fd, unsigned long request, void* arg) {
    int r = 0;
    do {
#if defined(__ANDROID__)
        r = ::ioctl(fd, static_cast<int>(request), arg);
#else
        r = ::ioctl(fd, request, arg);
#endif
    } while (r == -1 && errno == EINTR);
    return r;
}

bool DumbFb::create(int fd, uint32_t width, uint32_t height) {
    reset();
    if (fd < 0 || width == 0U || height == 0U) {
        return false;
    }
    struct drm_mode_create_dumb cd {};
    cd.width = width;
    cd.height = height;
    cd.bpp = kDumbBitsPerPixel;
    if (xioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd) != 0) {
        return false;
    }
    fd_ = fd;
    handle_ = cd.handle;
    struct drm_mode_fb_cmd2 fb {};
    fb.width = width;
    fb.height = height;
    fb.pixel_format = kFormatXrgb8888;
    fb.handles[0] = cd.handle;
    fb.pitches[0] = cd.pitch;
    if (xioctl(fd, DRM_IOCTL_MODE_ADDFB2, &fb) != 0) {
        reset();
        return false;
    }
    fb_id_ = fb.fb_id;
    width_ = width;
    height_ = height;
    return true;
}

void DumbFb::reset() {
    if (fd_ < 0) {
        return;
    }
    if (fb_id_ != 0U) {
        unsigned int id = fb_id_;
        xioctl(fd_, DRM_IOCTL_MODE_RMFB, &id);
    }
    if (handle_ != 0U) {
        struct drm_mode_destroy_dumb dd {};
        dd.handle = handle_;
        xioctl(fd_, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
    }
    fd_ = -1;
    handle_ = 0U;
    fb_id_ = 0U;
    width_ = 0U;
    height_ = 0U;
}

bool setClientCap(int fd, uint64_t cap, uint64_t value) {
    struct drm_set_client_cap sc {};
    sc.capability = cap;
    sc.value = value;
    return xioctl(fd, DRM_IOCTL_SET_CLIENT_CAP, &sc) == 0;
}

std::string readVersionString(int fd, bool* ok, uint32_t* major, uint32_t* minor, uint32_t* patch,
                              std::string* desc) {
    struct drm_version v {};
    if (xioctl(fd, DRM_IOCTL_VERSION, &v) != 0) {
        *ok = false;
        return {};
    }
    const size_t name_cap = static_cast<size_t>(v.name_len);
    const size_t desc_cap = static_cast<size_t>(v.desc_len);
    std::string name(name_cap + 1U, '\0');
    std::string dsc(desc_cap + 1U, '\0');
    std::string date(static_cast<size_t>(v.date_len) + 1U, '\0');
    v.name = name.data();
    v.desc = dsc.data();
    v.date = date.data();
    if (xioctl(fd, DRM_IOCTL_VERSION, &v) != 0) {
        *ok = false;
        return {};
    }
    name.resize(std::min<size_t>(name_cap, static_cast<size_t>(v.name_len)));
    dsc.resize(std::min<size_t>(desc_cap, static_cast<size_t>(v.desc_len)));
    *major = static_cast<uint32_t>(v.version_major);
    *minor = static_cast<uint32_t>(v.version_minor);
    *patch = static_cast<uint32_t>(v.version_patchlevel);
    *desc = dsc;
    *ok = true;
    return name;
}

bool readObjectProperties(int fd, uint32_t obj_id, uint32_t obj_type,
                          std::vector<PropertyInfo>* out) {
    struct drm_mode_obj_get_properties gp {};
    gp.obj_id = obj_id;
    gp.obj_type = obj_type;
    if (xioctl(fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &gp) != 0) {
        return false;
    }
    if (gp.count_props == 0U) {
        return true;
    }
    std::vector<uint32_t> ids(gp.count_props);
    std::vector<uint64_t> values(gp.count_props);
    gp.props_ptr = reinterpret_cast<uint64_t>(ids.data());
    gp.prop_values_ptr = reinterpret_cast<uint64_t>(values.data());
    if (xioctl(fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &gp) != 0) {
        return false;
    }
    const size_t prop_n = std::min<size_t>(ids.size(), gp.count_props);
    for (size_t i = 0; i < prop_n; ++i) {
        PropertyInfo info;
        info.id = ids[i];
        info.value = values[i];

        struct drm_mode_get_property pr {};
        pr.prop_id = ids[i];
        if (xioctl(fd, DRM_IOCTL_MODE_GETPROPERTY, &pr) != 0) {
            out->push_back(info);
            continue;
        }
        pr.name[sizeof(pr.name) - 1U] = '\0';
        info.name = pr.name;
        info.kind = classifyPropertyKind(pr.flags);
        info.role = classifyProperty(info.name);
        info.immutable = (pr.flags & kPropImmutable) != 0U;
        info.atomic = (pr.flags & (1U << 31U)) != 0U;

        if (pr.count_values > 0U &&
            (info.kind == PropKind::Range || info.kind == PropKind::SignedRange)) {
            std::vector<uint64_t> vals(pr.count_values);
            struct drm_mode_get_property pr2 = pr;
            pr2.values_ptr = reinterpret_cast<uint64_t>(vals.data());
            pr2.enum_blob_ptr = 0U;
            pr2.count_enum_blobs = 0U;
            if (xioctl(fd, DRM_IOCTL_MODE_GETPROPERTY, &pr2) == 0) {
                vals.resize(std::min<size_t>(vals.size(), pr2.count_values));
                info.range = vals;
            }
        } else if (pr.count_enum_blobs > 0U &&
                   (info.kind == PropKind::Enum || info.kind == PropKind::Bitmask)) {
            std::vector<struct drm_mode_property_enum> enums(pr.count_enum_blobs);
            struct drm_mode_get_property pr2 = pr;
            pr2.values_ptr = 0U;
            pr2.count_values = 0U;
            pr2.enum_blob_ptr = reinterpret_cast<uint64_t>(enums.data());
            if (xioctl(fd, DRM_IOCTL_MODE_GETPROPERTY, &pr2) == 0) {
                const size_t enum_n = std::min<size_t>(enums.size(), pr2.count_enum_blobs);
                for (size_t e = 0; e < enum_n; ++e) {
                    enums[e].name[sizeof(enums[e].name) - 1U] = '\0';
                    info.enums.push_back({enums[e].value, enums[e].name});
                }
            }
        }
        out->push_back(info);
    }
    return true;
}

ModeInfo convertMode(const struct drm_mode_modeinfo& m) {
    ModeInfo out;
    out.clock_khz = m.clock;
    out.hdisplay = m.hdisplay;
    out.hsync_start = m.hsync_start;
    out.hsync_end = m.hsync_end;
    out.htotal = m.htotal;
    out.vdisplay = m.vdisplay;
    out.vsync_start = m.vsync_start;
    out.vsync_end = m.vsync_end;
    out.vtotal = m.vtotal;
    out.vscan = m.vscan;
    out.vrefresh_reported = m.vrefresh;
    out.flags = m.flags;
    out.type = m.type;
    char name[33];
    std::memcpy(name, m.name, 32U);
    name[32] = '\0';
    out.name = name;
    return out;
}

bool openAndEnumerate(const std::string& path, bool want_master, Fd* out_fd, ProbeReport* report,
                      std::string* out_error) {
    const int flags = (want_master ? O_RDWR : O_RDONLY) | O_CLOEXEC;
    out_fd->reset(::open(path.c_str(), flags));
    if (!out_fd->valid()) {
        if (out_error) {
            *out_error = "open " + path + ": " + std::strerror(errno);
        }
        return false;
    }
    const int fd = out_fd->get();
    report->device = path;

    bool ver_ok = false;
    report->driver_name = readVersionString(fd, &ver_ok, &report->driver_major,
                                           &report->driver_minor, &report->driver_patch,
                                           &report->driver_desc);
    if (!ver_ok) {
        if (out_error) {
            *out_error = "DRM_IOCTL_VERSION failed";
        }
        return false;
    }

    report->universal_planes = setClientCap(fd, kCapUniversalPlanes, 1U);
    report->atomic = setClientCap(fd, kCapAtomic, 1U);
    report->drm_master = want_master && xioctl(fd, DRM_IOCTL_SET_MASTER, nullptr) == 0;
    if (want_master && !report->drm_master) {
        report->notes.push_back("DRM_IOCTL_SET_MASTER failed, stop surfaceflinger first");
    }

    struct drm_mode_card_res res {};
    if (xioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) != 0) {
        if (out_error) {
            *out_error = "DRM_IOCTL_MODE_GETRESOURCES failed";
        }
        return false;
    }
    std::vector<uint32_t> conn_ids(res.count_connectors);
    std::vector<uint32_t> crtc_ids(res.count_crtcs);
    std::vector<uint32_t> enc_ids(res.count_encoders);
    std::vector<uint32_t> fb_ids(res.count_fbs);
    res.connector_id_ptr = reinterpret_cast<uint64_t>(conn_ids.data());
    res.crtc_id_ptr = reinterpret_cast<uint64_t>(crtc_ids.data());
    res.encoder_id_ptr = reinterpret_cast<uint64_t>(enc_ids.data());
    res.fb_id_ptr = reinterpret_cast<uint64_t>(fb_ids.data());
    if (xioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) != 0) {
        if (out_error) {
            *out_error = "DRM_IOCTL_MODE_GETRESOURCES (2) failed";
        }
        return false;
    }

    const size_t conn_n = std::min<size_t>(conn_ids.size(), res.count_connectors);
    for (size_t i = 0; i < conn_n; ++i) {
        struct drm_mode_get_connector gc {};
        gc.connector_id = conn_ids[i];
        if (xioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &gc) != 0) {
            continue;
        }
        std::vector<struct drm_mode_modeinfo> modes(gc.count_modes);
        std::vector<uint32_t> encs(gc.count_encoders);
        std::vector<uint32_t> prop_ids(gc.count_props);
        std::vector<uint64_t> prop_vals(gc.count_props);
        gc.modes_ptr = reinterpret_cast<uint64_t>(modes.data());
        gc.encoders_ptr = reinterpret_cast<uint64_t>(encs.data());
        gc.props_ptr = reinterpret_cast<uint64_t>(prop_ids.data());
        gc.prop_values_ptr = reinterpret_cast<uint64_t>(prop_vals.data());
        if (xioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &gc) != 0) {
            continue;
        }
        ConnectorInfo info;
        info.id = gc.connector_id;
        info.type = gc.connector_type;
        info.type_id = gc.connector_type_id;
        info.connection = gc.connection;
        info.mm_width = gc.mm_width;
        info.mm_height = gc.mm_height;
        info.encoders.assign(encs.begin(), encs.begin() + std::min<size_t>(encs.size(),
                                                                          gc.count_encoders));
        const size_t mode_n = std::min<size_t>(modes.size(), gc.count_modes);
        for (size_t m = 0; m < mode_n; ++m) {
            info.modes.push_back(convertMode(modes[m]));
        }
        readObjectProperties(fd, info.id, DRM_MODE_OBJECT_CONNECTOR, &info.props);
        report->connectors.push_back(std::move(info));
    }

    const size_t crtc_n = std::min<size_t>(crtc_ids.size(), res.count_crtcs);
    for (size_t i = 0; i < crtc_n; ++i) {
        struct drm_mode_crtc gc {};
        gc.crtc_id = crtc_ids[i];
        if (xioctl(fd, DRM_IOCTL_MODE_GETCRTC, &gc) != 0) {
            continue;
        }
        CrtcInfo info;
        info.id = gc.crtc_id;
        info.index = static_cast<uint32_t>(i);
        info.mode_valid = gc.mode_valid != 0U;
        info.mode = convertMode(gc.mode);
        readObjectProperties(fd, info.id, DRM_MODE_OBJECT_CRTC, &info.props);
        report->crtcs.push_back(std::move(info));
    }

    struct drm_mode_get_plane_res pres {};
    if (xioctl(fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &pres) == 0 && pres.count_planes > 0U) {
        std::vector<uint32_t> plane_ids(pres.count_planes);
        pres.plane_id_ptr = reinterpret_cast<uint64_t>(plane_ids.data());
        if (xioctl(fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &pres) == 0) {
            const size_t plane_n = std::min<size_t>(plane_ids.size(), pres.count_planes);
            for (size_t i = 0; i < plane_n; ++i) {
                struct drm_mode_get_plane gp {};
                gp.plane_id = plane_ids[i];
                if (xioctl(fd, DRM_IOCTL_MODE_GETPLANE, &gp) != 0) {
                    continue;
                }
                std::vector<uint32_t> fmts(gp.count_format_types);
                gp.format_type_ptr = reinterpret_cast<uint64_t>(fmts.data());
                if (xioctl(fd, DRM_IOCTL_MODE_GETPLANE, &gp) != 0) {
                    continue;
                }
                fmts.resize(std::min<size_t>(fmts.size(), gp.count_format_types));
                PlaneInfo info;
                info.id = gp.plane_id;
                info.crtc_id = gp.crtc_id;
                info.fb_id = gp.fb_id;
                info.possible_crtcs = gp.possible_crtcs;
                info.formats = fmts;
                readObjectProperties(fd, info.id, DRM_MODE_OBJECT_PLANE, &info.props);
                info.plane_type =
                    planeTypeFromProperty(findProperty(info.props, PropRole::PlaneType));
                report->planes.push_back(std::move(info));
            }
        }
    }
    return true;
}

bool submitAtomic(int fd, const AtomicRequest& req, uint32_t flags, uint64_t user_data,
                  int32_t* out_err) {
    struct drm_mode_atomic at {};
    at.flags = flags;
    at.count_objs = static_cast<uint32_t>(req.objs.size());
    at.objs_ptr = reinterpret_cast<uint64_t>(req.objs.data());
    at.count_props_ptr = reinterpret_cast<uint64_t>(req.count_props.data());
    at.props_ptr = reinterpret_cast<uint64_t>(req.props.data());
    at.prop_values_ptr = reinterpret_cast<uint64_t>(req.values.data());
    at.user_data = user_data;
    if (xioctl(fd, DRM_IOCTL_MODE_ATOMIC, &at) != 0) {
        *out_err = errno;
        return false;
    }
    *out_err = 0;
    return true;
}

bool setPlaneGeometry(const PlaneInfo& plane, uint32_t fb_id, uint32_t w, uint32_t h,
                      std::vector<AtomicItem>* items) {
    static constexpr const char* kGeometry[] = {"SRC_X",  "SRC_Y",  "SRC_W",  "SRC_H",
                                                "CRTC_X", "CRTC_Y", "CRTC_W", "CRTC_H"};
    const uint64_t values[] = {0ULL,
                               0ULL,
                               static_cast<uint64_t>(w) << 16U,
                               static_cast<uint64_t>(h) << 16U,
                               0ULL,
                               0ULL,
                               static_cast<uint64_t>(w),
                               static_cast<uint64_t>(h)};
    const PropertyInfo* fb = findProperty(plane.props, PropRole::FbId);
    if (fb == nullptr) {
        return false;
    }
    const PropertyInfo* found[8] = {};
    for (size_t i = 0; i < 8U; ++i) {
        found[i] = findPropertyByName(plane.props, kGeometry[i]);
        if (found[i] == nullptr) {
            return false;
        }
    }
    items->push_back({plane.id, fb->id, fb_id});
    for (size_t i = 0; i < 8U; ++i) {
        items->push_back({plane.id, found[i]->id, values[i]});
    }
    return true;
}

uint32_t pickCrtc(const ProbeReport& report) {
    return report.crtcs.empty() ? 0U : report.crtcs.front().id;
}

std::vector<const PlaneInfo*> planesForCrtc(const ProbeReport& report, uint32_t crtc_index) {
    std::vector<const PlaneInfo*> out;
    if (crtc_index >= 32U) {
        return out;
    }
    for (const auto& p : report.planes) {
        if ((p.possible_crtcs & (1U << crtc_index)) != 0U) {
            out.push_back(&p);
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const PlaneInfo* a, const PlaneInfo* b) {
        if (a->plane_type != b->plane_type) {
            return a->plane_type == kPlaneTypePrimary;
        }
        return a->id < b->id;
    });
    return out;
}

}

bool probeSupported() {
    return true;
}

bool probeDevice(const std::string& path, ProbeReport* out_report, std::string* out_error) {
    Fd fd;
    return openAndEnumerate(path, false, &fd, out_report, out_error);
}

bool runAtomicTests(const std::string& path, uint32_t max_planes, ProbeReport* out_report,
                    std::vector<AtomicTestCase>* out_tests, std::string* out_error) {
    Fd fd;
    if (!openAndEnumerate(path, true, &fd, out_report, out_error)) {
        return false;
    }
    if (out_report->connectors.empty() || out_report->crtcs.empty()) {
        if (out_error) {
            *out_error = "no connector or crtc";
        }
        return false;
    }

    const uint32_t crtc_id = pickCrtc(*out_report);
    const auto& crtc = out_report->crtcs.front();
    const auto planes = planesForCrtc(*out_report, crtc.index);
    const auto& connector = out_report->connectors.front();

    const PropertyInfo* crtc_active = findProperty(crtc.props, PropRole::Active);
    const PropertyInfo* crtc_mode_id = findProperty(crtc.props, PropRole::ModeId);
    const PropertyInfo* crtc_out_fence = findProperty(crtc.props, PropRole::OutFencePtr);
    if (crtc_active == nullptr || crtc_mode_id == nullptr) {
        out_tests->push_back({"crtc-standard-properties", false, 0,
                              "ACTIVE or MODE_ID missing, kernel is not standard-KMS ready"});
        return true;
    }
    out_tests->push_back({"crtc-standard-properties", true, 0,
                          std::string("ACTIVE=") + std::to_string(crtc_active->id) + " MODE_ID=" +
                              std::to_string(crtc_mode_id->id) + " OUT_FENCE_PTR=" +
                              (crtc_out_fence != nullptr ? std::to_string(crtc_out_fence->id)
                                                         : std::string("missing"))});

    uint32_t full_w = crtc.mode_valid ? crtc.mode.hdisplay : 0U;
    uint32_t full_h = crtc.mode_valid ? crtc.mode.vdisplay : 0U;
    if ((full_w == 0U || full_h == 0U) && !connector.modes.empty()) {
        full_w = connector.modes.front().hdisplay;
        full_h = connector.modes.front().vdisplay;
    }
    if (full_w == 0U || full_h == 0U) {
        full_w = kCursorFbSide;
        full_h = kCursorFbSide;
    }
    DumbFb full_fb;
    DumbFb cursor_fb;
    const bool have_full = full_fb.create(fd.get(), full_w, full_h);
    const int full_err = have_full ? 0 : errno;
    const bool have_cursor = cursor_fb.create(fd.get(), kCursorFbSide, kCursorFbSide);
    out_tests->push_back({"dumb-framebuffers", have_full, full_err,
                          std::string("linear XR24 ") + std::to_string(full_w) + "x" +
                              std::to_string(full_h) + " fb_id=" +
                              std::to_string(full_fb.fbId()) + " cursor_fb_id=" +
                              (have_cursor ? std::to_string(cursor_fb.fbId())
                                           : std::string("unavailable"))});
    if (!have_full) {
        return true;
    }

    const uint32_t usable = static_cast<uint32_t>(
        std::min<size_t>(planes.size(), std::max<uint32_t>(max_planes, 1U)));
    for (uint32_t n = 1; n <= usable; ++n) {
        std::vector<AtomicItem> items;
        uint32_t scanout = 0U;
        items.push_back({crtc_id, crtc_active->id, 1ULL});
        for (uint32_t i = 0; i < n; ++i) {
            const PlaneInfo* plane = planes[i];
            const PropertyInfo* p_crtc_id = findProperty(plane->props, PropRole::CrtcId);
            const PropertyInfo* p_zpos = findProperty(plane->props, PropRole::Zpos);
            const PropertyInfo* p_alpha = findProperty(plane->props, PropRole::Alpha);
            const PropertyInfo* p_blend = findProperty(plane->props, PropRole::PixelBlendMode);
            if (p_crtc_id == nullptr) {
                continue;
            }
            const bool cursor = plane->plane_type == kPlaneTypeCursor;
            if (cursor && !have_cursor) {
                continue;
            }
            const DumbFb& source = cursor ? cursor_fb : full_fb;
            const uint32_t w = std::min(source.width(), full_w);
            const uint32_t h = std::min(source.height(), full_h);
            if (!setPlaneGeometry(*plane, source.fbId(), w, h, &items)) {
                continue;
            }
            items.push_back({plane->id, p_crtc_id->id, crtc_id});
            if (p_zpos != nullptr && !p_zpos->immutable) {
                items.push_back({plane->id, p_zpos->id, static_cast<uint64_t>(i)});
            }
            if (p_alpha != nullptr) {
                items.push_back({plane->id, p_alpha->id, 0xFFFFULL});
            }
            if (p_blend != nullptr && !p_blend->enums.empty()) {
                items.push_back({plane->id, p_blend->id, p_blend->enums.front().value});
            }
            scanout++;
        }
        const AtomicRequest req = buildAtomicRequest(items);
        int32_t err = 0;
        const bool ok = submitAtomic(fd.get(), req, kAtomicTestOnly | kAtomicAllowModeset, 0ULL,
                                     &err);
        out_tests->push_back({std::string("atomic-test-only-") + std::to_string(n) + "-planes", ok,
                              err, std::string("objs=") + std::to_string(req.objs.size()) +
                                       " props=" + std::to_string(req.props.size()) +
                                       " scanout=" + std::to_string(scanout)});
    }

    if (connector.modes.size() >= 2U) {
        struct drm_mode_create_blob cb {};
        struct drm_mode_modeinfo raw {};
        const ModeInfo& target = connector.modes[1];
        raw.clock = target.clock_khz;
        raw.hdisplay = static_cast<uint16_t>(target.hdisplay);
        raw.hsync_start = static_cast<uint16_t>(target.hsync_start);
        raw.hsync_end = static_cast<uint16_t>(target.hsync_end);
        raw.htotal = static_cast<uint16_t>(target.htotal);
        raw.vdisplay = static_cast<uint16_t>(target.vdisplay);
        raw.vsync_start = static_cast<uint16_t>(target.vsync_start);
        raw.vsync_end = static_cast<uint16_t>(target.vsync_end);
        raw.vtotal = static_cast<uint16_t>(target.vtotal);
        raw.vscan = static_cast<uint16_t>(target.vscan);
        raw.vrefresh = target.vrefresh_reported;
        raw.flags = target.flags;
        raw.type = target.type;
        std::memcpy(raw.name, target.name.c_str(),
                    std::min<size_t>(target.name.size(), sizeof(raw.name) - 1U));
        cb.data = reinterpret_cast<uint64_t>(&raw);
        cb.length = sizeof(raw);
        if (xioctl(fd.get(), DRM_IOCTL_MODE_CREATEPROPBLOB, &cb) == 0) {
            std::vector<AtomicItem> items;
            items.push_back({crtc_id, crtc_active->id, 1ULL});
            items.push_back({crtc_id, crtc_mode_id->id, cb.blob_id});
            const PropertyInfo* c_crtc_id = findProperty(connector.props, PropRole::CrtcId);
            if (c_crtc_id != nullptr) {
                items.push_back({connector.id, c_crtc_id->id, crtc_id});
            }
            const AtomicRequest req = buildAtomicRequest(items);
            int32_t err = 0;
            const bool ok = submitAtomic(fd.get(), req,
                                         kAtomicTestOnly | kAtomicAllowModeset, 0ULL, &err);
            out_tests->push_back({"atomic-test-only-mode-switch", ok, err,
                                  std::to_string(target.hdisplay) + "x" +
                                      std::to_string(target.vdisplay) + "@" +
                                      modeVrefreshText(target) + "Hz"});
            struct drm_mode_destroy_blob db {};
            db.blob_id = cb.blob_id;
            xioctl(fd.get(), DRM_IOCTL_MODE_DESTROYPROPBLOB, &db);
        } else {
            out_tests->push_back({"atomic-test-only-mode-switch", false, errno,
                                  "DRM_IOCTL_MODE_CREATEPROPBLOB failed"});
        }
    } else {
        out_tests->push_back({"atomic-test-only-mode-switch", false, 0,
                              "connector exposes fewer than two modes"});
    }
    return true;
}

bool runPresentTest(const std::string& path, uint32_t frames, ProbeReport* out_report,
                    std::vector<AtomicTestCase>* out_tests, std::string* out_error) {
    Fd fd;
    if (!openAndEnumerate(path, true, &fd, out_report, out_error)) {
        return false;
    }
    if (!out_report->drm_master) {
        if (out_error) {
            *out_error = "DRM master required for --present-test, stop surfaceflinger first";
        }
        return false;
    }
    if (out_report->crtcs.empty()) {
        if (out_error) {
            *out_error = "no crtc";
        }
        return false;
    }
    const auto& crtc = out_report->crtcs.front();
    const PropertyInfo* crtc_active = findProperty(crtc.props, PropRole::Active);
    const PropertyInfo* crtc_out_fence = findProperty(crtc.props, PropRole::OutFencePtr);
    if (crtc_active == nullptr || crtc_out_fence == nullptr) {
        out_tests->push_back({"present-out-fence", false, 0, "ACTIVE or OUT_FENCE_PTR missing"});
        return true;
    }

    const uint32_t n = std::max<uint32_t>(frames, 1U);
    uint32_t signalled = 0U;
    double worst_ms = 0.0;
    int32_t last_err = 0;
    for (uint32_t i = 0; i < n; ++i) {
        int32_t out_fence = -1;
        std::vector<AtomicItem> items;
        items.push_back({crtc.id, crtc_active->id, 1ULL});
        items.push_back({crtc.id, crtc_out_fence->id,
                         static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&out_fence))});
        const AtomicRequest req = buildAtomicRequest(items);
        int32_t err = 0;
        const auto t0 = std::chrono::steady_clock::now();
        if (!submitAtomic(fd.get(), req, kAtomicNonblock, 0ULL, &err)) {
            last_err = err;
            break;
        }
        if (out_fence < 0) {
            last_err = ENODEV;
            break;
        }
        struct pollfd pfd {};
        pfd.fd = out_fence;
        pfd.events = POLLIN;
        int pr = 0;
        do {
            pfd.revents = 0;
            pr = ::poll(&pfd, 1U, 1000);
        } while (pr == -1 && errno == EINTR);
        const auto t1 = std::chrono::steady_clock::now();
        const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        worst_ms = std::max(worst_ms, ms);
        ::close(out_fence);
        if (pr == 1 && (pfd.revents & POLLIN) != 0) {
            signalled++;
        } else {
            last_err = (pr == 0) ? ETIMEDOUT : errno;
            break;
        }
    }
    char detail[128];
    std::snprintf(detail, sizeof(detail), "signalled %u/%u worst %.3f ms", signalled, n, worst_ms);
    out_tests->push_back({"present-out-fence", signalled == n, last_err, detail});
    return true;
}

#endif

}
