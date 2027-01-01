#!/usr/bin/env -S PYTHONPATH=../../../tools/extract-utils python3
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
import json
import os
import re
import shutil
import tempfile
import zipfile
from hashlib import sha1, sha256
from pathlib import Path

from extract_utils.file import File, FileArgs, FileList
from extract_utils.module import ProprietaryFile

from audio_param_tuning import (
    tune_speech_audio_param,
    tune_speech_vol_audio_param,
)
from camera_4cell_threshold_fixup import raise_4cell_iso_threshold
from camera_af_assist_fixup import clamp_dual_pd_block_bounds
from camera_lenslist_fixup import name_imx766_in_sub_lens_list
from camera_metastore_fixup import fix_imx766_stream_table
from camera_pdbuf_fixup import enable_imx766_sub_pdaf_buf
from camera_video_aspect_fixup import fix_4cell_video_aspect_selection
from halsensor_poweron_fixup import drop_poweron_sleep
from vcodec_needed_fixup import (
    remove_vcodec_utility_bwc_needed,
    remove_vpud_ion_mtk_needed,
)
from volte_ua_fixup import disable_t311_expired_release_call
from wifi_suspend_action_fixup import filter_suspend_foreign_action_frames

from extract_utils.fixups_blob import (
    BlobFixupCtx,
    blob_fixup,
    blob_fixups_user_type,
)
from extract_utils.fixups_lib import (
    lib_fixups,
    lib_fixups_user_type,
)
from extract_utils.main import (
    ExtractUtils,
    ExtractUtilsModule,
)

namespace_imports = [
    'device/ikko/mindone',
    'hardware/mediatek',
    'hardware/mediatek/libmtkperf_client',
]


lib_fixups: lib_fixups_user_type = {
    **lib_fixups,
}

def fixup_speech_audio_param(ctx, file, file_path, *args, **kwargs):
    """Switch on the handset uplink DRC in the device's own speech tables."""
    tune_speech_audio_param(file_path)


def fixup_camera_metastore(ctx, file, file_path, *args, **kwargs):
    fix_imx766_stream_table(file_path)


def fixup_halsensor_poweron(ctx, file, file_path, *args, **kwargs):
    drop_poweron_sleep(file_path)


def fixup_wifi_suspend_action_filter(ctx, file, file_path, *args, **kwargs):
    filter_suspend_foreign_action_frames(file_path)


def fixup_volte_ua_t311_release(ctx, file, file_path, *args, **kwargs):
    disable_t311_expired_release_call(file_path)


def fixup_vcodec_utility_remove_bwc(ctx, file, file_path, *args, **kwargs):
    remove_vcodec_utility_bwc_needed(file_path)


def fixup_vpud_remove_ion_mtk(ctx, file, file_path, *args, **kwargs):
    remove_vpud_ion_mtk_needed(file_path)


def fixup_camera_lenslist(ctx, file, file_path, *args, **kwargs):
    name_imx766_in_sub_lens_list(file_path)


def fixup_camera_pdbuf(ctx, file, file_path, *args, **kwargs):
    enable_imx766_sub_pdaf_buf(file_path)


def fixup_camera_4cell_threshold(ctx, file, file_path, *args, **kwargs):
    raise_4cell_iso_threshold(file_path)


def fixup_camera_af_assist(ctx, file, file_path, *args, **kwargs):
    clamp_dual_pd_block_bounds(file_path)


def fixup_camera_video_aspect(ctx, file, file_path, *args, **kwargs):
    fix_4cell_video_aspect_selection(file_path)


def fixup_speech_vol_audio_param(ctx, file, file_path, *args, **kwargs):
    """Back off the handset uplink gain in the device's own volume tables."""
    tune_speech_vol_audio_param(file_path)


def _ims_apk_already_patched(file_path):
    markers = (
        b'Lcom/mediatek/ims/ImsReceiverCompat;',
        b'Lcom/android/internal/telephony/metrics/TelephonyMetrics;',
        b'containsPackage',
        b'802.11n',
    )
    with zipfile.ZipFile(file_path, 'r') as archive:
        dex_bytes = b''.join(
            archive.read(name)
            for name in archive.namelist()
            if name.startswith('classes') and name.endswith('.dex')
        )
    return all(marker in dex_bytes for marker in markers)


def fixup_ims_service_apk(ctx, file, file_path, *args, **kwargs):
    if _ims_apk_already_patched(file_path):
        return
    (
        blob_fixup()
        .apktool_unpack('ims-patches')
        .patch_dir('ims-patches')
        .patch_dir('ims-a17-patches/ImsService')
        .apktool_pack()
        .stripzip()
        .run(ctx, file, file_path)
    )


def fixup_volte_imcb_verno(ctx, file, file_path, *args, **kwargs):
    data = bytearray(Path(file_path).read_bytes())
    patches = (
        (0x3b4dc, bytes.fromhex('3f3d0271'), bytes.fromhex('3f2d0271')),
        (0x58370, bytes.fromhex('e8118052'), bytes.fromhex('68118052')),
        (0x08448, bytes.fromhex('ec118052'), bytes.fromhex('6c118052')),
        (0x08808, bytes.fromhex('ea118052'), bytes.fromhex('6a118052')),
        (0x3b53c, bytes.fromhex('e4118052'), bytes.fromhex('64118052')),
    )
    for offset, expected, replacement in patches:
        actual = bytes(data[offset:offset + 4])
        if actual != expected:
            raise ValueError(f'volte_imcb mismatch at {hex(offset)}: {actual.hex()}')
        data[offset:offset + 4] = replacement
    Path(file_path).write_bytes(data)


def fixup_hwc_disable_mdp_compress(ctx, file, file_path, *args, **kwargs):
    data = bytearray(Path(file_path).read_bytes())
    offset = 0x182940
    expected = bytes.fromhex('686e00396a62007968ca0039')
    replacement = bytes.fromhex('686e00397f62007968ca0039')
    count = data.count(expected)
    if count != 1:
        raise ValueError(f'hwcomposer.mtk_common.so unexpected pattern count: {count}')
    actual = bytes(data[offset:offset + len(expected)])
    if actual != expected:
        raise ValueError(f'hwcomposer.mtk_common.so mismatch at {hex(offset)}: {actual.hex()}')
    data[offset:offset + len(replacement)] = replacement
    Path(file_path).write_bytes(data)


def fixup_hwc_reject_untagged_ycbcr_420_888(ctx, file, file_path, *args, **kwargs):
    data = bytearray(Path(file_path).read_bytes())
    offset = 0x118244
    expected_v0 = bytes.fromhex(
        '28d18a522846a672df00086be1070054'
        '48134bb9081942d31f450071c2040054'
        'e91d9c522900a0722925c81a49040036'
    )
    expected_v1 = bytes.fromhex(
        '28d18a522846a672df00086be1070054'
        '48134bb9081942d31f450071c2040054'
        'c91d9c522900a0722925c81a49040036'
    )
    replacement = bytes.fromhex(
        '28cb8a522846a672df00086be1070054'
        '48134bb9081942d31f450071c2040054'
        'c91d9c522900a0722925c81a490b0036'
    )
    actual = bytes(data[offset:offset + len(replacement)])
    if actual == replacement:
        return
    if actual == expected_v0:
        matched = expected_v0
    elif actual == expected_v1:
        matched = expected_v1
    else:
        raise ValueError(f'hwcomposer.mtk_common.so CM bitmask mismatch at {hex(offset)}: {actual.hex()}')
    count = data.count(matched)
    if count != 1:
        raise ValueError(f'hwcomposer.mtk_common.so unexpected CM bitmask count: {count}')
    data[offset:offset + len(replacement)] = replacement
    Path(file_path).write_bytes(data)


def fixup_ipsec_conf(ctx, file, file_path, *args, **kwargs):
    text = Path(file_path).read_text(encoding='utf-8')
    include_carrier = 'include /vendor/etc/ipsec/carrier_cacerts.conf'
    include_wo = 'include /data/vendor/ipsec/wo_apn.conf'
    if include_carrier in text:
        return
    if include_wo not in text:
        raise ValueError(f'ipsec.conf missing expected line: {include_wo}')
    text = text.replace(include_wo, f'{include_carrier}\n{include_wo}', 1)
    Path(file_path).write_text(text, encoding='utf-8')


