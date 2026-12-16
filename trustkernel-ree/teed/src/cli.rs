// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use std::fs::{self, OpenOptions};
use std::io::Write;
use std::path::{Path, PathBuf};

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct TeedConfig {
    pub tzdev: String,
    pub sdrpmbdev: Option<String>,
    pub rpmbdevs: Vec<String>,
    pub datapath: PathBuf,
    pub logpath: Option<PathBuf>,
    pub systapath: PathBuf,
    pub sptapath: Option<PathBuf>,
    pub prot_candidates: Vec<PathBuf>,
    pub prebuilt: Option<PathBuf>,
    pub proprefix: String,
    pub nofrp: bool,
    pub daemon: bool,
}

impl Default for TeedConfig {
    fn default() -> Self {
        Self {
            tzdev: "/dev/tkcoredrv".to_string(),
            sdrpmbdev: None,
            rpmbdevs: Vec::new(),
            datapath: PathBuf::from("/var/t6/fs"),
            logpath: None,
            systapath: PathBuf::from("/lib/t6/app"),
            sptapath: None,
            prot_candidates: Vec::new(),
            prebuilt: None,
            proprefix: "trustkernel".to_string(),
            nofrp: false,
            daemon: false,
        }
    }
}

impl TeedConfig {
    pub fn parse_args<I, S>(args: I) -> Result<Self, String>
    where
        I: IntoIterator<Item = S>,
        S: AsRef<str>,
    {
        let items: Vec<String> = args.into_iter().map(|s| s.as_ref().to_string()).collect();
        let mut cfg = Self::default();

        if items.len() == 2 && items[1].len() >= 2 && items[1].starts_with('/') {
            cfg.sdrpmbdev = Some(items[1].clone());
            return Ok(cfg);
        }

        let mut i = 1usize;
        while i < items.len() {
            let raw = &items[i];
            let (flag, inline_val) = match raw.split_once('=') {
                Some((k, v)) => (k, Some(v)),
                None => (raw.as_str(), None),
            };
            let take_val = |idx: &mut usize, inline: Option<&str>| -> Result<String, String> {
                if let Some(v) = inline {
                    return Ok(v.to_string());
                }
                *idx += 1;
                items
                    .get(*idx)
                    .cloned()
                    .ok_or_else(|| format!("missing argument for {flag}"))
            };

            match flag {
                "--tzdev" | "-tzdev" => cfg.tzdev = take_val(&mut i, inline_val)?,
                "--sdrpmbdev" | "-sdrpmbdev" => {
                    cfg.sdrpmbdev = Some(take_val(&mut i, inline_val)?)
                }
                "--rpmbdev" | "-rpmbdev" => cfg.rpmbdevs.push(take_val(&mut i, inline_val)?),
                "--datapath" | "-datapath" => {
                    cfg.datapath = PathBuf::from(take_val(&mut i, inline_val)?)
                }
                "--logpath" | "-logpath" => {
                    cfg.logpath = Some(PathBuf::from(take_val(&mut i, inline_val)?))
                }
                "--systapath" | "-systapath" => {
                    cfg.systapath = PathBuf::from(take_val(&mut i, inline_val)?)
                }
                "--sptapath" | "-sptapath" => {
                    cfg.sptapath = Some(PathBuf::from(take_val(&mut i, inline_val)?))
                }
                "--prot" | "-prot" => {
                    cfg.prot_candidates
                        .push(PathBuf::from(take_val(&mut i, inline_val)?));
                }
                "--prebuilt" | "-prebuilt" => {
                    cfg.prebuilt = Some(PathBuf::from(take_val(&mut i, inline_val)?))
                }
                "--proprefix" | "-proprefix" => cfg.proprefix = take_val(&mut i, inline_val)?,
                "--nofrp" | "-nofrp" => cfg.nofrp = true,
                "--daemon" | "-daemon" => cfg.daemon = true,
                other => return Err(format!("unknown option: {other}")),
            }
            i += 1;
        }

        if cfg.sdrpmbdev.is_some() && !cfg.rpmbdevs.is_empty() {
            return Err("cannot enable both --rpmbdev and --sdrpmbdev".to_string());
        }
        Ok(cfg)
    }

