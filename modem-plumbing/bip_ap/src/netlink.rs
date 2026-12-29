// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use std::net::{Ipv4Addr, Ipv6Addr};

pub const NLMSG_HDR_LEN: usize = 16;
pub const IFINFOMSG_LEN: usize = 16;
pub const IFADDRMSG_LEN: usize = 8;
pub const RTMSG_LEN: usize = 12;
pub const RTA_HDR_LEN: usize = 4;

pub const RTM_NEWLINK: u16 = 16;
pub const RTM_DELLINK: u16 = 17;
pub const RTM_GETLINK: u16 = 18;
pub const RTM_NEWADDR: u16 = 20;
pub const RTM_DELADDR: u16 = 21;
pub const RTM_GETADDR: u16 = 22;
pub const RTM_NEWROUTE: u16 = 24;
pub const RTM_DELROUTE: u16 = 25;
pub const RTM_GETROUTE: u16 = 26;

pub const IFLA_IFNAME: u16 = 3;
pub const IFA_ADDRESS: u16 = 1;
pub const IFA_LOCAL: u16 = 2;
pub const RTA_OIF: u16 = 4;

pub const AF_INET_U8: u8 = 2;
pub const AF_INET6_U8: u8 = 10;

pub const IFF_UP_U32: u32 = 0x1;
pub const IFF_RUNNING_U32: u32 = 0x40;

pub const RTMGRP_LINK_U32: u32 = 0x0001;
pub const RTMGRP_IPV4_IFADDR_U32: u32 = 0x0010;
pub const RTMGRP_IPV4_ROUTE_U32: u32 = 0x0040;
pub const RTMGRP_IPV6_IFADDR_U32: u32 = 0x0100;
pub const RTMGRP_IPV6_ROUTE_U32: u32 = 0x0400;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct WlanStatus {
    pub ifname: String,
    pub ifindex: Option<i32>,
    pub link_up: bool,
    pub ipv4: Option<Ipv4Addr>,
    pub ipv6: Option<Ipv6Addr>,
    pub has_v4_default_route: bool,
    pub has_v6_default_route: bool,
}

impl WlanStatus {
    pub fn new(ifname: &str) -> Self {
        Self {
            ifname: ifname.to_string(),
            ifindex: None,
            link_up: false,
            ipv4: None,
            ipv6: None,
            has_v4_default_route: false,
            has_v6_default_route: false,
        }
    }

    pub fn is_connected(&self) -> bool {
        self.link_up
            && ((self.ipv4.is_some() && self.has_v4_default_route)
                || (self.ipv6.is_some() && self.has_v6_default_route))
    }

    pub fn apply_netlink_packet(&mut self, buf: &[u8]) -> bool {
        let mut offset = 0usize;
        let mut changed = false;
        while offset + NLMSG_HDR_LEN <= buf.len() {
            let nlmsg_len = u32::from_ne_bytes([
                buf[offset],
                buf[offset + 1],
                buf[offset + 2],
                buf[offset + 3],
            ]) as usize;
            let nlmsg_type = u16::from_ne_bytes([buf[offset + 4], buf[offset + 5]]);
            if nlmsg_len < NLMSG_HDR_LEN || offset.saturating_add(nlmsg_len) > buf.len() {
                break;
            }
            let payload = &buf[offset + NLMSG_HDR_LEN..offset + nlmsg_len];
            let msg_changed = match nlmsg_type {
                RTM_NEWLINK => self.handle_link(payload, true),
                RTM_DELLINK => self.handle_link(payload, false),
                RTM_NEWADDR => self.handle_addr(payload, true),
                RTM_DELADDR => self.handle_addr(payload, false),
                RTM_NEWROUTE => self.handle_route(payload, true),
                RTM_DELROUTE => self.handle_route(payload, false),
                _ => false,
            };
            changed |= msg_changed;
            let aligned = align4(nlmsg_len);
            if aligned == 0 {
                break;
            }
            offset = offset.saturating_add(aligned);
        }
        changed
    }

    fn handle_link(&mut self, payload: &[u8], is_new: bool) -> bool {
        if payload.len() < IFINFOMSG_LEN {
            return false;
        }
        let ifindex = i32::from_ne_bytes([payload[4], payload[5], payload[6], payload[7]]);
        let flags = u32::from_ne_bytes([payload[8], payload[9], payload[10], payload[11]]);
        let attrs = &payload[IFINFOMSG_LEN..];
        let mut matched_name = false;
        parse_rtattrs(attrs, |rta_type, data| {
            if rta_type == IFLA_IFNAME {
                let end = data.iter().position(|&b| b == 0).unwrap_or(data.len());
                if let Ok(name) = std::str::from_utf8(&data[..end]) {
                    if name == self.ifname {
                        matched_name = true;
                    }
                }
            }
        });
        let matched = matched_name || self.ifindex == Some(ifindex);
        if !matched {
            return false;
        }
        if is_new {
            let new_up = (flags & IFF_UP_U32) != 0 && (flags & IFF_RUNNING_U32) != 0;
            let changed = self.ifindex != Some(ifindex) || self.link_up != new_up;
            self.ifindex = Some(ifindex);
            self.link_up = new_up;
            if !new_up {
                self.has_v4_default_route = false;
                self.has_v6_default_route = false;
            }
            changed
        } else {
            let changed = self.link_up
                || self.ipv4.is_some()
                || self.ipv6.is_some()
                || self.has_v4_default_route
                || self.has_v6_default_route;
            self.link_up = false;
            self.ipv4 = None;
            self.ipv6 = None;
            self.has_v4_default_route = false;
            self.has_v6_default_route = false;
            changed
        }
    }