blob_fixups: blob_fixups_user_type = {
    'system_ext/priv-app/ImsService/ImsService.apk': blob_fixup()
        .call(fixup_ims_service_apk, need_tmp_dir=False),
    'system_ext/framework/mediatek-ims-common.jar': blob_fixup()
        .apktool_patch('ims-a17-patches/mediatek-ims-common'),
    'system_ext/framework/mediatek-ims-extension-plugin.jar': blob_fixup()
        .apktool_patch('ims-a17-patches/mediatek-ims-extension-plugin'),
    (
        'vendor/etc/audio_param/Speech_AudioParam.xml',
    ): blob_fixup()
        .call(fixup_speech_audio_param, need_tmp_dir=False),
    (
        'vendor/etc/audio_param/SpeechVol_AudioParam.xml',
    ): blob_fixup()
        .call(fixup_speech_vol_audio_param, need_tmp_dir=False),
    (
        'vendor/lib64/libmtkcam_metastore.so',
    ): blob_fixup()
        .call(fixup_camera_metastore, need_tmp_dir=False),
    (
        'vendor/lib64/libmtkcam_pipelinepolicy.so',
    ): blob_fixup()
        .call(fixup_camera_video_aspect, need_tmp_dir=False),
    (
        'vendor/lib64/libcam.halsensor.so',
    ): blob_fixup()
        .call(fixup_halsensor_poweron, need_tmp_dir=False),
    (
        'vendor/lib64/libcameracustom.lens.so',
    ): blob_fixup()
        .call(fixup_camera_lenslist, need_tmp_dir=False),
    (
        'vendor/lib64/libcamera.custom.pd_buf_mgr.so',
    ): blob_fixup()
        .call(fixup_camera_pdbuf, need_tmp_dir=False),
    (
        'vendor/lib64/lib3a.af.assist.so',
    ): blob_fixup()
        .call(fixup_camera_af_assist, need_tmp_dir=False),
    (
        'vendor/lib64/libcameracustom.eis.so',
    ): blob_fixup()
        .remove_needed('vendor.mediatek.hardware.power@1.1.so'),
    (
        'vendor/lib64/libcam.hal3a.v3.platform.so',
        'vendor/lib64/libcam.halisp.common.so',
        'vendor/lib64/libcam.halisp.so',
        'vendor/lib64/libcam.isptuning.so',
    ): blob_fixup()
        .remove_needed('vendor.mediatek.hardware.power@2.0.so'),

    (
        'vendor/bin/mnld',
    ): blob_fixup()
        .binary_regex_replace(b'ro.logsystem.usertype', b'ro.vendor.lgsys.utype')
        .replace_needed('libsensorndkbridge.so', 'android.hardware.sensors@1.0-convert-shared.so')
        .replace_needed('libmnl.so', 'libmnl_mtk.so'),
    (
        'vendor/lib64/hw/hwcomposer.mtk_common.so'
    ): blob_fixup()
        .add_needed('libprocessgroup_shim.so'),
    (
        'vendor/lib64/libcam.feature_utils.so',
        'vendor/lib64/libcam.iopipe.so',
        'vendor/lib64/libcamalgo.warp.so',
        'vendor/lib64/libdip_postproc.so',
        'vendor/lib64/libfeature.face.so',
        'vendor/lib64/libfeature.stereo.provider.so',
        'vendor/lib64/libfeature.vsdof.hal.so',
        'vendor/lib64/libimageio_plat_drv.so',
        'vendor/lib64/libmtkcam_3rdparty.so',
        'vendor/lib64/libmtkcam_fdvt.so',
        'vendor/lib64/libmtkcam_hwnode.so',
        'vendor/lib64/libmtkcam_imgbuf.so',
        'vendor/lib64/libmtkcam_mfb.so',
        'vendor/lib64/libmtkcam_pipelinemodel_isp.so',
        'vendor/lib64/libmtkcam.featurepipe.capture.so',
        'vendor/lib64/libmtkcam.featurepipe.depthmap.so',
        'vendor/lib64/libmtkcam.featurepipe.streaming.so',
        'vendor/lib64/libmtkcam.featurepipe.vsdof_util.so',
    ): blob_fixup()
        .replace_needed('libdpframework.so', 'libdpfw_cam.so')
        .replace_needed('libgralloc_extra.so', 'libgrextra_cam.so'),
    (
        'vendor/lib64/libmtkcam_3rdparty.mtk.so',
    ): blob_fixup()
        .replace_needed('libdpframework.so', 'libdpfw_cam.so')
        .replace_needed('libgralloc_extra.so', 'libgrextra_cam.so')
        .call(fixup_camera_4cell_threshold, need_tmp_dir=False),
    'vendor/lib64/libdpfw_cam.so': blob_fixup()
        .binary_regex_replace(b'ro\\.vendor\\.mtk_pq_support', b'vendor.dp.cam_pq_support')
        .replace_needed('libaiselector.so', 'libaisel_cam.so')
        .replace_needed('libgralloc_extra.so', 'libgrextra_cam.so'),
    (
        'vendor/lib64/lib3a.flash.so',
        'vendor/lib64/lib3a.ae.stat.so',
        'vendor/lib64/lib3a.sensors.color.so',
        'vendor/lib64/lib3a.sensors.flicker.so',
    ): blob_fixup()
        .add_needed('liblog.so'),
    (
        'vendor/lib64/libcam.utils.sensorprovider.so',
    ): blob_fixup()
        .replace_needed('libsensorndkbridge.so', 'android.hardware.sensors@1.0-convert-shared.so'),
    (
        'vendor/lib64/libmnl_mtk.so'
    ): blob_fixup()
        .fix_soname()
        .add_needed('libcutils.so'),
    (
        'vendor/lib64/libnvram.so',
        'vendor/lib64/libsysenv.so',
    ): blob_fixup()
        .add_needed('libbase_shim.so'),
    (
        'vendor/bin/hw/android.hardware.security.keymint-service.trustkernel'
    ): blob_fixup()
        .replace_needed('android.hardware.security.keymint-V1-ndk_platform.so', 'android.hardware.security.keymint-V1-ndk.so')
        .replace_needed('android.hardware.security.secureclock-V1-ndk_platform.so', 'android.hardware.security.secureclock-V1-ndk.so')
        .replace_needed('android.hardware.security.sharedsecret-V1-ndk_platform.so', 'android.hardware.security.sharedsecret-V1-ndk.so')
        .replace_needed('libkeymint.so', 'libkeymint_mtk.so')
        .replace_needed('libcppbor_external.so', 'libcppbor_external_mtk.so')
        .add_needed('android.hardware.security.rkp-V1-ndk.so'),
    (
        'vendor/lib64/libkeymint_mtk.so'
    ): blob_fixup()
        .fix_soname()
        .replace_needed('android.hardware.security.keymint-V1-ndk_platform.so', 'android.hardware.security.keymint-V1-ndk.so')
        .replace_needed('android.hardware.security.secureclock-V1-ndk_platform.so', 'android.hardware.security.secureclock-V1-ndk.so')
        .replace_needed('android.hardware.security.sharedsecret-V1-ndk_platform.so', 'android.hardware.security.sharedsecret-V1-ndk.so')
        .replace_needed('lib_android_keymaster_keymint_utils.so', 'lib_android_keymaster_keymint_utils_mtk.so')
        .replace_needed('libcppbor_external.so', 'libcppbor_external_mtk.so')
        .replace_needed('libkeymaster_messages.so', 'libkeymaster_messages_mtk.so')
        .replace_needed('libkeymaster_portable.so', 'libkeymaster_portable_mtk.so')
        .replace_needed('libpuresoftkeymasterdevice.so', 'libpuresoftkeymasterdevice_mtk.so')
        .add_needed('android.hardware.security.rkp-V1-ndk.so'),
    (
        'vendor/lib64/lib_android_keymaster_keymint_utils_mtk.so'
    ): blob_fixup()
        .fix_soname()
        .replace_needed('android.hardware.security.keymint-V1-ndk_platform.so', 'android.hardware.security.keymint-V1-ndk.so'),
    (
        'vendor/lib64/libkeymaster_messages_mtk.so'
    ): blob_fixup()
        .fix_soname(),
    (
        'vendor/lib64/libkeymaster_portable_mtk.so'
    ): blob_fixup()
        .fix_soname()
        .replace_needed('libcppbor_external.so', 'libcppbor_external_mtk.so')
        .replace_needed('libcppcose_rkp.so', 'libcppcose_rkp_mtk.so'),
    (
        'vendor/lib64/libcppbor_external_mtk.so'
    ): blob_fixup()
        .fix_soname(),
    (
        'vendor/lib64/libcppcose_rkp_mtk.so'
    ): blob_fixup()
        .fix_soname()
        .replace_needed('libcppbor_external.so', 'libcppbor_external_mtk.so'),
    (
        'vendor/lib64/libpuresoftkeymasterdevice_mtk.so'
    ): blob_fixup()
        .fix_soname()
        .replace_needed('libkeymaster_messages.so', 'libkeymaster_messages_mtk.so')
        .replace_needed('libkeymaster_portable.so', 'libkeymaster_portable_mtk.so')
        .replace_needed('libsoft_attestation_cert.so', 'libsoft_attestation_cert_mtk.so')
        .replace_needed('libcppbor_external.so', 'libcppbor_external_mtk.so')
        .replace_needed('libcppcose_rkp.so', 'libcppcose_rkp_mtk.so'),
    (
        'vendor/lib64/libsoft_attestation_cert_mtk.so'
    ): blob_fixup()
        .fix_soname()
        .replace_needed('libkeymaster_portable.so', 'libkeymaster_portable_mtk.so'),
    (
        'vendor/lib64/libmtkcam_stdutils.so',
        'vendor/lib64/hw/android.hardware.camera.provider@2.6-impl-mediatek.so',
    ): blob_fixup()
        .add_needed('libutils-v32.so'),
    (
        'vendor/etc/init/init.volte_md_status.rc'
    ): blob_fixup()
        .binary_regex_replace(b'system/vendor', b'vendor'),
    (
        'vendor/etc/init/init.wod.rc'
    ): blob_fixup()
        .regex_replace(r'[ \t]*exec rm -f /data/vendor/ipsec/wo\n', ''),
    (
        'vendor/etc/ipsec/ipsec.conf'
    ): blob_fixup()
        .call(fixup_ipsec_conf, need_tmp_dir=False),
    (
        'vendor/etc/init/init.cccimdinit.rc',
    ): blob_fixup()
        .regex_replace(r'[ \t]*mkdir /data/vendor_de/md[^\n]*\n[ \t]*restorecon /data/vendor_de/md[^\n]*\n', ''),
}

def installed_paths(file):
    return {file.dst} | {
        alias if '/' in alias else str(Path(file.dst).parent / alias)
        for alias in file.args.get(FileArgs.SYMLINK, [])
    }


def checked_path(value):
    p = Path(value)
    if p.is_absolute() or '..' in p.parts or str(p) != value:
        raise ValueError(f'Unsafe blob path: {value}')
    return value


def donor_source(donor_root, value):
    candidate = donor_root / checked_path(value)
    for _ in range(40):
        if not candidate.is_symlink():
            if not candidate.resolve().is_relative_to(donor_root.resolve()):
                raise ValueError(f'Donor path escapes root: {value}')
            return candidate
        target = os.readlink(candidate)
        candidate = Path(os.path.normpath(
            donor_root / target.lstrip('/') if target.startswith('/')
            else candidate.parent / target))
        if not candidate.is_relative_to(donor_root):
            raise ValueError(f'Donor link escapes root: {value}')
    raise ValueError(f'Donor symlink loop: {value}')


