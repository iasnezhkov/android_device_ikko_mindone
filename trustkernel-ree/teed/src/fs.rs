// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use std::collections::HashMap;
use std::ffi::{c_int, c_uint, CString};
use std::fs::{self, File};
use std::io::{Read, Seek, SeekFrom, Write};
use std::os::fd::FromRawFd;
use std::os::unix::ffi::OsStrExt;
use std::path::{Component, Path, PathBuf};

use crate::abi::{
    TeeFsBlkRq, TeeFsRpc, TEE_FS_ACCESS, TEE_FS_BLK_RQ, TEE_FS_BLK_WR_DATA, TEE_FS_BLK_WR_META,
    TEE_FS_CLOSE, TEE_FS_CLOSEDIR, TEE_FS_FLAG_PREBUILT, TEE_FS_FLAG_PROT, TEE_FS_LINK,
    TEE_FS_LINK_BLOCKS, TEE_FS_MKDIR, TEE_FS_OPEN, TEE_FS_OPENDIR, TEE_FS_READ, TEE_FS_READDIR,
    TEE_FS_RENAME, TEE_FS_RMDIR, TEE_FS_RMDIR_RECUR, TEE_FS_SEEK, TEE_FS_TRUNC, TEE_FS_UNLINK,
    TEE_FS_WRITE,
};

mod sys_fs {
    use std::ffi::{c_char, c_int};
    #[cfg(not(target_os = "macos"))]
    use std::ffi::c_long;
    #[cfg(target_os = "macos")]
    use std::ffi::c_void;

    pub const O_RDONLY: c_int = 0;
    pub const O_WRONLY: c_int = 1;
    pub const O_RDWR: c_int = 2;
    pub const F_OK: c_int = 0;
    pub const W_OK: c_int = 2;
    pub const R_OK: c_int = 4;
    #[cfg(not(target_os = "macos"))]
    pub const SEEK_SET: c_int = 0;

    #[cfg(target_os = "macos")]
    pub type ModeT = u16;
    #[cfg(not(target_os = "macos"))]
    pub type ModeT = u32;

    #[cfg(target_os = "macos")]
    pub const O_CREAT: c_int = 0x0200;
    #[cfg(target_os = "macos")]
    pub const O_EXCL: c_int = 0x0800;
    #[cfg(target_os = "macos")]
    pub const O_TRUNC: c_int = 0x0400;
    #[cfg(target_os = "macos")]
    pub const O_APPEND: c_int = 0x0008;
    #[cfg(target_os = "macos")]
    pub const O_DIRECTORY: c_int = 0x0010_0000;
    #[cfg(target_os = "macos")]
    pub const O_NOFOLLOW: c_int = 0x0100;
    #[cfg(target_os = "macos")]
    pub const O_CLOEXEC: c_int = 0x0100_0000;
    #[cfg(target_os = "macos")]
    pub const AT_REMOVEDIR: c_int = 0x0080;

    #[cfg(not(target_os = "macos"))]
    pub const O_CREAT: c_int = 0o000_0100;
    #[cfg(not(target_os = "macos"))]
    pub const O_EXCL: c_int = 0o000_0200;
    #[cfg(not(target_os = "macos"))]
    pub const O_TRUNC: c_int = 0o000_1000;
    #[cfg(not(target_os = "macos"))]
    pub const O_APPEND: c_int = 0o000_2000;
    #[cfg(not(target_os = "macos"))]
    pub const O_CLOEXEC: c_int = 0o200_0000;
    #[cfg(not(target_os = "macos"))]
    pub const AT_REMOVEDIR: c_int = 0x0200;

    #[cfg(all(
        not(target_os = "macos"),
        any(target_arch = "aarch64", target_arch = "arm")
    ))]
    pub const O_DIRECTORY: c_int = 0o004_0000;
    #[cfg(all(
        not(target_os = "macos"),
        any(target_arch = "aarch64", target_arch = "arm")
    ))]
    pub const O_NOFOLLOW: c_int = 0o010_0000;
    #[cfg(all(not(target_os = "macos"), target_arch = "aarch64"))]
    pub const SYS_GETDENTS64: c_long = 61;

    #[cfg(all(
        not(target_os = "macos"),
        not(any(target_arch = "aarch64", target_arch = "arm"))
    ))]
    pub const O_DIRECTORY: c_int = 0o020_0000;
    #[cfg(all(
        not(target_os = "macos"),
        not(any(target_arch = "aarch64", target_arch = "arm"))
    ))]
    pub const O_NOFOLLOW: c_int = 0o040_0000;
    #[cfg(all(not(target_os = "macos"), target_arch = "x86_64"))]
    pub const SYS_GETDENTS64: c_long = 217;

    #[cfg(target_os = "macos")]
    #[repr(C)]
    pub struct MacDirent {
        pub d_ino: u64,
        pub d_seekoff: u64,
        pub d_reclen: u16,
        pub d_namlen: u16,
        pub d_type: u8,
        pub d_name: [u8; 1024],
    }

    extern "C" {
        pub fn open(path: *const c_char, oflag: c_int, ...) -> c_int;
        pub fn openat(dirfd: c_int, path: *const c_char, oflag: c_int, ...) -> c_int;
        pub fn close(fd: c_int) -> c_int;
        pub fn unlinkat(dirfd: c_int, path: *const c_char, flag: c_int) -> c_int;
        pub fn mkdirat(dirfd: c_int, path: *const c_char, mode: ModeT) -> c_int;
        pub fn fchmod(fd: c_int, mode: ModeT) -> c_int;
        pub fn renameat(
            olddirfd: c_int,
            oldpath: *const c_char,
            newdirfd: c_int,
            newpath: *const c_char,
        ) -> c_int;
        pub fn linkat(
            olddirfd: c_int,
            oldpath: *const c_char,
            newdirfd: c_int,
            newpath: *const c_char,
            flag: c_int,
        ) -> c_int;
        pub fn faccessat(dirfd: c_int, path: *const c_char, amode: c_int, flag: c_int) -> c_int;
        pub fn readlinkat(
            dirfd: c_int,
            path: *const c_char,
            buf: *mut c_char,
            bufsiz: usize,
        ) -> isize;
        #[cfg(not(target_os = "macos"))]
        pub fn lseek(fd: c_int, offset: i64, whence: c_int) -> i64;
        #[cfg(not(target_os = "macos"))]
        pub fn syscall(num: c_long, ...) -> c_long;
        #[cfg(target_os = "macos")]
        pub fn dup(fd: c_int) -> c_int;
        #[cfg(target_os = "macos")]
        #[cfg_attr(target_arch = "x86_64", link_name = "fdopendir$INODE64")]
        pub fn fdopendir(fd: c_int) -> *mut c_void;
        #[cfg(target_os = "macos")]
        #[cfg_attr(target_arch = "x86_64", link_name = "readdir$INODE64")]
        pub fn readdir(dirp: *mut c_void) -> *const MacDirent;
        #[cfg(target_os = "macos")]
        pub fn closedir(dirp: *mut c_void) -> c_int;
    }
}