    fn handle_addr(&mut self, payload: &[u8], is_new: bool) -> bool {
        if payload.len() < IFADDRMSG_LEN {
            return false;
        }
        let family = payload[0];
        let ifindex = i32::from_ne_bytes([payload[4], payload[5], payload[6], payload[7]]);
        if self.ifindex != Some(ifindex) {
            return false;
        }
        let attrs = &payload[IFADDRMSG_LEN..];
        let mut found_v4: Option<Ipv4Addr> = None;
        let mut found_v6: Option<Ipv6Addr> = None;
        parse_rtattrs(attrs, |rta_type, data| {
            if rta_type == IFA_LOCAL || rta_type == IFA_ADDRESS {
                if family == AF_INET_U8 && data.len() == 4 {
                    found_v4 = Some(Ipv4Addr::new(data[0], data[1], data[2], data[3]));
                } else if family == AF_INET6_U8 && data.len() == 16 {
                    let mut octets = [0u8; 16];
                    octets.copy_from_slice(data);
                    let addr = Ipv6Addr::from(octets);
                    if !is_ipv6_link_local(&addr) {
                        found_v6 = Some(addr);
                    }
                }
            }
        });
        let mut changed = false;
        if let Some(v4) = found_v4 {
            let next = if is_new { Some(v4) } else if self.ipv4 == Some(v4) { None } else { self.ipv4 };
            if self.ipv4 != next {
                self.ipv4 = next;
                changed = true;
            }
        }
        if let Some(v6) = found_v6 {
            let next = if is_new { Some(v6) } else if self.ipv6 == Some(v6) { None } else { self.ipv6 };
            if self.ipv6 != next {
                self.ipv6 = next;
                changed = true;
            }
        }
        changed
    }

    fn handle_route(&mut self, payload: &[u8], is_new: bool) -> bool {
        if payload.len() < RTMSG_LEN {
            return false;
        }
        let family = payload[0];
        let dst_len = payload[1];
        if dst_len != 0 {
            return false;
        }
        let attrs = &payload[RTMSG_LEN..];
        let mut oif: Option<i32> = None;
        parse_rtattrs(attrs, |rta_type, data| {
            if rta_type == RTA_OIF && data.len() == 4 {
                oif = Some(i32::from_ne_bytes([data[0], data[1], data[2], data[3]]));
            }
        });
        if oif != self.ifindex || self.ifindex.is_none() {
            return false;
        }
        match family {
            AF_INET_U8 => {
                let changed = self.has_v4_default_route != is_new;
                self.has_v4_default_route = is_new;
                changed
            }
            AF_INET6_U8 => {
                let changed = self.has_v6_default_route != is_new;
                self.has_v6_default_route = is_new;
                changed
            }
            _ => false,
        }
    }
}

fn is_ipv6_link_local(addr: &Ipv6Addr) -> bool {
    let seg0 = addr.segments()[0];
    (seg0 & 0xFFC0) == 0xFE80
}

fn align4(n: usize) -> usize {
    (n.saturating_add(3)) & !3
}

fn parse_rtattrs<F: FnMut(u16, &[u8])>(mut buf: &[u8], mut f: F) {
    while buf.len() >= RTA_HDR_LEN {
        let rta_len = u16::from_ne_bytes([buf[0], buf[1]]) as usize;
        let rta_type = u16::from_ne_bytes([buf[2], buf[3]]) & 0x7FFF;
        if rta_len < RTA_HDR_LEN || rta_len > buf.len() {
            break;
        }
        f(rta_type, &buf[RTA_HDR_LEN..rta_len]);
        let step = align4(rta_len);
        if step == 0 || step >= buf.len() {
            break;
        }
        buf = &buf[step..];
    }
}

#[cfg(any(target_os = "android", target_os = "linux"))]
pub struct RtNetlinkMonitor {
    fd: libc::c_int,
    status: WlanStatus,
}