def verify_donor(donor_root, file):
    src = donor_source(donor_root, file.src)
    if sha1(src.read_bytes()).hexdigest() != file.hash:
        raise ValueError(f'Donor pin mismatch: {src}')
    for alias in installed_paths(file) - {file.dst}:
        if not (donor_root / alias).is_symlink():
            raise ValueError(f'Donor alias is not a symlink: {alias}')
        if donor_source(donor_root, alias) != src:
            raise ValueError(f'Donor alias mismatch: {alias}')
    return src


class StockFile(ProprietaryFile):
    def parse(self):
        lines = Path(self.file_list_path).read_text().splitlines(keepends=True)
        full = FileList(check_elf=True)
        full.add_from_lines(lines)
        destinations = {file.dst for file in full.all_files}
        if retired_paths - destinations:
            raise ValueError(f'Unknown stock retirements: {sorted(retired_paths - destinations)}')
        if open_stock_drops - destinations:
            raise ValueError(f'Unknown open-HAL stock drops: {sorted(open_stock_drops - destinations)}')
        occupied = set()
        kept = []
        stock_dropped = set()
        for line in lines:
            if not line.strip() or line.lstrip().startswith('#'):
                kept.append(line)
                continue
            file = File(line)
            paths = installed_paths(file)
            if paths & occupied:
                raise ValueError(f'Duplicate stock install path: {file.dst}')
            occupied.update(paths)
            if file.dst in retired_paths:
                continue
            if paths & open_stock_drops:
                if not paths <= open_stock_drops:
                    raise ValueError(f'Partial open-HAL stock drop: {sorted(paths)}')
                stock_dropped.update(paths)
                continue
            if paths & donor_paths:
                raise ValueError(f'Non-retired stock/donor collision: {sorted(paths & donor_paths)}')
            kept.append(line)
        if stock_dropped != open_stock_drops:
            raise ValueError(f'Open-HAL stock drop mismatch: {sorted(open_stock_drops - stock_dropped)}')
        self.file_list.add_from_lines(kept)

    def write_to_file(self):
        raise ValueError('Updating stock pins requires MINDONE_DONOR_GROUPS to be empty')


class MindoneModule(ExtractUtilsModule):
    def parse(self, regenerate, section):
        if section is not None:
            raise ValueError('Donor groups require a complete extraction')
        result = super().parse(regenerate, section)
        for proprietary in self.proprietary_files:
            name = Path(proprietary.file_list_path).name
            if name in donor_lines:
                proprietary.file_list = FileList(check_elf=True)
                proprietary.file_list.add_from_lines(donor_lines[name])
        return result

    def process(self, *args, **kwargs):
        for donor, _, files in donors:
            if donor_roots[donor] is not None:
                for file in files:
                    verify_donor(donor_roots[donor], file)
        if firmware_set is not None:
            for name, spec in firmware_set['replaced'].items():
                verify_firmware_file(firmware_set_dir / name, spec, name)
        return super().process(*args, **kwargs)

    def stage_firmware_override(self, name, spec, dst):
        src = firmware_set_dir / name
        verify_firmware_file(src, spec, name)
        dst.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=dst.parent) as temporary:
            staged = Path(temporary) / dst.name
            shutil.copy2(src, staged)
            verify_firmware_file(staged, spec, name)
            os.replace(staged, dst)

    def stage_donor(self, donor, file, dst, source=None):
        dst.parent.mkdir(parents=True, exist_ok=True)
        expected = file.fixup_hash or file.hash
        with tempfile.TemporaryDirectory(dir=dst.parent) as temporary:
            staged = Path(temporary) / dst.name
            if donor_roots[donor] is not None:
                shutil.copy2(verify_donor(donor_roots[donor], file), staged)
            elif source is None or not source.copy_file_to_path(File(file.dst), str(staged)):
                raise RuntimeError(f'Extraction failed: {file.dst}')
            actual = sha1(staged.read_bytes()).hexdigest()
            if actual not in {file.hash, expected}:
                raise ValueError(f'Donor pin mismatch: {file.dst}')
            if actual != expected and FileArgs.FIX_SONAME in file.args:
                blob_fixup().fix_soname().run(
                    BlobFixupCtx(self.device_path), file, str(staged))
            if actual != expected and file.dst in DONOR_FIXUPS:
                DONOR_FIXUPS[file.dst].run(BlobFixupCtx(self.device_path), file, str(staged))
            if sha1(staged.read_bytes()).hexdigest() != expected:
                raise ValueError(f'Donor output pin mismatch: {dst}')
            os.replace(staged, dst)

    def process_file(self, file, source, backup_source, vendor_path,
                     is_firmware, kang, allow_prohibited_files=False):
        for donor in DONORS:
            if Path(vendor_path).is_relative_to(Path(self.vendor_path) / f'donor-{donor}'):
                self.stage_donor(donor, file, Path(vendor_path) / file.dst, source)
                return True
        if is_firmware and firmware_set is not None:
            name = Path(file.dst).name
            dst = Path(vendor_path) / file.dst
            if name in firmware_set['replaced']:
                self.stage_firmware_override(name, firmware_set['replaced'][name], dst)
                return True
            ok = super().process_file(file, source, backup_source, vendor_path,
                                      is_firmware, kang, allow_prohibited_files)
            if not ok:
                raise RuntimeError(f'Extraction failed: {file.dst}')
            verify_firmware_file(dst, firmware_set['unchanged'][name], name)
            return ok
        ok = super().process_file(file, source, backup_source, vendor_path,
                                  is_firmware, kang, allow_prohibited_files)
        if not ok:
            raise RuntimeError(f'Extraction failed: {file.dst}')
        return ok

    def write_makefiles(self, legacy, extract_factory):
        for file in stock.file_list.all_files:
            if not (Path(self.vendor_path) / 'proprietary' / file.dst).is_file():
                raise RuntimeError(f'Re-extract stock blob: {file.dst}')
        for donor, group, files in donors:
            for file in files:
                dst = Path(self.vendor_path) / f'donor-{donor}' / group / file.dst
                expected = file.fixup_hash or file.hash
                if dst.is_file() and sha1(dst.read_bytes()).hexdigest() == expected:
                    continue
                if donor_roots[donor] is None:
                    raise RuntimeError(f'Re-extract donor blob or set {DONORS[donor][0]}: {file.dst}')
                self.stage_donor(donor, file, dst)
        if firmware_set is not None:
            radio_dir = Path(self.vendor_path) / 'radio'
            for name, spec in firmware_set['replaced'].items():
                dst = radio_dir / name
                if not firmware_file_matches(dst, spec):
                    self.stage_firmware_override(name, spec, dst)
            for name, spec in firmware_set['unchanged'].items():
                verify_firmware_file(radio_dir / name, spec, name)
        super().write_makefiles(legacy, extract_factory)


DONOR_FIXUPS = {
    path: blob_fixup().replace_needed('android.hardware.graphics.common-V6-ndk.so',
                                      'android.hardware.graphics.common-V7-ndk.so')
    for path in (
        'vendor/bin/hw/mt6789/android.hardware.graphics.allocator-V2-service-mediatek.mt6789',
        'vendor/lib64/hw/hwcomposer.mtk_common.so',
        'vendor/lib64/hw/libsimplehwc.so',
        'vendor/lib64/hw/mt6789/android.hardware.graphics.allocator-V2-mediatek.so',
        'vendor/lib64/hw/mt6789/mapper.mediatek.so',
        'vendor/lib64/libgpud.so',
        'vendor/lib64/vendor.mediatek.hardware.pq_aidl-V7-ndk.so',
    )
}
for path in (
    'vendor/lib64/hw/hwcomposer.mtk_common.so',
    'vendor/lib64/libpqxmlflagparser.so',
    'vendor/lib64/libpqxmlparser.so',
    'vendor/lib64/libsilkybrightnesscore.so',
):
    DONOR_FIXUPS.setdefault(path, blob_fixup()).replace_needed('libtinyxml2.so', 'libtinyxml2-mtk.so')
DONOR_FIXUPS['vendor/lib64/hw/hwcomposer.mtk_common.so'] = (
    DONOR_FIXUPS['vendor/lib64/hw/hwcomposer.mtk_common.so']
    .call(fixup_hwc_disable_mdp_compress, need_tmp_dir=False)
    .call(fixup_hwc_reject_untagged_ycbcr_420_888, need_tmp_dir=False)
)
DONOR_FIXUPS['vendor/lib64/mt6789/libmtkcam_grallocutils.so'] = (
    blob_fixup()
    .replace_needed('android.hardware.graphics.common-V5-ndk.so', 'android.hardware.graphics.common-V7-ndk.so')
    .replace_needed('libgralloc_extra.so', 'libgrextra_cam.so')
)
DONOR_FIXUPS['vendor/bin/volte_imcb'] = blob_fixup().call(
    fixup_volte_imcb_verno, need_tmp_dir=False
)
DONOR_FIXUPS['vendor/bin/volte_ua'] = blob_fixup().call(
    fixup_volte_ua_t311_release, need_tmp_dir=False
)
DONOR_FIXUPS['vendor/etc/init/android.hardware.graphics.composer@3.4-service.rc'] = (
    blob_fixup().regex_replace(r'task_profiles ServiceCapacityLow',
                               'task_profiles ProcessCapacityHigh HighPerformance')
)
DONOR_FIXUPS['vendor/firmware/WIFI_RAM_CODE_soc2_2_1d_1.bin'] = blob_fixup().call(
    fixup_wifi_suspend_action_filter, need_tmp_dir=False
)
DONOR_FIXUPS['vendor/lib64/mt6789/libvcodec_utility_v3a.so'] = blob_fixup().call(
    fixup_vcodec_utility_remove_bwc, need_tmp_dir=False
)
DONOR_FIXUPS['vendor/lib64/mt6789/libvpudv3a_vcodec.so'] = blob_fixup().call(
    fixup_vpud_remove_ion_mtk, need_tmp_dir=False
)

