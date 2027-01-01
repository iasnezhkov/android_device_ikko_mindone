// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#![allow(clippy::missing_safety_doc)]

pub mod abi;
pub mod transport;

use core::ffi::c_void;
use std::sync::atomic::{AtomicBool, AtomicPtr, AtomicU32, Ordering};
use std::sync::Mutex;

use crate::abi::{
    TeeCmdIo, TeeShmIo, TeeSptaInstDesc, TeecContext, TeecNsCallback, TeecOperation, TeecResult,
    TeecSession, TeecSharedMemory, TeecUuid, TEEC_CONFIG_PAYLOAD_REF_COUNT, TEEC_DEFAULT_DEVICE,
    TEEC_DEVNAME_LEN, TEEC_ERROR_BAD_PARAMETERS, TEEC_ERROR_COMMUNICATION, TEEC_ERROR_GENERIC,
    TEEC_ERROR_ITEM_NOT_FOUND, TEEC_ERROR_NOT_IMPLEMENTED, TEEC_ERROR_NOT_SUPPORTED,
    TEEC_ERROR_OUT_OF_MEMORY, TEEC_LOGIN_APPLICATION, TEEC_LOGIN_GROUP,
    TEEC_LOGIN_GROUP_APPLICATION, TEEC_LOGIN_PUBLIC, TEEC_LOGIN_USER, TEEC_LOGIN_USER_APPLICATION,
    TEEC_MEMREF_PARTIAL_INOUT, TEEC_MEMREF_PARTIAL_INPUT, TEEC_MEMREF_PARTIAL_OUTPUT,
    TEEC_MEMREF_PERMANENT, TEEC_MEMREF_WHOLE, TEEC_MEM_DMABUF, TEEC_MEM_INPUT, TEEC_MEM_NONSECURE,
    TEEC_MEM_OUTPUT, TEEC_ORIGIN_API, TEEC_ORIGIN_COMMS, TEEC_SUCCESS, TEE_ALLOC_SHM_IOC,
    TEE_ALLOC_SHM_PERM_IOC, TEE_DELETE_TA_IOC, TEE_INSTALL_TA_IOC, TEE_INVOKE_COMMAND_IOC,
    TEE_OPEN_SESSION_IOC, TEE_QUERY_DRV_FEATURE_IOC, TEE_REQUEST_CANCELLATION_IOC,
};
use crate::transport::TeecTransport;

static DRV_FEATURE_PROBED: AtomicBool = AtomicBool::new(false);
static DRV_FEATURE_FLAGS: AtomicU32 = AtomicU32::new(0);
static NS_CALLBACK: Mutex<Option<TeecNsCallback>> = Mutex::new(None);

const MIN_MMAP_LEN: usize = 8;

struct ShmFdGuard<'a, T: TeecTransport> {
    transport: &'a T,
    fd: i32,
    armed: bool,
}

impl<'a, T: TeecTransport> ShmFdGuard<'a, T> {
    fn new(transport: &'a T, fd: i32) -> Self {
        Self {
            transport,
            fd,
            armed: true,
        }
    }

    fn disarm(&mut self) {
        self.armed = false;
    }
}

impl<T: TeecTransport> Drop for ShmFdGuard<'_, T> {
    fn drop(&mut self) {
        if self.armed && self.fd > 0 {
            let _ = self.transport.close_fd(self.fd);
        }
    }
}

fn store_op_session(op: *mut TeecOperation, session: *mut TeecSession) {
    unsafe {
        let slot = AtomicPtr::from_ptr(core::ptr::addr_of_mut!((*op).session));
        slot.store(session, Ordering::Release);
    }
}

fn load_op_session(op: *mut TeecOperation) -> *mut TeecSession {
    unsafe {
        let slot = AtomicPtr::from_ptr(core::ptr::addr_of_mut!((*op).session));
        slot.load(Ordering::Acquire)
    }
}

unsafe fn validate_operation_params(op: *const TeecOperation) -> Result<(), TeecResult> {
    let param_types = unsafe { (*op).param_types };
    for i in 0..TEEC_CONFIG_PAYLOAD_REF_COUNT {
        let ptype = (param_types >> (i * 4)) & 0xF;
        match ptype {
            TEEC_MEMREF_WHOLE => {
                let memref = unsafe { (*op).params[i].memref };
                if memref.parent.is_null() {
                    return Err(TEEC_ERROR_BAD_PARAMETERS);
                }
            }
            TEEC_MEMREF_PARTIAL_INPUT | TEEC_MEMREF_PARTIAL_OUTPUT | TEEC_MEMREF_PARTIAL_INOUT => {
                let memref = unsafe { (*op).params[i].memref };
                if memref.parent.is_null() {
                    return Err(TEEC_ERROR_BAD_PARAMETERS);
                }
                let parent_size = unsafe { (*memref.parent).size };
                match memref.offset.checked_add(memref.size) {
                    Some(end) if end <= parent_size => {}
                    _ => return Err(TEEC_ERROR_BAD_PARAMETERS),
                }
            }
            _ => {}
        }
    }
    Ok(())
}

fn write_origin(origin: *mut u32, val: u32) {
    if !origin.is_null() {
        unsafe {
            *origin = val;
        }
    }
}

unsafe fn read_c_str_bytes(ptr: *const u8) -> Option<([u8; TEEC_DEVNAME_LEN], usize)> {
    if ptr.is_null() {
        return None;
    }
    let mut out = [0u8; TEEC_DEVNAME_LEN];
    let mut len = 0usize;
    unsafe {
        while len < TEEC_DEVNAME_LEN {
            let b = *ptr.add(len);
            out[len] = b;
            if b == 0 {
                return Some((out, len + 1));
            }
            len += 1;
        }
    }
    None
}

