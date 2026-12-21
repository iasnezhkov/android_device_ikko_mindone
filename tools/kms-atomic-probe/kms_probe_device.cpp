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

bool runPresentPlanesTest(const std::string&, uint32_t, uint32_t, ProbeReport*,
                          std::vector<AtomicTestCase>*, std::string* out_error) {
    if (out_error) {
        *out_error = "built without Linux DRM UAPI headers";
    }
    return false;
}

bool runModeSwitchPresentTest(const std::string&, uint32_t, ProbeReport*,
                              std::vector<AtomicTestCase>*, std::string* out_error) {
    if (out_error) {
        *out_error = "built without Linux DRM UAPI headers";
    }
    return false;
}

bool runActiveCycleTest(const std::string&, ProbeReport*, std::vector<AtomicTestCase>*,
                        std::string* out_error) {
    if (out_error) {
        *out_error = "built without Linux DRM UAPI headers";
    }
    return false;
}

bool runDmabufPresentTest(const std::string&, uint32_t, ProbeReport*, std::vector<AtomicTestCase>*,
                          std::string* out_error) {
    if (out_error) {
        *out_error = "built without Linux DRM UAPI headers";
    }
    return false;
}

bool runAfbcCheck(const std::string&, ProbeReport*, std::vector<AtomicTestCase>*,
                  std::string* out_error) {
    if (out_error) {
        *out_error = "built without Linux DRM UAPI headers";
    }
    return false;
}

bool runScaleCheck(const std::string&, ProbeReport*, std::vector<AtomicTestCase>*,
                   std::string* out_error) {
    if (out_error) {
        *out_error = "built without Linux DRM UAPI headers";
    }
    return false;
}

bool runCtmCheck(const std::string&, ProbeReport*, std::vector<AtomicTestCase>*,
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

    bool create(int fd, uint32_t width, uint32_t height, uint32_t fourcc = kFormatXrgb8888,
                uint32_t fill_pixel = 0xFF102030U);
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

bool DumbFb::create(int fd, uint32_t width, uint32_t height, uint32_t fourcc, uint32_t fill_pixel) {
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
    struct drm_mode_map_dumb md {};
    md.handle = cd.handle;
    if (xioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &md) == 0 && cd.size > 0U) {
        void* ptr = ::mmap(nullptr, static_cast<size_t>(cd.size), PROT_READ | PROT_WRITE,
                           MAP_SHARED, fd, static_cast<off_t>(md.offset));
        if (ptr != MAP_FAILED) {
            auto* base = static_cast<uint8_t*>(ptr);
            for (uint32_t y = 0; y < height; ++y) {
                auto* row = reinterpret_cast<uint32_t*>(base + static_cast<size_t>(y) * cd.pitch);
                for (uint32_t x = 0; x < width; ++x) {
                    row[x] = fill_pixel;
                }
            }
            ::munmap(ptr, static_cast<size_t>(cd.size));
        }
    }
    struct drm_mode_fb_cmd2 fb {};
    fb.width = width;
    fb.height = height;
    fb.pixel_format = fourcc;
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

bool setPlaneRect(const PlaneInfo& plane, uint32_t fb_id, uint32_t src_w, uint32_t src_h,
                  uint32_t dst_x, uint32_t dst_y, uint32_t dst_w, uint32_t dst_h,
                  std::vector<AtomicItem>* items) {
    static constexpr const char* kGeometry[] = {"SRC_X",  "SRC_Y",  "SRC_W",  "SRC_H",
                                                "CRTC_X", "CRTC_Y", "CRTC_W", "CRTC_H"};
    const uint64_t values[] = {0ULL,
                               0ULL,
                               static_cast<uint64_t>(src_w) << 16U,
                               static_cast<uint64_t>(src_h) << 16U,
                               static_cast<uint64_t>(dst_x),
                               static_cast<uint64_t>(dst_y),
                               static_cast<uint64_t>(dst_w),
                               static_cast<uint64_t>(dst_h)};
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

bool setPlaneGeometry(const PlaneInfo& plane, uint32_t fb_id, uint32_t w, uint32_t h,
                      std::vector<AtomicItem>* items) {
    return setPlaneRect(plane, fb_id, w, h, 0U, 0U, w, h, items);
}

void disablePlane(const PlaneInfo& plane, std::vector<AtomicItem>* items) {
    const PropertyInfo* fb = findProperty(plane.props, PropRole::FbId);
    const PropertyInfo* p_crtc = findProperty(plane.props, PropRole::CrtcId);
    if (fb != nullptr) {
        items->push_back({plane.id, fb->id, 0ULL});
    }
    if (p_crtc != nullptr) {
        items->push_back({plane.id, p_crtc->id, 0ULL});
    }
}

uint32_t createModeBlob(int fd, const ModeInfo& target) {
    struct drm_mode_create_blob cb {};
    struct drm_mode_modeinfo raw {};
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
    if (xioctl(fd, DRM_IOCTL_MODE_CREATEPROPBLOB, &cb) != 0) {
        return 0U;
    }
    return cb.blob_id;
}

void destroyModeBlob(int fd, uint32_t blob_id) {
    if (blob_id == 0U) {
        return;
    }
    struct drm_mode_destroy_blob db {};
    db.blob_id = blob_id;
    xioctl(fd, DRM_IOCTL_MODE_DESTROYPROPBLOB, &db);
}

bool waitFence(int fence_fd, int timeout_ms, double* out_ms, int32_t* out_err) {
    if (fence_fd < 0) {
        *out_err = ENODEV;
        return false;
    }
    struct pollfd pfd {};
    pfd.fd = fence_fd;
    pfd.events = POLLIN;
    const auto t0 = std::chrono::steady_clock::now();
    int pr = 0;
    do {
        pfd.revents = 0;
        pr = ::poll(&pfd, 1U, timeout_ms);
    } while (pr == -1 && errno == EINTR);
    const auto t1 = std::chrono::steady_clock::now();
    if (out_ms) {
        *out_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    }
    ::close(fence_fd);
    if (pr == 1 && (pfd.revents & POLLIN) != 0) {
        *out_err = 0;
        return true;
    }
    *out_err = (pr == 0) ? ETIMEDOUT : errno;
    return false;
}

bool planeSupportsFormat(const PlaneInfo& p, uint32_t fourcc) {
    return std::find(p.formats.begin(), p.formats.end(), fourcc) != p.formats.end();
}

struct DmaHeapAllocRaw {
    uint64_t len;
    uint32_t fd;
    uint32_t fd_flags;
    uint64_t heap_flags;
};

constexpr unsigned long kDmaHeapIocAlloc = _IOWR('H', 0x0, DmaHeapAllocRaw);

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
    const PropertyInfo* crtc_mode_id = findProperty(crtc.props, PropRole::ModeId);
    const PropertyInfo* crtc_out_fence = findProperty(crtc.props, PropRole::OutFencePtr);
    if (crtc_active == nullptr || crtc_out_fence == nullptr) {
        out_tests->push_back({"present-out-fence", false, 0, "ACTIVE or OUT_FENCE_PTR missing"});
        return true;
    }

    uint32_t mode_blob = 0U;
    bool need_modeset = (crtc_active->value == 0ULL);
    if (need_modeset && !out_report->connectors.empty() &&
        !out_report->connectors.front().modes.empty() && crtc_mode_id != nullptr) {
        mode_blob = createModeBlob(fd.get(), out_report->connectors.front().modes.front());
    }

    const uint32_t n = std::max<uint32_t>(frames, 1U);
    uint32_t signalled = 0U;
    double worst_ms = 0.0;
    int32_t last_err = 0;
    for (uint32_t i = 0; i < n; ++i) {
        int32_t out_fence = -1;
        std::vector<AtomicItem> items;
        items.push_back({crtc.id, crtc_active->id, 1ULL});
        uint32_t commit_flags = kAtomicNonblock;
        if (i == 0U && need_modeset) {
            commit_flags = kAtomicAllowModeset;
            if (mode_blob != 0U && crtc_mode_id != nullptr) {
                items.push_back({crtc.id, crtc_mode_id->id, mode_blob});
            }
            if (!out_report->connectors.empty()) {
                const PropertyInfo* c_crtc =
                    findProperty(out_report->connectors.front().props, PropRole::CrtcId);
                if (c_crtc != nullptr) {
                    items.push_back({out_report->connectors.front().id, c_crtc->id, crtc.id});
                }
            }
        }
        items.push_back({crtc.id, crtc_out_fence->id,
                         static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&out_fence))});
        const AtomicRequest req = buildAtomicRequest(items);
        int32_t err = 0;
        if (!submitAtomic(fd.get(), req, commit_flags, 0ULL, &err)) {
            last_err = err;
            break;
        }
        double ms = 0.0;
        if (waitFence(out_fence, 1500, &ms, &err)) {
            worst_ms = std::max(worst_ms, ms);
            signalled++;
        } else {
            last_err = err;
            break;
        }
    }
    destroyModeBlob(fd.get(), mode_blob);
    char detail[128];
    std::snprintf(detail, sizeof(detail), "signalled %u/%u worst %.3f ms", signalled, n, worst_ms);
    out_tests->push_back({"present-out-fence", signalled == n, last_err, detail});
    return true;
}

