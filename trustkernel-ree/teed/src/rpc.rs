// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use std::collections::HashMap;
use std::fs::File;
use std::io::{self, Read, Seek, SeekFrom, Write};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;

use crate::abi::{
    TeeRpcCmd, TeeRpcInvoke, TeecUuid, TEE_ERROR_BAD_PARAMETERS, TEE_ERROR_BAD_STATE,
    TEE_ERROR_NOT_SUPPORTED, TEE_ERROR_OUT_OF_MEMORY, TEE_ERROR_SHORT_BUFFER, TEE_RPC_BUFFER,
    TEE_RPC_BUFFER_NONSECURE, TEE_RPC_DELETE_TA, TEE_RPC_FREE_SHM, TEE_RPC_FS, TEE_RPC_GET_TIME,
    TEE_RPC_INSTALL_SYS_TA, TEE_RPC_INSTALL_TA, TEE_RPC_LOAD_TA, TEE_RPC_RPMB_CMD, TEE_RPC_SDRPMB,
    TEE_SUCCESS,
};
use crate::fs::{FsEnv, ReeFs};
use crate::rpmb::{RpmbHandler, RpmbIo, SdrpmbHandler};
use crate::ta::TaStore;

pub const LOG_EOF_MARKER: &[u8] = b">>>>> END OF TKCORE_LOG\n";
pub const LOG_MAX_BYTES: u64 = 20 * 1024 * 1024;

pub trait RpcTransport {
    type ParamBuf: AsRef<[u8]> + AsMut<[u8]>;
    type ShmHandle: AsMut<[u8]>;

    fn read_invoke(&mut self) -> Result<Option<(TeeRpcInvoke, usize)>, i32>;
    fn write_invoke(&mut self, inv: &TeeRpcInvoke) -> Result<(), i32>;
    fn map_rpc_param(&mut self, cmd: &TeeRpcCmd) -> Result<Self::ParamBuf, i32>;
    fn unmap_rpc_param(&mut self, param: Self::ParamBuf);
    fn alloc_shm(&mut self, size: usize) -> Result<(Self::ShmHandle, u64, i32), i32>;
    fn free_shm(&mut self, handle: Self::ShmHandle);
    fn gettimeofday(&self) -> (u32, u32);
    fn submit_install_ta(&mut self, param0: Self::ParamBuf, param1: Self::ParamBuf) -> i32;
}

pub struct RpcDispatcher<T: RpcTransport, E: FsEnv, R: RpmbIo> {
    transport: T,
    ree_fs: ReeFs<E>,
    ta_store: TaStore,
    rpmb: Option<RpmbHandler<R>>,
    sdrpmb: SdrpmbHandler,
    userinit_done: Arc<AtomicBool>,
    allocated_shms: HashMap<i32, T::ShmHandle>,
}

impl<T: RpcTransport, E: FsEnv, R: RpmbIo> RpcDispatcher<T, E, R> {
    pub fn new(
        transport: T,
        ree_fs: ReeFs<E>,
        ta_store: TaStore,
        rpmb: Option<RpmbHandler<R>>,
        sdrpmb: SdrpmbHandler,
        userinit_done: Arc<AtomicBool>,
    ) -> Self {
        Self {
            transport,
            ree_fs,
            ta_store,
            rpmb,
            sdrpmb,
            userinit_done,
            allocated_shms: HashMap::new(),
        }
    }

    pub fn transport_mut(&mut self) -> &mut T {
        &mut self.transport
    }

    pub fn allocated_shm_count(&self) -> usize {
        self.allocated_shms.len()
    }

    pub fn run_loop(&mut self) {
        while let Ok(Some((mut inv, nbytes))) = self.transport.read_invoke() {
            if nbytes < 16 || inv.wire_len() != Some(nbytes) {
                continue;
            }
            self.dispatch_one(&mut inv);
            let _ = self.transport.write_invoke(&inv);
        }
        self.cleanup_shms();
    }

    pub fn cleanup_shms(&mut self) {
        let handles: Vec<T::ShmHandle> = self.allocated_shms.drain().map(|(_, h)| h).collect();
        for handle in handles {
            self.transport.free_shm(handle);
        }
    }

