// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use std::fmt;
use std::net::IpAddr;

pub const NLMSG_ERROR: u16 = 2;
pub const RTM_NEWLINK: u16 = 16;
pub const RTM_DELLINK: u16 = 17;
pub const RTM_NEWADDR: u16 = 20;
pub const RTM_DELADDR: u16 = 21;
pub const RTM_NEWROUTE: u16 = 24;
pub const RTM_DELROUTE: u16 = 25;
pub const RTM_NEWRULE: u16 = 32;
pub const RTM_DELRULE: u16 = 33;

pub const NLM_F_REQUEST: u16 = 0x0001;
pub const NLM_F_ACK: u16 = 0x0004;
pub const NLM_F_REPLACE: u16 = 0x0100;
pub const NLM_F_EXCL: u16 = 0x0200;
pub const NLM_F_CREATE: u16 = 0x0400;

pub const NLA_F_NESTED: u16 = 0x8000;

pub const IFLA_IFNAME: u16 = 3;
pub const IFLA_MTU: u16 = 4;
pub const IFLA_LINKINFO: u16 = 18;
pub const IFLA_INFO_KIND: u16 = 1;
pub const IFLA_INFO_DATA: u16 = 2;
pub const IFLA_XFRM_LINK: u16 = 1;
pub const IFLA_XFRM_IF_ID: u16 = 2;

pub const IFA_ADDRESS: u16 = 1;
pub const IFA_LOCAL: u16 = 2;

pub const RTA_DST: u16 = 1;
pub const RTA_OIF: u16 = 4;
pub const RTA_GATEWAY: u16 = 5;
pub const RTA_TABLE: u16 = 15;

pub const FRA_IIFNAME: u16 = 3;
pub const FRA_PRIORITY: u16 = 6;
pub const FRA_FWMARK: u16 = 10;
pub const FRA_TABLE: u16 = 15;
pub const FRA_FWMASK: u16 = 16;
pub const FRA_OIFNAME: u16 = 17;

pub const AF_UNSPEC_U8: u8 = 0;
pub const AF_INET_U8: u8 = 2;
pub const AF_INET6_U8: u8 = 10;
pub const IFF_UP_U32: u32 = 1;

pub const RT_TABLE_UNSPEC: u8 = 0;
pub const RTPROT_BOOT: u8 = 3;
pub const RT_SCOPE_UNIVERSE: u8 = 0;
pub const RT_SCOPE_LINK: u8 = 253;
pub const RTN_UNICAST: u8 = 1;
pub const FR_ACT_TO_TBL: u8 = 1;

const NLMSG_HDRLEN: usize = 16;
const NLA_HDRLEN: usize = 4;
const IFINFOMSG_LEN: usize = 16;
const IFADDRMSG_LEN: usize = 8;
const RTMSG_LEN: usize = 12;
const FIB_RULE_HDR_LEN: usize = 12;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct RouteSpec {
    pub add: bool,
    pub family: u8,
    pub table: u32,
    pub oif_index: u32,
    pub dst: Option<(IpAddr, u8)>,
    pub gateway: Option<IpAddr>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PolicyRuleSpec {
    pub add: bool,
    pub family: u8,
    pub priority: u32,
    pub table: u32,
    pub fwmark: Option<(u32, u32)>,
    pub iifname: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum NetlinkError {
    InvalidInterfaceName,
    InvalidPrefixLen,
    FamilyMismatch,
    TruncatedResponse,
    KernelErrno(i32),
    Io(String),
}

impl fmt::Display for NetlinkError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::InvalidInterfaceName => write!(f, "invalid interface name"),
            Self::InvalidPrefixLen => write!(f, "invalid prefix length"),
            Self::FamilyMismatch => write!(f, "address family mismatch"),
            Self::TruncatedResponse => write!(f, "truncated netlink response"),
            Self::KernelErrno(e) => write!(f, "netlink kernel error errno={e}"),
            Self::Io(m) => write!(f, "netlink i/o error: {m}"),
        }
    }
}

impl std::error::Error for NetlinkError {}

struct NlBuilder {
    buf: Vec<u8>,
}

impl NlBuilder {
    fn new(msg_type: u16, flags: u16, seq: u32) -> Self {
        let mut buf = Vec::with_capacity(128);
        buf.extend_from_slice(&0u32.to_ne_bytes());
        buf.extend_from_slice(&msg_type.to_ne_bytes());
        buf.extend_from_slice(&flags.to_ne_bytes());
        buf.extend_from_slice(&seq.to_ne_bytes());
        buf.extend_from_slice(&0u32.to_ne_bytes());
        Self { buf }
    }

