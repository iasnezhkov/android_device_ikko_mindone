// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use core::sync::atomic::{compiler_fence, Ordering};
use std::sync::Mutex;

pub const GK_HANDLE_SIZE: usize = 58;
pub const GK_HAT_SIZE: usize = 69;
pub const GK_VERIFY_BUF_SIZE: usize = GK_HANDLE_SIZE + GK_HAT_SIZE;
pub const GK_MAC_SIZE: usize = 32;
pub const GK_MAX_FFI_SLICE_LEN: usize = 65_536;

pub const GK_CMD_ENROLL: u32 = 0;
pub const GK_CMD_VERIFY: u32 = 1;
pub const GK_PARAM_TYPES_ENROLL: u32 = 0x5573;
pub const GK_PARAM_TYPES_VERIFY: u32 = 0x5733;

pub const TEEC_SUCCESS: u32 = 0x0000_0000;
pub const TEEC_ERROR_TARGET_DEAD: u32 = 0xFFFF_3024;
pub const TEEC_ORIGIN_COMMS: u32 = 0x0000_0002;
pub const TEEC_ORIGIN_TRUSTED_APP: u32 = 0x0000_0004;
pub const TEEC_LOGIN_PUBLIC: u32 = 0x0000_0000;

pub const GK_STATUS_OK: i32 = 0;
pub const GK_STATUS_REENROLL: i32 = 1;
pub const GK_ERROR_RETRY_TIMEOUT: i32 = 2;
pub const GK_ERROR_GENERAL_FAILURE: i32 = -1;
pub const GK_ERROR_NOT_IMPLEMENTED: i32 = -2;

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct TeecUuid {
    pub time_low: u32,
    pub time_mid: u16,
    pub time_hi_and_version: u16,
    pub clock_seq_and_node: [u8; 8],
}