    pub fn dispatch_one(&mut self, inv: &mut TeeRpcInvoke) {
        match inv.cmd {
            TEE_RPC_LOAD_TA => self.handle_load_ta(inv),
            TEE_RPC_FREE_SHM => self.handle_free_shm(inv),
            TEE_RPC_RPMB_CMD => self.handle_rpmb(inv),
            TEE_RPC_FS => self.handle_fs(inv),
            TEE_RPC_GET_TIME => self.handle_get_time(inv),
            TEE_RPC_SDRPMB => self.handle_sdrpmb(inv),
            TEE_RPC_INSTALL_TA => self.handle_install_ta(inv),
            TEE_RPC_DELETE_TA => self.handle_delete_ta(inv),
            TEE_RPC_INSTALL_SYS_TA => self.handle_install_sys_ta(inv),
            _ => {
                inv.res = TEE_ERROR_NOT_SUPPORTED;
            }
        }
    }

    fn map_param(&mut self, inv: &mut TeeRpcInvoke, idx: usize) -> Result<T::ParamBuf, i32> {
        if idx >= inv.nbr_bf as usize || idx >= inv.cmds.len() {
            return Err(-22);
        }
        let cmd = inv.cmds[idx];
        let mapped = self.transport.map_rpc_param(&cmd)?;
        inv.cmds[idx].buffer = 0;
        Ok(mapped)
    }

    fn handle_load_ta(&mut self, inv: &mut TeeRpcInvoke) {
        if !self.userinit_done.load(Ordering::Acquire) {
            inv.cmds[0].buffer = 0;
            inv.res = TEE_ERROR_BAD_STATE;
            return;
        }
        let mut p0 = match self.map_param(inv, 0) {
            Ok(p) => p,
            Err(_) => {
                inv.res = TEE_ERROR_BAD_PARAMETERS;
                return;
            }
        };
        let uuid = match TeecUuid::from_le_bytes(p0.as_ref()) {
            Some(u) => u,
            None => {
                inv.res = TEE_ERROR_BAD_PARAMETERS;
                self.transport.unmap_rpc_param(p0);
                return;
            }
        };
        let ta_bytes = match self.ta_store.load_ta(&uuid) {
            Ok(b) => b,
            Err(code) => {
                inv.res = code;
                self.transport.unmap_rpc_param(p0);
                return;
            }
        };
        if inv.nbr_bf < 2 || inv.cmds[1].buffer != 0 {
            inv.res = TEE_ERROR_OUT_OF_MEMORY;
            self.transport.unmap_rpc_param(p0);
            return;
        }
        let (mut shm, va_u64, shm_fd) = match self.transport.alloc_shm(ta_bytes.len()) {
            Ok(triple) => triple,
            Err(_) => {
                inv.res = TEE_ERROR_OUT_OF_MEMORY;
                self.transport.unmap_rpc_param(p0);
                return;
            }
        };
        let dst = shm.as_mut();
        if dst.len() < ta_bytes.len() {
            self.transport.free_shm(shm);
            inv.res = TEE_ERROR_OUT_OF_MEMORY;
            self.transport.unmap_rpc_param(p0);
            return;
        }
        dst[..ta_bytes.len()].copy_from_slice(&ta_bytes);
        if let Some(prev) = self.allocated_shms.insert(shm_fd, shm) {
            self.transport.free_shm(prev);
        }
        if p0.as_mut().len() >= 20 {
            p0.as_mut()[16..20].copy_from_slice(&shm_fd.to_le_bytes());
        }
        inv.cmds[1].buffer = va_u64;
        inv.cmds[1].size = ta_bytes.len() as u32;
        inv.cmds[1].r#type = TEE_RPC_BUFFER;
        inv.cmds[1].fd = shm_fd;
        inv.res = TEE_SUCCESS;
        self.transport.unmap_rpc_param(p0);
    }

