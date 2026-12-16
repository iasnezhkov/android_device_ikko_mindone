// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use std::process::ExitCode;

use mindone_connsys_wmt::launcher::{run_launcher, LauncherArgs, LauncherConfig};
use mindone_connsys_wmt::ops::{LogLevel, WmtOps};
use mindone_connsys_wmt::platform::AndroidWmtOps;

fn main() -> ExitCode {
    let mut ops = AndroidWmtOps::new();
    let raw_args: Vec<String> = std::env::args().skip(1).collect();
    let args = match LauncherArgs::parse(raw_args) {
        Ok(parsed) => parsed,
        Err(err) => {
            ops.log(
                LogLevel::Error,
                "wmt_launcher",
                &format!("{err}; {}", LauncherArgs::usage()),
            );
            return ExitCode::FAILURE;
        }
    };
    if args.show_help {
        println!("{}", LauncherArgs::usage());
        return ExitCode::SUCCESS;
    }

    let cfg = LauncherConfig::default();
    match run_launcher(&mut ops, &args, &cfg) {
        Ok(_) => ExitCode::SUCCESS,
        Err(err) => {
            ops.log(
                LogLevel::Error,
                "wmt_launcher",
                &format!("launcher failed: {err}"),
            );
            ExitCode::FAILURE
        }
    }
}
