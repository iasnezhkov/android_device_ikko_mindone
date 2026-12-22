// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

pub const MSBC_SYNCWORD: u8 = 0xAD;
pub const MSBC_FRAME_BYTES: usize = 57;
pub const MSBC_PCM_SAMPLES: usize = 120;
const MSBC_BLOCKS: usize = 15;
const MSBC_SUBBANDS: usize = 8;
const MSBC_BITPOOL: i32 = 26;

const OFFSET8_16K: [i32; 8] = [-2, 0, 0, 0, 0, 0, 0, 1];

const C_SPEC: [f32; 80] = [
    0.000_000_0e+0_f32, 1.565_754e-4_f32, 3.432_564_2e-4_f32, 5.546_202e-4_f32,
    8.239_195e-4_f32, 1.139_925_1e-3_f32, 1.476_401_7e-3_f32, 1.783_717_2e-3_f32,
    2.011_825_4e-3_f32, 2.103_719_9e-3_f32, 1.994_545_6e-3_f32, 1.616_562_8e-3_f32,
    9.021_545e-4_f32, -1.788_053_6e-4_f32, -1.649_731e-3_f32, -3.497_174_5e-3_f32,
    5.659_494_7e-3_f32, 8.029_412e-3_f32, 1.045_844_4e-2_f32, 1.274_723_4e-2_f32,
    1.465_252_6e-2_f32, 1.590_456e-2_f32, 1.622_084_7e-2_f32, 1.531_841_1e-2_f32,
    1.293_718_1e-2_f32, 8.857_575e-3_f32, 2.924_084_4e-3_f32, -4.915_780_4e-3_f32,
    -1.464_040_8e-2_f32, -2.610_987_5e-2_f32, -3.907_514e-2_f32, -5.318_730_3e-2_f32,
    6.799_894_6e-2_f32, 8.298_476e-2_f32, 9.757_539e-2_f32, 1.111_966_9e-1_f32,
    1.232_645_5e-1_f32, 1.332_644_2e-1_f32, 1.407_535_1e-1_f32, 1.453_898_5e-1_f32,
    1.469_550_7e-1_f32, 1.453_898_5e-1_f32, 1.407_535_1e-1_f32, 1.332_644_2e-1_f32,
    1.232_645_5e-1_f32, 1.111_966_9e-1_f32, 9.757_539e-2_f32, 8.298_476e-2_f32,
    -6.799_894_6e-2_f32, -5.318_730_3e-2_f32, -3.907_514e-2_f32, -2.610_987_5e-2_f32,
    -1.464_040_8e-2_f32, -4.915_780_4e-3_f32, 2.924_084_4e-3_f32, 8.857_575e-3_f32,
    1.293_718_1e-2_f32, 1.531_841_1e-2_f32, 1.622_084_7e-2_f32, 1.590_456e-2_f32,
    1.465_252_6e-2_f32, 1.274_723_4e-2_f32, 1.045_844_4e-2_f32, 8.029_412e-3_f32,
    -5.659_494_7e-3_f32, -3.497_174_5e-3_f32, -1.649_731e-3_f32, -1.788_053_6e-4_f32,
    9.021_545e-4_f32, 1.616_562_8e-3_f32, 1.994_545_6e-3_f32, 2.103_719_9e-3_f32,
    2.011_825_4e-3_f32, 1.783_717_2e-3_f32, 1.476_401_7e-3_f32, 1.139_925_1e-3_f32,
    8.239_195e-4_f32, 5.546_202e-4_f32, 3.432_564_2e-4_f32, 1.565_754e-4_f32,
];