    pub fn prop_name(&self, suffix: &str) -> String {
        format!("{}.{}", self.proprefix, suffix)
    }

    pub fn select_writable_prot(&self) -> Option<PathBuf> {
        for cand in &self.prot_candidates {
            if probe_writable_dir(cand) {
                return Some(cand.clone());
            }
        }
        None
    }
}

pub fn probe_writable_dir(dir: &Path) -> bool {
    let probe = dir.join("out");
    let mut file = match OpenOptions::new()
        .create(true)
        .write(true)
        .truncate(true)
        .open(&probe)
    {
        Ok(f) => f,
        Err(_) => return false,
    };
    let ok = file.write_all(&[0x55u8; 20]).is_ok() && file.sync_all().is_ok();
    drop(file);
    let _ = fs::remove_file(&probe);
    ok
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parse_mindone_init_rc_invocation() {
        let args = [
            "/vendor/bin/teed",
            "--datapath",
            "/data/vendor/t6/fs",
            "--sptapath",
            "/data/vendor/t6/app",
            "--systapath",
            "/vendor/app/t6",
            "--rpmbdev",
            "/dev/mmcblk0rpmb",
            "--rpmbdev",
            "/dev/rpmb0",
            "--prot",
            "/mnt/vendor/persist/t6",
            "--prot",
            "/mnt/vendor/protect_f/tee",
            "--prebuilt",
            "/vendor/app/t6/data",
            "--logpath",
            "/data/vendor/t6/tkcore.log",
            "--proprefix",
            "vendor.trustkernel",
        ];
        let cfg = TeedConfig::parse_args(args).unwrap();
        assert_eq!(cfg.tzdev, "/dev/tkcoredrv");
        assert_eq!(cfg.datapath, PathBuf::from("/data/vendor/t6/fs"));
        assert_eq!(cfg.sptapath, Some(PathBuf::from("/data/vendor/t6/app")));
        assert_eq!(cfg.systapath, PathBuf::from("/vendor/app/t6"));
        assert_eq!(cfg.rpmbdevs, vec!["/dev/mmcblk0rpmb", "/dev/rpmb0"]);
        assert_eq!(
            cfg.prot_candidates,
            vec![
                PathBuf::from("/mnt/vendor/persist/t6"),
                PathBuf::from("/mnt/vendor/protect_f/tee"),
            ]
        );
        assert_eq!(cfg.prebuilt, Some(PathBuf::from("/vendor/app/t6/data")));
        assert_eq!(
            cfg.logpath,
            Some(PathBuf::from("/data/vendor/t6/tkcore.log"))
        );
        assert_eq!(cfg.prop_name("fs.state"), "vendor.trustkernel.fs.state");
        assert!(!cfg.nofrp);
        assert!(!cfg.daemon);
    }

    #[test]
    fn parse_positional_sdrpmb_and_reject_conflict() {
        let cfg = TeedConfig::parse_args(["teed", "/dev/block/vrpmb"]).unwrap();
        assert_eq!(cfg.sdrpmbdev.as_deref(), Some("/dev/block/vrpmb"));

        let err = TeedConfig::parse_args([
            "teed",
            "--rpmbdev",
            "/dev/rpmb0",
            "--sdrpmbdev",
            "/dev/vrpmb",
        ]);
        assert!(err.is_err());
    }

    #[test]
    fn select_first_writable_prot_dir() {
        let tmp = std::env::temp_dir().join(format!(
            "mindone_teed_prot_probe_{}",
            std::process::id()
        ));
        let _ = fs::remove_dir_all(&tmp);
        fs::create_dir_all(&tmp).unwrap();

        let cfg = TeedConfig {
            prot_candidates: vec![
                PathBuf::from("/nonexistent/mindone_teed_missing"),
                tmp.clone(),
            ],
            ..Default::default()
        };
        assert_eq!(cfg.select_writable_prot(), Some(tmp.clone()));
        assert!(!tmp.join("out").exists());
        let _ = fs::remove_dir_all(&tmp);
    }
}
