// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use std::io::{self, Read, Write};
use std::net::{IpAddr, Ipv4Addr, Ipv6Addr, SocketAddr, TcpListener, TcpStream, UdpSocket};
use std::os::fd::{AsRawFd, FromRawFd, RawFd};
use std::time::{Duration, Instant};

use crate::wire::{
    validate_slot, BipMessage, BipProtocol, CLOSE_ACTION_ALL, CLOSE_ACTION_CLIENT_ONLY,
    IPPROTO_TCP_U32, LINK_STATUS_CLOSED, LINK_STATUS_ESTABLISHED, LINK_STATUS_LISTEN,
    MAX_BIP_CHANNELS, MAX_BIP_DATA_LEN, MAX_SIM_COUNT, STATUS_CLOSED, STATUS_ERR_CLOSED,
    STATUS_ERR_PARAM, STATUS_ERR_SOCKET, STATUS_ERR_TIMEOUT, STATUS_ESTABLISHED, STATUS_LISTEN,
};

#[derive(Debug, Clone, Copy)]
pub struct ChannelConfig {
    pub uicc_bind_ip: Ipv4Addr,
    pub allow_private_destinations: bool,
    pub connect_timeout: Duration,
    pub io_timeout: Duration,
}

impl Default for ChannelConfig {
    fn default() -> Self {
        Self {
            uicc_bind_ip: Ipv4Addr::LOCALHOST,
            allow_private_destinations: false,
            connect_timeout: Duration::from_secs(10),
            io_timeout: Duration::from_secs(5),
        }
    }
}

fn is_allowed_ipv4_destination(v4: Ipv4Addr, allow_private: bool) -> bool {
    if v4.octets()[0] == 0 || v4.is_multicast() || v4.is_broadcast() {
        return false;
    }
    if !allow_private && (v4.is_loopback() || v4.is_link_local() || v4.is_private()) {
        return false;
    }
    true
}

fn is_allowed_client_destination(addr: IpAddr, allow_private: bool) -> bool {
    match addr {
        IpAddr::V4(v4) => is_allowed_ipv4_destination(v4, allow_private),
        IpAddr::V6(v6) => {
            if let Some(v4) = v6.to_ipv4_mapped() {
                return is_allowed_ipv4_destination(v4, allow_private);
            }
            if v6.is_unspecified() || v6.is_multicast() {
                return false;
            }
            let seg0 = v6.segments()[0];
            let is_link_local = (seg0 & 0xffc0) == 0xfe80;
            let is_ula = (seg0 & 0xfe00) == 0xfc00;
            if !allow_private && (v6.is_loopback() || is_link_local || is_ula) {
                return false;
            }
            true
        }
    }
}

enum SlotMode {
    Idle,
    UiccServer {
        listener: TcpListener,
        client: Option<TcpStream>,
        port: u16,
    },
    ClientTcp {
        stream: TcpStream,
    },
    ClientUdp {
        socket: UdpSocket,
    },
}

struct ChannelSlot {
    mode: SlotMode,
    status: i32,
    link_status: u32,
    rx_pending_cnf: bool,
}

impl ChannelSlot {
    fn new() -> Self {
        Self {
            mode: SlotMode::Idle,
            status: STATUS_CLOSED,
            link_status: LINK_STATUS_CLOSED,
            rx_pending_cnf: false,
        }
    }

    fn reset(&mut self) {
        self.mode = SlotMode::Idle;
        self.status = STATUS_CLOSED;
        self.link_status = LINK_STATUS_CLOSED;
        self.rx_pending_cnf = false;
    }
}

pub struct ChannelManager {
    config: ChannelConfig,
    slots: Vec<Vec<ChannelSlot>>,
}

impl ChannelManager {
    pub fn new(config: ChannelConfig) -> Self {
        let mut slots = Vec::with_capacity(MAX_SIM_COUNT);
        for _ in 0..MAX_SIM_COUNT {
            let mut per_sim = Vec::with_capacity(MAX_BIP_CHANNELS);
            for _ in 0..MAX_BIP_CHANNELS {
                per_sim.push(ChannelSlot::new());
            }
            slots.push(per_sim);
        }
        Self { config, slots }
    }

