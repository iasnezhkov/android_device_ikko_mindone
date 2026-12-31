/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

package androidx.camera.extensions.impl;

import android.hardware.camera2.TotalCaptureResult;
import android.media.Image;
import android.util.Pair;
import android.util.Size;
import android.view.Surface;
import java.util.Map;
import java.util.concurrent.Executor;

public interface CaptureProcessorImpl extends ProcessorImpl {
    void process(Map<Integer, Pair<Image, TotalCaptureResult>> results);
    void process(Map<Integer, Pair<Image, TotalCaptureResult>> results,
            ProcessResultImpl resultCallback, Executor executor);
    void onResolutionUpdate(Size size, Size postviewSize);
    void onPostviewOutputSurface(Surface surface);
    void processWithPostview(Map<Integer, Pair<Image, TotalCaptureResult>> results,
            ProcessResultImpl resultCallback, Executor executor);
}
