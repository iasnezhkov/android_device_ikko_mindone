// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use std::ffi::CString;
use std::io;
use std::os::unix::net::{UnixListener, UnixStream};
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant};

use mindone_epdg_wod_core::backoff::BackoffConfig;
use mindone_epdg_wod_core::engine::{EpdgWodEngine, OutboundFrame, ViciBackend};
use mindone_epdg_wod_core::vici::{
    parse_sa_event, EpdgConnConfig, ViciClient, ViciError, ViciSaEvent, ViciSection,
    DEFAULT_VICI_SOCKET,
};
use mindone_epdg_wod_core::wire::{
    ChannelTarget, CommandSplitter, WoaCommand, WoaFrame, WoaResponse, CCCI_WOA_DEVICE,
};
use mindone_epdg_wod_core::xfrm_netlink::XfrmNetdevOps;
#[cfg(not(any(target_os = "android", target_os = "linux")))]
use mindone_epdg_wod_core::xfrm_netlink::{NetlinkError, PolicyRuleSpec};

#[cfg(any(target_os = "android", target_os = "linux"))]
use mindone_epdg_wod_core::wire::{CCCI_IOC_GET_MD_STATE, MD_STATE_READY};
#[cfg(any(target_os = "android", target_os = "linux"))]
use mindone_epdg_wod_core::xfrm_netlink::NetlinkXfrmManager;

const OPEN_RETRY_MS: u64 = 500;
const HANDSHAKE_POLL_WAIT_MS: libc::c_int = 250;
const IDLE_POLL_WAIT_MS: libc::c_int = 1000;
const POLL_WAIT_FOREVER: libc::c_int = -1;
const HANDSHAKE_POLL_INTERVAL_SECS: u64 = 1;

static STOP_REQUESTED: AtomicBool = AtomicBool::new(false);

extern "C" fn handle_signal(_sig: libc::c_int) {
    STOP_REQUESTED.store(true, Ordering::SeqCst);
}

#[cfg(target_os = "android")]
extern "C" {
    fn __android_log_write(
        prio: libc::c_int,
        tag: *const libc::c_char,
        text: *const libc::c_char,
    ) -> libc::c_int;
}

fn log_info(msg: &str) {
    #[cfg(target_os = "android")]
    {
        if let (Ok(tag), Ok(text)) = (CString::new("epdg_wod_open"), CString::new(msg)) {
            unsafe {
                __android_log_write(4, tag.as_ptr(), text.as_ptr());
            }
        }
    }
    #[cfg(not(target_os = "android"))]
    {
        let _ = msg;
    }
}

struct CcciWoaDevice {
    fd: libc::c_int,
}

impl CcciWoaDevice {
    fn open_with_retry(path: &str) -> io::Result<Self> {
        let c_path = CString::new(path)
            .map_err(|_| io::Error::new(io::ErrorKind::InvalidInput, "invalid device path"))?;
        loop {
            if STOP_REQUESTED.load(Ordering::SeqCst) {
                return Err(io::Error::new(io::ErrorKind::Interrupted, "stop requested"));
            }
            let fd = unsafe {
                libc::open(
                    c_path.as_ptr(),
                    libc::O_RDWR | libc::O_NONBLOCK | libc::O_CLOEXEC,
                )
            };
            if fd >= 0 {
                return Ok(Self { fd });
            }
            let err = io::Error::last_os_error();
            match err.raw_os_error() {
                Some(libc::ENOENT)
                | Some(libc::EBUSY)
                | Some(libc::EAGAIN)
                | Some(libc::EINTR)
                | Some(libc::EACCES) => {
                    std::thread::sleep(Duration::from_millis(OPEN_RETRY_MS));
                }
                _ => return Err(err),
            }
        }
    }

    #[cfg(target_os = "android")]
    fn wait_md_ready(&self) {
        while !STOP_REQUESTED.load(Ordering::SeqCst) {
            let mut state: libc::c_int = 0;
            let rc = unsafe {
                libc::ioctl(
                    self.fd,
                    CCCI_IOC_GET_MD_STATE as libc::c_int,
                    &raw mut state,
                )
            };
            if rc == 0 && state == MD_STATE_READY {
                return;
            }
            std::thread::sleep(Duration::from_millis(OPEN_RETRY_MS));
        }
    }