unsafe fn build_device_path(name: *const u8) -> Result<[u8; TEEC_DEVNAME_LEN], TeecResult> {
    let mut dev = [0u8; TEEC_DEVNAME_LEN];
    if name.is_null() {
        dev[..TEEC_DEFAULT_DEVICE.len()].copy_from_slice(TEEC_DEFAULT_DEVICE);
        return Ok(dev);
    }
    let (raw_buf, raw_len) = match unsafe { read_c_str_bytes(name) } {
        Some(pair) => pair,
        None => return Err(TEEC_ERROR_BAD_PARAMETERS),
    };
    let raw = &raw_buf[..raw_len];
    let name_no_nul = &raw[..raw_len - 1];
    if name_no_nul.is_empty() {
        dev[..TEEC_DEFAULT_DEVICE.len()].copy_from_slice(TEEC_DEFAULT_DEVICE);
        return Ok(dev);
    }
    if name_no_nul[0] == b'/' {
        if raw.len() > TEEC_DEVNAME_LEN {
            return Err(TEEC_ERROR_BAD_PARAMETERS);
        }
        dev[..raw.len()].copy_from_slice(raw);
    } else {
        const PREFIX: &[u8] = b"/dev/";
        if PREFIX.len() + raw.len() > TEEC_DEVNAME_LEN {
            return Err(TEEC_ERROR_BAD_PARAMETERS);
        }
        dev[..PREFIX.len()].copy_from_slice(PREFIX);
        dev[PREFIX.len()..PREFIX.len() + raw.len()].copy_from_slice(raw);
    }
    Ok(dev)
}

pub unsafe fn initialize_context<T: TeecTransport>(
    transport: &T,
    name: *const u8,
    context: *mut TeecContext,
) -> TeecResult {
    if context.is_null() {
        return TEEC_ERROR_BAD_PARAMETERS;
    }
    unsafe {
        (*context).handle.fd = -1;
    }
    let dev = match unsafe { build_device_path(name) } {
        Ok(d) => d,
        Err(e) => return e,
    };
    let fd = match transport.open_device(&dev) {
        Ok(f) => f,
        Err(_) => return TEEC_ERROR_ITEM_NOT_FOUND,
    };
    if !DRV_FEATURE_PROBED.swap(true, Ordering::AcqRel) {
        let feat = transport
            .ioctl_query_feature(fd, TEE_QUERY_DRV_FEATURE_IOC)
            .unwrap_or(0);
        DRV_FEATURE_FLAGS.store(feat, Ordering::Release);
    }
    unsafe {
        (*context).devname = dev;
        (*context).handle.fd = fd;
    }
    TEEC_SUCCESS
}

pub fn drv_feature_flags() -> u32 {
    DRV_FEATURE_FLAGS.load(Ordering::Acquire)
}

pub unsafe fn finalize_context<T: TeecTransport>(transport: &T, context: *mut TeecContext) {
    if context.is_null() {
        return;
    }
    unsafe {
        if (*context).handle.fd >= 0 {
            let _ = transport.close_fd((*context).handle.fd);
            (*context).handle.fd = -1;
        }
    }
}

#[allow(clippy::too_many_arguments)]
pub unsafe fn open_session<T: TeecTransport>(
    transport: &T,
    context: *mut TeecContext,
    session: *mut TeecSession,
    destination: *const TeecUuid,
    connection_method: u32,
    connection_data: *const c_void,
    operation: *mut TeecOperation,
    return_origin: *mut u32,
) -> TeecResult {
    if context.is_null() || session.is_null() || destination.is_null() {
        write_origin(return_origin, TEEC_ORIGIN_API);
        return TEEC_ERROR_BAD_PARAMETERS;
    }
    let ctx_fd = unsafe { (*context).handle.fd };
    if ctx_fd < 0 {
        write_origin(return_origin, TEEC_ORIGIN_API);
        return TEEC_ERROR_BAD_PARAMETERS;
    }

    let mut login_payload: [u32; 2] = [connection_method, 0];
    let (data_ptr, data_size): (*const c_void, u32) = match connection_method {
        TEEC_LOGIN_PUBLIC => (core::ptr::null(), 0),
        TEEC_LOGIN_USER | TEEC_LOGIN_APPLICATION | TEEC_LOGIN_USER_APPLICATION => {
            (login_payload.as_ptr().cast(), 8)
        }
        TEEC_LOGIN_GROUP | TEEC_LOGIN_GROUP_APPLICATION => {
            if connection_data.is_null() {
                write_origin(return_origin, TEEC_ORIGIN_API);
                return TEEC_ERROR_BAD_PARAMETERS;
            }
            login_payload[1] = unsafe { core::ptr::read_unaligned(connection_data.cast::<u32>()) };
            (login_payload.as_ptr().cast(), 8)
        }
        _ => {
            write_origin(return_origin, TEEC_ORIGIN_API);
            return TEEC_ERROR_NOT_SUPPORTED;
        }
    };

    if !operation.is_null() {
        if let Err(err) = unsafe { validate_operation_params(operation) } {
            write_origin(return_origin, TEEC_ORIGIN_API);
            return err;
        }
    }

    let mut dummy_op = TeecOperation::default();
    let op_ptr = if operation.is_null() {
        &mut dummy_op as *mut TeecOperation
    } else {
        operation
    };

    unsafe {
        (*session).fd = -1;
    }

    let mut cmd = TeeCmdIo {
        err: TEEC_SUCCESS,
        origin: TEEC_ORIGIN_COMMS,
        cmd: 0,
        fd_sess: -1,
        uuid_u64: destination as usize as u64,
        data_u64: data_ptr as usize as u64,
        op_u64: op_ptr as usize as u64,
        data_size,
        reserved: 0,
    };

    let ioctl_res = transport.ioctl_cmd(ctx_fd, TEE_OPEN_SESSION_IOC, &mut cmd);
    if ioctl_res.is_err() {
        if cmd.fd_sess >= 0 {
            let _ = transport.close_fd(cmd.fd_sess);
        }
        unsafe {
            (*session).fd = -1;
        }
        if cmd.err != TEEC_SUCCESS {
            write_origin(return_origin, cmd.origin);
            return cmd.err;
        }
        write_origin(return_origin, TEEC_ORIGIN_COMMS);
        return TEEC_ERROR_COMMUNICATION;
    }

    write_origin(return_origin, cmd.origin);
    if cmd.err != TEEC_SUCCESS {
        if cmd.fd_sess >= 0 {
            let _ = transport.close_fd(cmd.fd_sess);
        }
        unsafe {
            (*session).fd = -1;
        }
        return cmd.err;
    }

    if cmd.fd_sess < 0 {
        write_origin(return_origin, TEEC_ORIGIN_COMMS);
        return TEEC_ERROR_COMMUNICATION;
    }

    unsafe {
        (*session).fd = cmd.fd_sess;
    }
    TEEC_SUCCESS
}