    fn push_bytes(&mut self, bytes: &[u8]) {
        self.buf.extend_from_slice(bytes);
    }

    fn push_attr(&mut self, attr_type: u16, payload: &[u8]) {
        let len = (NLA_HDRLEN + payload.len()) as u16;
        self.buf.extend_from_slice(&len.to_ne_bytes());
        self.buf.extend_from_slice(&attr_type.to_ne_bytes());
        self.buf.extend_from_slice(payload);
        let pad = align4(payload.len()) - payload.len();
        self.buf.resize(self.buf.len() + pad, 0);
    }

    fn push_attr_cstr(&mut self, attr_type: u16, s: &str) {
        let mut bytes = Vec::with_capacity(s.len() + 1);
        bytes.extend_from_slice(s.as_bytes());
        bytes.push(0);
        self.push_attr(attr_type, &bytes);
    }

    fn push_attr_u32(&mut self, attr_type: u16, v: u32) {
        self.push_attr(attr_type, &v.to_ne_bytes());
    }

    fn start_nested(&mut self, attr_type: u16) -> usize {
        let off = self.buf.len();
        self.buf.extend_from_slice(&0u16.to_ne_bytes());
        self.buf
            .extend_from_slice(&(attr_type | NLA_F_NESTED).to_ne_bytes());
        off
    }

    fn end_nested(&mut self, off: usize) {
        let total = (self.buf.len() - off) as u16;
        self.buf[off..off + 2].copy_from_slice(&total.to_ne_bytes());
    }

    fn finish(mut self) -> Vec<u8> {
        let total = self.buf.len() as u32;
        self.buf[0..4].copy_from_slice(&total.to_ne_bytes());
        self.buf
    }
}

fn align4(n: usize) -> usize {
    (n + 3) & !3
}

pub fn is_valid_epdg_ifname(ifname: &str) -> bool {
    if ifname.len() < 5 || ifname.len() >= 16 {
        return false;
    }
    let Some(rest) = ifname.strip_prefix("epdg") else {
        return false;
    };
    let bytes = rest.as_bytes();
    bytes[0].is_ascii_digit()
        && bytes
            .iter()
            .all(|b| b.is_ascii_alphanumeric() || *b == b'_')
}

fn validate_ifname(ifname: &str) -> Result<(), NetlinkError> {
    if !is_valid_epdg_ifname(ifname) {
        return Err(NetlinkError::InvalidInterfaceName);
    }
    Ok(())
}

fn push_ifinfomsg(b: &mut NlBuilder, family: u8, ifindex: i32, flags: u32, change: u32) {
    let mut hdr = [0u8; IFINFOMSG_LEN];
    hdr[0] = family;
    hdr[4..8].copy_from_slice(&ifindex.to_ne_bytes());
    hdr[8..12].copy_from_slice(&flags.to_ne_bytes());
    hdr[12..16].copy_from_slice(&change.to_ne_bytes());
    b.push_bytes(&hdr);
}

pub fn build_xfrm_newlink(
    seq: u32,
    ifname: &str,
    if_id: u32,
    phys_ifindex: Option<u32>,
) -> Result<Vec<u8>, NetlinkError> {
    validate_ifname(ifname)?;
    let flags = NLM_F_REQUEST | NLM_F_ACK | NLM_F_CREATE | NLM_F_EXCL;
    let mut b = NlBuilder::new(RTM_NEWLINK, flags, seq);
    push_ifinfomsg(&mut b, AF_UNSPEC_U8, 0, 0, 0);
    b.push_attr_cstr(IFLA_IFNAME, ifname);

    let linkinfo = b.start_nested(IFLA_LINKINFO);
    b.push_attr_cstr(IFLA_INFO_KIND, "xfrm");
    let data = b.start_nested(IFLA_INFO_DATA);
    b.push_attr_u32(IFLA_XFRM_IF_ID, if_id);
    if let Some(link_idx) = phys_ifindex {
        b.push_attr_u32(IFLA_XFRM_LINK, link_idx);
    }
    b.end_nested(data);
    b.end_nested(linkinfo);

    Ok(b.finish())
}

