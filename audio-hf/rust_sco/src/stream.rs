// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

use crate::cvsd::{CvsdDecoder, CvsdEncoder};
use crate::msbc::{
    msbc_header_valid, MsbcDecoder, MsbcEncoder, MSBC_FRAME_BYTES, MSBC_PCM_SAMPLES, MSBC_SYNCWORD,
};
use crate::plc::PlcState;
use crate::resample::{Decimator48k, Interpolator48k};
use crate::{
    SCO_PACKET_CLIENT_FRAMES_48K, SCO_RX_PACKET_BYTES, SCO_RX_PAYLOAD_BYTES, SCO_TX_PACKET_BYTES,
};

const H2_SYNC_BYTE0: u8 = 0x01;
const H2_SEQ_BYTES: [u8; 4] = [0x08, 0x38, 0xC8, 0xF8];
const RX_RING_CAP: usize = 240;
const OUT_FIFO_CAP: usize = 4096;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct InvalidInput;

#[inline]
fn is_h2_seq_byte(b: u8) -> bool {
    matches!(b, 0x08 | 0x38 | 0xC8 | 0xF8)
}

pub struct ScoRx {
    wb: bool,
    cvsd: CvsdDecoder,
    msbc: MsbcDecoder,
    plc: PlcState,
    interp: Interpolator48k,
    rx_bytes: [u8; RX_RING_CAP],
    rx_valid: [bool; RX_RING_CAP],
    rx_len: usize,
    synced: bool,
    out_fifo: [i16; OUT_FIFO_CAP],
    out_head: usize,
    out_len: usize,
}

impl ScoRx {
    pub fn new(wb: bool) -> Self {
        Self {
            wb,
            cvsd: CvsdDecoder::new(),
            msbc: MsbcDecoder::new(),
            plc: PlcState::new(wb),
            interp: Interpolator48k::new(),
            rx_bytes: [0; RX_RING_CAP],
            rx_valid: [false; RX_RING_CAP],
            rx_len: 0,
            synced: false,
            out_fifo: [0; OUT_FIFO_CAP],
            out_head: 0,
            out_len: 0,
        }
    }

    pub fn reset(&mut self, wb: bool) {
        self.wb = wb;
        self.cvsd.reset();
        self.msbc.reset();
        self.plc.reset(wb);
        self.interp.reset();
        self.rx_bytes = [0; RX_RING_CAP];
        self.rx_valid = [false; RX_RING_CAP];
        self.rx_len = 0;
        self.synced = false;
        self.out_head = 0;
        self.out_len = 0;
    }

    #[allow(unknown_lints, clippy::manual_is_multiple_of)]
    pub fn push_rx_packets(&mut self, raw: &[u8]) -> Result<(), InvalidInput> {
        if raw.len() % SCO_RX_PACKET_BYTES != 0 {
            return Err(InvalidInput);
        }
        for pkt in raw.chunks_exact(SCO_RX_PACKET_BYTES) {
            let valid = u16::from_le_bytes([pkt[30], pkt[31]]) != 0;
            if self.wb {
                self.push_msbc_chunk(&pkt[..SCO_RX_PAYLOAD_BYTES], valid);
            } else {
                self.push_cvsd_chunk(&pkt[..SCO_RX_PAYLOAD_BYTES], valid);
            }
        }
        Ok(())
    }

    pub fn available_48k(&self) -> usize {
        self.out_len
    }

    pub fn pop_48k(&mut self, dst: &mut [i16], channels: usize) -> usize {
        if channels != 1 && channels != 2 {
            return 0;
        }
        let requested = dst.len() / channels;
        let count = requested.min(self.out_len);
        for i in 0..count {
            let sample = self.out_fifo[self.out_head];
            self.out_head = (self.out_head + 1) % OUT_FIFO_CAP;
            if channels == 2 {
                dst[i * 2] = sample;
                dst[i * 2 + 1] = sample;
            } else {
                dst[i] = sample;
            }
        }
        self.out_len -= count;
        count
    }

    fn push_fifo_48k(&mut self, samples: &[i16]) {
        for &s in samples {
            if self.out_len == OUT_FIFO_CAP {
                self.out_head = (self.out_head + 1) % OUT_FIFO_CAP;
                self.out_len -= 1;
            }
            let tail = (self.out_head + self.out_len) % OUT_FIFO_CAP;
            self.out_fifo[tail] = s;
            self.out_len += 1;
        }
    }