pub unsafe fn close_session<T: TeecTransport>(transport: &T, session: *mut TeecSession) {
    if session.is_null() {
        return;
    }
    unsafe {
        if (*session).fd >= 0 {
            let _ = transport.close_fd((*session).fd);
            (*session).fd = -1;
        }
    }
}

pub unsafe fn invoke_command<T: TeecTransport>(
    transport: &T,
    session: *mut TeecSession,
    command_id: u32,
    operation: *mut TeecOperation,
    return_origin: *mut u32,
) -> TeecResult {
    if session.is_null() {
        write_origin(return_origin, TEEC_ORIGIN_API);
        return TEEC_ERROR_BAD_PARAMETERS;
    }
    let sess_fd = unsafe { (*session).fd };
    if sess_fd < 0 {
        write_origin(return_origin, TEEC_ORIGIN_API);
        return TEEC_ERROR_BAD_PARAMETERS;
    }

    if !operation.is_null() {
        if let Err(err) = unsafe { validate_operation_params(operation) } {
            write_origin(return_origin, TEEC_ORIGIN_API);
            return err;
        }
    }

    let mut dummy_op = TeecOperation::default();
    let op_ptr = if operation.is_null() {
        &mut dummy_op as *mut TeecOperation
    } else {
        operation
    };

    store_op_session(op_ptr, session);

    let mut cmd = TeeCmdIo {
        err: TEEC_SUCCESS,
        origin: TEEC_ORIGIN_COMMS,
        cmd: command_id,
        fd_sess: sess_fd,
        uuid_u64: 0,
        data_u64: 0,
        op_u64: op_ptr as usize as u64,
        data_size: 0,
        reserved: 0,
    };

    let ioctl_res = transport.ioctl_cmd(sess_fd, TEE_INVOKE_COMMAND_IOC, &mut cmd);
    store_op_session(op_ptr, core::ptr::null_mut());
    if ioctl_res.is_err() {
        if cmd.err != TEEC_SUCCESS {
            write_origin(return_origin, cmd.origin);
            return cmd.err;
        }
        write_origin(return_origin, TEEC_ORIGIN_COMMS);
        return TEEC_ERROR_COMMUNICATION;
    }

    write_origin(return_origin, cmd.origin);
    cmd.err
}

pub unsafe fn register_shared_memory(
    context: *mut TeecContext,
    shared_mem: *mut TeecSharedMemory,
) -> TeecResult {
    if context.is_null() || shared_mem.is_null() {
        return TEEC_ERROR_BAD_PARAMETERS;
    }
    unsafe {
        if (*context).handle.fd < 0 {
            return TEEC_ERROR_BAD_PARAMETERS;
        }
        let flags = (*shared_mem).flags;
        if (flags & TEEC_MEM_DMABUF) == 0 && (*shared_mem).buffer.is_null() {
            return TEEC_ERROR_BAD_PARAMETERS;
        }
        (*shared_mem).registered = 1;
        if (flags & TEEC_MEM_DMABUF) == 0 {
            (*shared_mem).d.fd = 0;
        }
    }
    TEEC_SUCCESS
}

pub unsafe fn allocate_shared_memory<T: TeecTransport>(
    transport: &T,
    context: *mut TeecContext,
    shared_mem: *mut TeecSharedMemory,
) -> TeecResult {
    if context.is_null() || shared_mem.is_null() {
        return TEEC_ERROR_BAD_PARAMETERS;
    }
    let ctx_fd = unsafe { (*context).handle.fd };
    if ctx_fd < 0 {
        return TEEC_ERROR_BAD_PARAMETERS;
    }

    let req_size = unsafe { (*shared_mem).size };
    let req_flags = unsafe { (*shared_mem).flags };
    if req_size > u32::MAX as usize {
        return TEEC_ERROR_OUT_OF_MEMORY;
    }

    let is_permanent = (req_flags & TEEC_MEMREF_PERMANENT) != 0;
    let ioctl_req = if is_permanent {
        TEE_ALLOC_SHM_PERM_IOC
    } else {
        TEE_ALLOC_SHM_IOC
    };

    let mut shm = TeeShmIo {
        buffer_u64: 0,
        size: req_size as u32,
        flags: TEEC_MEM_INPUT | TEEC_MEM_OUTPUT | (req_flags & TEEC_MEM_NONSECURE),
        fd_shm: 0,
        registered: 0,
    };

    if transport.ioctl_shm(ctx_fd, ioctl_req, &mut shm).is_err() || shm.fd_shm <= 0 {
        unsafe {
            (*shared_mem).buffer = core::ptr::null_mut();
            (*shared_mem).d.fd = -1;
            (*shared_mem).registered = 0;
        }
        return TEEC_ERROR_OUT_OF_MEMORY;
    }

    let mut fd_guard = ShmFdGuard::new(transport, shm.fd_shm);
    let map_len = if req_size == 0 {
        MIN_MMAP_LEN
    } else {
        req_size
    };

    let mapped = match transport.mmap_shm(shm.fd_shm, map_len) {
        Ok(p) => p,
        Err(_) => {
            unsafe {
                (*shared_mem).buffer = core::ptr::null_mut();
                (*shared_mem).d.fd = -1;
                (*shared_mem).registered = 0;
            }
            return TEEC_ERROR_OUT_OF_MEMORY;
        }
    };

    fd_guard.disarm();
    if is_permanent && map_len >= core::mem::size_of::<u64>() {
        unsafe {
            *(mapped.cast::<u64>()) = shm.buffer_u64;
        }
    }

    unsafe {
        (*shared_mem).buffer = mapped;
        (*shared_mem).d.fd = shm.fd_shm;
        (*shared_mem).registered = 0;
    }
    TEEC_SUCCESS
}

pub unsafe fn release_shared_memory<T: TeecTransport>(
    transport: &T,
    shared_mem: *mut TeecSharedMemory,
) {
    if shared_mem.is_null() {
        return;
    }
    unsafe {
        if (*shared_mem).registered == 0 && (*shared_mem).d.fd > 0 {
            if !(*shared_mem).buffer.is_null() {
                let map_len = if (*shared_mem).size == 0 {
                    MIN_MMAP_LEN
                } else {
                    (*shared_mem).size
                };
                let _ = transport.munmap_shm((*shared_mem).buffer, map_len);
            }
            let _ = transport.close_fd((*shared_mem).d.fd);
        }
        (*shared_mem).d.fd = -1;
        (*shared_mem).buffer = core::ptr::null_mut();
        (*shared_mem).size = 0;
        (*shared_mem).registered = 0;
    }
}