struct OwnedDirFd(c_int);

impl OwnedDirFd {
    fn raw(&self) -> c_int {
        self.0
    }
}

impl Drop for OwnedDirFd {
    fn drop(&mut self) {
        if self.0 >= 0 {
            unsafe {
                let _ = sys_fs::close(self.0);
            }
            self.0 = -1;
        }
    }
}

const MAX_PATH_BYTES: usize = 4096;
const MAX_OPEN_FILES: usize = 256;
const MAX_OPEN_DIRS: usize = 64;

const PROTECTED_TA_PREFIXES: [&[u8]; 5] = [
    b"E62563B4905C52822EADA8E32E5180D6",
    b"A08BD84D114C6956DDC32624BF84A4E0",
    b"8E2E660226E1E511B86D9A79F06E9478",
    b"00000000AC0D55CE3D580BB15990628D",
    b"0E277CE9C4A5584CBCD3384A2FA2539E",
];

const FRP_GATEKEEPER_PREFIX: &[u8] = b"8E2E660226E1E511B86D9A79F06E9478";

pub trait FsEnv {
    fn wait_fs_ready(&self) -> bool;
    fn syncfs(&self, file: &File) -> std::io::Result<()>;
}

pub struct StdFsEnv;

impl FsEnv for StdFsEnv {
    fn wait_fs_ready(&self) -> bool {
        true
    }

    fn syncfs(&self, file: &File) -> std::io::Result<()> {
        file.sync_all()
    }
}

struct OpenDirIter {
    entries: Vec<String>,
    cursor: usize,
}

pub struct ReeFs<E: FsEnv> {
    datapath: PathBuf,
    prot: Option<PathBuf>,
    prebuilt: Option<PathBuf>,
    nofrp: bool,
    fs_ready: bool,
    env: E,
    next_fd: i32,
    files: HashMap<i32, File>,
    next_dir: i32,
    dirs: HashMap<i32, OpenDirIter>,
}

impl<E: FsEnv> ReeFs<E> {
    pub fn new(
        datapath: PathBuf,
        prot: Option<PathBuf>,
        prebuilt: Option<PathBuf>,
        nofrp: bool,
        env: E,
    ) -> Self {
        Self {
            datapath,
            prot,
            prebuilt,
            nofrp,
            fs_ready: false,
            env,
            next_fd: 10,
            files: HashMap::new(),
            next_dir: 1,
            dirs: HashMap::new(),
        }
    }

    fn select_root(&mut self, rel: &str, flags: i32) -> Option<PathBuf> {
        if (flags & TEE_FS_FLAG_PREBUILT) != 0 {
            return self.prebuilt.clone();
        }
        if (flags & TEE_FS_FLAG_PROT) != 0 {
            return self.prot.clone();
        }
        if let Some(prefix) = rel.as_bytes().get(..32) {
            if PROTECTED_TA_PREFIXES.contains(&prefix)
                && !(self.nofrp && prefix == FRP_GATEKEEPER_PREFIX)
            {
                return self.prot.clone();
            }
        }
        if !self.fs_ready {
            if !self.env.wait_fs_ready() {
                return None;
            }
            self.fs_ready = true;
        }
        Some(self.datapath.clone())
    }

    pub fn resolve_path(&mut self, rel: &str, flags: i32) -> Option<PathBuf> {
        let root = self.select_root(rel, flags)?;
        safe_join(&root, rel)
    }

    pub fn process(&mut self, buf: &mut [u8]) -> i32 {
        if buf.len() < std::mem::size_of::<TeeFsRpc>() {
            return -1;
        }
        let mut hdr = read_fs_hdr(buf);
        let payload_cap = buf.len() - std::mem::size_of::<TeeFsRpc>();
        let res = match hdr.op {
            TEE_FS_OPEN => self.op_open(&mut hdr, &buf[24..]),
            TEE_FS_CLOSE => self.op_close(hdr.fd),
            TEE_FS_READ => self.op_read(hdr.fd, hdr.len as usize, &mut buf[24..]),
            TEE_FS_WRITE => self.op_write(hdr.fd, hdr.flags, hdr.len as usize, &buf[24..]),
            TEE_FS_SEEK => self.op_seek(hdr.fd, hdr.arg, hdr.flags),
            TEE_FS_UNLINK => self.op_unlink(hdr.flags, &buf[24..]),
            TEE_FS_RENAME => self.op_rename(hdr.flags, &buf[24..]),
            TEE_FS_TRUNC => self.op_trunc(hdr.fd, hdr.arg),
            TEE_FS_MKDIR => self.op_mkdir(hdr.flags, &buf[24..]),
            TEE_FS_OPENDIR => self.op_opendir(hdr.flags, &buf[24..]),
            TEE_FS_CLOSEDIR => self.op_closedir(hdr.arg),
            TEE_FS_READDIR => self.op_readdir(hdr.arg, &mut hdr.len, &mut buf[24..]),
            TEE_FS_RMDIR => self.op_rmdir(hdr.flags, &buf[24..]),
            TEE_FS_ACCESS => self.op_access(hdr.flags, &buf[24..]),
            TEE_FS_LINK => self.op_link(hdr.flags, &buf[24..]),
            TEE_FS_BLK_RQ => {
                let n = (hdr.len as usize).min(payload_cap);
                let data = buf[24..24 + n].to_vec();
                self.op_blk_rq(&data)
            }
            TEE_FS_RMDIR_RECUR => self.op_rmdir_recur(hdr.flags, &buf[24..]),
            TEE_FS_LINK_BLOCKS => self.op_link_blocks(hdr.flags, &buf[24..]),
            _ => -1,
        };
        hdr.res = res;
        write_fs_hdr(buf, &hdr);
        res
    }

    fn alloc_fd(&mut self, file: File) -> i32 {
        if self.files.len() >= MAX_OPEN_FILES {
            return -1;
        }
        loop {
            let fd = self.next_fd;
            self.next_fd = if self.next_fd >= i32::MAX - 1 {
                10
            } else {
                self.next_fd + 1
            };
            if let std::collections::hash_map::Entry::Vacant(e) = self.files.entry(fd) {
                e.insert(file);
                return fd;
            }
        }
    }

    fn alloc_dir(&mut self, iter: OpenDirIter) -> i32 {
        if self.dirs.len() >= MAX_OPEN_DIRS {
            return -1;
        }
        loop {
            let h = self.next_dir;
            self.next_dir = if self.next_dir >= i32::MAX - 1 {
                1
            } else {
                self.next_dir + 1
            };
            if let std::collections::hash_map::Entry::Vacant(e) = self.dirs.entry(h) {
                e.insert(iter);
                return h;
            }
        }
    }

