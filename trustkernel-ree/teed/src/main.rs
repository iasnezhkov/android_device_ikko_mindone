// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#[cfg(target_os = "android")]
mod android_os {
    use std::ffi::{c_char, c_int, c_ulong, c_void, CString};
    use std::fs::{self, File, OpenOptions};
    use std::io::Read;
    use std::os::fd::AsRawFd;
    use std::os::unix::fs::OpenOptionsExt;
    use std::path::{Path, PathBuf};
    use std::sync::atomic::{AtomicBool, Ordering};
    use std::sync::{mpsc, Arc, Condvar, Mutex};
    use std::thread;
    use std::time::Duration;

    use mindone_teed::abi::{
        rpc_shm_flags, MmcIocCmd, TeeRpcCmd, TeeRpcInvoke, TeeShmIo, TeecUuid, TkRpmbArg,
        MMC_IOC_MULTI_CMD, MTK_RPMB_MMC_IOC_CMD, RPMB_IOCTL_GET_RELIABLE_WR_COUNT, TA_MGMT_TA_UUID,
        TEE_ALLOC_SHM_IOC, TEE_ERROR_GENERIC, TEE_GET_FD_FOR_RPC_SHM_IOC, TEE_INSTALL_TA_RESP_IOC,
        TEE_SHM_MAPPED, TEE_SHM_TEMP, TEE_SUCCESS, USERINIT_TA_UUID,
    };
    use mindone_teed::cli::TeedConfig;
    use mindone_teed::fs::{FsEnv, ReeFs};
    use mindone_teed::rpmb::{
        resolve_sdrpmb_region, RpmbHandler, RpmbIo, RpmbRelWrInfo, SdrpmbHandler,
    };
    use mindone_teed::rpc::{
        append_log_chunk, find_next_log_pos, RpcDispatcher, RpcTransport, LOG_MAX_BYTES,
    };
    use mindone_teed::ta::TaStore;

    const TEEC_LOGIN_PUBLIC: u32 = 0;
    const TEEC_MEMREF_TEMP_INPUT: u32 = 5;
    const TEEC_MEMREF_TEMP_OUTPUT: u32 = 6;
    const TEED_VERSION_STR: &[u8] = b"mindone-open-teed-v1.0.0\n";
    const PROC_TEED_VERSION: &str = "/proc/tkcore/tkcore_teed_version";
    const PROC_TKCORE_LOG: &str = "/proc/tkcore/tkcore_log";

    #[repr(C)]
    struct TeecContext {
        devname: [u8; 256],
        handle: u64,
    }

    impl Default for TeecContext {
        fn default() -> Self {
            Self {
                devname: [0u8; 256],
                handle: u64::MAX,
            }
        }
    }

    #[repr(C)]
    #[derive(Default)]
    struct TeecSession {
        fd: c_int,
    }

    #[repr(C)]
    #[derive(Clone, Copy, Default)]
    struct TeecSharedMemory {
        buffer: u64,
        size: u64,
        flags: u32,
        reserved: u32,
        d: u64,
        registered: u64,
    }

    #[repr(C)]
    #[derive(Clone, Copy, Default)]
    struct TeecParam {
        words: [u64; 3],
    }

    #[repr(C)]
    #[derive(Default)]
    struct TeecOperation {
        started: u32,
        param_types: u32,
        params: [TeecParam; 4],
        session: u64,
        mem_refs: [TeecSharedMemory; 4],
        flags: u64,
    }

    #[repr(C)]
    struct MmcIocMultiCmd3 {
        num_of_cmds: u64,
        cmds: [MmcIocCmd; 3],
    }