    pub fn uicc_create_connection(
        &mut self,
        sim_id: u8,
        channel_id: u8,
        port: u16,
        protocol: u32,
    ) -> (i32, u32) {
        let (s, c) = match validate_slot(sim_id, channel_id) {
            Ok(idx) => idx,
            Err(_) => return (STATUS_ERR_PARAM, LINK_STATUS_CLOSED),
        };
        let slot = &mut self.slots[s][c];
        if protocol != IPPROTO_TCP_U32
            || port < 1024
            || !self.config.uicc_bind_ip.is_loopback()
            || slot.status >= 1
        {
            return (STATUS_ERR_PARAM, slot.link_status);
        }
        let bind_addr = SocketAddr::new(IpAddr::V4(self.config.uicc_bind_ip), port);
        let listener = match TcpListener::bind(bind_addr) {
            Ok(l) => l,
            Err(_) => return (STATUS_ERR_SOCKET, LINK_STATUS_CLOSED),
        };
        if listener.set_nonblocking(true).is_err() {
            return (STATUS_ERR_SOCKET, LINK_STATUS_CLOSED);
        }
        slot.mode = SlotMode::UiccServer {
            listener,
            client: None,
            port,
        };
        slot.status = STATUS_LISTEN;
        slot.link_status = LINK_STATUS_LISTEN;
        slot.rx_pending_cnf = false;
        (slot.status, slot.link_status)
    }

    pub fn uicc_close_connection(
        &mut self,
        sim_id: u8,
        channel_id: u8,
        close_action: u32,
    ) -> (i32, u32) {
        let (s, c) = match validate_slot(sim_id, channel_id) {
            Ok(idx) => idx,
            Err(_) => return (STATUS_ERR_PARAM, LINK_STATUS_CLOSED),
        };
        let slot = &mut self.slots[s][c];
        if close_action != CLOSE_ACTION_ALL && close_action != CLOSE_ACTION_CLIENT_ONLY {
            return (STATUS_ERR_PARAM, slot.link_status);
        }
        match &mut slot.mode {
            SlotMode::UiccServer { client, .. } => {
                *client = None;
                slot.rx_pending_cnf = false;
                if close_action == CLOSE_ACTION_ALL {
                    slot.reset();
                    (STATUS_CLOSED, LINK_STATUS_CLOSED)
                } else {
                    slot.status = STATUS_LISTEN;
                    slot.link_status = LINK_STATUS_LISTEN;
                    (STATUS_LISTEN, LINK_STATUS_LISTEN)
                }
            }
            _ => (STATUS_ERR_PARAM, LINK_STATUS_CLOSED),
        }
    }

    pub fn uicc_send_data(&mut self, sim_id: u8, channel_id: u8, data: &[u8]) -> i32 {
        let (s, c) = match validate_slot(sim_id, channel_id) {
            Ok(idx) => idx,
            Err(_) => return STATUS_ERR_PARAM,
        };
        if data.len() > MAX_BIP_DATA_LEN {
            return STATUS_ERR_PARAM;
        }
        let slot = &mut self.slots[s][c];
        if slot.status != STATUS_ESTABLISHED {
            return STATUS_ERR_CLOSED;
        }
        let write_res = match &mut slot.mode {
            SlotMode::UiccServer {
                client: Some(stream),
                ..
            } => write_all_retry(stream, data),
            _ => return STATUS_ERR_CLOSED,
        };
        match write_res {
            Ok(()) => STATUS_ESTABLISHED,
            Err(e) if e.kind() == io::ErrorKind::TimedOut => STATUS_ERR_TIMEOUT,
            Err(_) => STATUS_ERR_SOCKET,
        }
    }