bool runPresentPlanesTest(const std::string& path, uint32_t max_planes, uint32_t frames,
                          ProbeReport* out_report, std::vector<AtomicTestCase>* out_tests,
                          std::string* out_error) {
    Fd fd;
    if (!openAndEnumerate(path, true, &fd, out_report, out_error)) {
        return false;
    }
    if (!out_report->drm_master) {
        if (out_error) {
            *out_error = "DRM master required for --present-planes, stop surfaceflinger first";
        }
        return false;
    }
    if (out_report->connectors.empty() || out_report->crtcs.empty()) {
        if (out_error) {
            *out_error = "no connector or crtc";
        }
        return false;
    }

    const auto& crtc = out_report->crtcs.front();
    const auto& connector = out_report->connectors.front();
    const auto planes = planesForCrtc(*out_report, crtc.index);
    const PropertyInfo* crtc_active = findProperty(crtc.props, PropRole::Active);
    const PropertyInfo* crtc_mode_id = findProperty(crtc.props, PropRole::ModeId);
    const PropertyInfo* crtc_out_fence = findProperty(crtc.props, PropRole::OutFencePtr);
    const PropertyInfo* conn_crtc = findProperty(connector.props, PropRole::CrtcId);
    if (!crtc_active || !crtc_mode_id || !crtc_out_fence || connector.modes.empty()) {
        out_tests->push_back({"present-planes-init", false, 0, "missing standard KMS properties"});
        return true;
    }

    const ModeInfo& mode0 = connector.modes.front();
    const uint32_t full_w = mode0.hdisplay;
    const uint32_t full_h = mode0.vdisplay;
    const uint32_t sub_w = std::min<uint32_t>(256U, full_w / 2U);
    const uint32_t sub_h = std::min<uint32_t>(256U, full_h / 2U);

    DumbFb primary_fb;
    DumbFb argb_fb;
    DumbFb abgr_fb;
    if (!primary_fb.create(fd.get(), full_w, full_h, kFormatXrgb8888, 0xFF182438U)) {
        out_tests->push_back({"present-planes-fb", false, errno, "primary XR24 create failed"});
        return true;
    }
    const bool have_argb = argb_fb.create(fd.get(), sub_w, sub_h, kFormatArgb8888, 0x8020C040U);
    const bool have_abgr = abgr_fb.create(fd.get(), sub_w, sub_h, kFormatAbgr8888, 0x80C04020U);

    const uint32_t mode_blob = createModeBlob(fd.get(), mode0);
    const uint32_t usable = static_cast<uint32_t>(
        std::min<size_t>(planes.size(), std::max<uint32_t>(max_planes, 1U)));
    const uint32_t n_frames = std::max<uint32_t>(frames, 2U);
    bool first_commit = (crtc_active->value == 0ULL);

    for (uint32_t n = 1U; n <= usable; ++n) {
        uint32_t signalled = 0U;
        double worst_ms = 0.0;
        int32_t last_err = 0;
        for (uint32_t f = 0; f < n_frames; ++f) {
            int32_t out_fence = -1;
            std::vector<AtomicItem> items;
            items.push_back({crtc.id, crtc_active->id, 1ULL});
            items.push_back({crtc.id, crtc_out_fence->id,
                             static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&out_fence))});
            uint32_t flags = kAtomicNonblock;
            if (first_commit) {
                flags = kAtomicAllowModeset;
                if (mode_blob != 0U) {
                    items.push_back({crtc.id, crtc_mode_id->id, mode_blob});
                }
                if (conn_crtc != nullptr) {
                    items.push_back({connector.id, conn_crtc->id, crtc.id});
                }
            }
            for (uint32_t i = 0; i < usable; ++i) {
                const PlaneInfo* plane = planes[i];
                const PropertyInfo* p_crtc = findProperty(plane->props, PropRole::CrtcId);
                if (p_crtc == nullptr) {
                    continue;
                }
                if (i >= n) {
                    disablePlane(*plane, &items);
                    continue;
                }
                const PropertyInfo* p_zpos = findProperty(plane->props, PropRole::Zpos);
                const PropertyInfo* p_alpha = findProperty(plane->props, PropRole::Alpha);
                const PropertyInfo* p_blend = findProperty(plane->props, PropRole::PixelBlendMode);

                if (i == 0U) {
                    setPlaneRect(*plane, primary_fb.fbId(), full_w, full_h, 0U, 0U, full_w, full_h,
                                 &items);
                    items.push_back({plane->id, p_crtc->id, crtc.id});
                    if (p_alpha != nullptr) {
                        items.push_back({plane->id, p_alpha->id, 0xFFFFULL});
                    }
                    if (p_blend != nullptr && !p_blend->enums.empty()) {
                        items.push_back({plane->id, p_blend->id, p_blend->enums.front().value});
                    }
                } else {
                    const bool use_abgr = (i % 2U == 0U) && have_abgr &&
                                          planeSupportsFormat(*plane, kFormatAbgr8888);
                    const bool use_argb = !use_abgr && have_argb &&
                                          planeSupportsFormat(*plane, kFormatArgb8888);
                    const DumbFb& ovl = use_abgr ? abgr_fb : (use_argb ? argb_fb : primary_fb);
                    const bool has_alpha_fb = use_abgr || use_argb;
                    const uint32_t ox = ((i - 1U) * 120U + (f * 8U)) % (full_w - ovl.width() + 1U);
                    const uint32_t oy = ((i - 1U) * 140U) % (full_h - ovl.height() + 1U);
                    setPlaneRect(*plane, ovl.fbId(), ovl.width(), ovl.height(), ox, oy, ovl.width(),
                                 ovl.height(), &items);
                    items.push_back({plane->id, p_crtc->id, crtc.id});
                    bool blend_none = false;
                    if (p_blend != nullptr && !p_blend->enums.empty()) {
                        const auto& e = p_blend->enums[(f + i) % p_blend->enums.size()];
                        blend_none = (e.name == "None");
                        items.push_back({plane->id, p_blend->id, e.value});
                    }
                    if (p_alpha != nullptr) {
                        const uint64_t plane_alpha =
                            (blend_none || !has_alpha_fb) ? 0xFFFFULL : 0x8000ULL;
                        items.push_back({plane->id, p_alpha->id, plane_alpha});
                    }
                }
                if (p_zpos != nullptr && !p_zpos->immutable) {
                    items.push_back({plane->id, p_zpos->id, static_cast<uint64_t>(i)});
                }
            }
            const AtomicRequest req = buildAtomicRequest(items);
            int32_t err = 0;
            if (!submitAtomic(fd.get(), req, flags, 0ULL, &err)) {
                last_err = err;
                break;
            }
            first_commit = false;
            double ms = 0.0;
            if (waitFence(out_fence, 1500, &ms, &err)) {
                worst_ms = std::max(worst_ms, ms);
                signalled++;
            } else {
                last_err = err;
                break;
            }
        }
        char detail[128];
        std::snprintf(detail, sizeof(detail), "signalled %u/%u worst %.3f ms argb=%d abgr=%d",
                      signalled, n_frames, worst_ms, have_argb ? 1 : 0, have_abgr ? 1 : 0);
        out_tests->push_back({std::string("present-planes-") + std::to_string(n),
                              signalled == n_frames, last_err, detail});
    }

    if (usable >= 2U && (have_argb || have_abgr)) {
        const PlaneInfo* ovl_plane = planes[1];
        const PropertyInfo* p_crtc = findProperty(ovl_plane->props, PropRole::CrtcId);
        const PropertyInfo* p_alpha = findProperty(ovl_plane->props, PropRole::Alpha);
        const PropertyInfo* p_blend = findProperty(ovl_plane->props, PropRole::PixelBlendMode);
        uint64_t none_val = 0ULL;
        bool has_none = false;
        if (p_blend != nullptr) {
            for (const auto& e : p_blend->enums) {
                if (e.name == "None") {
                    none_val = e.value;
                    has_none = true;
                    break;
                }
            }
        }
        if (p_crtc != nullptr && p_alpha != nullptr && has_none) {
            const DumbFb& afb = have_argb ? argb_fb : abgr_fb;
            std::vector<AtomicItem> neg_items;
            neg_items.push_back({crtc.id, crtc_active->id, 1ULL});
            setPlaneRect(*planes[0], primary_fb.fbId(), full_w, full_h, 0U, 0U, full_w, full_h,
                         &neg_items);
            const PropertyInfo* p0_crtc = findProperty(planes[0]->props, PropRole::CrtcId);
            if (p0_crtc != nullptr) {
                neg_items.push_back({planes[0]->id, p0_crtc->id, crtc.id});
            }
            setPlaneRect(*ovl_plane, afb.fbId(), afb.width(), afb.height(), 0U, 0U, afb.width(),
                         afb.height(), &neg_items);
            neg_items.push_back({ovl_plane->id, p_crtc->id, crtc.id});
            neg_items.push_back({ovl_plane->id, p_blend->id, none_val});
            neg_items.push_back({ovl_plane->id, p_alpha->id, 0x8000ULL});
            for (uint32_t i = 2U; i < usable; ++i) {
                disablePlane(*planes[i], &neg_items);
            }
            int32_t neg_err = 0;
            const bool accepted =
                submitAtomic(fd.get(), buildAtomicRequest(neg_items), kAtomicTestOnly, 0ULL, &neg_err);
            const bool rejected_einval = (!accepted && neg_err == EINVAL);
            char neg_detail[128];
            std::snprintf(neg_detail, sizeof(neg_detail),
                          "TEST_ONLY (None, alpha_fb, 0x8000) accepted=%d err=%d",
                          accepted ? 1 : 0, neg_err);
            out_tests->push_back({"present-planes-blend-none-alpha-guard", rejected_einval,
                                  rejected_einval ? 0 : neg_err, neg_detail});
        }
    }

    int32_t dis_fence = -1;
    std::vector<AtomicItem> dis_items;
    dis_items.push_back({crtc.id, crtc_active->id, 1ULL});
    dis_items.push_back({crtc.id, crtc_out_fence->id,
                         static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&dis_fence))});
    for (uint32_t i = 0; i < usable; ++i) {
        if (i == 0U) {
            const PropertyInfo* p_crtc = findProperty(planes[0]->props, PropRole::CrtcId);
            setPlaneRect(*planes[0], primary_fb.fbId(), full_w, full_h, 0U, 0U, full_w, full_h,
                         &dis_items);
            if (p_crtc != nullptr) {
                dis_items.push_back({planes[0]->id, p_crtc->id, crtc.id});
            }
        } else {
            disablePlane(*planes[i], &dis_items);
        }
    }
    int32_t dis_err = 0;
    bool dis_ok = submitAtomic(fd.get(), buildAtomicRequest(dis_items), kAtomicNonblock, 0ULL,
                               &dis_err);
    double dis_ms = 0.0;
    if (dis_ok) {
        dis_ok = waitFence(dis_fence, 1500, &dis_ms, &dis_err);
    }
    char dis_detail[96];
    std::snprintf(dis_detail, sizeof(dis_detail), "disable %u->1 latency %.3f ms", usable, dis_ms);
    out_tests->push_back({"present-planes-disable-transition", dis_ok, dis_err, dis_detail});

    destroyModeBlob(fd.get(), mode_blob);
    return true;
}