    extern "C" {
        fn teed_sys_drop_privs() -> c_int;
        fn teed_sys_set_thread_name(name: *const c_char) -> c_int;
        fn teed_sys_daemonize() -> c_int;
        fn teed_sys_prop_get(name: *const c_char, value: *mut c_char, cap: usize) -> c_int;
        fn teed_sys_prop_set(name: *const c_char, value: *const c_char) -> c_int;
        fn teed_sys_open_rw(path: *const c_char) -> c_int;
        fn teed_sys_close(fd: c_int) -> c_int;
        fn teed_sys_read(fd: c_int, buf: *mut c_void, len: usize) -> isize;
        fn teed_sys_write(fd: c_int, buf: *const c_void, len: usize) -> isize;
        fn teed_sys_ioctl(fd: c_int, req: c_ulong, arg: *mut c_void) -> c_int;
        fn teed_sys_mmap_rw(fd: c_int, size: usize) -> *mut c_void;
        fn teed_sys_munmap(ptr: *mut c_void, size: usize) -> c_int;
        fn teed_sys_syncfs(fd: c_int) -> c_int;
        fn teed_sys_gettimeofday(sec: *mut u32, msec: *mut u32) -> c_int;
        fn teed_sys_format_log_header(buf: *mut c_char, cap: usize);
        fn teed_sys_log(prio: c_int, msg: *const c_char);

        fn TEEC_InitializeContext(name: *const c_char, ctx: *mut TeecContext) -> u32;
        fn TEEC_FinalizeContext(ctx: *mut TeecContext);
        fn TEEC_OpenSession(
            ctx: *mut TeecContext,
            session: *mut TeecSession,
            destination: *const TeecUuid,
            connection_method: u32,
            connection_data: *const c_void,
            operation: *mut TeecOperation,
            return_origin: *mut u32,
        ) -> u32;
        fn TEEC_CloseSession(session: *mut TeecSession);
        fn TEEC_InvokeCommand(
            session: *mut TeecSession,
            command_id: u32,
            operation: *mut TeecOperation,
            return_origin: *mut u32,
        ) -> u32;
    }

    fn log_msg(prio: c_int, msg: &str) {
        if let Ok(c) = CString::new(msg) {
            unsafe {
                teed_sys_log(prio, c.as_ptr());
            }
        }
    }

    fn set_thread_name(name: &str) {
        if let Ok(c) = CString::new(name) {
            unsafe {
                let _ = teed_sys_set_thread_name(c.as_ptr());
            }
        }
    }

    fn prop_get(name: &str) -> String {
        let cname = match CString::new(name) {
            Ok(c) => c,
            Err(_) => return String::new(),
        };
        let mut buf = [0u8; 128];
        let n = unsafe {
            teed_sys_prop_get(
                cname.as_ptr(),
                buf.as_mut_ptr().cast::<c_char>(),
                buf.len(),
            )
        };
        if n <= 0 {
            return String::new();
        }
        let len = (n as usize).min(buf.len() - 1);
        String::from_utf8_lossy(&buf[..len]).into_owned()
    }

    fn prop_set(name: &str, value: &str) -> bool {
        let (Ok(cn), Ok(cv)) = (CString::new(name), CString::new(value)) else {
            return false;
        };
        unsafe { teed_sys_prop_set(cn.as_ptr(), cv.as_ptr()) == 0 }
    }

    struct AndroidRpmbIo {
        fd: c_int,
    }

    impl Drop for AndroidRpmbIo {
        fn drop(&mut self) {
            if self.fd >= 0 {
                unsafe {
                    let _ = teed_sys_close(self.fd);
                }
                self.fd = -1;
            }
        }
    }

    impl RpmbIo for AndroidRpmbIo {
        fn ioctl_get_rel_wr_count(&mut self, info: &mut RpmbRelWrInfo) -> Result<(), i32> {
            let rc = unsafe {
                teed_sys_ioctl(
                    self.fd,
                    RPMB_IOCTL_GET_RELIABLE_WR_COUNT as c_ulong,
                    (info as *mut RpmbRelWrInfo).cast(),
                )
            };
            if rc < 0 {
                Err(rc)
            } else {
                Ok(())
            }
        }

        fn ioctl_mmc_cmd(&mut self, cmd: &mut MmcIocCmd) -> Result<(), i32> {
            let rc = unsafe {
                teed_sys_ioctl(
                    self.fd,
                    MTK_RPMB_MMC_IOC_CMD as c_ulong,
                    (cmd as *mut MmcIocCmd).cast(),
                )
            };
            if rc < 0 {
                Err(rc)
            } else {
                Ok(())
            }
        }

