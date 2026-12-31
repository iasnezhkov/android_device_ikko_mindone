/*
 * SPDX-FileCopyrightText: 2017 Mozilla
 * SPDX-FileCopyrightText: 2005-2017 Xiph.Org Foundation
 * SPDX-FileCopyrightText: 2003-2004 Mark Borgerding
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef RNN_DATA_H
#define RNN_DATA_H

#include "rnn.h"

struct RNNModel {
  int input_dense_size;
  const DenseLayer *input_dense;

  int vad_gru_size;
  const GRULayer *vad_gru;

  int noise_gru_size;
  const GRULayer *noise_gru;

  int denoise_gru_size;
  const GRULayer *denoise_gru;

  int denoise_output_size;
  const DenseLayer *denoise_output;

  int vad_output_size;
  const DenseLayer *vad_output;
};

struct RNNState {
  const RNNModel *model;
  float *vad_gru_state;
  float *noise_gru_state;
  float *denoise_gru_state;
};


#endif