    fn push_cvsd_chunk(&mut self, payload: &[u8], valid: bool) {
        let mut pcm_8k = [0i16; 30];
        if valid {
            let mut chunk = [0u8; 30];
            chunk.copy_from_slice(payload);
            self.cvsd.decode_chunk_30b(&chunk, &mut pcm_8k);
            self.plc.good_frame(&mut pcm_8k);
        } else {
            self.cvsd.decay_on_loss();
            self.plc.bad_frame(&mut pcm_8k);
        }
        let mut pcm_48k = [0i16; 180];
        self.interp.interp_6x(&pcm_8k, &mut pcm_48k);
        self.push_fifo_48k(&pcm_48k);
    }

    fn consume_rx_ring(&mut self, n: usize) {
        let drop = n.min(self.rx_len);
        if drop == 0 {
            return;
        }
        let rem = self.rx_len - drop;
        self.rx_bytes.copy_within(drop..self.rx_len, 0);
        self.rx_valid.copy_within(drop..self.rx_len, 0);
        self.rx_len = rem;
    }

    fn all_valid_in(&self, start: usize, len: usize) -> bool {
        if start + len > self.rx_len {
            return false;
        }
        self.rx_valid[start..start + len].iter().all(|&v| v)
    }

    fn valid_msbc_at(&self, offset: usize) -> bool {
        if offset + SCO_TX_PACKET_BYTES > self.rx_len {
            return false;
        }
        if !self.all_valid_in(offset, SCO_TX_PACKET_BYTES) {
            return false;
        }
        if self.rx_bytes[offset] != H2_SYNC_BYTE0
            || !is_h2_seq_byte(self.rx_bytes[offset + 1])
            || self.rx_bytes[offset + 2] != MSBC_SYNCWORD
        {
            return false;
        }
        let mut frame = [0u8; MSBC_FRAME_BYTES];
        frame.copy_from_slice(&self.rx_bytes[offset + 2..offset + 2 + MSBC_FRAME_BYTES]);
        msbc_header_valid(&frame)
    }

    fn emit_msbc_plc(&mut self) {
        let mut pcm_16k = [0i16; MSBC_PCM_SAMPLES];
        self.plc.bad_frame(&mut pcm_16k);
        let mut pcm_48k = [0i16; SCO_PACKET_CLIENT_FRAMES_48K];
        self.interp.interp_3x(&pcm_16k, &mut pcm_48k);
        self.push_fifo_48k(&pcm_48k);
    }

    fn push_msbc_chunk(&mut self, payload: &[u8], valid: bool) {
        if self.rx_len + SCO_RX_PAYLOAD_BYTES > RX_RING_CAP {
            let overflow = self.rx_len + SCO_RX_PAYLOAD_BYTES - RX_RING_CAP;
            self.consume_rx_ring(overflow);
        }
        let start = self.rx_len;
        self.rx_bytes[start..start + SCO_RX_PAYLOAD_BYTES].copy_from_slice(payload);
        self.rx_valid[start..start + SCO_RX_PAYLOAD_BYTES].fill(valid);
        self.rx_len += SCO_RX_PAYLOAD_BYTES;

        while self.rx_len >= SCO_TX_PACKET_BYTES {
            if self.valid_msbc_at(0) {
                let mut frame = [0u8; MSBC_FRAME_BYTES];
                frame.copy_from_slice(&self.rx_bytes[2..2 + MSBC_FRAME_BYTES]);
                let mut pcm_16k = [0i16; MSBC_PCM_SAMPLES];
                if self.msbc.decode_frame(&frame, &mut pcm_16k) {
                    self.plc.good_frame(&mut pcm_16k);
                    let mut pcm_48k = [0i16; SCO_PACKET_CLIENT_FRAMES_48K];
                    self.interp.interp_3x(&pcm_16k, &mut pcm_48k);
                    self.push_fifo_48k(&pcm_48k);
                    self.synced = true;
                    self.consume_rx_ring(SCO_TX_PACKET_BYTES);
                    continue;
                }
            }

            let mut found = None;
            let max_scan = (self.rx_len - SCO_TX_PACKET_BYTES).min(SCO_TX_PACKET_BYTES - 1);
            for offset in 1..=max_scan {
                if self.valid_msbc_at(offset) {
                    found = Some(offset);
                    break;
                }
            }
            if let Some(offset) = found {
                self.consume_rx_ring(offset);
                if self.synced && offset >= 45 {
                    self.emit_msbc_plc();
                }
                continue;
            }

            if (!self.all_valid_in(0, SCO_TX_PACKET_BYTES)
                && (self.synced || !self.all_valid_in(SCO_RX_PAYLOAD_BYTES, SCO_RX_PAYLOAD_BYTES)))
                || self.rx_len >= SCO_TX_PACKET_BYTES * 2
            {
                self.consume_rx_ring(SCO_TX_PACKET_BYTES);
                self.emit_msbc_plc();
            } else {
                break;
            }
        }
    }
}