        fn ioctl_mmc_multi(&mut self, cmds: &mut [MmcIocCmd]) -> Result<(), i32> {
            if cmds.is_empty() || cmds.len() > 3 {
                return Err(-22);
            }
            let mut multi = MmcIocMultiCmd3 {
                num_of_cmds: cmds.len() as u64,
                cmds: [MmcIocCmd::default(); 3],
            };
            multi.cmds[..cmds.len()].copy_from_slice(cmds);
            let rc = unsafe {
                teed_sys_ioctl(
                    self.fd,
                    MMC_IOC_MULTI_CMD as c_ulong,
                    (&mut multi as *mut MmcIocMultiCmd3).cast(),
                )
            };
            if rc < 0 {
                return Err(rc);
            }
            cmds.copy_from_slice(&multi.cmds[..cmds.len()]);
            Ok(())
        }

        fn ioctl_tk_frames(&mut self, req: u64, arg: &mut TkRpmbArg) -> Result<(), i32> {
            let rc = unsafe {
                teed_sys_ioctl(
                    self.fd,
                    req as c_ulong,
                    (arg as *mut TkRpmbArg).cast(),
                )
            };
            if rc < 0 {
                Err(rc)
            } else {
                Ok(())
            }
        }

        fn read_sysfs_cid(&self, dev_name: &str) -> Option<Vec<u8>> {
            let base = dev_name.strip_suffix("rpmb").unwrap_or(dev_name);
            let primary = format!("/sys/block/{base}/device/cid");
            if let Ok(bytes) = fs::read(&primary) {
                return Some(bytes);
            }
            let direct = format!("/sys/block/{dev_name}/device/cid");
            fs::read(&direct).ok()
        }

        fn sleep_ms(&self, ms: u64) {
            thread::sleep(Duration::from_millis(ms));
        }
    }

    struct AndroidFsEnv {
        fs_state_prop: String,
    }

    impl FsEnv for AndroidFsEnv {
        fn wait_fs_ready(&self) -> bool {
            for _ in 0..100 {
                if prop_get(&self.fs_state_prop) == "ready" {
                    return true;
                }
                thread::sleep(Duration::from_millis(100));
            }
            log_msg(1, &format!("timed out waiting for {}", self.fs_state_prop));
            false
        }

        fn syncfs(&self, file: &File) -> std::io::Result<()> {
            let rc = unsafe { teed_sys_syncfs(file.as_raw_fd()) };
            if rc < 0 {
                Err(std::io::Error::from_raw_os_error(-rc))
            } else {
                Ok(())
            }
        }
    }

    struct MappedShm {
        ptr: *mut u8,
        len: usize,
        fd: c_int,
    }

    unsafe impl Send for MappedShm {}

    impl MappedShm {
        fn as_slice(&self) -> &[u8] {
            if self.ptr.is_null() || self.len == 0 {
                &[]
            } else {
                unsafe { std::slice::from_raw_parts(self.ptr, self.len) }
            }
        }

        fn as_mut_slice(&mut self) -> &mut [u8] {
            if self.ptr.is_null() || self.len == 0 {
                &mut []
            } else {
                unsafe { std::slice::from_raw_parts_mut(self.ptr, self.len) }
            }
        }
    }

    impl AsRef<[u8]> for MappedShm {
        fn as_ref(&self) -> &[u8] {
            self.as_slice()
        }
    }

    impl AsMut<[u8]> for MappedShm {
        fn as_mut(&mut self) -> &mut [u8] {
            self.as_mut_slice()
        }
    }

    impl Drop for MappedShm {
        fn drop(&mut self) {
            if !self.ptr.is_null() && self.len > 0 {
                unsafe {
                    let _ = teed_sys_munmap(self.ptr.cast(), self.len);
                }
                self.ptr = std::ptr::null_mut();
            }
            if self.fd >= 0 {
                unsafe {
                    let _ = teed_sys_close(self.fd);
                }
                self.fd = -1;
            }
        }
    }

    struct InstallTaJob {
        param0: MappedShm,
        param1: MappedShm,
    }

    struct AndroidRpcTransport {
        dev_fd: c_int,
        install_tx: mpsc::Sender<InstallTaJob>,
    }

    impl RpcTransport for AndroidRpcTransport {
        type ParamBuf = MappedShm;
        type ShmHandle = MappedShm;

