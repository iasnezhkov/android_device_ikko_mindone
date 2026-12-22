// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0
#![allow(clippy::missing_safety_doc)]

use mindone_sco_codec::{ScoRx, ScoTx, SCO_RX_PACKET_BYTES, SCO_TX_PACKET_BYTES};
use std::mem::align_of;
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::ptr;
use std::slice;

const ERR_INVAL: i32 = -22;
const ERR_IO: i32 = -5;

pub struct MindoneScoRx {
    inner: ScoRx,
}

pub struct MindoneScoTx {
    inner: ScoTx,
}

#[no_mangle]
pub extern "C" fn mindone_sco_rx_create(wb: bool) -> *mut MindoneScoRx {
    match catch_unwind(|| Box::into_raw(Box::new(MindoneScoRx { inner: ScoRx::new(wb) }))) {
        Ok(ptr) => ptr,
        Err(_) => ptr::null_mut(),
    }
}

#[no_mangle]
pub unsafe extern "C" fn mindone_sco_rx_destroy(rx: *mut MindoneScoRx) {
    if rx.is_null() {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| unsafe {
        drop(Box::from_raw(rx));
    }));
}

#[no_mangle]
pub unsafe extern "C" fn mindone_sco_rx_reset(rx: *mut MindoneScoRx, wb: bool) -> i32 {
    if rx.is_null() {
        return ERR_INVAL;
    }
    match catch_unwind(AssertUnwindSafe(|| {
        let state = unsafe { &mut *rx };
        state.inner.reset(wb);
    })) {
        Ok(()) => 0,
        Err(_) => ERR_IO,
    }
}

#[allow(unknown_lints, clippy::manual_is_multiple_of)]
#[no_mangle]
pub unsafe extern "C" fn mindone_sco_rx_push(
    rx: *mut MindoneScoRx,
    raw: *const u8,
    raw_len: usize,
) -> i32 {
    if rx.is_null() {
        return ERR_INVAL;
    }
    if raw_len == 0 {
        return 0;
    }
    if raw.is_null()
        || raw_len > isize::MAX as usize
        || raw_len % SCO_RX_PACKET_BYTES != 0
        || (raw as usize).checked_add(raw_len).is_none()
    {
        return ERR_INVAL;
    }
    match catch_unwind(AssertUnwindSafe(|| {
        let state = unsafe { &mut *rx };
        let data = unsafe { slice::from_raw_parts(raw, raw_len) };
        state.inner.push_rx_packets(data)
    })) {
        Ok(Ok(())) => 0,
        Ok(Err(_)) => ERR_INVAL,
        Err(_) => ERR_IO,
    }
}

#[no_mangle]
pub unsafe extern "C" fn mindone_sco_rx_available(rx: *const MindoneScoRx) -> usize {
    if rx.is_null() {
        return 0;
    }
    catch_unwind(AssertUnwindSafe(|| {
        let state = unsafe { &*rx };
        state.inner.available_48k()
    }))
    .unwrap_or(0)
}

#[no_mangle]
pub unsafe extern "C" fn mindone_sco_rx_pop(
    rx: *mut MindoneScoRx,
    dst: *mut i16,
    frames: usize,
    channels: u32,
) -> usize {
    if rx.is_null() || frames == 0 || (channels != 1 && channels != 2) {
        return 0;
    }
    let ch = channels as usize;
    let total_samples = match frames.checked_mul(ch) {
        Some(n) => n,
        None => return 0,
    };
    let byte_len = match total_samples.checked_mul(std::mem::size_of::<i16>()) {
        Some(b) => b,
        None => return 0,
    };
    if dst.is_null()
        || byte_len > isize::MAX as usize
        || (dst as usize) & (align_of::<i16>() - 1) != 0
        || (dst as usize).checked_add(byte_len).is_none()
    {
        return 0;
    }
    catch_unwind(AssertUnwindSafe(|| {
        let state = unsafe { &mut *rx };
        let out = unsafe { slice::from_raw_parts_mut(dst, total_samples) };
        state.inner.pop_48k(out, ch)
    }))
    .unwrap_or(0)
}

