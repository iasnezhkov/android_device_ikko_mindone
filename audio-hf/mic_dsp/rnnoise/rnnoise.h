/*
 * SPDX-FileCopyrightText: 2017 Mozilla
 * SPDX-FileCopyrightText: 2005-2017 Xiph.Org Foundation
 * SPDX-FileCopyrightText: 2003-2004 Mark Borgerding
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef RNNOISE_H
#define RNNOISE_H 1

#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef RNNOISE_EXPORT
# if defined(WIN32)
#  if defined(RNNOISE_BUILD) && defined(DLL_EXPORT)
#   define RNNOISE_EXPORT __declspec(dllexport)
#  else
#   define RNNOISE_EXPORT
#  endif
# elif defined(__GNUC__) && defined(RNNOISE_BUILD)
#  define RNNOISE_EXPORT __attribute__ ((visibility ("default")))
# else
#  define RNNOISE_EXPORT
# endif
#endif

typedef struct DenoiseState DenoiseState;
typedef struct RNNModel RNNModel;

enum rnnoise_spatial_mode {
  RNNOISE_SPATIAL_OFF = 0,
  RNNOISE_SPATIAL_WIND = 1,
  RNNOISE_SPATIAL_FULL = 2,
};


RNNOISE_EXPORT int rnnoise_get_size(void);


RNNOISE_EXPORT int rnnoise_get_frame_size(void);


RNNOISE_EXPORT int rnnoise_init(DenoiseState *st, RNNModel *model);


RNNOISE_EXPORT DenoiseState *rnnoise_create(RNNModel *model);


RNNOISE_EXPORT void rnnoise_destroy(DenoiseState *st);


RNNOISE_EXPORT float rnnoise_process_frame(DenoiseState *st, float *out, const float *in);


RNNOISE_EXPORT float rnnoise_process_frame_dual(DenoiseState *st,
                                                float *out,
                                                const float *in,
                                                const float *ref,
                                                int spatial_mode,
                                                float wet);


RNNOISE_EXPORT RNNModel *rnnoise_model_from_file(FILE *f);


RNNOISE_EXPORT void rnnoise_model_free(RNNModel *model);

#ifdef __cplusplus
}
#endif

#endif