bool runModeSwitchPresentTest(const std::string& path, uint32_t frames_per_mode,
                              ProbeReport* out_report, std::vector<AtomicTestCase>* out_tests,
                              std::string* out_error) {
    Fd fd;
    if (!openAndEnumerate(path, true, &fd, out_report, out_error)) {
        return false;
    }
    if (!out_report->drm_master) {
        if (out_error) {
            *out_error = "DRM master required for --present-mode-switch, stop surfaceflinger first";
        }
        return false;
    }
    if (out_report->connectors.empty() || out_report->crtcs.empty() ||
        out_report->connectors.front().modes.size() < 2U) {
        out_tests->push_back({"present-mode-switch", false, 0, "fewer than 2 connector modes"});
        return true;
    }

    const auto& crtc = out_report->crtcs.front();
    const auto& connector = out_report->connectors.front();
    const auto planes = planesForCrtc(*out_report, crtc.index);
    const PropertyInfo* crtc_active = findProperty(crtc.props, PropRole::Active);
    const PropertyInfo* crtc_mode_id = findProperty(crtc.props, PropRole::ModeId);
    const PropertyInfo* crtc_out_fence = findProperty(crtc.props, PropRole::OutFencePtr);
    const PropertyInfo* conn_crtc = findProperty(connector.props, PropRole::CrtcId);
    if (!crtc_active || !crtc_mode_id || !crtc_out_fence || planes.empty()) {
        out_tests->push_back({"present-mode-switch", false, 0, "missing standard KMS properties"});
        return true;
    }

    const uint32_t n = std::max<uint32_t>(frames_per_mode, 6U);
    const uint32_t seq_modes[3] = {0U, 1U, 0U};
    for (uint32_t s = 0; s < 3U; ++s) {
        const ModeInfo& m = connector.modes[seq_modes[s]];
        DumbFb fb;
        if (!fb.create(fd.get(), m.hdisplay, m.vdisplay, kFormatXrgb8888,
                       s == 1U ? 0xFF203820U : 0xFF202038U)) {
            out_tests->push_back({"present-mode-switch", false, errno, "dumb fb alloc failed"});
            return true;
        }
        const uint32_t blob = createModeBlob(fd.get(), m);
        uint32_t ok_frames = 0U;
        int32_t last_err = 0;
        std::vector<double> periods_ms;
        auto prev_sig = std::chrono::steady_clock::now();
        bool have_prev = false;

        for (uint32_t f = 0; f < n; ++f) {
            int32_t out_fence = -1;
            std::vector<AtomicItem> items;
            items.push_back({crtc.id, crtc_active->id, 1ULL});
            items.push_back({crtc.id, crtc_out_fence->id,
                             static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&out_fence))});
            uint32_t flags = kAtomicNonblock;
            if (f == 0U) {
                flags = kAtomicAllowModeset;
                items.push_back({crtc.id, crtc_mode_id->id, blob});
                if (conn_crtc != nullptr) {
                    items.push_back({connector.id, conn_crtc->id, crtc.id});
                }
            }
            const PropertyInfo* p_crtc = findProperty(planes[0]->props, PropRole::CrtcId);
            setPlaneRect(*planes[0], fb.fbId(), m.hdisplay, m.vdisplay, 0U, 0U, m.hdisplay,
                         m.vdisplay, &items);
            if (p_crtc != nullptr) {
                items.push_back({planes[0]->id, p_crtc->id, crtc.id});
            }
            int32_t err = 0;
            if (!submitAtomic(fd.get(), buildAtomicRequest(items), flags, 0ULL, &err)) {
                last_err = err;
                break;
            }
            double wait_ms = 0.0;
            if (!waitFence(out_fence, 1500, &wait_ms, &err)) {
                last_err = err;
                break;
            }
            const auto now = std::chrono::steady_clock::now();
            if (have_prev && f >= 2U) {
                periods_ms.push_back(std::chrono::duration<double, std::milli>(now - prev_sig).count());
            }
            prev_sig = now;
            have_prev = true;
            ok_frames++;
        }
        destroyModeBlob(fd.get(), blob);
        double avg_ms = 0.0;
        for (double p : periods_ms) {
            avg_ms += p;
        }
        if (!periods_ms.empty()) {
            avg_ms /= static_cast<double>(periods_ms.size());
        }
        const double eff_hz = avg_ms > 0.1 ? (1000.0 / avg_ms) : 0.0;
        char detail[160];
        std::snprintf(detail, sizeof(detail), "mode=%sHz frames=%u/%u avg_period=%.3fms eff=%.2fHz",
                      modeVrefreshText(m).c_str(), ok_frames, n, avg_ms, eff_hz);
        out_tests->push_back({std::string("present-mode-step-") + std::to_string(s),
                              ok_frames == n, last_err, detail});
    }
    return true;
}