OPEN_HWC_DROPPED_DONOR_PATHS = {
    'vendor/bin/hw/android.hardware.graphics.composer@3.4-service',
    'vendor/etc/gralloc/dpu.xml',
    'vendor/etc/init/android.hardware.graphics.composer@3.4-service.rc',
    'vendor/etc/vintf/manifest/manifest_hwcomposer.xml',
    'vendor/lib64/hw/hwcomposer.mtk_common.so',
    'vendor/lib64/hw/libsimplehwc.so',
    'vendor/lib64/libcomposer_ext.so',
    'vendor/bin/hw/vendor.mediatek.hardware.mmagent-service',
    'vendor/bin/hw/vendor.mediatek.hardware.mms-service',
    'vendor/etc/init/vendor.mediatek.hardware.mmagent-service.rc',
    'vendor/etc/init/vendor.mediatek.hardware.mms-service.rc',
    'vendor/lib64/mt6789/libmmagent.so',
    'vendor/lib64/libmmagent.so',
    'vendor/lib64/vendor.mediatek.hardware.composer_ext-V1-ndk.so',
    'vendor/lib64/vendor.mediatek.hardware.composer_ext@1.0.so',
    'vendor/lib64/libnpagent.so',
    'vendor/lib64/vendor.mediatek.hardware.neuropilot.agent-V1-ndk.so',
    'vendor/lib64/vendor.mediatek.hardware.neuropilot.agent@1.0.so',
    'vendor/lib64/vendor.mediatek.hardware.neuropilot.agent@1.1.so',
    'vendor/lib64/vendor.mediatek.hardware.neuropilot.agent@1.2.so',
    'vendor/lib64/libsilkybrightnesscore.so',
    'vendor/lib64/libpqxmlparser.so',
    'vendor/lib64/libpqxmlflagparser.so',
    'vendor/lib64/mt6789/libpqparamparser.so',
    'vendor/lib64/libpqparamparser.so',
    'vendor/lib64/vendor.mediatek.hardware.mmlpq-V3-ndk.so',
    'vendor/lib64/libtinyxml2-mtk.so',
}

OPEN_CONNSYS_WMT_DROPPED_STOCK_PATHS = {
    'vendor/bin/wmt_launcher',
    'vendor/bin/wmt_loader',
    'vendor/lib64/libconnfem.so',
}

OPEN_BT_VENDOR_DROPPED_STOCK_PATHS = {
    'vendor/firmware/BT_FW.cfg',
    'vendor/lib64/libbluetooth_mtk.so',
    'vendor/lib64/libbt-vendor.so',
}

OPEN_GNSS_DIRECT_DROPPED_STOCK_PATHS = {
    'vendor/lib64/hw/android.hardware.gnss@2.1-impl-mediatek.so',
    'vendor/lib64/hw/gps.default.so',
}

OPEN_MODEM_PLUMBING_DROPPED_STOCK_PATHS = {
    'vendor/bin/bip_ap',
    'vendor/bin/ccci_rpcd',
    'vendor/bin/muxreport',
    'vendor/etc/init/init.cccirpcd.rc',
    'vendor/etc/init/muxreport.rc',
}

OPEN_MODEM_PLUMBING_DROPPED_DONOR_PATHS = {
    'vendor/bin/netdagent',
    'vendor/etc/init/netdagent.rc',
    'vendor/lib64/libforkexecwrap.so',
    'vendor/lib64/libifcutils_mtk.so',
}

OPEN_TEE_REE_DROPPED_STOCK_PATHS = {
    'vendor/app/t6/cfg.ini',
    'vendor/bin/hw/android.hardware.security.keymint-service.trustkernel',
    'vendor/bin/teed',
    'vendor/etc/init/android.hardware.security.keymint-service.trustkernel.rc',
    'vendor/etc/init/trustkernel.rc',
    'vendor/etc/vintf/manifest/android.hardware.security.keymint-service.trustkernel.xml',
    'vendor/etc/vintf/manifest/android.hardware.security.secureclock-service.trustkernel.xml',
    'vendor/etc/vintf/manifest/android.hardware.security.sharedsecret-service.trustkernel.xml',
    'vendor/lib64/hw/gatekeeper.trustkernel.so',
    'vendor/lib64/lib_android_keymaster_keymint_utils_mtk.so',
    'vendor/lib64/libcppbor_external_mtk.so',
    'vendor/lib64/libcppcose_rkp_mtk.so',
    'vendor/lib64/libkeymaster_messages_mtk.so',
    'vendor/lib64/libkeymaster_portable_mtk.so',
    'vendor/lib64/libkeymint_mtk.so',
    'vendor/lib64/libpuresoftkeymasterdevice_mtk.so',
    'vendor/lib64/libsoft_attestation_cert_mtk.so',
    'vendor/lib64/libteec.so',
}

OPEN_FINGERPRINT_DROPPED_STOCK_PATHS = {
    'vendor/lib64/hw/fingerprint.silead.default.so',
    'vendor/lib64/libsl_fp_impl.so',
}

OPEN_MODEM_BOOT_DROPPED_STOCK_PATHS = {
    'vendor/bin/ccci_mdinit',
    'vendor/bin/nvram_daemon',
    'vendor/etc/init/init.cccimdinit.rc',
    'vendor/etc/init/nvram_daemon.rc',
    'vendor/lib64/libstorage_otp.so',
}

OPEN_RADIO_DROPPED_DONOR_PATHS = {
    'vendor/lib64/libgwsd-ril.so',
    'vendor/lib64/libmipc.so',
    'vendor/lib64/libmtk-ril.so',
    'vendor/lib64/libmtkconfig.so',
    'vendor/lib64/libmtkconfigutils.so',
    'vendor/lib64/libmtkcutils.so',
    'vendor/lib64/libmtkhardware_legacy.so',
    'vendor/lib64/libmtknetcap.so',
    'vendor/lib64/libmtknetutils.so',
    'vendor/lib64/libmtkrilutils.so',
    'vendor/lib64/libmtksysutils.so',
    'vendor/lib64/libmtktinyxml.so',
    'vendor/lib64/libmtkutils.so',
    'vendor/lib64/libratconfig.so',
    'vendor/lib64/librilfusion.so',
    'vendor/lib64/libtrm.so',
    'vendor/lib64/libwpfa.so',
    'vendor/lib64/vendor.mediatek.hardware.mbrain-V6-ndk.so',
    'vendor/lib64/vendor.mediatek.hardware.mtkradioex.assist-V2-ndk.so',
    'vendor/lib64/vendor.mediatek.hardware.mtkradioex.assist-V4-ndk.so',
    'vendor/lib64/vendor.mediatek.hardware.mtkradioex.atci-V1-ndk.so',
    'vendor/lib64/vendor.mediatek.hardware.mtkradioex.cap-V1-ndk.so',
    'vendor/lib64/vendor.mediatek.hardware.mtkradioex.data-V3-ndk.so',
    'vendor/lib64/vendor.mediatek.hardware.mtkradioex.dch-V2-ndk.so',
    'vendor/lib64/vendor.mediatek.hardware.mtkradioex.em-V1-ndk.so',
    'vendor/lib64/vendor.mediatek.hardware.mtkradioex.ims-V3-ndk.so',
    'vendor/lib64/vendor.mediatek.hardware.mtkradioex.messaging-V1-ndk.so',
    'vendor/lib64/vendor.mediatek.hardware.mtkradioex.modem-V5-ndk.so',
    'vendor/lib64/vendor.mediatek.hardware.mtkradioex.mwi-V1-ndk.so',
    'vendor/lib64/vendor.mediatek.hardware.mtkradioex.network-V1-ndk.so',
    'vendor/lib64/vendor.mediatek.hardware.mtkradioex.ntn-V1-ndk.so',
    'vendor/lib64/vendor.mediatek.hardware.mtkradioex.rcs-V2-ndk.so',
    'vendor/lib64/vendor.mediatek.hardware.mtkradioex.rsu-V1-ndk.so',
    'vendor/lib64/vendor.mediatek.hardware.mtkradioex.se-V1-ndk.so',
    'vendor/lib64/vendor.mediatek.hardware.mtkradioex.sim-V2-ndk.so',
    'vendor/lib64/vendor.mediatek.hardware.mtkradioex.smartratswitch-V1-ndk.so',
    'vendor/lib64/vendor.mediatek.hardware.mtkradioex.voice-V1-ndk.so',
}

OPEN_VOWIFI_DROPPED_STOCK_PATHS = {
    'vendor/bin/charon',
    'vendor/bin/epdg_wod',
    'vendor/bin/starter',
    'vendor/bin/stroke',
    'vendor/bin/xcap',
    'vendor/etc/init/init.wod.rc',
    'vendor/etc/init/init.xcap.rc',
    'vendor/etc/ipsec/ipsec.conf',
    'vendor/etc/ipsec/strongswan.conf',
    'vendor/lib64/libcharon-ss.so',
    'vendor/lib64/libhydra.so',
    'vendor/lib64/libsimaka.so',
    'vendor/lib64/libstrongswan.so',
    'vendor/lib64/libwo.so',
}