pub unsafe fn request_cancellation<T: TeecTransport>(transport: &T, operation: *mut TeecOperation) {
    if operation.is_null() {
        return;
    }
    let session = load_op_session(operation);
    if session.is_null() {
        return;
    }
    let sess_fd = unsafe { (*session).fd };
    if sess_fd < 0 {
        return;
    }
    let mut cmd = TeeCmdIo {
        err: TEEC_SUCCESS,
        origin: TEEC_ORIGIN_COMMS,
        cmd: 0,
        fd_sess: sess_fd,
        uuid_u64: 0,
        data_u64: 0,
        op_u64: operation as usize as u64,
        data_size: 0,
        reserved: 0,
    };
    let _ = transport.ioctl_cmd(sess_fd, TEE_REQUEST_CANCELLATION_IOC, &mut cmd);
}

pub unsafe fn install_ta<T: TeecTransport>(
    transport: &T,
    context: *mut TeecContext,
    ta_binary: *mut c_void,
    ta_size: u32,
    response_len: *mut u32,
) -> TeecResult {
    if context.is_null() || ta_binary.is_null() || ta_size == 0 || response_len.is_null() {
        return TEEC_ERROR_BAD_PARAMETERS;
    }
    let ctx_fd = unsafe { (*context).handle.fd };
    if ctx_fd < 0 {
        return TEEC_ERROR_BAD_PARAMETERS;
    }
    let mut desc = TeeSptaInstDesc {
        ta_binary_u64: ta_binary as usize as u64,
        ta_size,
        pad: 0,
        response_len_u64: response_len as usize as u64,
    };
    match transport.ioctl_install_ta(ctx_fd, TEE_INSTALL_TA_IOC, &mut desc) {
        Ok(()) => TEEC_SUCCESS,
        Err(_) => TEEC_ERROR_GENERIC,
    }
}

pub unsafe fn delete_ta<T: TeecTransport>(
    transport: &T,
    context: *mut TeecContext,
    uuid: *const TeecUuid,
) -> TeecResult {
    if context.is_null() || uuid.is_null() {
        return TEEC_ERROR_BAD_PARAMETERS;
    }
    let ctx_fd = unsafe { (*context).handle.fd };
    if ctx_fd < 0 {
        return TEEC_ERROR_BAD_PARAMETERS;
    }
    let mut u = unsafe { *uuid };
    match transport.ioctl_delete_ta(ctx_fd, TEE_DELETE_TA_IOC, &mut u) {
        Ok(()) => TEEC_SUCCESS,
        Err(_) => TEEC_ERROR_GENERIC,
    }
}

pub fn install_system_ta(
    _context: *mut TeecContext,
    _uuid: *const TeecUuid,
    _ta_binary: *const c_void,
    _ta_size: usize,
) -> TeecResult {
    TEEC_ERROR_NOT_IMPLEMENTED
}

pub unsafe fn register_ns_callback(
    session: *mut TeecSession,
    cb: Option<TeecNsCallback>,
) -> TeecResult {
    if session.is_null() || cb.is_none() {
        return TEEC_ERROR_BAD_PARAMETERS;
    }
    if unsafe { (*session).fd } < 0 {
        return TEEC_ERROR_BAD_PARAMETERS;
    }
    if DRV_FEATURE_FLAGS.load(Ordering::Acquire) == 0 {
        return TEEC_ERROR_NOT_SUPPORTED;
    }
    let mut slot = NS_CALLBACK.lock().unwrap_or_else(|e| e.into_inner());
    *slot = cb;
    TEEC_SUCCESS
}

pub unsafe fn unregister_ns_callback(session: *mut TeecSession) -> TeecResult {
    if session.is_null() || unsafe { (*session).fd } < 0 {
        return TEEC_ERROR_BAD_PARAMETERS;
    }
    if DRV_FEATURE_FLAGS.load(Ordering::Acquire) == 0 {
        return TEEC_ERROR_NOT_SUPPORTED;
    }
    let mut slot = NS_CALLBACK.lock().unwrap_or_else(|e| e.into_inner());
    *slot = None;
    TEEC_SUCCESS
}

pub unsafe fn tui_initialize(
    session: *mut TeecSession,
    shm: *mut TeecSharedMemory,
) -> TeecResult {
    if session.is_null() || shm.is_null() {
        return TEEC_ERROR_BAD_PARAMETERS;
    }
    if unsafe { (*session).fd } < 0 {
        return TEEC_ERROR_BAD_PARAMETERS;
    }
    TEEC_ERROR_NOT_SUPPORTED
}

pub unsafe fn tui_finalize(session: *mut TeecSession) -> TeecResult {
    if session.is_null() || unsafe { (*session).fd } < 0 {
        return TEEC_ERROR_BAD_PARAMETERS;
    }
    TEEC_ERROR_NOT_SUPPORTED
}

#[cfg(not(test))]
mod ffi_exports {
    use super::*;
    use crate::transport::OsTeecTransport;

    #[no_mangle]
    pub unsafe extern "C" fn mindone_teec_initialize_context(
        name: *const u8,
        context: *mut TeecContext,
    ) -> TeecResult {
        unsafe { initialize_context(&OsTeecTransport, name, context) }
    }

    #[no_mangle]
    pub unsafe extern "C" fn mindone_teec_finalize_context(context: *mut TeecContext) {
        unsafe { finalize_context(&OsTeecTransport, context) }
    }

    #[no_mangle]
    pub unsafe extern "C" fn mindone_teec_open_session(
        context: *mut TeecContext,
        session: *mut TeecSession,
        destination: *const TeecUuid,
        connection_method: u32,
        connection_data: *const c_void,
        operation: *mut TeecOperation,
        return_origin: *mut u32,
    ) -> TeecResult {
        unsafe {
            open_session(
                &OsTeecTransport,
                context,
                session,
                destination,
                connection_method,
                connection_data,
                operation,
                return_origin,
            )
        }
    }

    #[no_mangle]
    pub unsafe extern "C" fn mindone_teec_close_session(session: *mut TeecSession) {
        unsafe { close_session(&OsTeecTransport, session) }
    }

