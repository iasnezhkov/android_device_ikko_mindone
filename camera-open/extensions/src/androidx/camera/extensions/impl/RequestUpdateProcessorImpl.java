/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

package androidx.camera.extensions.impl;

import android.hardware.camera2.TotalCaptureResult;

public interface RequestUpdateProcessorImpl extends ProcessorImpl {
    CaptureStageImpl process(TotalCaptureResult result);
}