const M_MAT: [[f32; 16]; 8] = [
    [
        7.071_067_7e-1_f32, 8.314_696e-1_f32, 9.238_795e-1_f32, 9.807_853e-1_f32,
        1.0_f32, 9.807_853e-1_f32, 9.238_795e-1_f32, 8.314_696e-1_f32,
        7.071_067_7e-1_f32, 5.555_702_4e-1_f32, 3.826_834_3e-1_f32, 1.950_903_2e-1_f32,
        0.0_f32, -1.950_903_2e-1_f32, -3.826_834_3e-1_f32, -5.555_702_4e-1_f32,
    ],
    [
        -7.071_067_7e-1_f32, -1.950_903_2e-1_f32, 3.826_834_3e-1_f32, 8.314_696e-1_f32,
        1.0_f32, 8.314_696e-1_f32, 3.826_834_3e-1_f32, -1.950_903_2e-1_f32,
        -7.071_067_7e-1_f32, -9.807_853e-1_f32, -9.238_795e-1_f32, -5.555_702_4e-1_f32,
        0.0_f32, 5.555_702_4e-1_f32, 9.238_795e-1_f32, 9.807_853e-1_f32,
    ],
    [
        -7.071_067_7e-1_f32, -9.807_853e-1_f32, -3.826_834_3e-1_f32, 5.555_702_4e-1_f32,
        1.0_f32, 5.555_702_4e-1_f32, -3.826_834_3e-1_f32, -9.807_853e-1_f32,
        -7.071_067_7e-1_f32, 1.950_903_2e-1_f32, 9.238_795e-1_f32, 8.314_696e-1_f32,
        0.0_f32, -8.314_696e-1_f32, -9.238_795e-1_f32, -1.950_903_2e-1_f32,
    ],
    [
        7.071_067_7e-1_f32, -5.555_702_4e-1_f32, -9.238_795e-1_f32, 1.950_903_2e-1_f32,
        1.0_f32, 1.950_903_2e-1_f32, -9.238_795e-1_f32, -5.555_702_4e-1_f32,
        7.071_067_7e-1_f32, 8.314_696e-1_f32, -3.826_834_3e-1_f32, -9.807_853e-1_f32,
        0.0_f32, 9.807_853e-1_f32, 3.826_834_3e-1_f32, -8.314_696e-1_f32,
    ],
    [
        7.071_067_7e-1_f32, 5.555_702_4e-1_f32, -9.238_795e-1_f32, -1.950_903_2e-1_f32,
        1.0_f32, -1.950_903_2e-1_f32, -9.238_795e-1_f32, 5.555_702_4e-1_f32,
        7.071_067_7e-1_f32, -8.314_696e-1_f32, -3.826_834_3e-1_f32, 9.807_853e-1_f32,
        0.0_f32, -9.807_853e-1_f32, 3.826_834_3e-1_f32, 8.314_696e-1_f32,
    ],
    [
        -7.071_067_7e-1_f32, 9.807_853e-1_f32, -3.826_834_3e-1_f32, -5.555_702_4e-1_f32,
        1.0_f32, -5.555_702_4e-1_f32, -3.826_834_3e-1_f32, 9.807_853e-1_f32,
        -7.071_067_7e-1_f32, -1.950_903_2e-1_f32, 9.238_795e-1_f32, -8.314_696e-1_f32,
        0.0_f32, 8.314_696e-1_f32, -9.238_795e-1_f32, 1.950_903_2e-1_f32,
    ],
    [
        -7.071_067_7e-1_f32, 1.950_903_2e-1_f32, 3.826_834_3e-1_f32, -8.314_696e-1_f32,
        1.0_f32, -8.314_696e-1_f32, 3.826_834_3e-1_f32, 1.950_903_2e-1_f32,
        -7.071_067_7e-1_f32, 9.807_853e-1_f32, -9.238_795e-1_f32, 5.555_702_4e-1_f32,
        0.0_f32, -5.555_702_4e-1_f32, 9.238_795e-1_f32, -9.807_853e-1_f32,
    ],
    [
        7.071_067_7e-1_f32, -8.314_696e-1_f32, 9.238_795e-1_f32, -9.807_853e-1_f32,
        1.0_f32, -9.807_853e-1_f32, 9.238_795e-1_f32, -8.314_696e-1_f32,
        7.071_067_7e-1_f32, -5.555_702_4e-1_f32, 3.826_834_3e-1_f32, -1.950_903_2e-1_f32,
        0.0_f32, 1.950_903_2e-1_f32, -3.826_834_3e-1_f32, 5.555_702_4e-1_f32,
    ],
];