    #[cfg(target_os = "linux")]
    fn wait_md_ready(&self) {
        while !STOP_REQUESTED.load(Ordering::SeqCst) {
            let mut state: libc::c_int = 0;
            let rc = unsafe {
                libc::ioctl(
                    self.fd,
                    CCCI_IOC_GET_MD_STATE as libc::c_ulong,
                    &raw mut state,
                )
            };
            if rc == 0 && state == MD_STATE_READY {
                return;
            }
            std::thread::sleep(Duration::from_millis(OPEN_RETRY_MS));
        }
    }

    #[cfg(not(any(target_os = "android", target_os = "linux")))]
    fn wait_md_ready(&self) {}

    fn read_nonblock(&self, buf: &mut [u8]) -> io::Result<usize> {
        let n = unsafe {
            libc::read(
                self.fd,
                buf.as_mut_ptr().cast::<libc::c_void>(),
                buf.len(),
            )
        };
        if n < 0 {
            Err(io::Error::last_os_error())
        } else {
            Ok(n as usize)
        }
    }

    fn write_all(&self, buf: &[u8]) -> io::Result<()> {
        write_fd_all_with_poll(self.fd, buf, 2000)
    }
}

fn write_fd_all_with_poll(fd: libc::c_int, buf: &[u8], timeout_ms: i32) -> io::Result<()> {
    let deadline = Instant::now() + Duration::from_millis(timeout_ms.max(1) as u64);
    let mut off = 0usize;
    while off < buf.len() {
        let n = unsafe {
            libc::write(
                fd,
                buf[off..].as_ptr().cast::<libc::c_void>(),
                buf.len() - off,
            )
        };
        if n > 0 {
            off += n as usize;
            continue;
        }
        if n == 0 {
            return Err(io::Error::new(io::ErrorKind::WriteZero, "zero write"));
        }
        let err = io::Error::last_os_error();
        if err.kind() == io::ErrorKind::Interrupted {
            continue;
        }
        if err.kind() == io::ErrorKind::WouldBlock {
            let Some(rem) = deadline.checked_duration_since(Instant::now()) else {
                return Err(io::Error::new(io::ErrorKind::TimedOut, "write poll timeout"));
            };
            if rem.is_zero() {
                return Err(io::Error::new(io::ErrorKind::TimedOut, "write poll timeout"));
            }
            let mut pfd = libc::pollfd {
                fd,
                events: libc::POLLOUT,
                revents: 0,
            };
            let poll_ms = rem.as_millis().min(i32::MAX as u128) as libc::c_int;
            let prc = unsafe { libc::poll(&raw mut pfd, 1, poll_ms) };
            if prc > 0 {
                if (pfd.revents & (libc::POLLERR | libc::POLLHUP | libc::POLLNVAL)) != 0
                    && (pfd.revents & libc::POLLOUT) == 0
                {
                    return Err(io::Error::new(io::ErrorKind::BrokenPipe, "peer closed"));
                }
                continue;
            }
            if prc == 0 {
                return Err(io::Error::new(io::ErrorKind::TimedOut, "write poll timeout"));
            }
            let perr = io::Error::last_os_error();
            if perr.kind() == io::ErrorKind::Interrupted {
                continue;
            }
            return Err(perr);
        }
        return Err(err);
    }
    Ok(())
}

impl Drop for CcciWoaDevice {
    fn drop(&mut self) {
        if self.fd >= 0 {
            unsafe {
                libc::close(self.fd);
            }
        }
    }
}

struct LazyViciBackend {
    socket_path: String,
    client: Option<ViciClient<UnixStream>>,
}

const CA_CERT_DIRS: &[&str] = &[
    "/vendor/etc/ipsec/ipsec.d/carrier_cacerts",
    "/system/etc/security/cacerts",
    "/apex/com.android.conscrypt/cacerts",
];
const MAX_CA_CERT_BYTES: u64 = 65535;

fn load_trusted_ca_certs(client: &mut ViciClient<UnixStream>) -> Result<usize, ViciError> {
    let mut loaded = 0usize;
    for dir in CA_CERT_DIRS {
        let Ok(entries) = std::fs::read_dir(dir) else {
            continue;
        };
        for entry in entries.flatten() {
            let path = entry.path();
            let Ok(meta) = std::fs::metadata(&path) else {
                continue;
            };
            if !meta.is_file() || meta.len() == 0 || meta.len() > MAX_CA_CERT_BYTES {
                continue;
            }
            let Ok(bytes) = std::fs::read(&path) else {
                continue;
            };
            match client.load_cert(&bytes) {
                Ok(()) => loaded += 1,
                Err(ViciError::Io(e)) => return Err(ViciError::Io(e)),
                Err(_) => {}
            }
        }
    }
    Ok(loaded)
}

