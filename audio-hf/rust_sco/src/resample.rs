// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

const DECIM3: [f32; 24] = [
    -2.191_541_2e-3_f32, -1.338_525_3e-3_f32, 2.240_169e-3_f32, 8.377_147e-3_f32,
    9.874_722e-3_f32, -3.426_816e-3_f32, -2.952_497_5e-2_f32, -4.383_220_5e-2_f32,
    -1.148_008_4e-2_f32, 8.090_797e-2_f32, 2.020_244_4e-1_f32, 2.883_697e-1_f32,
    2.883_697e-1_f32, 2.020_244_4e-1_f32, 8.090_797e-2_f32, -1.148_008_4e-2_f32,
    -4.383_220_5e-2_f32, -2.952_497_5e-2_f32, -3.426_816e-3_f32, 9.874_722e-3_f32,
    8.377_147e-3_f32, 2.240_169e-3_f32, -1.338_525_3e-3_f32, -2.191_541_2e-3_f32,
];

const INTERP3: [[f32; 8]; 3] = [
    [-6.575_842_4e-3_f32, 2.513_609_8e-2_f32, -8.859_134_5e-2_f32, 2.427_689_1e-1_f32, 8.652_694e-1_f32, -3.444_663_4e-2_f32, -1.028_235_4e-2_f32, 6.721_752_7e-3_f32],
    [-4.014_088_3e-3_f32, 2.961_319_1e-2_f32, -1.314_479e-1_f32, 6.058_488e-1_f32, 6.058_488e-1_f32, -1.314_479e-1_f32, 2.961_319_1e-2_f32, -4.014_088_3e-3_f32],
    [6.721_752_7e-3_f32, -1.028_235_4e-2_f32, -3.444_663_4e-2_f32, 8.652_694e-1_f32, 2.427_689_1e-1_f32, -8.859_134_5e-2_f32, 2.513_609_8e-2_f32, -6.575_842_4e-3_f32],
];

const DECIM6: [f32; 36] = [
    1.431_618_1e-3_f32, 1.608_753_7e-3_f32, 1.634_076_8e-3_f32, 1.118_938_2e-3_f32,
    -4.461_283e-4_f32, -3.395_074_8e-3_f32, -7.547_649e-3_f32, -1.196_881_6e-2_f32,
    -1.495_481_5e-2_f32, -1.431_118_7e-2_f32, -7.891_438e-3_f32, 5.733_507e-3_f32,
    2.667_047_5e-2_f32, 5.336_584e-2_f32, 8.267_603e-2_f32, 1.103_772_8e-1_f32,
    1.320_148_1e-1_f32, 1.438_837_6e-1_f32, 1.438_837_6e-1_f32, 1.320_148_1e-1_f32,
    1.103_772_8e-1_f32, 8.267_603e-2_f32, 5.336_584e-2_f32, 2.667_047_5e-2_f32,
    5.733_507e-3_f32, -7.891_438e-3_f32, -1.431_118_7e-2_f32, -1.495_481_5e-2_f32,
    -1.196_881_6e-2_f32, -7.547_649e-3_f32, -3.395_074_8e-3_f32, -4.461_283e-4_f32,
    1.118_938_2e-3_f32, 1.634_076_8e-3_f32, 1.608_753_7e-3_f32, 1.431_618_1e-3_f32,
];

const INTERP6: [[f32; 6]; 6] = [
    [8.584_044e-3_f32, -4.525_603_4e-2_f32, 1.599_173_2e-1_f32, 8.627_333e-1_f32, 3.437_836e-2_f32, -2.035_701_6e-2_f32],
    [9.651_575e-3_f32, -7.180_585e-2_f32, 3.201_636e-1_f32, 7.920_111_4e-1_f32, -4.734_397_7e-2_f32, -2.676_507e-3_f32],
    [9.811_898e-3_f32, -8.979_696e-2_f32, 4.964_325e-1_f32, 6.627_661e-1_f32, -8.593_226e-2_f32, 6.718_722e-3_f32],
    [6.718_722e-3_f32, -8.593_226e-2_f32, 6.627_661e-1_f32, 4.964_325e-1_f32, -8.979_696e-2_f32, 9.811_898e-3_f32],
    [-2.676_507e-3_f32, -4.734_397_7e-2_f32, 7.920_111_4e-1_f32, 3.201_636e-1_f32, -7.180_585e-2_f32, 9.651_575e-3_f32],
    [-2.035_701_6e-2_f32, 3.437_836e-2_f32, 8.627_333e-1_f32, 1.599_173_2e-1_f32, -4.525_603_4e-2_f32, 8.584_044e-3_f32],
];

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

