// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#![forbid(unsafe_code)]

pub mod cvsd;
pub mod msbc;
pub mod plc;
pub mod resample;
pub mod stream;

pub const SCO_RX_PAYLOAD_BYTES: usize = 30;
pub const SCO_RX_VALID_BYTES: usize = 2;
pub const SCO_RX_PACKET_BYTES: usize = SCO_RX_PAYLOAD_BYTES + SCO_RX_VALID_BYTES;
pub const SCO_TX_PACKET_BYTES: usize = 60;
pub const SCO_PACKET_CLIENT_FRAMES_48K: usize = 360;

pub use stream::{ScoRx, ScoTx};