OPEN_CAMERA_DROPPED_STOCK_PATHS = {
    'vendor/etc/default_pd_calibration.bin',
    'vendor/lib64/hw/android.hardware.camera.provider@2.6-impl-mediatek.so',
    'vendor/lib64/imx766_mipi_raw_IdxMgr.so',
    'vendor/lib64/imx766_mipi_raw_tuning.so',
    'vendor/lib64/imx766g_mipi_raw_IdxMgr.so',
    'vendor/lib64/imx766g_mipi_raw_tuning.so',
    'vendor/lib64/imx766gm_mipi_raw_IdxMgr.so',
    'vendor/lib64/imx766gm_mipi_raw_tuning.so',
    'vendor/lib64/imx766gs_mipi_raw_IdxMgr.so',
    'vendor/lib64/imx766gs_mipi_raw_tuning.so',
    'vendor/lib64/lib3a.ae.core.so',
    'vendor/lib64/lib3a.ae.so',
    'vendor/lib64/lib3a.ae.stat.so',
    'vendor/lib64/lib3a.af.assist.so',
    'vendor/lib64/lib3a.af.assist.utils.so',
    'vendor/lib64/lib3a.af.core.so',
    'vendor/lib64/lib3a.af.so',
    'vendor/lib64/lib3a.alsflicker.so',
    'vendor/lib64/lib3a.awb.core.so',
    'vendor/lib64/lib3a.ccudrv.so',
    'vendor/lib64/lib3a.ccuif.so',
    'vendor/lib64/lib3a.custom.ae.so',
    'vendor/lib64/lib3a.dce.so',
    'vendor/lib64/lib3a.flash.so',
    'vendor/lib64/lib3a.flicker.so',
    'vendor/lib64/lib3a.gma.so',
    'vendor/lib64/lib3a.lce.so',
    'vendor/lib64/lib3a.log.so',
    'vendor/lib64/lib3a.n3d3a.so',
    'vendor/lib64/lib3a.sensors.color.so',
    'vendor/lib64/lib3a.sensors.flicker.so',
    'vendor/lib64/libCamera_imx766gmipiraw_E2EHDR_Preview.so',
    'vendor/lib64/libCamera_imx766gmipiraw_E2EHDR_Video.so',
    'vendor/lib64/libCamera_imx766gmipiraw_Face_Capture.so',
    'vendor/lib64/libCamera_imx766gmipiraw_Flash_Capture.so',
    'vendor/lib64/libCamera_imx766gmipiraw_HDR_Capture.so',
    'vendor/lib64/libCamera_imx766gmipiraw_HDR_Preview.so',
    'vendor/lib64/libCamera_imx766gmipiraw_HDR_Reconfig_Preview.so',
    'vendor/lib64/libCamera_imx766gmipiraw_HDR_Reconfig_Video.so',
    'vendor/lib64/libCamera_imx766gmipiraw_HDR_Video.so',
    'vendor/lib64/libCamera_imx766gmipiraw_N3D_Capture.so',
    'vendor/lib64/libCamera_imx766gmipiraw_N3D_Preview.so',
    'vendor/lib64/libCamera_imx766gmipiraw_N3D_Video.so',
    'vendor/lib64/libCamera_imx766gmipiraw_P1_YUV.so',
    'vendor/lib64/libCamera_imx766gmipiraw_Scene_Capture.so',
    'vendor/lib64/libCamera_imx766gmipiraw_Scene_Capture_4cell.so',
    'vendor/lib64/libCamera_imx766gmipiraw_Scene_Preview.so',
    'vendor/lib64/libCamera_imx766gmipiraw_Scene_Preview_4k.so',
    'vendor/lib64/libCamera_imx766gmipiraw_Scene_Preview_ZSD_Flash.so',
    'vendor/lib64/libCamera_imx766gmipiraw_Video_1080.so',
    'vendor/lib64/libCamera_imx766gmipiraw_Video_4k.so',
    'vendor/lib64/libCamera_imx766gmmipiraw_E2EHDR_Preview.so',
    'vendor/lib64/libCamera_imx766gmmipiraw_E2EHDR_Video.so',
    'vendor/lib64/libCamera_imx766gmmipiraw_Face_Capture.so',
    'vendor/lib64/libCamera_imx766gmmipiraw_Flash_Capture.so',
    'vendor/lib64/libCamera_imx766gmmipiraw_HDR_Capture.so',
    'vendor/lib64/libCamera_imx766gmmipiraw_HDR_Preview.so',
    'vendor/lib64/libCamera_imx766gmmipiraw_HDR_Reconfig_Preview.so',
    'vendor/lib64/libCamera_imx766gmmipiraw_HDR_Reconfig_Video.so',
    'vendor/lib64/libCamera_imx766gmmipiraw_HDR_Video.so',
    'vendor/lib64/libCamera_imx766gmmipiraw_N3D_Capture.so',
    'vendor/lib64/libCamera_imx766gmmipiraw_N3D_Preview.so',
    'vendor/lib64/libCamera_imx766gmmipiraw_N3D_Video.so',
    'vendor/lib64/libCamera_imx766gmmipiraw_P1_YUV.so',
    'vendor/lib64/libCamera_imx766gmmipiraw_Scene_Capture.so',
    'vendor/lib64/libCamera_imx766gmmipiraw_Scene_Capture_4cell.so',
    'vendor/lib64/libCamera_imx766gmmipiraw_Scene_Preview.so',
    'vendor/lib64/libCamera_imx766gmmipiraw_Scene_Preview_4k.so',
    'vendor/lib64/libCamera_imx766gmmipiraw_Scene_Preview_ZSD_Flash.so',
    'vendor/lib64/libCamera_imx766gmmipiraw_Video_1080.so',
    'vendor/lib64/libCamera_imx766gmmipiraw_Video_4k.so',
    'vendor/lib64/libCamera_imx766gsmipiraw_E2EHDR_Preview.so',
    'vendor/lib64/libCamera_imx766gsmipiraw_E2EHDR_Video.so',
    'vendor/lib64/libCamera_imx766gsmipiraw_Face_Capture.so',
    'vendor/lib64/libCamera_imx766gsmipiraw_Flash_Capture.so',
    'vendor/lib64/libCamera_imx766gsmipiraw_HDR_Capture.so',
    'vendor/lib64/libCamera_imx766gsmipiraw_HDR_Preview.so',
    'vendor/lib64/libCamera_imx766gsmipiraw_HDR_Reconfig_Preview.so',
    'vendor/lib64/libCamera_imx766gsmipiraw_HDR_Reconfig_Video.so',
    'vendor/lib64/libCamera_imx766gsmipiraw_HDR_Video.so',
    'vendor/lib64/libCamera_imx766gsmipiraw_N3D_Capture.so',
    'vendor/lib64/libCamera_imx766gsmipiraw_N3D_Preview.so',
    'vendor/lib64/libCamera_imx766gsmipiraw_N3D_Video.so',
    'vendor/lib64/libCamera_imx766gsmipiraw_P1_YUV.so',
    'vendor/lib64/libCamera_imx766gsmipiraw_Scene_Capture.so',
    'vendor/lib64/libCamera_imx766gsmipiraw_Scene_Capture_4cell.so',
    'vendor/lib64/libCamera_imx766gsmipiraw_Scene_Preview.so',
    'vendor/lib64/libCamera_imx766gsmipiraw_Scene_Preview_4k.so',
    'vendor/lib64/libCamera_imx766gsmipiraw_Scene_Preview_ZSD_Flash.so',
    'vendor/lib64/libCamera_imx766gsmipiraw_Video_1080.so',
    'vendor/lib64/libCamera_imx766gsmipiraw_Video_4k.so',
    'vendor/lib64/libCamera_imx766mipiraw_E2EHDR_Preview.so',
    'vendor/lib64/libCamera_imx766mipiraw_E2EHDR_Video.so',
    'vendor/lib64/libCamera_imx766mipiraw_Face_Capture.so',
    'vendor/lib64/libCamera_imx766mipiraw_Flash_Capture.so',
    'vendor/lib64/libCamera_imx766mipiraw_HDR_Capture.so',
    'vendor/lib64/libCamera_imx766mipiraw_HDR_Preview.so',
    'vendor/lib64/libCamera_imx766mipiraw_HDR_Reconfig_Preview.so',
    'vendor/lib64/libCamera_imx766mipiraw_HDR_Reconfig_Video.so',
    'vendor/lib64/libCamera_imx766mipiraw_HDR_Video.so',
    'vendor/lib64/libCamera_imx766mipiraw_N3D_Capture.so',
    'vendor/lib64/libCamera_imx766mipiraw_N3D_Preview.so',
    'vendor/lib64/libCamera_imx766mipiraw_N3D_Video.so',
    'vendor/lib64/libCamera_imx766mipiraw_P1_YUV.so',
    'vendor/lib64/libCamera_imx766mipiraw_Scene_Capture.so',
    'vendor/lib64/libCamera_imx766mipiraw_Scene_Capture_4cell.so',
    'vendor/lib64/libCamera_imx766mipiraw_Scene_Preview.so',
    'vendor/lib64/libCamera_imx766mipiraw_Scene_Preview_4k.so',
    'vendor/lib64/libCamera_imx766mipiraw_Scene_Preview_ZSD_Flash.so',
    'vendor/lib64/libCamera_imx766mipiraw_Video_1080.so',
    'vendor/lib64/libCamera_imx766mipiraw_Video_4k.so',
    'vendor/lib64/libJpgEncPipe.so',
    'vendor/lib64/libSQLiteModule_VER_ALL.so',
    'vendor/lib64/libSonyIMX230PdafLibrary.so',
    'vendor/lib64/libSonyIMX230PdafLibraryWrapper.so',
    'vendor/lib64/libSonyIMX338PdafLibrary.so',
    'vendor/lib64/libSonyIMX338PdafLibraryWrapper.so',
    'vendor/lib64/libSonyIMX386PdafLibrary.so',
    'vendor/lib64/libSonyIMX386PdafLibraryWrapper.so',
    'vendor/lib64/libSonyIMX519PdafLibrary.so',
    'vendor/lib64/libSonyIMX519PdafLibraryWrapper.so',
    'vendor/lib64/libaaa_ltm.so',
    'vendor/lib64/libaaa_ltmx.so',
    'vendor/lib64/libaiawb_moon.so',
    'vendor/lib64/libaiawb_p1ggm.so',
    'vendor/lib64/libaiawb_sun.so',
    'vendor/lib64/libaibc_tuning.so',
    'vendor/lib64/libaibc_tuning_p2.so',
    'vendor/lib64/libaibc_tuning_p3.so',
    'vendor/lib64/libaibc_tuning_p4.so',
    'vendor/lib64/libaidepth_tuning.so',
    'vendor/lib64/libaisel_cam.so',
    'vendor/lib64/libcam.afhal.so',
    'vendor/lib64/libcam.chdr.so',
    'vendor/lib64/libcam.feature_utils.so',
    'vendor/lib64/libcam.hal3a.cctsvr.so',
    'vendor/lib64/libcam.hal3a.log.so',
    'vendor/lib64/libcam.hal3a.v3.ae.so',
    'vendor/lib64/libcam.hal3a.v3.ai3a.so',
    'vendor/lib64/libcam.hal3a.v3.awb.so',
    'vendor/lib64/libcam.hal3a.v3.dng.so',
    'vendor/lib64/libcam.hal3a.v3.fsmgr.so',
    'vendor/lib64/libcam.hal3a.v3.lscMgr.so',
    'vendor/lib64/libcam.hal3a.v3.lsctbl.50.so',
    'vendor/lib64/libcam.hal3a.v3.nvram.50.so',
    'vendor/lib64/libcam.hal3a.v3.platform.so',
    'vendor/lib64/libcam.hal3a.v3.resultpool.so',
    'vendor/lib64/libcam.hal3a.v3.so',
    'vendor/lib64/libcam.halisp.buf.so',
    'vendor/lib64/libcam.halisp.common.so',
    'vendor/lib64/libcam.halisp.so',
    'vendor/lib64/libcam.halsensor.hwintegration.so',
    'vendor/lib64/libcam.halsensor.so',
    'vendor/lib64/libcam.iopipe.so',
    'vendor/lib64/libcam.isptuning.so',
    'vendor/lib64/libcam.pdtblgen.so',
    'vendor/lib64/libcam.seninfn3d.so',
    'vendor/lib64/libcam.tuning.cache.so',
    'vendor/lib64/libcam.utils.sensorprovider.so',
    'vendor/lib64/libcam.vhdr.so',
    'vendor/lib64/libcamalgo.3dnr.so',
    'vendor/lib64/libcamalgo.dngop.so',
    'vendor/lib64/libcamalgo.eis.so',
    'vendor/lib64/libcamalgo.fdft.so',
    'vendor/lib64/libcamalgo.fsc.so',
    'vendor/lib64/libcamalgo.gyro.so',
    'vendor/lib64/libcamalgo.ispfeature.so',
    'vendor/lib64/libcamalgo.lmv.so',
    'vendor/lib64/libcamalgo.lsc.so',
    'vendor/lib64/libcamalgo.n3d.so',
    'vendor/lib64/libcamalgo.nr.so',
    'vendor/lib64/libcamalgo.platform.so',
    'vendor/lib64/libcamalgo.platform2.so',
    'vendor/lib64/libcamalgo.rotate.so',
    'vendor/lib64/libcamalgo.utility.so',
    'vendor/lib64/libcamalgo.vsf.so',
    'vendor/lib64/libcamalgo.warp.so',
    'vendor/lib64/libcamdrv_isp.so',
    'vendor/lib64/libcamdrv_tuning_mgr.so',
    'vendor/lib64/libcamdrv_twin.so',
    'vendor/lib64/libcamera.custom.pd_buf_mgr.so',
    'vendor/lib64/libcamera.customae.so',
    'vendor/lib64/libcamera.customaf.so',
    'vendor/lib64/libcamera.customawb.so',
    'vendor/lib64/libcamera.customflk.so',
    'vendor/lib64/libcameracustom.camera.3a.so',
    'vendor/lib64/libcameracustom.camera.isp_mtk.so',
    'vendor/lib64/libcameracustom.camera.sensors.so',
    'vendor/lib64/libcameracustom.camera_exif.so',
    'vendor/lib64/libcameracustom.eis.so',
    'vendor/lib64/libcameracustom.flashlight.so',
    'vendor/lib64/libcameracustom.lens.so',
    'vendor/lib64/libcameracustom.plugin.so',
    'vendor/lib64/libcameracustom.so',
    'vendor/lib64/libdip_drv.so',
    'vendor/lib64/libdip_postproc.so',
    'vendor/lib64/libdpfw_cam.so',
    'vendor/lib64/libeffecthal.base.so',
    'vendor/lib64/libfeature.face.so',
    'vendor/lib64/libfeature.stereo.provider.so',
    'vendor/lib64/libfeature.vsdof.hal.so',
    'vendor/lib64/libfeature_3dnr.so',
    'vendor/lib64/libfeature_eis.so',
    'vendor/lib64/libfeature_fsc.so',
    'vendor/lib64/libfeature_lmv.so',
    'vendor/lib64/libfeature_rss.so',
    'vendor/lib64/libfeatureiodrv_mem.so',
    'vendor/lib64/libgrextra_cam.so',
    'vendor/lib64/libgz_uree.so',
    'vendor/lib64/libheichal.so',
    'vendor/lib64/libimagebuffer_wrapper.so',
    'vendor/lib64/libimageio.so',
    'vendor/lib64/libimageio_plat_drv.so',
    'vendor/lib64/libimageio_plat_pipe.so',
    'vendor/lib64/libimgsensorca.so',
    'vendor/lib64/libispcameraca.so',
    'vendor/lib64/libjpeg-alpha-oal_vendor.so',
    'vendor/lib64/libjpeg-alpha_vendor.so',
    'vendor/lib64/liblpcnr.so',
    'vendor/lib64/libmsnr.so',
    'vendor/lib64/libmtkcam.atmseventmgr.so',
    'vendor/lib64/libmtkcam.eventcallback.so',
    'vendor/lib64/libmtkcam.featurepipe.capture.so',
    'vendor/lib64/libmtkcam.featurepipe.depthmap.so',
    'vendor/lib64/libmtkcam.featurepipe.streaming.so',
    'vendor/lib64/libmtkcam.featurepipe.vsdof_util.so',
    'vendor/lib64/libmtkcam.logicalmodule.so',
    'vendor/lib64/libmtkcam_3rdparty.core.so',
    'vendor/lib64/libmtkcam_3rdparty.customer.so',
    'vendor/lib64/libmtkcam_3rdparty.mtk.so',
    'vendor/lib64/libmtkcam_3rdparty.so',
    'vendor/lib64/libmtkcam_calibration_convertor.so',
    'vendor/lib64/libmtkcam_calibration_provider.so',
    'vendor/lib64/libmtkcam_debugutils.so',
    'vendor/lib64/libmtkcam_device3_app.so',
    'vendor/lib64/libmtkcam_device3_hal.so',
    'vendor/lib64/libmtkcam_device3_hidl.so',
    'vendor/lib64/libmtkcam_device3_hidlutils.so',
    'vendor/lib64/libmtkcam_device3_utils.so',
    'vendor/lib64/libmtkcam_devicesessionpolicy.so',
    'vendor/lib64/libmtkcam_diputils.so',
    'vendor/lib64/libmtkcam_exif.so',
    'vendor/lib64/libmtkcam_fdvt.so',
    'vendor/lib64/libmtkcam_featurepolicy.so',
    'vendor/lib64/libmtkcam_featureutils.so',
    'vendor/lib64/libmtkcam_fwkutils.so',
    'vendor/lib64/libmtkcam_hwnode.so',
    'vendor/lib64/libmtkcam_hwutils.so',
    'vendor/lib64/libmtkcam_imem.so',
    'vendor/lib64/libmtkcam_imgbuf.so',
    'vendor/lib64/libmtkcam_mapping_mgr.so',
    'vendor/lib64/libmtkcam_metadata.so',
    'vendor/lib64/libmtkcam_metastore.so',
    'vendor/lib64/libmtkcam_mfb.so',
    'vendor/lib64/libmtkcam_modulefactory_aaa.so',
    'vendor/lib64/libmtkcam_modulefactory_custom.so',
    'vendor/lib64/libmtkcam_modulefactory_drv.so',
    'vendor/lib64/libmtkcam_modulefactory_utils.so',
    'vendor/lib64/libmtkcam_modulehelper.so',
    'vendor/lib64/libmtkcam_owe.so',
    'vendor/lib64/libmtkcam_pipeline.so',
    'vendor/lib64/libmtkcam_pipeline_fbm.so',
    'vendor/lib64/libmtkcam_pipelinemodel.so',
    'vendor/lib64/libmtkcam_pipelinemodel_adapter.so',
    'vendor/lib64/libmtkcam_pipelinemodel_capture.so',
    'vendor/lib64/libmtkcam_pipelinemodel_isp.so',
    'vendor/lib64/libmtkcam_pipelinemodel_session.so',
    'vendor/lib64/libmtkcam_pipelinemodel_utils.so',
    'vendor/lib64/libmtkcam_pipelinemodel_zsl.so',
    'vendor/lib64/libmtkcam_pipelinepolicy-aov.so',
    'vendor/lib64/libmtkcam_pipelinepolicy-security.so',
    'vendor/lib64/libmtkcam_pipelinepolicy-smvr.so',
    'vendor/lib64/libmtkcam_pipelinepolicy.so',
    'vendor/lib64/libmtkcam_pipelinepolicy_factory.so',
    'vendor/lib64/libmtkcam_prerelease.so',
    'vendor/lib64/libmtkcam_rsc.so',
    'vendor/lib64/libmtkcam_scenariorecorder.so',
    'vendor/lib64/libmtkcam_stdutils.so',
    'vendor/lib64/libmtkcam_streamutils.so',
    'vendor/lib64/libmtkcam_synchelper.so',
    'vendor/lib64/libmtkcam_sysutils.so',
    'vendor/lib64/libmtkcam_tuning_utils.so',
    'vendor/lib64/libmtkcam_ulog.so',
    'vendor/lib64/libmtkisp_metadata.so',
    'vendor/lib64/libneuron_runtime.5.so',
    'vendor/lib64/libremosaic_wrapper.so',
    'vendor/lib64/libremosaiclib.so',
    'vendor/lib64/libstereoinfoaccessor_vsdof.so',
    'vendor/lib64/libudf.so',
    'vendor/lib64/mtkcam/libmtkcam_streaminfo_plugin-p1stt.so',
    'vendor/lib64/vendor.mediatek.hardware.mmagent@1.0.so',
}