#[cfg(any(target_os = "android", target_os = "linux"))]
impl RtNetlinkMonitor {
    pub fn open(ifname: &str) -> std::io::Result<Self> {
        let fd = unsafe {
            libc::socket(
                libc::AF_NETLINK,
                libc::SOCK_RAW | libc::SOCK_NONBLOCK | libc::SOCK_CLOEXEC,
                libc::NETLINK_ROUTE,
            )
        };
        if fd < 0 {
            return Err(std::io::Error::last_os_error());
        }
        let mut addr: libc::sockaddr_nl = unsafe { std::mem::zeroed() };
        addr.nl_family = libc::AF_NETLINK as libc::sa_family_t;
        addr.nl_groups = RTMGRP_LINK_U32
            | RTMGRP_IPV4_IFADDR_U32
            | RTMGRP_IPV6_IFADDR_U32
            | RTMGRP_IPV4_ROUTE_U32
            | RTMGRP_IPV6_ROUTE_U32;
        let rc = unsafe {
            libc::bind(
                fd,
                (&addr as *const libc::sockaddr_nl).cast::<libc::sockaddr>(),
                std::mem::size_of::<libc::sockaddr_nl>() as libc::socklen_t,
            )
        };
        if rc < 0 {
            let err = std::io::Error::last_os_error();
            unsafe { libc::close(fd) };
            return Err(err);
        }
        let mut mon = Self {
            fd,
            status: WlanStatus::new(ifname),
        };
        mon.dump_and_drain(RTM_GETLINK, 1);
        mon.dump_and_drain(RTM_GETADDR, 2);
        mon.dump_and_drain(RTM_GETROUTE, 3);
        Ok(mon)
    }

    pub fn raw_fd(&self) -> libc::c_int {
        self.fd
    }

    fn dump_and_drain(&mut self, msg_type: u16, seq: u32) {
        if self.request_dump(msg_type, seq).is_err() {
            return;
        }
        let mut buf = [0u8; 8192];
        for _ in 0..32 {
            let mut pfd = libc::pollfd {
                fd: self.fd,
                events: libc::POLLIN,
                revents: 0,
            };
            let prc = unsafe { libc::poll(&raw mut pfd, 1, 250) };
            if prc < 0 {
                if std::io::Error::last_os_error().kind() == std::io::ErrorKind::Interrupted {
                    continue;
                }
                break;
            }
            if prc == 0 {
                break;
            }
            let n = unsafe {
                libc::recv(
                    self.fd,
                    buf.as_mut_ptr().cast::<libc::c_void>(),
                    buf.len(),
                    0,
                )
            };
            if n <= 0 {
                let err = std::io::Error::last_os_error();
                if n < 0 && err.kind() == std::io::ErrorKind::Interrupted {
                    continue;
                }
                break;
            }
            let pkt = &buf[..n as usize];
            let _ = self.status.apply_netlink_packet(pkt);
            let mut off = 0usize;
            let mut done = false;
            while off + NLMSG_HDR_LEN <= pkt.len() {
                let len = u32::from_ne_bytes([pkt[off], pkt[off + 1], pkt[off + 2], pkt[off + 3]])
                    as usize;
                let nltype = u16::from_ne_bytes([pkt[off + 4], pkt[off + 5]]);
                if len < NLMSG_HDR_LEN || off + len > pkt.len() {
                    break;
                }
                if nltype == libc::NLMSG_DONE as u16 || nltype == libc::NLMSG_ERROR as u16 {
                    done = true;
                }
                off += (len + 3) & !3;
            }
            if done {
                break;
            }
        }
    }

    fn request_dump(&self, msg_type: u16, seq: u32) -> std::io::Result<()> {
        let mut req = [0u8; NLMSG_HDR_LEN + 4];
        let req_len = req.len() as u32;
        req[0..4].copy_from_slice(&req_len.to_ne_bytes());
        req[4..6].copy_from_slice(&msg_type.to_ne_bytes());
        let flags = (libc::NLM_F_REQUEST | libc::NLM_F_DUMP) as u16;
        req[6..8].copy_from_slice(&flags.to_ne_bytes());
        req[8..12].copy_from_slice(&seq.to_ne_bytes());
        let rc = unsafe {
            libc::send(
                self.fd,
                req.as_ptr().cast::<libc::c_void>(),
                req.len(),
                0,
            )
        };
        if rc < 0 {
            return Err(std::io::Error::last_os_error());
        }
        Ok(())
    }

    pub fn poll(&mut self) -> bool {
        let mut buf = [0u8; 8192];
        let mut changed = false;
        loop {
            let n = unsafe {
                libc::recv(
                    self.fd,
                    buf.as_mut_ptr().cast::<libc::c_void>(),
                    buf.len(),
                    0,
                )
            };
            if n > 0 {
                changed |= self.status.apply_netlink_packet(&buf[..n as usize]);
            } else if n < 0 {
                let err = std::io::Error::last_os_error();
                if err.kind() == std::io::ErrorKind::Interrupted {
                    continue;
                }
                break;
            } else {
                break;
            }
        }
        changed
    }

    pub fn status(&self) -> &WlanStatus {
        &self.status
    }
}

#[cfg(any(target_os = "android", target_os = "linux"))]
impl Drop for RtNetlinkMonitor {
    fn drop(&mut self) {
        if self.fd >= 0 {
            unsafe { libc::close(self.fd) };
        }
    }
}