    fn handle_free_shm(&mut self, inv: &mut TeeRpcInvoke) {
        if inv.nbr_bf < 1 {
            inv.res = TEE_ERROR_BAD_PARAMETERS;
            inv.nbr_bf = 0;
            return;
        }
        let fd = inv.cmds[0].fd;
        if let Some(handle) = self.allocated_shms.remove(&fd) {
            self.transport.free_shm(handle);
        }
        inv.res = TEE_SUCCESS;
        inv.nbr_bf = 0;
    }

    fn handle_rpmb(&mut self, inv: &mut TeeRpcInvoke) {
        if self.rpmb.is_none() {
            inv.res = TEE_ERROR_NOT_SUPPORTED;
            inv.nbr_bf = 0;
            return;
        }
        let mut p0 = match self.map_param(inv, 0) {
            Ok(p) => p,
            Err(_) => {
                inv.res = TEE_ERROR_BAD_PARAMETERS;
                inv.nbr_bf = 0;
                return;
            }
        };
        if let Some(rpmb) = self.rpmb.as_mut() {
            inv.res = rpmb.handle(p0.as_mut());
        }
        self.transport.unmap_rpc_param(p0);
    }

    fn handle_fs(&mut self, inv: &mut TeeRpcInvoke) {
        let mut p0 = match self.map_param(inv, 0) {
            Ok(p) => p,
            Err(_) => {
                inv.res = TEE_ERROR_BAD_PARAMETERS;
                inv.nbr_bf = 0;
                return;
            }
        };
        let _ = self.ree_fs.process(p0.as_mut());
        inv.res = TEE_SUCCESS;
        self.transport.unmap_rpc_param(p0);
    }

    fn handle_get_time(&mut self, inv: &mut TeeRpcInvoke) {
        let mut p0 = match self.map_param(inv, 0) {
            Ok(p) => p,
            Err(_) => {
                inv.res = TEE_ERROR_BAD_PARAMETERS;
                return;
            }
        };
        let (sec, msec) = self.transport.gettimeofday();
        let buf = p0.as_mut();
        if buf.len() >= 8 {
            buf[0..4].copy_from_slice(&sec.to_le_bytes());
            buf[4..8].copy_from_slice(&msec.to_le_bytes());
            inv.res = TEE_SUCCESS;
        } else {
            inv.res = TEE_ERROR_SHORT_BUFFER;
        }
        self.transport.unmap_rpc_param(p0);
    }

    fn handle_sdrpmb(&mut self, inv: &mut TeeRpcInvoke) {
        let mut p0 = match self.map_param(inv, 0) {
            Ok(p) => p,
            Err(_) => {
                inv.res = TEE_ERROR_BAD_PARAMETERS;
                return;
            }
        };
        inv.res = self.sdrpmb.handle(p0.as_mut());
        self.transport.unmap_rpc_param(p0);
    }

    fn handle_install_ta(&mut self, inv: &mut TeeRpcInvoke) {
        let p0 = match self.map_param(inv, 0) {
            Ok(p) => p,
            Err(_) => {
                inv.res = u32::MAX;
                return;
            }
        };
        let p1 = match self.map_param(inv, 1) {
            Ok(p) => p,
            Err(_) => {
                self.transport.unmap_rpc_param(p0);
                inv.res = u32::MAX;
                return;
            }
        };
        inv.res = self.transport.submit_install_ta(p0, p1) as u32;
    }

    fn handle_delete_ta(&mut self, inv: &mut TeeRpcInvoke) {
        let p0 = match self.map_param(inv, 0) {
            Ok(p) => p,
            Err(_) => {
                inv.res = u32::MAX;
                return;
            }
        };
        inv.res = self.ta_store.delete_ta(p0.as_ref());
        self.transport.unmap_rpc_param(p0);
    }