pub struct ScoTx {
    wb: bool,
    cvsd: CvsdEncoder,
    msbc: MsbcEncoder,
    decim: Decimator48k,
    h2_seq: u8,
    stage_48k: [i16; SCO_PACKET_CLIENT_FRAMES_48K],
    stage_len: usize,
}

impl ScoTx {
    pub fn new(wb: bool) -> Self {
        Self {
            wb,
            cvsd: CvsdEncoder::new(),
            msbc: MsbcEncoder::new(),
            decim: Decimator48k::new(),
            h2_seq: 0,
            stage_48k: [0; SCO_PACKET_CLIENT_FRAMES_48K],
            stage_len: 0,
        }
    }

    pub fn reset(&mut self, wb: bool) {
        self.wb = wb;
        self.cvsd.reset();
        self.msbc.reset();
        self.decim.reset();
        self.h2_seq = 0;
        self.stage_48k = [0; SCO_PACKET_CLIENT_FRAMES_48K];
        self.stage_len = 0;
    }

    pub fn staged_frames_48k(&self) -> usize {
        self.stage_len
    }

    #[allow(unknown_lints, clippy::manual_is_multiple_of)]
    pub fn push_48k(
        &mut self,
        src: &[i16],
        channels: usize,
        out_packets: &mut [u8],
    ) -> Result<usize, InvalidInput> {
        if channels != 1 && channels != 2 {
            return Err(InvalidInput);
        }
        if src.len() % channels != 0 {
            return Err(InvalidInput);
        }
        let frames = src.len() / channels;
        let max_packets = (self.stage_len + frames) / SCO_PACKET_CLIENT_FRAMES_48K;
        if out_packets.len() < max_packets * SCO_TX_PACKET_BYTES {
            return Err(InvalidInput);
        }
        let mut written = 0usize;
        for i in 0..frames {
            let mono = if channels == 2 {
                ((i32::from(src[i * 2]) + i32::from(src[i * 2 + 1])) / 2) as i16
            } else {
                src[i]
            };
            self.stage_48k[self.stage_len] = mono;
            self.stage_len += 1;
            if self.stage_len == SCO_PACKET_CLIENT_FRAMES_48K {
                let mut pkt = [0u8; SCO_TX_PACKET_BYTES];
                self.encode_staged_packet(&mut pkt);
                out_packets[written..written + SCO_TX_PACKET_BYTES].copy_from_slice(&pkt);
                written += SCO_TX_PACKET_BYTES;
                self.stage_len = 0;
            }
        }
        Ok(written)
    }

    pub fn flush_tail(&mut self, out_packet: &mut [u8]) -> Result<usize, InvalidInput> {
        if self.stage_len == 0 {
            return Ok(0);
        }
        if out_packet.len() < SCO_TX_PACKET_BYTES {
            return Err(InvalidInput);
        }
        self.stage_48k[self.stage_len..SCO_PACKET_CLIENT_FRAMES_48K].fill(0);
        let mut pkt = [0u8; SCO_TX_PACKET_BYTES];
        self.encode_staged_packet(&mut pkt);
        out_packet[..SCO_TX_PACKET_BYTES].copy_from_slice(&pkt);
        self.stage_len = 0;
        Ok(SCO_TX_PACKET_BYTES)
    }

