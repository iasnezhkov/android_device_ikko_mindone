/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

package androidx.camera.extensions.impl;

import android.content.Context;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CaptureRequest;
import android.util.Pair;
import android.util.Size;
import java.util.List;

public class BokehPreviewExtenderImpl implements PreviewExtenderImpl {
    public BokehPreviewExtenderImpl() {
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
    public CaptureStageImpl getCaptureStage() {
        return MindOneExtenderSupport.buildStage(
                0, CaptureRequest.CONTROL_MODE_USE_SCENE_MODE,
                CaptureRequest.CONTROL_SCENE_MODE_PORTRAIT, false);
    }

    @Override
    public ProcessorType getProcessorType() {
        return ProcessorType.PROCESSOR_TYPE_NONE;
    }

    @Override
    public ProcessorImpl getProcessor() {
        return null;
    }

    @Override
    public List<Pair<Integer, Size[]>> getSupportedResolutions() {
        return null;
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
