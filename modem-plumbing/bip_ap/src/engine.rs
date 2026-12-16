// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#![forbid(unsafe_code)]

use std::io;

use crate::channels::{ChannelConfig, ChannelManager};
use crate::netlink::WlanStatus;
use crate::wire::{
    decode_message, encode_handshake_req, encode_ilm_frame, encode_message, AgentFrame,
    BipMessage, FrameDecoder, HandshakeInfo, WireError,
};

pub trait BipTransport {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize>;
    fn write_all(&mut self, buf: &[u8]) -> io::Result<()>;
}

#[derive(Debug)]
pub enum EngineError {
    Io(io::Error),
    Wire(WireError),
    UnexpectedFrameDuringHandshake,
    Closed,
}

impl From<io::Error> for EngineError {
    fn from(e: io::Error) -> Self {
        EngineError::Io(e)
    }
}

impl From<WireError> for EngineError {
    fn from(e: WireError) -> Self {
        EngineError::Wire(e)
    }
}

pub struct BipEngine {
    decoder: FrameDecoder,
    channels: ChannelManager,
    wlan: WlanStatus,
    tx_seq: u32,
    handshake_info: Option<HandshakeInfo>,
}

impl BipEngine {
    pub fn new(config: ChannelConfig) -> Self {
        Self {
            decoder: FrameDecoder::new(),
            channels: ChannelManager::new(config),
            wlan: WlanStatus::new("wlan0"),
            tx_seq: 0,
            handshake_info: None,
        }
    }

    pub fn wlan_status(&self) -> &WlanStatus {
        &self.wlan
    }

    pub fn update_wlan_status(&mut self, status: WlanStatus) {
        self.wlan = status;
    }

    pub fn handshake_info(&self) -> Option<HandshakeInfo> {
        self.handshake_info
    }

    pub fn channels(&self) -> &ChannelManager {
        &self.channels
    }

    pub fn send_handshake_req<T: BipTransport>(&mut self, transport: &mut T) -> io::Result<()> {
        let req = encode_handshake_req();
        write_with_eintr_retry(transport, &req)
    }

    pub fn perform_handshake<T: BipTransport>(
        &mut self,
        transport: &mut T,
        max_polls: usize,
    ) -> Result<HandshakeInfo, EngineError> {
        self.send_handshake_req(transport)?;
        let mut buf = [0u8; 512];
        for _ in 0..max_polls {
            match transport.read(&mut buf) {
                Ok(0) => return Err(EngineError::Closed),
                Ok(n) => {
                    self.decoder.push(&buf[..n])?;
                    if let Some(frame) = self.decoder.next_frame()? {
                        match frame {
                            AgentFrame::HandshakeRsp(info) => {
                                self.handshake_info = Some(info);
                                return Ok(info);
                            }
                            _ => return Err(EngineError::UnexpectedFrameDuringHandshake),
                        }
                    }
                }
                Err(e)
                    if e.kind() == io::ErrorKind::Interrupted
                        || e.kind() == io::ErrorKind::WouldBlock =>
                {
                    continue;
                }
                Err(e) => return Err(EngineError::Io(e)),
            }
        }
        Err(EngineError::Io(io::Error::new(
            io::ErrorKind::TimedOut,
            "handshake response timeout",
        )))
    }

    pub fn step<T: BipTransport>(&mut self, transport: &mut T) -> Result<usize, EngineError> {
        let mut processed = 0usize;
        let mut buf = [0u8; 4096];
        match transport.read(&mut buf) {
            Ok(0) => return Err(EngineError::Closed),
            Ok(n) => {
                self.decoder.push(&buf[..n])?;
                while let Some(frame) = self.decoder.next_frame()? {
                    processed += 1;
                    self.handle_frame(transport, frame)?;
                }
            }
            Err(e)
                if e.kind() == io::ErrorKind::Interrupted
                    || e.kind() == io::ErrorKind::WouldBlock => {}
            Err(e) => return Err(EngineError::Io(e)),
        }
        let events = self.channels.poll_events();
        for ev in events {
            self.send_message(transport, &ev)?;
            processed += 1;
        }
        Ok(processed)
    }

    fn handle_frame<T: BipTransport>(
        &mut self,
        transport: &mut T,
        frame: AgentFrame,
    ) -> Result<(), EngineError> {
        match frame {
            AgentFrame::HandshakeReq => {
                self.send_handshake_req(transport)?;
            }
            AgentFrame::HandshakeRsp(info) => {
                self.handshake_info = Some(info);
            }
            AgentFrame::Data(pkt) => {
                let msg = match decode_message(&pkt) {
                    Ok(m) => m,
                    Err(_) => return Ok(()),
                };
                if let Some(reply) = self.dispatch_message(msg) {
                    self.send_message(transport, &reply)?;
                }
            }
        }
        Ok(())
    }