    #[no_mangle]
    pub unsafe extern "C" fn mindone_teec_invoke_command(
        session: *mut TeecSession,
        command_id: u32,
        operation: *mut TeecOperation,
        return_origin: *mut u32,
    ) -> TeecResult {
        unsafe {
            invoke_command(
                &OsTeecTransport,
                session,
                command_id,
                operation,
                return_origin,
            )
        }
    }

    #[no_mangle]
    pub unsafe extern "C" fn mindone_teec_register_shared_memory(
        context: *mut TeecContext,
        shared_mem: *mut TeecSharedMemory,
    ) -> TeecResult {
        unsafe { register_shared_memory(context, shared_mem) }
    }

    #[no_mangle]
    pub unsafe extern "C" fn mindone_teec_allocate_shared_memory(
        context: *mut TeecContext,
        shared_mem: *mut TeecSharedMemory,
    ) -> TeecResult {
        unsafe { allocate_shared_memory(&OsTeecTransport, context, shared_mem) }
    }

    #[no_mangle]
    pub unsafe extern "C" fn mindone_teec_release_shared_memory(
        shared_mem: *mut TeecSharedMemory,
    ) {
        unsafe { release_shared_memory(&OsTeecTransport, shared_mem) }
    }

    #[no_mangle]
    pub unsafe extern "C" fn mindone_teec_request_cancellation(operation: *mut TeecOperation) {
        unsafe { request_cancellation(&OsTeecTransport, operation) }
    }

    #[no_mangle]
    pub unsafe extern "C" fn mindone_teec_install_ta(
        context: *mut TeecContext,
        ta_binary: *mut c_void,
        ta_size: u32,
        response_len: *mut u32,
    ) -> TeecResult {
        unsafe { install_ta(&OsTeecTransport, context, ta_binary, ta_size, response_len) }
    }

    #[no_mangle]
    pub unsafe extern "C" fn mindone_teec_delete_ta(
        context: *mut TeecContext,
        uuid: *const TeecUuid,
    ) -> TeecResult {
        unsafe { delete_ta(&OsTeecTransport, context, uuid) }
    }

    #[no_mangle]
    pub extern "C" fn mindone_teec_install_system_ta(
        context: *mut TeecContext,
        uuid: *const TeecUuid,
        ta_binary: *const c_void,
        ta_size: usize,
    ) -> TeecResult {
        install_system_ta(context, uuid, ta_binary, ta_size)
    }

    #[no_mangle]
    pub unsafe extern "C" fn mindone_teec_register_ns_callback(
        session: *mut TeecSession,
        cb: Option<TeecNsCallback>,
    ) -> TeecResult {
        unsafe { register_ns_callback(session, cb) }
    }

    #[no_mangle]
    pub unsafe extern "C" fn mindone_teec_unregister_ns_callback(
        session: *mut TeecSession,
    ) -> TeecResult {
        unsafe { unregister_ns_callback(session) }
    }

    #[no_mangle]
    pub unsafe extern "C" fn mindone_teec_tui_initialize(
        session: *mut TeecSession,
        shm: *mut TeecSharedMemory,
    ) -> TeecResult {
        unsafe { tui_initialize(session, shm) }
    }

