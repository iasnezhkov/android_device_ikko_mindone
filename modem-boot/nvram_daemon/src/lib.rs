// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#![forbid(unsafe_code)]

use std::fs::{self, File};
use std::io::Read;
use std::path::{Path, PathBuf};
use std::time::Duration;

pub const PROP_NVRAM_RESTORE: &str = "vendor.service.nvram_restore";
pub const PROP_NVRAM_INIT: &str = "vendor.service.nvram_init";
pub const PROP_READY_VAL: &str = "Ready";

pub const DEFAULT_NVDATA_ROOT: &str = "/mnt/vendor/nvdata";
pub const DEFAULT_PROTECT_F_ROOT: &str = "/mnt/vendor/protect_f";
pub const DEFAULT_PROTECT_S_ROOT: &str = "/mnt/vendor/protect_s";
pub const DEFAULT_NVCFG_ROOT: &str = "/mnt/vendor/nvcfg";
pub const DEFAULT_PROINFO_PATH: &str = "/dev/block/by-name/proinfo";

pub const REL_FILE_VER: &str = "APCFG/APRDCL/FILE_VER";
pub const REL_BT_ADDR: &str = "APCFG/APRDEB/BT_Addr";
pub const REL_WIFI: &str = "APCFG/APRDEB/WIFI";
pub const REL_MD_NVRAM_DIR: &str = "md/NVRAM";

pub const MIN_BT_ADDR_LEN: usize = 6;
pub const PROINFO_PROBE_BYTES: usize = 256;

#[derive(Clone, Debug, Eq, PartialEq)]
pub struct VerifierConfig {
    pub nvdata_root: PathBuf,
    pub protect_f_root: PathBuf,
    pub protect_s_root: PathBuf,
    pub nvcfg_root: PathBuf,
    pub proinfo_path: Option<PathBuf>,
    pub mount_wait_retries: usize,
    pub mount_poll_interval: Duration,
}

