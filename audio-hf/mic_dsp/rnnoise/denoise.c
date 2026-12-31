/*
 * SPDX-FileCopyrightText: 2017 Mozilla
 * SPDX-FileCopyrightText: 2005-2017 Xiph.Org Foundation
 * SPDX-FileCopyrightText: 2003-2004 Mark Borgerding
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "kiss_fft.h"
#include "common.h"
#include <math.h>
#include "rnnoise.h"
#include "pitch.h"
#include "arch.h"
#include "rnn.h"
#include "rnn_data.h"

#define FRAME_SIZE_SHIFT 2
#define FRAME_SIZE (120<<FRAME_SIZE_SHIFT)
#define WINDOW_SIZE (2*FRAME_SIZE)
#define FREQ_SIZE (FRAME_SIZE + 1)

#define PITCH_MIN_PERIOD 60
#define PITCH_MAX_PERIOD 768
#define PITCH_FRAME_SIZE 960
#define PITCH_BUF_SIZE (PITCH_MAX_PERIOD+PITCH_FRAME_SIZE)

#define SQUARE(x) ((x)*(x))

#define NB_BANDS 22

#define CEPS_MEM 8
#define NB_DELTA_CEPS 6

#define NB_FEATURES (NB_BANDS+3*NB_DELTA_CEPS+2)

#define SPATIAL_MIC_SPACING_M 0.087
#define SPATIAL_SPEED_OF_SOUND 343.0
#define SPATIAL_SAMPLE_RATE 48000.0


#ifndef TRAINING
#define TRAINING 0
#endif


extern const struct RNNModel rnnoise_model_orig;


static const opus_int16 eband5ms[] = {

  0,  1,  2,  3,  4,  5,  6,  7,  8, 10, 12, 14, 16, 20, 24, 28, 34, 40, 48, 60, 78, 100
};


typedef struct {
  int init;
  kiss_fft_state *kfft;
  float half_window[FRAME_SIZE];
  float dct_table[NB_BANDS*NB_BANDS];
  float gamma_diff[FREQ_SIZE];
} CommonState;

struct DenoiseState {
  float analysis_mem[FRAME_SIZE];
  float cepstral_mem[CEPS_MEM][NB_BANDS];
  int memid;
  float synthesis_mem[FRAME_SIZE];
  float pitch_buf[PITCH_BUF_SIZE];
  float pitch_enh_buf[PITCH_BUF_SIZE];
  float last_gain;
  int last_period;
  float mem_hp_x[2];
  float lastg[NB_BANDS];
  RNNState rnn;
  float mem_hp_ref[2];
  float ref_analysis_mem[FRAME_SIZE];
  float sp_s11[FREQ_SIZE];
  float sp_s22[FREQ_SIZE];
  float sp_s12_r[FREQ_SIZE];
  float sp_s12_i[FREQ_SIZE];
  float sp_g_prev[FREQ_SIZE];
  float sp_pld_near_ema;
};

static void compute_band_energy(float *bandE, const kiss_fft_cpx *X) {
  int i;
  float sum[NB_BANDS] = {0};
  for (i=0;i<NB_BANDS-1;i++)
  {
    int j;
    int band_size;
    band_size = (eband5ms[i+1]-eband5ms[i])<<FRAME_SIZE_SHIFT;
    for (j=0;j<band_size;j++) {
      float tmp;
      float frac = (float)j/band_size;
      tmp = SQUARE(X[(eband5ms[i]<<FRAME_SIZE_SHIFT) + j].r);
      tmp += SQUARE(X[(eband5ms[i]<<FRAME_SIZE_SHIFT) + j].i);
      sum[i] += (1-frac)*tmp;
      sum[i+1] += frac*tmp;
    }
  }
  sum[0] *= 2;
  sum[NB_BANDS-1] *= 2;
  for (i=0;i<NB_BANDS;i++)
  {
    bandE[i] = sum[i];
  }
}

static void compute_band_corr(float *bandE, const kiss_fft_cpx *X, const kiss_fft_cpx *P) {
  int i;
  float sum[NB_BANDS] = {0};
  for (i=0;i<NB_BANDS-1;i++)
  {
    int j;
    int band_size;
    band_size = (eband5ms[i+1]-eband5ms[i])<<FRAME_SIZE_SHIFT;
    for (j=0;j<band_size;j++) {
      float tmp;
      float frac = (float)j/band_size;
      tmp = X[(eband5ms[i]<<FRAME_SIZE_SHIFT) + j].r * P[(eband5ms[i]<<FRAME_SIZE_SHIFT) + j].r;
      tmp += X[(eband5ms[i]<<FRAME_SIZE_SHIFT) + j].i * P[(eband5ms[i]<<FRAME_SIZE_SHIFT) + j].i;
      sum[i] += (1-frac)*tmp;
      sum[i+1] += frac*tmp;
    }
  }
  sum[0] *= 2;
  sum[NB_BANDS-1] *= 2;
  for (i=0;i<NB_BANDS;i++)
  {
    bandE[i] = sum[i];
  }
}

static void interp_band_gain(float *g, const float *bandE) {
  int i;
  memset(g, 0, FREQ_SIZE * sizeof(float));
  for (i=0;i<NB_BANDS-1;i++)
  {
    int j;
    int band_size;
    band_size = (eband5ms[i+1]-eband5ms[i])<<FRAME_SIZE_SHIFT;
    for (j=0;j<band_size;j++) {
      float frac = (float)j/band_size;
      g[(eband5ms[i]<<FRAME_SIZE_SHIFT) + j] = (1-frac)*bandE[i] + frac*bandE[i+1];
    }
  }
}


static CommonState common;
static pthread_once_t common_init_once = PTHREAD_ONCE_INIT;

static void init_common_state(void) {
  int i;
  common.kfft = rnn_fft_alloc_twiddles(2*FRAME_SIZE, NULL, NULL, NULL, 0);
  if (!common.kfft)
    return;
  for (i=0;i<FRAME_SIZE;i++)
    common.half_window[i] = sin(.5*M_PI*sin(.5*M_PI*(i+.5)/FRAME_SIZE) * sin(.5*M_PI*(i+.5)/FRAME_SIZE));
  for (i=0;i<NB_BANDS;i++) {
    int j;
    for (j=0;j<NB_BANDS;j++) {
      common.dct_table[i*NB_BANDS + j] = cos((i+.5)*j*M_PI/NB_BANDS);
      if (j==0) common.dct_table[i*NB_BANDS + j] *= sqrt(.5);
    }
  }
  for (i=0;i<FREQ_SIZE;i++) {
    double f = (double)i * SPATIAL_SAMPLE_RATE / WINDOW_SIZE;
    double x = 2.0 * M_PI * f * SPATIAL_MIC_SPACING_M / SPATIAL_SPEED_OF_SOUND;
    common.gamma_diff[i] = (x < 1e-6) ? 1.0f : (float)(sin(x) / x);
  }
  common.init = 1;
}

static int check_init(void) {
  pthread_once(&common_init_once, init_common_state);
  return common.init && common.kfft != NULL;
}

static void dct(float *out, const float *in) {
  int i;
  if (!check_init()) {
    memset(out, 0, NB_BANDS * sizeof(float));
    return;
  }
  for (i=0;i<NB_BANDS;i++) {
    int j;
    float sum = 0;
    for (j=0;j<NB_BANDS;j++) {
      sum += in[j] * common.dct_table[j*NB_BANDS + i];
    }
    out[i] = sum*sqrt(2./22);
  }
}

#if 0
static void idct(float *out, const float *in) {
  int i;
  if (!check_init()) {
    memset(out, 0, NB_BANDS * sizeof(float));
    return;
  }
  for (i=0;i<NB_BANDS;i++) {
    int j;
    float sum = 0;
    for (j=0;j<NB_BANDS;j++) {
      sum += in[j] * common.dct_table[i*NB_BANDS + j];
    }
    out[i] = sum*sqrt(2./22);
  }
}
#endif

static void forward_transform(kiss_fft_cpx *out, const float *in) {
  int i;
  kiss_fft_cpx x[WINDOW_SIZE];
  kiss_fft_cpx y[WINDOW_SIZE];
  if (!check_init()) {
    memset(out, 0, FREQ_SIZE * sizeof(kiss_fft_cpx));
    return;
  }
  for (i=0;i<WINDOW_SIZE;i++) {
    x[i].r = in[i];
    x[i].i = 0;
  }
  rnn_fft(common.kfft, x, y, 0);
  for (i=0;i<FREQ_SIZE;i++) {
    out[i] = y[i];
  }
}

static void inverse_transform(float *out, const kiss_fft_cpx *in) {
  int i;
  kiss_fft_cpx x[WINDOW_SIZE];
  kiss_fft_cpx y[WINDOW_SIZE];
  if (!check_init()) {
    memset(out, 0, WINDOW_SIZE * sizeof(float));
    return;
  }
  for (i=0;i<FREQ_SIZE;i++) {
    x[i] = in[i];
  }
  for (;i<WINDOW_SIZE;i++) {
    x[i].r = x[WINDOW_SIZE - i].r;
    x[i].i = -x[WINDOW_SIZE - i].i;
  }
  rnn_fft(common.kfft, x, y, 0);

  out[0] = WINDOW_SIZE*y[0].r;
  for (i=1;i<WINDOW_SIZE;i++) {
    out[i] = WINDOW_SIZE*y[WINDOW_SIZE - i].r;
  }
}

static void apply_window(float *x) {
  int i;
  if (!check_init())
    return;
  for (i=0;i<FRAME_SIZE;i++) {
    x[i] *= common.half_window[i];
    x[WINDOW_SIZE - 1 - i] *= common.half_window[i];
  }
}

int rnnoise_get_size(void) {
  return sizeof(DenoiseState);
}

int rnnoise_get_frame_size(void) {
  return FRAME_SIZE;
}

int rnnoise_init(DenoiseState *st, RNNModel *model) {
  if (!st || !check_init())
    return -1;
  float *v = st->rnn.vad_gru_state;
  float *n = st->rnn.noise_gru_state;
  float *d = st->rnn.denoise_gru_state;
  const RNNModel *prev_model = st->rnn.model;
  const RNNModel *next_model = model ? model : &rnnoise_model_orig;
  if (prev_model != next_model) {
    free(v);
    free(n);
    free(d);
    v = NULL;
    n = NULL;
    d = NULL;
  }
  memset(st, 0, sizeof(*st));
  st->rnn.model = next_model;
  st->rnn.vad_gru_state = v ? v : calloc(sizeof(float), next_model->vad_gru_size);
  st->rnn.noise_gru_state = n ? n : calloc(sizeof(float), next_model->noise_gru_size);
  st->rnn.denoise_gru_state = d ? d : calloc(sizeof(float), next_model->denoise_gru_size);
  if (!st->rnn.vad_gru_state || !st->rnn.noise_gru_state || !st->rnn.denoise_gru_state) {
    free(st->rnn.vad_gru_state);
    free(st->rnn.noise_gru_state);
    free(st->rnn.denoise_gru_state);
    st->rnn.vad_gru_state = NULL;
    st->rnn.noise_gru_state = NULL;
    st->rnn.denoise_gru_state = NULL;
    return -1;
  }
  memset(st->rnn.vad_gru_state, 0, sizeof(float) * next_model->vad_gru_size);
  memset(st->rnn.noise_gru_state, 0, sizeof(float) * next_model->noise_gru_size);
  memset(st->rnn.denoise_gru_state, 0, sizeof(float) * next_model->denoise_gru_size);
  for (int i = 0; i < FREQ_SIZE; i++)
    st->sp_g_prev[i] = 1.0f;
  return 0;
}

DenoiseState *rnnoise_create(RNNModel *model) {
  DenoiseState *st;
  st = calloc(1, rnnoise_get_size());
  if (!st)
    return NULL;
  if (rnnoise_init(st, model) != 0) {
    free(st);
    return NULL;
  }
  return st;
}

void rnnoise_destroy(DenoiseState *st) {
  if (!st)
    return;
  free(st->rnn.vad_gru_state);
  free(st->rnn.noise_gru_state);
  free(st->rnn.denoise_gru_state);
  free(st);
}

#if TRAINING
int lowpass = FREQ_SIZE;
int band_lp = NB_BANDS;
#endif

static void frame_analysis(DenoiseState *st, kiss_fft_cpx *X, float *Ex, const float *in) {
  int i;
  float x[WINDOW_SIZE];
  RNN_COPY(x, st->analysis_mem, FRAME_SIZE);
  for (i=0;i<FRAME_SIZE;i++) x[FRAME_SIZE + i] = in[i];
  RNN_COPY(st->analysis_mem, in, FRAME_SIZE);
  apply_window(x);
  forward_transform(X, x);
#if TRAINING
  for (i=lowpass;i<FREQ_SIZE;i++)
    X[i].r = X[i].i = 0;
#endif
  compute_band_energy(Ex, X);
}

static int compute_frame_features(DenoiseState *st, kiss_fft_cpx *X, kiss_fft_cpx *P,
                                  float *Ex, float *Ep, float *Exp, float *features, const float *in) {
  int i;
  float E = 0;
  float *ceps_0, *ceps_1, *ceps_2;
  float spec_variability = 0;
  float Ly[NB_BANDS];
  float p[WINDOW_SIZE];
  float pitch_buf[PITCH_BUF_SIZE>>1];
  int pitch_index;
  float gain;
  float *(pre[1]);
  float tmp[NB_BANDS];
  float follow, logMax;
  frame_analysis(st, X, Ex, in);
  RNN_MOVE(st->pitch_buf, &st->pitch_buf[FRAME_SIZE], PITCH_BUF_SIZE-FRAME_SIZE);
  RNN_COPY(&st->pitch_buf[PITCH_BUF_SIZE-FRAME_SIZE], in, FRAME_SIZE);
  pre[0] = &st->pitch_buf[0];
  rnn_pitch_downsample(pre, pitch_buf, PITCH_BUF_SIZE, 1);
  rnn_pitch_search(pitch_buf+(PITCH_MAX_PERIOD>>1), pitch_buf, PITCH_FRAME_SIZE,
               PITCH_MAX_PERIOD-3*PITCH_MIN_PERIOD, &pitch_index);
  pitch_index = PITCH_MAX_PERIOD-pitch_index;

  gain = rnn_remove_doubling(pitch_buf, PITCH_MAX_PERIOD, PITCH_MIN_PERIOD,
          PITCH_FRAME_SIZE, &pitch_index, st->last_period, st->last_gain);
  st->last_period = pitch_index;
  st->last_gain = gain;
  for (i=0;i<WINDOW_SIZE;i++)
    p[i] = st->pitch_buf[PITCH_BUF_SIZE-WINDOW_SIZE-pitch_index+i];
  apply_window(p);
  forward_transform(P, p);
  compute_band_energy(Ep, P);
  compute_band_corr(Exp, X, P);
  for (i=0;i<NB_BANDS;i++) Exp[i] = Exp[i]/sqrt(.001+Ex[i]*Ep[i]);
  dct(tmp, Exp);
  for (i=0;i<NB_DELTA_CEPS;i++) features[NB_BANDS+2*NB_DELTA_CEPS+i] = tmp[i];
  features[NB_BANDS+2*NB_DELTA_CEPS] -= 1.3;
  features[NB_BANDS+2*NB_DELTA_CEPS+1] -= 0.9;
  features[NB_BANDS+3*NB_DELTA_CEPS] = .01*(pitch_index-300);
  logMax = -2;
  follow = -2;
  for (i=0;i<NB_BANDS;i++) {
    Ly[i] = log10(1e-2+Ex[i]);
    Ly[i] = MAX16(logMax-7, MAX16(follow-1.5, Ly[i]));
    logMax = MAX16(logMax, Ly[i]);
    follow = MAX16(follow-1.5, Ly[i]);
    E += Ex[i];
  }
  if (!TRAINING && E < 0.04) {

    RNN_CLEAR(features, NB_FEATURES);
    return 1;
  }
  dct(features, Ly);
  features[0] -= 12;
  features[1] -= 4;
  ceps_0 = st->cepstral_mem[st->memid];
  ceps_1 = (st->memid < 1) ? st->cepstral_mem[CEPS_MEM+st->memid-1] : st->cepstral_mem[st->memid-1];
  ceps_2 = (st->memid < 2) ? st->cepstral_mem[CEPS_MEM+st->memid-2] : st->cepstral_mem[st->memid-2];
  for (i=0;i<NB_BANDS;i++) ceps_0[i] = features[i];
  st->memid++;
  for (i=0;i<NB_DELTA_CEPS;i++) {
    features[i] = ceps_0[i] + ceps_1[i] + ceps_2[i];
    features[NB_BANDS+i] = ceps_0[i] - ceps_2[i];
    features[NB_BANDS+NB_DELTA_CEPS+i] =  ceps_0[i] - 2*ceps_1[i] + ceps_2[i];
  }

  if (st->memid == CEPS_MEM) st->memid = 0;
  for (i=0;i<CEPS_MEM;i++)
  {
    int j;
    float mindist = 1e15f;
    for (j=0;j<CEPS_MEM;j++)
    {
      int k;
      float dist=0;
      for (k=0;k<NB_BANDS;k++)
      {
        float tmp;
        tmp = st->cepstral_mem[i][k] - st->cepstral_mem[j][k];
        dist += tmp*tmp;
      }
      if (j!=i)
        mindist = MIN32(mindist, dist);
    }
    spec_variability += mindist;
  }
  features[NB_BANDS+3*NB_DELTA_CEPS+1] = spec_variability/CEPS_MEM-2.1;
  return TRAINING && E < 0.1;
}

static void frame_synthesis(DenoiseState *st, float *out, const kiss_fft_cpx *y) {
  float x[WINDOW_SIZE];
  int i;
  inverse_transform(x, y);
  apply_window(x);
  for (i=0;i<FRAME_SIZE;i++) out[i] = x[i] + st->synthesis_mem[i];
  RNN_COPY(st->synthesis_mem, &x[FRAME_SIZE], FRAME_SIZE);
}

static void biquad(float *y, float mem[2], const float *x, const float *b, const float *a, int N) {
  int i;
  for (i=0;i<N;i++) {
    float xi, yi;
    xi = x[i];
    yi = x[i] + mem[0];
    mem[0] = mem[1] + (b[0]*(double)xi - a[0]*(double)yi);
    mem[1] = (b[1]*(double)xi - a[1]*(double)yi);
    y[i] = yi;
  }
}

static void pitch_filter(kiss_fft_cpx *X, const kiss_fft_cpx *P, const float *Ex, const float *Ep,
                  const float *Exp, const float *g) {
  int i;
  float r[NB_BANDS];
  float rf[FREQ_SIZE] = {0};
  for (i=0;i<NB_BANDS;i++) {
#if 0
    if (Exp[i]>g[i]) r[i] = 1;
    else r[i] = Exp[i]*(1-g[i])/(.001 + g[i]*(1-Exp[i]));
    r[i] = MIN16(1, MAX16(0, r[i]));
#else
    if (Exp[i]>g[i]) r[i] = 1;
    else r[i] = SQUARE(Exp[i])*(1-SQUARE(g[i]))/(.001 + SQUARE(g[i])*(1-SQUARE(Exp[i])));
    r[i] = sqrt(MIN16(1, MAX16(0, r[i])));
#endif
    r[i] *= sqrt(Ex[i]/(1e-8+Ep[i]));
  }
  interp_band_gain(rf, r);
  for (i=0;i<FREQ_SIZE;i++) {
    X[i].r += rf[i]*P[i].r;
    X[i].i += rf[i]*P[i].i;
  }
  float newE[NB_BANDS];
  compute_band_energy(newE, X);
  float norm[NB_BANDS];
  float normf[FREQ_SIZE]={0};
  for (i=0;i<NB_BANDS;i++) {
    norm[i] = sqrt(Ex[i]/(1e-8+newE[i]));
  }
  interp_band_gain(normf, norm);
  for (i=0;i<FREQ_SIZE;i++) {
    X[i].r *= normf[i];
    X[i].i *= normf[i];
  }
}

static void ref_frame_analysis(DenoiseState *st, kiss_fft_cpx *Xr, const float *ref_hp) {
  int i;
  float x[WINDOW_SIZE];
  RNN_COPY(x, st->ref_analysis_mem, FRAME_SIZE);
  for (i = 0; i < FRAME_SIZE; i++)
    x[FRAME_SIZE + i] = ref_hp[i];
  RNN_COPY(st->ref_analysis_mem, ref_hp, FRAME_SIZE);
  apply_window(x);
  forward_transform(Xr, x);
}

static void compute_spatial_mask(DenoiseState *st,
                                 const kiss_fft_cpx *X,
                                 const kiss_fft_cpx *Xr,
                                 float vad_prob,
                                 int spatial_mode,
                                 float *g_sp) {
  const float alpha = 0.65f;
  float e_l_mid = 0.0f;
  float e_r_mid = 0.0f;
  float wind_def = 0.0f;
  int k;

  if (!check_init()) {
    for (k = 0; k < FREQ_SIZE; k++)
      g_sp[k] = 1.0f;
    return;
  }

  for (k = 0; k < FREQ_SIZE; k++) {
    float p1 = X[k].r * X[k].r + X[k].i * X[k].i;
    float p2 = Xr[k].r * Xr[k].r + Xr[k].i * Xr[k].i;
    float cr = X[k].r * Xr[k].r + X[k].i * Xr[k].i;
    float ci = X[k].i * Xr[k].r - X[k].r * Xr[k].i;
    st->sp_s11[k] = alpha * st->sp_s11[k] + (1.0f - alpha) * p1;
    st->sp_s22[k] = alpha * st->sp_s22[k] + (1.0f - alpha) * p2;
    st->sp_s12_r[k] = alpha * st->sp_s12_r[k] + (1.0f - alpha) * cr;
    st->sp_s12_i[k] = alpha * st->sp_s12_i[k] + (1.0f - alpha) * ci;
    if (k >= 5 && k <= 40) {
      e_l_mid += st->sp_s11[k];
      e_r_mid += st->sp_s22[k];
    }
    if (k >= 2 && k <= 12) {
      float den = sqrtf(st->sp_s11[k] * st->sp_s22[k]) + 1e-12f;
      float cm = sqrtf(st->sp_s12_r[k] * st->sp_s12_r[k] +
                       st->sp_s12_i[k] * st->sp_s12_i[k]) / den;
      float gd = common.gamma_diff[k] * 0.75f;
      if (cm < gd && st->sp_s11[k] > 0.02f)
        wind_def += (gd - cm) / gd;
    }
  }

  if (spatial_mode == RNNOISE_SPATIAL_FULL) {
    float mid_pld_db = 10.0f * log10f((e_l_mid + 1e-12f) / (e_r_mid + 1e-12f));
    float wind_score = wind_def / 11.0f;
    if (e_l_mid > 1.7f && wind_score < 0.25f) {
      if (mid_pld_db > 1.8f && vad_prob > 0.25f)
        st->sp_pld_near_ema = 0.88f * st->sp_pld_near_ema + 0.12f;
      else if (mid_pld_db < 0.8f && vad_prob > 0.50f)
        st->sp_pld_near_ema = 0.97f * st->sp_pld_near_ema;
    }
  }

  for (k = 0; k < FREQ_SIZE; k++) {
    float p1 = st->sp_s11[k];
    float p2 = st->sp_s22[k];
    float g = 1.0f;
    if (p1 + p2 > 1e-4f) {
      float den = sqrtf(p1 * p2) + 1e-12f;
      float gxr = st->sp_s12_r[k] / den;
      float gxi = st->sp_s12_i[k] / den;
      float gxm2 = gxr * gxr + gxi * gxi;
      if (gxm2 > 0.998f)
        gxm2 = 0.998f;
      float gxm = sqrtf(gxm2);
      float gn = common.gamma_diff[k];

      if (spatial_mode == RNNOISE_SPATIAL_WIND) {
        if (k >= 1 && k <= 16) {
          float ef = fmaxf(0.25f, gn * 0.70f);
          if (gxm < ef) {
            float r = gxm / ef;
            g = 0.08f + 0.92f * r * r;
          }
        }
      } else {
        float g_cdr = 1.0f;
        if (k >= 3 && k <= 160) {
          float cdr = 10.0f;
          if (fabsf(gn) < 0.92f) {
            float disc = gn * gn * gxr * gxr - gn * gn * gxm2 + gn * gn -
                         2.0f * gn * gxr + gxm2;
            if (disc < 0.0f)
              disc = 0.0f;
            float num = gn * gxr - gxm2 - sqrtf(disc);
            float dc = gxm2 - 1.0f;
            cdr = (dc < -1e-6f) ? (num / dc) : 100.0f;
            if (cdr < 0.0f)
              cdr = 0.0f;
            else if (cdr > 100.0f)
              cdr = 100.0f;
          }
          g_cdr = sqrtf(fmaxf(0.10f, cdr / (cdr + 1.2f)));
          if (k > 36) {
            float bl = fminf(1.0f, (float)(k - 36) / 60.0f);
            g_cdr = g_cdr * (1.0f - 0.5f * bl) + 0.5f * bl;
          }
        }

        float g_wind = 1.0f;
        if (k >= 1 && k <= 24) {
          float ef = fmaxf(0.25f, gn * 0.70f);
          if (gxm < ef) {
            float r = gxm / ef;
            g_wind = 0.08f + 0.92f * r * r;
          }
        }

        float g_pld = 1.0f;
        if (k >= 2 && k <= 310) {
          float pld = (p1 - p2) / (p1 + p2 + 1e-12f);
          if (pld < -0.12f) {
            float x = (-0.12f - pld) / 0.22f;
            if (x > 1.0f)
              x = 1.0f;
            g_pld = 1.0f - 0.88f * x;
          }
          if (st->sp_pld_near_ema > 0.12f) {
            float nw = fminf(1.0f, (st->sp_pld_near_ema - 0.12f) / 0.35f);
            float gj;
            if (pld >= 0.28f)
              gj = 1.0f;
            else if (pld <= -0.10f)
              gj = 0.08f;
            else {
              float t = (pld + 0.10f) / 0.38f;
              gj = 0.08f + 0.92f * t * t;
            }
            g_pld = (1.0f - nw) * g_pld + nw * fminf(g_pld, gj);
          }
        }

        g = fmaxf(0.06f, fminf(1.0f, g_cdr * g_wind * g_pld));
      }
    }

    float ga = (g > st->sp_g_prev[k]) ? 0.55f : 0.35f;
    g = st->sp_g_prev[k] + ga * (g - st->sp_g_prev[k]);
    st->sp_g_prev[k] = g;
    g_sp[k] = g;
  }
}

float rnnoise_process_frame_dual(DenoiseState *st,
                                 float *out,
                                 const float *in,
                                 const float *ref,
                                 int spatial_mode,
                                 float wet) {
  int i;
  kiss_fft_cpx X[FREQ_SIZE];
  kiss_fft_cpx P[WINDOW_SIZE];
  float x[FRAME_SIZE];
  float Ex[NB_BANDS], Ep[NB_BANDS];
  float Exp[NB_BANDS];
  float features[NB_FEATURES];
  float g[NB_BANDS];
  float gf[FREQ_SIZE]={1};
  float g_sp[FREQ_SIZE];
  float vad_prob = 0;
  int silence;
  const int use_spatial = (ref != NULL) && (spatial_mode != RNNOISE_SPATIAL_OFF);
  static const float a_hp[2] = {-1.99599, 0.99600};
  static const float b_hp[2] = {-2, 1};

  if (!st || !out || !in)
    return 0.0f;
  if (!check_init() || !st->rnn.model ||
      !st->rnn.vad_gru_state || !st->rnn.noise_gru_state || !st->rnn.denoise_gru_state) {
    memmove(out, in, FRAME_SIZE * sizeof(float));
    return 1.0f;
  }

  if (wet < 0.0f)
    wet = 0.0f;
  else if (wet > 1.0f)
    wet = 1.0f;

  biquad(x, st->mem_hp_x, in, b_hp, a_hp, FRAME_SIZE);
  silence = compute_frame_features(st, X, P, Ex, Ep, Exp, features, x);

  if (!silence) {
    compute_rnn(&st->rnn, g, &vad_prob, features);
    if (use_spatial) {
      float xr_hp[FRAME_SIZE];
      kiss_fft_cpx Xr[FREQ_SIZE];
      biquad(xr_hp, st->mem_hp_ref, ref, b_hp, a_hp, FRAME_SIZE);
      ref_frame_analysis(st, Xr, xr_hp);
      compute_spatial_mask(st, X, Xr, vad_prob, spatial_mode, g_sp);
    } else if (ref != NULL) {
      st->mem_hp_ref[0] = st->mem_hp_x[0];
      st->mem_hp_ref[1] = st->mem_hp_x[1];
      RNN_COPY(st->ref_analysis_mem, st->analysis_mem, FRAME_SIZE);
    }
    if (wet >= 0.5f)
      pitch_filter(X, P, Ex, Ep, Exp, g);
    for (i=0;i<NB_BANDS;i++) {
      float alpha = .6f;
      g[i] = MAX16(g[i], alpha*st->lastg[i]);
      st->lastg[i] = g[i];
    }
    interp_band_gain(gf, g);
    if (use_spatial) {
      const float dry = 1.0f - wet;
      for (i=0;i<FREQ_SIZE;i++) {
        float gain = (wet * gf[i] + dry) * g_sp[i];
        X[i].r *= gain;
        X[i].i *= gain;
      }
    } else if (wet < 0.9999f) {
      const float dry = 1.0f - wet;
      for (i=0;i<FREQ_SIZE;i++) {
        float gain = wet * gf[i] + dry;
        X[i].r *= gain;
        X[i].i *= gain;
      }
    } else {
      for (i=0;i<FREQ_SIZE;i++) {
        X[i].r *= gf[i];
        X[i].i *= gf[i];
      }
    }
  } else if (use_spatial) {
    float xr_hp[FRAME_SIZE];
    biquad(xr_hp, st->mem_hp_ref, ref, b_hp, a_hp, FRAME_SIZE);
    RNN_COPY(st->ref_analysis_mem, xr_hp, FRAME_SIZE);
  } else if (ref != NULL) {
    st->mem_hp_ref[0] = st->mem_hp_x[0];
    st->mem_hp_ref[1] = st->mem_hp_x[1];
    RNN_COPY(st->ref_analysis_mem, st->analysis_mem, FRAME_SIZE);
  }

  frame_synthesis(st, out, X);
  return vad_prob;
}

float rnnoise_process_frame(DenoiseState *st, float *out, const float *in) {
  return rnnoise_process_frame_dual(st, out, in, NULL, RNNOISE_SPATIAL_OFF, 1.0f);
}

#if TRAINING

static float uni_rand() {
  return rand()/(double)RAND_MAX-.5;
}

static void rand_resp(float *a, float *b) {
  a[0] = .75*uni_rand();
  a[1] = .75*uni_rand();
  b[0] = .75*uni_rand();
  b[1] = .75*uni_rand();
}

int main(int argc, char **argv) {
  int i;
  int count=0;
  static const float a_hp[2] = {-1.99599, 0.99600};
  static const float b_hp[2] = {-2, 1};
  float a_noise[2] = {0};
  float b_noise[2] = {0};
  float a_sig[2] = {0};
  float b_sig[2] = {0};
  float mem_hp_x[2]={0};
  float mem_hp_n[2]={0};
  float mem_resp_x[2]={0};
  float mem_resp_n[2]={0};
  float x[FRAME_SIZE];
  float n[FRAME_SIZE];
  float xn[FRAME_SIZE];
  int vad_cnt=0;
  int gain_change_count=0;
  float speech_gain = 1, noise_gain = 1;
  FILE *f1, *f2;
  int maxCount;
  DenoiseState *st;
  DenoiseState *noise_state;
  DenoiseState *noisy;
  st = rnnoise_create(NULL);
  noise_state = rnnoise_create(NULL);
  noisy = rnnoise_create(NULL);
  if (argc!=4) {
    fprintf(stderr, "usage: %s <speech> <noise> <count>\n", argv[0]);
    return 1;
  }
  f1 = fopen(argv[1], "r");
  f2 = fopen(argv[2], "r");
  maxCount = atoi(argv[3]);
  for(i=0;i<150;i++) {
    short tmp[FRAME_SIZE];
    fread(tmp, sizeof(short), FRAME_SIZE, f2);
  }
  while (1) {
    kiss_fft_cpx X[FREQ_SIZE], Y[FREQ_SIZE], N[FREQ_SIZE], P[WINDOW_SIZE];
    float Ex[NB_BANDS], Ey[NB_BANDS], En[NB_BANDS], Ep[NB_BANDS];
    float Exp[NB_BANDS];
    float Ln[NB_BANDS];
    float features[NB_FEATURES];
    float g[NB_BANDS];
    short tmp[FRAME_SIZE];
    float vad=0;
    float E=0;
    if (count==maxCount) break;
    if ((count%1000)==0) fprintf(stderr, "%d\r", count);
    if (++gain_change_count > 2821) {
      speech_gain = pow(10., (-40+(rand()%60))/20.);
      noise_gain = pow(10., (-30+(rand()%50))/20.);
      if (rand()%10==0) noise_gain = 0;
      noise_gain *= speech_gain;
      if (rand()%10==0) speech_gain = 0;
      gain_change_count = 0;
      rand_resp(a_noise, b_noise);
      rand_resp(a_sig, b_sig);
      lowpass = FREQ_SIZE * 3000./24000. * pow(50., rand()/(double)RAND_MAX);
      for (i=0;i<NB_BANDS;i++) {
        if (eband5ms[i]<<FRAME_SIZE_SHIFT > lowpass) {
          band_lp = i;
          break;
        }
      }
    }
    if (speech_gain != 0) {
      fread(tmp, sizeof(short), FRAME_SIZE, f1);
      if (feof(f1)) {
        rewind(f1);
        fread(tmp, sizeof(short), FRAME_SIZE, f1);
      }
      for (i=0;i<FRAME_SIZE;i++) x[i] = speech_gain*tmp[i];
      for (i=0;i<FRAME_SIZE;i++) E += tmp[i]*(float)tmp[i];
    } else {
      for (i=0;i<FRAME_SIZE;i++) x[i] = 0;
      E = 0;
    }
    if (noise_gain!=0) {
      fread(tmp, sizeof(short), FRAME_SIZE, f2);
      if (feof(f2)) {
        rewind(f2);
        fread(tmp, sizeof(short), FRAME_SIZE, f2);
      }
      for (i=0;i<FRAME_SIZE;i++) n[i] = noise_gain*tmp[i];
    } else {
      for (i=0;i<FRAME_SIZE;i++) n[i] = 0;
    }
    biquad(x, mem_hp_x, x, b_hp, a_hp, FRAME_SIZE);
    biquad(x, mem_resp_x, x, b_sig, a_sig, FRAME_SIZE);
    biquad(n, mem_hp_n, n, b_hp, a_hp, FRAME_SIZE);
    biquad(n, mem_resp_n, n, b_noise, a_noise, FRAME_SIZE);
    for (i=0;i<FRAME_SIZE;i++) xn[i] = x[i] + n[i];
    if (E > 1e9f) {
      vad_cnt=0;
    } else if (E > 1e8f) {
      vad_cnt -= 5;
    } else if (E > 1e7f) {
      vad_cnt++;
    } else {
      vad_cnt+=2;
    }
    if (vad_cnt < 0) vad_cnt = 0;
    if (vad_cnt > 15) vad_cnt = 15;

    if (vad_cnt >= 10) vad = 0;
    else if (vad_cnt > 0) vad = 0.5f;
    else vad = 1.f;

    frame_analysis(st, Y, Ey, x);
    frame_analysis(noise_state, N, En, n);
    for (i=0;i<NB_BANDS;i++) Ln[i] = log10(1e-2+En[i]);
    int silence = compute_frame_features(noisy, X, P, Ex, Ep, Exp, features, xn);
    pitch_filter(X, P, Ex, Ep, Exp, g);

    for (i=0;i<NB_BANDS;i++) {
      g[i] = sqrt((Ey[i]+1e-3)/(Ex[i]+1e-3));
      if (g[i] > 1) g[i] = 1;
      if (silence || i > band_lp) g[i] = -1;
      if (Ey[i] < 5e-2 && Ex[i] < 5e-2) g[i] = -1;
      if (vad==0 && noise_gain==0) g[i] = -1;
    }
    count++;
#if 1
    fwrite(features, sizeof(float), NB_FEATURES, stdout);
    fwrite(g, sizeof(float), NB_BANDS, stdout);
    fwrite(Ln, sizeof(float), NB_BANDS, stdout);
    fwrite(&vad, sizeof(float), 1, stdout);
#endif
  }
  fprintf(stderr, "matrix size: %d x %d\n", count, NB_FEATURES + 2*NB_BANDS + 1);
  fclose(f1);
  fclose(f2);
  return 0;
}

#endif
