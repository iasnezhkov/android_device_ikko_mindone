// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use std::process::ExitCode;

use mindone_connsys_wmt::loader::{run_loader, LoaderConfig};
use mindone_connsys_wmt::ops::{LogLevel, WmtOps};
use mindone_connsys_wmt::platform::AndroidWmtOps;

fn main() -> ExitCode {
    let mut ops = AndroidWmtOps::new();
    let cfg = LoaderConfig::default();
    match run_loader(&mut ops, &cfg) {
        Ok(_) => ExitCode::SUCCESS,
        Err(err) => {
            ops.log(LogLevel::Error, "wmt_loader", &format!("loader failed: {err}"));
            ExitCode::FAILURE
        }
    }
}