    #[no_mangle]
    pub unsafe extern "C" fn mindone_teec_tui_finalize(session: *mut TeecSession) -> TeecResult {
        unsafe { tui_finalize(session) }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::abi::{
        TeecParameter, TeecRegisteredMemoryReference, TEEC_ERROR_ACCESS_DENIED, TEEC_ORIGIN_TEE,
        TEEC_ORIGIN_TRUSTED_APP,
    };
    use std::cell::RefCell;

    struct MockTransport {
        opened_paths: RefCell<Vec<String>>,
        closed_fds: RefCell<Vec<i32>>,
        cmd_log: RefCell<Vec<(i32, u32, TeeCmdIo)>>,
        shm_log: RefCell<Vec<(i32, u32, TeeShmIo)>>,
        unmapped: RefCell<Vec<(*mut c_void, usize)>>,
        fail_open: bool,
        fail_mmap: bool,
        ioctl_cmd_rc: Result<(), i32>,
        next_sess_fd: i32,
        next_shm_fd: i32,
        cmd_err: u32,
        cmd_origin: u32,
        shm_paddr: u64,
        backing: RefCell<Vec<u8>>,
    }

    impl MockTransport {
        fn new() -> Self {
            Self {
                opened_paths: RefCell::new(Vec::new()),
                closed_fds: RefCell::new(Vec::new()),
                cmd_log: RefCell::new(Vec::new()),
                shm_log: RefCell::new(Vec::new()),
                unmapped: RefCell::new(Vec::new()),
                fail_open: false,
                fail_mmap: false,
                ioctl_cmd_rc: Ok(()),
                next_sess_fd: 42,
                next_shm_fd: 77,
                cmd_err: TEEC_SUCCESS,
                cmd_origin: TEEC_ORIGIN_TRUSTED_APP,
                shm_paddr: 0x1234_5678_9ABC_DEF0,
                backing: RefCell::new(vec![0u8; 4096]),
            }
        }
    }

    impl TeecTransport for MockTransport {
        fn open_device(&self, path: &[u8]) -> Result<i32, i32> {
            let end = path.iter().position(|&b| b == 0).unwrap_or(path.len());
            self.opened_paths
                .borrow_mut()
                .push(String::from_utf8_lossy(&path[..end]).into_owned());
            if self.fail_open {
                return Err(2);
            }
            Ok(10)
        }

        fn close_fd(&self, fd: i32) -> i32 {
            self.closed_fds.borrow_mut().push(fd);
            0
        }

        fn ioctl_cmd(&self, fd: i32, req: u32, cmd: &mut TeeCmdIo) -> Result<(), i32> {
            self.cmd_log.borrow_mut().push((fd, req, *cmd));
            cmd.err = self.cmd_err;
            cmd.origin = self.cmd_origin;
            if req == TEE_OPEN_SESSION_IOC {
                cmd.fd_sess = self.next_sess_fd;
            }
            self.ioctl_cmd_rc
        }

        fn ioctl_shm(&self, fd: i32, req: u32, shm: &mut TeeShmIo) -> Result<(), i32> {
            self.shm_log.borrow_mut().push((fd, req, *shm));
            if shm.fd_shm != 0 {
                return Err(22);
            }
            shm.fd_shm = self.next_shm_fd;
            shm.buffer_u64 = self.shm_paddr;
            Ok(())
        }

        fn ioctl_install_ta(
            &self,
            _fd: i32,
            req: u32,
            desc: &mut TeeSptaInstDesc,
        ) -> Result<(), i32> {
            assert_eq!(req, TEE_INSTALL_TA_IOC);
            assert!(desc.ta_size > 0);
            unsafe {
                *(desc.response_len_u64 as *mut u32) = 128;
            }
            Ok(())
        }

        fn ioctl_delete_ta(&self, _fd: i32, req: u32, _uuid: &mut TeecUuid) -> Result<(), i32> {
            assert_eq!(req, TEE_DELETE_TA_IOC);
            Ok(())
        }

        fn ioctl_query_feature(&self, _fd: i32, req: u32) -> Result<u32, i32> {
            assert_eq!(req, TEE_QUERY_DRV_FEATURE_IOC);
            Ok(0)
        }

        fn mmap_shm(&self, _fd: i32, _len: usize) -> Result<*mut c_void, i32> {
            if self.fail_mmap {
                return Err(12);
            }
            Ok(self.backing.borrow_mut().as_mut_ptr().cast())
        }

        unsafe fn munmap_shm(&self, ptr: *mut c_void, len: usize) -> i32 {
            self.unmapped.borrow_mut().push((ptr, len));
            0
        }
    }

    extern "C" fn dummy_ns_cb(_cmd: u32, _buf: *mut c_void, _len: usize) {}

    #[test]
    fn context_and_session_lifecycle() {
        let mock = MockTransport::new();
        let mut ctx = TeecContext::default();
        assert_eq!(
            unsafe { initialize_context(&mock, core::ptr::null(), &mut ctx) },
            TEEC_SUCCESS
        );
        assert_eq!(mock.opened_paths.borrow().as_slice(), &["/dev/tkcoredrv"]);
        assert_eq!(unsafe { ctx.handle.fd }, 10);

        let uuid = TeecUuid {
            time_low: 0x0266_2E8E,
            time_mid: 0xE126,
            time_hi_and_version: 0x11E5,
            clock_seq_and_node: [0xB8, 0x6D, 0x9A, 0x79, 0xF0, 0x6E, 0x94, 0x78],
        };
        let mut sess = TeecSession::default();
        let mut origin = 0u32;
        assert_eq!(
            unsafe {
                open_session(
                    &mock,
                    &mut ctx,
                    &mut sess,
                    &uuid,
                    TEEC_LOGIN_PUBLIC,
                    core::ptr::null(),
                    core::ptr::null_mut(),
                    &mut origin,
                )
            },
            TEEC_SUCCESS
        );
        assert_eq!(sess.fd, 42);
        assert_eq!(origin, TEEC_ORIGIN_TRUSTED_APP);

        let mut op = TeecOperation::default();
        assert_eq!(
            unsafe { invoke_command(&mock, &mut sess, 1, &mut op, &mut origin) },
            TEEC_SUCCESS
        );
        assert!(op.session.is_null());

        unsafe { close_session(&mock, &mut sess) };
        assert_eq!(sess.fd, -1);
        unsafe { finalize_context(&mock, &mut ctx) };
        assert_eq!(unsafe { ctx.handle.fd }, -1);
        assert_eq!(mock.closed_fds.borrow().as_slice(), &[42, 10]);
    }

    #[test]
    fn initialize_context_sets_fd_minus_one_and_returns_item_not_found() {
        let mut mock = MockTransport::new();
        mock.fail_open = true;
        let mut ctx = TeecContext::default();
        ctx.handle.fd = 99;
        assert_eq!(
            unsafe { initialize_context(&mock, core::ptr::null(), &mut ctx) },
            TEEC_ERROR_ITEM_NOT_FOUND
        );
        assert_eq!(unsafe { ctx.handle.fd }, -1);
    }

    #[test]
    fn open_session_login_methods_and_error_cleanup() {
        let mut mock = MockTransport::new();
        let mut ctx = TeecContext::default();
        assert_eq!(
            unsafe { initialize_context(&mock, core::ptr::null(), &mut ctx) },
            TEEC_SUCCESS
        );
        let uuid = TeecUuid::default();
        let mut sess = TeecSession::default();
        let mut origin = 0u32;

        assert_eq!(
            unsafe {
                open_session(
                    &mock,
                    &mut ctx,
                    &mut sess,
                    &uuid,
                    TEEC_LOGIN_GROUP,
                    core::ptr::null(),
                    core::ptr::null_mut(),
                    &mut origin,
                )
            },
            TEEC_ERROR_BAD_PARAMETERS
        );
        assert_eq!(origin, TEEC_ORIGIN_API);

        assert_eq!(
            unsafe {
                open_session(
                    &mock,
                    &mut ctx,
                    &mut sess,
                    &uuid,
                    0x99,
                    core::ptr::null(),
                    core::ptr::null_mut(),
                    &mut origin,
                )
            },
            TEEC_ERROR_NOT_SUPPORTED
        );

        mock.cmd_err = TEEC_ERROR_ACCESS_DENIED;
        mock.cmd_origin = TEEC_ORIGIN_TEE;
        let mut unaligned = [0u8; 8];
        unaligned[1..5].copy_from_slice(&1000u32.to_ne_bytes());
        assert_eq!(
            unsafe {
                open_session(
                    &mock,
                    &mut ctx,
                    &mut sess,
                    &uuid,
                    TEEC_LOGIN_GROUP,
                    unaligned[1..].as_ptr().cast(),
                    core::ptr::null_mut(),
                    &mut origin,
                )
            },
            TEEC_ERROR_ACCESS_DENIED
        );
        assert_eq!(origin, TEEC_ORIGIN_TEE);
        assert_eq!(sess.fd, -1);
        assert_eq!(mock.closed_fds.borrow().as_slice(), &[42]);
    }

    #[test]
    fn ioctl_error_preserves_cmd_err_and_origin() {
        let mut mock = MockTransport::new();
        let mut ctx = TeecContext::default();
        assert_eq!(
            unsafe { initialize_context(&mock, core::ptr::null(), &mut ctx) },
            TEEC_SUCCESS
        );
        let uuid = TeecUuid::default();
        let mut sess = TeecSession::default();
        let mut origin = 0u32;

        mock.ioctl_cmd_rc = Err(1);
        mock.cmd_err = TEEC_ERROR_ACCESS_DENIED;
        mock.cmd_origin = TEEC_ORIGIN_TEE;
        assert_eq!(
            unsafe {
                open_session(
                    &mock,
                    &mut ctx,
                    &mut sess,
                    &uuid,
                    TEEC_LOGIN_PUBLIC,
                    core::ptr::null(),
                    core::ptr::null_mut(),
                    &mut origin,
                )
            },
            TEEC_ERROR_ACCESS_DENIED
        );
        assert_eq!(origin, TEEC_ORIGIN_TEE);
        assert_eq!(sess.fd, -1);

        mock.cmd_err = TEEC_SUCCESS;
        assert_eq!(
            unsafe {
                open_session(
                    &mock,
                    &mut ctx,
                    &mut sess,
                    &uuid,
                    TEEC_LOGIN_PUBLIC,
                    core::ptr::null(),
                    core::ptr::null_mut(),
                    &mut origin,
                )
            },
            TEEC_ERROR_COMMUNICATION
        );
        assert_eq!(origin, TEEC_ORIGIN_COMMS);

        sess.fd = 42;
        mock.cmd_err = TEEC_ERROR_ACCESS_DENIED;
        mock.cmd_origin = TEEC_ORIGIN_TRUSTED_APP;
        let mut op = TeecOperation::default();
        assert_eq!(
            unsafe { invoke_command(&mock, &mut sess, 7, &mut op, &mut origin) },
            TEEC_ERROR_ACCESS_DENIED
        );
        assert_eq!(origin, TEEC_ORIGIN_TRUSTED_APP);
        assert!(op.session.is_null());

        mock.cmd_err = TEEC_SUCCESS;
        assert_eq!(
            unsafe { invoke_command(&mock, &mut sess, 7, &mut op, &mut origin) },
            TEEC_ERROR_COMMUNICATION
        );
        assert_eq!(origin, TEEC_ORIGIN_COMMS);
    }

    #[test]
    fn partial_memref_validation_and_cancellation() {
        let mock = MockTransport::new();
        let mut ctx = TeecContext::default();
        assert_eq!(
            unsafe { initialize_context(&mock, core::ptr::null(), &mut ctx) },
            TEEC_SUCCESS
        );
        let mut sess = TeecSession { fd: 42 };
        let mut origin = 0u32;

        let mut bad_null = TeecOperation {
            param_types: TEEC_MEMREF_PARTIAL_INPUT,
            ..Default::default()
        };
        bad_null.params[0] = TeecParameter {
            memref: TeecRegisteredMemoryReference {
                parent: core::ptr::null_mut(),
                size: 4,
                offset: 0,
            },
        };
        assert_eq!(
            unsafe { invoke_command(&mock, &mut sess, 1, &mut bad_null, &mut origin) },
            TEEC_ERROR_BAD_PARAMETERS
        );
        assert_eq!(origin, TEEC_ORIGIN_API);

        let mut parent = TeecSharedMemory {
            size: 32,
            ..Default::default()
        };
        let mut bad_bounds = TeecOperation {
            param_types: TEEC_MEMREF_PARTIAL_OUTPUT << 4,
            ..Default::default()
        };
        bad_bounds.params[1] = TeecParameter {
            memref: TeecRegisteredMemoryReference {
                parent: &mut parent,
                size: 16,
                offset: 20,
            },
        };
        assert_eq!(
            unsafe { invoke_command(&mock, &mut sess, 1, &mut bad_bounds, &mut origin) },
            TEEC_ERROR_BAD_PARAMETERS
        );
        assert_eq!(origin, TEEC_ORIGIN_API);

        let mut bad_overflow = TeecOperation {
            param_types: TEEC_MEMREF_PARTIAL_INOUT << 8,
            ..Default::default()
        };
        bad_overflow.params[2] = TeecParameter {
            memref: TeecRegisteredMemoryReference {
                parent: &mut parent,
                size: 16,
                offset: usize::MAX - 4,
            },
        };
        assert_eq!(
            unsafe { invoke_command(&mock, &mut sess, 1, &mut bad_overflow, &mut origin) },
            TEEC_ERROR_BAD_PARAMETERS
        );

        let mut ok_op = TeecOperation {
            param_types: TEEC_MEMREF_PARTIAL_INOUT,
            ..Default::default()
        };
        ok_op.params[0] = TeecParameter {
            memref: TeecRegisteredMemoryReference {
                parent: &mut parent,
                size: 16,
                offset: 16,
            },
        };
        assert_eq!(
            unsafe { invoke_command(&mock, &mut sess, 1, &mut ok_op, &mut origin) },
            TEEC_SUCCESS
        );

        store_op_session(&mut ok_op, &mut sess);
        unsafe { request_cancellation(&mock, &mut ok_op) };
        assert_eq!(mock.cmd_log.borrow().last().unwrap().1, TEE_REQUEST_CANCELLATION_IOC);
    }

    #[test]
    fn shm_raii_closes_fd_on_mmap_failure_and_checks_fd_shm_zero() {
        let mut mock = MockTransport::new();
        mock.fail_mmap = true;
        let mut ctx = TeecContext::default();
        assert_eq!(
            unsafe { initialize_context(&mock, core::ptr::null(), &mut ctx) },
            TEEC_SUCCESS
        );

        let mut shm = TeecSharedMemory {
            size: 1024,
            flags: TEEC_MEM_INPUT | TEEC_MEM_OUTPUT,
            ..Default::default()
        };
        assert_eq!(
            unsafe { allocate_shared_memory(&mock, &mut ctx, &mut shm) },
            TEEC_ERROR_OUT_OF_MEMORY
        );
        assert_eq!(mock.shm_log.borrow()[0].2.fd_shm, 0);
        assert!(shm.buffer.is_null());
        assert_eq!(unsafe { shm.d.fd }, -1);
        assert_eq!(mock.closed_fds.borrow().as_slice(), &[77]);
    }

    #[test]
    fn shm_zero_fd_rejected_and_release_guards_double_and_zero_init() {
        let mut mock = MockTransport::new();
        mock.next_shm_fd = 0;
        let mut ctx = TeecContext::default();
        assert_eq!(
            unsafe { initialize_context(&mock, core::ptr::null(), &mut ctx) },
            TEEC_SUCCESS
        );

        let mut shm = TeecSharedMemory {
            size: 64,
            flags: TEEC_MEM_INPUT | TEEC_MEM_OUTPUT,
            ..Default::default()
        };
        assert_eq!(
            unsafe { allocate_shared_memory(&mock, &mut ctx, &mut shm) },
            TEEC_ERROR_OUT_OF_MEMORY
        );
        assert!(shm.buffer.is_null());
        assert_eq!(unsafe { shm.d.fd }, -1);
        assert!(mock.closed_fds.borrow().is_empty());

        let mut zero_shm = TeecSharedMemory::default();
        unsafe { release_shared_memory(&mock, &mut zero_shm) };
        assert_eq!(unsafe { zero_shm.d.fd }, -1);
        assert!(mock.closed_fds.borrow().is_empty());
        assert!(mock.unmapped.borrow().is_empty());

        mock.next_shm_fd = 77;
        let mut alloc = TeecSharedMemory {
            size: 64,
            flags: TEEC_MEM_INPUT | TEEC_MEM_OUTPUT,
            ..Default::default()
        };
        assert_eq!(
            unsafe { allocate_shared_memory(&mock, &mut ctx, &mut alloc) },
            TEEC_SUCCESS
        );
        unsafe { release_shared_memory(&mock, &mut alloc) };
        unsafe { release_shared_memory(&mock, &mut alloc) };
        assert_eq!(unsafe { alloc.d.fd }, -1);
        assert_eq!(mock.closed_fds.borrow().as_slice(), &[77]);
        assert_eq!(mock.unmapped.borrow().len(), 1);

        let mut local = [0u8; 32];
        let mut reg = TeecSharedMemory {
            buffer: local.as_mut_ptr().cast(),
            size: local.len(),
            flags: TEEC_MEM_INPUT | TEEC_MEM_DMABUF,
            ..Default::default()
        };
        reg.d.fd = 99;
        assert_eq!(
            unsafe { register_shared_memory(&mut ctx, &mut reg) },
            TEEC_SUCCESS
        );
        unsafe { release_shared_memory(&mock, &mut reg) };
        assert_eq!(unsafe { reg.d.fd }, -1);
        unsafe { release_shared_memory(&mock, &mut reg) };
        assert_eq!(mock.closed_fds.borrow().as_slice(), &[77]);
    }

    #[test]
    fn shm_permanent_and_zero_size_and_register() {
        let mock = MockTransport::new();
        let mut ctx = TeecContext::default();
        assert_eq!(
            unsafe { initialize_context(&mock, core::ptr::null(), &mut ctx) },
            TEEC_SUCCESS
        );

        let mut shm = TeecSharedMemory {
            size: 0,
            flags: TEEC_MEM_INPUT | TEEC_MEM_OUTPUT | TEEC_MEMREF_PERMANENT,
            ..Default::default()
        };
        assert_eq!(
            unsafe { allocate_shared_memory(&mock, &mut ctx, &mut shm) },
            TEEC_SUCCESS
        );
        assert_eq!(mock.shm_log.borrow()[0].1, TEE_ALLOC_SHM_PERM_IOC);
        assert_eq!(mock.shm_log.borrow()[0].2.fd_shm, 0);
        let written = unsafe { *(shm.buffer.cast::<u64>()) };
        assert_eq!(written, mock.shm_paddr);
        unsafe { release_shared_memory(&mock, &mut shm) };
        assert_eq!(mock.unmapped.borrow()[0].1, 8);
        assert_eq!(mock.closed_fds.borrow().as_slice(), &[77]);

        let mut local = [0u8; 32];
        let mut reg = TeecSharedMemory {
            buffer: local.as_mut_ptr().cast(),
            size: local.len(),
            flags: TEEC_MEM_INPUT,
            ..Default::default()
        };
        reg.d.fd = 99;
        assert_eq!(
            unsafe { register_shared_memory(&mut ctx, &mut reg) },
            TEEC_SUCCESS
        );
        assert_eq!(reg.registered, 1);
        assert_eq!(unsafe { reg.d.fd }, 0);
        unsafe { release_shared_memory(&mock, &mut reg) };
        assert!(reg.buffer.is_null());
        assert_eq!(unsafe { reg.d.fd }, -1);
        assert_eq!(mock.closed_fds.borrow().as_slice(), &[77]);
    }

    #[test]
    fn ta_mgmt_and_ns_callback_and_tui_signatures() {
        let mock = MockTransport::new();
        let mut ctx = TeecContext::default();
        assert_eq!(
            unsafe { initialize_context(&mock, c"tkcoredrv".as_ptr().cast::<u8>(), &mut ctx) },
            TEEC_SUCCESS
        );
        assert_eq!(mock.opened_paths.borrow().as_slice(), &["/dev/tkcoredrv"]);

        let mut buf = [0u8; 64];
        let mut resp_len = 0u32;
        assert_eq!(
            unsafe {
                install_ta(
                    &mock,
                    &mut ctx,
                    buf.as_mut_ptr().cast(),
                    buf.len() as u32,
                    &mut resp_len,
                )
            },
            TEEC_SUCCESS
        );
        assert_eq!(resp_len, 128);

        let uuid = TeecUuid::default();
        assert_eq!(unsafe { delete_ta(&mock, &mut ctx, &uuid) }, TEEC_SUCCESS);
        assert_eq!(
            install_system_ta(&mut ctx, &uuid, buf.as_ptr().cast(), buf.len()),
            TEEC_ERROR_NOT_IMPLEMENTED
        );

        let mut sess = TeecSession { fd: 42 };
        let mut shm = TeecSharedMemory::default();
        assert_eq!(
            unsafe { register_ns_callback(core::ptr::null_mut(), Some(dummy_ns_cb)) },
            TEEC_ERROR_BAD_PARAMETERS
        );
        assert_eq!(
            unsafe { register_ns_callback(&mut sess, Some(dummy_ns_cb)) },
            TEEC_ERROR_NOT_SUPPORTED
        );
        assert_eq!(
            unsafe { unregister_ns_callback(&mut sess) },
            TEEC_ERROR_NOT_SUPPORTED
        );
        assert_eq!(
            unsafe { tui_initialize(&mut sess, core::ptr::null_mut()) },
            TEEC_ERROR_BAD_PARAMETERS
        );
        assert_eq!(
            unsafe { tui_initialize(&mut sess, &mut shm) },
            TEEC_ERROR_NOT_SUPPORTED
        );
        assert_eq!(unsafe { tui_finalize(&mut sess) }, TEEC_ERROR_NOT_SUPPORTED);
        assert_eq!(sess.fd, 42);
    }
}