pub fn build_xfrm_dellink(seq: u32, ifname: &str) -> Result<Vec<u8>, NetlinkError> {
    validate_ifname(ifname)?;
    let flags = NLM_F_REQUEST | NLM_F_ACK;
    let mut b = NlBuilder::new(RTM_DELLINK, flags, seq);
    push_ifinfomsg(&mut b, AF_UNSPEC_U8, 0, 0, 0);
    b.push_attr_cstr(IFLA_IFNAME, ifname);
    Ok(b.finish())
}

pub fn build_link_set_up_mtu(seq: u32, ifindex: u32, mtu: u32) -> Vec<u8> {
    let flags = NLM_F_REQUEST | NLM_F_ACK;
    let mut b = NlBuilder::new(RTM_NEWLINK, flags, seq);
    push_ifinfomsg(&mut b, AF_UNSPEC_U8, ifindex as i32, IFF_UP_U32, IFF_UP_U32);
    if mtu > 0 {
        b.push_attr_u32(IFLA_MTU, mtu);
    }
    b.finish()
}

pub fn build_addr_msg(
    seq: u32,
    add: bool,
    ifindex: u32,
    addr: IpAddr,
    prefix_len: u8,
) -> Result<Vec<u8>, NetlinkError> {
    let (family, max_prefix, octets): (u8, u8, Vec<u8>) = match addr {
        IpAddr::V4(v4) => (AF_INET_U8, 32, v4.octets().to_vec()),
        IpAddr::V6(v6) => (AF_INET6_U8, 128, v6.octets().to_vec()),
    };
    if prefix_len > max_prefix {
        return Err(NetlinkError::InvalidPrefixLen);
    }
    let msg_type = if add { RTM_NEWADDR } else { RTM_DELADDR };
    let flags = if add {
        NLM_F_REQUEST | NLM_F_ACK | NLM_F_CREATE | NLM_F_REPLACE
    } else {
        NLM_F_REQUEST | NLM_F_ACK
    };

    let mut b = NlBuilder::new(msg_type, flags, seq);
    let mut hdr = [0u8; IFADDRMSG_LEN];
    hdr[0] = family;
    hdr[1] = prefix_len;
    hdr[2] = 0;
    hdr[3] = RT_SCOPE_UNIVERSE;
    hdr[4..8].copy_from_slice(&ifindex.to_ne_bytes());
    b.push_bytes(&hdr);
    b.push_attr(IFA_LOCAL, &octets);
    b.push_attr(IFA_ADDRESS, &octets);
    Ok(b.finish())
}

pub fn build_route_msg(seq: u32, spec: &RouteSpec) -> Result<Vec<u8>, NetlinkError> {
    let msg_type = if spec.add {
        RTM_NEWROUTE
    } else {
        RTM_DELROUTE
    };
    let flags = if spec.add {
        NLM_F_REQUEST | NLM_F_ACK | NLM_F_CREATE | NLM_F_REPLACE
    } else {
        NLM_F_REQUEST | NLM_F_ACK
    };

    let dst_len = if let Some((ip, pfx)) = spec.dst {
        check_family(spec.family, ip)?;
        let max_pfx = match ip {
            IpAddr::V4(_) => 32,
            IpAddr::V6(_) => 128,
        };
        if pfx > max_pfx {
            return Err(NetlinkError::InvalidPrefixLen);
        }
        pfx
    } else {
        0
    };
    if let Some(gw) = spec.gateway {
        check_family(spec.family, gw)?;
    }

    let mut b = NlBuilder::new(msg_type, flags, seq);
    let mut hdr = [0u8; RTMSG_LEN];
    hdr[0] = spec.family;
    hdr[1] = dst_len;
    hdr[2] = 0;
    hdr[3] = 0;
    hdr[4] = if spec.table <= 255 {
        spec.table as u8
    } else {
        RT_TABLE_UNSPEC
    };
    hdr[5] = RTPROT_BOOT;
    hdr[6] = if spec.gateway.is_some() {
        RT_SCOPE_UNIVERSE
    } else {
        RT_SCOPE_LINK
    };
    hdr[7] = RTN_UNICAST;
    b.push_bytes(&hdr);

    if spec.table > 255 {
        b.push_attr_u32(RTA_TABLE, spec.table);
    }
    if let Some((ip, _)) = spec.dst {
        b.push_attr(RTA_DST, &ip_octets(ip));
    }
    if let Some(gw) = spec.gateway {
        b.push_attr(RTA_GATEWAY, &ip_octets(gw));
    }
    if spec.oif_index > 0 {
        b.push_attr_u32(RTA_OIF, spec.oif_index);
    }
    Ok(b.finish())
}