    fn op_open(&mut self, hdr: &mut TeeFsRpc, payload: &[u8]) -> i32 {
        let rel = match extract_cstr(payload) {
            Some(s) => s,
            None => {
                hdr.fd = -1;
                return -1;
            }
        };
        let root = match self.select_root(rel, hdr.flags) {
            Some(r) => r,
            None => {
                hdr.fd = -1;
                return -1;
            }
        };
        let (_, parent_fd, leaf) = match open_parent_dir(&root, rel) {
            Some(t) => t,
            None => {
                hdr.fd = -1;
                return -1;
            }
        };
        let access_mode = (hdr.flags >> 1) & 3;
        let create = (hdr.flags & 0x08) != 0;
        let excl = (hdr.flags & 0x10) != 0;
        let append = (hdr.flags & 0x20) != 0;

        let mut oflags = match access_mode {
            0 => sys_fs::O_RDONLY,
            1 => sys_fs::O_WRONLY,
            2 => sys_fs::O_RDWR,
            _ => {
                hdr.fd = -1;
                return -1;
            }
        };
        oflags |= sys_fs::O_NOFOLLOW | sys_fs::O_CLOEXEC;
        if create && excl {
            oflags |= sys_fs::O_CREAT | sys_fs::O_EXCL;
        } else if create {
            oflags |= sys_fs::O_CREAT;
        }
        if append {
            oflags |= sys_fs::O_APPEND;
        }

        let raw_fd = unsafe { sys_fs::openat(parent_fd.raw(), leaf.as_ptr(), oflags, 0o600 as c_uint) };
        if raw_fd < 0 {
            hdr.fd = -1;
            return -1;
        }
        let file = unsafe { File::from_raw_fd(raw_fd) };
        if file.metadata().map(|m| m.is_dir()).unwrap_or(true) {
            hdr.fd = -1;
            return -1;
        }
        let fd = self.alloc_fd(file);
        hdr.fd = fd;
        fd
    }

    fn op_close(&mut self, fd: i32) -> i32 {
        if self.files.remove(&fd).is_some() {
            0
        } else {
            -1
        }
    }

    fn op_read(&mut self, fd: i32, req_len: usize, payload: &mut [u8]) -> i32 {
        let file = match self.files.get_mut(&fd) {
            Some(f) => f,
            None => return -1,
        };
        let to_read = req_len.min(payload.len());
        match file.read(&mut payload[..to_read]) {
            Ok(n) => i32::try_from(n).unwrap_or(-1),
            Err(_) => -1,
        }
    }

    fn op_write(&mut self, fd: i32, flags: i32, req_len: usize, payload: &[u8]) -> i32 {
        let file = match self.files.get_mut(&fd) {
            Some(f) => f,
            None => return -1,
        };
        if flags == 1 {
            let _ = file.sync_data();
        }
        let to_write = req_len.min(payload.len());
        match file.write(&payload[..to_write]) {
            Ok(n) => {
                if flags == 1 {
                    let _ = file.sync_data();
                }
                i32::try_from(n).unwrap_or(-1)
            }
            Err(_) => -1,
        }
    }

    fn op_seek(&mut self, fd: i32, offset: i32, flags: i32) -> i32 {
        let file = match self.files.get_mut(&fd) {
            Some(f) => f,
            None => return -1,
        };
        let whence = (flags & 2) | ((flags >> 2) & 1);
        let pos = match whence {
            0 => {
                if offset < 0 {
                    return -1;
                }
                SeekFrom::Start(offset as u64)
            }
            1 => SeekFrom::Current(i64::from(offset)),
            2 => SeekFrom::End(i64::from(offset)),
            _ => return -1,
        };
        match file.seek(pos) {
            Ok(new_pos) => i32::try_from(new_pos).unwrap_or(-1),
            Err(_) => -1,
        }
    }

    fn op_unlink(&mut self, flags: i32, payload: &[u8]) -> i32 {
        let rel = match extract_cstr(payload) {
            Some(s) => s,
            None => return -1,
        };
        let root = match self.select_root(rel, flags) {
            Some(r) => r,
            None => return -1,
        };
        let (_, parent_fd, leaf) = match open_parent_dir(&root, rel) {
            Some(t) => t,
            None => return -1,
        };
        if unsafe { sys_fs::unlinkat(parent_fd.raw(), leaf.as_ptr(), 0) } == 0 {
            0
        } else {
            -1
        }
    }

    fn op_rename(&mut self, flags: i32, payload: &[u8]) -> i32 {
        let (old_rel, new_rel) = match extract_two_cstrs(payload) {
            Some(pair) => pair,
            None => return -1,
        };
        let old_root = match self.select_root(old_rel, flags) {
            Some(r) => r,
            None => return -1,
        };
        let new_root = match self.select_root(new_rel, flags) {
            Some(r) => r,
            None => return -1,
        };
        let (_, old_parent, old_leaf) = match open_parent_dir(&old_root, old_rel) {
            Some(t) => t,
            None => return -1,
        };
        let (_, new_parent, new_leaf) = match open_parent_dir(&new_root, new_rel) {
            Some(t) => t,
            None => return -1,
        };
        if unsafe {
            sys_fs::renameat(
                old_parent.raw(),
                old_leaf.as_ptr(),
                new_parent.raw(),
                new_leaf.as_ptr(),
            )
        } == 0
        {
            0
        } else {
            -1
        }
    }

    fn op_trunc(&mut self, fd: i32, new_len: i32) -> i32 {
        if new_len < 0 {
            return -1;
        }
        let file = match self.files.get_mut(&fd) {
            Some(f) => f,
            None => return -1,
        };
        if file.set_len(new_len as u64).is_ok() {
            0
        } else {
            -1
        }
    }

    fn op_mkdir(&mut self, flags: i32, payload: &[u8]) -> i32 {
        let rel = match extract_cstr(payload) {
            Some(s) => s,
            None => return -1,
        };
        let root = match self.select_root(rel, flags) {
            Some(r) => r,
            None => return -1,
        };
        let (_, parent_fd, leaf) = match open_parent_dir(&root, rel) {
            Some(t) => t,
            None => return -1,
        };
        let mode = (0o100u32 | (((flags as u32) & 3) << 7)) as sys_fs::ModeT;
        if unsafe { sys_fs::mkdirat(parent_fd.raw(), leaf.as_ptr(), mode) } != 0 {
            return -1;
        }
        let dir_fd = unsafe {
            sys_fs::openat(
                parent_fd.raw(),
                leaf.as_ptr(),
                sys_fs::O_RDONLY | sys_fs::O_DIRECTORY | sys_fs::O_NOFOLLOW | sys_fs::O_CLOEXEC,
                0 as c_uint,
            )
        };
        if dir_fd >= 0 {
            let owned = OwnedDirFd(dir_fd);
            unsafe {
                let _ = sys_fs::fchmod(owned.raw(), mode);
            }
        }
        0
    }

