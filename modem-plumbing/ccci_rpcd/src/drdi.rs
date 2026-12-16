// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#![forbid(unsafe_code)]

use crate::rpc_wire::{FS_NO_ERROR, FS_NO_FEATURE, FS_PARAM_ERROR};
use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use std::path::Path;

pub const AMMS_REQUEST_LEN: usize = 0xBC;
pub const AMMS_RESPONSE_LEN: usize = 8;
pub const AMMS_CMD_INIT: u8 = 1;
pub const AMMS_CMD_COPY: u8 = 2;
pub const AMMS_INIT_VERSION: u8 = 3;
pub const AMMS_COPY_VERSION: u8 = 1;
pub const AMMS_MAX_SETS: usize = 15;
pub const BANK4_DRDI_SMEM_SIZE: usize = 0x10000;

pub const MKIMG_MAGIC: u32 = 0x5888_1688;
pub const MKIMG_EXT_MAGIC: u32 = 0x5889_1689;
pub const MKIMG_HEADER_SIZE: usize = 512;
pub const MKIMG_NAME_SIZE: usize = 32;
pub const MKIMG_MAX_SECTIONS: usize = 64;
pub const MAX_MD1DRDI_BYTES: usize = 64 * 1024 * 1024;
pub const DEFAULT_MD1IMG_PREFIX: &str = "/dev/block/by-name/md1img";
pub const MD1DRDI_SECTION_NAME: &str = "md1drdi";

pub const AMMS_STATUS_OK: u8 = 0x00;
pub const AMMS_STATUS_RANGE_ERR: u8 = 0xFE;
pub const AMMS_STATUS_FAIL: u8 = 0xFF;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct AmmsResponse {
    pub status: u8,
    pub seq_id: u8,
    pub reserved: u16,
    pub version: u8,
    pub copy_status: u8,
    pub drdi_info_status: u8,
    pub pad: u8,
}

impl AmmsResponse {
    pub fn failure(seq_id: u8) -> Self {
        Self {
            status: AMMS_STATUS_FAIL,
            seq_id,
            reserved: 0,
            version: 0,
            copy_status: 0,
            drdi_info_status: AMMS_STATUS_FAIL,
            pad: 0,
        }
    }

    pub fn to_bytes(self) -> [u8; AMMS_RESPONSE_LEN] {
        let rsv = self.reserved.to_le_bytes();
        [
            self.status,
            self.seq_id,
            rsv[0],
            rsv[1],
            self.version,
            self.copy_status,
            self.drdi_info_status,
            self.pad,
        ]
    }
}

pub trait DrdiBackend {
    fn handle(&mut self, request: &[u8]) -> (i32, AmmsResponse);
}

#[derive(Default)]
pub struct NoFeatureDrdi;

impl DrdiBackend for NoFeatureDrdi {
    fn handle(&mut self, request: &[u8]) -> (i32, AmmsResponse) {
        let seq_id = request.get(1).copied().unwrap_or(0);
        if request.len() != AMMS_REQUEST_LEN {
            return (FS_PARAM_ERROR, AmmsResponse::failure(seq_id));
        }
        (FS_NO_FEATURE, AmmsResponse::failure(seq_id))
    }
}

pub trait DrdiSmem {
    fn len(&self) -> usize;
    fn is_empty(&self) -> bool {
        self.len() == 0
    }
    fn write_at(&mut self, offset: usize, data: &[u8]) -> bool;
}

impl DrdiSmem for Vec<u8> {
    fn len(&self) -> usize {
        Vec::len(self)
    }