    fn handle_install_sys_ta(&mut self, inv: &mut TeeRpcInvoke) {
        if inv.nbr_bf != 1 {
            inv.res = TEE_ERROR_BAD_PARAMETERS;
            return;
        }
        if self.ta_store.sptapath().is_none() {
            inv.res = TEE_ERROR_NOT_SUPPORTED;
            return;
        }
        if inv.cmds[0].r#type != (TEE_RPC_BUFFER | TEE_RPC_BUFFER_NONSECURE) {
            inv.res = TEE_ERROR_BAD_PARAMETERS;
            return;
        }
        let p0 = match self.map_param(inv, 0) {
            Ok(p) => p,
            Err(_) => {
                inv.res = TEE_ERROR_BAD_PARAMETERS;
                return;
            }
        };
        inv.res = self.ta_store.install_sys_ta(p0.as_ref());
        self.transport.unmap_rpc_param(p0);
    }
}

pub fn find_next_log_pos(file: &mut File) -> io::Result<u64> {
    const CHUNK_SIZE: usize = 64 * 1024;
    let size = file.seek(SeekFrom::End(0))?;
    if size == 0 {
        return Ok(0);
    }
    let scan_limit = size.min(LOG_MAX_BYTES + 4096);
    file.seek(SeekFrom::Start(0))?;
    let overlap = LOG_EOF_MARKER.len().saturating_sub(1);
    let mut buf = vec![0u8; overlap + CHUNK_SIZE];
    let mut carry = 0usize;
    let mut file_off = 0u64;
    while file_off < scan_limit {
        let want = ((scan_limit - file_off) as usize).min(CHUNK_SIZE);
        let n = file.read(&mut buf[carry..carry + want])?;
        if n == 0 {
            break;
        }
        let window = &buf[..carry + n];
        if let Some(rel) = find_subslice(window, LOG_EOF_MARKER) {
            return Ok(file_off - (carry as u64) + (rel as u64));
        }
        file_off += n as u64;
        let keep = (carry + n).min(overlap);
        buf.copy_within((carry + n) - keep..carry + n, 0);
        carry = keep;
    }
    Ok(0)
}

pub fn append_log_chunk(
    file: &mut File,
    mut pos: u64,
    chunk: &[u8],
    max_bytes: u64,
) -> io::Result<u64> {
    let needed = pos
        .saturating_add(chunk.len() as u64)
        .saturating_add(LOG_EOF_MARKER.len() as u64);
    if needed > max_bytes {
        file.set_len(pos)?;
        pos = 0;
    }
    file.seek(SeekFrom::Start(pos))?;
    file.write_all(chunk)?;
    file.write_all(LOG_EOF_MARKER)?;
    Ok(pos + chunk.len() as u64)
}