pub fn build_rule_msg(seq: u32, spec: &PolicyRuleSpec) -> Result<Vec<u8>, NetlinkError> {
    let msg_type = if spec.add { RTM_NEWRULE } else { RTM_DELRULE };
    let flags = if spec.add {
        NLM_F_REQUEST | NLM_F_ACK | NLM_F_CREATE | NLM_F_EXCL
    } else {
        NLM_F_REQUEST | NLM_F_ACK
    };

    let mut b = NlBuilder::new(msg_type, flags, seq);
    let mut hdr = [0u8; FIB_RULE_HDR_LEN];
    hdr[0] = spec.family;
    hdr[4] = if spec.table <= 255 {
        spec.table as u8
    } else {
        RT_TABLE_UNSPEC
    };
    hdr[7] = FR_ACT_TO_TBL;
    b.push_bytes(&hdr);

    b.push_attr_u32(FRA_PRIORITY, spec.priority);
    if spec.table > 255 {
        b.push_attr_u32(FRA_TABLE, spec.table);
    }
    if let Some((mark, mask)) = spec.fwmark {
        b.push_attr_u32(FRA_FWMARK, mark);
        b.push_attr_u32(FRA_FWMASK, mask);
    }
    if let Some(ref iif) = spec.iifname {
        validate_ifname(iif)?;
        b.push_attr_cstr(FRA_IIFNAME, iif);
    }
    Ok(b.finish())
}

pub fn parse_netlink_ack(buf: &[u8]) -> Result<(), NetlinkError> {
    if buf.len() < NLMSG_HDRLEN + 4 {
        return Err(NetlinkError::TruncatedResponse);
    }
    let nlmsg_len = u32::from_ne_bytes([buf[0], buf[1], buf[2], buf[3]]) as usize;
    let nlmsg_type = u16::from_ne_bytes([buf[4], buf[5]]);
    if nlmsg_len < NLMSG_HDRLEN + 4 || nlmsg_len > buf.len() {
        return Err(NetlinkError::TruncatedResponse);
    }
    if nlmsg_type != NLMSG_ERROR {
        return Ok(());
    }
    let err = i32::from_ne_bytes([buf[16], buf[17], buf[18], buf[19]]);
    if err == 0 {
        Ok(())
    } else {
        Err(NetlinkError::KernelErrno(-err))
    }
}

pub fn parse_netlink_ack_matching(
    buf: &[u8],
    expected_seq: u32,
) -> Result<Option<()>, NetlinkError> {
    let mut off = 0usize;
    while off + NLMSG_HDRLEN <= buf.len() {
        let slice = &buf[off..];
        let nlmsg_len = u32::from_ne_bytes([slice[0], slice[1], slice[2], slice[3]]) as usize;
        let nlmsg_type = u16::from_ne_bytes([slice[4], slice[5]]);
        let nlmsg_seq = u32::from_ne_bytes([slice[8], slice[9], slice[10], slice[11]]);
        if nlmsg_len < NLMSG_HDRLEN || nlmsg_len > slice.len() {
            return Err(NetlinkError::TruncatedResponse);
        }
        if nlmsg_type == NLMSG_ERROR && nlmsg_seq == expected_seq {
            if nlmsg_len < NLMSG_HDRLEN + 4 {
                return Err(NetlinkError::TruncatedResponse);
            }
            let err = i32::from_ne_bytes([slice[16], slice[17], slice[18], slice[19]]);
            return if err == 0 {
                Ok(Some(()))
            } else {
                Err(NetlinkError::KernelErrno(-err))
            };
        }
        let step = align4(nlmsg_len);
        if step == 0 {
            break;
        }
        match off.checked_add(step) {
            Some(next) => off = next,
            None => break,
        }
    }
    Ok(None)
}

fn check_family(family: u8, ip: IpAddr) -> Result<(), NetlinkError> {
    match (family, ip) {
        (AF_INET_U8, IpAddr::V4(_)) | (AF_INET6_U8, IpAddr::V6(_)) => Ok(()),
        _ => Err(NetlinkError::FamilyMismatch),
    }
}

fn ip_octets(ip: IpAddr) -> Vec<u8> {
    match ip {
        IpAddr::V4(v4) => v4.octets().to_vec(),
        IpAddr::V6(v6) => v6.octets().to_vec(),
    }
}