impl Default for VerifierConfig {
    fn default() -> Self {
        Self {
            nvdata_root: PathBuf::from(DEFAULT_NVDATA_ROOT),
            protect_f_root: PathBuf::from(DEFAULT_PROTECT_F_ROOT),
            protect_s_root: PathBuf::from(DEFAULT_PROTECT_S_ROOT),
            nvcfg_root: PathBuf::from(DEFAULT_NVCFG_ROOT),
            proinfo_path: Some(PathBuf::from(DEFAULT_PROINFO_PATH)),
            mount_wait_retries: 50,
            mount_poll_interval: Duration::from_millis(50),
        }
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum FileCheckStatus {
    Valid { size: usize },
    Missing,
    Empty,
    AllZero { size: usize },
    TooShort { size: usize, min_required: usize },
    Unreadable,
}

impl FileCheckStatus {
    pub fn is_valid(self) -> bool {
        matches!(self, Self::Valid { .. })
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum DirCheckStatus {
    Valid { entries: usize },
    Missing,
    NotADirectory,
    Unreadable,
}

impl DirCheckStatus {
    pub fn is_valid(self) -> bool {
        matches!(self, Self::Valid { .. })
    }
}

#[derive(Clone, Debug, Eq, PartialEq)]
pub struct ProinfoDiag {
    pub readable: bool,
    pub bytes_read: usize,
    pub non_zero: bool,
}

#[derive(Clone, Debug, Eq, PartialEq)]
pub struct VerificationReport {
    pub mount_wait_attempts: usize,
    pub file_ver: FileCheckStatus,
    pub bt_addr: FileCheckStatus,
    pub wifi: FileCheckStatus,
    pub md_nvram_dir: DirCheckStatus,
    pub protect_f: DirCheckStatus,
    pub protect_s: DirCheckStatus,
    pub nvcfg: DirCheckStatus,
    pub proinfo: Option<ProinfoDiag>,
    pub restore_prop_set: bool,
    pub init_prop_set: bool,
}

#[derive(Clone, Debug, Eq, PartialEq)]
pub enum VerifyError {
    NvdataNotMounted { path: PathBuf, attempts: usize },
    RequiredArtifactInvalid { name: &'static str, detail: String },
    PropertySetFailed { key: &'static str },
}

pub trait DaemonPlatform {
    fn set_property(&mut self, key: &str, value: &str) -> bool;
    fn sleep(&mut self, duration: Duration);
}

fn check_file_non_zero(path: &Path, min_len: usize, header_check_len: Option<usize>) -> FileCheckStatus {
    let mut file = match File::open(path) {
        Ok(f) => f,
        Err(err) => {
            if err.kind() == std::io::ErrorKind::NotFound {
                return FileCheckStatus::Missing;
            }
            return FileCheckStatus::Unreadable;
        }
    };
    let mut buf = Vec::new();
    if file.read_to_end(&mut buf).is_err() {
        return FileCheckStatus::Unreadable;
    }
    if buf.is_empty() {
        return FileCheckStatus::Empty;
    }
    if buf.len() < min_len {
        return FileCheckStatus::TooShort {
            size: buf.len(),
            min_required: min_len,
        };
    }
    let slice = match header_check_len {
        Some(n) => &buf[..n.min(buf.len())],
        None => &buf[..],
    };
    if slice.iter().all(|&b| b == 0) {
        return FileCheckStatus::AllZero { size: buf.len() };
    }
    FileCheckStatus::Valid { size: buf.len() }
}

fn check_dir(path: &Path) -> DirCheckStatus {
    let meta = match fs::metadata(path) {
        Ok(m) => m,
        Err(err) => {
            if err.kind() == std::io::ErrorKind::NotFound {
                return DirCheckStatus::Missing;
            }
            return DirCheckStatus::Unreadable;
        }
    };
    if !meta.is_dir() {
        return DirCheckStatus::NotADirectory;
    }
    let rd = match fs::read_dir(path) {
        Ok(r) => r,
        Err(_) => return DirCheckStatus::Unreadable,
    };
    let mut count = 0usize;
    for entry in rd.flatten() {
        let _ = entry.file_name();
        count += 1;
    }
    DirCheckStatus::Valid { entries: count }
}

fn probe_proinfo_ro(path: &Path) -> ProinfoDiag {
    let Ok(mut file) = File::open(path) else {
        return ProinfoDiag {
            readable: false,
            bytes_read: 0,
            non_zero: false,
        };
    };
    let mut buf = [0u8; PROINFO_PROBE_BYTES];
    match file.read(&mut buf) {
        Ok(n) => ProinfoDiag {
            readable: true,
            bytes_read: n,
            non_zero: buf[..n].iter().any(|&b| b != 0),
        },
        Err(_) => ProinfoDiag {
            readable: false,
            bytes_read: 0,
            non_zero: false,
        },
    }
}

pub fn run_readonly_verify<P: DaemonPlatform>(
    cfg: &VerifierConfig,
    platform: &mut P,
) -> Result<VerificationReport, VerifyError> {
    let mut attempts = 0usize;
    let mut mounted = false;
    let max_tries = cfg.mount_wait_retries.max(1);
    while attempts < max_tries {
        if check_dir(&cfg.nvdata_root).is_valid()
            && cfg.nvdata_root.join(REL_FILE_VER).exists()
        {
            mounted = true;
            break;
        }
        attempts += 1;
        if attempts < max_tries {
            platform.sleep(cfg.mount_poll_interval);
        }
    }

    if !mounted && !check_dir(&cfg.nvdata_root).is_valid() {
        return Err(VerifyError::NvdataNotMounted {
            path: cfg.nvdata_root.clone(),
            attempts,
        });
    }

    let file_ver = check_file_non_zero(&cfg.nvdata_root.join(REL_FILE_VER), 1, None);
    let bt_addr = check_file_non_zero(
        &cfg.nvdata_root.join(REL_BT_ADDR),
        MIN_BT_ADDR_LEN,
        Some(MIN_BT_ADDR_LEN),
    );
    let wifi = check_file_non_zero(&cfg.nvdata_root.join(REL_WIFI), 1, None);
    let md_nvram_dir = check_dir(&cfg.nvdata_root.join(REL_MD_NVRAM_DIR));
    let protect_f = check_dir(&cfg.protect_f_root);
    let protect_s = check_dir(&cfg.protect_s_root);
    let nvcfg = check_dir(&cfg.nvcfg_root);

    if !file_ver.is_valid() {
        return Err(VerifyError::RequiredArtifactInvalid {
            name: REL_FILE_VER,
            detail: format!("{file_ver:?}"),
        });
    }
    if !bt_addr.is_valid() {
        return Err(VerifyError::RequiredArtifactInvalid {
            name: REL_BT_ADDR,
            detail: format!("{bt_addr:?}"),
        });
    }
    if !wifi.is_valid() {
        return Err(VerifyError::RequiredArtifactInvalid {
            name: REL_WIFI,
            detail: format!("{wifi:?}"),
        });
    }
    if !md_nvram_dir.is_valid() {
        return Err(VerifyError::RequiredArtifactInvalid {
            name: REL_MD_NVRAM_DIR,
            detail: format!("{md_nvram_dir:?}"),
        });
    }
    if !protect_f.is_valid() {
        return Err(VerifyError::RequiredArtifactInvalid {
            name: "protect_f",
            detail: format!("{protect_f:?}"),
        });
    }
    if !protect_s.is_valid() {
        return Err(VerifyError::RequiredArtifactInvalid {
            name: "protect_s",
            detail: format!("{protect_s:?}"),
        });
    }
    if !nvcfg.is_valid() {
        return Err(VerifyError::RequiredArtifactInvalid {
            name: "nvcfg",
            detail: format!("{nvcfg:?}"),
        });
    }

    let proinfo = cfg.proinfo_path.as_deref().map(probe_proinfo_ro);

    let restore_prop_set = platform.set_property(PROP_NVRAM_RESTORE, PROP_READY_VAL);
    if !restore_prop_set {
        return Err(VerifyError::PropertySetFailed {
            key: PROP_NVRAM_RESTORE,
        });
    }
    let init_prop_set = platform.set_property(PROP_NVRAM_INIT, PROP_READY_VAL);
    if !init_prop_set {
        return Err(VerifyError::PropertySetFailed {
            key: PROP_NVRAM_INIT,
        });
    }

    Ok(VerificationReport {
        mount_wait_attempts: attempts,
        file_ver,
        bt_addr,
        wifi,
        md_nvram_dir,
        protect_f,
        protect_s,
        nvcfg,
        proinfo,
        restore_prop_set,
        init_prop_set,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::BTreeMap;
    use std::sync::atomic::{AtomicU64, Ordering};

    static SEQ: AtomicU64 = AtomicU64::new(0);

    struct TempTree {
        root: PathBuf,
    }

    impl TempTree {
        fn new(tag: &str) -> Self {
            let id = SEQ.fetch_add(1, Ordering::Relaxed);
            let root = std::env::temp_dir().join(format!(
                "mindone_nvram_4b_{}_{}_{}",
                tag,
                std::process::id(),
                id
            ));
            let _ = fs::remove_dir_all(&root);
            fs::create_dir_all(&root).unwrap();
            Self { root }
        }
    }

    impl Drop for TempTree {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.root);
        }
    }

    fn sha256(data: &[u8]) -> [u8; 32] {
        const K: [u32; 64] = [
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4,
            0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe,
            0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f,
            0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
            0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc,
            0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
            0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116,
            0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
            0xc67178f2,
        ];
        let mut h: [u32; 8] = [
            0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab,
            0x5be0cd19,
        ];
        let bit_len = (data.len() as u64) * 8;
        let mut msg = data.to_vec();
        msg.push(0x80);
        while (msg.len() % 64) != 56 {
            msg.push(0);
        }
        msg.extend_from_slice(&bit_len.to_be_bytes());
        for chunk in msg.chunks_exact(64) {
            let mut w = [0u32; 64];
            for (i, word) in chunk.chunks_exact(4).enumerate() {
                w[i] = u32::from_be_bytes([word[0], word[1], word[2], word[3]]);
            }
            for i in 16..64 {
                let s0 = w[i - 15].rotate_right(7) ^ w[i - 15].rotate_right(18) ^ (w[i - 15] >> 3);
                let s1 = w[i - 2].rotate_right(17) ^ w[i - 2].rotate_right(19) ^ (w[i - 2] >> 10);
                w[i] = w[i - 16]
                    .wrapping_add(s0)
                    .wrapping_add(w[i - 7])
                    .wrapping_add(s1);
            }
            let [mut a, mut b, mut c, mut d, mut e, mut f, mut g, mut hh] = h;
            for i in 0..64 {
                let s1 = e.rotate_right(6) ^ e.rotate_right(11) ^ e.rotate_right(25);
                let ch = (e & f) ^ ((!e) & g);
                let temp1 = hh
                    .wrapping_add(s1)
                    .wrapping_add(ch)
                    .wrapping_add(K[i])
                    .wrapping_add(w[i]);
                let s0 = a.rotate_right(2) ^ a.rotate_right(13) ^ a.rotate_right(22);
                let maj = (a & b) ^ (a & c) ^ (b & c);
                let temp2 = s0.wrapping_add(maj);
                hh = g;
                g = f;
                f = e;
                e = d.wrapping_add(temp1);
                d = c;
                c = b;
                b = a;
                a = temp1.wrapping_add(temp2);
            }
            h[0] = h[0].wrapping_add(a);
            h[1] = h[1].wrapping_add(b);
            h[2] = h[2].wrapping_add(c);
            h[3] = h[3].wrapping_add(d);
            h[4] = h[4].wrapping_add(e);
            h[5] = h[5].wrapping_add(f);
            h[6] = h[6].wrapping_add(g);
            h[7] = h[7].wrapping_add(hh);
        }
        let mut out = [0u8; 32];
        for (idx, word) in h.iter().enumerate() {
            out[idx * 4..idx * 4 + 4].copy_from_slice(&word.to_be_bytes());
        }
        out
    }

    fn snapshot_hashes(root: &Path) -> BTreeMap<PathBuf, [u8; 32]> {
        let mut map = BTreeMap::new();
        let mut stack = vec![root.to_path_buf()];
        while let Some(cur) = stack.pop() {
            for entry in fs::read_dir(&cur).unwrap().flatten() {
                let p = entry.path();
                if p.is_dir() {
                    stack.push(p);
                } else if p.is_file() {
                    let bytes = fs::read(&p).unwrap();
                    map.insert(p.strip_prefix(root).unwrap().to_path_buf(), sha256(&bytes));
                }
            }
        }
        map
    }

    #[derive(Default)]
    struct MockPlatform {
        props: Vec<(String, String)>,
        sleeps: usize,
        fail_key: Option<&'static str>,
    }

    impl DaemonPlatform for MockPlatform {
        fn set_property(&mut self, key: &str, value: &str) -> bool {
            if self.fail_key == Some(key) {
                return false;
            }
            self.props.push((key.to_string(), value.to_string()));
            true
        }
        fn sleep(&mut self, _duration: Duration) {
            self.sleeps += 1;
        }
    }

    fn populate_valid_tree(root: &Path) -> VerifierConfig {
        let nvdata = root.join("nvdata");
        let protect_f = root.join("protect_f");
        let protect_s = root.join("protect_s");
        let nvcfg = root.join("nvcfg");
        let proinfo = root.join("proinfo.img");

        fs::create_dir_all(nvdata.join("APCFG/APRDCL")).unwrap();
        fs::create_dir_all(nvdata.join("APCFG/APRDEB")).unwrap();
        fs::create_dir_all(nvdata.join("md/NVRAM/NVD_IMEI")).unwrap();
        fs::create_dir_all(nvdata.join("md/NVRAM/CALIBRAT")).unwrap();
        fs::create_dir_all(&protect_f).unwrap();
        fs::create_dir_all(&protect_s).unwrap();
        fs::create_dir_all(&nvcfg).unwrap();

        fs::write(nvdata.join(REL_FILE_VER), b"0001\0").unwrap();
        fs::write(nvdata.join(REL_BT_ADDR), [0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC, 0x00, 0x01])
            .unwrap();
        fs::write(nvdata.join(REL_WIFI), vec![0xA5u8; 512]).unwrap();
        fs::write(nvdata.join("md/NVRAM/NVD_IMEI/MP0B_001"), b"IMEI_CAL_BLOB_01").unwrap();
        fs::write(nvdata.join("md/NVRAM/CALIBRAT/MT6789_RF"), b"RF_CAL_BLOB_02").unwrap();
        fs::write(protect_f.join("md_protect"), b"PF_DATA").unwrap();
        fs::write(protect_s.join("md_protect_s"), b"PS_DATA").unwrap();
        fs::write(nvcfg.join("sensor_cal"), b"NVCFG_DATA").unwrap();
        fs::write(&proinfo, b"MINDONE_BARCODE_SN12345678").unwrap();

        VerifierConfig {
            nvdata_root: nvdata,
            protect_f_root: protect_f,
            protect_s_root: protect_s,
            nvcfg_root: nvcfg,
            proinfo_path: Some(proinfo),
            mount_wait_retries: 3,
            mount_poll_interval: Duration::ZERO,
        }
    }

    #[test]
    fn nvram_daemon_readonly_verify_preserves_every_sha256_and_sets_props_in_order() {
        let tree = TempTree::new("invariance");
        let cfg = populate_valid_tree(&tree.root);
        let before = snapshot_hashes(&tree.root);
        assert!(before.len() >= 9);

        let mut plat = MockPlatform::default();
        let report = run_readonly_verify(&cfg, &mut plat).unwrap();
        let after = snapshot_hashes(&tree.root);

        assert_eq!(before, after);
        assert!(report.file_ver.is_valid());
        assert!(report.bt_addr.is_valid());
        assert!(report.wifi.is_valid());
        assert!(report.md_nvram_dir.is_valid());
        assert!(report.protect_f.is_valid());
        assert!(report.protect_s.is_valid());
        assert!(report.nvcfg.is_valid());
        assert!(report.restore_prop_set);
        assert!(report.init_prop_set);
        let proinfo = report.proinfo.unwrap();
        assert!(proinfo.readable);
        assert!(proinfo.non_zero);
        assert_eq!(
            plat.props,
            vec![
                (PROP_NVRAM_RESTORE.to_string(), PROP_READY_VAL.to_string()),
                (PROP_NVRAM_INIT.to_string(), PROP_READY_VAL.to_string()),
            ]
        );
    }

    #[test]
    fn nvram_daemon_fails_loudly_when_unmounted_or_zeroed_bt_addr() {
        let tree = TempTree::new("failcases");
        let missing_cfg = VerifierConfig {
            nvdata_root: tree.root.join("not_mounted"),
            protect_f_root: tree.root.join("pf"),
            protect_s_root: tree.root.join("ps"),
            nvcfg_root: tree.root.join("nc"),
            proinfo_path: None,
            mount_wait_retries: 3,
            mount_poll_interval: Duration::ZERO,
        };
        let mut plat = MockPlatform::default();
        let err = run_readonly_verify(&missing_cfg, &mut plat).unwrap_err();
        assert!(matches!(err, VerifyError::NvdataNotMounted { attempts: 3, .. }));
        assert!(plat.props.is_empty());

        let cfg = populate_valid_tree(&tree.root);
        fs::write(cfg.nvdata_root.join(REL_BT_ADDR), [0u8; 64]).unwrap();
        let before = snapshot_hashes(&tree.root);
        let mut plat2 = MockPlatform::default();
        let err2 = run_readonly_verify(&cfg, &mut plat2).unwrap_err();
        assert!(matches!(
            err2,
            VerifyError::RequiredArtifactInvalid {
                name: REL_BT_ADDR,
                ..
            }
        ));
        assert!(plat2.props.is_empty());
        assert_eq!(before, snapshot_hashes(&tree.root));
    }

    #[test]
    fn nvram_daemon_succeeds_even_if_proinfo_missing_and_reports_prop_failure() {
        let tree = TempTree::new("proinfo_missing");
        let mut cfg = populate_valid_tree(&tree.root);
        cfg.proinfo_path = Some(tree.root.join("no_such_proinfo"));
        let mut plat = MockPlatform::default();
        let report = run_readonly_verify(&cfg, &mut plat).unwrap();
        assert!(!report.proinfo.unwrap().readable);

        let mut fail_plat = MockPlatform {
            fail_key: Some(PROP_NVRAM_INIT),
            ..MockPlatform::default()
        };
        let err = run_readonly_verify(&cfg, &mut fail_plat).unwrap_err();
        assert_eq!(
            err,
            VerifyError::PropertySetFailed {
                key: PROP_NVRAM_INIT
            }
        );
    }

    #[test]
    fn nvram_daemon_rejects_missing_or_empty_required_artifacts_without_writing() {
        let tree = TempTree::new("artifacts");
        let cfg = populate_valid_tree(&tree.root);

        fs::write(cfg.nvdata_root.join(REL_WIFI), []).unwrap();
        let before = snapshot_hashes(&tree.root);
        let mut plat = MockPlatform::default();
        assert!(matches!(
            run_readonly_verify(&cfg, &mut plat),
            Err(VerifyError::RequiredArtifactInvalid { name: REL_WIFI, .. })
        ));
        assert_eq!(before, snapshot_hashes(&tree.root));

        fs::write(cfg.nvdata_root.join(REL_WIFI), vec![0x55u8; 32]).unwrap();
        fs::remove_dir_all(&cfg.protect_f_root).unwrap();
        let mut plat2 = MockPlatform::default();
        assert!(matches!(
            run_readonly_verify(&cfg, &mut plat2),
            Err(VerifyError::RequiredArtifactInvalid {
                name: "protect_f",
                ..
            })
        ));
        assert!(!cfg.protect_f_root.exists());

        fs::create_dir_all(&cfg.protect_f_root).unwrap();
        fs::remove_dir_all(&cfg.nvcfg_root).unwrap();
        let mut plat3 = MockPlatform::default();
        assert!(matches!(
            run_readonly_verify(&cfg, &mut plat3),
            Err(VerifyError::RequiredArtifactInvalid { name: "nvcfg", .. })
        ));
        assert!(!cfg.nvcfg_root.exists());
    }
}