        fn read_invoke(&mut self) -> Result<Option<(TeeRpcInvoke, usize)>, i32> {
            let mut inv = TeeRpcInvoke::default();
            let n = unsafe {
                teed_sys_read(
                    self.dev_fd,
                    (&mut inv as *mut TeeRpcInvoke).cast(),
                    std::mem::size_of::<TeeRpcInvoke>(),
                )
            };
            if n < 0 {
                return Err(n as i32);
            }
            if n == 0 {
                return Ok(None);
            }
            Ok(Some((inv, n as usize)))
        }

        fn write_invoke(&mut self, inv: &TeeRpcInvoke) -> Result<(), i32> {
            let len = inv.wire_len().ok_or(-22)?;
            let n = unsafe {
                teed_sys_write(self.dev_fd, (inv as *const TeeRpcInvoke).cast(), len)
            };
            if n < 0 {
                Err(n as i32)
            } else {
                Ok(())
            }
        }

        fn map_rpc_param(&mut self, cmd: &TeeRpcCmd) -> Result<Self::ParamBuf, i32> {
            if cmd.size == 0 {
                return Err(-22);
            }
            let mut shm_io = TeeShmIo {
                buffer: cmd.buffer,
                size: cmd.size,
                flags: rpc_shm_flags(cmd.r#type),
                fd_shm: 0,
                registered: 0,
            };
            let rc = unsafe {
                teed_sys_ioctl(
                    self.dev_fd,
                    TEE_GET_FD_FOR_RPC_SHM_IOC as c_ulong,
                    (&mut shm_io as *mut TeeShmIo).cast(),
                )
            };
            if rc < 0 || shm_io.fd_shm <= 0 {
                return Err(if rc < 0 { rc } else { -12 });
            }
            let ptr = unsafe { teed_sys_mmap_rw(shm_io.fd_shm, cmd.size as usize) };
            if ptr.is_null() {
                unsafe {
                    let _ = teed_sys_close(shm_io.fd_shm);
                }
                return Err(-12);
            }
            Ok(MappedShm {
                ptr: ptr.cast::<u8>(),
                len: cmd.size as usize,
                fd: shm_io.fd_shm,
            })
        }

        fn unmap_rpc_param(&mut self, param: Self::ParamBuf) {
            drop(param);
        }

        fn alloc_shm(&mut self, size: usize) -> Result<(Self::ShmHandle, u64, i32), i32> {
            if size == 0 || size > u32::MAX as usize {
                return Err(-22);
            }
            let mut shm_io = TeeShmIo {
                buffer: 0,
                size: size as u32,
                flags: TEE_SHM_MAPPED | TEE_SHM_TEMP,
                fd_shm: 0,
                registered: 0,
            };
            let rc = unsafe {
                teed_sys_ioctl(
                    self.dev_fd,
                    TEE_ALLOC_SHM_IOC as c_ulong,
                    (&mut shm_io as *mut TeeShmIo).cast(),
                )
            };
            if rc < 0 || shm_io.fd_shm <= 0 {
                return Err(if rc < 0 { rc } else { -12 });
            }
            let ptr = unsafe { teed_sys_mmap_rw(shm_io.fd_shm, size) };
            if ptr.is_null() {
                unsafe {
                    let _ = teed_sys_close(shm_io.fd_shm);
                }
                return Err(-12);
            }
            let va = ptr as usize as u64;
            let fd = shm_io.fd_shm;
            Ok((
                MappedShm {
                    ptr: ptr.cast::<u8>(),
                    len: size,
                    fd,
                },
                va,
                fd,
            ))
        }

        fn free_shm(&mut self, handle: Self::ShmHandle) {
            drop(handle);
        }

        fn gettimeofday(&self) -> (u32, u32) {
            let mut sec = 0u32;
            let mut msec = 0u32;
            unsafe {
                let _ = teed_sys_gettimeofday(&mut sec, &mut msec);
            }
            (sec, msec)
        }

        fn submit_install_ta(&mut self, param0: Self::ParamBuf, param1: Self::ParamBuf) -> i32 {
            match self.install_tx.send(InstallTaJob { param0, param1 }) {
                Ok(()) => 0,
                Err(_) => -1,
            }
        }
    }

    fn param_types(t0: u32, t1: u32, t2: u32, t3: u32) -> u32 {
        (t0 & 0xF) | ((t1 & 0xF) << 4) | ((t2 & 0xF) << 8) | ((t3 & 0xF) << 12)
    }

