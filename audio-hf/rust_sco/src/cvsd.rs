// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

const DELTA_MIN: i32 = 10 << 10;
const DELTA_MAX: i32 = 1280 << 10;
const ACC_MIN: i32 = -2_097_151;
const ACC_MAX: i32 = 2_097_151;

const CVSD_DECIM8: [f32; 48] = [
    1.080_747_5e-3_f32, 1.117_376_8e-3_f32, 1.108_561_3e-3_f32, 9.577_804e-4_f32,
    5.256_911e-4_f32, -3.310_806e-4_f32, -1.708_114_7e-3_f32, -3.598_759_7e-3_f32,
    -5.849_477e-3_f32, -8.136_921e-3_f32, -9.975_735e-3_f32, -1.076_096_4e-2_f32,
    -9.842_617e-3_f32, -6.623_437_7e-3_f32, -6.655_622e-4_f32, 8.211_408e-3_f32,
    1.985_863e-2_f32, 3.376_730_6e-2_f32, 4.908_802_7e-2_f32, 6.470_153_5e-2_f32,
    7.933_386_4e-2_f32, 9.170_135e-2_f32, 1.006_654_3e-1_f32, 1.053_749_6e-1_f32,
    1.053_749_6e-1_f32, 1.006_654_3e-1_f32, 9.170_135e-2_f32, 7.933_386_4e-2_f32,
    6.470_153_5e-2_f32, 4.908_802_7e-2_f32, 3.376_730_6e-2_f32, 1.985_863e-2_f32,
    8.211_408e-3_f32, -6.655_622e-4_f32, -6.623_437_7e-3_f32, -9.842_617e-3_f32,
    -1.076_096_4e-2_f32, -9.975_735e-3_f32, -8.136_921e-3_f32, -5.849_477e-3_f32,
    -3.598_759_7e-3_f32, -1.708_114_7e-3_f32, -3.310_806e-4_f32, 5.256_911e-4_f32,
    9.577_804e-4_f32, 1.108_561_3e-3_f32, 1.117_376_8e-3_f32, 1.080_747_5e-3_f32,
];

const CVSD_INTERP8: [[f32; 6]; 8] = [
    [8.640_622e-3_f32, -4.676_681_5e-2_f32, 1.587_705_9e-1_f32, 8.424_772_6e-1_f32, 6.565_055e-2_f32, -2.877_223_5e-2_f32],
    [8.936_19e-3_f32, -6.507_479e-2_f32, 2.700_531e-1_f32, 8.050_689_7e-1_f32, -5.322_815_4e-3_f32, -1.366_059_9e-2_f32],
    [8.870_783e-3_f32, -7.982_651e-2_f32, 3.928_057_6e-1_f32, 7.338_005e-1_f32, -5.300_120_3e-2_f32, -2.649_329_6e-3_f32],
    [7.667_439_7e-3_f32, -8.614_609e-2_f32, 5.179_633e-1_f32, 6.351_013e-1_f32, -7.879_434e-2_f32, 4.208_380_5e-3_f32],
    [4.208_380_5e-3_f32, -7.879_434e-2_f32, 6.351_013e-1_f32, 5.179_633e-1_f32, -8.614_609e-2_f32, 7.667_439_7e-3_f32],
    [-2.649_329_6e-3_f32, -5.300_120_3e-2_f32, 7.338_005e-1_f32, 3.928_057_6e-1_f32, -7.982_651e-2_f32, 8.870_783e-3_f32],
    [-1.366_059_9e-2_f32, -5.322_815_4e-3_f32, 8.050_689_7e-1_f32, 2.700_531e-1_f32, -6.507_479e-2_f32, 8.936_19e-3_f32],
    [-2.877_223_5e-2_f32, 6.565_055e-2_f32, 8.424_772_6e-1_f32, 1.587_705_9e-1_f32, -4.676_681_5e-2_f32, 8.640_622e-3_f32],
];

#[inline]
fn decay_acc(y: i32) -> i32 {
    if y >= 0 {
        y - (y >> 5) - i32::from((y & 31) != 0)
    } else {
        let neg = -y;
        y + (neg >> 5) + i32::from((neg & 31) != 0)
    }
}