pub trait XfrmNetdevOps {
    fn create_xfrm_link(
        &mut self,
        ifname: &str,
        if_id: u32,
        phys_ifname: Option<&str>,
    ) -> Result<u32, NetlinkError>;
    fn delete_xfrm_link(&mut self, ifname: &str) -> Result<(), NetlinkError>;
    fn set_link_up_mtu(&mut self, ifindex: u32, mtu: u32) -> Result<(), NetlinkError>;
    fn add_address(&mut self, ifindex: u32, addr: IpAddr, prefix_len: u8) -> Result<(), NetlinkError>;
    fn add_default_route(&mut self, ifindex: u32, table: u32, family: u8) -> Result<(), NetlinkError>;
    fn add_policy_rule(&mut self, spec: &PolicyRuleSpec) -> Result<(), NetlinkError>;
    fn delete_policy_rule(&mut self, spec: &PolicyRuleSpec) -> Result<(), NetlinkError>;
}

#[cfg(any(target_os = "android", target_os = "linux"))]
pub struct NetlinkXfrmManager {
    fd: libc::c_int,
    seq: u32,
}

#[cfg(any(target_os = "android", target_os = "linux"))]
impl NetlinkXfrmManager {
    pub fn open() -> Result<Self, NetlinkError> {
        let fd = unsafe {
            libc::socket(
                libc::AF_NETLINK,
                libc::SOCK_RAW | libc::SOCK_CLOEXEC,
                libc::NETLINK_ROUTE,
            )
        };
        if fd < 0 {
            return Err(NetlinkError::Io(std::io::Error::last_os_error().to_string()));
        }
        let tv = libc::timeval {
            tv_sec: 5,
            tv_usec: 0,
        };
        let _ = unsafe {
            libc::setsockopt(
                fd,
                libc::SOL_SOCKET,
                libc::SO_RCVTIMEO,
                (&raw const tv).cast::<libc::c_void>(),
                std::mem::size_of::<libc::timeval>() as libc::socklen_t,
            )
        };
        let mut sa: libc::sockaddr_nl = unsafe { std::mem::zeroed() };
        sa.nl_family = libc::AF_NETLINK as libc::sa_family_t;
        let rc = unsafe {
            libc::bind(
                fd,
                (&raw const sa).cast::<libc::sockaddr>(),
                std::mem::size_of::<libc::sockaddr_nl>() as libc::socklen_t,
            )
        };
        if rc != 0 {
            let err = std::io::Error::last_os_error().to_string();
            unsafe {
                libc::close(fd);
            }
            return Err(NetlinkError::Io(err));
        }
        Ok(Self { fd, seq: 1 })
    }

    fn next_seq(&mut self) -> u32 {
        let s = self.seq;
        self.seq = self.seq.wrapping_add(1).max(1);
        s
    }

    fn send_and_ack(&mut self, seq: u32, msg: &[u8]) -> Result<(), NetlinkError> {
        let mut dst: libc::sockaddr_nl = unsafe { std::mem::zeroed() };
        dst.nl_family = libc::AF_NETLINK as libc::sa_family_t;

        loop {
            let sent = unsafe {
                libc::sendto(
                    self.fd,
                    msg.as_ptr().cast::<libc::c_void>(),
                    msg.len(),
                    0,
                    (&raw const dst).cast::<libc::sockaddr>(),
                    std::mem::size_of::<libc::sockaddr_nl>() as libc::socklen_t,
                )
            };
            if sent < 0 {
                let err = std::io::Error::last_os_error();
                if err.kind() == std::io::ErrorKind::Interrupted {
                    continue;
                }
                return Err(NetlinkError::Io(err.to_string()));
            }
            if sent as usize != msg.len() {
                return Err(NetlinkError::Io("short netlink send".to_string()));
            }
            break;
        }

        let mut rsp = [0u8; 4096];
        loop {
            let mut from: libc::sockaddr_nl = unsafe { std::mem::zeroed() };
            let mut from_len = std::mem::size_of::<libc::sockaddr_nl>() as libc::socklen_t;
            let n = unsafe {
                libc::recvfrom(
                    self.fd,
                    rsp.as_mut_ptr().cast::<libc::c_void>(),
                    rsp.len(),
                    0,
                    (&raw mut from).cast::<libc::sockaddr>(),
                    &raw mut from_len,
                )
            };
            if n < 0 {
                let err = std::io::Error::last_os_error();
                if err.kind() == std::io::ErrorKind::Interrupted {
                    continue;
                }
                return Err(NetlinkError::Io(err.to_string()));
            }
            if (from_len as usize) < std::mem::size_of::<libc::sockaddr_nl>()
                || from.nl_family != libc::AF_NETLINK as libc::sa_family_t
                || from.nl_pid != 0
            {
                continue;
            }
            if let Some(()) = parse_netlink_ack_matching(&rsp[..n as usize], seq)? {
                return Ok(());
            }
        }
    }