    fn wait_nonempty_prop(name: &str) -> Vec<u8> {
        for _ in 0..150 {
            let val = prop_get(name);
            if !val.is_empty() {
                let mut bytes = val.into_bytes();
                bytes.push(0);
                return bytes;
            }
            thread::sleep(Duration::from_millis(100));
        }
        log_msg(1, &format!("timed out waiting for {name}"));
        vec![0]
    }

    fn run_userinit_thread(
        tzdev: CString,
        ready_prop: String,
        trigger: Arc<(Mutex<bool>, Condvar)>,
        userinit_done: Arc<AtomicBool>,
    ) {
        set_thread_name("tkuinit");
        let (lock, cvar) = &*trigger;
        let mut ready = lock.lock().unwrap_or_else(|e| e.into_inner());
        while !*ready {
            ready = cvar.wait(ready).unwrap_or_else(|e| e.into_inner());
        }
        drop(ready);

        let mut brand = wait_nonempty_prop("ro.product.brand");
        let mut model = wait_nonempty_prop("ro.product.model");
        let mut platform = wait_nonempty_prop("ro.board.platform");

        let mut userinit_ok = false;
        let mut ctx = TeecContext::default();
        let res = unsafe { TEEC_InitializeContext(tzdev.as_ptr(), &mut ctx) };
        if res == TEE_SUCCESS {
            let mut sess = TeecSession::default();
            let mut origin = 0u32;
            let open_res = unsafe {
                TEEC_OpenSession(
                    &mut ctx,
                    &mut sess,
                    &USERINIT_TA_UUID,
                    TEEC_LOGIN_PUBLIC,
                    std::ptr::null(),
                    std::ptr::null_mut(),
                    &mut origin,
                )
            };
            if open_res == TEE_SUCCESS {
                let mut op = TeecOperation {
                    param_types: param_types(
                        TEEC_MEMREF_TEMP_INPUT,
                        TEEC_MEMREF_TEMP_INPUT,
                        TEEC_MEMREF_TEMP_INPUT,
                        0,
                    ),
                    ..Default::default()
                };
                op.params[0].words[0] = brand.as_mut_ptr() as usize as u64;
                op.params[0].words[1] = brand.len() as u64;
                op.params[1].words[0] = model.as_mut_ptr() as usize as u64;
                op.params[1].words[1] = model.len() as u64;
                op.params[2].words[0] = platform.as_mut_ptr() as usize as u64;
                op.params[2].words[1] = platform.len() as u64;
                let invoke_res = unsafe { TEEC_InvokeCommand(&mut sess, 0, &mut op, &mut origin) };
                if invoke_res == TEE_SUCCESS {
                    userinit_ok = true;
                } else {
                    log_msg(
                        1,
                        &format!("tkuinit invoke failed: 0x{invoke_res:08x} origin={origin}"),
                    );
                }
                unsafe {
                    TEEC_CloseSession(&mut sess);
                }
            } else {
                log_msg(
                    1,
                    &format!("tkuinit open session failed: 0x{open_res:08x} origin={origin}"),
                );
            }
            unsafe {
                TEEC_FinalizeContext(&mut ctx);
            }
        } else {
            log_msg(1, &format!("tkuinit init context failed: 0x{res:08x}"));
        }

        userinit_done.store(true, Ordering::Release);
        if userinit_ok {
            let _ = prop_set(&ready_prop, "true");
        }
    }