#[inline]
fn update_delta(delta: i32, sr: u8) -> i32 {
    if sr == 0x0F || sr == 0x00 {
        (delta + DELTA_MIN).min(DELTA_MAX)
    } else {
        (delta - ((delta + 1023) >> 10)).max(DELTA_MIN)
    }
}

#[inline]
fn clamp_i16(v: f32) -> i16 {
    let r = if v >= 0.0 { v + 0.5 } else { v - 0.5 };
    if r >= 32767.0 {
        32767
    } else if r <= -32768.0 {
        -32768
    } else {
        r as i16
    }
}

pub struct CvsdDecoder {
    acc: i32,
    delta: i32,
    sr: u8,
    fir_hist: [f32; 48],
}

impl Default for CvsdDecoder {
    fn default() -> Self {
        Self::new()
    }
}

impl CvsdDecoder {
    pub fn new() -> Self {
        Self {
            acc: 0,
            delta: DELTA_MIN,
            sr: 0x05,
            fir_hist: [0.0; 48],
        }
    }

    pub fn reset(&mut self) {
        self.acc = 0;
        self.delta = DELTA_MIN;
        self.sr = 0x05;
        self.fir_hist = [0.0; 48];
    }

    pub fn decay_on_loss(&mut self) {
        for _ in 0..240 {
            self.acc = decay_acc(self.acc);
            self.delta = (self.delta - ((self.delta + 1023) >> 10)).max(DELTA_MIN);
        }
        self.sr = 0x05;
    }

    pub fn decode_chunk_30b(&mut self, input: &[u8; 30], out_8k: &mut [i16; 30]) {
        for (byte_idx, &byte) in input.iter().enumerate() {
            let mut block = [0.0_f32; 8];
            for (bit_idx, slot) in block.iter_mut().enumerate() {
                let bit = (byte >> bit_idx) & 1;
                let y = decay_acc(self.acc);
                self.sr = ((self.sr >> 1) | (bit << 3)) & 0x0F;
                self.delta = update_delta(self.delta, self.sr);
                let step = self.delta >> 4;
                let next_y = if bit == 0 { y + step } else { y - step };
                self.acc = next_y.clamp(ACC_MIN, ACC_MAX);
                *slot = (self.acc >> 6) as f32;
            }
            self.fir_hist.copy_within(8..48, 0);
            self.fir_hist[40..48].copy_from_slice(&block);
            let sum: f32 = self
                .fir_hist
                .iter()
                .zip(CVSD_DECIM8.iter())
                .map(|(&h, &c)| h * c)
                .sum();
            out_8k[byte_idx] = clamp_i16(sum);
        }
    }
}

pub struct CvsdEncoder {
    acc: i32,
    delta: i32,
    sr: u8,
    up_hist: [f32; 6],
}

impl Default for CvsdEncoder {
    fn default() -> Self {
        Self::new()
    }
}

impl CvsdEncoder {
    pub fn new() -> Self {
        Self {
            acc: 0,
            delta: DELTA_MIN,
            sr: 0x05,
            up_hist: [0.0; 6],
        }
    }

    pub fn reset(&mut self) {
        self.acc = 0;
        self.delta = DELTA_MIN;
        self.sr = 0x05;
        self.up_hist = [0.0; 6];
    }

    pub fn encode_frame_60b(&mut self, in_8k: &[i16; 60], out_60: &mut [u8; 60]) {
        for (sample_idx, &sample) in in_8k.iter().enumerate() {
            self.up_hist.copy_within(0..5, 1);
            self.up_hist[0] = f32::from(sample);
            let mut byte = 0u8;
            for (bit_idx, phase) in CVSD_INTERP8.iter().enumerate() {
                let interp: f32 = self
                    .up_hist
                    .iter()
                    .zip(phase.iter())
                    .map(|(&h, &c)| h * c)
                    .sum();
                let x_q6 = i32::from(clamp_i16(interp)) << 6;
                let y = decay_acc(self.acc);
                let bit = u8::from(x_q6 < y);
                self.sr = ((self.sr >> 1) | (bit << 3)) & 0x0F;
                self.delta = update_delta(self.delta, self.sr);
                let step = self.delta >> 4;
                let next_y = if bit == 0 { y + step } else { y - step };
                self.acc = next_y.clamp(ACC_MIN, ACC_MAX);
                byte |= bit << bit_idx;
            }
            out_60[sample_idx] = byte;
        }
    }
}