    pub fn uicc_recv_cnf(&mut self, sim_id: u8, channel_id: u8) {
        if let Ok((s, c)) = validate_slot(sim_id, channel_id) {
            self.slots[s][c].rx_pending_cnf = false;
        }
    }

    pub fn handle_sim_error(&mut self, sim_id: u8) -> (i32, u32) {
        if usize::from(sim_id) >= MAX_SIM_COUNT {
            return (STATUS_ERR_PARAM, LINK_STATUS_CLOSED);
        }
        for slot in &mut self.slots[usize::from(sim_id)] {
            slot.reset();
        }
        (STATUS_CLOSED, LINK_STATUS_CLOSED)
    }

    pub fn client_open_channel(
        &mut self,
        sim_id: u8,
        channel_id: u8,
        addr: IpAddr,
        port: u16,
        protocol: BipProtocol,
        bind_wlan: bool,
    ) -> (i32, u32) {
        let (s, c) = match validate_slot(sim_id, channel_id) {
            Ok(idx) => idx,
            Err(_) => return (STATUS_ERR_PARAM, LINK_STATUS_CLOSED),
        };
        if port == 0
            || !is_allowed_client_destination(addr, self.config.allow_private_destinations)
        {
            return (STATUS_ERR_PARAM, LINK_STATUS_CLOSED);
        }
        let slot = &mut self.slots[s][c];
        if !matches!(slot.mode, SlotMode::Idle) {
            return (STATUS_ERR_PARAM, slot.link_status);
        }
        let target = SocketAddr::new(addr, port);
        match protocol {
            BipProtocol::Tcp => {
                let stream = match connect_tcp_with_pre_bind(
                    target,
                    self.config.connect_timeout,
                    bind_wlan,
                    bind_fd_to_wlan,
                ) {
                    Ok(st) => st,
                    Err(e) if e.kind() == io::ErrorKind::TimedOut => {
                        return (STATUS_ERR_TIMEOUT, LINK_STATUS_CLOSED)
                    }
                    Err(_) => return (STATUS_ERR_SOCKET, LINK_STATUS_CLOSED),
                };
                let _ = stream.set_write_timeout(Some(self.config.io_timeout));
                if stream.set_nonblocking(true).is_err() {
                    return (STATUS_ERR_SOCKET, LINK_STATUS_CLOSED);
                }
                slot.mode = SlotMode::ClientTcp { stream };
                slot.status = STATUS_ESTABLISHED;
                slot.link_status = LINK_STATUS_ESTABLISHED;
                slot.rx_pending_cnf = false;
                (STATUS_ESTABLISHED, LINK_STATUS_ESTABLISHED)
            }
            BipProtocol::Udp => {
                let local_bind = match addr {
                    IpAddr::V4(_) => SocketAddr::new(IpAddr::V4(Ipv4Addr::UNSPECIFIED), 0),
                    IpAddr::V6(_) => SocketAddr::new(IpAddr::V6(Ipv6Addr::UNSPECIFIED), 0),
                };
                let socket = match UdpSocket::bind(local_bind) {
                    Ok(sock) => sock,
                    Err(_) => return (STATUS_ERR_SOCKET, LINK_STATUS_CLOSED),
                };
                if bind_wlan && bind_udp_to_wlan(&socket).is_err() {
                    return (STATUS_ERR_SOCKET, LINK_STATUS_CLOSED);
                }
                if socket.connect(target).is_err() {
                    return (STATUS_ERR_SOCKET, LINK_STATUS_CLOSED);
                }
                let _ = socket.set_write_timeout(Some(self.config.io_timeout));
                if socket.set_nonblocking(true).is_err() {
                    return (STATUS_ERR_SOCKET, LINK_STATUS_CLOSED);
                }
                slot.mode = SlotMode::ClientUdp { socket };
                slot.status = STATUS_ESTABLISHED;
                slot.link_status = LINK_STATUS_ESTABLISHED;
                slot.rx_pending_cnf = false;
                (STATUS_ESTABLISHED, LINK_STATUS_ESTABLISHED)
            }
        }
    }

