/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

package androidx.camera.extensions.impl;

import android.content.Context;
import android.hardware.camera2.CameraCharacteristics;
import android.util.Pair;
import android.util.Size;
import java.util.List;

public interface PreviewExtenderImpl {
    enum ProcessorType {
        PROCESSOR_TYPE_NONE,
        PROCESSOR_TYPE_REQUEST_UPDATE_ONLY,
        PROCESSOR_TYPE_IMAGE_PROCESSOR
    }

    boolean isExtensionAvailable(String cameraId, CameraCharacteristics cameraCharacteristics);
    void init(String cameraId, CameraCharacteristics cameraCharacteristics);
    CaptureStageImpl getCaptureStage();
    ProcessorType getProcessorType();
    ProcessorImpl getProcessor();
    List<Pair<Integer, Size[]>> getSupportedResolutions();
    void onInit(String cameraId, CameraCharacteristics cameraCharacteristics, Context context);
    void onDeInit();
    CaptureStageImpl onPresetSession();
    CaptureStageImpl onEnableSession();
    CaptureStageImpl onDisableSession();
    int onSessionType();
}
