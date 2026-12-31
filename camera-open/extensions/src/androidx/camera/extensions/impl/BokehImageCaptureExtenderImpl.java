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
import java.util.Collections;
import java.util.List;

public class BokehImageCaptureExtenderImpl implements ImageCaptureExtenderImpl {
    public BokehImageCaptureExtenderImpl() {
    }

    @Override
    public boolean isExtensionAvailable(String cameraId,
            CameraCharacteristics cameraCharacteristics) {
        return MindOneExtenderSupport.supportsSceneMode(
                cameraCharacteristics, CaptureRequest.CONTROL_SCENE_MODE_PORTRAIT);
    }

    @Override
    public void init(String cameraId, CameraCharacteristics cameraCharacteristics) {
    }

    @Override
    public CaptureProcessorImpl getCaptureProcessor() {
        return null;
    }

    @Override
    public List<CaptureStageImpl> getCaptureStages() {
        return Collections.singletonList(MindOneExtenderSupport.buildStage(
                0, CaptureRequest.CONTROL_MODE_USE_SCENE_MODE,
                CaptureRequest.CONTROL_SCENE_MODE_PORTRAIT, true));
    }

    @Override
    public int getMaxCaptureStage() {
        return 1;
    }

    @Override
    public List<Pair<Integer, Size[]>> getSupportedResolutions() {
        return null;
    }

    @Override
    public List<Pair<Integer, Size[]>> getSupportedPostviewResolutions(Size captureSize) {
        return null;
    }

    @Override
    public Range<Long> getEstimatedCaptureLatencyRange(Size captureOutputSize) {
        if (captureOutputSize == null || captureOutputSize.getWidth() <= 0
                || captureOutputSize.getHeight() <= 0) {
            return new Range<>(600L, 1800L);
        }
        double area = (double) captureOutputSize.getWidth() * captureOutputSize.getHeight();
        double ratio = Math.min(1.0, Math.max(0.15, area / 12582912.0));
        long minMs = Math.round(250.0 + 350.0 * ratio);
        long maxMs = Math.round(500.0 + 1300.0 * ratio);
        return new Range<>(minMs, maxMs);
    }

    @Override
    public Pair<Long, Long> getRealtimeCaptureLatency() {
        return null;
    }

    @Override
    public boolean isPostviewAvailable() {
        return false;
    }

    @Override
    public boolean isCaptureProcessProgressAvailable() {
        return false;
    }

    @Override
    public List<CaptureRequest.Key> getAvailableCaptureRequestKeys() {
        return MindOneExtenderSupport.availableRequestKeys();
    }

    @Override
    public List<CaptureResult.Key> getAvailableCaptureResultKeys() {
        return MindOneExtenderSupport.availableResultKeys();
    }

    @Override
    public void onInit(String cameraId, CameraCharacteristics cameraCharacteristics,
            Context context) {
    }

    @Override
    public void onDeInit() {
    }

    @Override
    public CaptureStageImpl onPresetSession() {
        return null;
    }

    @Override
    public CaptureStageImpl onEnableSession() {
        return null;
    }

    @Override
    public CaptureStageImpl onDisableSession() {
        return null;
    }

    @Override
    public int onSessionType() {
        return -1;
    }
}
