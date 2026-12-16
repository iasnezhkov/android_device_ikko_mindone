// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use std::fs::{self, OpenOptions};
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};

use crate::abi::{
    MmcIocCmd, TkRpmbArg, MINDONE_TK_RPMB_IOCTL_GET_WC, MINDONE_TK_RPMB_IOCTL_READ_DATA,
    MINDONE_TK_RPMB_IOCTL_WRITE_DATA, RPMB_DEV_INFO_SIZE, RPMB_FRAME_SIZE, RPMB_MSG_GET_WRITE_COUNTER,
    RPMB_MSG_PROGRAM_KEY, RPMB_MSG_READ_DATA, RPMB_MSG_RESULT_READ, RPMB_MSG_WRITE_DATA,
    RPMB_REQ_HEADER_SIZE, TEE_ERROR_BAD_PARAMETERS, TEE_ERROR_BAD_STATE, TEE_ERROR_GENERIC,
    TEE_ERROR_NOT_SUPPORTED, TEE_ERROR_SHORT_BUFFER, TEE_RPMB_GET_DEV_INFO,
    TEE_RPMB_GET_WRITE_COUNTER, TEE_RPMB_PROGRAM_KEY, TEE_RPMB_READ_DATA, TEE_RPMB_WRITE_DATA,
    TEE_SUCCESS,
};