    fn run_ta_mgmt_thread(
        dev_fd: c_int,
        tzdev: CString,
        ta_store: TaStore,
        rx: mpsc::Receiver<InstallTaJob>,
    ) {
        set_thread_name("tkta_mgmt");
        while let Ok(mut job) = rx.recv() {
            let mut ctx = TeecContext::default();
            let mut final_res = unsafe { TEEC_InitializeContext(tzdev.as_ptr(), &mut ctx) };
            if final_res == TEE_SUCCESS {
                let mut sess = TeecSession::default();
                let mut origin = 0u32;
                final_res = unsafe {
                    TEEC_OpenSession(
                        &mut ctx,
                        &mut sess,
                        &TA_MGMT_TA_UUID,
                        TEEC_LOGIN_PUBLIC,
                        std::ptr::null(),
                        std::ptr::null_mut(),
                        &mut origin,
                    )
                };
                if final_res == TEE_SUCCESS {
                    let mut op = TeecOperation {
                        param_types: param_types(
                            TEEC_MEMREF_TEMP_INPUT,
                            TEEC_MEMREF_TEMP_OUTPUT,
                            0,
                            0,
                        ),
                        ..Default::default()
                    };
                    op.params[0].words[0] = job.param0.ptr as usize as u64;
                    op.params[0].words[1] = job.param0.len as u64;
                    op.params[1].words[0] = job.param1.ptr as usize as u64;
                    op.params[1].words[1] = job.param1.len as u64;
                    final_res = unsafe { TEEC_InvokeCommand(&mut sess, 0, &mut op, &mut origin) };
                    if final_res == TEE_SUCCESS {
                        let out_len = (op.params[1].words[1] as usize).min(job.param1.len);
                        final_res = ta_store
                            .apply_install_ta_response(job.param1.as_mut_slice(), out_len);
                    }
                    unsafe {
                        TEEC_CloseSession(&mut sess);
                    }
                }
                unsafe {
                    TEEC_FinalizeContext(&mut ctx);
                }
            }
            if final_res != TEE_SUCCESS {
                let out = job.param1.as_mut_slice();
                if out.len() >= 4 {
                    let code = if final_res == 0 {
                        TEE_ERROR_GENERIC
                    } else {
                        final_res
                    };
                    out[0..4].copy_from_slice(&code.to_le_bytes());
                }
            }
            drop(job);
            unsafe {
                let _ = teed_sys_ioctl(
                    dev_fd,
                    TEE_INSTALL_TA_RESP_IOC as c_ulong,
                    std::ptr::null_mut(),
                );
            }
        }
    }