bool runActiveCycleTest(const std::string& path, ProbeReport* out_report,
                        std::vector<AtomicTestCase>* out_tests, std::string* out_error) {
    Fd fd;
    if (!openAndEnumerate(path, true, &fd, out_report, out_error)) {
        return false;
    }
    if (!out_report->drm_master) {
        if (out_error) {
            *out_error = "DRM master required for --present-active-cycle, stop surfaceflinger first";
        }
        return false;
    }
    if (out_report->connectors.empty() || out_report->crtcs.empty() ||
        out_report->connectors.front().modes.empty()) {
        out_tests->push_back({"active-cycle", false, 0, "no connector/crtc/modes"});
        return true;
    }

    const auto& crtc = out_report->crtcs.front();
    const auto& connector = out_report->connectors.front();
    const auto planes = planesForCrtc(*out_report, crtc.index);
    const PropertyInfo* crtc_active = findProperty(crtc.props, PropRole::Active);
    const PropertyInfo* crtc_mode_id = findProperty(crtc.props, PropRole::ModeId);
    const PropertyInfo* crtc_out_fence = findProperty(crtc.props, PropRole::OutFencePtr);
    const PropertyInfo* conn_crtc = findProperty(connector.props, PropRole::CrtcId);
    if (!crtc_active || !crtc_mode_id || !crtc_out_fence || planes.empty()) {
        out_tests->push_back({"active-cycle", false, 0, "missing standard KMS properties"});
        return true;
    }

    const ModeInfo& m = connector.modes.front();
    DumbFb fb;
    if (!fb.create(fd.get(), m.hdisplay, m.vdisplay, kFormatXrgb8888, 0xFF101820U)) {
        out_tests->push_back({"active-cycle", false, errno, "dumb fb alloc failed"});
        return true;
    }
    const uint32_t blob = createModeBlob(fd.get(), m);
    const uint32_t states[4] = {1U, 0U, 1U, 0U};
    for (uint32_t s = 0; s < 4U; ++s) {
        std::vector<AtomicItem> items;
        items.push_back({crtc.id, crtc_active->id, states[s]});
        int32_t out_fence = -1;
        if (states[s] == 1U) {
            items.push_back({crtc.id, crtc_mode_id->id, blob});
            if (conn_crtc != nullptr) {
                items.push_back({connector.id, conn_crtc->id, crtc.id});
            }
            items.push_back({crtc.id, crtc_out_fence->id,
                             static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&out_fence))});
            const PropertyInfo* p_crtc = findProperty(planes[0]->props, PropRole::CrtcId);
            setPlaneRect(*planes[0], fb.fbId(), m.hdisplay, m.vdisplay, 0U, 0U, m.hdisplay,
                         m.vdisplay, &items);
            if (p_crtc != nullptr) {
                items.push_back({planes[0]->id, p_crtc->id, crtc.id});
            }
        }
        int32_t err = 0;
        const auto t0 = std::chrono::steady_clock::now();
        bool ok = submitAtomic(fd.get(), buildAtomicRequest(items), kAtomicAllowModeset, 0ULL, &err);
        double wait_ms = 0.0;
        if (ok && states[s] == 1U && out_fence >= 0) {
            ok = waitFence(out_fence, 2000, &wait_ms, &err);
        } else if (out_fence >= 0) {
            ::close(out_fence);
        }
        const double total_ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        char detail[96];
        std::snprintf(detail, sizeof(detail), "ACTIVE=%u total=%.2fms fence=%.2fms", states[s],
                      total_ms, wait_ms);
        out_tests->push_back({std::string("active-cycle-step-") + std::to_string(s), ok, err,
                              detail});
    }
    destroyModeBlob(fd.get(), blob);
    return true;
}

bool runDmabufPresentTest(const std::string& path, uint32_t frames, ProbeReport* out_report,
                          std::vector<AtomicTestCase>* out_tests, std::string* out_error) {
    Fd fd;
    if (!openAndEnumerate(path, true, &fd, out_report, out_error)) {
        return false;
    }
    if (!out_report->drm_master) {
        if (out_error) {
            *out_error = "DRM master required for --present-dmabuf, stop surfaceflinger first";
        }
        return false;
    }
    if (out_report->connectors.empty() || out_report->crtcs.empty() ||
        out_report->connectors.front().modes.empty()) {
        out_tests->push_back({"present-dmabuf", false, 0, "no connector/crtc/modes"});
        return true;
    }

    const auto& crtc = out_report->crtcs.front();
    const auto& connector = out_report->connectors.front();
    const auto planes = planesForCrtc(*out_report, crtc.index);
    const PropertyInfo* crtc_active = findProperty(crtc.props, PropRole::Active);
    const PropertyInfo* crtc_mode_id = findProperty(crtc.props, PropRole::ModeId);
    const PropertyInfo* crtc_out_fence = findProperty(crtc.props, PropRole::OutFencePtr);
    const PropertyInfo* conn_crtc = findProperty(connector.props, PropRole::CrtcId);
    if (!crtc_active || !crtc_mode_id || !crtc_out_fence || planes.empty()) {
        out_tests->push_back({"present-dmabuf", false, 0, "missing standard KMS properties"});
        return true;
    }

    const ModeInfo& m = connector.modes.front();
    const uint32_t pitch = ((m.hdisplay * 4U) + 63U) & ~63U;
    const uint64_t buf_size =
        ((static_cast<uint64_t>(pitch) * m.vdisplay) + 4095ULL) & ~4095ULL;

    static constexpr const char* kHeaps[] = {"/dev/dma_heap/mtk_mm-uncached",
                                             "/dev/dma_heap/mtk_mm", "/dev/dma_heap/system"};
    Fd heap_fd;
    const char* used_heap = "none";
    for (const char* h : kHeaps) {
        heap_fd.reset(::open(h, O_RDWR | O_CLOEXEC));
        if (heap_fd.valid()) {
            used_heap = h;
            break;
        }
    }
    if (!heap_fd.valid()) {
        out_tests->push_back({"present-dmabuf-alloc", false, errno, "no dma_heap available"});
        return true;
    }

    DmaHeapAllocRaw alloc{};
    alloc.len = buf_size;
    alloc.fd_flags = O_RDWR | O_CLOEXEC;
    if (xioctl(heap_fd.get(), kDmaHeapIocAlloc, &alloc) != 0) {
        out_tests->push_back({"present-dmabuf-alloc", false, errno,
                              std::string("DMA_HEAP_IOCTL_ALLOC failed on ") + used_heap});
        return true;
    }
    Fd dmabuf_fd(static_cast<int>(alloc.fd));

    void* ptr = ::mmap(nullptr, static_cast<size_t>(buf_size), PROT_READ | PROT_WRITE, MAP_SHARED,
                       dmabuf_fd.get(), 0);
    if (ptr != MAP_FAILED) {
        auto* base = static_cast<uint8_t*>(ptr);
        for (uint32_t y = 0; y < m.vdisplay; ++y) {
            auto* row = reinterpret_cast<uint32_t*>(base + static_cast<size_t>(y) * pitch);
            for (uint32_t x = 0; x < m.hdisplay; ++x) {
                row[x] = 0xFF183048U;
            }
        }
        ::munmap(ptr, static_cast<size_t>(buf_size));
    }

    struct drm_prime_handle prime {};
    prime.fd = dmabuf_fd.get();
    if (xioctl(fd.get(), DRM_IOCTL_PRIME_FD_TO_HANDLE, &prime) != 0) {
        out_tests->push_back({"present-dmabuf-prime", false, errno,
                              std::string("PRIME_FD_TO_HANDLE failed on ") + used_heap});
        return true;
    }

    struct drm_mode_fb_cmd2 fb {};
    fb.width = m.hdisplay;
    fb.height = m.vdisplay;
    fb.pixel_format = kFormatXrgb8888;
    fb.handles[0] = prime.handle;
    fb.pitches[0] = pitch;
    if (xioctl(fd.get(), DRM_IOCTL_MODE_ADDFB2, &fb) != 0) {
        struct drm_gem_close gc {};
        gc.handle = prime.handle;
        xioctl(fd.get(), DRM_IOCTL_GEM_CLOSE, &gc);
        out_tests->push_back({"present-dmabuf-addfb2", false, errno,
                              std::string("ADDFB2 failed on ") + used_heap});
        return true;
    }

    const uint32_t mode_blob = createModeBlob(fd.get(), m);
    const uint32_t n = std::max<uint32_t>(frames, 4U);
    uint32_t signalled = 0U;
    double worst_ms = 0.0;
    int32_t last_err = 0;
    bool need_modeset = (crtc_active->value == 0ULL);

    for (uint32_t f = 0; f < n; ++f) {
        int32_t out_fence = -1;
        std::vector<AtomicItem> items;
        items.push_back({crtc.id, crtc_active->id, 1ULL});
        items.push_back({crtc.id, crtc_out_fence->id,
                         static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&out_fence))});
        uint32_t flags = kAtomicNonblock;
        if (f == 0U && need_modeset) {
            flags = kAtomicAllowModeset;
            items.push_back({crtc.id, crtc_mode_id->id, mode_blob});
            if (conn_crtc != nullptr) {
                items.push_back({connector.id, conn_crtc->id, crtc.id});
            }
        }
        const PropertyInfo* p_crtc = findProperty(planes[0]->props, PropRole::CrtcId);
        setPlaneRect(*planes[0], fb.fb_id, m.hdisplay, m.vdisplay, 0U, 0U, m.hdisplay, m.vdisplay,
                     &items);
        if (p_crtc != nullptr) {
            items.push_back({planes[0]->id, p_crtc->id, crtc.id});
        }
        int32_t err = 0;
        if (!submitAtomic(fd.get(), buildAtomicRequest(items), flags, 0ULL, &err)) {
            last_err = err;
            break;
        }
        double ms = 0.0;
        if (waitFence(out_fence, 1500, &ms, &err)) {
            worst_ms = std::max(worst_ms, ms);
            signalled++;
        } else {
            last_err = err;
            break;
        }
    }

    unsigned int rm_id = fb.fb_id;
    xioctl(fd.get(), DRM_IOCTL_MODE_RMFB, &rm_id);
    struct drm_gem_close gc {};
    gc.handle = prime.handle;
    xioctl(fd.get(), DRM_IOCTL_GEM_CLOSE, &gc);
    destroyModeBlob(fd.get(), mode_blob);

    char detail[160];
    std::snprintf(detail, sizeof(detail), "heap=%s fb=%u signalled=%u/%u worst=%.3fms", used_heap,
                  fb.fb_id, signalled, n, worst_ms);
    out_tests->push_back({"present-dmabuf-scanout", signalled == n, last_err, detail});
    return true;
}