impl LazyViciBackend {
    fn new(socket_path: impl Into<String>) -> Self {
        Self {
            socket_path: socket_path.into(),
            client: None,
        }
    }

    fn raw_fd(&self) -> Option<libc::c_int> {
        self.client.as_ref().map(ViciClient::raw_fd)
    }

    fn ensure_connected(&mut self) -> Result<&mut ViciClient<UnixStream>, ViciError> {
        if self.client.is_none() {
            let mut c = ViciClient::connect(&self.socket_path)?;
            let loaded = load_trusted_ca_certs(&mut c)?;
            log_info(&format!("vici connected; loaded {loaded} trusted CA certs"));
            c.register_event("ike-updown")?;
            c.register_event("child-updown")?;
            c.register_event("ike-rekey")?;
            self.client = Some(c);
        }
        Ok(self.client.as_mut().unwrap())
    }
}

impl ViciBackend for LazyViciBackend {
    fn register_events(&mut self) -> Result<(), ViciError> {
        let _ = self.ensure_connected()?;
        Ok(())
    }

    fn load_conn(&mut self, cfg: &EpdgConnConfig) -> Result<(), ViciError> {
        let res = self.ensure_connected()?.load_conn(cfg);
        if matches!(res, Err(ViciError::Io(_))) {
            self.client = None;
        }
        res
    }

    fn unload_conn(&mut self, name: &str) -> Result<(), ViciError> {
        let res = self.ensure_connected()?.unload_conn(name);
        if matches!(res, Err(ViciError::Io(_))) {
            self.client = None;
        }
        res
    }

    fn initiate(
        &mut self,
        ike: &str,
        child: &str,
        timeout_ms: i32,
    ) -> Result<ViciSection, ViciError> {
        let res = self.ensure_connected()?.initiate(ike, child, timeout_ms);
        if matches!(res, Err(ViciError::Io(_))) {
            self.client = None;
        }
        res
    }

    fn terminate(
        &mut self,
        ike: Option<&str>,
        child: Option<&str>,
        force: bool,
    ) -> Result<ViciSection, ViciError> {
        let res = self.ensure_connected()?.terminate(ike, child, force);
        if matches!(res, Err(ViciError::Io(_))) {
            self.client = None;
        }
        res
    }

    fn list_sas(&mut self, ike: Option<&str>) -> Result<ViciSection, ViciError> {
        let res = self.ensure_connected()?.list_sas(ike);
        if matches!(res, Err(ViciError::Io(_))) {
            self.client = None;
        }
        res
    }

    fn poll_event(&mut self) -> Result<Option<ViciSaEvent>, ViciError> {
        let Some(c) = self.client.as_mut() else {
            return Ok(None);
        };
        loop {
            match c.try_poll_event() {
                Ok(Some((name, msg))) => {
                    if let Some(ev) = parse_sa_event(&name, &msg) {
                        return Ok(Some(ev));
                    }
                }
                Ok(None) => return Ok(None),
                Err(e) => {
                    self.client = None;
                    return Err(e);
                }
            }
        }
    }
}

#[cfg(not(any(target_os = "android", target_os = "linux")))]
struct NoopXfrm;

#[cfg(not(any(target_os = "android", target_os = "linux")))]
impl XfrmNetdevOps for NoopXfrm {
    fn create_xfrm_link(
        &mut self,
        _ifname: &str,
        _if_id: u32,
        _phys_ifname: Option<&str>,
    ) -> Result<u32, NetlinkError> {
        Ok(1)
    }
    fn delete_xfrm_link(&mut self, _ifname: &str) -> Result<(), NetlinkError> {
        Ok(())
    }
    fn set_link_up_mtu(&mut self, _ifindex: u32, _mtu: u32) -> Result<(), NetlinkError> {
        Ok(())
    }
    fn add_address(
        &mut self,
        _ifindex: u32,
        _addr: std::net::IpAddr,
        _prefix_len: u8,
    ) -> Result<(), NetlinkError> {
        Ok(())
    }
    fn add_default_route(
        &mut self,
        _ifindex: u32,
        _table: u32,
        _family: u8,
    ) -> Result<(), NetlinkError> {
        Ok(())
    }
    fn add_policy_rule(&mut self, _spec: &PolicyRuleSpec) -> Result<(), NetlinkError> {
        Ok(())
    }
    fn delete_policy_rule(&mut self, _spec: &PolicyRuleSpec) -> Result<(), NetlinkError> {
        Ok(())
    }
}

