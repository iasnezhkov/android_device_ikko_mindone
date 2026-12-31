/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

package androidx.camera.extensions.impl;

import android.hardware.camera2.TotalCaptureResult;
import android.media.Image;
import java.util.concurrent.Executor;

public interface PreviewImageProcessorImpl extends ProcessorImpl {
    void process(Image image, TotalCaptureResult result);
    void process(Image image, TotalCaptureResult result, ProcessResultImpl resultCallback,
            Executor executor);
}