    pub fn client_close_channel(&mut self, sim_id: u8, channel_id: u8) -> (i32, u32) {
        let (s, c) = match validate_slot(sim_id, channel_id) {
            Ok(idx) => idx,
            Err(_) => return (STATUS_ERR_PARAM, LINK_STATUS_CLOSED),
        };
        let slot = &mut self.slots[s][c];
        slot.reset();
        (STATUS_CLOSED, LINK_STATUS_CLOSED)
    }

    pub fn client_send_data(&mut self, sim_id: u8, channel_id: u8, data: &[u8]) -> i32 {
        let (s, c) = match validate_slot(sim_id, channel_id) {
            Ok(idx) => idx,
            Err(_) => return STATUS_ERR_PARAM,
        };
        if data.len() > MAX_BIP_DATA_LEN {
            return STATUS_ERR_PARAM;
        }
        let slot = &mut self.slots[s][c];
        if slot.status != STATUS_ESTABLISHED {
            return STATUS_ERR_CLOSED;
        }
        match &mut slot.mode {
            SlotMode::ClientTcp { stream } => match write_all_retry(stream, data) {
                Ok(()) => STATUS_ESTABLISHED,
                Err(e) if e.kind() == io::ErrorKind::TimedOut => STATUS_ERR_TIMEOUT,
                Err(_) => STATUS_ERR_SOCKET,
            },
            SlotMode::ClientUdp { socket } => match send_udp_retry(socket, data) {
                Ok(_) => STATUS_ESTABLISHED,
                Err(e) if e.kind() == io::ErrorKind::TimedOut => STATUS_ERR_TIMEOUT,
                Err(_) => STATUS_ERR_SOCKET,
            },
            _ => STATUS_ERR_CLOSED,
        }
    }

    pub fn client_recv_cnf(&mut self, sim_id: u8, channel_id: u8) {
        if let Ok((s, c)) = validate_slot(sim_id, channel_id) {
            self.slots[s][c].rx_pending_cnf = false;
        }
    }

    pub fn uicc_bound_port(&self, sim_id: u8, channel_id: u8) -> Option<u16> {
        let (s, c) = validate_slot(sim_id, channel_id).ok()?;
        match &self.slots[s][c].mode {
            SlotMode::UiccServer { port, .. } => Some(*port),
            _ => None,
        }
    }

    pub fn pollable_fds(&self) -> Vec<RawFd> {
        let mut fds = Vec::new();
        for per_sim in &self.slots {
            for slot in per_sim {
                match &slot.mode {
                    SlotMode::Idle => {}
                    SlotMode::UiccServer {
                        listener, client, ..
                    } => {
                        if client.is_none() {
                            fds.push(listener.as_raw_fd());
                        } else if !slot.rx_pending_cnf {
                            if let Some(stream) = client.as_ref() {
                                fds.push(stream.as_raw_fd());
                            }
                        }
                    }
                    SlotMode::ClientTcp { stream } => {
                        if !slot.rx_pending_cnf {
                            fds.push(stream.as_raw_fd());
                        }
                    }
                    SlotMode::ClientUdp { socket } => {
                        if !slot.rx_pending_cnf {
                            fds.push(socket.as_raw_fd());
                        }
                    }
                }
            }
        }
        fds
    }