fn android_init_socket(name: &str) -> Option<UnixListener> {
    use std::os::fd::FromRawFd;
    let env_key = format!("ANDROID_SOCKET_{name}");
    let fd = std::env::var(&env_key).ok()?.parse::<libc::c_int>().ok()?;
    let listener = unsafe { UnixListener::from_raw_fd(fd) };
    let _ = listener.set_nonblocking(true);
    Some(listener)
}

const MAX_SIM_PEERS: usize = 8;

struct SimPeer {
    id: u64,
    stream: UnixStream,
    splitter: CommandSplitter,
}

struct SimPeerPool {
    next_id: u64,
    peers: Vec<SimPeer>,
}

impl SimPeerPool {
    fn new() -> Self {
        Self {
            next_id: 1,
            peers: Vec::new(),
        }
    }

    fn poll(&mut self, listener: &Option<UnixListener>) -> Vec<(u64, String)> {
        use std::io::Read;
        if let Some(l) = listener.as_ref() {
            while self.peers.len() < MAX_SIM_PEERS {
                match l.accept() {
                    Ok((stream, _)) => {
                        let _ = stream.set_nonblocking(true);
                        let id = self.next_id;
                        self.next_id = self.next_id.wrapping_add(1).max(1);
                        self.peers.push(SimPeer {
                            id,
                            stream,
                            splitter: CommandSplitter::new(),
                        });
                    }
                    Err(_) => break,
                }
            }
        }
        let mut frames = Vec::new();
        let mut closed_ids = Vec::new();
        let mut buf = [0u8; 2048];
        for peer in &mut self.peers {
            match peer.stream.read(&mut buf) {
                Ok(0) => closed_ids.push(peer.id),
                Ok(n) => {
                    if let Ok(list) = peer.splitter.push(&buf[..n]) {
                        for raw in list {
                            frames.push((peer.id, raw));
                        }
                    } else {
                        closed_ids.push(peer.id);
                    }
                }
                Err(e)
                    if e.kind() == io::ErrorKind::WouldBlock
                        || e.kind() == io::ErrorKind::Interrupted => {}
                Err(_) => closed_ids.push(peer.id),
            }
        }
        if !closed_ids.is_empty() {
            self.peers.retain(|p| !closed_ids.contains(&p.id));
        }
        frames
    }

    fn write_to_peer(&mut self, peer_id: u64, raw: &[u8]) {
        use std::os::fd::AsRawFd;
        if let Some(pos) = self.peers.iter().position(|p| p.id == peer_id) {
            let fd = self.peers[pos].stream.as_raw_fd();
            if write_fd_all_with_poll(fd, raw, 1000).is_err() {
                self.peers.remove(pos);
            }
        }
    }
}