const N_MAT: [[f32; 8]; 16] = [
    [7.071_067_7e-1_f32, -7.071_067_7e-1_f32, -7.071_067_7e-1_f32, 7.071_067_7e-1_f32, 7.071_067_7e-1_f32, -7.071_067_7e-1_f32, -7.071_067_7e-1_f32, 7.071_067_7e-1_f32],
    [5.555_702_4e-1_f32, -9.807_853e-1_f32, 1.950_903_2e-1_f32, 8.314_696e-1_f32, -8.314_696e-1_f32, -1.950_903_2e-1_f32, 9.807_853e-1_f32, -5.555_702_4e-1_f32],
    [3.826_834_3e-1_f32, -9.238_795e-1_f32, 9.238_795e-1_f32, -3.826_834_3e-1_f32, -3.826_834_3e-1_f32, 9.238_795e-1_f32, -9.238_795e-1_f32, 3.826_834_3e-1_f32],
    [1.950_903_2e-1_f32, -5.555_702_4e-1_f32, 8.314_696e-1_f32, -9.807_853e-1_f32, 9.807_853e-1_f32, -8.314_696e-1_f32, 5.555_702_4e-1_f32, -1.950_903_2e-1_f32],
    [0.0_f32, 0.0_f32, 0.0_f32, 0.0_f32, 0.0_f32, 0.0_f32, 0.0_f32, 0.0_f32],
    [-1.950_903_2e-1_f32, 5.555_702_4e-1_f32, -8.314_696e-1_f32, 9.807_853e-1_f32, -9.807_853e-1_f32, 8.314_696e-1_f32, -5.555_702_4e-1_f32, 1.950_903_2e-1_f32],
    [-3.826_834_3e-1_f32, 9.238_795e-1_f32, -9.238_795e-1_f32, 3.826_834_3e-1_f32, 3.826_834_3e-1_f32, -9.238_795e-1_f32, 9.238_795e-1_f32, -3.826_834_3e-1_f32],
    [-5.555_702_4e-1_f32, 9.807_853e-1_f32, -1.950_903_2e-1_f32, -8.314_696e-1_f32, 8.314_696e-1_f32, 1.950_903_2e-1_f32, -9.807_853e-1_f32, 5.555_702_4e-1_f32],
    [-7.071_067_7e-1_f32, 7.071_067_7e-1_f32, 7.071_067_7e-1_f32, -7.071_067_7e-1_f32, -7.071_067_7e-1_f32, 7.071_067_7e-1_f32, 7.071_067_7e-1_f32, -7.071_067_7e-1_f32],
    [-8.314_696e-1_f32, 1.950_903_2e-1_f32, 9.807_853e-1_f32, 5.555_702_4e-1_f32, -5.555_702_4e-1_f32, -9.807_853e-1_f32, -1.950_903_2e-1_f32, 8.314_696e-1_f32],
    [-9.238_795e-1_f32, -3.826_834_3e-1_f32, 3.826_834_3e-1_f32, 9.238_795e-1_f32, 9.238_795e-1_f32, 3.826_834_3e-1_f32, -3.826_834_3e-1_f32, -9.238_795e-1_f32],
    [-9.807_853e-1_f32, -8.314_696e-1_f32, -5.555_702_4e-1_f32, -1.950_903_2e-1_f32, 1.950_903_2e-1_f32, 5.555_702_4e-1_f32, 8.314_696e-1_f32, 9.807_853e-1_f32],
    [-1.0_f32, -1.0_f32, -1.0_f32, -1.0_f32, -1.0_f32, -1.0_f32, -1.0_f32, -1.0_f32],
    [-9.807_853e-1_f32, -8.314_696e-1_f32, -5.555_702_4e-1_f32, -1.950_903_2e-1_f32, 1.950_903_2e-1_f32, 5.555_702_4e-1_f32, 8.314_696e-1_f32, 9.807_853e-1_f32],
    [-9.238_795e-1_f32, -3.826_834_3e-1_f32, 3.826_834_3e-1_f32, 9.238_795e-1_f32, 9.238_795e-1_f32, 3.826_834_3e-1_f32, -3.826_834_3e-1_f32, -9.238_795e-1_f32],
    [-8.314_696e-1_f32, 1.950_903_2e-1_f32, 9.807_853e-1_f32, 5.555_702_4e-1_f32, -5.555_702_4e-1_f32, -9.807_853e-1_f32, -1.950_903_2e-1_f32, 8.314_696e-1_f32],
];

pub fn msbc_crc8(frame: &[u8; MSBC_FRAME_BYTES]) -> u8 {
    let mut crc: u8 = 0x0F;
    let crc_bytes = [frame[1], frame[2], frame[4], frame[5], frame[6], frame[7]];
    for byte in crc_bytes {
        for shift in (0..8).rev() {
            let bit = (byte >> shift) & 1;
            let msb = (crc >> 7) & 1;
            crc = (crc << 1) ^ if (msb ^ bit) != 0 { 0x1D } else { 0 };
        }
    }
    crc
}