namespace {

bool readBlobBytes(int fd, uint32_t blob_id, std::vector<uint8_t>* out) {
    if (blob_id == 0U || out == nullptr) {
        return false;
    }
    struct drm_mode_get_blob gb {};
    gb.blob_id = blob_id;
    if (xioctl(fd, DRM_IOCTL_MODE_GETPROPBLOB, &gb) != 0 || gb.length == 0U) {
        return false;
    }
    out->assign(gb.length, 0U);
    gb.data = reinterpret_cast<uint64_t>(out->data());
    return xioctl(fd, DRM_IOCTL_MODE_GETPROPBLOB, &gb) == 0;
}

uint32_t createRawBlob(int fd, const void* data, uint32_t len) {
    struct drm_mode_create_blob cb {};
    cb.data = reinterpret_cast<uint64_t>(data);
    cb.length = len;
    if (xioctl(fd, DRM_IOCTL_MODE_CREATEPROPBLOB, &cb) != 0) {
        return 0U;
    }
    return cb.blob_id;
}

class SizedDumbBo {
  public:
    SizedDumbBo() = default;
    SizedDumbBo(const SizedDumbBo&) = delete;
    SizedDumbBo& operator=(const SizedDumbBo&) = delete;
    ~SizedDumbBo() { reset(); }

    bool alloc(int fd, uint32_t pitch, uint64_t min_bytes) {
        reset();
        if (fd < 0 || pitch == 0U || (pitch % 4U) != 0U || min_bytes == 0ULL) {
            return false;
        }
        const uint32_t w = pitch / 4U;
        const uint32_t h = static_cast<uint32_t>((min_bytes + pitch - 1ULL) / pitch);
        struct drm_mode_create_dumb cd {};
        cd.width = w;
        cd.height = h;
        cd.bpp = 32U;
        if (xioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd) != 0) {
            return false;
        }
        fd_ = fd;
        handle_ = cd.handle;
        pitch_ = cd.pitch;
        size_ = cd.size;
        return true;
    }