#[no_mangle]
pub extern "C" fn mindone_sco_tx_create(wb: bool) -> *mut MindoneScoTx {
    match catch_unwind(|| Box::into_raw(Box::new(MindoneScoTx { inner: ScoTx::new(wb) }))) {
        Ok(ptr) => ptr,
        Err(_) => ptr::null_mut(),
    }
}

#[no_mangle]
pub unsafe extern "C" fn mindone_sco_tx_destroy(tx: *mut MindoneScoTx) {
    if tx.is_null() {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| unsafe {
        drop(Box::from_raw(tx));
    }));
}

#[no_mangle]
pub unsafe extern "C" fn mindone_sco_tx_reset(tx: *mut MindoneScoTx, wb: bool) -> i32 {
    if tx.is_null() {
        return ERR_INVAL;
    }
    match catch_unwind(AssertUnwindSafe(|| {
        let state = unsafe { &mut *tx };
        state.inner.reset(wb);
    })) {
        Ok(()) => 0,
        Err(_) => ERR_IO,
    }
}

#[no_mangle]
pub unsafe extern "C" fn mindone_sco_tx_push(
    tx: *mut MindoneScoTx,
    src: *const i16,
    frames: usize,
    channels: u32,
    out_buf: *mut u8,
    out_cap: usize,
    out_bytes: *mut usize,
) -> i32 {
    if out_bytes.is_null() || (out_bytes as usize) & (align_of::<usize>() - 1) != 0 {
        return ERR_INVAL;
    }
    unsafe { out_bytes.write(0) };
    if tx.is_null() || (channels != 1 && channels != 2) {
        return ERR_INVAL;
    }
    if frames == 0 {
        return 0;
    }
    let ch = channels as usize;
    let total_samples = match frames.checked_mul(ch) {
        Some(n) => n,
        None => return ERR_INVAL,
    };
    let src_bytes = match total_samples.checked_mul(std::mem::size_of::<i16>()) {
        Some(b) => b,
        None => return ERR_INVAL,
    };
    if src.is_null()
        || src_bytes > isize::MAX as usize
        || (src as usize) & (align_of::<i16>() - 1) != 0
        || (src as usize).checked_add(src_bytes).is_none()
    {
        return ERR_INVAL;
    }
    if out_cap > 0
        && (out_buf.is_null()
            || out_cap > isize::MAX as usize
            || (out_buf as usize).checked_add(out_cap).is_none())
    {
        return ERR_INVAL;
    }
    match catch_unwind(AssertUnwindSafe(|| {
        let state = unsafe { &mut *tx };
        let input = unsafe { slice::from_raw_parts(src, total_samples) };
        let mut empty = [0u8; 0];
        let output = if out_cap == 0 {
            &mut empty[..]
        } else {
            unsafe { slice::from_raw_parts_mut(out_buf, out_cap) }
        };
        state.inner.push_48k(input, ch, output)
    })) {
        Ok(Ok(written)) => {
            unsafe { out_bytes.write(written) };
            0
        }
        Ok(Err(_)) => ERR_INVAL,
        Err(_) => ERR_IO,
    }
}

#[no_mangle]
pub unsafe extern "C" fn mindone_sco_tx_flush_tail(
    tx: *mut MindoneScoTx,
    out_buf: *mut u8,
    out_cap: usize,
    out_bytes: *mut usize,
) -> i32 {
    if out_bytes.is_null() || (out_bytes as usize) & (align_of::<usize>() - 1) != 0 {
        return ERR_INVAL;
    }
    unsafe { out_bytes.write(0) };
    if tx.is_null() {
        return ERR_INVAL;
    }
    if out_cap > 0
        && (out_buf.is_null()
            || (out_buf as usize)
                .checked_add(out_cap.min(SCO_TX_PACKET_BYTES))
                .is_none())
    {
        return ERR_INVAL;
    }
    match catch_unwind(AssertUnwindSafe(|| {
        let state = unsafe { &mut *tx };
        if state.inner.staged_frames_48k() == 0 {
            return Ok(0);
        }
        if out_cap < SCO_TX_PACKET_BYTES || out_buf.is_null() {
            return Err(mindone_sco_codec::stream::InvalidInput);
        }
        let output = unsafe { slice::from_raw_parts_mut(out_buf, SCO_TX_PACKET_BYTES) };
        state.inner.flush_tail(output)
    })) {
        Ok(Ok(written)) => {
            unsafe { out_bytes.write(written) };
            0
        }
        Ok(Err(_)) => ERR_INVAL,
        Err(_) => ERR_IO,
    }
}