OPEN_CAMERA_DROPPED_DONOR_PATHS = {
    'vendor/lib64/mt6789/libmtkcam_grallocutils.so',
    'vendor/lib64/libmtkcam_grallocutils.so',
}

OPEN_GPU_DROPPED_STOCK_PATHS = {
    'vendor/lib64/libOpenCL.so',
}

OPEN_GPU_DROPPED_DONOR_PATHS = {
    'vendor/etc/mali_platform.config',
    'vendor/lib64/egl/mt6789/libGLES_mali.so',
    'vendor/lib64/egl/libGLES_mali.so',
    'vendor/lib64/hw/mt6789/vulkan.mali.so',
    'vendor/lib64/hw/vulkan.mali.so',
}

OPEN_GRALLOC_DROPPED_DONOR_PATHS = {
    'vendor/bin/hw/mt6789/android.hardware.graphics.allocator-V2-service-mediatek.mt6789',
    'vendor/bin/hw/android.hardware.graphics.allocator-V2-service-mediatek',
    'vendor/bin/hw/android.hardware.graphics.allocator-V2-service-mediatek.mt6789',
    'vendor/etc/gralloc/cam.xml',
    'vendor/etc/gralloc/dpu_aeu.xml',
    'vendor/etc/gralloc/gpu.xml',
    'vendor/etc/gralloc/vpu.xml',
    'vendor/etc/init/android.hardware.graphics.allocator-V2-service-mediatek.rc',
    'vendor/etc/vintf/manifest/manifest_allocator.xml',
    'vendor/etc/vintf/manifest/mapper.mediatek.xml',
    'vendor/lib64/hw/mt6789/android.hardware.graphics.allocator-V2-mediatek.so',
    'vendor/lib64/hw/android.hardware.graphics.allocator-V2-mediatek.so',
    'vendor/lib64/hw/mt6789/mapper.mediatek.so',
    'vendor/lib64/mt6789/arm.graphics-V5-ndk.so',
    'vendor/lib64/arm.graphics-V5-ndk.so',
    'vendor/lib64/vendor.mediatek.hardware.graphics-V1-ndk.so',
    'vendor/lib64/libgralloc_extra.so',
    'vendor/lib64/libgralloc_metadata.so',
    'vendor/lib64/libgralloctypes_mtk.so',
    'vendor/lib64/libgpud.so',
    'vendor/lib64/mt6789/libmtk_mali_user.so',
    'vendor/lib64/libmtk_mali_user.so',
}