fn dispatch_outbound<V: ViciBackend, X: XfrmNetdevOps>(
    engine: &mut EpdgWodEngine<V, X>,
    ccci: &CcciWoaDevice,
    ipsec_peer: &mut Option<UnixStream>,
    sim_peers: &mut SimPeerPool,
    action_peer: &mut Option<UnixStream>,
    frames: Vec<OutboundFrame>,
) {
    use std::os::fd::AsRawFd;
    for out in frames {
        let raw = out.frame.encode_nul();
        match out.target {
            ChannelTarget::CcciWoa => {
                if let Err(e) = ccci.write_all(&raw) {
                    log_info(&format!("ccci_woa write failed: {e}"));
                    if let WoaFrame::Command(WoaCommand::WoSimEauth { sim_id, .. }) = out.frame {
                        engine.cancel_pending_eauth(sim_id, out.sim_peer_id);
                        let err_rsp = WoaFrame::Response(WoaResponse::IpsecEauth {
                            status: -1,
                            len: 0,
                            resp_hex: String::new(),
                        })
                        .encode_nul();
                        if let Some(peer_id) = out.sim_peer_id {
                            sim_peers.write_to_peer(peer_id, &err_rsp);
                        } else if let Some(peer) = ipsec_peer.as_ref() {
                            if write_fd_all_with_poll(peer.as_raw_fd(), &err_rsp, 1000).is_err() {
                                *ipsec_peer = None;
                            }
                        }
                    }
                }
            }
            ChannelTarget::IpsecSocket => {
                if let Some(peer) = ipsec_peer.as_ref() {
                    if write_fd_all_with_poll(peer.as_raw_fd(), &raw, 1000).is_err() {
                        *ipsec_peer = None;
                    }
                }
            }
            ChannelTarget::SimSocket => {
                if let Some(peer_id) = out.sim_peer_id {
                    sim_peers.write_to_peer(peer_id, &raw);
                }
            }
            ChannelTarget::ActionSocket => {
                if let Some(peer) = action_peer.as_ref() {
                    if write_fd_all_with_poll(peer.as_raw_fd(), &raw, 1000).is_err() {
                        *action_peer = None;
                    }
                }
            }
        }
    }
}

fn poll_unix_peer(
    listener: &Option<UnixListener>,
    peer: &mut Option<UnixStream>,
    splitter: &mut CommandSplitter,
) -> Vec<String> {
    use std::io::Read;
    if let Some(l) = listener.as_ref() {
        if let Ok((stream, _)) = l.accept() {
            let _ = stream.set_nonblocking(true);
            *peer = Some(stream);
            splitter.clear();
        }
    }
    let Some(s) = peer.as_mut() else {
        return Vec::new();
    };
    let mut buf = [0u8; 2048];
    match s.read(&mut buf) {
        Ok(0) => {
            *peer = None;
            splitter.clear();
            Vec::new()
        }
        Ok(n) => splitter.push(&buf[..n]).unwrap_or_default(),
        Err(e) if e.kind() == io::ErrorKind::WouldBlock || e.kind() == io::ErrorKind::Interrupted => {
            Vec::new()
        }
        Err(_) => {
            *peer = None;
            splitter.clear();
            Vec::new()
        }
    }
}

fn wait_for_events(
    ccci_fd: libc::c_int,
    action_listener: &Option<UnixListener>,
    action_peer: &Option<UnixStream>,
    sim_listener: &Option<UnixListener>,
    sim_peers: &SimPeerPool,
    ipsec_listener: &Option<UnixListener>,
    ipsec_peer: &Option<UnixStream>,
    vici_fd: Option<libc::c_int>,
    timeout_ms: libc::c_int,
) {
    use std::os::fd::AsRawFd;
    let mut pfds = Vec::with_capacity(16);
    let mut push_fd = |fd: libc::c_int| {
        if fd >= 0 {
            pfds.push(libc::pollfd {
                fd,
                events: libc::POLLIN,
                revents: 0,
            });
        }
    };
    push_fd(ccci_fd);
    if let Some(l) = action_listener.as_ref() {
        push_fd(l.as_raw_fd());
    }
    if let Some(s) = action_peer.as_ref() {
        push_fd(s.as_raw_fd());
    }
    if sim_peers.peers.len() < MAX_SIM_PEERS {
        if let Some(l) = sim_listener.as_ref() {
            push_fd(l.as_raw_fd());
        }
    }
    for peer in &sim_peers.peers {
        push_fd(peer.stream.as_raw_fd());
    }
    if let Some(l) = ipsec_listener.as_ref() {
        push_fd(l.as_raw_fd());
    }
    if let Some(s) = ipsec_peer.as_ref() {
        push_fd(s.as_raw_fd());
    }
    if let Some(fd) = vici_fd {
        push_fd(fd);
    }
    if pfds.is_empty() {
        let sleep_ms = if timeout_ms < 0 {
            IDLE_POLL_WAIT_MS
        } else {
            timeout_ms.max(1)
        };
        std::thread::sleep(Duration::from_millis(sleep_ms as u64));
        return;
    }
    let _ = unsafe { libc::poll(pfds.as_mut_ptr(), pfds.len() as libc::nfds_t, timeout_ms) };
}

