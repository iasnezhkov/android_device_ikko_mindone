/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

#pragma once
#include <android/binder_ibinder.h>
#ifdef MINDONE_MOCK_BINDER
inline void AIBinder_markVintfStability(AIBinder* b) {
    if (b) b->vintfStable = true;
}
#else
#ifdef __cplusplus
extern "C" {
#endif
void AIBinder_markVintfStability(AIBinder* binder);
#ifdef __cplusplus
}
#endif
#endif