#[no_mangle]
pub unsafe extern "C" fn mindone_sco_tx_staged_frames(tx: *const MindoneScoTx) -> usize {
    if tx.is_null() {
        return 0;
    }
    catch_unwind(AssertUnwindSafe(|| {
        let state = unsafe { &*tx };
        state.inner.staged_frames_48k()
    }))
    .unwrap_or(0)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn ffi_handles_null_and_roundtrip() {
        unsafe {
            assert_eq!(mindone_sco_rx_reset(ptr::null_mut(), true), ERR_INVAL);
            assert_eq!(mindone_sco_rx_push(ptr::null_mut(), ptr::null(), 32), ERR_INVAL);
            assert_eq!(mindone_sco_rx_available(ptr::null()), 0);
            assert_eq!(mindone_sco_rx_pop(ptr::null_mut(), ptr::null_mut(), 10, 1), 0);
            mindone_sco_rx_destroy(ptr::null_mut());

            let mut out_bytes = 99usize;
            assert_eq!(
                mindone_sco_tx_push(ptr::null_mut(), ptr::null(), 10, 2, ptr::null_mut(), 0, &mut out_bytes),
                ERR_INVAL
            );
            assert_eq!(out_bytes, 0);
            assert_eq!(mindone_sco_tx_staged_frames(ptr::null()), 0);
            mindone_sco_tx_destroy(ptr::null_mut());

            let tx = mindone_sco_tx_create(true);
            let rx = mindone_sco_rx_create(true);
            assert!(!tx.is_null() && !rx.is_null());

            let pcm = [1000i16; 720];
            let mut tx_pkt = [0u8; 60];
            assert_eq!(
                mindone_sco_tx_push(tx, pcm.as_ptr(), 360, 2, tx_pkt.as_mut_ptr(), 60, &mut out_bytes),
                0
            );
            assert_eq!(out_bytes, 60);
            assert_eq!(tx_pkt[0], 0x01);
            assert_eq!(tx_pkt[2], 0xAD);

            let mut rx_raw = [0u8; 64];
            rx_raw[0..30].copy_from_slice(&tx_pkt[0..30]);
            rx_raw[30..32].copy_from_slice(&1u16.to_le_bytes());
            rx_raw[32..62].copy_from_slice(&tx_pkt[30..60]);
            rx_raw[62..64].copy_from_slice(&1u16.to_le_bytes());

            assert_eq!(mindone_sco_rx_push(rx, rx_raw.as_ptr(), 31), ERR_INVAL);
            assert_eq!(mindone_sco_rx_push(rx, rx_raw.as_ptr(), 64), 0);
            assert_eq!(mindone_sco_rx_available(rx), 360);

            let mut decoded = [0i16; 360];
            assert_eq!(mindone_sco_rx_pop(rx, decoded.as_mut_ptr(), 360, 1), 360);
            assert_eq!(mindone_sco_rx_available(rx), 0);

            assert_eq!(
                mindone_sco_rx_push(rx, rx_raw.as_ptr(), (isize::MAX as usize) + 1),
                ERR_INVAL
            );
            assert_eq!(
                mindone_sco_rx_pop(rx, decoded.as_mut_ptr(), (isize::MAX as usize) / 2 + 1, 1),
                0
            );
            assert_eq!(
                mindone_sco_tx_push(
                    tx,
                    pcm.as_ptr(),
                    10,
                    1,
                    tx_pkt.as_mut_ptr(),
                    usize::MAX,
                    &mut out_bytes,
                ),
                ERR_INVAL
            );
            assert_eq!(
                mindone_sco_tx_push(tx, pcm.as_ptr(), 100, 1, tx_pkt.as_mut_ptr(), 60, &mut out_bytes),
                0
            );
            assert_eq!(out_bytes, 0);
            assert_eq!(
                mindone_sco_tx_flush_tail(tx, tx_pkt.as_mut_ptr(), usize::MAX, &mut out_bytes),
                0
            );
            assert_eq!(out_bytes, 60);

            mindone_sco_rx_destroy(rx);
            mindone_sco_tx_destroy(tx);
        }
    }
}