    fn run_log_thread(logpath: PathBuf, fs_state_prop: String, log_state_prop: String) {
        set_thread_name("tklog");
        let mut proc_file = match File::open(PROC_TKCORE_LOG) {
            Ok(f) => f,
            Err(_) => return,
        };
        while prop_get(&fs_state_prop) != "ready" {
            thread::sleep(Duration::from_millis(100));
        }
        let mut out_file = match OpenOptions::new()
            .create(true)
            .read(true)
            .write(true)
            .truncate(false)
            .mode(0o644)
            .open(&logpath)
        {
            Ok(f) => f,
            Err(_) => return,
        };
        let _ = prop_set(&log_state_prop, "ready");
        while prop_get(&log_state_prop) != "enable" {
            thread::sleep(Duration::from_millis(100));
        }
        let mut pos = find_next_log_pos(&mut out_file).unwrap_or(0);
        let mut hdr_buf = [0u8; 64];
        unsafe {
            teed_sys_format_log_header(hdr_buf.as_mut_ptr().cast::<c_char>(), hdr_buf.len());
        }
        let hdr_len = hdr_buf
            .iter()
            .position(|&b| b == 0)
            .unwrap_or(hdr_buf.len());
        if let Ok(next) = append_log_chunk(&mut out_file, pos, &hdr_buf[..hdr_len], LOG_MAX_BYTES) {
            pos = next;
        }
        let mut buf = [0u8; 4096];
        loop {
            match proc_file.read(&mut buf) {
                Ok(0) => {
                    thread::sleep(Duration::from_millis(200));
                }
                Ok(n) => {
                    if let Ok(next) =
                        append_log_chunk(&mut out_file, pos, &buf[..n], LOG_MAX_BYTES)
                    {
                        pos = next;
                    }
                }
                Err(ref e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
                Err(_) => break,
            }
        }
    }

    fn open_rpmb(devs: &[String]) -> Option<RpmbHandler<AndroidRpmbIo>> {
        for dev in devs {
            let Ok(cpath) = CString::new(dev.as_str()) else {
                continue;
            };
            let fd = unsafe { teed_sys_open_rw(cpath.as_ptr()) };
            if fd < 0 {
                continue;
            }
            if let Ok(handler) = RpmbHandler::init(dev.clone(), AndroidRpmbIo { fd }) {
                return Some(handler);
            }
        }
        None
    }

    fn init_sdrpmb(path_opt: Option<&str>) -> SdrpmbHandler {
        let Some(dev_path) = path_opt else {
            return SdrpmbHandler::disabled();
        };
        match resolve_sdrpmb_region(Path::new(dev_path), Path::new("/sys/class/block")) {
            Some(region) => SdrpmbHandler::enabled(region),
            None => {
                log_msg(1, &format!("refusing unsafe sdrpmbdev: {dev_path}"));
                SdrpmbHandler::disabled()
            }
        }
    }

    pub fn run() -> i32 {
        let drop_rc = unsafe { teed_sys_drop_privs() };
        if drop_rc != 0 {
            log_msg(1, &format!("drop_privs failed: {drop_rc}"));
            return 1;
        }
        let cfg = match TeedConfig::parse_args(std::env::args()) {
            Ok(c) => c,
            Err(e) => {
                log_msg(1, &format!("invalid args: {e}"));
                return 1;
            }
        };
        let Ok(tz_cpath) = CString::new(cfg.tzdev.as_str()) else {
            log_msg(1, "invalid tzdev path");
            return 1;
        };
        let prot_dir = cfg.select_writable_prot();
        let rpmb = open_rpmb(&cfg.rpmbdevs);
        let sdrpmb = init_sdrpmb(cfg.sdrpmbdev.as_deref());

        if cfg.daemon {
            let rc = unsafe { teed_sys_daemonize() };
            if rc < 0 {
                log_msg(1, &format!("daemonize failed: {rc}"));
                return 1;
            }
        }

        set_thread_name("tkearlyinit");
        set_thread_name("teed");

        let userinit_trigger = Arc::new((Mutex::new(false), Condvar::new()));
        let userinit_done = Arc::new(AtomicBool::new(false));
        let trigger_clone = Arc::clone(&userinit_trigger);
        let done_clone = Arc::clone(&userinit_done);
        let userinit_tzdev = tz_cpath.clone();
        let ready_prop = cfg.prop_name("ready");
        let userinit_handle = thread::spawn(move || {
            run_userinit_thread(userinit_tzdev, ready_prop, trigger_clone, done_clone);
        });

        let _log_handle = cfg.logpath.clone().map(|logpath| {
            let fs_prop = cfg.prop_name("fs.state");
            let log_prop = cfg.prop_name("log.state");
            thread::spawn(move || {
                run_log_thread(logpath, fs_prop, log_prop);
            })
        });

        let dev_fd = unsafe { teed_sys_open_rw(tz_cpath.as_ptr()) };
        if dev_fd < 0 {
            log_msg(1, &format!("failed to open {}: {dev_fd}", cfg.tzdev));
            return 1;
        }

        let ta_store = TaStore::new(cfg.systapath.clone(), cfg.sptapath.clone());
        let (install_tx, install_rx) = mpsc::channel();
        let ta_mgmt_store = ta_store.clone();
        let ta_mgmt_tzdev = tz_cpath.clone();
        let ta_mgmt_handle = thread::spawn(move || {
            run_ta_mgmt_thread(dev_fd, ta_mgmt_tzdev, ta_mgmt_store, install_rx);
        });

        let _ = fs::write(PROC_TEED_VERSION, TEED_VERSION_STR);

        {
            let (lock, cvar) = &*userinit_trigger;
            let mut ready = lock.lock().unwrap_or_else(|e| e.into_inner());
            *ready = true;
            cvar.notify_all();
        }

        let fs_env = AndroidFsEnv {
            fs_state_prop: cfg.prop_name("fs.state"),
        };
        let ree_fs = ReeFs::new(
            cfg.datapath.clone(),
            prot_dir,
            cfg.prebuilt.clone(),
            cfg.nofrp,
            fs_env,
        );
        let transport = AndroidRpcTransport { dev_fd, install_tx };
        let mut dispatcher =
            RpcDispatcher::new(transport, ree_fs, ta_store, rpmb, sdrpmb, userinit_done);
        dispatcher.run_loop();

        drop(dispatcher);
        let _ = ta_mgmt_handle.join();
        let _ = userinit_handle.join();
        unsafe {
            let _ = teed_sys_close(dev_fd);
        }
        0
    }
}

#[cfg(target_os = "android")]
fn main() {
    std::process::exit(android_os::run());
}

#[cfg(not(target_os = "android"))]
fn main() {
    if let Err(err) = mindone_teed::cli::TeedConfig::parse_args(std::env::args()) {
        eprintln!("{err}");
        std::process::exit(1);
    }
}