    fn op_opendir(&mut self, flags: i32, payload: &[u8]) -> i32 {
        let rel = match extract_cstr(payload) {
            Some(s) => s,
            None => return -1,
        };
        let root = match self.select_root(rel, flags) {
            Some(r) => r,
            None => return -1,
        };
        let (_, dir_fd) = match open_dir_nofollow(&root, rel, true) {
            Some(t) => t,
            None => return -1,
        };
        let all_entries = match read_dir_fd(&dir_fd) {
            Some(e) => e,
            None => return -1,
        };
        let entries: Vec<String> = all_entries
            .into_iter()
            .filter(|name| !name.starts_with('.'))
            .collect();
        self.alloc_dir(OpenDirIter { entries, cursor: 0 })
    }

    fn op_closedir(&mut self, handle: i32) -> i32 {
        if self.dirs.remove(&handle).is_some() {
            0
        } else {
            -1
        }
    }

    fn op_readdir(&mut self, handle: i32, out_len: &mut u32, payload: &mut [u8]) -> i32 {
        let iter = match self.dirs.get_mut(&handle) {
            Some(d) => d,
            None => {
                *out_len = 0;
                return -1;
            }
        };
        if iter.cursor >= iter.entries.len() {
            *out_len = 0;
            return -1;
        }
        let name = &iter.entries[iter.cursor];
        iter.cursor += 1;
        let bytes = name.as_bytes();
        if bytes.len() >= MAX_PATH_BYTES || bytes.len() + 1 > payload.len() {
            *out_len = 0;
            return -1;
        }
        payload[..bytes.len()].copy_from_slice(bytes);
        payload[bytes.len()] = 0;
        *out_len = (bytes.len() + 1) as u32;
        0
    }

    fn op_rmdir(&mut self, flags: i32, payload: &[u8]) -> i32 {
        let rel = match extract_cstr(payload) {
            Some(s) => s,
            None => return -1,
        };
        let root = match self.select_root(rel, flags) {
            Some(r) => r,
            None => return -1,
        };
        let (_, parent_fd, leaf) = match open_parent_dir(&root, rel) {
            Some(t) => t,
            None => return -1,
        };
        if unsafe { sys_fs::unlinkat(parent_fd.raw(), leaf.as_ptr(), sys_fs::AT_REMOVEDIR) } == 0 {
            0
        } else {
            -1
        }
    }

    fn op_access(&mut self, flags: i32, payload: &[u8]) -> i32 {
        let rel = match extract_cstr(payload) {
            Some(s) => s,
            None => return -1,
        };
        let comps = match parse_rel_components(rel) {
            Some(c) => c,
            None => return -1,
        };
        let root = match self.select_root(rel, flags) {
            Some(r) => r,
            None => return -1,
        };
        let mut mode = sys_fs::F_OK;
        if (flags & 1) != 0 {
            mode |= sys_fs::R_OK;
        }
        if (flags & 2) != 0 {
            mode |= sys_fs::W_OK;
        }
        if comps.is_empty() {
            let (_, dir_fd) = match open_dir_nofollow(&root, rel, true) {
                Some(t) => t,
                None => return -1,
            };
            let dot = CString::new(".").unwrap();
            return if unsafe { sys_fs::faccessat(dir_fd.raw(), dot.as_ptr(), mode, 0) } == 0 {
                0
            } else {
                -1
            };
        }
        let (_, parent_fd, leaf) = match open_parent_dir(&root, rel) {
            Some(t) => t,
            None => return -1,
        };
        if is_symlink_at(&parent_fd, &leaf) {
            return -1;
        }
        if unsafe { sys_fs::faccessat(parent_fd.raw(), leaf.as_ptr(), mode, 0) } == 0 {
            0
        } else {
            -1
        }
    }

    fn op_link(&mut self, flags: i32, payload: &[u8]) -> i32 {
        let (old_rel, new_rel) = match extract_two_cstrs(payload) {
            Some(pair) => pair,
            None => return -1,
        };
        let old_root = match self.select_root(old_rel, flags) {
            Some(r) => r,
            None => return -1,
        };
        let new_root = match self.select_root(new_rel, flags) {
            Some(r) => r,
            None => return -1,
        };
        let (_, old_parent, old_leaf) = match open_parent_dir(&old_root, old_rel) {
            Some(t) => t,
            None => return -1,
        };
        let (_, new_parent, new_leaf) = match open_parent_dir(&new_root, new_rel) {
            Some(t) => t,
            None => return -1,
        };
        if unsafe {
            sys_fs::linkat(
                old_parent.raw(),
                old_leaf.as_ptr(),
                new_parent.raw(),
                new_leaf.as_ptr(),
                0,
            )
        } == 0
        {
            0
        } else {
            -1
        }
    }

