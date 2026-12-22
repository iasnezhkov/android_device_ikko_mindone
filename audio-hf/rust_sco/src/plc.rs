// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

const HIST_LEN: usize = 320;
const OLA_LEN: usize = 16;
const MAX_CONSECUTIVE_LOST: u32 = 8;

pub struct PlcState {
    wb: bool,
    hist: [i16; HIST_LEN],
    lost_count: u32,
    pitch: usize,
    pitch_pos: usize,
    last_sample: i16,
}

impl PlcState {
    pub fn new(wb: bool) -> Self {
        Self {
            wb,
            hist: [0; HIST_LEN],
            lost_count: 0,
            pitch: if wb { 64 } else { 32 },
            pitch_pos: 0,
            last_sample: 0,
        }
    }

    pub fn reset(&mut self, wb: bool) {
        self.wb = wb;
        self.hist = [0; HIST_LEN];
        self.lost_count = 0;
        self.pitch = if wb { 64 } else { 32 };
        self.pitch_pos = 0;
        self.last_sample = 0;
    }

    pub fn good_frame(&mut self, samples: &mut [i16]) {
        if self.lost_count > 0 && !samples.is_empty() {
            let fade = OLA_LEN.min(samples.len());
            let prev = self.last_sample;
            for (i, s) in samples[..fade].iter_mut().enumerate() {
                let w_new = (i + 1) as i32;
                let w_old = (fade as i32) - w_new;
                let blended =
                    (i32::from(*s) * w_new + i32::from(prev) * w_old) / (fade as i32);
                *s = blended.clamp(-32768, 32767) as i16;
            }
            if self.lost_count > MAX_CONSECUTIVE_LOST {
                self.hist = [0; HIST_LEN];
            }
            self.lost_count = 0;
        }
        if let Some(&last) = samples.last() {
            self.last_sample = last;
        }
        self.push_history(samples);
    }

    pub fn bad_frame(&mut self, out: &mut [i16]) {
        if out.is_empty() {
            return;
        }
        if self.lost_count == 0 {
            self.pitch = self.estimate_pitch();
            self.pitch_pos = 0;
        }
        self.lost_count = self.lost_count.saturating_add(1);
        if self.lost_count > MAX_CONSECUTIVE_LOST {
            out.fill(0);
            self.last_sample = 0;
            return;
        }
        let gain_start = self.atten(self.lost_count - 1);
        let gain_end = self.atten(self.lost_count);
        let p = self.pitch.clamp(8, HIST_LEN / 2);
        let base = HIST_LEN - p;
        let len = out.len() as f32;
        for (i, dst) in out.iter_mut().enumerate() {
            let idx = base + (self.pitch_pos % p);
            self.pitch_pos = (self.pitch_pos + 1) % p;
            let frac = (i as f32) / len;
            let gain = gain_start + (gain_end - gain_start) * frac;
            let val = f32::from(self.hist[idx]) * gain;
            let r = if val >= 0.0 { val + 0.5 } else { val - 0.5 };
            *dst = r.clamp(-32768.0, 32767.0) as i16;
        }
        self.last_sample = out[out.len() - 1];
    }

    fn atten(&self, step: u32) -> f32 {
        if step >= MAX_CONSECUTIVE_LOST {
            return 0.0;
        }
        let mut g = 1.0_f32;
        for _ in 0..step {
            g *= 0.80_f32;
        }
        g
    }

    fn estimate_pitch(&self) -> usize {
        let (min_p, max_p, corr_len) = if self.wb {
            (32usize, 140usize, 80usize)
        } else {
            (16usize, 70usize, 40usize)
        };
        let mut best_p = min_p;
        let mut best_score = f32::NEG_INFINITY;
        let ref_start = HIST_LEN - corr_len;
        for p in min_p..=max_p {
            let cmp_start = ref_start - p;
            let mut dot = 0.0_f32;
            let mut e_ref = 0.0_f32;
            let mut e_cmp = 0.0_f32;
            for i in 0..corr_len {
                let a = f32::from(self.hist[ref_start + i]);
                let b = f32::from(self.hist[cmp_start + i]);
                dot += a * b;
                e_ref += a * a;
                e_cmp += b * b;
            }
            let denom = (e_ref * e_cmp).sqrt();
            if denom > 1.0 {
                let score = dot / denom;
                if score > best_score {
                    best_score = score;
                    best_p = p;
                }
            }
        }
        best_p
    }

    fn push_history(&mut self, samples: &[i16]) {
        if samples.len() >= HIST_LEN {
            self.hist
                .copy_from_slice(&samples[samples.len() - HIST_LEN..]);
        } else {
            let n = samples.len();
            self.hist.copy_within(n..HIST_LEN, 0);
            self.hist[HIST_LEN - n..].copy_from_slice(samples);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn consecutive_bad_frames_preserve_pitch_phase_and_single_decay() {
        let mut plc = PlcState::new(true);
        let period = 37usize;
        let mut good = [0i16; 320];
        for (i, sample) in good.iter_mut().enumerate() {
            let phase = 2.0 * std::f32::consts::PI * (i as f32) / (period as f32);
            *sample = (10000.0 * phase.sin()).round() as i16;
        }
        plc.good_frame(&mut good);

        let mut frame1 = [0i16; 120];
        let mut frame2 = [0i16; 120];
        plc.bad_frame(&mut frame1);
        plc.bad_frame(&mut frame2);

        let rms = |s: &[i16]| -> f64 {
            (s.iter().map(|&x| f64::from(x) * f64::from(x)).sum::<f64>() / (s.len() as f64)).sqrt()
        };
        let ratio = rms(&frame2[..3 * period]) / rms(&frame1[..3 * period]);
        assert!(
            (ratio - 0.80).abs() < 0.01,
            "expected single 0.80 decay ratio, got {ratio:.4}"
        );

        let boundary_jump = (i32::from(frame2[0]) - i32::from(frame1[119])).abs();
        assert!(
            boundary_jump < 2000,
            "phase discontinuity across bad frames: jump={boundary_jump}"
        );

        let mut tail = [0i16; 120];
        for _ in 0..8 {
            plc.bad_frame(&mut tail);
        }
        assert!(tail.iter().all(|&x| x == 0));
    }
}