pub struct Decimator48k {
    hist3: [f32; 24],
    hist6: [f32; 36],
}

impl Default for Decimator48k {
    fn default() -> Self {
        Self::new()
    }
}

impl Decimator48k {
    pub fn new() -> Self {
        Self {
            hist3: [0.0; 24],
            hist6: [0.0; 36],
        }
    }

    pub fn reset(&mut self) {
        self.hist3 = [0.0; 24];
        self.hist6 = [0.0; 36];
    }

    pub fn decim_3x(&mut self, input_360: &[i16; 360], out_120: &mut [i16; 120]) {
        for (i, dst) in out_120.iter_mut().enumerate() {
            self.hist3.copy_within(3..24, 0);
            let base = i * 3;
            self.hist3[21] = f32::from(input_360[base]);
            self.hist3[22] = f32::from(input_360[base + 1]);
            self.hist3[23] = f32::from(input_360[base + 2]);
            let sum: f32 = self
                .hist3
                .iter()
                .zip(DECIM3.iter())
                .map(|(&h, &c)| h * c)
                .sum();
            *dst = clamp_i16(sum);
        }
    }

    pub fn decim_6x(&mut self, input_360: &[i16; 360], out_60: &mut [i16; 60]) {
        for (i, dst) in out_60.iter_mut().enumerate() {
            self.hist6.copy_within(6..36, 0);
            let base = i * 6;
            for k in 0..6 {
                self.hist6[30 + k] = f32::from(input_360[base + k]);
            }
            let sum: f32 = self
                .hist6
                .iter()
                .zip(DECIM6.iter())
                .map(|(&h, &c)| h * c)
                .sum();
            *dst = clamp_i16(sum);
        }
    }
}

pub struct Interpolator48k {
    hist3: [f32; 8],
    hist6: [f32; 6],
}

impl Default for Interpolator48k {
    fn default() -> Self {
        Self::new()
    }
}

impl Interpolator48k {
    pub fn new() -> Self {
        Self {
            hist3: [0.0; 8],
            hist6: [0.0; 6],
        }
    }

    pub fn reset(&mut self) {
        self.hist3 = [0.0; 8];
        self.hist6 = [0.0; 6];
    }

    pub fn interp_3x(&mut self, input: &[i16], out: &mut [i16]) {
        debug_assert_eq!(out.len(), input.len() * 3);
        for (i, &sample) in input.iter().enumerate() {
            self.hist3.copy_within(0..7, 1);
            self.hist3[0] = f32::from(sample);
            let base = i * 3;
            for (p, phase) in INTERP3.iter().enumerate() {
                let sum: f32 = self
                    .hist3
                    .iter()
                    .zip(phase.iter())
                    .map(|(&h, &c)| h * c)
                    .sum();
                out[base + p] = clamp_i16(sum);
            }
        }
    }

    pub fn interp_6x(&mut self, input: &[i16], out: &mut [i16]) {
        debug_assert_eq!(out.len(), input.len() * 6);
        for (i, &sample) in input.iter().enumerate() {
            self.hist6.copy_within(0..5, 1);
            self.hist6[0] = f32::from(sample);
            let base = i * 6;
            for (p, phase) in INTERP6.iter().enumerate() {
                let sum: f32 = self
                    .hist6
                    .iter()
                    .zip(phase.iter())
                    .map(|(&h, &c)| h * c)
                    .sum();
                out[base + p] = clamp_i16(sum);
            }
        }
    }
}