    fn op_blk_rq(&mut self, payload: &[u8]) -> i32 {
        let mut off = 0usize;
        let hdr_sz = std::mem::size_of::<TeeFsBlkRq>();
        while off < payload.len() {
            if payload.len() - off < hdr_sz {
                return -1;
            }
            let rq = read_blk_rq(&payload[off..off + hdr_sz]);
            off += hdr_sz;
            let fn_len = rq.fn_len as usize;
            let data_len = rq.data_len as usize;
            let total = match fn_len.checked_add(data_len) {
                Some(t) if t <= payload.len() - off => t,
                _ => return -1,
            };
            let fn_slice = &payload[off..off + fn_len];
            let data_slice = &payload[off + fn_len..off + total];
            off += total;

            let rel = match extract_cstr(fn_slice) {
                Some(s) => s,
                None => return -1,
            };
            let root = match self.select_root(rel, rq.flags as i32) {
                Some(r) => r,
                None => return -1,
            };
            let (_, parent_fd, leaf) = match open_parent_dir(&root, rel) {
                Some(t) => t,
                None => return -1,
            };

            match rq.r#type {
                TEE_FS_BLK_WR_DATA => {
                    let raw_fd = unsafe {
                        sys_fs::openat(
                            parent_fd.raw(),
                            leaf.as_ptr(),
                            sys_fs::O_WRONLY
                                | sys_fs::O_CREAT
                                | sys_fs::O_NOFOLLOW
                                | sys_fs::O_CLOEXEC,
                            0o600 as c_uint,
                        )
                    };
                    if raw_fd < 0 {
                        return -1;
                    }
                    let mut file = unsafe { File::from_raw_fd(raw_fd) };
                    if file.write_all(data_slice).is_err()
                        || file.set_len(data_slice.len() as u64).is_err()
                    {
                        return -1;
                    }
                }
                TEE_FS_BLK_WR_META => {
                    let raw_fd = unsafe {
                        sys_fs::openat(
                            parent_fd.raw(),
                            leaf.as_ptr(),
                            sys_fs::O_WRONLY
                                | sys_fs::O_CREAT
                                | sys_fs::O_TRUNC
                                | sys_fs::O_NOFOLLOW
                                | sys_fs::O_CLOEXEC,
                            0o600 as c_uint,
                        )
                    };
                    if raw_fd < 0 {
                        return -1;
                    }
                    let mut file = unsafe { File::from_raw_fd(raw_fd) };
                    let _ = self.env.syncfs(&file);
                    if file.write_all(data_slice).is_err() {
                        return -1;
                    }
                    let _ = self.env.syncfs(&file);
                    drop(file);

                    let flipped = match leaf.to_str().ok().and_then(flip_meta_name) {
                        Some(name) => match CString::new(name) {
                            Ok(c) => c,
                            Err(_) => return -1,
                        },
                        None => return -1,
                    };
                    if unsafe { sys_fs::unlinkat(parent_fd.raw(), flipped.as_ptr(), 0) } != 0
                        && std::io::Error::last_os_error().kind() != std::io::ErrorKind::NotFound
                    {
                        return -1;
                    }
                }
                _ => return -1,
            }
        }
        0
    }

    fn op_rmdir_recur(&mut self, flags: i32, payload: &[u8]) -> i32 {
        let rel = match extract_cstr(payload) {
            Some(s) => s,
            None => return -1,
        };
        let root = match self.select_root(rel, flags) {
            Some(r) => r,
            None => return -1,
        };
        let (_, parent_fd, leaf) = match open_parent_dir(&root, rel) {
            Some(t) => t,
            None => return -1,
        };
        let target_raw = unsafe {
            sys_fs::openat(
                parent_fd.raw(),
                leaf.as_ptr(),
                sys_fs::O_RDONLY | sys_fs::O_DIRECTORY | sys_fs::O_NOFOLLOW | sys_fs::O_CLOEXEC,
                0 as c_uint,
            )
        };
        if target_raw < 0 {
            return -1;
        }
        let target_fd = OwnedDirFd(target_raw);
        let entries = match read_dir_fd(&target_fd) {
            Some(e) => e,
            None => return -1,
        };
        for name in entries {
            if name.starts_with('.') {
                continue;
            }
            let cname = match CString::new(name) {
                Ok(c) => c,
                Err(_) => return -1,
            };
            if unsafe { sys_fs::unlinkat(target_fd.raw(), cname.as_ptr(), 0) } != 0 {
                return -1;
            }
        }
        drop(target_fd);
        if unsafe { sys_fs::unlinkat(parent_fd.raw(), leaf.as_ptr(), sys_fs::AT_REMOVEDIR) } == 0 {
            0
        } else {
            -1
        }
    }

    fn op_link_blocks(&mut self, flags: i32, payload: &[u8]) -> i32 {
        let (old_rel, new_rel) = match extract_two_cstrs(payload) {
            Some(pair) => pair,
            None => return -1,
        };
        let old_root = match self.select_root(old_rel, flags) {
            Some(r) => r,
            None => return -1,
        };
        let new_root = match self.select_root(new_rel, flags) {
            Some(r) => r,
            None => return -1,
        };
        let (_, old_fd) = match open_dir_nofollow(&old_root, old_rel, false) {
            Some(t) => t,
            None => return -1,
        };
        let (_, new_fd) = match open_dir_nofollow(&new_root, new_rel, false) {
            Some(t) => t,
            None => return -1,
        };
        let entries = match read_dir_fd(&old_fd) {
            Some(e) => e,
            None => return -1,
        };
        for name in entries {
            if name.starts_with('.') || name.starts_with('m') {
                continue;
            }
            let cname = match CString::new(name) {
                Ok(c) => c,
                Err(_) => return -1,
            };
            if unsafe {
                sys_fs::linkat(old_fd.raw(), cname.as_ptr(), new_fd.raw(), cname.as_ptr(), 0)
            } != 0
            {
                return -1;
            }
        }
        0
    }
}

fn is_symlink_at(parent_fd: &OwnedDirFd, leaf: &CString) -> bool {
    let mut probe: [std::ffi::c_char; 1] = [0];
    unsafe { sys_fs::readlinkat(parent_fd.raw(), leaf.as_ptr(), probe.as_mut_ptr(), 1) >= 0 }
}

#[cfg(target_os = "macos")]
fn read_dir_fd(dir_fd: &OwnedDirFd) -> Option<Vec<String>> {
    let dup_fd = unsafe { sys_fs::dup(dir_fd.raw()) };
    if dup_fd < 0 {
        return None;
    }
    let dirp = unsafe { sys_fs::fdopendir(dup_fd) };
    if dirp.is_null() {
        unsafe {
            let _ = sys_fs::close(dup_fd);
        }
        return None;
    }
    let mut entries = Vec::new();
    loop {
        let ent = unsafe { sys_fs::readdir(dirp) };
        if ent.is_null() {
            break;
        }
        let namlen = unsafe { (*ent).d_namlen as usize };
        if namlen == 0 || namlen > 1024 {
            continue;
        }
        let bytes = unsafe {
            std::slice::from_raw_parts(std::ptr::addr_of!((*ent).d_name).cast::<u8>(), namlen)
        };
        if let Ok(name) = std::str::from_utf8(bytes) {
            entries.push(name.to_string());
        }
    }
    unsafe {
        let _ = sys_fs::closedir(dirp);
    }
    Some(entries)
}

#[cfg(not(target_os = "macos"))]
fn read_dir_fd(dir_fd: &OwnedDirFd) -> Option<Vec<String>> {
    if unsafe { sys_fs::lseek(dir_fd.raw(), 0, sys_fs::SEEK_SET) } < 0 {
        return None;
    }
    let mut entries = Vec::new();
    let mut buf = [0u8; 8192];
    loop {
        let n = unsafe {
            sys_fs::syscall(
                sys_fs::SYS_GETDENTS64,
                dir_fd.raw(),
                buf.as_mut_ptr(),
                buf.len(),
            )
        };
        if n < 0 {
            return None;
        }
        if n == 0 {
            break;
        }
        let limit = n as usize;
        let mut off = 0usize;
        while off + 19 <= limit {
            let reclen = u16::from_ne_bytes([buf[off + 16], buf[off + 17]]) as usize;
            if reclen < 19 || off + reclen > limit {
                return None;
            }
            let name_field = &buf[off + 19..off + reclen];
            let nul = name_field.iter().position(|&b| b == 0).unwrap_or(name_field.len());
            if let Ok(name) = std::str::from_utf8(&name_field[..nul]) {
                if !name.is_empty() {
                    entries.push(name.to_string());
                }
            }
            off += reclen;
        }
    }
    Some(entries)
}

fn parse_rel_components(rel: &str) -> Option<Vec<&str>> {
    if rel.as_bytes().contains(&0) || rel.starts_with('/') || rel.contains('\\') {
        return None;
    }
    let mut comps = Vec::new();
    for comp in Path::new(rel).components() {
        match comp {
            Component::CurDir => {}
            Component::Normal(seg) => {
                let s = seg.to_str()?;
                if s.is_empty() || s.contains('/') || s.as_bytes().contains(&0) {
                    return None;
                }
                comps.push(s);
            }
            Component::ParentDir | Component::RootDir | Component::Prefix(_) => return None,
        }
    }
    Some(comps)
}