    fn encode_staged_packet(&mut self, out_60: &mut [u8; SCO_TX_PACKET_BYTES]) {
        if self.wb {
            let mut pcm_16k = [0i16; MSBC_PCM_SAMPLES];
            self.decim.decim_3x(&self.stage_48k, &mut pcm_16k);
            let mut frame = [0u8; MSBC_FRAME_BYTES];
            self.msbc.encode_frame(&pcm_16k, &mut frame);
            out_60[0] = H2_SYNC_BYTE0;
            out_60[1] = H2_SEQ_BYTES[usize::from(self.h2_seq & 3)];
            out_60[2..2 + MSBC_FRAME_BYTES].copy_from_slice(&frame);
            out_60[59] = 0x00;
            self.h2_seq = self.h2_seq.wrapping_add(1) & 3;
        } else {
            let mut pcm_8k = [0i16; 60];
            self.decim.decim_6x(&self.stage_48k, &mut pcm_8k);
            self.cvsd.encode_frame_60b(&pcm_8k, out_60);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::msbc::msbc_crc8;

    fn pack_rx_from_tx(tx_packets: &[u8], valid: bool) -> Vec<u8> {
        assert_eq!(tx_packets.len() % SCO_RX_PAYLOAD_BYTES, 0);
        let pv = if valid { 1u16 } else { 0u16 }.to_le_bytes();
        let mut out = Vec::with_capacity((tx_packets.len() / SCO_RX_PAYLOAD_BYTES) * SCO_RX_PACKET_BYTES);
        for chunk in tx_packets.chunks_exact(SCO_RX_PAYLOAD_BYTES) {
            out.extend_from_slice(chunk);
            out.extend_from_slice(&pv);
        }
        out
    }

    fn best_aligned_snr_db(reference: &[i16], decoded: &[i16], skip: usize, max_lag: usize) -> (f64, usize) {
        let mut best_snr = f64::NEG_INFINITY;
        let mut best_lag = 0usize;
        for lag in 0..=max_lag {
            if skip + lag + 200 >= reference.len().min(decoded.len()) {
                break;
            }
            let n = decoded.len() - skip - lag;
            let n = n.min(reference.len() - skip);
            let mut sig = 0.0_f64;
            let mut err = 0.0_f64;
            for i in 0..n {
                let s = f64::from(reference[skip + i]);
                let d = f64::from(decoded[skip + lag + i]) - s;
                sig += s * s;
                err += d * d;
            }
            let snr = 10.0 * (sig / err.max(1e-9)).log10();
            if snr > best_snr {
                best_snr = snr;
                best_lag = lag;
            }
        }
        (best_snr, best_lag)
    }

    #[test]
    fn msbc_silence_vector_from_mtk_btcvsd_decodes_to_zero() {
        let frame: [u8; 57] = [
            0xad, 0x00, 0x00, 0xc5, 0x00, 0x00, 0x00, 0x00, 0x77, 0x6d, 0xb6, 0xdd, 0xdb, 0x6d,
            0xb7, 0x76, 0xdb, 0x6d, 0xdd, 0xb6, 0xdb, 0x77, 0x6d, 0xb6, 0xdd, 0xdb, 0x6d, 0xb7,
            0x76, 0xdb, 0x6d, 0xdd, 0xb6, 0xdb, 0x77, 0x6d, 0xb6, 0xdd, 0xdb, 0x6d, 0xb7, 0x76,
            0xdb, 0x6d, 0xdd, 0xb6, 0xdb, 0x77, 0x6d, 0xb6, 0xdd, 0xdb, 0x6d, 0xb7, 0x76, 0xdb,
            0x6c,
        ];
        assert_eq!(msbc_crc8(&frame), 0xC5);
        assert!(msbc_header_valid(&frame));
        let mut dec = MsbcDecoder::new();
        let mut pcm = [1i16; 120];
        assert!(dec.decode_frame(&frame, &mut pcm));
        assert!(pcm.iter().all(|&s| s == 0));
    }

    #[test]
    fn msbc_corrupt_header_and_crc_are_rejected() {
        let mut enc = MsbcEncoder::new();
        let mut dec = MsbcDecoder::new();
        let pcm_in = [0i16; 120];
        let mut frame = [0u8; 57];
        enc.encode_frame(&pcm_in, &mut frame);
        let mut out = [0i16; 120];
        assert!(dec.decode_frame(&frame, &mut out));

        let mut bad_sync = frame;
        bad_sync[0] = 0x9C;
        assert!(!dec.decode_frame(&bad_sync, &mut out));

        let mut bad_crc = frame;
        bad_crc[3] ^= 0x01;
        assert!(!dec.decode_frame(&bad_crc, &mut out));

        let mut bad_res = frame;
        bad_res[1] = 0x01;
        assert!(!dec.decode_frame(&bad_res, &mut out));
    }

    #[test]
    fn wb_msbc_48k_roundtrip_snr_and_h2_sequence() {
        let total = 360 * 16;
        let mut pcm_48k = Vec::with_capacity(total);
        for n in 0..total {
            let t = (n as f64) / 48000.0;
            let v = 12000.0 * (2.0 * std::f64::consts::PI * 1000.0 * t).sin()
                + 4000.0 * (2.0 * std::f64::consts::PI * 2600.0 * t).sin();
            pcm_48k.push(v.round() as i16);
        }
        let mut tx = ScoTx::new(true);
        let mut tx_wire = vec![0u8; 16 * SCO_TX_PACKET_BYTES];
        let n_bytes = tx.push_48k(&pcm_48k, 1, &mut tx_wire).unwrap();
        assert_eq!(n_bytes, 16 * SCO_TX_PACKET_BYTES);
        for i in 0..16 {
            let pkt = &tx_wire[i * 60..(i + 1) * 60];
            assert_eq!(pkt[0], 0x01);
            assert_eq!(pkt[1], H2_SEQ_BYTES[i & 3]);
            assert_eq!(pkt[2], 0xAD);
            assert_eq!(pkt[59], 0x00);
        }
        let rx_wire = pack_rx_from_tx(&tx_wire, true);
        let mut rx = ScoRx::new(true);
        let mut decoded = Vec::with_capacity(total);
        for pair in rx_wire.chunks_exact(SCO_RX_PACKET_BYTES * 2) {
            rx.push_rx_packets(pair).unwrap();
            let avail = rx.available_48k();
            let mut tmp = vec![0i16; avail];
            assert_eq!(rx.pop_48k(&mut tmp, 1), avail);
            decoded.extend_from_slice(&tmp);
        }
        assert_eq!(decoded.len(), total);
        let (snr, _lag) = best_aligned_snr_db(&pcm_48k, &decoded, 1000, 400);
        assert!(snr > 30.0, "WB mSBC 48k round-trip SNR too low: {snr:.2} dB");
    }

    #[test]
    fn nb_cvsd_48k_roundtrip_snr_and_lsb_order() {
        let total = 360 * 16;
        let mut pcm_48k = Vec::with_capacity(total);
        for n in 0..total {
            let t = (n as f64) / 48000.0;
            let v = 10000.0 * (2.0 * std::f64::consts::PI * 800.0 * t).sin()
                + 3000.0 * (2.0 * std::f64::consts::PI * 1700.0 * t).sin();
            pcm_48k.push(v.round() as i16);
        }
        let mut tx = ScoTx::new(false);
        let mut tx_wire = vec![0u8; 16 * SCO_TX_PACKET_BYTES];
        let n_bytes = tx.push_48k(&pcm_48k, 1, &mut tx_wire).unwrap();
        assert_eq!(n_bytes, 16 * SCO_TX_PACKET_BYTES);
        let rx_wire = pack_rx_from_tx(&tx_wire, true);
        let mut rx = ScoRx::new(false);
        let mut decoded = Vec::with_capacity(total);
        for pair in rx_wire.chunks_exact(SCO_RX_PACKET_BYTES * 2) {
            rx.push_rx_packets(pair).unwrap();
            let avail = rx.available_48k();
            let mut tmp = vec![0i16; avail];
            assert_eq!(rx.pop_48k(&mut tmp, 1), avail);
            decoded.extend_from_slice(&tmp);
        }
        assert_eq!(decoded.len(), total);
        let (snr, _lag) = best_aligned_snr_db(&pcm_48k, &decoded, 1000, 400);
        assert!(snr > 18.0, "NB CVSD 48k round-trip SNR too low: {snr:.2} dB");
    }

    #[test]
    fn wb_msbc_resyncs_across_arbitrary_byte_offsets() {
        let total = 360 * 12;
        let mut pcm_48k = Vec::with_capacity(total);
        for n in 0..total {
            let t = (n as f64) / 48000.0;
            pcm_48k.push((11000.0 * (2.0 * std::f64::consts::PI * 950.0 * t).sin()).round() as i16);
        }
        let mut tx = ScoTx::new(true);
        let mut tx_wire = vec![0u8; 12 * SCO_TX_PACKET_BYTES];
        tx.push_48k(&pcm_48k, 1, &mut tx_wire).unwrap();

        for shift in 0..SCO_TX_PACKET_BYTES {
            let mut shifted = vec![0x55u8; shift];
            shifted.extend_from_slice(&tx_wire);
            while shifted.len() % SCO_RX_PAYLOAD_BYTES != 0 {
                shifted.push(0x00);
            }
            let rx_wire = pack_rx_from_tx(&shifted, true);
            let mut rx = ScoRx::new(true);
            let mut decoded = Vec::new();
            for pkt in rx_wire.chunks_exact(SCO_RX_PACKET_BYTES) {
                rx.push_rx_packets(pkt).unwrap();
                let avail = rx.available_48k();
                if avail > 0 {
                    let mut tmp = vec![0i16; avail];
                    assert_eq!(rx.pop_48k(&mut tmp, 1), avail);
                    decoded.extend_from_slice(&tmp);
                }
            }
            assert!(
                decoded.len() >= 360 * 10,
                "shift={shift} produced only {} frames",
                decoded.len()
            );
            let (snr, _lag) = best_aligned_snr_db(&pcm_48k, &decoded, 720, 800);
            assert!(snr > 25.0, "shift={shift} failed resync SNR={snr:.2} dB");
        }
    }

    #[test]
    fn lost_packets_conceal_and_fade_to_exact_silence() {
        for wb in [false, true] {
            let total = 360 * 4;
            let mut pcm_48k = Vec::with_capacity(total);
            for n in 0..total {
                let t = (n as f64) / 48000.0;
                pcm_48k.push((12000.0 * (2.0 * std::f64::consts::PI * 600.0 * t).sin()).round() as i16);
            }
            let mut tx = ScoTx::new(wb);
            let mut tx_wire = vec![0u8; 4 * SCO_TX_PACKET_BYTES];
            tx.push_48k(&pcm_48k, 1, &mut tx_wire).unwrap();
            let rx_good = pack_rx_from_tx(&tx_wire, true);
            let mut rx = ScoRx::new(wb);
            rx.push_rx_packets(&rx_good).unwrap();
            let mut drain = vec![0i16; rx.available_48k()];
            rx.pop_48k(&mut drain, 1);

            let lost_zeros = vec![0u8; 32 * 24];
            rx.push_rx_packets(&lost_zeros).unwrap();
            let avail = rx.available_48k();
            assert!(avail >= 360 * 10);
            let mut lost_out = vec![0i16; avail];
            rx.pop_48k(&mut lost_out, 1);
            let first_rms: f64 = lost_out[..360].iter().map(|&x| f64::from(x) * f64::from(x)).sum::<f64>();
            assert!(first_rms > 1e6, "PLC should bridge initial loss (wb={wb})");
            let tail_max = lost_out[avail - 360..].iter().map(|&x| x.abs()).max().unwrap();
            assert_eq!(tail_max, 0, "sustained loss must decay to exact silence (wb={wb})");
        }
    }

    #[test]
    fn tx_stereo_staging_and_tail_drain() {
        let mut tx = ScoTx::new(true);
        let stereo_100 = vec![4000i16; 200];
        let mut out = [0u8; SCO_TX_PACKET_BYTES];
        assert_eq!(tx.push_48k(&stereo_100, 2, &mut out).unwrap(), 0);
        assert_eq!(tx.staged_frames_48k(), 100);
        assert_eq!(tx.flush_tail(&mut out).unwrap(), SCO_TX_PACKET_BYTES);
        assert_eq!(tx.staged_frames_48k(), 0);
        assert_eq!(out[0], 0x01);
        assert_eq!(out[1], 0x08);
        assert_eq!(out[2], 0xAD);
        assert_eq!(tx.flush_tail(&mut out).unwrap(), 0);
    }

    #[test]
    fn rx_stereo_pop_duplicates_mono_samples() {
        let mut tx = ScoTx::new(true);
        let pcm = vec![5000i16; 360 * 4];
        let mut tx_wire = vec![0u8; 4 * SCO_TX_PACKET_BYTES];
        tx.push_48k(&pcm, 1, &mut tx_wire).unwrap();
        let rx_wire = pack_rx_from_tx(&tx_wire, true);
        let mut rx = ScoRx::new(true);
        rx.push_rx_packets(&rx_wire).unwrap();
        let mut stereo = [0i16; 14];
        assert_eq!(rx.pop_48k(&mut stereo, 2), 7);
        for i in 0..7 {
            assert_eq!(stereo[i * 2], stereo[i * 2 + 1]);
        }
    }
}
