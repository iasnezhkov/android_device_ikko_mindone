/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

package androidx.camera.extensions.impl;

import android.content.Context;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CaptureRequest;
import android.hardware.camera2.CaptureResult;
import android.util.Pair;
import android.util.Range;
import android.util.Size;
import java.util.List;

public interface ImageCaptureExtenderImpl {
    boolean isExtensionAvailable(String cameraId, CameraCharacteristics cameraCharacteristics);
    void init(String cameraId, CameraCharacteristics cameraCharacteristics);
    CaptureProcessorImpl getCaptureProcessor();
    List<CaptureStageImpl> getCaptureStages();
    int getMaxCaptureStage();
    List<Pair<Integer, Size[]>> getSupportedResolutions();
    List<Pair<Integer, Size[]>> getSupportedPostviewResolutions(Size captureSize);
    Range<Long> getEstimatedCaptureLatencyRange(Size captureOutputSize);
    Pair<Long, Long> getRealtimeCaptureLatency();
    boolean isPostviewAvailable();
    boolean isCaptureProcessProgressAvailable();
    List<CaptureRequest.Key> getAvailableCaptureRequestKeys();
    List<CaptureResult.Key> getAvailableCaptureResultKeys();
    void onInit(String cameraId, CameraCharacteristics cameraCharacteristics, Context context);
    void onDeInit();
    CaptureStageImpl onPresetSession();
    CaptureStageImpl onEnableSession();
    CaptureStageImpl onDisableSession();
    int onSessionType();
}