    fn dispatch_message(&mut self, msg: BipMessage) -> Option<BipMessage> {
        match msg {
            BipMessage::UiccCreateConnectionReq {
                sim_id,
                channel_id,
                port,
                protocol,
            } => {
                let (status, link_status) =
                    self.channels
                        .uicc_create_connection(sim_id, channel_id, port, protocol);
                Some(BipMessage::UiccCreateConnectionRsp {
                    sim_id,
                    channel_id,
                    status,
                    link_status,
                })
            }
            BipMessage::UiccCloseConnectionReq {
                sim_id,
                channel_id,
                close_action,
            } => {
                let (status, link_status) =
                    self.channels
                        .uicc_close_connection(sim_id, channel_id, close_action);
                Some(BipMessage::UiccCloseConnectionRsp {
                    sim_id,
                    channel_id,
                    status,
                    link_status,
                })
            }
            BipMessage::UiccSendDataReq {
                sim_id,
                channel_id,
                data,
            } => {
                let status = self.channels.uicc_send_data(sim_id, channel_id, &data);
                Some(BipMessage::UiccSendDataRsp {
                    sim_id,
                    channel_id,
                    status,
                })
            }
            BipMessage::UiccRecvDataCnf { sim_id, channel_id } => {
                self.channels.uicc_recv_cnf(sim_id, channel_id);
                None
            }
            BipMessage::UiccSimErrorInd { sim_id } => {
                let (status, link_status) = self.channels.handle_sim_error(sim_id);
                Some(BipMessage::UiccSimErrorRsp {
                    sim_id,
                    status,
                    link_status,
                })
            }
            BipMessage::UiccChannelStatusCnf { .. } => None,
            BipMessage::ClientOpenChannelReq {
                sim_id,
                channel_id,
                addr,
                port,
                protocol,
                bind_wlan,
            } => {
                let (status, link_status) = self.channels.client_open_channel(
                    sim_id, channel_id, addr, port, protocol, bind_wlan,
                );
                Some(BipMessage::ClientOpenChannelRsp {
                    sim_id,
                    channel_id,
                    status,
                    link_status,
                })
            }
            BipMessage::ClientCloseChannelReq { sim_id, channel_id } => {
                let (status, link_status) =
                    self.channels.client_close_channel(sim_id, channel_id);
                Some(BipMessage::ClientCloseChannelRsp {
                    sim_id,
                    channel_id,
                    status,
                    link_status,
                })
            }
            BipMessage::ClientSendDataReq {
                sim_id,
                channel_id,
                data,
            } => {
                let status = self.channels.client_send_data(sim_id, channel_id, &data);
                Some(BipMessage::ClientSendDataRsp {
                    sim_id,
                    channel_id,
                    status,
                })
            }
            BipMessage::ClientRecvDataCnf { sim_id, channel_id } => {
                self.channels.client_recv_cnf(sim_id, channel_id);
                None
            }
            BipMessage::WifiStatusReq { sim_id } => Some(BipMessage::WifiStatusRsp {
                sim_id,
                connected: self.wlan.is_connected(),
                ipv4: self.wlan.ipv4,
                ipv6: self.wlan.ipv6,
            }),
            _ => None,
        }
    }

    fn send_message<T: BipTransport>(
        &mut self,
        transport: &mut T,
        msg: &BipMessage,
    ) -> Result<(), EngineError> {
        self.tx_seq = self.tx_seq.wrapping_add(1).max(1);
        let pkt = encode_message(self.tx_seq, msg)?;
        let raw = encode_ilm_frame(&pkt)?;
        write_with_eintr_retry(transport, &raw)?;
        Ok(())
    }
}

fn write_with_eintr_retry<T: BipTransport>(transport: &mut T, data: &[u8]) -> io::Result<()> {
    let mut retries = 0u32;
    loop {
        match transport.write_all(data) {
            Ok(()) => return Ok(()),
            Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
            Err(e) if e.kind() == io::ErrorKind::WouldBlock => {
                retries += 1;
                if retries > 50 {
                    return Err(io::Error::new(io::ErrorKind::TimedOut, "tx wouldblock"));
                }
                std::thread::sleep(std::time::Duration::from_millis(5));
            }
            Err(e) => return Err(e),
        }
    }
}