fn find_subslice(haystack: &[u8], needle: &[u8]) -> Option<usize> {
    if needle.is_empty() || needle.len() > haystack.len() {
        return None;
    }
    haystack.windows(needle.len()).position(|w| w == needle)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::abi::{
        MmcIocCmd, TeeFsRpc, TkRpmbArg, RPMB_DEV_INFO_SIZE, RPMB_REQ_HEADER_SIZE, TEE_FS_MKDIR,
        TEE_RPMB_GET_DEV_INFO,
    };
    use crate::fs::StdFsEnv;
    use crate::rpmb::RpmbRelWrInfo;
    use std::collections::VecDeque;
    use std::fs::{self, OpenOptions};
    use std::path::PathBuf;
    use std::sync::atomic::AtomicUsize;

    static COUNTER: AtomicUsize = AtomicUsize::new(0);

    fn temp_dirs() -> (PathBuf, PathBuf, PathBuf, PathBuf) {
        let id = COUNTER.fetch_add(1, Ordering::Relaxed);
        let base = std::env::temp_dir().join(format!(
            "mindone_teed_rpc_{}_{}",
            std::process::id(),
            id
        ));
        let _ = fs::remove_dir_all(&base);
        let data = base.join("data");
        let sys = base.join("sys");
        let sp = base.join("sp");
        fs::create_dir_all(&data).unwrap();
        fs::create_dir_all(&sys).unwrap();
        fs::create_dir_all(&sp).unwrap();
        (base, data, sys, sp)
    }

    struct MockParam {
        key: u64,
        data: Vec<u8>,
    }

    impl AsRef<[u8]> for MockParam {
        fn as_ref(&self) -> &[u8] {
            &self.data
        }
    }

    impl AsMut<[u8]> for MockParam {
        fn as_mut(&mut self) -> &mut [u8] {
            &mut self.data
        }
    }

    struct MockShm {
        fd: i32,
        data: Vec<u8>,
    }

    impl AsMut<[u8]> for MockShm {
        fn as_mut(&mut self) -> &mut [u8] {
            &mut self.data
        }
    }

    struct MockRpcTransport {
        incoming: VecDeque<(TeeRpcInvoke, usize)>,
        responses: Vec<TeeRpcInvoke>,
        buffers: HashMap<u64, Vec<u8>>,
        next_shm_fd: i32,
        freed_shms: Vec<i32>,
        submitted_installs: Vec<(Vec<u8>, Vec<u8>)>,
        time_now: (u32, u32),
    }

    impl MockRpcTransport {
        fn new() -> Self {
            Self {
                incoming: VecDeque::new(),
                responses: Vec::new(),
                buffers: HashMap::new(),
                next_shm_fd: 100,
                freed_shms: Vec::new(),
                submitted_installs: Vec::new(),
                time_now: (1_700_000_000, 321),
            }
        }
    }

    impl RpcTransport for MockRpcTransport {
        type ParamBuf = MockParam;
        type ShmHandle = MockShm;

        fn read_invoke(&mut self) -> Result<Option<(TeeRpcInvoke, usize)>, i32> {
            Ok(self.incoming.pop_front())
        }

        fn write_invoke(&mut self, inv: &TeeRpcInvoke) -> Result<(), i32> {
            self.responses.push(*inv);
            Ok(())
        }

        fn map_rpc_param(&mut self, cmd: &TeeRpcCmd) -> Result<Self::ParamBuf, i32> {
            let data = self.buffers.get(&cmd.buffer).cloned().ok_or(-12)?;
            Ok(MockParam {
                key: cmd.buffer,
                data,
            })
        }

        fn unmap_rpc_param(&mut self, param: Self::ParamBuf) {
            self.buffers.insert(param.key, param.data);
        }

        fn alloc_shm(&mut self, size: usize) -> Result<(Self::ShmHandle, u64, i32), i32> {
            let fd = self.next_shm_fd;
            self.next_shm_fd += 1;
            let va = 0x7000_0000u64 + (fd as u64) * 0x1000;
            Ok((
                MockShm {
                    fd,
                    data: vec![0u8; size],
                },
                va,
                fd,
            ))
        }

        fn free_shm(&mut self, handle: Self::ShmHandle) {
            self.freed_shms.push(handle.fd);
        }

        fn gettimeofday(&self) -> (u32, u32) {
            self.time_now
        }

        fn submit_install_ta(&mut self, param0: Self::ParamBuf, param1: Self::ParamBuf) -> i32 {
            self.submitted_installs.push((param0.data, param1.data));
            0
        }
    }

    struct StubRpmbIo;

    impl RpmbIo for StubRpmbIo {
        fn ioctl_get_rel_wr_count(&mut self, info: &mut RpmbRelWrInfo) -> Result<(), i32> {
            info.rel_wr_sec_c = 8;
            Ok(())
        }

        fn ioctl_mmc_cmd(&mut self, _cmd: &mut MmcIocCmd) -> Result<(), i32> {
            Err(-25)
        }

        fn ioctl_mmc_multi(&mut self, _cmds: &mut [MmcIocCmd]) -> Result<(), i32> {
            Err(-25)
        }

        fn ioctl_tk_frames(&mut self, _req: u64, _arg: &mut TkRpmbArg) -> Result<(), i32> {
            Ok(())
        }

        fn read_sysfs_cid(&self, _dev_name: &str) -> Option<Vec<u8>> {
            None
        }

        fn sleep_ms(&self, _ms: u64) {}
    }

    #[test]
    fn rpc_dispatch_covers_all_commands_and_shm_lifecycle() {
        let (base, data, sys, sp) = temp_dirs();
        let uuid = TeecUuid::from_dashed_str("02662e8e-e126-11e5-b86d9a79f06e9478").unwrap();
        fs::write(sys.join(uuid.ta_filename()), b"TA_IMAGE_BYTES").unwrap();

        let mut transport = MockRpcTransport::new();

        let mut load_p0 = vec![0u8; 24];
        load_p0[0..16].copy_from_slice(&uuid.to_le_bytes());
        transport.buffers.insert(0x1000, load_p0.clone());

        let mut inv_load_early = TeeRpcInvoke {
            cmd: TEE_RPC_LOAD_TA,
            nbr_bf: 2,
            ..Default::default()
        };
        inv_load_early.cmds[0] = TeeRpcCmd {
            buffer: 0x1000,
            size: 24,
            r#type: TEE_RPC_BUFFER,
            ..Default::default()
        };

        let mut time_inv = TeeRpcInvoke {
            cmd: TEE_RPC_GET_TIME,
            nbr_bf: 1,
            ..Default::default()
        };
        time_inv.cmds[0] = TeeRpcCmd {
            buffer: 0x2000,
            size: 8,
            r#type: TEE_RPC_BUFFER,
            ..Default::default()
        };
        transport.buffers.insert(0x2000, vec![0u8; 8]);

        let mut rpmb_buf = vec![0u8; RPMB_REQ_HEADER_SIZE + RPMB_DEV_INFO_SIZE];
        rpmb_buf[0..2].copy_from_slice(&TEE_RPMB_GET_DEV_INFO.to_le_bytes());
        transport.buffers.insert(0x3000, rpmb_buf);
        let mut rpmb_inv = TeeRpcInvoke {
            cmd: TEE_RPC_RPMB_CMD,
            nbr_bf: 1,
            ..Default::default()
        };
        rpmb_inv.cmds[0] = TeeRpcCmd {
            buffer: 0x3000,
            size: (RPMB_REQ_HEADER_SIZE + RPMB_DEV_INFO_SIZE) as u32,
            r#type: TEE_RPC_BUFFER,
            ..Default::default()
        };

        let mut fs_buf = vec![0u8; 64];
        let hdr = TeeFsRpc {
            op: TEE_FS_MKDIR,
            flags: 3,
            ..Default::default()
        };
        fs_buf[0..4].copy_from_slice(&hdr.op.to_le_bytes());
        fs_buf[4..8].copy_from_slice(&hdr.flags.to_le_bytes());
        fs_buf[24..29].copy_from_slice(b"sub1\0");
        transport.buffers.insert(0x4000, fs_buf);
        let mut fs_inv = TeeRpcInvoke {
            cmd: TEE_RPC_FS,
            nbr_bf: 1,
            ..Default::default()
        };
        fs_inv.cmds[0] = TeeRpcCmd {
            buffer: 0x4000,
            size: 64,
            r#type: TEE_RPC_BUFFER,
            ..Default::default()
        };

        let new_uuid = TeecUuid::from_dashed_str("9ef77781-7bd5-4e39-965f20f6f211f400").unwrap();
        let mut sys_ta_buf = Vec::new();
        sys_ta_buf.extend_from_slice(&new_uuid.to_le_bytes());
        sys_ta_buf.extend_from_slice(&4u32.to_le_bytes());
        sys_ta_buf.extend_from_slice(b"OTSH");
        transport.buffers.insert(0x5000, sys_ta_buf.clone());
        let mut sys_ta_inv = TeeRpcInvoke {
            cmd: TEE_RPC_INSTALL_SYS_TA,
            nbr_bf: 1,
            ..Default::default()
        };
        sys_ta_inv.cmds[0] = TeeRpcCmd {
            buffer: 0x5000,
            size: sys_ta_buf.len() as u32,
            r#type: TEE_RPC_BUFFER | TEE_RPC_BUFFER_NONSECURE,
            ..Default::default()
        };

        transport.buffers.insert(0x6000, new_uuid.to_le_bytes().to_vec());
        let mut del_inv = TeeRpcInvoke {
            cmd: TEE_RPC_DELETE_TA,
            nbr_bf: 1,
            ..Default::default()
        };
        del_inv.cmds[0] = TeeRpcCmd {
            buffer: 0x6000,
            size: 16,
            r#type: TEE_RPC_BUFFER,
            ..Default::default()
        };

        transport.buffers.insert(0x7000, b"PKG_IN".to_vec());
        transport.buffers.insert(0x7001, vec![0u8; 64]);
        let mut inst_inv = TeeRpcInvoke {
            cmd: TEE_RPC_INSTALL_TA,
            nbr_bf: 2,
            ..Default::default()
        };
        inst_inv.cmds[0] = TeeRpcCmd {
            buffer: 0x7000,
            size: 6,
            r#type: TEE_RPC_BUFFER,
            ..Default::default()
        };
        inst_inv.cmds[1] = TeeRpcCmd {
            buffer: 0x7001,
            size: 64,
            r#type: TEE_RPC_BUFFER,
            ..Default::default()
        };

        let userinit_done = Arc::new(AtomicBool::new(false));
        let ree_fs = ReeFs::new(data.clone(), None, None, false, StdFsEnv);
        let ta_store = TaStore::new(sys, Some(sp.clone()));
        let rpmb = RpmbHandler::init("/dev/rpmb0".to_string(), StubRpmbIo).unwrap();
        let mut disp = RpcDispatcher::new(
            transport,
            ree_fs,
            ta_store,
            Some(rpmb),
            SdrpmbHandler::disabled(),
            userinit_done.clone(),
        );

        disp.dispatch_one(&mut inv_load_early);
        assert_eq!(inv_load_early.res, TEE_ERROR_BAD_STATE);

        userinit_done.store(true, Ordering::Release);
        let mut inv_load = TeeRpcInvoke {
            cmd: TEE_RPC_LOAD_TA,
            nbr_bf: 2,
            ..Default::default()
        };
        inv_load.cmds[0] = TeeRpcCmd {
            buffer: 0x1000,
            size: 24,
            r#type: TEE_RPC_BUFFER,
            ..Default::default()
        };
        disp.dispatch_one(&mut inv_load);
        assert_eq!(inv_load.res, TEE_SUCCESS);
        assert_eq!(inv_load.cmds[0].buffer, 0);
        assert_eq!(inv_load.cmds[1].size, 14);
        assert_eq!(inv_load.cmds[1].r#type, TEE_RPC_BUFFER);
        let shm_fd = inv_load.cmds[1].fd;
        assert_eq!(disp.allocated_shm_count(), 1);
        let p0_after = &disp.transport_mut().buffers[&0x1000];
        assert_eq!(
            i32::from_le_bytes([p0_after[16], p0_after[17], p0_after[18], p0_after[19]]),
            shm_fd
        );

        let mut bad_free = TeeRpcInvoke {
            cmd: TEE_RPC_FREE_SHM,
            nbr_bf: 0,
            ..Default::default()
        };
        bad_free.cmds[0].fd = shm_fd;
        disp.dispatch_one(&mut bad_free);
        assert_eq!(bad_free.res, TEE_ERROR_BAD_PARAMETERS);
        assert_eq!(disp.allocated_shm_count(), 1);

        let mut free_inv = TeeRpcInvoke {
            cmd: TEE_RPC_FREE_SHM,
            nbr_bf: 1,
            ..Default::default()
        };
        free_inv.cmds[0].fd = shm_fd;
        disp.dispatch_one(&mut free_inv);
        assert_eq!(free_inv.res, TEE_SUCCESS);
        assert_eq!(free_inv.nbr_bf, 0);
        assert_eq!(disp.allocated_shm_count(), 0);
        assert_eq!(disp.transport_mut().freed_shms, vec![shm_fd]);

        disp.dispatch_one(&mut time_inv);
        assert_eq!(time_inv.res, TEE_SUCCESS);
        let tb = &disp.transport_mut().buffers[&0x2000];
        assert_eq!(u32::from_le_bytes([tb[0], tb[1], tb[2], tb[3]]), 1_700_000_000);
        assert_eq!(u32::from_le_bytes([tb[4], tb[5], tb[6], tb[7]]), 321);

        disp.dispatch_one(&mut rpmb_inv);
        assert_eq!(rpmb_inv.res, TEE_SUCCESS);
        assert_eq!(disp.transport_mut().buffers[&0x3000][29], 8);

        disp.dispatch_one(&mut fs_inv);
        assert_eq!(fs_inv.res, TEE_SUCCESS);
        assert!(data.join("sub1").is_dir());

        disp.dispatch_one(&mut sys_ta_inv);
        assert_eq!(sys_ta_inv.res, TEE_SUCCESS);
        assert!(sp.join(new_uuid.ta_filename()).exists());

        disp.dispatch_one(&mut del_inv);
        assert_eq!(del_inv.res, TEE_SUCCESS);
        assert!(!sp.join(new_uuid.ta_filename()).exists());

        disp.dispatch_one(&mut inst_inv);
        assert_eq!(inst_inv.res, TEE_SUCCESS);
        assert_eq!(disp.transport_mut().submitted_installs.len(), 1);
        assert_eq!(disp.transport_mut().submitted_installs[0].0, b"PKG_IN");

        let mut sd_inv = TeeRpcInvoke {
            cmd: TEE_RPC_SDRPMB,
            nbr_bf: 1,
            ..Default::default()
        };
        disp.transport_mut().buffers.insert(0x8000, vec![0u8; 16]);
        sd_inv.cmds[0] = TeeRpcCmd {
            buffer: 0x8000,
            size: 16,
            r#type: TEE_RPC_BUFFER,
            ..Default::default()
        };
        disp.dispatch_one(&mut sd_inv);
        assert_eq!(sd_inv.res, TEE_ERROR_BAD_STATE);

        let mut unknown = TeeRpcInvoke {
            cmd: 0x1000_0099,
            nbr_bf: 0,
            ..Default::default()
        };
        disp.dispatch_one(&mut unknown);
        assert_eq!(unknown.res, TEE_ERROR_NOT_SUPPORTED);

        let _ = fs::remove_dir_all(&base);
    }

    #[test]
    fn circular_log_marker_and_wraparound() {
        let tmp = std::env::temp_dir().join(format!("mindone_teed_log_{}", std::process::id()));
        let _ = fs::remove_file(&tmp);
        let mut f = OpenOptions::new()
            .create(true)
            .read(true)
            .write(true)
            .truncate(true)
            .open(&tmp)
            .unwrap();

        let pos0 = find_next_log_pos(&mut f).unwrap();
        assert_eq!(pos0, 0);
        let pos1 = append_log_chunk(&mut f, pos0, b"LINE_ONE\n", 64).unwrap();
        assert_eq!(pos1, 9);
        assert_eq!(find_next_log_pos(&mut f).unwrap(), 9);

        let pos2 = append_log_chunk(&mut f, pos1, b"LINE_TWO_LONGER_ENTRY_1234567890\n", 64).unwrap();
        assert_eq!(pos2, 33);
        let content = fs::read(&tmp).unwrap();
        assert!(content.starts_with(b"LINE_TWO_LONGER_ENTRY_1234567890\n"));
        assert!(content.ends_with(LOG_EOF_MARKER));

        let _ = fs::remove_file(&tmp);
    }

    #[test]
    fn find_next_log_pos_handles_marker_straddling_chunk_boundary() {
        let tmp = std::env::temp_dir().join(format!(
            "mindone_teed_log_chunk_{}",
            std::process::id()
        ));
        let _ = fs::remove_file(&tmp);
        let mut f = OpenOptions::new()
            .create(true)
            .read(true)
            .write(true)
            .truncate(true)
            .open(&tmp)
            .unwrap();

        let prefix_len = 65_536 - 7;
        f.write_all(&vec![b'A'; prefix_len]).unwrap();
        f.write_all(LOG_EOF_MARKER).unwrap();
        f.write_all(b"TRAILING").unwrap();
        assert_eq!(find_next_log_pos(&mut f).unwrap(), prefix_len as u64);

        let _ = fs::remove_file(&tmp);
    }
}