    pub fn poll_events(&mut self) -> Vec<BipMessage> {
        let mut events = Vec::new();
        let mut rx_buf = [0u8; MAX_BIP_DATA_LEN];
        for (s_idx, per_sim) in self.slots.iter_mut().enumerate() {
            for (c_idx, slot) in per_sim.iter_mut().enumerate() {
                let sim_id = s_idx as u8;
                let channel_id = c_idx as u8;
                let mut reset_slot = false;
                match &mut slot.mode {
                    SlotMode::Idle => {}
                    SlotMode::UiccServer {
                        listener, client, ..
                    } => {
                        if client.is_none() {
                            match listener.accept() {
                                Ok((stream, peer_addr)) => {
                                    if peer_addr.ip().is_loopback()
                                        && stream.set_nonblocking(true).is_ok()
                                    {
                                        *client = Some(stream);
                                        slot.status = STATUS_ESTABLISHED;
                                        slot.link_status = LINK_STATUS_ESTABLISHED;
                                        slot.rx_pending_cnf = false;
                                        events.push(BipMessage::UiccChannelStatusInd {
                                            sim_id,
                                            channel_id,
                                            status: STATUS_ESTABLISHED,
                                            link_status: LINK_STATUS_ESTABLISHED,
                                        });
                                    }
                                }
                                Err(e)
                                    if e.kind() == io::ErrorKind::WouldBlock
                                        || e.kind() == io::ErrorKind::Interrupted => {}
                                Err(_) => {}
                            }
                        }
                        if !slot.rx_pending_cnf {
                            if let Some(stream) = client.as_mut() {
                                match read_retry(stream, &mut rx_buf) {
                                    Ok(0) => {
                                        *client = None;
                                        slot.status = STATUS_LISTEN;
                                        slot.link_status = LINK_STATUS_LISTEN;
                                        slot.rx_pending_cnf = false;
                                        events.push(BipMessage::UiccChannelStatusInd {
                                            sim_id,
                                            channel_id,
                                            status: STATUS_LISTEN,
                                            link_status: LINK_STATUS_LISTEN,
                                        });
                                    }
                                    Ok(n) => {
                                        slot.rx_pending_cnf = true;
                                        events.push(BipMessage::UiccRecvDataInd {
                                            sim_id,
                                            channel_id,
                                            status: STATUS_ESTABLISHED,
                                            data: rx_buf[..n].to_vec(),
                                        });
                                    }
                                    Err(e) if e.kind() == io::ErrorKind::WouldBlock => {}
                                    Err(_) => {
                                        *client = None;
                                        slot.status = STATUS_LISTEN;
                                        slot.link_status = LINK_STATUS_LISTEN;
                                        slot.rx_pending_cnf = false;
                                        events.push(BipMessage::UiccChannelStatusInd {
                                            sim_id,
                                            channel_id,
                                            status: STATUS_LISTEN,
                                            link_status: LINK_STATUS_LISTEN,
                                        });
                                    }
                                }
                            }
                        }
                    }
                    SlotMode::ClientTcp { stream } => {
                        if !slot.rx_pending_cnf {
                            match read_retry(stream, &mut rx_buf) {
                                Ok(0) => {
                                    reset_slot = true;
                                    events.push(BipMessage::ClientCloseChannelRsp {
                                        sim_id,
                                        channel_id,
                                        status: STATUS_CLOSED,
                                        link_status: LINK_STATUS_CLOSED,
                                    });
                                }
                                Ok(n) => {
                                    slot.rx_pending_cnf = true;
                                    events.push(BipMessage::ClientRecvDataInd {
                                        sim_id,
                                        channel_id,
                                        status: STATUS_ESTABLISHED,
                                        data: rx_buf[..n].to_vec(),
                                    });
                                }
                                Err(e) if e.kind() == io::ErrorKind::WouldBlock => {}
                                Err(_) => {
                                    reset_slot = true;
                                    events.push(BipMessage::ClientCloseChannelRsp {
                                        sim_id,
                                        channel_id,
                                        status: STATUS_ERR_SOCKET,
                                        link_status: LINK_STATUS_CLOSED,
                                    });
                                }
                            }
                        }
                    }
                    SlotMode::ClientUdp { socket } => {
                        if !slot.rx_pending_cnf {
                            match recv_udp_retry(socket, &mut rx_buf) {
                                Ok(n) if n > 0 => {
                                    slot.rx_pending_cnf = true;
                                    events.push(BipMessage::ClientRecvDataInd {
                                        sim_id,
                                        channel_id,
                                        status: STATUS_ESTABLISHED,
                                        data: rx_buf[..n].to_vec(),
                                    });
                                }
                                Ok(_) => {}
                                Err(e) if e.kind() == io::ErrorKind::WouldBlock => {}
                                Err(_) => {}
                            }
                        }
                    }
                }
                if reset_slot {
                    slot.reset();
                }
            }
        }
        events
    }
}