pub const GATEKEEPER_TA_UUID: TeecUuid = TeecUuid {
    time_low: 0x0266_2E8E,
    time_mid: 0xE126,
    time_hi_and_version: 0x11E5,
    clock_seq_and_node: [0xB8, 0x6D, 0x9A, 0x79, 0xF0, 0x6E, 0x94, 0x78],
};

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ParsedHwAuthToken {
    pub version: u8,
    pub challenge: i64,
    pub user_id: i64,
    pub authenticator_id: i64,
    pub authenticator_type: u32,
    pub timestamp_ms: i64,
    pub mac: [u8; GK_MAC_SIZE],
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum EnrollOutcome {
    Ok {
        secure_user_id: i64,
        handle: [u8; GK_HANDLE_SIZE],
    },
    RetryTimeout(i32),
    Failure,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum VerifyOutcome {
    Ok {
        token: ParsedHwAuthToken,
        request_reenroll: bool,
    },
    RetryTimeout(i32),
    Failure,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct InvokeResult {
    pub teec_result: u32,
    pub origin: u32,
    pub val_a: u32,
    pub val_b: u32,
}

pub trait GkTaTransport {
    fn open(&mut self) -> Result<(), u32>;
    fn close(&mut self);
    fn is_open(&self) -> bool;
    fn invoke_enroll(
        &mut self,
        uid: u32,
        has_current: bool,
        handle_inout: &mut [u8; GK_HANDLE_SIZE],
        current_pw: &[u8],
        desired_pw: &[u8],
    ) -> InvokeResult;
    fn invoke_verify(
        &mut self,
        uid: u32,
        challenge: u64,
        buf_inout: &mut [u8; GK_VERIFY_BUF_SIZE],
        provided_pw: &[u8],
    ) -> InvokeResult;
}

pub fn zeroize_bytes(buf: &mut [u8]) {
    for b in buf.iter_mut() {
        unsafe {
            core::ptr::write_volatile(b, 0);
        }
    }
    compiler_fence(Ordering::SeqCst);
}

struct ZeroizeArray<const N: usize>([u8; N]);

impl<const N: usize> ZeroizeArray<N> {
    fn new() -> Self {
        Self([0u8; N])
    }
}

impl<const N: usize> Drop for ZeroizeArray<N> {
    fn drop(&mut self) {
        zeroize_bytes(&mut self.0);
    }
}

pub fn secure_user_id_from_handle(handle: &[u8; GK_HANDLE_SIZE]) -> i64 {
    let mut bytes = [0u8; 8];
    bytes.copy_from_slice(&handle[1..9]);
    i64::from_le_bytes(bytes)
}

pub fn parse_hw_auth_token(raw: &[u8]) -> Option<ParsedHwAuthToken> {
    if raw.len() < GK_HAT_SIZE || raw[0] != 0 {
        return None;
    }
    let mut challenge = [0u8; 8];
    let mut user_id = [0u8; 8];
    let mut auth_id = [0u8; 8];
    let mut auth_type = [0u8; 4];
    let mut ts = [0u8; 8];
    let mut mac = [0u8; GK_MAC_SIZE];

    challenge.copy_from_slice(&raw[1..9]);
    user_id.copy_from_slice(&raw[9..17]);
    auth_id.copy_from_slice(&raw[17..25]);
    auth_type.copy_from_slice(&raw[25..29]);
    ts.copy_from_slice(&raw[29..37]);
    mac.copy_from_slice(&raw[37..69]);

    Some(ParsedHwAuthToken {
        version: raw[0],
        challenge: i64::from_le_bytes(challenge),
        user_id: i64::from_le_bytes(user_id),
        authenticator_id: i64::from_le_bytes(auth_id),
        authenticator_type: u32::from_be_bytes(auth_type),
        timestamp_ms: i64::from_be_bytes(ts),
        mac,
    })
}

pub struct GatekeeperClient<T: GkTaTransport> {
    inner: Mutex<T>,
}

impl<T: GkTaTransport> GatekeeperClient<T> {
    pub fn new(mut transport: T) -> Result<Self, u32> {
        let _ = transport.open();
        Ok(Self {
            inner: Mutex::new(transport),
        })
    }

    fn reopen_locked(t: &mut T) {
        t.close();
        let _ = t.open();
    }

    pub fn enroll(
        &self,
        uid: u32,
        current_handle: &[u8],
        current_pw: &[u8],
        desired_pw: &[u8],
    ) -> EnrollOutcome {
        if desired_pw.is_empty() || (current_handle.is_empty() != current_pw.is_empty()) {
            return EnrollOutcome::Failure;
        }
        let has_current = !current_handle.is_empty();
        let mut handle_buf = ZeroizeArray::<GK_HANDLE_SIZE>::new();
        let cur_pw_slice: &[u8] = if has_current {
            if current_handle.len() != GK_HANDLE_SIZE {
                return EnrollOutcome::Failure;
            }
            handle_buf.0.copy_from_slice(current_handle);
            current_pw
        } else {
            &[]
        };

        let mut guard = self.inner.lock().unwrap_or_else(|e| e.into_inner());
        if !guard.is_open() && guard.open().is_err() {
            return EnrollOutcome::Failure;
        }

        let res = guard.invoke_enroll(uid, has_current, &mut handle_buf.0, cur_pw_slice, desired_pw);
        if res.teec_result != TEEC_SUCCESS {
            if res.origin != TEEC_ORIGIN_TRUSTED_APP || res.teec_result == TEEC_ERROR_TARGET_DEAD {
                Self::reopen_locked(&mut *guard);
            }
            return EnrollOutcome::Failure;
        }

        let ta_ret = res.val_a as i32;
        if ta_ret > 0 {
            return EnrollOutcome::RetryTimeout(ta_ret);
        }
        if ta_ret < 0 {
            return EnrollOutcome::Failure;
        }

        EnrollOutcome::Ok {
            secure_user_id: secure_user_id_from_handle(&handle_buf.0),
            handle: handle_buf.0,
        }
    }

    pub fn verify(
        &self,
        uid: u32,
        challenge: u64,
        enrolled_handle: &[u8],
        provided_pw: &[u8],
    ) -> VerifyOutcome {
        if enrolled_handle.len() != GK_HANDLE_SIZE || provided_pw.is_empty() {
            return VerifyOutcome::Failure;
        }
        let mut buf = ZeroizeArray::<GK_VERIFY_BUF_SIZE>::new();
        buf.0[..GK_HANDLE_SIZE].copy_from_slice(enrolled_handle);

        let mut guard = self.inner.lock().unwrap_or_else(|e| e.into_inner());
        if !guard.is_open() && guard.open().is_err() {
            return VerifyOutcome::Failure;
        }

        let res = guard.invoke_verify(uid, challenge, &mut buf.0, provided_pw);
        if res.teec_result != TEEC_SUCCESS {
            if res.origin != TEEC_ORIGIN_TRUSTED_APP || res.teec_result == TEEC_ERROR_TARGET_DEAD {
                Self::reopen_locked(&mut *guard);
            }
            return VerifyOutcome::Failure;
        }

        let ta_ret = res.val_a as i32;
        if ta_ret > 0 {
            return VerifyOutcome::RetryTimeout(ta_ret);
        }
        if ta_ret < 0 {
            return VerifyOutcome::Failure;
        }

        match parse_hw_auth_token(&buf.0[GK_HANDLE_SIZE..GK_VERIFY_BUF_SIZE]) {
            Some(token) => VerifyOutcome::Ok {
                token,
                request_reenroll: res.val_b != 0,
            },
            None => VerifyOutcome::Failure,
        }
    }
}

#[cfg(not(test))]
mod teec_ffi {
    use super::*;
    use core::ffi::c_void;

    #[repr(C)]
    #[derive(Clone, Copy)]
    union TeecContextHandle {
        ctx: *mut c_void,
        fd: i32,
    }

    #[repr(C)]
    #[derive(Clone, Copy)]
    struct TeecContext {
        devname: [u8; 256],
        handle: TeecContextHandle,
    }

    impl Default for TeecContext {
        fn default() -> Self {
            Self {
                devname: [0u8; 256],
                handle: TeecContextHandle { fd: -1 },
            }
        }
    }

    #[repr(C)]
    #[derive(Clone, Copy, Default)]
    struct TeecSession {
        fd: i32,
    }

    #[repr(C)]
    #[derive(Clone, Copy)]
    union TeecShmDesc {
        fd: i32,
        ptr: *mut c_void,
        padding_d: u64,
    }

    #[repr(C)]
    #[derive(Clone, Copy)]
    struct TeecSharedMemory {
        buffer: *mut c_void,
        size: usize,
        flags: u32,
        reserved: u32,
        d: TeecShmDesc,
        registered: u64,
    }

    impl Default for TeecSharedMemory {
        fn default() -> Self {
            Self {
                buffer: core::ptr::null_mut(),
                size: 0,
                flags: 0,
                reserved: 0,
                d: TeecShmDesc { padding_d: 0 },
                registered: 0,
            }
        }
    }

    #[repr(C)]
    #[derive(Clone, Copy)]
    struct TeecTempMemRef {
        buffer: *mut c_void,
        size: usize,
    }

    #[repr(C)]
    #[derive(Clone, Copy)]
    struct TeecRegMemRef {
        parent: *mut TeecSharedMemory,
        size: usize,
        offset: usize,
    }

    #[repr(C)]
    #[derive(Clone, Copy, Default)]
    struct TeecValue {
        a: u32,
        b: u32,
    }

    #[repr(C)]
    #[derive(Clone, Copy)]
    union TeecParameter {
        tmpref: TeecTempMemRef,
        memref: TeecRegMemRef,
        value: TeecValue,
    }

    #[repr(C)]
    #[derive(Clone, Copy)]
    struct TeecOperation {
        started: u32,
        param_types: u32,
        params: [TeecParameter; 4],
        session: *mut TeecSession,
        mem_refs: [TeecSharedMemory; 4],
        flags: u64,
    }

    impl Default for TeecOperation {
        fn default() -> Self {
            Self {
                started: 0,
                param_types: 0,
                params: [TeecParameter {
                    value: TeecValue::default(),
                }; 4],
                session: core::ptr::null_mut(),
                mem_refs: [TeecSharedMemory::default(); 4],
                flags: 0,
            }
        }
    }

    extern "C" {
        fn TEEC_InitializeContext(name: *const u8, context: *mut TeecContext) -> u32;
        fn TEEC_FinalizeContext(context: *mut TeecContext);
        fn TEEC_OpenSession(
            context: *mut TeecContext,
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

    pub struct TeecGkTransport {
        ctx: TeecContext,
        sess: TeecSession,
        opened: bool,
    }

    unsafe impl Send for TeecGkTransport {}

    impl TeecGkTransport {
        pub fn new() -> Self {
            Self {
                ctx: TeecContext::default(),
                sess: TeecSession { fd: -1 },
                opened: false,
            }
        }
    }

    impl Drop for TeecGkTransport {
        fn drop(&mut self) {
            self.close();
        }
    }

    impl GkTaTransport for TeecGkTransport {
        fn open(&mut self) -> Result<(), u32> {
            self.close();
            let res = unsafe { TEEC_InitializeContext(core::ptr::null(), &mut self.ctx) };
            if res != TEEC_SUCCESS {
                return Err(res);
            }
            let mut origin = 0u32;
            let res = unsafe {
                TEEC_OpenSession(
                    &mut self.ctx,
                    &mut self.sess,
                    &GATEKEEPER_TA_UUID,
                    TEEC_LOGIN_PUBLIC,
                    core::ptr::null(),
                    core::ptr::null_mut(),
                    &mut origin,
                )
            };
            if res != TEEC_SUCCESS {
                unsafe {
                    TEEC_FinalizeContext(&mut self.ctx);
                }
                return Err(res);
            }
            self.opened = true;
            Ok(())
        }

        fn close(&mut self) {
            if self.opened {
                unsafe {
                    TEEC_CloseSession(&mut self.sess);
                    TEEC_FinalizeContext(&mut self.ctx);
                }
                self.sess.fd = -1;
                self.opened = false;
            }
        }

        fn is_open(&self) -> bool {
            self.opened
        }

        fn invoke_enroll(
            &mut self,
            uid: u32,
            has_current: bool,
            handle_inout: &mut [u8; GK_HANDLE_SIZE],
            current_pw: &[u8],
            desired_pw: &[u8],
        ) -> InvokeResult {
            let mut op = TeecOperation {
                param_types: GK_PARAM_TYPES_ENROLL,
                ..Default::default()
            };
            op.params[0] = TeecParameter {
                value: TeecValue {
                    a: uid,
                    b: u32::from(has_current),
                },
            };
            op.params[1] = TeecParameter {
                tmpref: TeecTempMemRef {
                    buffer: handle_inout.as_mut_ptr().cast(),
                    size: handle_inout.len(),
                },
            };
            op.params[2] = TeecParameter {
                tmpref: TeecTempMemRef {
                    buffer: if current_pw.is_empty() {
                        core::ptr::null_mut()
                    } else {
                        current_pw.as_ptr() as *mut c_void
                    },
                    size: current_pw.len(),
                },
            };
            op.params[3] = TeecParameter {
                tmpref: TeecTempMemRef {
                    buffer: desired_pw.as_ptr() as *mut c_void,
                    size: desired_pw.len(),
                },
            };
            let mut origin = TEEC_ORIGIN_COMMS;
            let rc = unsafe { TEEC_InvokeCommand(&mut self.sess, GK_CMD_ENROLL, &mut op, &mut origin) };
            let v = unsafe { op.params[0].value };
            InvokeResult {
                teec_result: rc,
                origin,
                val_a: v.a,
                val_b: v.b,
            }
        }

        fn invoke_verify(
            &mut self,
            uid: u32,
            challenge: u64,
            buf_inout: &mut [u8; GK_VERIFY_BUF_SIZE],
            provided_pw: &[u8],
        ) -> InvokeResult {
            let mut op = TeecOperation {
                param_types: GK_PARAM_TYPES_VERIFY,
                ..Default::default()
            };
            op.params[0] = TeecParameter {
                value: TeecValue { a: uid, b: 0 },
            };
            op.params[1] = TeecParameter {
                value: TeecValue {
                    a: challenge as u32,
                    b: (challenge >> 32) as u32,
                },
            };
            op.params[2] = TeecParameter {
                tmpref: TeecTempMemRef {
                    buffer: buf_inout.as_mut_ptr().cast(),
                    size: buf_inout.len(),
                },
            };
            op.params[3] = TeecParameter {
                tmpref: TeecTempMemRef {
                    buffer: provided_pw.as_ptr() as *mut c_void,
                    size: provided_pw.len(),
                },
            };
            let mut origin = TEEC_ORIGIN_COMMS;
            let rc = unsafe { TEEC_InvokeCommand(&mut self.sess, GK_CMD_VERIFY, &mut op, &mut origin) };
            let v = unsafe { op.params[0].value };
            InvokeResult {
                teec_result: rc,
                origin,
                val_a: v.a,
                val_b: v.b,
            }
        }
    }

    pub struct MindOneGkHandle {
        client: GatekeeperClient<TeecGkTransport>,
    }

    #[repr(C)]
    pub struct MindOneGkEnrollResult {
        pub status: i32,
        pub timeout_ms: i32,
        pub secure_user_id: i64,
        pub handle: [u8; GK_HANDLE_SIZE],
    }

    #[repr(C)]
    pub struct MindOneGkVerifyResult {
        pub status: i32,
        pub timeout_ms: i32,
        pub request_reenroll: u8,
        pub token: ParsedHwAuthToken,
    }

    #[no_mangle]
    pub extern "C" fn mindone_gk_open() -> *mut MindOneGkHandle {
        match GatekeeperClient::new(TeecGkTransport::new()) {
            Ok(client) => Box::into_raw(Box::new(MindOneGkHandle { client })),
            Err(_) => core::ptr::null_mut(),
        }
    }

    #[no_mangle]
    pub extern "C" fn mindone_gk_close(handle: *mut MindOneGkHandle) {
        if !handle.is_null() {
            unsafe {
                drop(Box::from_raw(handle));
            }
        }
    }

    unsafe fn bounded_slice<'a>(ptr: *const u8, len: usize) -> Option<&'a [u8]> {
        if len == 0 {
            return Some(&[]);
        }
        if ptr.is_null() || len > GK_MAX_FFI_SLICE_LEN {
            return None;
        }
        Some(unsafe { core::slice::from_raw_parts(ptr, len) })
    }

    #[no_mangle]
    pub extern "C" fn mindone_gk_enroll(
        handle: *mut MindOneGkHandle,
        uid: u32,
        cur_handle: *const u8,
        cur_handle_len: usize,
        cur_pw: *const u8,
        cur_pw_len: usize,
        desired_pw: *const u8,
        desired_pw_len: usize,
        out: *mut MindOneGkEnrollResult,
    ) -> i32 {
        if handle.is_null() || out.is_null() {
            return GK_ERROR_GENERAL_FAILURE;
        }
        let fail_out = |dst: *mut MindOneGkEnrollResult| -> i32 {
            unsafe {
                (*dst) = MindOneGkEnrollResult {
                    status: GK_ERROR_GENERAL_FAILURE,
                    timeout_ms: 0,
                    secure_user_id: 0,
                    handle: [0u8; GK_HANDLE_SIZE],
                };
            }
            GK_ERROR_GENERAL_FAILURE
        };
        let Some(ch) = (unsafe { bounded_slice(cur_handle, cur_handle_len) }) else {
            return fail_out(out);
        };
        let Some(cp) = (unsafe { bounded_slice(cur_pw, cur_pw_len) }) else {
            return fail_out(out);
        };
        let Some(dp) = (unsafe { bounded_slice(desired_pw, desired_pw_len) }) else {
            return fail_out(out);
        };
        let client = unsafe { &(*handle).client };
        match client.enroll(uid, ch, cp, dp) {
            EnrollOutcome::Ok {
                secure_user_id,
                handle: mut h,
            } => {
                unsafe {
                    (*out) = MindOneGkEnrollResult {
                        status: GK_STATUS_OK,
                        timeout_ms: 0,
                        secure_user_id,
                        handle: h,
                    };
                }
                zeroize_bytes(&mut h);
                GK_STATUS_OK
            }
            EnrollOutcome::RetryTimeout(ms) => {
                unsafe {
                    (*out) = MindOneGkEnrollResult {
                        status: GK_ERROR_RETRY_TIMEOUT,
                        timeout_ms: ms,
                        secure_user_id: 0,
                        handle: [0u8; GK_HANDLE_SIZE],
                    };
                }
                GK_ERROR_RETRY_TIMEOUT
            }
            EnrollOutcome::Failure => fail_out(out),
        }
    }

    #[no_mangle]
    pub extern "C" fn mindone_gk_verify(
        handle: *mut MindOneGkHandle,
        uid: u32,
        challenge: u64,
        enrolled_handle: *const u8,
        enrolled_handle_len: usize,
        provided_pw: *const u8,
        provided_pw_len: usize,
        out: *mut MindOneGkVerifyResult,
    ) -> i32 {
        if handle.is_null() || out.is_null() {
            return GK_ERROR_GENERAL_FAILURE;
        }
        let fail_out = |dst: *mut MindOneGkVerifyResult| -> i32 {
            unsafe {
                (*dst) = MindOneGkVerifyResult {
                    status: GK_ERROR_GENERAL_FAILURE,
                    timeout_ms: 0,
                    request_reenroll: 0,
                    token: ParsedHwAuthToken::default(),
                };
            }
            GK_ERROR_GENERAL_FAILURE
        };
        let Some(eh) = (unsafe { bounded_slice(enrolled_handle, enrolled_handle_len) }) else {
            return fail_out(out);
        };
        let Some(pp) = (unsafe { bounded_slice(provided_pw, provided_pw_len) }) else {
            return fail_out(out);
        };
        let client = unsafe { &(*handle).client };
        match client.verify(uid, challenge, eh, pp) {
            VerifyOutcome::Ok {
                mut token,
                request_reenroll,
            } => {
                unsafe {
                    (*out) = MindOneGkVerifyResult {
                        status: if request_reenroll {
                            GK_STATUS_REENROLL
                        } else {
                            GK_STATUS_OK
                        },
                        timeout_ms: 0,
                        request_reenroll: u8::from(request_reenroll),
                        token,
                    };
                }
                zeroize_bytes(&mut token.mac);
                GK_STATUS_OK
            }
            VerifyOutcome::RetryTimeout(ms) => {
                unsafe {
                    (*out) = MindOneGkVerifyResult {
                        status: GK_ERROR_RETRY_TIMEOUT,
                        timeout_ms: ms,
                        request_reenroll: 0,
                        token: ParsedHwAuthToken::default(),
                    };
                }
                GK_ERROR_RETRY_TIMEOUT
            }
            VerifyOutcome::Failure => fail_out(out),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    struct MockGkTransport {
        opened: bool,
        fail_open_remaining: u32,
        open_count: u32,
        close_count: u32,
        next_teec_res: u32,
        next_origin: u32,
        next_ta_ret: i32,
        next_reenroll: u32,
        last_uid: u32,
        last_has_cur: bool,
        last_challenge: u64,
    }

    impl MockGkTransport {
        fn new() -> Self {
            Self {
                opened: false,
                fail_open_remaining: 0,
                open_count: 0,
                close_count: 0,
                next_teec_res: TEEC_SUCCESS,
                next_origin: TEEC_ORIGIN_TRUSTED_APP,
                next_ta_ret: 0,
                next_reenroll: 0,
                last_uid: 0,
                last_has_cur: false,
                last_challenge: 0,
            }
        }
    }

    impl GkTaTransport for MockGkTransport {
        fn open(&mut self) -> Result<(), u32> {
            self.open_count += 1;
            if self.fail_open_remaining > 0 {
                self.fail_open_remaining -= 1;
                return Err(0xFFFF_0008);
            }
            self.opened = true;
            Ok(())
        }

        fn close(&mut self) {
            if self.opened {
                self.opened = false;
                self.close_count += 1;
            }
        }

        fn is_open(&self) -> bool {
            self.opened
        }

        fn invoke_enroll(
            &mut self,
            uid: u32,
            has_current: bool,
            handle_inout: &mut [u8; GK_HANDLE_SIZE],
            _current_pw: &[u8],
            _desired_pw: &[u8],
        ) -> InvokeResult {
            self.last_uid = uid;
            self.last_has_cur = has_current;
            if self.next_teec_res == TEEC_SUCCESS && self.next_ta_ret == 0 {
                handle_inout[0] = 0;
                handle_inout[1..9].copy_from_slice(&0x1122_3344_5566_7788i64.to_le_bytes());
                handle_inout[57] = 0xAB;
            }
            InvokeResult {
                teec_result: self.next_teec_res,
                origin: self.next_origin,
                val_a: self.next_ta_ret as u32,
                val_b: 0,
            }
        }

        fn invoke_verify(
            &mut self,
            uid: u32,
            challenge: u64,
            buf_inout: &mut [u8; GK_VERIFY_BUF_SIZE],
            _provided_pw: &[u8],
        ) -> InvokeResult {
            self.last_uid = uid;
            self.last_challenge = challenge;
            if self.next_teec_res == TEEC_SUCCESS && self.next_ta_ret == 0 {
                let hat = &mut buf_inout[GK_HANDLE_SIZE..GK_VERIFY_BUF_SIZE];
                hat[0] = 0;
                hat[1..9].copy_from_slice(&challenge.to_le_bytes());
                hat[9..17].copy_from_slice(&0x1122_3344_5566_7788i64.to_le_bytes());
                hat[17..25].copy_from_slice(&0x0102_0304_0506_0708i64.to_le_bytes());
                hat[25..29].copy_from_slice(&1u32.to_be_bytes());
                hat[29..37].copy_from_slice(&9_876_543u64.to_be_bytes());
                hat[37..69].fill(0x5A);
            }
            InvokeResult {
                teec_result: self.next_teec_res,
                origin: self.next_origin,
                val_a: self.next_ta_ret as u32,
                val_b: self.next_reenroll,
            }
        }
    }

    #[test]
    fn enroll_and_verify_roundtrip() {
        let client = GatekeeperClient::new(MockGkTransport::new()).unwrap();
        let outcome = client.enroll(10, &[], &[], b"secret-pin");
        let handle = match outcome {
            EnrollOutcome::Ok {
                secure_user_id,
                handle,
            } => {
                assert_eq!(secure_user_id, 0x1122_3344_5566_7788);
                assert_eq!(handle[57], 0xAB);
                handle
            }
            other => panic!("unexpected enroll outcome: {:?}", other),
        };

        {
            let mut t = client.inner.lock().unwrap();
            t.next_reenroll = 1;
        }
        let v = client.verify(10, 0xDEAD_BEEF_CAFE_BABE, &handle, b"secret-pin");
        match v {
            VerifyOutcome::Ok {
                token,
                request_reenroll,
            } => {
                assert!(request_reenroll);
                assert_eq!(token.version, 0);
                assert_eq!(token.challenge, 0xDEAD_BEEF_CAFE_BABEu64 as i64);
                assert_eq!(token.user_id, 0x1122_3344_5566_7788);
                assert_eq!(token.authenticator_id, 0x0102_0304_0506_0708);
                assert_eq!(token.authenticator_type, 1);
                assert_eq!(token.timestamp_ms, 9_876_543);
                assert_eq!(token.mac, [0x5Au8; 32]);
            }
            other => panic!("unexpected verify outcome: {:?}", other),
        }
    }

    #[test]
    fn retry_timeout_and_reopen_on_non_ta_origin() {
        let client = GatekeeperClient::new(MockGkTransport::new()).unwrap();
        {
            let mut t = client.inner.lock().unwrap();
            t.next_ta_ret = 30_000;
        }
        assert_eq!(
            client.enroll(0, &[], &[], b"1234"),
            EnrollOutcome::RetryTimeout(30_000)
        );

        {
            let mut t = client.inner.lock().unwrap();
            t.next_teec_res = 0xFFFF_3024;
            t.next_origin = TEEC_ORIGIN_COMMS;
        }
        let fake_handle = [0u8; GK_HANDLE_SIZE];
        assert_eq!(
            client.verify(0, 1, &fake_handle, b"1234"),
            VerifyOutcome::Failure
        );
        {
            let t = client.inner.lock().unwrap();
            assert_eq!(t.close_count, 1);
            assert_eq!(t.open_count, 2);
        }
    }

    #[test]
    fn rejects_invalid_handle_length_asymmetric_current_and_bad_hat_version() {
        let client = GatekeeperClient::new(MockGkTransport::new()).unwrap();
        assert_eq!(
            client.enroll(0, &[0u8; 57], b"old", b"new"),
            EnrollOutcome::Failure
        );
        assert_eq!(
            client.enroll(0, &[0u8; GK_HANDLE_SIZE], b"", b"new"),
            EnrollOutcome::Failure
        );
        assert_eq!(
            client.enroll(0, &[], b"old", b"new"),
            EnrollOutcome::Failure
        );
        assert_eq!(client.verify(0, 1, &[0u8; 57], b"pw"), VerifyOutcome::Failure);
        assert_eq!(client.enroll(0, &[], &[], b""), EnrollOutcome::Failure);

        let mut bad_hat = [0u8; GK_HAT_SIZE];
        bad_hat[0] = 1;
        assert_eq!(parse_hw_auth_token(&bad_hat), None);
    }

    #[test]
    fn lazy_open_on_boot_race_and_target_dead_reopen_with_ta_origin() {
        let mut tr = MockGkTransport::new();
        tr.fail_open_remaining = 1;
        let client = GatekeeperClient::new(tr).unwrap();
        {
            let t = client.inner.lock().unwrap();
            assert!(!t.opened);
            assert_eq!(t.open_count, 1);
        }
        assert!(matches!(
            client.enroll(5, &[], &[], b"1234"),
            EnrollOutcome::Ok { .. }
        ));
        {
            let mut t = client.inner.lock().unwrap();
            assert!(t.opened);
            assert_eq!(t.open_count, 2);
            t.next_teec_res = TEEC_ERROR_TARGET_DEAD;
            t.next_origin = TEEC_ORIGIN_TRUSTED_APP;
        }
        assert_eq!(
            client.verify(5, 1, &[0u8; GK_HANDLE_SIZE], b"1234"),
            VerifyOutcome::Failure
        );
        {
            let t = client.inner.lock().unwrap();
            assert_eq!(t.close_count, 1);
            assert_eq!(t.open_count, 3);
        }
    }

    #[test]
    fn zeroize_bytes_clears_buffer() {
        let mut secret = [0xA5u8; 64];
        zeroize_bytes(&mut secret);
        assert!(secret.iter().all(|&b| b == 0));
    }
}