fn install_signals() {
    unsafe {
        libc::signal(libc::SIGTERM, handle_signal as *const () as libc::sighandler_t);
        libc::signal(libc::SIGINT, handle_signal as *const () as libc::sighandler_t);
        libc::signal(libc::SIGPIPE, libc::SIG_IGN);
    }
}

fn main() {
    install_signals();
    log_info("starting epdg_wod_open");

    let ccci = match CcciWoaDevice::open_with_retry(CCCI_WOA_DEVICE) {
        Ok(d) => d,
        Err(e) => {
            log_info(&format!("failed to open {CCCI_WOA_DEVICE}: {e}"));
            std::process::exit(1);
        }
    };
    ccci.wait_md_ready();

    #[cfg(any(target_os = "android", target_os = "linux"))]
    let xfrm = match NetlinkXfrmManager::open() {
        Ok(m) => m,
        Err(e) => {
            log_info(&format!("failed to open netlink route socket: {e}"));
            std::process::exit(1);
        }
    };
    #[cfg(not(any(target_os = "android", target_os = "linux")))]
    let xfrm = NoopXfrm;

    let vici = LazyViciBackend::new(DEFAULT_VICI_SOCKET);
    let mut engine = EpdgWodEngine::new(vici, xfrm, BackoffConfig::default());

    let action_listener = android_init_socket("wod_action");
    let sim_listener = android_init_socket("wod_sim");
    let ipsec_listener = android_init_socket("wod_ipsec");

    let mut action_peer: Option<UnixStream> = None;
    let mut sim_peers = SimPeerPool::new();
    let mut ipsec_peer: Option<UnixStream> = None;

    let mut ccci_splitter = CommandSplitter::new();
    let mut action_splitter = CommandSplitter::new();
    let mut ipsec_splitter = CommandSplitter::new();

    let boot_time = Instant::now();
    let mut last_hs_poll: Option<Instant> = None;
    let mut ccci_buf = [0u8; 4096];

    while !STOP_REQUESTED.load(Ordering::SeqCst) {
        let now_secs = boot_time.elapsed().as_secs();

        let should_poll_hs = match last_hs_poll {
            None => true,
            Some(t) => t.elapsed() >= Duration::from_secs(HANDSHAKE_POLL_INTERVAL_SECS),
        };
        if !engine.is_md_synced() && should_poll_hs {
            let poll = engine.build_handshake_poll();
            dispatch_outbound(
                &mut engine,
                &ccci,
                &mut ipsec_peer,
                &mut sim_peers,
                &mut action_peer,
                vec![poll],
            );
            last_hs_poll = Some(Instant::now());
        }

        let mut did_work = false;

        match ccci.read_nonblock(&mut ccci_buf) {
            Ok(0) => {
                log_info("ccci_woa closed by modem");
                break;
            }
            Ok(n) => {
                did_work = true;
                if let Ok(frames) = ccci_splitter.push(&ccci_buf[..n]) {
                    for raw in frames {
                        if let Ok(frame) = WoaFrame::parse(&raw) {
                            let out = engine.handle_frame(ChannelTarget::CcciWoa, frame, now_secs);
                            dispatch_outbound(
                                &mut engine,
                                &ccci,
                                &mut ipsec_peer,
                                &mut sim_peers,
                                &mut action_peer,
                                out,
                            );
                        }
                    }
                }
            }
            Err(e) if e.kind() == io::ErrorKind::WouldBlock => {}
            Err(e) if e.kind() == io::ErrorKind::Interrupted => {}
            Err(e) => {
                log_info(&format!("ccci_woa read error: {e}"));
                std::thread::sleep(Duration::from_millis(OPEN_RETRY_MS));
            }
        }

        for raw in poll_unix_peer(&action_listener, &mut action_peer, &mut action_splitter) {
            did_work = true;
            if let Ok(frame) = WoaFrame::parse(&raw) {
                let out = engine.handle_frame(ChannelTarget::ActionSocket, frame, now_secs);
                dispatch_outbound(
                    &mut engine,
                    &ccci,
                    &mut ipsec_peer,
                    &mut sim_peers,
                    &mut action_peer,
                    out,
                );
            }
        }

        for (peer_id, raw) in sim_peers.poll(&sim_listener) {
            did_work = true;
            if let Ok(frame) = WoaFrame::parse(&raw) {
                let out = engine.handle_frame_from_peer(
                    ChannelTarget::SimSocket,
                    Some(peer_id),
                    frame,
                    now_secs,
                );
                dispatch_outbound(
                    &mut engine,
                    &ccci,
                    &mut ipsec_peer,
                    &mut sim_peers,
                    &mut action_peer,
                    out,
                );
            }
        }

        for raw in poll_unix_peer(&ipsec_listener, &mut ipsec_peer, &mut ipsec_splitter) {
            did_work = true;
            if let Ok(frame) = WoaFrame::parse(&raw) {
                let out = engine.handle_frame(ChannelTarget::IpsecSocket, frame, now_secs);
                dispatch_outbound(
                    &mut engine,
                    &ccci,
                    &mut ipsec_peer,
                    &mut sim_peers,
                    &mut action_peer,
                    out,
                );
            }
        }

        let ev_out = engine.drain_vici_events(now_secs);
        if !ev_out.is_empty() {
            did_work = true;
            dispatch_outbound(
                &mut engine,
                &ccci,
                &mut ipsec_peer,
                &mut sim_peers,
                &mut action_peer,
                ev_out,
            );
        }

        let tick_out = engine.tick(now_secs);
        if !tick_out.is_empty() {
            did_work = true;
            dispatch_outbound(
                &mut engine,
                &ccci,
                &mut ipsec_peer,
                &mut sim_peers,
                &mut action_peer,
                tick_out,
            );
        }

        if !did_work {
            let deadline_ms = engine.next_deadline_secs().map(|deadline| {
                let remaining = deadline.saturating_sub(now_secs);
                remaining.saturating_mul(1000).min(i32::MAX as u64) as libc::c_int
            });
            let timeout_ms = if engine.is_md_synced() {
                deadline_ms.map_or(POLL_WAIT_FOREVER, |ms| ms.max(1))
            } else {
                deadline_ms.map_or(HANDSHAKE_POLL_WAIT_MS, |ms| {
                    ms.clamp(1, HANDSHAKE_POLL_WAIT_MS)
                })
            };
            let vici_fd = engine.vici_mut().raw_fd();
            wait_for_events(
                ccci.fd,
                &action_listener,
                &action_peer,
                &sim_listener,
                &sim_peers,
                &ipsec_listener,
                &ipsec_peer,
                vici_fd,
                timeout_ms,
            );
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::{Read, Write};

    #[test]
    fn sim_peer_pool_discards_reply_for_closed_peer_without_misdelivering() {
        let sock_path = std::env::temp_dir().join(format!(
            "mindone-sim-pool-test-{}.sock",
            std::process::id()
        ));
        let _ = std::fs::remove_file(&sock_path);
        let listener = UnixListener::bind(&sock_path).unwrap();
        listener.set_nonblocking(true).unwrap();
        let opt_listener = Some(listener);

        let mut c1 = UnixStream::connect(&sock_path).unwrap();
        let mut c2 = UnixStream::connect(&sock_path).unwrap();
        c2.set_read_timeout(Some(Duration::from_millis(200))).unwrap();

        let mut pool = SimPeerPool::new();
        c1.write_all(b"ipseceauth,440201111111111,aa,bb\0").unwrap();
        c2.write_all(b"ipseceauth,440202222222222,cc,dd\0").unwrap();

        let mut got = Vec::new();
        for _ in 0..20 {
            got.extend(pool.poll(&opt_listener));
            if got.len() >= 2 {
                break;
            }
            std::thread::sleep(Duration::from_millis(5));
        }
        assert_eq!(got.len(), 2);
        let peer1_id = got[0].0;
        let peer2_id = got[1].0;
        assert_ne!(peer1_id, peer2_id);

        drop(c1);
        for _ in 0..10 {
            let _ = pool.poll(&opt_listener);
            if pool.peers.len() == 1 {
                break;
            }
            std::thread::sleep(Duration::from_millis(5));
        }
        assert_eq!(pool.peers.len(), 1);
        assert_eq!(pool.peers[0].id, peer2_id);

        pool.write_to_peer(peer1_id, b"ipseceauth,0,4,11111111\0");
        pool.write_to_peer(peer2_id, b"ipseceauth,0,4,22222222\0");

        let mut buf = [0u8; 64];
        let n = c2.read(&mut buf).unwrap();
        assert_eq!(&buf[..n], b"ipseceauth,0,4,22222222\0");

        let _ = std::fs::remove_file(&sock_path);
    }
}