OPEN_GRAPHICS_SHARED_DROPPED_DONOR_PATHS = {
    'vendor/lib64/libgpu_aux.so',
    'vendor/etc/cust_pq.xml',
    'vendor/etc/pq_flag.xml',
    'vendor/lib64/libblulight_defender.so',
    'vendor/lib64/libpqhdrmetaparser.so',
    'vendor/lib64/libpqsharememory.so',
    'vendor/lib64/libpqtuning.so',
    'vendor/lib64/libsdrparser.so',
    'vendor/lib64/mt6789/libaiselector.so',
    'vendor/lib64/libaiselector.so',
    'vendor/lib64/mt6789/libdpframework.so',
    'vendor/lib64/libdpframework.so',
    'vendor/lib64/mt6789/libmml.so',
    'vendor/lib64/libmml.so',
    'vendor/lib64/mt6789/libpq_cust_base.so',
    'vendor/lib64/libpq_cust_base.so',
    'vendor/lib64/mt6789/libpq_sec.so',
    'vendor/lib64/libpq_sec.so',
    'vendor/lib64/mt6789/libscltm.so',
    'vendor/lib64/libscltm.so',
    'vendor/lib64/vendor.mediatek.hardware.mmagent-V1-ndk.so',
    'vendor/lib64/vendor.mediatek.hardware.mms-V1-ndk.so',
    'vendor/lib64/vendor.mediatek.hardware.pq_aidl-V7-ndk.so',
}

OPEN_FUELGAUGE_DROPPED_STOCK_PATHS = {
    'vendor/bin/fuelgauged',
    'vendor/bin/fuelgauged_nvram',
    'vendor/etc/init/fuelgauged_init.rc',
    'vendor/etc/init/fuelgauged_nvram_init.rc',
    'vendor/lib64/libfgauge_gm30.so',
}

OPEN_VIDEO_SHIMS_DROPPED_DONOR_PATHS = {
    'vendor/lib64/libbwc.so',
    'vendor/lib64/libion_mtk.so',
    'vendor/lib64/libion_ulit.so',
}

OPEN_VCU_DROPPED_DONOR_PATHS = {
    'vendor/bin/mt6789/v3avpud-64b.mt6789',
    'vendor/bin/v3avpud-64b',
    'vendor/etc/init/v3avpud-64b.rc',
    'vendor/lib64/mt6789/libvpudv3a_vcodec.so',
    'vendor/lib64/libvpudv3a_vcodec.so',
    'vendor/lib64/mt6789/libvcodec_utility_v3a.so',
    'vendor/lib64/libvcodec_utility_v3a.so',
    'vendor/lib64/mt6789/libvcodecdrv_v3a.so',
    'vendor/lib64/libvcodecdrv_v3a.so',
}

OPEN_SPEECH_PARSER_DROPPED_STOCK_PATHS = {
    'vendor/lib64/libspeechparser_vendor.so',
    'vendor/lib64/libaudio_param_parser-vnd.so',
    'vendor/lib64/libaudiocustparam_vendor.so',
    'vendor/lib64/libaudioprimarydevicehalifclient.so',
}

def _env_flag(name: str) -> bool:
    return os.environ.get(name, '').strip().lower() == 'true'

open_hwc = _env_flag('MINDONE_OPEN_HWC')
open_connsys_wmt = _env_flag('MINDONE_OPEN_CONNSYS_WMT')
open_bt_vendor = _env_flag('MINDONE_OPEN_BT_VENDOR')
open_gnss_direct = _env_flag('MINDONE_OPEN_GNSS_DIRECT')
open_modem_plumbing = _env_flag('MINDONE_OPEN_MODEM_PLUMBING')
open_tee_ree = _env_flag('MINDONE_OPEN_TEE_REE')
open_fingerprint = _env_flag('MINDONE_OPEN_FINGERPRINT')
open_modem_boot = _env_flag('MINDONE_OPEN_MODEM_BOOT')
open_radio = _env_flag('MINDONE_OPEN_RADIO')
open_vowifi = _env_flag('MINDONE_OPEN_VOWIFI')
open_fuelgauge = _env_flag('MINDONE_OPEN_FUELGAUGE')
open_video_shims = _env_flag('MINDONE_OPEN_VIDEO_SHIMS')
open_vcu = _env_flag('MINDONE_OPEN_VCU')
open_speech_parser = _env_flag('MINDONE_OPEN_SPEECH_PARSER')
open_camera = os.environ.get('MINDONE_OPEN_CAMERA', '').strip().lower() == 'open'
open_gpu = os.environ.get('MINDONE_OPEN_GPU', '').strip().lower() == 'panfrost'
open_gralloc = os.environ.get('MINDONE_OPEN_GRALLOC', '').strip().lower() == 'minigbm'

open_stock_drops = set()
open_donor_drops = set()
if open_hwc:
    open_donor_drops.update(OPEN_HWC_DROPPED_DONOR_PATHS)
if open_connsys_wmt:
    open_stock_drops.update(OPEN_CONNSYS_WMT_DROPPED_STOCK_PATHS)
    namespace_imports.append('device/ikko/mindone/connsys-wmt')
    lib_fixups = {
        **lib_fixups,
        'libconnfem': lambda lib, partition, *args, **kwargs: 'libconnfem_open',
    }
if open_bt_vendor:
    open_stock_drops.update(OPEN_BT_VENDOR_DROPPED_STOCK_PATHS)
if open_gnss_direct:
    open_stock_drops.update(OPEN_GNSS_DIRECT_DROPPED_STOCK_PATHS)
if open_modem_plumbing:
    open_stock_drops.update(OPEN_MODEM_PLUMBING_DROPPED_STOCK_PATHS)
    open_donor_drops.update(OPEN_MODEM_PLUMBING_DROPPED_DONOR_PATHS)
if open_tee_ree:
    open_stock_drops.update(OPEN_TEE_REE_DROPPED_STOCK_PATHS)
    namespace_imports.append('device/ikko/mindone/trustkernel-ree')
    lib_fixups = {
        **lib_fixups,
        'libteec': lambda lib, partition, *args, **kwargs: 'libteec_open',
    }
if open_fingerprint:
    open_stock_drops.update(OPEN_FINGERPRINT_DROPPED_STOCK_PATHS)
if open_modem_boot:
    open_stock_drops.update(OPEN_MODEM_BOOT_DROPPED_STOCK_PATHS)
if open_radio:
    open_donor_drops.update(OPEN_RADIO_DROPPED_DONOR_PATHS)
if open_vowifi:
    open_stock_drops.update(OPEN_VOWIFI_DROPPED_STOCK_PATHS)
if open_fuelgauge:
    open_stock_drops.update(OPEN_FUELGAUGE_DROPPED_STOCK_PATHS)
if open_video_shims:
    open_donor_drops.update(OPEN_VIDEO_SHIMS_DROPPED_DONOR_PATHS)
    namespace_imports.append('device/ikko/mindone/ion-open')
    lib_fixups = {
        **lib_fixups,
        'libion_mtk': lambda lib, partition, *args, **kwargs: 'libion_mtk_open',
    }
if open_vcu:
    open_donor_drops.update(OPEN_VCU_DROPPED_DONOR_PATHS)
if open_speech_parser:
    open_stock_drops.update(OPEN_SPEECH_PARSER_DROPPED_STOCK_PATHS)