    fn write_at(&mut self, offset: usize, data: &[u8]) -> bool {
        let Some(end) = offset.checked_add(data.len()) else {
            return false;
        };
        if end > self.len() {
            return false;
        }
        self[offset..end].copy_from_slice(data);
        true
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct MkimgSection {
    pub offset: u64,
    pub size: u64,
}

fn read_le_u32(buf: &[u8], offset: usize) -> Option<u32> {
    let s = buf.get(offset..offset + 4)?;
    Some(u32::from_le_bytes([s[0], s[1], s[2], s[3]]))
}

pub fn find_mkimg_section<R: Read + Seek>(reader: &mut R, target_name: &str) -> Option<MkimgSection> {
    let mut cursor: u64 = 0;
    let mut hdr = [0u8; MKIMG_HEADER_SIZE];
    for _ in 0..MKIMG_MAX_SECTIONS {
        reader.seek(SeekFrom::Start(cursor)).ok()?;
        reader.read_exact(&mut hdr).ok()?;
        let magic = read_le_u32(&hdr, 0)?;
        if magic != MKIMG_MAGIC {
            return None;
        }
        let dsize = read_le_u32(&hdr, 4)?;
        let raw_name = &hdr[8..8 + MKIMG_NAME_SIZE];
        let name_end = raw_name
            .iter()
            .position(|&b| b == 0)
            .unwrap_or(raw_name.len());
        let name = std::str::from_utf8(&raw_name[..name_end]).ok()?;
        let ext_magic = read_le_u32(&hdr, 48)?;
        let has_ext = ext_magic == MKIMG_EXT_MAGIC;
        let hdr_size = if has_ext {
            let raw = read_le_u32(&hdr, 52)? as usize;
            if !(MKIMG_HEADER_SIZE..=4096).contains(&raw) {
                return None;
            }
            raw as u64
        } else {
            MKIMG_HEADER_SIZE as u64
        };
        let dsize_extend = if has_ext { read_le_u32(&hdr, 72)? } else { 0 };
        let full_size = u64::from(dsize) | (u64::from(dsize_extend) << 32);
        let data_offset = cursor.checked_add(hdr_size)?;
        if name == target_name {
            return Some(MkimgSection {
                offset: data_offset,
                size: full_size,
            });
        }
        let list_end = if has_ext { read_le_u32(&hdr, 64)? } else { 0 };
        if list_end != 0 {
            return None;
        }
        let align_raw = if has_ext { read_le_u32(&hdr, 68)? } else { 16 };
        let align = if align_raw > 0 && align_raw.is_power_of_two() {
            u64::from(align_raw)
        } else {
            16
        };
        let aligned_size = full_size.checked_add(align - 1)? & !(align - 1);
        cursor = data_offset.checked_add(aligned_size)?;
    }
    None
}

pub fn read_mkimg_section<R: Read + Seek>(
    reader: &mut R,
    target_name: &str,
    max_bytes: usize,
) -> Option<Vec<u8>> {
    let section = find_mkimg_section(reader, target_name)?;
    let size = usize::try_from(section.size).ok()?;
    if size == 0 || size > max_bytes {
        return None;
    }
    reader.seek(SeekFrom::Start(section.offset)).ok()?;
    let mut data = vec![0u8; size];
    reader.read_exact(&mut data).ok()?;
    Some(data)
}

pub fn read_md1drdi_from_path(path: &Path) -> Option<Vec<u8>> {
    let mut file = File::open(path).ok()?;
    read_mkimg_section(&mut file, MD1DRDI_SECTION_NAME, MAX_MD1DRDI_BYTES)
}

pub struct MappedDrdi<S: DrdiSmem> {
    image: Vec<u8>,
    smem: S,
    set_total_num: usize,
    copied: bool,
}

impl<S: DrdiSmem> MappedDrdi<S> {
    pub fn new(image: Vec<u8>, smem: S) -> Self {
        Self {
            image,
            smem,
            set_total_num: 0,
            copied: false,
        }
    }

    pub fn smem_ref(&self) -> &S {
        &self.smem
    }

    fn read_u32(buf: &[u8], off: usize) -> Option<u32> {
        let s = buf.get(off..off + 4)?;
        Some(u32::from_le_bytes([s[0], s[1], s[2], s[3]]))
    }

    fn handle_init(&mut self, request: &[u8], seq_id: u8) -> (i32, AmmsResponse) {
        let version = request[4];
        let set_count = usize::from(request[5]);
        let mut resp = AmmsResponse {
            status: AMMS_STATUS_FAIL,
            seq_id,
            reserved: 0,
            version: AMMS_INIT_VERSION,
            copy_status: 0,
            drdi_info_status: AMMS_STATUS_FAIL,
            pad: 0,
        };
        if version != AMMS_INIT_VERSION || set_count > AMMS_MAX_SETS {
            return (FS_PARAM_ERROR, resp);
        }
        for i in 0..set_count {
            let base = 8 + i * 8;
            let Some(start) = Self::read_u32(request, base) else {
                return (FS_PARAM_ERROR, resp);
            };
            let Some(size) = Self::read_u32(request, base + 4) else {
                return (FS_PARAM_ERROR, resp);
            };
            let Some(end) = (start as usize).checked_add(size as usize) else {
                resp.status = AMMS_STATUS_RANGE_ERR;
                return (FS_PARAM_ERROR, resp);
            };
            if end > self.image.len() {
                resp.status = AMMS_STATUS_RANGE_ERR;
                return (FS_PARAM_ERROR, resp);
            }
        }
        self.set_total_num = set_count;
        resp.status = AMMS_STATUS_OK;
        resp.copy_status = if self.copied { AMMS_STATUS_FAIL } else { 0 };
        resp.drdi_info_status = AMMS_STATUS_OK;
        (FS_NO_ERROR, resp)
    }

    fn handle_copy(&mut self, request: &[u8], seq_id: u8) -> (i32, AmmsResponse) {
        let version = request[4];
        let mut resp = AmmsResponse {
            status: AMMS_STATUS_FAIL,
            seq_id,
            reserved: 0,
            version: if version == AMMS_COPY_VERSION {
                0
            } else {
                AMMS_STATUS_FAIL
            },
            copy_status: 0,
            drdi_info_status: 0,
            pad: 0,
        };
        if self.copied {
            resp.status = AMMS_STATUS_OK;
            return (FS_NO_ERROR, resp);
        }
        let smem_limit = self.smem.len().min(BANK4_DRDI_SMEM_SIZE);
        let mut descriptors = Vec::with_capacity(self.set_total_num);
        for i in 0..self.set_total_num {
            let base = 8 + i * 12;
            let Some(src_off) = Self::read_u32(request, base) else {
                return (FS_PARAM_ERROR, resp);
            };
            let Some(dst_off) = Self::read_u32(request, base + 4) else {
                return (FS_PARAM_ERROR, resp);
            };
            let Some(len) = Self::read_u32(request, base + 8) else {
                return (FS_PARAM_ERROR, resp);
            };
            let len_u = len as usize;
            if len_u == 0 {
                continue;
            }
            if len_u > BANK4_DRDI_SMEM_SIZE {
                return (FS_PARAM_ERROR, resp);
            }
            let Some(src_end) = (src_off as usize).checked_add(len_u) else {
                return (FS_PARAM_ERROR, resp);
            };
            let Some(dst_end) = (dst_off as usize).checked_add(len_u) else {
                return (FS_PARAM_ERROR, resp);
            };
            if src_end > self.image.len() || dst_end > smem_limit {
                return (FS_PARAM_ERROR, resp);
            }
            descriptors.push((src_off as usize, dst_off as usize, len_u));
        }
        for (src_off, dst_off, len_u) in descriptors {
            if !self
                .smem
                .write_at(dst_off, &self.image[src_off..src_off + len_u])
            {
                return (FS_PARAM_ERROR, resp);
            }
        }
        if version == AMMS_COPY_VERSION {
            self.copied = true;
        }
        resp.status = AMMS_STATUS_OK;
        (FS_NO_ERROR, resp)
    }
}

impl<S: DrdiSmem> DrdiBackend for MappedDrdi<S> {
    fn handle(&mut self, request: &[u8]) -> (i32, AmmsResponse) {
        let seq_id = request.get(1).copied().unwrap_or(0);
        if request.len() != AMMS_REQUEST_LEN {
            return (FS_PARAM_ERROR, AmmsResponse::failure(seq_id));
        }
        match request[0] {
            AMMS_CMD_INIT => self.handle_init(request, seq_id),
            AMMS_CMD_COPY => self.handle_copy(request, seq_id),
            _ => (FS_PARAM_ERROR, AmmsResponse::failure(seq_id)),
        }
    }
}

pub struct ReadOnlyMemoryDrdi {
    inner: MappedDrdi<Vec<u8>>,
}

impl ReadOnlyMemoryDrdi {
    pub fn new(image: Vec<u8>, smem_size: usize) -> Self {
        let bounded = smem_size.min(BANK4_DRDI_SMEM_SIZE);
        Self {
            inner: MappedDrdi::new(image, vec![0u8; bounded]),
        }
    }

    pub fn smem(&self) -> &[u8] {
        self.inner.smem_ref()
    }
}

impl DrdiBackend for ReadOnlyMemoryDrdi {
    fn handle(&mut self, request: &[u8]) -> (i32, AmmsResponse) {
        self.inner.handle(request)
    }
}