fn open_root_dir(root: &Path) -> Option<(PathBuf, OwnedDirFd)> {
    let canon_root = fs::canonicalize(root).ok()?;
    let croot = CString::new(canon_root.as_os_str().as_bytes()).ok()?;
    let fd = unsafe {
        sys_fs::open(
            croot.as_ptr(),
            sys_fs::O_RDONLY | sys_fs::O_DIRECTORY | sys_fs::O_CLOEXEC,
        )
    };
    if fd < 0 {
        return None;
    }
    Some((canon_root, OwnedDirFd(fd)))
}

fn open_dir_nofollow(root: &Path, rel: &str, allow_root: bool) -> Option<(PathBuf, OwnedDirFd)> {
    let comps = parse_rel_components(rel)?;
    if !allow_root && comps.is_empty() {
        return None;
    }
    let (mut current, mut dir_fd) = open_root_dir(root)?;
    for seg in comps {
        current = current.join(seg);
        if current.as_os_str().len() >= MAX_PATH_BYTES {
            return None;
        }
        let cseg = CString::new(seg).ok()?;
        let next = unsafe {
            sys_fs::openat(
                dir_fd.raw(),
                cseg.as_ptr(),
                sys_fs::O_RDONLY | sys_fs::O_DIRECTORY | sys_fs::O_NOFOLLOW | sys_fs::O_CLOEXEC,
                0 as c_uint,
            )
        };
        if next < 0 {
            return None;
        }
        dir_fd = OwnedDirFd(next);
    }
    Some((current, dir_fd))
}

fn open_parent_dir(root: &Path, rel: &str) -> Option<(PathBuf, OwnedDirFd, CString)> {
    let comps = parse_rel_components(rel)?;
    if comps.is_empty() {
        return None;
    }
    let (mut current, mut dir_fd) = open_root_dir(root)?;
    for seg in &comps[..comps.len() - 1] {
        current = current.join(seg);
        if current.as_os_str().len() >= MAX_PATH_BYTES {
            return None;
        }
        let cseg = CString::new(*seg).ok()?;
        let next = unsafe {
            sys_fs::openat(
                dir_fd.raw(),
                cseg.as_ptr(),
                sys_fs::O_RDONLY | sys_fs::O_DIRECTORY | sys_fs::O_NOFOLLOW | sys_fs::O_CLOEXEC,
                0 as c_uint,
            )
        };
        if next < 0 {
            return None;
        }
        dir_fd = OwnedDirFd(next);
    }
    let leaf_str = *comps.last()?;
    current = current.join(leaf_str);
    if current.as_os_str().len() >= MAX_PATH_BYTES {
        return None;
    }
    let leaf = CString::new(leaf_str).ok()?;
    if is_symlink_at(&dir_fd, &leaf) {
        return None;
    }
    Some((current, dir_fd, leaf))
}

pub fn safe_join(root: &Path, rel: &str) -> Option<PathBuf> {
    let comps = parse_rel_components(rel)?;
    let canon_root = fs::canonicalize(root).ok()?;
    let mut current = canon_root.clone();
    for seg in comps {
        let next = current.join(seg);
        if let Ok(meta) = fs::symlink_metadata(&next) {
            if meta.file_type().is_symlink() {
                return None;
            }
        }
        current = next;
    }
    if !current.starts_with(&canon_root) {
        return None;
    }
    if current.as_os_str().len() >= MAX_PATH_BYTES {
        return None;
    }
    Some(current)
}

fn flip_meta_name(name: &str) -> Option<String> {
    let mut s = name.to_string();
    let last = s.pop()?;
    let swapped = match last {
        '0' => '1',
        '1' => '0',
        _ => return None,
    };
    s.push(swapped);
    Some(s)
}

fn extract_cstr(slice: &[u8]) -> Option<&str> {
    let nul = slice.iter().position(|&b| b == 0)?;
    std::str::from_utf8(&slice[..nul]).ok()
}

fn extract_two_cstrs(slice: &[u8]) -> Option<(&str, &str)> {
    let nul1 = slice.iter().position(|&b| b == 0)?;
    let s1 = std::str::from_utf8(&slice[..nul1]).ok()?;
    let rest = slice.get(nul1 + 1..)?;
    let s2 = extract_cstr(rest)?;
    Some((s1, s2))
}

fn read_fs_hdr(buf: &[u8]) -> TeeFsRpc {
    TeeFsRpc {
        op: i32::from_le_bytes([buf[0], buf[1], buf[2], buf[3]]),
        flags: i32::from_le_bytes([buf[4], buf[5], buf[6], buf[7]]),
        arg: i32::from_le_bytes([buf[8], buf[9], buf[10], buf[11]]),
        fd: i32::from_le_bytes([buf[12], buf[13], buf[14], buf[15]]),
        len: u32::from_le_bytes([buf[16], buf[17], buf[18], buf[19]]),
        res: i32::from_le_bytes([buf[20], buf[21], buf[22], buf[23]]),
    }
}

fn write_fs_hdr(buf: &mut [u8], hdr: &TeeFsRpc) {
    buf[0..4].copy_from_slice(&hdr.op.to_le_bytes());
    buf[4..8].copy_from_slice(&hdr.flags.to_le_bytes());
    buf[8..12].copy_from_slice(&hdr.arg.to_le_bytes());
    buf[12..16].copy_from_slice(&hdr.fd.to_le_bytes());
    buf[16..20].copy_from_slice(&hdr.len.to_le_bytes());
    buf[20..24].copy_from_slice(&hdr.res.to_le_bytes());
}