    void reset() {
        if (fd_ >= 0 && handle_ != 0U) {
            struct drm_mode_destroy_dumb dd {};
            dd.handle = handle_;
            xioctl(fd_, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
        }
        fd_ = -1;
        handle_ = 0U;
        pitch_ = 0U;
        size_ = 0ULL;
    }

    uint32_t handle() const { return handle_; }
    uint32_t pitch() const { return pitch_; }
    uint64_t size() const { return size_; }

  private:
    int fd_ = -1;
    uint32_t handle_ = 0U;
    uint32_t pitch_ = 0U;
    uint64_t size_ = 0ULL;
};

bool addModifierFb(int fd, uint32_t handle, uint32_t width, uint32_t height, uint32_t fourcc,
                   uint32_t pitch, uint32_t offset, uint64_t modifier, uint32_t* out_fb_id,
                   int32_t* out_err) {
    struct drm_mode_fb_cmd2 fb {};
    fb.width = width;
    fb.height = height;
    fb.pixel_format = fourcc;
    fb.flags = kModeFbModifiers;
    fb.handles[0] = handle;
    fb.pitches[0] = pitch;
    fb.offsets[0] = offset;
    fb.modifier[0] = modifier;
    if (xioctl(fd, DRM_IOCTL_MODE_ADDFB2, &fb) != 0) {
        if (out_err) {
            *out_err = errno;
        }
        return false;
    }
    if (out_fb_id) {
        *out_fb_id = fb.fb_id;
    }
    if (out_err) {
        *out_err = 0;
    }
    return true;
}

void removeFb(int fd, uint32_t fb_id) {
    if (fb_id != 0U) {
        unsigned int id = fb_id;
        xioctl(fd, DRM_IOCTL_MODE_RMFB, &id);
    }
}

bool setPlaneRectFixed(const PlaneInfo& plane, uint32_t fb_id, uint64_t src_x_16,
                       uint64_t src_y_16, uint64_t src_w_16, uint64_t src_h_16, uint32_t dst_x,
                       uint32_t dst_y, uint32_t dst_w, uint32_t dst_h,
                       std::vector<AtomicItem>* items) {
    static constexpr const char* kGeometry[] = {"SRC_X",  "SRC_Y",  "SRC_W",  "SRC_H",
                                                "CRTC_X", "CRTC_Y", "CRTC_W", "CRTC_H"};
    const uint64_t values[] = {src_x_16,
                               src_y_16,
                               src_w_16,
                               src_h_16,
                               static_cast<uint64_t>(dst_x),
                               static_cast<uint64_t>(dst_y),
                               static_cast<uint64_t>(dst_w),
                               static_cast<uint64_t>(dst_h)};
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

}

bool runAfbcCheck(const std::string& path, ProbeReport* out_report,
                  std::vector<AtomicTestCase>* out_tests, std::string* out_error) {
    Fd fd;
    if (!openAndEnumerate(path, true, &fd, out_report, out_error)) {
        return false;
    }
    if (!out_report->drm_master) {
        if (out_error) {
            *out_error = "DRM master required for --afbc-check, stop surfaceflinger first";
        }
        return false;
    }
    if (out_report->connectors.empty() || out_report->crtcs.empty() ||
        out_report->connectors.front().modes.empty()) {
        out_tests->push_back({"afbc-setup", false, 0, "no connector/crtc/modes"});
        return true;
    }
    const auto& crtc = out_report->crtcs.front();
    const auto& connector = out_report->connectors.front();
    const auto planes = planesForCrtc(*out_report, crtc.index);
    const PropertyInfo* crtc_active = findProperty(crtc.props, PropRole::Active);
    const PropertyInfo* crtc_mode_id = findProperty(crtc.props, PropRole::ModeId);
    const PropertyInfo* conn_crtc = findProperty(connector.props, PropRole::CrtcId);
    if (!crtc_active || !crtc_mode_id || planes.size() < 6U) {
        out_tests->push_back({"afbc-setup", false, 0, "missing CRTC properties or 6 OVL planes"});
        return true;
    }

    static constexpr uint32_t kAllowFormats[] = {kFormatAbgr8888, kFormatXbgr8888, kFormatBgr888,
                                                 kFormatAbgr2101010};
    static constexpr uint32_t kDenyAfbcFormats[] = {kFormatArgb8888, kFormatRgb565, kFormatYuyv};
    uint32_t planes_ok = 0U;
    std::string fmt_fail;
    for (size_t idx = 0; idx < 6U; ++idx) {
        const PropertyInfo* in_fmts = findProperty(planes[idx]->props, PropRole::InFormats);
        std::vector<uint8_t> blob;
        std::vector<FormatModifierPair> pairs;
        if (!in_fmts || !readBlobBytes(fd.get(), static_cast<uint32_t>(in_fmts->value), &blob) ||
            !parseInFormatsBlob(blob.data(), blob.size(), &pairs)) {
            fmt_fail = "plane " + std::to_string(planes[idx]->id) + " IN_FORMATS unreadable";
            break;
        }
        bool ok = true;
        for (uint32_t f : kAllowFormats) {
            if (!hasFormatModifier(pairs, f, kModAfbc32x8YtrSplitSparse)) {
                fmt_fail = "plane " + std::to_string(planes[idx]->id) + " missing AFBC on " +
                           fourccName(f);
                ok = false;
                break;
            }
        }
        if (ok) {
            for (uint32_t f : kDenyAfbcFormats) {
                if (hasFormatModifier(pairs, f, kModAfbc32x8YtrSplitSparse)) {
                    fmt_fail = "plane " + std::to_string(planes[idx]->id) +
                               " wrongly allows AFBC on " + fourccName(f);
                    ok = false;
                    break;
                }
            }
        }
        if (ok && (hasFormatModifier(pairs, kFormatYvyu, kModLinear) ||
                   hasFormatModifier(pairs, kFormatVyuy, kModLinear))) {
            fmt_fail = "plane " + std::to_string(planes[idx]->id) +
                       " still advertises unimplemented YVYU/VYUY";
            ok = false;
        }
        if (!ok) {
            break;
        }
        planes_ok++;
    }
    out_tests->push_back({"afbc-in-formats-allowlist", planes_ok == 6U, 0,
                          planes_ok == 6U ? "6/6 planes expose 0x0800000000000072 on YTR formats only"
                                          : fmt_fail});

    const ModeInfo& m = connector.modes.front();
    const uint32_t mode_blob = createModeBlob(fd.get(), m);
    const auto buildBase = [&](std::vector<AtomicItem>* items) {
        items->push_back({crtc.id, crtc_active->id, 1ULL});
        items->push_back({crtc.id, crtc_mode_id->id, mode_blob});
        if (conn_crtc != nullptr) {
            items->push_back({connector.id, conn_crtc->id, crtc.id});
        }
        for (size_t i = 0; i < planes.size(); ++i) {
            disablePlane(*planes[i], items);
        }
    };

    const uint32_t full_pitch = ((m.hdisplay + 31U) & ~31U) * 4U;
    uint64_t full_bytes = 0ULL;
    const bool full_sz_ok = afbc32x8MinSize(m.hdisplay, m.vdisplay, full_pitch, 4U, &full_bytes);
    SizedDumbBo full_bo;
    if (full_sz_ok && full_bo.alloc(fd.get(), full_pitch, full_bytes)) {
        uint32_t fb_id = 0U;
        int32_t err = 0;
        const bool added = addModifierFb(fd.get(), full_bo.handle(), m.hdisplay, m.vdisplay,
                                         kFormatAbgr8888, full_pitch, 0U,
                                         kModAfbc32x8YtrSplitSparse, &fb_id, &err);
        bool atomic_ok = false;
        if (added) {
            std::vector<AtomicItem> items;
            buildBase(&items);
            const PropertyInfo* p_crtc = findProperty(planes[0]->props, PropRole::CrtcId);
            setPlaneRect(*planes[0], fb_id, m.hdisplay, m.vdisplay, 0U, 0U, m.hdisplay, m.vdisplay,
                         &items);
            if (p_crtc) {
                items.push_back({planes[0]->id, p_crtc->id, crtc.id});
            }
            atomic_ok = submitAtomic(fd.get(), buildAtomicRequest(items),
                                     kAtomicTestOnly | kAtomicAllowModeset, 0ULL, &err);
        }
        out_tests->push_back({"afbc-addfb2-and-atomic-full", added && atomic_ok, err,
                              std::to_string(m.hdisplay) + "x" + std::to_string(m.vdisplay)});

        if (added) {
            const PropertyInfo* p_rot = findProperty(planes[0]->props, PropRole::Rotation);
            if (p_rot != nullptr) {
                std::vector<AtomicItem> items;
                buildBase(&items);
                const PropertyInfo* p_crtc = findProperty(planes[0]->props, PropRole::CrtcId);
                setPlaneRect(*planes[0], fb_id, m.hdisplay, m.vdisplay, 0U, 0U, m.hdisplay,
                             m.vdisplay, &items);
                if (p_crtc) {
                    items.push_back({planes[0]->id, p_crtc->id, crtc.id});
                }
                items.push_back({planes[0]->id, p_rot->id, kRotate180});
                int32_t rot_err = 0;
                const bool accepted = submitAtomic(fd.get(), buildAtomicRequest(items),
                                                   kAtomicTestOnly | kAtomicAllowModeset, 0ULL,
                                                   &rot_err);
                out_tests->push_back({"afbc-reject-rotation", !accepted, rot_err,
                                      accepted ? "unexpectedly accepted rotated AFBC"
                                               : "rejected as expected"});
            }
            removeFb(fd.get(), fb_id);
        }

        uint32_t off_fb = 0U;
        int32_t off_err = 0;
        const bool off_added = addModifierFb(fd.get(), full_bo.handle(), m.hdisplay, m.vdisplay,
                                             kFormatAbgr8888, full_pitch, 1024U,
                                             kModAfbc32x8YtrSplitSparse, &off_fb, &off_err);
        if (off_added) {
            removeFb(fd.get(), off_fb);
        }
        out_tests->push_back({"afbc-reject-nonzero-offset", !off_added, off_err,
                              off_added ? "unexpectedly accepted offset=1024" : "rejected"});

        uint32_t ar_fb = 0U;
        int32_t ar_err = 0;
        const bool ar_added = addModifierFb(fd.get(), full_bo.handle(), m.hdisplay, m.vdisplay,
                                            kFormatArgb8888, full_pitch, 0U,
                                            kModAfbc32x8YtrSplitSparse, &ar_fb, &ar_err);
        bool ar_atomic = false;
        if (ar_added) {
            std::vector<AtomicItem> items;
            buildBase(&items);
            const PropertyInfo* p_crtc = findProperty(planes[0]->props, PropRole::CrtcId);
            setPlaneRect(*planes[0], ar_fb, m.hdisplay, m.vdisplay, 0U, 0U, m.hdisplay, m.vdisplay,
                         &items);
            if (p_crtc) {
                items.push_back({planes[0]->id, p_crtc->id, crtc.id});
            }
            ar_atomic = submitAtomic(fd.get(), buildAtomicRequest(items),
                                     kAtomicTestOnly | kAtomicAllowModeset, 0ULL, &ar_err);
            removeFb(fd.get(), ar_fb);
        }
        out_tests->push_back({"afbc-reject-non-ytr-argb8888", !(ar_added && ar_atomic), ar_err,
                              (ar_added && ar_atomic) ? "unexpectedly accepted ARGB8888 AFBC"
                                                      : "rejected"});

        uint32_t ab30_fb = 0U;
        int32_t ab30_err = 0;
        const bool ab30_added = addModifierFb(fd.get(), full_bo.handle(), m.hdisplay, m.vdisplay,
                                              kFormatAbgr2101010, full_pitch, 0U,
                                              kModAfbc32x8YtrSplitSparse, &ab30_fb, &ab30_err);
        bool ab30_ok = false;
        if (ab30_added) {
            std::vector<AtomicItem> items;
            buildBase(&items);
            const PropertyInfo* p_crtc = findProperty(planes[0]->props, PropRole::CrtcId);
            const PropertyInfo* p_blend = findProperty(planes[0]->props, PropRole::PixelBlendMode);
            const PropertyInfo* p_alpha = findProperty(planes[0]->props, PropRole::Alpha);
            setPlaneRect(*planes[0], ab30_fb, m.hdisplay, m.vdisplay, 0U, 0U, m.hdisplay,
                         m.vdisplay, &items);
            if (p_crtc) {
                items.push_back({planes[0]->id, p_crtc->id, crtc.id});
            }
            if (p_alpha) {
                items.push_back({planes[0]->id, p_alpha->id, 0xFFFFULL});
            }
            if (p_blend) {
                for (const auto& e : p_blend->enums) {
                    if (e.name == "None") {
                        items.push_back({planes[0]->id, p_blend->id, e.value});
                        break;
                    }
                }
            }
            ab30_ok = submitAtomic(fd.get(), buildAtomicRequest(items),
                                   kAtomicTestOnly | kAtomicAllowModeset, 0ULL, &ab30_err);
            removeFb(fd.get(), ab30_fb);
        }
        out_tests->push_back({"afbc-abgr2101010-pixel-none", ab30_added && ab30_ok, ab30_err,
                              (ab30_added && ab30_ok) ? "AB30 AFBC opaque blend accepted"
                                                      : "rejected"});
    } else {
        out_tests->push_back({"afbc-addfb2-and-atomic-full", false, errno, "dumb BO alloc failed"});
    }

    const uint32_t odd_w = 320U;
    const uint32_t odd_h = 104U;
    const uint32_t odd_pitch = odd_w * 4U;
    uint64_t odd_bytes = 0ULL;
    const bool odd_sz_ok = afbc32x8MinSize(odd_w, odd_h, odd_pitch, 4U, &odd_bytes);
    SizedDumbBo odd_bo;
    if (odd_sz_ok && odd_bo.alloc(fd.get(), odd_pitch, odd_bytes)) {
        uint32_t fb_id = 0U;
        int32_t err = 0;
        const bool added = addModifierFb(fd.get(), odd_bo.handle(), odd_w, odd_h, kFormatAbgr8888,
                                         odd_pitch, 0U, kModAfbc32x8YtrSplitSparse, &fb_id, &err);
        bool atomic_ok = false;
        if (added) {
            std::vector<AtomicItem> items;
            buildBase(&items);
            const PropertyInfo* p_crtc = findProperty(planes[0]->props, PropRole::CrtcId);
            setPlaneRectFixed(*planes[0], fb_id, 0ULL, 4ULL << 16U,
                              static_cast<uint64_t>(odd_w) << 16U,
                              static_cast<uint64_t>(odd_h - 4U) << 16U, 0U, 0U, odd_w, odd_h - 4U,
                              &items);
            if (p_crtc) {
                items.push_back({planes[0]->id, p_crtc->id, crtc.id});
            }
            atomic_ok = submitAtomic(fd.get(), buildAtomicRequest(items),
                                     kAtomicTestOnly | kAtomicAllowModeset, 0ULL, &err);
            removeFb(fd.get(), fb_id);
        }
        out_tests->push_back({"afbc-odd-tile-pair-320x104-crop-y4", added && atomic_ok, err,
                              "vpitch=ALIGN(104,16)=112"});
    } else {
        out_tests->push_back({"afbc-odd-tile-pair-320x104-crop-y4", false, errno, "alloc failed"});
    }

    SizedDumbBo small_bo;
    if (small_bo.alloc(fd.get(), odd_pitch, static_cast<uint64_t>(odd_pitch) * 32U)) {
        uint32_t fb_id = 0U;
        int32_t err = 0;
        const bool added = addModifierFb(fd.get(), small_bo.handle(), odd_w, odd_h, kFormatAbgr8888,
                                         odd_pitch, 0U, kModAfbc32x8YtrSplitSparse, &fb_id, &err);
        if (added) {
            removeFb(fd.get(), fb_id);
        }
        out_tests->push_back({"afbc-reject-undersized-bo", !added, err,
                              added ? "accepted undersized BO for AFBC" : "rejected"});
    }

    destroyModeBlob(fd.get(), mode_blob);
    return true;
}

bool runScaleCheck(const std::string& path, ProbeReport* out_report,
                   std::vector<AtomicTestCase>* out_tests, std::string* out_error) {
    Fd fd;
    if (!openAndEnumerate(path, true, &fd, out_report, out_error)) {
        return false;
    }
    if (!out_report->drm_master) {
        if (out_error) {
            *out_error = "DRM master required for --scale-check, stop surfaceflinger first";
        }
        return false;
    }
    if (out_report->connectors.empty() || out_report->crtcs.empty() ||
        out_report->connectors.front().modes.empty()) {
        out_tests->push_back({"scale-setup", false, 0, "no connector/crtc/modes"});
        return true;
    }
    const auto& crtc = out_report->crtcs.front();
    const auto& connector = out_report->connectors.front();
    const auto planes = planesForCrtc(*out_report, crtc.index);
    const PropertyInfo* crtc_active = findProperty(crtc.props, PropRole::Active);
    const PropertyInfo* crtc_mode_id = findProperty(crtc.props, PropRole::ModeId);
    const PropertyInfo* conn_crtc = findProperty(connector.props, PropRole::CrtcId);
    if (!crtc_active || !crtc_mode_id || planes.size() < 6U) {
        out_tests->push_back({"scale-setup", false, 0, "missing CRTC properties or 6 OVL planes"});
        return true;
    }

    const ModeInfo& m = connector.modes.front();
    const uint32_t half_w = std::max<uint32_t>(m.hdisplay / 2U, 64U);
    const uint32_t half_h = std::max<uint32_t>(m.vdisplay / 2U, 64U);
    DumbFb fb_half, fb_full, fb_tiny, fb_ovl;
    if (!fb_half.create(fd.get(), half_w, half_h) ||
        !fb_full.create(fd.get(), m.hdisplay, m.vdisplay) ||
        !fb_tiny.create(fd.get(), 4U, 4U) ||
        !fb_ovl.create(fd.get(), 128U, 128U)) {
        out_tests->push_back({"scale-setup", false, errno, "dumb fb alloc failed"});
        return true;
    }
    const uint32_t mode_blob = createModeBlob(fd.get(), m);
    const auto buildBase = [&](std::vector<AtomicItem>* items) {
        items->push_back({crtc.id, crtc_active->id, 1ULL});
        items->push_back({crtc.id, crtc_mode_id->id, mode_blob});
        if (conn_crtc != nullptr) {
            items->push_back({connector.id, conn_crtc->id, crtc.id});
        }
        for (size_t i = 0; i < planes.size(); ++i) {
            disablePlane(*planes[i], items);
        }
    };
    const auto attachPlane = [&](size_t idx, uint32_t fb_id, uint64_t sx, uint64_t sy, uint64_t sw,
                                 uint64_t sh, uint32_t dx, uint32_t dy, uint32_t dw, uint32_t dh,
                                 std::vector<AtomicItem>* items) {
        const PropertyInfo* p_crtc = findProperty(planes[idx]->props, PropRole::CrtcId);
        setPlaneRectFixed(*planes[idx], fb_id, sx, sy, sw, sh, dx, dy, dw, dh, items);
        if (p_crtc) {
            items->push_back({planes[idx]->id, p_crtc->id, crtc.id});
        }
    };

    {
        std::vector<AtomicItem> items;
        buildBase(&items);
        attachPlane(0U, fb_half.fbId(), 0ULL, 0ULL, static_cast<uint64_t>(half_w) << 16U,
                    static_cast<uint64_t>(half_h) << 16U, 0U, 0U, m.hdisplay, m.vdisplay, &items);
        int32_t err = 0;
        const bool ok = submitAtomic(fd.get(), buildAtomicRequest(items),
                                     kAtomicTestOnly | kAtomicAllowModeset, 0ULL, &err);
        out_tests->push_back({"scale-plane0-2x-upscale", ok, err,
                              std::to_string(half_w) + "x" + std::to_string(half_h) + "->" +
                                  std::to_string(m.hdisplay) + "x" + std::to_string(m.vdisplay)});
    }
    {
        std::vector<AtomicItem> items;
        buildBase(&items);
        attachPlane(0U, fb_half.fbId(), 0ULL, 0ULL, static_cast<uint64_t>(half_w) << 16U,
                    static_cast<uint64_t>(half_h) << 16U, 0U, 0U, m.hdisplay, m.vdisplay, &items);
        for (size_t i = 1U; i < 5U; ++i) {
            attachPlane(i, fb_ovl.fbId(), 0ULL, 0ULL, 128ULL << 16U, 128ULL << 16U,
                        static_cast<uint32_t>(i * 64U), 0U, 128U, 128U, &items);
        }
        int32_t err = 0;
        const bool ok = submitAtomic(fd.get(), buildAtomicRequest(items),
                                     kAtomicTestOnly | kAtomicAllowModeset, 0ULL, &err);
        out_tests->push_back({"scale-mixed-5-windows", ok, err, "plane0 scaled + planes 1..4 1:1"});
    }
    {
        std::vector<AtomicItem> items;
        buildBase(&items);
        attachPlane(0U, fb_half.fbId(), 0ULL, 0ULL, static_cast<uint64_t>(half_w) << 16U,
                    static_cast<uint64_t>(half_h) << 16U, 0U, 0U, m.hdisplay, m.vdisplay, &items);
        for (size_t i = 1U; i < 6U; ++i) {
            attachPlane(i, fb_ovl.fbId(), 0ULL, 0ULL, 128ULL << 16U, 128ULL << 16U,
                        static_cast<uint32_t>(i * 64U), 0U, 128U, 128U, &items);
        }
        int32_t err = 0;
        const bool accepted = submitAtomic(fd.get(), buildAtomicRequest(items),
                                           kAtomicTestOnly | kAtomicAllowModeset, 0ULL, &err);
        out_tests->push_back({"scale-reject-6th-window", !accepted, err,
                              accepted ? "unexpectedly accepted 6 windows with ONE_SCALING"
                                       : "rejected"});
    }
    {
        std::vector<AtomicItem> items;
        buildBase(&items);
        attachPlane(0U, fb_full.fbId(), 0ULL, 0ULL, static_cast<uint64_t>(m.hdisplay) << 16U,
                    static_cast<uint64_t>(m.vdisplay) << 16U, 0U, 0U, half_w, half_h, &items);
        int32_t err = 0;
        const bool accepted = submitAtomic(fd.get(), buildAtomicRequest(items),
                                           kAtomicTestOnly | kAtomicAllowModeset, 0ULL, &err);
        out_tests->push_back({"scale-reject-downscale", !accepted, err,
                              accepted ? "unexpectedly accepted downscale" : "rejected"});
    }
    {
        std::vector<AtomicItem> items;
        buildBase(&items);
        attachPlane(1U, fb_half.fbId(), 0ULL, 0ULL, static_cast<uint64_t>(half_w) << 16U,
                    static_cast<uint64_t>(half_h) << 16U, 0U, 0U, m.hdisplay, m.vdisplay, &items);
        int32_t err = 0;
        const bool accepted = submitAtomic(fd.get(), buildAtomicRequest(items),
                                           kAtomicTestOnly | kAtomicAllowModeset, 0ULL, &err);
        out_tests->push_back({"scale-reject-plane1-upscale", !accepted, err,
                              accepted ? "unexpectedly accepted scale on plane 1" : "rejected"});
    }
    {
        std::vector<AtomicItem> items;
        buildBase(&items);
        attachPlane(0U, fb_half.fbId(), 0x8000ULL, 0ULL,
                    static_cast<uint64_t>(half_w - 1U) << 16U,
                    static_cast<uint64_t>(half_h) << 16U, 0U, 0U, m.hdisplay, m.vdisplay, &items);
        int32_t err = 0;
        const bool accepted = submitAtomic(fd.get(), buildAtomicRequest(items),
                                           kAtomicTestOnly | kAtomicAllowModeset, 0ULL, &err);
        out_tests->push_back({"scale-reject-fractional-src", !accepted, err,
                              accepted ? "unexpectedly accepted fractional src" : "rejected"});
    }
    {
        std::vector<AtomicItem> items;
        buildBase(&items);
        attachPlane(0U, fb_tiny.fbId(), 0ULL, 0ULL, 4ULL << 16U, 4ULL << 16U, 0U, 0U, 16U, 16U,
                    &items);
        int32_t err = 0;
        const bool accepted = submitAtomic(fd.get(), buildAtomicRequest(items),
                                           kAtomicTestOnly | kAtomicAllowModeset, 0ULL, &err);
        out_tests->push_back({"scale-reject-sub-5px-src", !accepted, err,
                              accepted ? "unexpectedly accepted 4x4 RSZ input" : "rejected"});
    }
    {
        std::vector<AtomicItem> items;
        buildBase(&items);
        attachPlane(0U, fb_ovl.fbId(), 0ULL, 0ULL, 128ULL << 16U, 128ULL << 16U, 0U, 0U, 640U, 640U,
                    &items);
        int32_t err = 0;
        const bool accepted = submitAtomic(fd.get(), buildAtomicRequest(items),
                                           kAtomicTestOnly | kAtomicAllowModeset, 0ULL, &err);
        out_tests->push_back({"scale-reject-over-4x", !accepted, err,
                              accepted ? "unexpectedly accepted 5x upscale" : "rejected"});
    }
    if (m.hdisplay > 1200U) {
        const uint32_t wide_w = 1204U;
        DumbFb fb_wide;
        if (fb_wide.create(fd.get(), wide_w, half_h)) {
            std::vector<AtomicItem> items;
            buildBase(&items);
            attachPlane(0U, fb_wide.fbId(), 0ULL, 0ULL, static_cast<uint64_t>(wide_w) << 16U,
                        static_cast<uint64_t>(half_h) << 16U, 0U, 0U, m.hdisplay, m.vdisplay,
                        &items);
            int32_t err = 0;
            const bool accepted = submitAtomic(fd.get(), buildAtomicRequest(items),
                                               kAtomicTestOnly | kAtomicAllowModeset, 0ULL, &err);
            out_tests->push_back({"scale-reject-over-tile-width", !accepted, err,
                                  accepted ? "unexpectedly accepted src_w=1204 > 1200"
                                           : "rejected"});
        }
    }

    destroyModeBlob(fd.get(), mode_blob);
    return true;
}

bool runCtmCheck(const std::string& path, ProbeReport* out_report,
                 std::vector<AtomicTestCase>* out_tests, std::string* out_error) {
    Fd fd;
    if (!openAndEnumerate(path, true, &fd, out_report, out_error)) {
        return false;
    }
    if (!out_report->drm_master) {
        if (out_error) {
            *out_error = "DRM master required for --ctm-check, stop surfaceflinger first";
        }
        return false;
    }
    if (out_report->connectors.empty() || out_report->crtcs.empty() ||
        out_report->connectors.front().modes.empty()) {
        out_tests->push_back({"ctm-setup", false, 0, "no connector/crtc/modes"});
        return true;
    }
    const auto& crtc = out_report->crtcs.front();
    const auto& connector = out_report->connectors.front();
    const auto planes = planesForCrtc(*out_report, crtc.index);
    const PropertyInfo* crtc_active = findProperty(crtc.props, PropRole::Active);
    const PropertyInfo* crtc_mode_id = findProperty(crtc.props, PropRole::ModeId);
    const PropertyInfo* crtc_ctm = findProperty(crtc.props, PropRole::Ctm);
    const PropertyInfo* crtc_gamma = findProperty(crtc.props, PropRole::GammaLut);
    const PropertyInfo* conn_crtc = findProperty(connector.props, PropRole::CrtcId);
    if (!crtc_active || !crtc_mode_id || planes.empty()) {
        out_tests->push_back({"ctm-setup", false, 0, "missing CRTC properties or planes"});
        return true;
    }

    out_tests->push_back({"ctm-property-present", crtc_ctm != nullptr, 0,
                          crtc_ctm ? "CTM prop id=" + std::to_string(crtc_ctm->id) : "missing"});
    out_tests->push_back({"ctm-no-gamma-lut", crtc_gamma == nullptr, 0,
                          crtc_gamma ? "unexpected GAMMA_LUT exposed on MT6789" : "absent"});

    const PropertyInfo* p_enc = findProperty(planes[0]->props, PropRole::ColorEncoding);
    const PropertyInfo* p_rng = findProperty(planes[0]->props, PropRole::ColorRange);
    const PropertyInfo* p_rot = findProperty(planes[0]->props, PropRole::Rotation);
    out_tests->push_back({"plane-color-properties", p_enc != nullptr && p_rng != nullptr, 0,
                          (p_enc && p_rng) ? "COLOR_ENCODING + COLOR_RANGE present" : "missing"});
    out_tests->push_back({"plane-rotation-property", p_rot != nullptr, 0,
                          p_rot ? "rotation prop id=" + std::to_string(p_rot->id) : "missing"});

    const ModeInfo& m = connector.modes.front();
    DumbFb fb;
    if (!fb.create(fd.get(), m.hdisplay, m.vdisplay)) {
        out_tests->push_back({"ctm-fb-alloc", false, errno, "dumb fb alloc failed"});
        return true;
    }
    const uint32_t mode_blob = createModeBlob(fd.get(), m);
    const auto runWithCtm = [&](const char* name, const double mat[9]) {
        if (crtc_ctm == nullptr) {
            out_tests->push_back({name, false, ENOENT, "CTM property missing"});
            return;
        }
        const ColorCtmRaw raw = encodeCtmS31_32(mat);
        const uint32_t blob = createRawBlob(fd.get(), &raw, sizeof(raw));
        if (blob == 0U) {
            out_tests->push_back({name, false, errno, "CREATEPROPBLOB failed"});
            return;
        }
        std::vector<AtomicItem> items;
        items.push_back({crtc.id, crtc_active->id, 1ULL});
        items.push_back({crtc.id, crtc_mode_id->id, mode_blob});
        items.push_back({crtc.id, crtc_ctm->id, blob});
        if (conn_crtc != nullptr) {
            items.push_back({connector.id, conn_crtc->id, crtc.id});
        }
        for (size_t i = 0; i < planes.size(); ++i) {
            disablePlane(*planes[i], &items);
        }
        const PropertyInfo* p_crtc = findProperty(planes[0]->props, PropRole::CrtcId);
        setPlaneRect(*planes[0], fb.fbId(), m.hdisplay, m.vdisplay, 0U, 0U, m.hdisplay, m.vdisplay,
                     &items);
        if (p_crtc) {
            items.push_back({planes[0]->id, p_crtc->id, crtc.id});
        }
        int32_t err = 0;
        const bool ok = submitAtomic(fd.get(), buildAtomicRequest(items),
                                     kAtomicTestOnly | kAtomicAllowModeset, 0ULL, &err);
        destroyModeBlob(fd.get(), blob);
        out_tests->push_back({name, ok, err, ok ? "ATOMIC_TEST_ONLY ok" : "rejected"});
    };

    static constexpr double kNightLight[9] = {1.0, 0.0, 0.0, 0.0, 0.85, 0.0, 0.0, 0.0, 0.65};
    static constexpr double kGrayscale[9] = {0.299, 0.587, 0.114, 0.299, 0.587, 0.114,
                                             0.299, 0.587, 0.114};
    static constexpr double kIdentity[9] = {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0};
    runWithCtm("ctm-night-light-test-only", kNightLight);
    runWithCtm("ctm-grayscale-test-only", kGrayscale);
    runWithCtm("ctm-identity-test-only", kIdentity);

    if (p_rot != nullptr) {
        for (const auto& tc :
             std::vector<std::pair<const char*, uint64_t>>{{"plane-rotation-180", kRotate180},
                                                           {"plane-rotation-reflect-x", kReflectX}}) {
            std::vector<AtomicItem> items;
            items.push_back({crtc.id, crtc_active->id, 1ULL});
            items.push_back({crtc.id, crtc_mode_id->id, mode_blob});
            if (conn_crtc != nullptr) {
                items.push_back({connector.id, conn_crtc->id, crtc.id});
            }
            for (size_t i = 0; i < planes.size(); ++i) {
                disablePlane(*planes[i], &items);
            }
            const PropertyInfo* p_crtc = findProperty(planes[0]->props, PropRole::CrtcId);
            setPlaneRect(*planes[0], fb.fbId(), m.hdisplay, m.vdisplay, 0U, 0U, m.hdisplay,
                         m.vdisplay, &items);
            if (p_crtc) {
                items.push_back({planes[0]->id, p_crtc->id, crtc.id});
            }
            items.push_back({planes[0]->id, p_rot->id, tc.second});
            int32_t err = 0;
            const bool ok = submitAtomic(fd.get(), buildAtomicRequest(items),
                                         kAtomicTestOnly | kAtomicAllowModeset, 0ULL, &err);
            out_tests->push_back({tc.first, ok, err, ok ? "ATOMIC_TEST_ONLY ok" : "rejected"});
        }
    }

    destroyModeBlob(fd.get(), mode_blob);
    return true;
}

#endif

}
