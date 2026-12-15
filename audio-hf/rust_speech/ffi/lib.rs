// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0
#![allow(clippy::missing_safety_doc)]

use mindone_speech_param::{
    build_from_dir, reset_cache, validate_gen95_buffer, Error, InputAttr, BUFFER_SIZE,
};
use std::ffi::CStr;
use std::mem::{align_of, offset_of, size_of};
use std::os::raw::c_char;
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::path::Path;
use std::slice;

#[cfg(not(all(target_pointer_width = "64", target_endian = "little")))]
compile_error!("The speech parameter FFI requires a 64-bit little-endian target");

#[derive(Clone, Copy)]
#[repr(C, packed)]
pub struct MindoneSphInputAttr {
    pub input_device: u32,
    pub output_device: u32,
    pub idx_volume: u32,
    pub scenario: u32,
    pub tty_mode: u32,
    pub speech_feature_on: u16,
    pub cust_type: u8,
    pub ipc_path: u8,
    pub extra_mode: u8,
    pub memory_idx: u8,
    pub pad: [u8; 2],
}

const _: () = {
    assert!(size_of::<MindoneSphInputAttr>() == 28);
    assert!(align_of::<MindoneSphInputAttr>() == 1);
    assert!(offset_of!(MindoneSphInputAttr, input_device) == 0);
    assert!(offset_of!(MindoneSphInputAttr, output_device) == 4);
    assert!(offset_of!(MindoneSphInputAttr, idx_volume) == 8);
    assert!(offset_of!(MindoneSphInputAttr, scenario) == 12);
    assert!(offset_of!(MindoneSphInputAttr, tty_mode) == 16);
    assert!(offset_of!(MindoneSphInputAttr, speech_feature_on) == 20);
    assert!(offset_of!(MindoneSphInputAttr, cust_type) == 22);
    assert!(offset_of!(MindoneSphInputAttr, ipc_path) == 23);
    assert!(offset_of!(MindoneSphInputAttr, extra_mode) == 24);
    assert!(offset_of!(MindoneSphInputAttr, memory_idx) == 25);
    assert!(offset_of!(MindoneSphInputAttr, pad) == 26);
};

fn status(error: &Error) -> i32 {
    error.code()
}

#[no_mangle]
pub unsafe extern "C" fn mindone_speech_param_build(
    xml_dir: *const c_char,
    md_version: u32,
    attr: *const MindoneSphInputAttr,
    out_buf: *mut u8,
    out_cap: usize,
    out_size: *mut usize,
) -> i32 {
    if out_size.is_null() || (out_size as usize) & (align_of::<usize>() - 1) != 0 {
        return Error::NullArgument.code();
    }
    unsafe { out_size.write(0) };
    if xml_dir.is_null() || attr.is_null() || out_buf.is_null() || out_cap == 0 {
        return Error::NullArgument.code();
    }
    if out_cap < BUFFER_SIZE {
        return Error::Capacity {
            need: BUFFER_SIZE,
            have: out_cap,
        }
        .code();
    }
    if (out_buf as usize).checked_add(BUFFER_SIZE).is_none() {
        return Error::NullArgument.code();
    }
    let directory = match unsafe { CStr::from_ptr(xml_dir) }.to_str() {
        Ok(text) if !text.is_empty() => text,
        _ => return Error::NullArgument.code(),
    };
    let raw = unsafe { attr.read() };
    let request = InputAttr {
        input_device: raw.input_device,
        output_device: raw.output_device,
        idx_volume: raw.idx_volume,
        scenario: raw.scenario,
        tty_mode: raw.tty_mode,
        speech_feature_on: raw.speech_feature_on,
        cust_type: raw.cust_type,
        ipc_path: raw.ipc_path,
        extra_mode: raw.extra_mode,
        memory_idx: raw.memory_idx,
    };
    let out = unsafe { slice::from_raw_parts_mut(out_buf, BUFFER_SIZE) };
    let outcome = catch_unwind(AssertUnwindSafe(|| {
        build_from_dir(Path::new(directory), md_version, &request, out)
    }));
    match outcome {
        Ok(Ok(written)) => {
            unsafe { out_size.write(written) };
            0
        }
        Ok(Err(error)) => status(&error),
        Err(_) => Error::Layout(String::new()).code(),
    }
}

#[no_mangle]
pub unsafe extern "C" fn mindone_speech_param_validate(buf: *const u8, len: usize) -> i32 {
    if buf.is_null() || len == 0 {
        return Error::NullArgument.code();
    }
    if len != BUFFER_SIZE || (buf as usize).checked_add(BUFFER_SIZE).is_none() {
        return Error::Layout(String::new()).code();
    }
    let data = unsafe { slice::from_raw_parts(buf, BUFFER_SIZE) };
    match catch_unwind(AssertUnwindSafe(|| validate_gen95_buffer(data))) {
        Ok(Ok(())) => 0,
        Ok(Err(error)) => status(&error),
        Err(_) => Error::Layout(String::new()).code(),
    }
}

