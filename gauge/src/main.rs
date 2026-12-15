// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#![deny(unsafe_code)]

#[cfg(any(
    target_os = "android",
    all(target_os = "linux", feature = "raw-netlink")
))]
fn main() -> Result<(), Box<dyn std::error::Error>> {
    let mode = std::env::args().nth(1);
    match mode.as_deref() {
        None | Some("companion") => mindone_gauge::daemon::run(),
        Some("calibrate") => mindone_gauge::daemon::calibrate(),
        Some(other) => {
            eprintln!("usage: mindone_gauged [companion|calibrate] (got {other})");
            std::process::exit(2);
        }
    }
}

#[cfg(not(any(
    target_os = "android",
    all(target_os = "linux", feature = "raw-netlink")
)))]
fn main() {
    eprintln!("mindone_gauged requires Android or Linux with raw-netlink");
    std::process::exit(1);
}