if open_camera:
    open_stock_drops.update(OPEN_CAMERA_DROPPED_STOCK_PATHS)
    open_donor_drops.update(OPEN_CAMERA_DROPPED_DONOR_PATHS)
if open_gpu:
    open_stock_drops.update(OPEN_GPU_DROPPED_STOCK_PATHS)
    open_donor_drops.update(OPEN_GPU_DROPPED_DONOR_PATHS)
if open_gralloc:
    open_donor_drops.update(OPEN_GRALLOC_DROPPED_DONOR_PATHS)
if open_hwc and open_gralloc:
    open_donor_drops.update(OPEN_GRAPHICS_SHARED_DROPPED_DONOR_PATHS)
    open_stock_drops.add('vendor/lib64/libpq_prot.so')
if open_modem_plumbing and open_modem_boot:
    open_stock_drops.add('vendor/lib64/libsysenv.so')
if open_modem_plumbing and open_radio:
    open_donor_drops.update({
        'vendor/lib64/libmtkrillog.so',
        'vendor/lib64/libmtkproperty.so',
        'vendor/lib64/vendor.mediatek.hardware.netdagent-V1-ndk.so',
    })
if open_vcu and open_camera and open_fuelgauge:
    open_donor_drops.update({
        'vendor/lib64/mt6789/libmtk_drvb.so',
        'vendor/lib64/libmtk_drvb.so',
    })

donor_paths = set()
donor_entries = {}
donor_lines = {}
donor_dropped = set()
retired_paths = set()
donors = []
DONORS = {
    'a075f': ('MINDONE_DONOR_A075F_ROOT', 'MINDONE_DONOR_GROUPS', 'graphics,radio,video,drm,connsys'),
    'x6853': ('MINDONE_DONOR_X6853_ROOT', 'MINDONE_DONOR_X6853_GROUPS', 'ims'),
    'lenovo-tb351fu': ('MINDONE_DONOR_LENOVO_TB351FU_ROOT',
                     'MINDONE_DONOR_LENOVO_TB351FU_GROUPS', 'video'),
}
donor_roots = {}
donor_groups = []
for donor, (root_variable, groups_variable, default) in DONORS.items():
    root = os.environ.get(root_variable)
    donor_roots[donor] = Path(root).expanduser().absolute() if root else None
    groups = [group.strip() for group in (os.environ.get(groups_variable) or default).split(',')]
    groups = [group for group in groups if group]
    if len(groups) != len(set(groups)):
        raise ValueError(f'Duplicate donor group in {groups_variable}')
    donor_groups.extend((donor, group) for group in sorted(groups))
if {group for donor, group in donor_groups if donor == 'a075f'} != {'graphics', 'radio', 'video', 'drm', 'connsys'}:
    raise ValueError('The paired ROM requires MINDONE_DONOR_GROUPS=graphics,radio,video,drm,connsys')
if {group for donor, group in donor_groups if donor == 'lenovo-tb351fu'} != {'video'}:
    raise ValueError('The paired ROM requires MINDONE_DONOR_LENOVO_TB351FU_GROUPS=video')
if {group for donor, group in donor_groups if donor == 'x6853'} != {'ims'}:
    raise ValueError('The 64-bit-only ROM requires MINDONE_DONOR_X6853_GROUPS=ims')
for donor, group in donor_groups:
    base = Path(__file__).parent / f'proprietary-files-donor-{donor}-{group}'
    parsed = []
    selected_lines = []
    group_paths = set()
    for line in base.with_suffix('.txt').read_text().splitlines():
        if not line.strip() or line.lstrip().startswith('#'):
            continue
        file = File(line)
        paths = installed_paths(file)
        for value in paths | {file.src}:
            checked_path(value)
        if open_donor_drops and (paths & open_donor_drops):
            if not paths <= open_donor_drops:
                raise ValueError(f'Partial open-HAL donor drop: {sorted(paths)}')
            donor_dropped.update(paths)
            continue
        if group_paths & paths:
            raise ValueError(f'Duplicate donor group path: {file.dst}')
        group_paths.update(paths)
        if donor_paths & paths:
            if all(donor_entries.get(path) == line for path in paths):
                continue
            raise ValueError(f'Duplicate donor install path: {file.dst}')
        donor_paths.update(paths)
        donor_entries.update({path: line for path in paths})
        if not file.hash or not re.fullmatch('[0-9a-f]{40}', file.hash):
            raise ValueError(f'Missing SHA-1 pin: {line}')
        if file.args.keys() - {FileArgs.SYMLINK, FileArgs.FIX_SONAME,
                               FileArgs.MODULE, FileArgs.MODULE_SUFFIX}:
            raise ValueError(f'Unreviewed donor flags: {line}')
        if file.fixup_hash and not re.fullmatch('[0-9a-f]{40}', file.fixup_hash):
            raise ValueError(f'Invalid post-fixup pin: {line}')
        fixed = FileArgs.FIX_SONAME in file.args or file.dst in DONOR_FIXUPS
        if fixed and not file.fixup_hash:
            raise ValueError(f'Missing post-fixup pin: {line}')
        if file.fixup_hash and not fixed:
            raise ValueError(f'Unexpected post-fixup pin: {line}')
        parsed.append(file)
        selected_lines.append(line)
    group_retirements = set()
    for line in base.with_suffix('.retire.txt').read_text().splitlines():
        if not line.strip() or line.lstrip().startswith('#'):
            continue
        retirement = File(line.strip())
        checked_path(retirement.src)
        value = checked_path(retirement.dst)
        if value in group_retirements or value in retired_paths:
            raise ValueError(f'Duplicate stock retirement: {value}')
        group_retirements.add(value)
    retired_paths.update(group_retirements)
    donors.append((donor, group, parsed))
    donor_lines[base.with_suffix('.txt').name] = selected_lines

def firmware_file_matches(path: Path, spec: dict) -> bool:
    if not path.is_file() or path.stat().st_size != spec['size']:
        return False
    digest = sha256()
    with path.open('rb') as handle:
        while chunk := handle.read(1048576):
            digest.update(chunk)
    return digest.hexdigest() == spec['sha256']


def verify_firmware_file(path: Path, spec: dict, name: str) -> None:
    if not path.is_file():
        raise ValueError(f'Missing firmware image for {name}: {path}')
    actual_size = path.stat().st_size
    if actual_size != spec['size']:
        raise ValueError(f'Firmware size mismatch for {name}: got {actual_size}, expected {spec["size"]}')
    digest = sha256()
    with path.open('rb') as handle:
        while chunk := handle.read(1048576):
            digest.update(chunk)
    actual_sha = digest.hexdigest()
    if actual_sha != spec['sha256']:
        raise ValueError(f'Firmware SHA-256 mismatch for {name}: got {actual_sha}, expected {spec["sha256"]}')


def load_firmware_set(directory: Path) -> dict:
    manifest_path = directory / 'firmware-set.json'
    if not manifest_path.is_file():
        raise ValueError(f'Missing firmware-set.json in {directory}')
    data = json.loads(manifest_path.read_text())
    replaced = data.get('replaced')
    unchanged = data.get('unchanged')
    if not isinstance(replaced, dict) or not isinstance(unchanged, dict):
        raise ValueError(f'Invalid firmware-set.json structure in {manifest_path}')
    overlap = set(replaced) & set(unchanged)
    if overlap:
        raise ValueError(f'Firmware entries listed in both replaced and unchanged: {sorted(overlap)}')
    declared = set()
    fw_list = Path(__file__).parent / 'proprietary-firmware.txt'
    for line in fw_list.read_text().splitlines():
        item = line.strip()
        if not item or item.startswith('#'):
            continue
        declared.add(item.split(';', 1)[0])
    combined = set(replaced) | set(unchanged)
    if combined != declared:
        raise ValueError(f'firmware-set.json mismatch against proprietary-firmware.txt: '
                         f'missing={sorted(declared - combined)} extra={sorted(combined - declared)}')
    for section in (replaced, unchanged):
        for name, spec in section.items():
            if not isinstance(spec, dict) or not isinstance(spec.get('size'), int) or spec['size'] <= 0:
                raise ValueError(f'Invalid size for firmware entry {name}')
            if not isinstance(spec.get('sha256'), str) or not re.fullmatch('[0-9a-f]{64}', spec['sha256']):
                raise ValueError(f'Invalid SHA-256 for firmware entry {name}')
    return {'replaced': replaced, 'unchanged': unchanged}


firmware_set_env = os.environ.get('MINDONE_FIRMWARE_SET')
firmware_set_dir = Path(firmware_set_env).expanduser().absolute() if firmware_set_env else None
firmware_set = load_firmware_set(firmware_set_dir) if firmware_set_dir is not None else None

include_firmware = (
    os.environ.get('MINDONE_COMMUNITY_BUILD', '').lower() != 'true'
    and os.environ.get('MINDONE_NO_FIRMWARE', '') != '1'
)
if open_donor_drops and donors and donor_dropped != open_donor_drops:
    raise ValueError('Open-HAL flags did not drop every expected donor path: '
                     f'{sorted(open_donor_drops - donor_dropped)}')

module_type = MindoneModule if donors else ExtractUtilsModule
module = module_type(
    'mindone',
    'ikko',
    blob_fixups=blob_fixups,
    lib_fixups=lib_fixups,
    namespace_imports=namespace_imports,
    add_firmware_proprietary_file=include_firmware,
    skip_main_proprietary_file=bool(donors),
)

if donors:
    stock = StockFile(str(Path(__file__).parent / 'proprietary-files.txt'))
    module.proprietary_files.insert(0, stock)
    for donor, group, _ in donors:
        module.add_proprietary_file(
            f'proprietary-files-donor-{donor}-{group}.txt',
            vendor_rel_sub_path=f'donor-{donor}/{group}',
        )

if __name__ == '__main__':
    utils = ExtractUtils.device(module)
    utils.run()