pub fn msbc_header_valid(frame: &[u8; MSBC_FRAME_BYTES]) -> bool {
    frame[0] == MSBC_SYNCWORD && frame[1] == 0x00 && frame[2] == 0x00 && frame[3] == msbc_crc8(frame)
}

fn calc_bits(scale_factors: &[u8; MSBC_SUBBANDS]) -> [u8; MSBC_SUBBANDS] {
    let mut bitneed = [0i32; MSBC_SUBBANDS];
    let mut max_bitneed = i32::MIN;
    for sb in 0..MSBC_SUBBANDS {
        let sf = i32::from(scale_factors[sb]);
        let bn = if sf == 0 {
            -5
        } else {
            let loudness = sf - OFFSET8_16K[sb];
            if loudness > 0 {
                loudness >> 1
            } else {
                loudness
            }
        };
        bitneed[sb] = bn;
        if bn > max_bitneed {
            max_bitneed = bn;
        }
    }
    let mut bitcount = 0i32;
    let mut slicecount = 0i32;
    let mut bitslice = max_bitneed + 1;
    loop {
        bitslice -= 1;
        bitcount += slicecount;
        slicecount = 0;
        for &bn in &bitneed {
            let d = bn - bitslice;
            if d > 1 && d < 16 {
                slicecount += 1;
            } else if d == 1 {
                slicecount += 2;
            }
        }
        if bitcount + slicecount >= MSBC_BITPOOL {
            break;
        }
    }
    if bitcount + slicecount == MSBC_BITPOOL {
        bitcount += slicecount;
        bitslice -= 1;
    }
    let mut bits = [0u8; MSBC_SUBBANDS];
    for sb in 0..MSBC_SUBBANDS {
        if bitneed[sb] < bitslice + 2 {
            bits[sb] = 0;
        } else {
            bits[sb] = (bitneed[sb] - bitslice).min(16) as u8;
        }
    }
    let mut sb = 0usize;
    while bitcount < MSBC_BITPOOL && sb < MSBC_SUBBANDS {
        if bits[sb] >= 2 && bits[sb] < 16 {
            bits[sb] += 1;
            bitcount += 1;
        } else if bitneed[sb] == bitslice + 1 && MSBC_BITPOOL > bitcount + 1 {
            bits[sb] = 2;
            bitcount += 2;
        }
        sb += 1;
    }
    sb = 0;
    while bitcount < MSBC_BITPOOL && sb < MSBC_SUBBANDS {
        if bits[sb] < 16 {
            bits[sb] += 1;
            bitcount += 1;
        }
        sb += 1;
    }
    bits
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

pub struct MsbcDecoder {
    v: [f32; 160],
}

impl Default for MsbcDecoder {
    fn default() -> Self {
        Self::new()
    }
}

impl MsbcDecoder {
    pub fn new() -> Self {
        Self { v: [0.0; 160] }
    }

    pub fn reset(&mut self) {
        self.v = [0.0; 160];
    }

    pub fn decode_frame(
        &mut self,
        frame: &[u8; MSBC_FRAME_BYTES],
        out: &mut [i16; MSBC_PCM_SAMPLES],
    ) -> bool {
        if !msbc_header_valid(frame) {
            return false;
        }
        let mut sf = [0u8; MSBC_SUBBANDS];
        for i in 0..4 {
            sf[2 * i] = frame[4 + i] >> 4;
            sf[2 * i + 1] = frame[4 + i] & 0x0F;
        }
        let bits = calc_bits(&sf);
        let mut bitpos = 64usize;
        for blk in 0..MSBC_BLOCKS {
            let mut sb_s = [0.0_f32; MSBC_SUBBANDS];
            for sb in 0..MSBC_SUBBANDS {
                let b = usize::from(bits[sb]);
                if b > 0 {
                    let mut q = 0u32;
                    for _ in 0..b {
                        let byte = frame[bitpos >> 3];
                        let bit = u32::from((byte >> (7 - (bitpos & 7))) & 1);
                        q = (q << 1) | bit;
                        bitpos += 1;
                    }
                    let levels = ((1u32 << b) - 1) as f32;
                    let scale = (1u32 << (sf[sb] + 1)) as f32;
                    sb_s[sb] = scale * (((q as f32) * 2.0 + 1.0) / levels - 1.0);
                }
            }
            self.v.copy_within(0..144, 16);
            for (i, n_row) in N_MAT.iter().enumerate() {
                let mut acc = 0.0_f32;
                for k in 0..MSBC_SUBBANDS {
                    acc += n_row[k] * sb_s[k];
                }
                self.v[i] = acc;
            }
            let mut w = [0.0_f32; 80];
            for i in 0..5 {
                for j in 0..8 {
                    let idx0 = i * 16 + j;
                    let idx1 = idx0 + 8;
                    w[idx0] = self.v[i * 32 + j] * (-8.0 * C_SPEC[idx0]);
                    w[idx1] = self.v[i * 32 + 24 + j] * (-8.0 * C_SPEC[idx1]);
                }
            }
            let base = blk * MSBC_SUBBANDS;
            for j in 0..8 {
                let mut sample = 0.0_f32;
                for i in 0..10 {
                    sample += w[j + i * 8];
                }
                out[base + j] = clamp_i16(sample);
            }
        }
        true
    }
}

pub struct MsbcEncoder {
    x: [f32; 80],
}

impl Default for MsbcEncoder {
    fn default() -> Self {
        Self::new()
    }
}

impl MsbcEncoder {
    pub fn new() -> Self {
        Self { x: [0.0; 80] }
    }

    pub fn reset(&mut self) {
        self.x = [0.0; 80];
    }

    pub fn encode_frame(
        &mut self,
        pcm: &[i16; MSBC_PCM_SAMPLES],
        out: &mut [u8; MSBC_FRAME_BYTES],
    ) {
        let mut sb_blocks = [[0.0_f32; MSBC_SUBBANDS]; MSBC_BLOCKS];
        for (blk, sb_out) in sb_blocks.iter_mut().enumerate() {
            self.x.copy_within(0..72, 8);
            let base = blk * MSBC_SUBBANDS;
            for j in 0..8 {
                self.x[7 - j] = f32::from(pcm[base + j]);
            }
            let mut y = [0.0_f32; 16];
            for (i, slot) in y.iter_mut().enumerate() {
                let mut acc = 0.0_f32;
                for j in 0..5 {
                    let idx = i + j * 16;
                    acc += C_SPEC[idx] * self.x[idx];
                }
                *slot = acc;
            }
            for (k, m_row) in M_MAT.iter().enumerate() {
                let acc: f32 = m_row.iter().zip(y.iter()).map(|(&m, &v)| m * v).sum();
                sb_out[k] = acc;
            }
        }
        let mut sf = [0u8; MSBC_SUBBANDS];
        for sb in 0..MSBC_SUBBANDS {
            let mut peak = 0.0_f32;
            for block in &sb_blocks {
                let v = block[sb].abs();
                if v > peak {
                    peak = v;
                }
            }
            let mut s = 0u8;
            if peak >= 1.0 {
                while s < 15 && ((1u32 << (s + 1)) as f32) <= peak {
                    s += 1;
                }
            }
            sf[sb] = s;
        }
        let bits = calc_bits(&sf);
        out.fill(0);
        out[0] = MSBC_SYNCWORD;
        out[1] = 0x00;
        out[2] = 0x00;
        for i in 0..4 {
            out[4 + i] = (sf[2 * i] << 4) | sf[2 * i + 1];
        }
        out[3] = msbc_crc8(out);
        let mut bitpos = 64usize;
        for block in &sb_blocks {
            for sb in 0..MSBC_SUBBANDS {
                let b = usize::from(bits[sb]);
                if b > 0 {
                    let levels = (1u32 << b) - 1;
                    let scale = (1u32 << (sf[sb] + 1)) as f32;
                    let scaled = ((block[sb] / scale) + 1.0) * (levels as f32) * 0.5;
                    let q = if scaled <= 0.0 {
                        0u32
                    } else if scaled >= (levels - 1) as f32 {
                        levels - 1
                    } else {
                        scaled as u32
                    };
                    for shift in (0..b).rev() {
                        if ((q >> shift) & 1) != 0 {
                            out[bitpos >> 3] |= 1u8 << (7 - (bitpos & 7));
                        }
                        bitpos += 1;
                    }
                }
            }
        }
    }
}