fn read_retry(stream: &mut TcpStream, buf: &mut [u8]) -> io::Result<usize> {
    loop {
        match stream.read(buf) {
            Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
            other => return other,
        }
    }
}

fn write_all_retry(stream: &mut TcpStream, data: &[u8]) -> io::Result<()> {
    let mut off = 0usize;
    let mut retries = 0u32;
    while off < data.len() {
        match stream.write(&data[off..]) {
            Ok(0) => return Err(io::Error::new(io::ErrorKind::WriteZero, "zero write")),
            Ok(n) => {
                off += n;
                retries = 0;
            }
            Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
            Err(e) if e.kind() == io::ErrorKind::WouldBlock => {
                retries += 1;
                if retries > 50 {
                    return Err(io::Error::new(io::ErrorKind::TimedOut, "write wouldblock"));
                }
                std::thread::sleep(Duration::from_millis(5));
            }
            Err(e) => return Err(e),
        }
    }
    Ok(())
}

fn send_udp_retry(socket: &UdpSocket, data: &[u8]) -> io::Result<usize> {
    loop {
        match socket.send(data) {
            Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
            other => return other,
        }
    }
}

fn recv_udp_retry(socket: &UdpSocket, buf: &mut [u8]) -> io::Result<usize> {
    loop {
        match socket.recv(buf) {
            Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
            other => return other,
        }
    }
}

struct OwnedSocketFd(RawFd);

impl OwnedSocketFd {
    fn into_raw(self) -> RawFd {
        let fd = self.0;
        std::mem::forget(self);
        fd
    }
}

impl Drop for OwnedSocketFd {
    fn drop(&mut self) {
        if self.0 >= 0 {
            unsafe {
                libc::close(self.0);
            }
        }
    }
}