#[no_mangle]
pub extern "C" fn mindone_speech_param_reset_cache() {
    let _ = catch_unwind(reset_cache);
}

#[cfg(test)]
mod tests {
    use super::*;

    const MISSING_DIR: &[u8] = b"/nonexistent/mindone/audio_param\0";
    const MD_VERSION_GEN95: u32 = 0x3000;

    fn probe() -> MindoneSphInputAttr {
        MindoneSphInputAttr {
            input_device: 0,
            output_device: 0x01,
            idx_volume: 3,
            scenario: 0,
            tty_mode: 0,
            speech_feature_on: 0,
            cust_type: 0,
            ipc_path: 0,
            extra_mode: 0,
            memory_idx: 0,
            pad: [0; 2],
        }
    }

    fn build(
        dir: *const c_char,
        attr: *const MindoneSphInputAttr,
        out_buf: *mut u8,
        out_cap: usize,
        out_size: *mut usize,
    ) -> i32 {
        unsafe {
            mindone_speech_param_build(dir, MD_VERSION_GEN95, attr, out_buf, out_cap, out_size)
        }
    }

    #[test]
    fn null_arguments_report_the_null_code_and_clear_the_output_size() {
        let request = probe();
        let mut buffer = vec![0u8; BUFFER_SIZE];
        let dir: *const c_char = MISSING_DIR.as_ptr().cast();
        for (label, dir, attr, out_buf, out_cap) in [
            (
                "dir",
                std::ptr::null(),
                &request as *const _,
                buffer.as_mut_ptr(),
                BUFFER_SIZE,
            ),
            (
                "attr",
                dir,
                std::ptr::null(),
                buffer.as_mut_ptr(),
                BUFFER_SIZE,
            ),
            (
                "buffer",
                dir,
                &request as *const _,
                std::ptr::null_mut(),
                BUFFER_SIZE,
            ),
            (
                "capacity",
                dir,
                &request as *const _,
                buffer.as_mut_ptr(),
                0,
            ),
        ] {
            let mut size = 7usize;
            assert_eq!(
                build(dir, attr, out_buf, out_cap, &mut size),
                Error::NullArgument.code(),
                "{label}"
            );
            assert_eq!(size, 0, "{label}");
        }
        assert_eq!(
            build(
                dir,
                &request,
                buffer.as_mut_ptr(),
                BUFFER_SIZE,
                std::ptr::null_mut()
            ),
            Error::NullArgument.code()
        );
    }

    #[test]
    fn a_misaligned_output_size_is_refused_before_it_is_written() {
        let request = probe();
        let mut buffer = vec![0u8; BUFFER_SIZE];
        let mut cells = [0usize; 2];
        let misaligned = unsafe { cells.as_mut_ptr().cast::<u8>().add(1) }.cast::<usize>();
        assert_eq!(
            build(
                MISSING_DIR.as_ptr().cast(),
                &request,
                buffer.as_mut_ptr(),
                BUFFER_SIZE,
                misaligned
            ),
            Error::NullArgument.code()
        );
        assert_eq!(cells, [0usize; 2]);
    }

    #[test]
    fn a_capacity_of_minus_one_never_reaches_beyond_the_gen95_buffer() {
        let request = probe();
        let mut buffer = vec![0u8; BUFFER_SIZE];
        let mut size = 7usize;
        assert_eq!(
            build(
                MISSING_DIR.as_ptr().cast(),
                &request,
                buffer.as_mut_ptr(),
                usize::MAX,
                &mut size
            ),
            Error::MissingFile(String::new()).code()
        );
        assert_eq!(size, 0);
        mindone_speech_param_reset_cache();
    }

    #[test]
    fn a_short_capacity_reports_the_gen95_requirement() {
        let request = probe();
        let mut buffer = vec![0u8; BUFFER_SIZE];
        let mut size = 7usize;
        assert_eq!(
            build(
                MISSING_DIR.as_ptr().cast(),
                &request,
                buffer.as_mut_ptr(),
                1024,
                &mut size
            ),
            Error::Capacity {
                need: BUFFER_SIZE,
                have: 1024
            }
            .code()
        );
        assert_eq!(size, 0);
    }

    #[test]
    fn validate_accepts_only_a_full_gen95_length() {
        let buffer = vec![0u8; BUFFER_SIZE];
        assert_eq!(
            unsafe { mindone_speech_param_validate(std::ptr::null(), 0) },
            Error::NullArgument.code()
        );
        assert_eq!(
            unsafe { mindone_speech_param_validate(buffer.as_ptr(), 0) },
            Error::NullArgument.code()
        );
        for len in [1usize, BUFFER_SIZE - 1, BUFFER_SIZE + 1, usize::MAX] {
            assert_eq!(
                unsafe { mindone_speech_param_validate(buffer.as_ptr(), len) },
                Error::Layout(String::new()).code(),
                "{len}"
            );
        }
        assert_ne!(
            unsafe { mindone_speech_param_validate(buffer.as_ptr(), BUFFER_SIZE) },
            0
        );
    }
}