    fn ifname_to_index(ifname: &str) -> Option<u32> {
        let c = std::ffi::CString::new(ifname).ok()?;
        let idx = unsafe { libc::if_nametoindex(c.as_ptr()) };
        if idx == 0 {
            None
        } else {
            Some(idx)
        }
    }
}

#[cfg(any(target_os = "android", target_os = "linux"))]
impl Drop for NetlinkXfrmManager {
    fn drop(&mut self) {
        if self.fd >= 0 {
            unsafe {
                libc::close(self.fd);
            }
        }
    }
}

#[cfg(any(target_os = "android", target_os = "linux"))]
impl XfrmNetdevOps for NetlinkXfrmManager {
    fn create_xfrm_link(
        &mut self,
        ifname: &str,
        if_id: u32,
        phys_ifname: Option<&str>,
    ) -> Result<u32, NetlinkError> {
        let phys_idx = phys_ifname.and_then(Self::ifname_to_index);
        let seq = self.next_seq();
        let msg = build_xfrm_newlink(seq, ifname, if_id, phys_idx)?;
        match self.send_and_ack(seq, &msg) {
            Ok(()) | Err(NetlinkError::KernelErrno(libc::EEXIST)) => {}
            Err(e) => return Err(e),
        }
        Self::ifname_to_index(ifname).ok_or(NetlinkError::InvalidInterfaceName)
    }

    fn delete_xfrm_link(&mut self, ifname: &str) -> Result<(), NetlinkError> {
        let seq = self.next_seq();
        let msg = build_xfrm_dellink(seq, ifname)?;
        match self.send_and_ack(seq, &msg) {
            Ok(()) | Err(NetlinkError::KernelErrno(libc::ENODEV)) => Ok(()),
            Err(e) => Err(e),
        }
    }

    fn set_link_up_mtu(&mut self, ifindex: u32, mtu: u32) -> Result<(), NetlinkError> {
        let seq = self.next_seq();
        let msg = build_link_set_up_mtu(seq, ifindex, mtu);
        self.send_and_ack(seq, &msg)
    }

    fn add_address(&mut self, ifindex: u32, addr: IpAddr, prefix_len: u8) -> Result<(), NetlinkError> {
        let seq = self.next_seq();
        let msg = build_addr_msg(seq, true, ifindex, addr, prefix_len)?;
        match self.send_and_ack(seq, &msg) {
            Ok(()) | Err(NetlinkError::KernelErrno(libc::EEXIST)) => Ok(()),
            Err(e) => Err(e),
        }
    }

    fn add_default_route(&mut self, ifindex: u32, table: u32, family: u8) -> Result<(), NetlinkError> {
        let seq = self.next_seq();
        let msg = build_route_msg(
            seq,
            &RouteSpec {
                add: true,
                family,
                table,
                oif_index: ifindex,
                dst: None,
                gateway: None,
            },
        )?;
        match self.send_and_ack(seq, &msg) {
            Ok(()) | Err(NetlinkError::KernelErrno(libc::EEXIST)) => Ok(()),
            Err(e) => Err(e),
        }
    }

    fn add_policy_rule(&mut self, spec: &PolicyRuleSpec) -> Result<(), NetlinkError> {
        let seq = self.next_seq();
        let msg = build_rule_msg(seq, spec)?;
        match self.send_and_ack(seq, &msg) {
            Ok(()) | Err(NetlinkError::KernelErrno(libc::EEXIST)) => Ok(()),
            Err(e) => Err(e),
        }
    }

    fn delete_policy_rule(&mut self, spec: &PolicyRuleSpec) -> Result<(), NetlinkError> {
        let mut del_spec = spec.clone();
        del_spec.add = false;
        let seq = self.next_seq();
        let msg = build_rule_msg(seq, &del_spec)?;
        match self.send_and_ack(seq, &msg) {
            Ok(()) | Err(NetlinkError::KernelErrno(libc::ENOENT)) => Ok(()),
            Err(e) => Err(e),
        }
    }
}