pub fn connect_tcp_with_pre_bind<F>(
    target: SocketAddr,
    timeout: Duration,
    bind_wlan: bool,
    pre_connect: F,
) -> io::Result<TcpStream>
where
    F: FnOnce(RawFd) -> io::Result<()>,
{
    let domain = match target {
        SocketAddr::V4(_) => libc::AF_INET,
        SocketAddr::V6(_) => libc::AF_INET6,
    };
    let raw_fd = unsafe { libc::socket(domain, libc::SOCK_STREAM, 0) };
    if raw_fd < 0 {
        return Err(io::Error::last_os_error());
    }
    let owned = OwnedSocketFd(raw_fd);

    let fd_flags = unsafe { libc::fcntl(owned.0, libc::F_GETFD) };
    if fd_flags < 0 || unsafe { libc::fcntl(owned.0, libc::F_SETFD, fd_flags | libc::FD_CLOEXEC) } < 0 {
        return Err(io::Error::last_os_error());
    }
    let fl_flags = unsafe { libc::fcntl(owned.0, libc::F_GETFL) };
    if fl_flags < 0 || unsafe { libc::fcntl(owned.0, libc::F_SETFL, fl_flags | libc::O_NONBLOCK) } < 0 {
        return Err(io::Error::last_os_error());
    }

    if bind_wlan {
        pre_connect(owned.0)?;
    }

    let connect_rc = match target {
        SocketAddr::V4(v4) => {
            let mut addr: libc::sockaddr_in = unsafe { std::mem::zeroed() };
            addr.sin_family = libc::AF_INET as libc::sa_family_t;
            addr.sin_port = v4.port().to_be();
            addr.sin_addr = libc::in_addr {
                s_addr: u32::from_ne_bytes(v4.ip().octets()),
            };
            unsafe {
                libc::connect(
                    owned.0,
                    (&addr as *const libc::sockaddr_in).cast::<libc::sockaddr>(),
                    std::mem::size_of::<libc::sockaddr_in>() as libc::socklen_t,
                )
            }
        }
        SocketAddr::V6(v6) => {
            let mut addr: libc::sockaddr_in6 = unsafe { std::mem::zeroed() };
            addr.sin6_family = libc::AF_INET6 as libc::sa_family_t;
            addr.sin6_port = v6.port().to_be();
            addr.sin6_flowinfo = v6.flowinfo();
            addr.sin6_addr = libc::in6_addr {
                s6_addr: v6.ip().octets(),
            };
            addr.sin6_scope_id = v6.scope_id();
            unsafe {
                libc::connect(
                    owned.0,
                    (&addr as *const libc::sockaddr_in6).cast::<libc::sockaddr>(),
                    std::mem::size_of::<libc::sockaddr_in6>() as libc::socklen_t,
                )
            }
        }
    };

    if connect_rc < 0 {
        let err = io::Error::last_os_error();
        let raw_err = err.raw_os_error();
        if raw_err != Some(libc::EINPROGRESS) && raw_err != Some(libc::EINTR) {
            return Err(err);
        }
        let deadline = Instant::now() + timeout;
        loop {
            let now = Instant::now();
            if now >= deadline {
                return Err(io::Error::new(io::ErrorKind::TimedOut, "connect timeout"));
            }
            let remaining = deadline.saturating_duration_since(now);
            let wait_ms = remaining.as_millis().clamp(1, i32::MAX as u128) as libc::c_int;
            let mut pfd = libc::pollfd {
                fd: owned.0,
                events: libc::POLLOUT,
                revents: 0,
            };
            let poll_rc = unsafe { libc::poll(&mut pfd, 1, wait_ms) };
            if poll_rc < 0 {
                let poll_err = io::Error::last_os_error();
                if poll_err.kind() == io::ErrorKind::Interrupted {
                    continue;
                }
                return Err(poll_err);
            }
            if poll_rc == 0 {
                return Err(io::Error::new(io::ErrorKind::TimedOut, "connect timeout"));
            }
            let mut so_error: libc::c_int = 0;
            let mut opt_len = std::mem::size_of::<libc::c_int>() as libc::socklen_t;
            let opt_rc = unsafe {
                libc::getsockopt(
                    owned.0,
                    libc::SOL_SOCKET,
                    libc::SO_ERROR,
                    (&mut so_error as *mut libc::c_int).cast::<libc::c_void>(),
                    &mut opt_len,
                )
            };
            if opt_rc < 0 {
                return Err(io::Error::last_os_error());
            }
            if so_error != 0 {
                return Err(io::Error::from_raw_os_error(so_error));
            }
            break;
        }
    }

    let stream = unsafe { TcpStream::from_raw_fd(owned.into_raw()) };
    Ok(stream)
}

#[cfg(any(target_os = "android", target_os = "linux"))]
fn bind_fd_to_wlan(fd: RawFd) -> io::Result<()> {
    let ifname = b"wlan0\0";
    let rc = unsafe {
        libc::setsockopt(
            fd,
            libc::SOL_SOCKET,
            libc::SO_BINDTODEVICE,
            ifname.as_ptr().cast::<libc::c_void>(),
            ifname.len() as libc::socklen_t,
        )
    };
    if rc < 0 {
        return Err(io::Error::last_os_error());
    }
    Ok(())
}

#[cfg(not(any(target_os = "android", target_os = "linux")))]
fn bind_fd_to_wlan(_fd: RawFd) -> io::Result<()> {
    Ok(())
}

#[cfg(any(target_os = "android", target_os = "linux"))]
fn bind_udp_to_wlan(socket: &UdpSocket) -> io::Result<()> {
    use std::os::fd::AsRawFd;
    bind_fd_to_wlan(socket.as_raw_fd())
}

#[cfg(not(any(target_os = "android", target_os = "linux")))]
fn bind_udp_to_wlan(_socket: &UdpSocket) -> io::Result<()> {
    Ok(())
}