const MMC_SEND_EXT_CSD: u32 = 8;
const MMC_READ_MULTIPLE_BLOCK: u32 = 18;
const MMC_WRITE_MULTIPLE_BLOCK: u32 = 25;
const MMC_RPMB_FLAGS: u32 = 0x00B5;
const MMC_WRITE_FLAG_RELIABLE: i32 = (1u32 | (1u32 << 31)) as i32;
const EXT_CSD_RPMB_SIZE_MULT: usize = 168;
const EXT_CSD_REL_WR_SEC_C: usize = 222;
const RPMB_RETRY_COUNT: usize = 3;
const RPMB_RETRY_DELAY_MS: u64 = 500;
const SDRPMB_HEADER_SIZE: usize = 12;
const SDRPMB_BLOCK_SIZE: usize = 1024;
const SDRPMB_MAX_BLOCKS: u32 = 1024;
const SDRPMB_CMD_WRITE: u32 = 1;
const SDRPMB_CMD_READ: u32 = 2;

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct RpmbRelWrInfo {
    pub reserved: [u8; 12],
    pub rel_wr_sec_c: u32,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RpmbBackendKind {
    Proprietary,
    Emmc,
}

pub trait RpmbIo {
    fn ioctl_get_rel_wr_count(&mut self, info: &mut RpmbRelWrInfo) -> Result<(), i32>;
    fn ioctl_mmc_cmd(&mut self, cmd: &mut MmcIocCmd) -> Result<(), i32>;
    fn ioctl_mmc_multi(&mut self, cmds: &mut [MmcIocCmd]) -> Result<(), i32>;
    fn ioctl_tk_frames(&mut self, req: u64, arg: &mut TkRpmbArg) -> Result<(), i32>;
    fn read_sysfs_cid(&self, dev_name: &str) -> Option<Vec<u8>>;
    fn sleep_ms(&self, ms: u64);
}

pub struct RpmbHandler<I: RpmbIo> {
    dev_path: String,
    kind: RpmbBackendKind,
    io: I,
}

impl<I: RpmbIo> RpmbHandler<I> {
    pub fn init(dev_path: String, mut io: I) -> Result<Self, u32> {
        if dev_path.is_empty() || dev_path.len() >= 256 {
            return Err(TEE_ERROR_BAD_PARAMETERS);
        }
        let mut rel_info = RpmbRelWrInfo::default();
        if io.ioctl_get_rel_wr_count(&mut rel_info).is_ok() {
            return Ok(Self {
                dev_path,
                kind: RpmbBackendKind::Proprietary,
                io,
            });
        }
        let mut ext_csd = [0u8; RPMB_FRAME_SIZE];
        let mut mcmd = MmcIocCmd {
            write_flag: 0,
            is_acmd: 0,
            opcode: MMC_SEND_EXT_CSD,
            arg: 0,
            response: [0; 4],
            flags: MMC_RPMB_FLAGS,
            blksz: RPMB_FRAME_SIZE as u32,
            blocks: 1,
            postsleep_min_us: 0,
            postsleep_max_us: 0,
            data_timeout_ns: 0,
            cmd_timeout_ms: 0,
            data_ptr: ext_csd.as_mut_ptr() as u64,
        };
        if io.ioctl_mmc_cmd(&mut mcmd).is_ok() {
            return Ok(Self {
                dev_path,
                kind: RpmbBackendKind::Emmc,
                io,
            });
        }
        Err(TEE_ERROR_GENERIC)
    }

    pub fn backend_kind(&self) -> RpmbBackendKind {
        self.kind
    }

    pub fn io_mut(&mut self) -> &mut I {
        &mut self.io
    }

    pub fn handle(&mut self, buf: &mut [u8]) -> u32 {
        if buf.len() < RPMB_REQ_HEADER_SIZE {
            return TEE_ERROR_SHORT_BUFFER;
        }
        let cmd = u16::from_le_bytes([buf[0], buf[1]]);
        match cmd {
            TEE_RPMB_GET_DEV_INFO => self.handle_get_dev_info(buf),
            TEE_RPMB_PROGRAM_KEY | TEE_RPMB_GET_WRITE_COUNTER => self.handle_single_frame(buf),
            TEE_RPMB_WRITE_DATA => self.handle_write_data(buf),
            TEE_RPMB_READ_DATA => self.handle_read_data(buf),
            _ => TEE_ERROR_NOT_SUPPORTED,
        }
    }

    fn handle_get_dev_info(&mut self, buf: &mut [u8]) -> u32 {
        if buf.len() - RPMB_REQ_HEADER_SIZE < RPMB_DEV_INFO_SIZE {
            return TEE_ERROR_SHORT_BUFFER;
        }
        let cid = match self.read_cid() {
            Ok(c) => c,
            Err(code) => return code,
        };
        let (size_mult, rel_wr_sec_c) = match self.read_geometry() {
            Ok(pair) => pair,
            Err(code) => return code,
        };
        let out = &mut buf[RPMB_REQ_HEADER_SIZE..RPMB_REQ_HEADER_SIZE + RPMB_DEV_INFO_SIZE];
        out[0..16].copy_from_slice(&cid);
        out[16] = size_mult;
        out[17] = rel_wr_sec_c;
        out[18] = 0;
        TEE_SUCCESS
    }

    fn read_cid(&self) -> Result<[u8; 16], u32> {
        let dev_name = match self.dev_path.rsplit_once('/') {
            Some((_, name)) if !name.is_empty() => name,
            _ => return Err(TEE_ERROR_BAD_STATE),
        };
        match self.io.read_sysfs_cid(dev_name) {
            None => Ok([0u8; 16]),
            Some(bytes) => parse_cid_hex(&bytes).ok_or(TEE_ERROR_GENERIC),
        }
    }

    fn read_geometry(&mut self) -> Result<(u8, u8), u32> {
        match self.kind {
            RpmbBackendKind::Proprietary => {
                let mut info = RpmbRelWrInfo::default();
                if self.io.ioctl_get_rel_wr_count(&mut info).is_err() {
                    return Err(TEE_ERROR_GENERIC);
                }
                Ok((0, info.rel_wr_sec_c as u8))
            }
            RpmbBackendKind::Emmc => {
                let mut ext_csd = [0u8; RPMB_FRAME_SIZE];
                let mut mcmd = MmcIocCmd {
                    write_flag: 0,
                    is_acmd: 0,
                    opcode: MMC_SEND_EXT_CSD,
                    arg: 0,
                    response: [0; 4],
                    flags: MMC_RPMB_FLAGS,
                    blksz: RPMB_FRAME_SIZE as u32,
                    blocks: 1,
                    postsleep_min_us: 0,
                    postsleep_max_us: 0,
                    data_timeout_ns: 0,
                    cmd_timeout_ms: 0,
                    data_ptr: ext_csd.as_mut_ptr() as u64,
                };
                if self.io.ioctl_mmc_cmd(&mut mcmd).is_err() {
                    return Err(TEE_ERROR_GENERIC);
                }
                Ok((ext_csd[EXT_CSD_RPMB_SIZE_MULT], ext_csd[EXT_CSD_REL_WR_SEC_C]))
            }
        }
    }

    fn handle_single_frame(&mut self, buf: &mut [u8]) -> u32 {
        if buf.len() < RPMB_REQ_HEADER_SIZE + RPMB_FRAME_SIZE * 2 {
            return TEE_ERROR_SHORT_BUFFER;
        }
        let mut req = [0u8; RPMB_FRAME_SIZE];
        req.copy_from_slice(&buf[RPMB_REQ_HEADER_SIZE..RPMB_REQ_HEADER_SIZE + RPMB_FRAME_SIZE]);
        let resp =
            &mut buf[RPMB_REQ_HEADER_SIZE + RPMB_FRAME_SIZE..RPMB_REQ_HEADER_SIZE + RPMB_FRAME_SIZE * 2];
        match self.transfer_frames(&req, resp, 1) {
            Ok(()) => TEE_SUCCESS,
            Err(_) => TEE_ERROR_GENERIC,
        }
    }

    fn handle_write_data(&mut self, buf: &mut [u8]) -> u32 {
        if buf.len() < RPMB_REQ_HEADER_SIZE + RPMB_FRAME_SIZE * 2 {
            return TEE_ERROR_SHORT_BUFFER;
        }
        let payload_len = buf.len() - RPMB_REQ_HEADER_SIZE;
        if (payload_len & (RPMB_FRAME_SIZE - 1)) != 0 {
            return TEE_ERROR_BAD_PARAMETERS;
        }
        let req_bytes = payload_len - RPMB_FRAME_SIZE;
        if req_bytes > RPMB_FRAME_SIZE {
            return TEE_ERROR_NOT_SUPPORTED;
        }
        let mut req = [0u8; RPMB_FRAME_SIZE];
        req.copy_from_slice(&buf[RPMB_REQ_HEADER_SIZE..RPMB_REQ_HEADER_SIZE + RPMB_FRAME_SIZE]);
        let resp_off = buf.len() - RPMB_FRAME_SIZE;
        for _ in 0..RPMB_RETRY_COUNT {
            if self.transfer_frames(&req, &mut buf[resp_off..], 1).is_ok() {
                return TEE_SUCCESS;
            }
            self.io.sleep_ms(RPMB_RETRY_DELAY_MS);
        }
        TEE_ERROR_GENERIC
    }

    fn handle_read_data(&mut self, buf: &mut [u8]) -> u32 {
        if buf.len() < RPMB_REQ_HEADER_SIZE + RPMB_FRAME_SIZE * 2 {
            return TEE_ERROR_SHORT_BUFFER;
        }
        let resp_bytes = buf.len() - RPMB_REQ_HEADER_SIZE - RPMB_FRAME_SIZE;
        if (resp_bytes & (RPMB_FRAME_SIZE - 1)) != 0 {
            return TEE_ERROR_BAD_PARAMETERS;
        }
        let blk_cnt = (resp_bytes / RPMB_FRAME_SIZE) as u32;
        let mut req = [0u8; RPMB_FRAME_SIZE];
        req.copy_from_slice(&buf[RPMB_REQ_HEADER_SIZE..RPMB_REQ_HEADER_SIZE + RPMB_FRAME_SIZE]);
        let resp_off = RPMB_REQ_HEADER_SIZE + RPMB_FRAME_SIZE;
        for _ in 0..RPMB_RETRY_COUNT {
            if self
                .transfer_frames(&req, &mut buf[resp_off..], blk_cnt)
                .is_ok()
            {
                return TEE_SUCCESS;
            }
            self.io.sleep_ms(RPMB_RETRY_DELAY_MS);
        }
        TEE_ERROR_GENERIC
    }

    fn transfer_frames(
        &mut self,
        req: &[u8; RPMB_FRAME_SIZE],
        resp: &mut [u8],
        blk_cnt: u32,
    ) -> Result<(), i32> {
        if blk_cnt == 0 || resp.len() < (blk_cnt as usize) * RPMB_FRAME_SIZE {
            return Err(-22);
        }
        let msg_type = u16::from_be_bytes([req[510], req[511]]);
        match self.kind {
            RpmbBackendKind::Proprietary => {
                let ioctl_req = match msg_type {
                    RPMB_MSG_GET_WRITE_COUNTER => {
                        if blk_cnt != 1 {
                            return Err(-22);
                        }
                        MINDONE_TK_RPMB_IOCTL_GET_WC
                    }
                    RPMB_MSG_WRITE_DATA => {
                        if blk_cnt != 1 {
                            return Err(-22);
                        }
                        MINDONE_TK_RPMB_IOCTL_WRITE_DATA
                    }
                    RPMB_MSG_READ_DATA => MINDONE_TK_RPMB_IOCTL_READ_DATA,
                    _ => return Err(-22),
                };
                resp[..RPMB_FRAME_SIZE].copy_from_slice(req);
                let mut arg = TkRpmbArg {
                    blk_cnt,
                    pad: 0,
                    buf: resp.as_mut_ptr() as u64,
                };
                self.io.ioctl_tk_frames(ioctl_req, &mut arg)
            }
            RpmbBackendKind::Emmc => match msg_type {
                RPMB_MSG_PROGRAM_KEY | RPMB_MSG_WRITE_DATA => {
                    if blk_cnt != 1 {
                        return Err(-22);
                    }
                    let mut result_req = [0u8; RPMB_FRAME_SIZE];
                    result_req[510..512].copy_from_slice(&RPMB_MSG_RESULT_READ.to_be_bytes());
                    let mut cmds = [
                        MmcIocCmd {
                            write_flag: MMC_WRITE_FLAG_RELIABLE,
                            opcode: MMC_WRITE_MULTIPLE_BLOCK,
                            flags: MMC_RPMB_FLAGS,
                            blksz: RPMB_FRAME_SIZE as u32,
                            blocks: 1,
                            data_ptr: req.as_ptr() as u64,
                            ..Default::default()
                        },
                        MmcIocCmd {
                            write_flag: 1,
                            opcode: MMC_WRITE_MULTIPLE_BLOCK,
                            flags: MMC_RPMB_FLAGS,
                            blksz: RPMB_FRAME_SIZE as u32,
                            blocks: 1,
                            data_ptr: result_req.as_ptr() as u64,
                            ..Default::default()
                        },
                        MmcIocCmd {
                            write_flag: 0,
                            opcode: MMC_READ_MULTIPLE_BLOCK,
                            flags: MMC_RPMB_FLAGS,
                            blksz: RPMB_FRAME_SIZE as u32,
                            blocks: 1,
                            data_ptr: resp.as_mut_ptr() as u64,
                            ..Default::default()
                        },
                    ];
                    self.io.ioctl_mmc_multi(&mut cmds)
                }
                RPMB_MSG_GET_WRITE_COUNTER => {
                    if blk_cnt != 1 {
                        return Err(-22);
                    }
                    let mut cmds = [
                        MmcIocCmd {
                            write_flag: 1,
                            opcode: MMC_WRITE_MULTIPLE_BLOCK,
                            flags: MMC_RPMB_FLAGS,
                            blksz: RPMB_FRAME_SIZE as u32,
                            blocks: 1,
                            data_ptr: req.as_ptr() as u64,
                            ..Default::default()
                        },
                        MmcIocCmd {
                            write_flag: 0,
                            opcode: MMC_READ_MULTIPLE_BLOCK,
                            flags: MMC_RPMB_FLAGS,
                            blksz: RPMB_FRAME_SIZE as u32,
                            blocks: 1,
                            data_ptr: resp.as_mut_ptr() as u64,
                            ..Default::default()
                        },
                    ];
                    self.io.ioctl_mmc_multi(&mut cmds)
                }
                RPMB_MSG_READ_DATA => {
                    let mut cmds = [
                        MmcIocCmd {
                            write_flag: 1,
                            opcode: MMC_WRITE_MULTIPLE_BLOCK,
                            flags: MMC_RPMB_FLAGS,
                            blksz: RPMB_FRAME_SIZE as u32,
                            blocks: 1,
                            data_ptr: req.as_ptr() as u64,
                            ..Default::default()
                        },
                        MmcIocCmd {
                            write_flag: 0,
                            opcode: MMC_READ_MULTIPLE_BLOCK,
                            flags: MMC_RPMB_FLAGS,
                            blksz: RPMB_FRAME_SIZE as u32,
                            blocks: blk_cnt,
                            data_ptr: resp.as_mut_ptr() as u64,
                            ..Default::default()
                        },
                    ];
                    self.io.ioctl_mmc_multi(&mut cmds)
                }
                _ => Err(-22),
            },
        }
    }
}

pub fn parse_cid_hex(raw: &[u8]) -> Option<[u8; 16]> {
    if raw.len() < 32 {
        return None;
    }
    let text = std::str::from_utf8(&raw[..32]).ok()?;
    let mut out = [0u8; 16];
    for i in 0..4 {
        let word = u32::from_str_radix(&text[i * 8..(i + 1) * 8], 16).ok()?;
        out[i * 4..(i + 1) * 4].copy_from_slice(&word.to_le_bytes());
    }
    Some(out)
}

const SDRPMB_MIN_SECTORS: u32 = 4;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SdrpmbRegion {
    pub dev_path: PathBuf,
    pub nr_sects: u32,
}

pub fn resolve_sdrpmb_region(dev_path: &Path, sys_block_root: &Path) -> Option<SdrpmbRegion> {
    let canon = fs::canonicalize(dev_path).ok()?;
    let kname = canon.file_name()?.to_str()?;
    if kname.is_empty() {
        return None;
    }
    let sys_dir = sys_block_root.join(kname);
    if !sys_dir.join("partition").is_file() {
        return None;
    }
    let nr_sects = fs::read_to_string(sys_dir.join("size"))
        .ok()?
        .trim()
        .parse::<u32>()
        .ok()?;
    if nr_sects < SDRPMB_MIN_SECTORS {
        return None;
    }
    Some(SdrpmbRegion {
        dev_path: canon,
        nr_sects,
    })
}

#[derive(Default)]
pub struct SdrpmbHandler {
    region: Option<SdrpmbRegion>,
}

impl SdrpmbHandler {
    pub fn disabled() -> Self {
        Self { region: None }
    }

    pub fn enabled(region: SdrpmbRegion) -> Self {
        Self {
            region: Some(region),
        }
    }

    pub fn handle(&self, buf: &mut [u8]) -> u32 {
        let region = match &self.region {
            Some(r) => r,
            None => return TEE_ERROR_BAD_STATE,
        };
        if region.nr_sects < SDRPMB_MIN_SECTORS {
            return TEE_ERROR_BAD_STATE;
        }
        if buf.len() < SDRPMB_HEADER_SIZE {
            return TEE_ERROR_SHORT_BUFFER;
        }
        let cmd_id = u32::from_le_bytes([buf[0], buf[1], buf[2], buf[3]]);
        let active_id = u32::from_le_bytes([buf[4], buf[5], buf[6], buf[7]]);
        let blknr = u16::from_le_bytes([buf[8], buf[9]]);
        let blkcnt = u16::from_le_bytes([buf[10], buf[11]]);

        let expected = match (blkcnt as usize)
            .checked_mul(SDRPMB_BLOCK_SIZE)
            .and_then(|v| v.checked_add(SDRPMB_HEADER_SIZE))
        {
            Some(v) => v,
            None => return TEE_ERROR_BAD_PARAMETERS,
        };
        if buf.len() != expected {
            return TEE_ERROR_BAD_PARAMETERS;
        }
        if active_id >= 2 {
            return TEE_ERROR_BAD_PARAMETERS;
        }
        let end_blocks = u64::from(blknr) + u64::from(blkcnt);
        if end_blocks > u64::from(SDRPMB_MAX_BLOCKS) {
            return TEE_ERROR_BAD_PARAMETERS;
        }
        let slot_bytes = (u64::from(region.nr_sects) * 512) / 2;
        if end_blocks * (SDRPMB_BLOCK_SIZE as u64) > slot_bytes {
            return TEE_ERROR_BAD_PARAMETERS;
        }
        if cmd_id != SDRPMB_CMD_WRITE && cmd_id != SDRPMB_CMD_READ {
            return TEE_ERROR_BAD_PARAMETERS;
        }

        let base = if active_id == 0 { 0u64 } else { slot_bytes };
        let offset = base + u64::from(blknr) * (SDRPMB_BLOCK_SIZE as u64);
        let mut file = match OpenOptions::new()
            .read(true)
            .write(true)
            .open(&region.dev_path)
        {
            Ok(f) => f,
            Err(_) => return TEE_ERROR_GENERIC,
        };
        if file.seek(SeekFrom::Start(offset)).is_err() {
            return TEE_ERROR_GENERIC;
        }
        let data = &mut buf[SDRPMB_HEADER_SIZE..];
        let io_res = if cmd_id == SDRPMB_CMD_WRITE {
            file.write_all(data).and_then(|()| file.sync_all())
        } else {
            file.read_exact(data)
        };
        if io_res.is_ok() {
            TEE_SUCCESS
        } else {
            TEE_ERROR_GENERIC
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::Cell;

    struct MockRpmbIo {
        proprietary_ok: bool,
        emmc_ok: bool,
        rel_wr_sec_c: u32,
        size_mult: u8,
        cid_bytes: Option<Vec<u8>>,
        fail_times: usize,
        tk_calls: Vec<(u64, u32)>,
        mmc_multi_calls: Vec<Vec<u32>>,
        sleep_calls: Cell<usize>,
    }

    impl MockRpmbIo {
        fn new_proprietary() -> Self {
            Self {
                proprietary_ok: true,
                emmc_ok: false,
                rel_wr_sec_c: 16,
                size_mult: 0,
                cid_bytes: None,
                fail_times: 0,
                tk_calls: Vec::new(),
                mmc_multi_calls: Vec::new(),
                sleep_calls: Cell::new(0),
            }
        }

        fn new_emmc() -> Self {
            Self {
                proprietary_ok: false,
                emmc_ok: true,
                rel_wr_sec_c: 4,
                size_mult: 32,
                cid_bytes: Some(b"0102030405060708090a0b0c0d0e0f10\n".to_vec()),
                fail_times: 0,
                tk_calls: Vec::new(),
                mmc_multi_calls: Vec::new(),
                sleep_calls: Cell::new(0),
            }
        }
    }

    impl RpmbIo for MockRpmbIo {
        fn ioctl_get_rel_wr_count(&mut self, info: &mut RpmbRelWrInfo) -> Result<(), i32> {
            if !self.proprietary_ok {
                return Err(-25);
            }
            info.rel_wr_sec_c = self.rel_wr_sec_c;
            Ok(())
        }

        fn ioctl_mmc_cmd(&mut self, cmd: &mut MmcIocCmd) -> Result<(), i32> {
            if !self.emmc_ok {
                return Err(-25);
            }
            if cmd.opcode == MMC_SEND_EXT_CSD && cmd.data_ptr != 0 {
                let dst = unsafe {
                    std::slice::from_raw_parts_mut(cmd.data_ptr as *mut u8, cmd.blksz as usize)
                };
                dst[EXT_CSD_RPMB_SIZE_MULT] = self.size_mult;
                dst[EXT_CSD_REL_WR_SEC_C] = self.rel_wr_sec_c as u8;
                return Ok(());
            }
            Err(-22)
        }

        fn ioctl_mmc_multi(&mut self, cmds: &mut [MmcIocCmd]) -> Result<(), i32> {
            self.mmc_multi_calls
                .push(cmds.iter().map(|c| c.opcode).collect());
            if self.fail_times > 0 {
                self.fail_times -= 1;
                return Err(-5);
            }
            if let Some(last) = cmds.last() {
                if last.data_ptr != 0 {
                    let len = (last.blksz as usize) * (last.blocks as usize);
                    let dst =
                        unsafe { std::slice::from_raw_parts_mut(last.data_ptr as *mut u8, len) };
                    dst.fill(0x5A);
                }
            }
            Ok(())
        }

        fn ioctl_tk_frames(&mut self, req: u64, arg: &mut TkRpmbArg) -> Result<(), i32> {
            self.tk_calls.push((req, arg.blk_cnt));
            if self.fail_times > 0 {
                self.fail_times -= 1;
                return Err(-5);
            }
            let len = (arg.blk_cnt as usize) * RPMB_FRAME_SIZE;
            let dst = unsafe { std::slice::from_raw_parts_mut(arg.buf as *mut u8, len) };
            let req_type = u16::from_be_bytes([dst[510], dst[511]]);
            let resp_type = req_type << 8;
            for blk in 0..arg.blk_cnt as usize {
                let frame = &mut dst[blk * RPMB_FRAME_SIZE..(blk + 1) * RPMB_FRAME_SIZE];
                frame[510..512].copy_from_slice(&resp_type.to_be_bytes());
                frame[508..510].copy_from_slice(&0u16.to_be_bytes());
                frame[228] = (blk as u8).wrapping_add(0xA0);
            }
            Ok(())
        }

        fn read_sysfs_cid(&self, _dev_name: &str) -> Option<Vec<u8>> {
            self.cid_bytes.clone()
        }

        fn sleep_ms(&self, _ms: u64) {
            self.sleep_calls.set(self.sleep_calls.get() + 1);
        }
    }

    #[test]
    fn proprietary_rpmb_dev_info_and_frame_ioctls() {
        let mut h = RpmbHandler::init("/dev/rpmb0".to_string(), MockRpmbIo::new_proprietary())
            .unwrap();
        assert_eq!(h.backend_kind(), RpmbBackendKind::Proprietary);

        let mut info_buf = vec![0u8; RPMB_REQ_HEADER_SIZE + RPMB_DEV_INFO_SIZE];
        info_buf[0..2].copy_from_slice(&TEE_RPMB_GET_DEV_INFO.to_le_bytes());
        assert_eq!(h.handle(&mut info_buf), TEE_SUCCESS);
        assert_eq!(&info_buf[12..28], &[0u8; 16]);
        assert_eq!(info_buf[28], 0);
        assert_eq!(info_buf[29], 16);
        assert_eq!(info_buf[30], 0);

        let mut wc_buf = vec![0u8; RPMB_REQ_HEADER_SIZE + RPMB_FRAME_SIZE * 2];
        wc_buf[0..2].copy_from_slice(&TEE_RPMB_GET_WRITE_COUNTER.to_le_bytes());
        wc_buf[12 + 510..12 + 512].copy_from_slice(&RPMB_MSG_GET_WRITE_COUNTER.to_be_bytes());
        assert_eq!(h.handle(&mut wc_buf), TEE_SUCCESS);
        assert_eq!(
            u16::from_be_bytes([wc_buf[12 + 512 + 510], wc_buf[12 + 512 + 511]]),
            0x0200
        );

        let mut rd_buf = vec![0u8; RPMB_REQ_HEADER_SIZE + RPMB_FRAME_SIZE * 3];
        rd_buf[0..2].copy_from_slice(&TEE_RPMB_READ_DATA.to_le_bytes());
        rd_buf[12 + 510..12 + 512].copy_from_slice(&RPMB_MSG_READ_DATA.to_be_bytes());
        h.io_mut().fail_times = 2;
        assert_eq!(h.handle(&mut rd_buf), TEE_SUCCESS);
        assert_eq!(h.io_mut().sleep_calls.get(), 2);
        assert_eq!(rd_buf[12 + 512 + 228], 0xA0);
        assert_eq!(rd_buf[12 + 1024 + 228], 0xA1);

        let mut wr_buf = vec![0u8; RPMB_REQ_HEADER_SIZE + RPMB_FRAME_SIZE * 2];
        wr_buf[0..2].copy_from_slice(&TEE_RPMB_WRITE_DATA.to_le_bytes());
        wr_buf[12 + 510..12 + 512].copy_from_slice(&RPMB_MSG_WRITE_DATA.to_be_bytes());
        assert_eq!(h.handle(&mut wr_buf), TEE_SUCCESS);

        let mut multi_wr = vec![0u8; RPMB_REQ_HEADER_SIZE + RPMB_FRAME_SIZE * 3];
        multi_wr[0..2].copy_from_slice(&TEE_RPMB_WRITE_DATA.to_le_bytes());
        assert_eq!(h.handle(&mut multi_wr), TEE_ERROR_NOT_SUPPORTED);

        assert_eq!(
            h.io_mut().tk_calls,
            vec![
                (MINDONE_TK_RPMB_IOCTL_GET_WC, 1),
                (MINDONE_TK_RPMB_IOCTL_READ_DATA, 2),
                (MINDONE_TK_RPMB_IOCTL_READ_DATA, 2),
                (MINDONE_TK_RPMB_IOCTL_READ_DATA, 2),
                (MINDONE_TK_RPMB_IOCTL_WRITE_DATA, 1),
            ]
        );
    }

    #[test]
    fn emmc_rpmb_fallback_cid_and_multi_cmd() {
        let mut h =
            RpmbHandler::init("/dev/mmcblk0rpmb".to_string(), MockRpmbIo::new_emmc()).unwrap();
        assert_eq!(h.backend_kind(), RpmbBackendKind::Emmc);

        let mut info_buf = vec![0u8; RPMB_REQ_HEADER_SIZE + RPMB_DEV_INFO_SIZE];
        info_buf[0..2].copy_from_slice(&TEE_RPMB_GET_DEV_INFO.to_le_bytes());
        assert_eq!(h.handle(&mut info_buf), TEE_SUCCESS);
        assert_eq!(&info_buf[12..16], &0x0102_0304u32.to_le_bytes());
        assert_eq!(&info_buf[24..28], &0x0d0e_0f10u32.to_le_bytes());
        assert_eq!(info_buf[28], 32);
        assert_eq!(info_buf[29], 4);
        assert_eq!(info_buf[30], 0);

        let mut wr_buf = vec![0u8; RPMB_REQ_HEADER_SIZE + RPMB_FRAME_SIZE * 2];
        wr_buf[0..2].copy_from_slice(&TEE_RPMB_WRITE_DATA.to_le_bytes());
        wr_buf[12 + 510..12 + 512].copy_from_slice(&RPMB_MSG_WRITE_DATA.to_be_bytes());
        assert_eq!(h.handle(&mut wr_buf), TEE_SUCCESS);
        assert_eq!(
            h.io_mut().mmc_multi_calls[0],
            vec![
                MMC_WRITE_MULTIPLE_BLOCK,
                MMC_WRITE_MULTIPLE_BLOCK,
                MMC_READ_MULTIPLE_BLOCK
            ]
        );
        assert!(wr_buf[12 + 512..].iter().all(|&b| b == 0x5A));
    }

    #[test]
    fn sdrpmb_disabled_and_block_io_and_bounds() {
        let disabled = SdrpmbHandler::disabled();
        let mut short = vec![0u8; 8];
        assert_eq!(disabled.handle(&mut short), TEE_ERROR_BAD_STATE);

        let tmp = std::env::temp_dir().join(format!("mindone_sdrpmb_test_{}", std::process::id()));
        let _ = fs::remove_file(&tmp);
        fs::write(&tmp, vec![0u8; 4096]).unwrap();

        let h = SdrpmbHandler::enabled(SdrpmbRegion {
            dev_path: tmp.clone(),
            nr_sects: 8,
        });

        let mut wr0 = vec![0u8; SDRPMB_HEADER_SIZE + SDRPMB_BLOCK_SIZE];
        wr0[0..4].copy_from_slice(&SDRPMB_CMD_WRITE.to_le_bytes());
        wr0[4..8].copy_from_slice(&0u32.to_le_bytes());
        wr0[8..10].copy_from_slice(&0u16.to_le_bytes());
        wr0[10..12].copy_from_slice(&1u16.to_le_bytes());
        wr0[12..].fill(0xAA);
        assert_eq!(h.handle(&mut wr0), TEE_SUCCESS);

        let mut wr1 = vec![0u8; SDRPMB_HEADER_SIZE + SDRPMB_BLOCK_SIZE];
        wr1[0..4].copy_from_slice(&SDRPMB_CMD_WRITE.to_le_bytes());
        wr1[4..8].copy_from_slice(&1u32.to_le_bytes());
        wr1[8..10].copy_from_slice(&1u16.to_le_bytes());
        wr1[10..12].copy_from_slice(&1u16.to_le_bytes());
        wr1[12..].fill(0xCC);
        assert_eq!(h.handle(&mut wr1), TEE_SUCCESS);

        let raw = fs::read(&tmp).unwrap();
        assert!(raw[0..1024].iter().all(|&b| b == 0xAA));
        assert!(raw[1024..3072].iter().all(|&b| b == 0));
        assert!(raw[3072..4096].iter().all(|&b| b == 0xCC));

        let mut rd = vec![0u8; SDRPMB_HEADER_SIZE + SDRPMB_BLOCK_SIZE];
        rd[0..4].copy_from_slice(&SDRPMB_CMD_READ.to_le_bytes());
        rd[4..8].copy_from_slice(&1u32.to_le_bytes());
        rd[8..10].copy_from_slice(&1u16.to_le_bytes());
        rd[10..12].copy_from_slice(&1u16.to_le_bytes());
        assert_eq!(h.handle(&mut rd), TEE_SUCCESS);
        assert!(rd[12..].iter().all(|&b| b == 0xCC));

        let mut oob = rd.clone();
        oob[8..10].copy_from_slice(&2u16.to_le_bytes());
        assert_eq!(h.handle(&mut oob), TEE_ERROR_BAD_PARAMETERS);

        let mut bad_active = rd.clone();
        bad_active[4..8].copy_from_slice(&2u32.to_le_bytes());
        assert_eq!(h.handle(&mut bad_active), TEE_ERROR_BAD_PARAMETERS);

        let _ = fs::remove_file(&tmp);
    }

    #[test]
    fn sdrpmb_resolve_rejects_whole_disk_and_missing_or_tiny_size() {
        use std::os::unix::fs::symlink;

        let base = std::env::temp_dir().join(format!(
            "mindone_sdrpmb_sys_{}",
            std::process::id()
        ));
        let _ = fs::remove_dir_all(&base);
        let dev_dir = base.join("dev");
        let sys_dir = base.join("sys");
        fs::create_dir_all(&dev_dir).unwrap();
        fs::create_dir_all(sys_dir.join("mmcblk0")).unwrap();
        fs::create_dir_all(sys_dir.join("mmcblk0p42")).unwrap();
        fs::create_dir_all(sys_dir.join("mmcblk0p43")).unwrap();
        fs::create_dir_all(sys_dir.join("mmcblk0p44")).unwrap();

        let disk_node = dev_dir.join("mmcblk0");
        let part_ok = dev_dir.join("mmcblk0p42");
        let part_tiny = dev_dir.join("mmcblk0p43");
        let part_nosize = dev_dir.join("mmcblk0p44");
        fs::write(&disk_node, b"").unwrap();
        fs::write(&part_ok, b"").unwrap();
        fs::write(&part_tiny, b"").unwrap();
        fs::write(&part_nosize, b"").unwrap();
        let by_name = dev_dir.join("vrpmb");
        symlink(&part_ok, &by_name).unwrap();

        fs::write(sys_dir.join("mmcblk0/size"), b"65536\n").unwrap();
        assert_eq!(resolve_sdrpmb_region(&disk_node, &sys_dir), None);

        fs::write(sys_dir.join("mmcblk0p43/partition"), b"43\n").unwrap();
        fs::write(sys_dir.join("mmcblk0p43/size"), b"3\n").unwrap();
        assert_eq!(resolve_sdrpmb_region(&part_tiny, &sys_dir), None);

        fs::write(sys_dir.join("mmcblk0p44/partition"), b"44\n").unwrap();
        assert_eq!(resolve_sdrpmb_region(&part_nosize, &sys_dir), None);

        fs::write(sys_dir.join("mmcblk0p42/partition"), b"42\n").unwrap();
        fs::write(sys_dir.join("mmcblk0p42/size"), b"16\n").unwrap();
        let resolved = resolve_sdrpmb_region(&by_name, &sys_dir).unwrap();
        assert_eq!(resolved.dev_path, fs::canonicalize(&part_ok).unwrap());
        assert_eq!(resolved.nr_sects, 16);

        let _ = fs::remove_dir_all(&base);
    }
}