fn read_blk_rq(buf: &[u8]) -> TeeFsBlkRq {
    TeeFsBlkRq {
        r#type: u32::from_le_bytes([buf[0], buf[1], buf[2], buf[3]]),
        flags: u32::from_le_bytes([buf[4], buf[5], buf[6], buf[7]]),
        pad: u64::from_le_bytes([
            buf[8], buf[9], buf[10], buf[11], buf[12], buf[13], buf[14], buf[15],
        ]),
        fn_len: u32::from_le_bytes([buf[16], buf[17], buf[18], buf[19]]),
        data_len: u32::from_le_bytes([buf[20], buf[21], buf[22], buf[23]]),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::unix::fs::symlink;
    use std::sync::atomic::{AtomicUsize, Ordering};

    static COUNTER: AtomicUsize = AtomicUsize::new(0);

    fn temp_tree() -> (PathBuf, PathBuf, PathBuf, PathBuf) {
        let id = COUNTER.fetch_add(1, Ordering::Relaxed);
        let base = std::env::temp_dir().join(format!(
            "mindone_teed_fs_{}_{}",
            std::process::id(),
            id
        ));
        let _ = fs::remove_dir_all(&base);
        let data = base.join("data");
        let prot = base.join("prot");
        let prebuilt = base.join("prebuilt");
        fs::create_dir_all(&data).unwrap();
        fs::create_dir_all(&prot).unwrap();
        fs::create_dir_all(&prebuilt).unwrap();
        (base, data, prot, prebuilt)
    }

    fn make_buf(hdr: TeeFsRpc, payload: &[u8], cap: usize) -> Vec<u8> {
        let mut buf = vec![0u8; 24 + cap.max(payload.len())];
        write_fs_hdr(&mut buf, &hdr);
        buf[24..24 + payload.len()].copy_from_slice(payload);
        buf
    }

    #[test]
    fn route_data_prot_prebuilt_and_reject_traversal() {
        let (base, data, prot, prebuilt) = temp_tree();
        let outside = base.join("outside.txt");
        fs::write(&outside, b"secret").unwrap();
        symlink(&outside, data.join("escape_link")).unwrap();

        let mut ree = ReeFs::new(
            data.clone(),
            Some(prot.clone()),
            Some(prebuilt.clone()),
            false,
            StdFsEnv,
        );

        let p_data = ree.resolve_path("normal/file", 0).unwrap();
        assert!(p_data.starts_with(fs::canonicalize(&data).unwrap()));

        let p_prot_flag = ree.resolve_path("any/file", TEE_FS_FLAG_PROT).unwrap();
        assert!(p_prot_flag.starts_with(fs::canonicalize(&prot).unwrap()));

        let p_pre = ree.resolve_path("pre/file", TEE_FS_FLAG_PREBUILT).unwrap();
        assert!(p_pre.starts_with(fs::canonicalize(&prebuilt).unwrap()));

        let gk = format!(
            "{}/0/meta.0",
            std::str::from_utf8(FRP_GATEKEEPER_PREFIX).unwrap()
        );
        let p_gk = ree.resolve_path(&gk, 0).unwrap();
        assert!(p_gk.starts_with(fs::canonicalize(&prot).unwrap()));

        let mut ree_nofrp = ReeFs::new(
            data.clone(),
            Some(prot.clone()),
            Some(prebuilt.clone()),
            true,
            StdFsEnv,
        );
        let p_gk_nofrp = ree_nofrp.resolve_path(&gk, 0).unwrap();
        assert!(p_gk_nofrp.starts_with(fs::canonicalize(&data).unwrap()));

        assert!(ree.resolve_path("/etc/passwd", 0).is_none());
        assert!(ree.resolve_path("../outside.txt", 0).is_none());
        assert!(ree.resolve_path("sub/../../outside.txt", 0).is_none());
        assert!(ree.resolve_path("escape_link", 0).is_none());
        assert!(ree.resolve_path("bad\\path", 0).is_none());

        let _ = fs::remove_dir_all(&base);
    }

    #[test]
    fn full_sfs_lifecycle_and_atomic_blk_rq() {
        let (base, data, prot, prebuilt) = temp_tree();
        let mut ree = ReeFs::new(data.clone(), Some(prot), Some(prebuilt), false, StdFsEnv);

        let mut mk = make_buf(
            TeeFsRpc {
                op: TEE_FS_MKDIR,
                flags: 3,
                ..Default::default()
            },
            b"dir0\0",
            64,
        );
        assert_eq!(ree.process(&mut mk), 0);

        let mut acc = make_buf(
            TeeFsRpc {
                op: TEE_FS_ACCESS,
                flags: 3,
                ..Default::default()
            },
            b"dir0\0",
            64,
        );
        assert_eq!(ree.process(&mut acc), 0);

        let open_flags = (2 << 1) | 0x08;
        let mut op = make_buf(
            TeeFsRpc {
                op: TEE_FS_OPEN,
                flags: open_flags,
                ..Default::default()
            },
            b"dir0/obj\0",
            64,
        );
        let fd = ree.process(&mut op);
        assert!(fd >= 10);
        assert_eq!(read_fs_hdr(&op).fd, fd);

        let mut wr = make_buf(
            TeeFsRpc {
                op: TEE_FS_WRITE,
                flags: 1,
                fd,
                len: 10,
                ..Default::default()
            },
            b"0123456789",
            64,
        );
        assert_eq!(ree.process(&mut wr), 10);

        let mut tr = make_buf(
            TeeFsRpc {
                op: TEE_FS_TRUNC,
                arg: 6,
                fd,
                ..Default::default()
            },
            &[],
            16,
        );
        assert_eq!(ree.process(&mut tr), 0);

        let mut sk = make_buf(
            TeeFsRpc {
                op: TEE_FS_SEEK,
                flags: 1,
                arg: 0,
                fd,
                ..Default::default()
            },
            &[],
            16,
        );
        assert_eq!(ree.process(&mut sk), 0);

        let mut rd = make_buf(
            TeeFsRpc {
                op: TEE_FS_READ,
                fd,
                len: 16,
                ..Default::default()
            },
            &[],
            64,
        );
        assert_eq!(ree.process(&mut rd), 6);
        assert_eq!(&rd[24..30], b"012345");

        let mut cl = make_buf(
            TeeFsRpc {
                op: TEE_FS_CLOSE,
                fd,
                ..Default::default()
            },
            &[],
            16,
        );
        assert_eq!(ree.process(&mut cl), 0);

        let mut ln = make_buf(
            TeeFsRpc {
                op: TEE_FS_LINK,
                ..Default::default()
            },
            b"dir0/obj\0dir0/obj_hl\0",
            64,
        );
        assert_eq!(ree.process(&mut ln), 0);

        let mut rn = make_buf(
            TeeFsRpc {
                op: TEE_FS_RENAME,
                ..Default::default()
            },
            b"dir0/obj_hl\0dir0/blk1\0",
            64,
        );
        assert_eq!(ree.process(&mut rn), 0);

        let mut mk2 = make_buf(
            TeeFsRpc {
                op: TEE_FS_MKDIR,
                flags: 3,
                ..Default::default()
            },
            b"dir1\0",
            64,
        );
        assert_eq!(ree.process(&mut mk2), 0);

        let mut blk_payload = Vec::new();
        let append_rq = |out: &mut Vec<u8>, ty: u32, name: &[u8], body: &[u8]| {
            out.extend_from_slice(&ty.to_le_bytes());
            out.extend_from_slice(&0u32.to_le_bytes());
            out.extend_from_slice(&0u64.to_le_bytes());
            out.extend_from_slice(&(name.len() as u32).to_le_bytes());
            out.extend_from_slice(&(body.len() as u32).to_le_bytes());
            out.extend_from_slice(name);
            out.extend_from_slice(body);
        };
        append_rq(&mut blk_payload, TEE_FS_BLK_WR_DATA, b"dir0/block0\0", b"DATA0");
        append_rq(&mut blk_payload, TEE_FS_BLK_WR_META, b"dir0/meta.0\0", b"META0");
        let mut brq = make_buf(
            TeeFsRpc {
                op: TEE_FS_BLK_RQ,
                len: blk_payload.len() as u32,
                ..Default::default()
            },
            &blk_payload,
            blk_payload.len(),
        );
        assert_eq!(ree.process(&mut brq), 0);
        assert_eq!(fs::read(data.join("dir0/meta.0")).unwrap(), b"META0");

        let mut blk2 = Vec::new();
        append_rq(&mut blk2, TEE_FS_BLK_WR_META, b"dir0/meta.1\0", b"META1");
        let mut brq2 = make_buf(
            TeeFsRpc {
                op: TEE_FS_BLK_RQ,
                len: blk2.len() as u32,
                ..Default::default()
            },
            &blk2,
            blk2.len(),
        );
        assert_eq!(ree.process(&mut brq2), 0);
        assert!(!data.join("dir0/meta.0").exists());
        assert_eq!(fs::read(data.join("dir0/meta.1")).unwrap(), b"META1");

        let mut lb = make_buf(
            TeeFsRpc {
                op: TEE_FS_LINK_BLOCKS,
                ..Default::default()
            },
            b"dir0\0dir1\0",
            64,
        );
        assert_eq!(ree.process(&mut lb), 0);
        assert!(data.join("dir1/block0").exists());
        assert!(!data.join("dir1/meta.1").exists());

        let mut od = make_buf(
            TeeFsRpc {
                op: TEE_FS_OPENDIR,
                ..Default::default()
            },
            b"dir1\0",
            64,
        );
        let dh = ree.process(&mut od);
        assert!(dh >= 1);
        let mut names = Vec::new();
        loop {
            let mut rdir = make_buf(
                TeeFsRpc {
                    op: TEE_FS_READDIR,
                    arg: dh,
                    ..Default::default()
                },
                &[],
                256,
            );
            if ree.process(&mut rdir) != 0 {
                assert_eq!(read_fs_hdr(&rdir).len, 0);
                break;
            }
            let h = read_fs_hdr(&rdir);
            let s = extract_cstr(&rdir[24..24 + h.len as usize]).unwrap();
            names.push(s.to_string());
        }
        assert!(names.contains(&"block0".to_string()));
        let mut cd = make_buf(
            TeeFsRpc {
                op: TEE_FS_CLOSEDIR,
                arg: dh,
                ..Default::default()
            },
            &[],
            16,
        );
        assert_eq!(ree.process(&mut cd), 0);

        let mut rmr = make_buf(
            TeeFsRpc {
                op: TEE_FS_RMDIR_RECUR,
                ..Default::default()
            },
            b"dir0\0",
            64,
        );
        assert_eq!(ree.process(&mut rmr), 0);
        assert!(!data.join("dir0").exists());

        let _ = fs::remove_dir_all(&base);
    }

    #[test]
    fn rejects_multibyte_utf8_panic_root_self_delete_and_symlinks() {
        let (base, data, prot, prebuilt) = temp_tree();
        fs::write(data.join("inside.txt"), b"ok").unwrap();
        fs::create_dir_all(data.join("real_dir")).unwrap();
        fs::write(data.join("real_dir/item"), b"x").unwrap();
        symlink(data.join("inside.txt"), data.join("internal_file_link")).unwrap();
        symlink(data.join("real_dir"), data.join("internal_dir_link")).unwrap();
        let outside = base.join("outside_secret");
        fs::write(&outside, b"secret").unwrap();
        symlink(&outside, data.join("escape_link")).unwrap();

        let mut ree = ReeFs::new(
            data.clone(),
            Some(prot),
            Some(prebuilt),
            false,
            StdFsEnv,
        );

        let utf8_split = format!("{}\u{00E9}/obj", "a".repeat(31));
        assert!(ree.resolve_path(&utf8_split, 0).is_some());
        let utf8_jp = format!("{}/obj", "\u{3042}".repeat(15));
        assert!(ree.resolve_path(&utf8_jp, 0).is_some());

        assert!(ree.resolve_path("internal_file_link", 0).is_none());
        assert!(ree.resolve_path("internal_dir_link/item", 0).is_none());
        assert!(ree.resolve_path("escape_link", 0).is_none());

        for target in [b".\0".as_slice(), b"\0".as_slice(), b"./.\0".as_slice()] {
            let mut open_req = make_buf(
                TeeFsRpc {
                    op: TEE_FS_OPEN,
                    flags: (2 << 1) | 0x08,
                    ..Default::default()
                },
                target,
                64,
            );
            assert_eq!(ree.process(&mut open_req), -1);

            let mut unlink_req = make_buf(
                TeeFsRpc {
                    op: TEE_FS_UNLINK,
                    ..Default::default()
                },
                target,
                64,
            );
            assert_eq!(ree.process(&mut unlink_req), -1);

            let mut rmdir_req = make_buf(
                TeeFsRpc {
                    op: TEE_FS_RMDIR,
                    ..Default::default()
                },
                target,
                64,
            );
            assert_eq!(ree.process(&mut rmdir_req), -1);

            let mut rmdir_rec = make_buf(
                TeeFsRpc {
                    op: TEE_FS_RMDIR_RECUR,
                    ..Default::default()
                },
                target,
                64,
            );
            assert_eq!(ree.process(&mut rmdir_rec), -1);

            let mut rename_payload = Vec::new();
            rename_payload.extend_from_slice(target);
            rename_payload.extend_from_slice(b"moved\0");
            let mut rename_req = make_buf(
                TeeFsRpc {
                    op: TEE_FS_RENAME,
                    ..Default::default()
                },
                &rename_payload,
                64,
            );
            assert_eq!(ree.process(&mut rename_req), -1);
        }
        assert!(data.is_dir());
        assert!(data.join("inside.txt").exists());

        for sym in [
            b"internal_file_link\0".as_slice(),
            b"internal_dir_link/item\0".as_slice(),
            b"escape_link\0".as_slice(),
        ] {
            let mut open_sym = make_buf(
                TeeFsRpc {
                    op: TEE_FS_OPEN,
                    flags: 0,
                    ..Default::default()
                },
                sym,
                64,
            );
            assert_eq!(ree.process(&mut open_sym), -1);

            let mut unlink_sym = make_buf(
                TeeFsRpc {
                    op: TEE_FS_UNLINK,
                    ..Default::default()
                },
                sym,
                64,
            );
            assert_eq!(ree.process(&mut unlink_sym), -1);
        }

        let mut rmdir_sym = make_buf(
            TeeFsRpc {
                op: TEE_FS_RMDIR_RECUR,
                ..Default::default()
            },
            b"internal_dir_link\0",
            64,
        );
        assert_eq!(ree.process(&mut rmdir_sym), -1);
        assert!(data.join("real_dir/item").exists());
        assert!(outside.exists());

        let _ = fs::remove_dir_all(&base);
    }
}
