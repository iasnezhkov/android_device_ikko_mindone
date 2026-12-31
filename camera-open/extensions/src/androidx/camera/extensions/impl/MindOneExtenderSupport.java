/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

package androidx.camera.extensions.impl;

import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CaptureRequest;
import android.hardware.camera2.CaptureResult;
import android.util.Pair;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;

final class MindOneExtenderSupport {
    private MindOneExtenderSupport() {
    }

    static boolean supportsSceneMode(CameraCharacteristics characteristics, int sceneMode) {
        if (characteristics == null) {
            return false;
        }
        int[] modes = characteristics.get(CameraCharacteristics.CONTROL_AVAILABLE_SCENE_MODES);
        if (modes == null) {
            return false;
        }
        for (int m : modes) {
            if (m == sceneMode) {
                return true;
            }
        }
        return false;
    }

    static CaptureStageImpl buildStage(int id, int controlMode, int sceneMode, boolean highQuality) {
        List<Pair<CaptureRequest.Key, Object>> params = new ArrayList<>();
        params.add(Pair.create(CaptureRequest.CONTROL_MODE, controlMode));
        params.add(Pair.create(CaptureRequest.CONTROL_SCENE_MODE, sceneMode));
        if (highQuality) {
            params.add(Pair.create(CaptureRequest.EDGE_MODE, CaptureRequest.EDGE_MODE_HIGH_QUALITY));
            params.add(Pair.create(CaptureRequest.NOISE_REDUCTION_MODE,
                    CaptureRequest.NOISE_REDUCTION_MODE_HIGH_QUALITY));
        }
        final List<Pair<CaptureRequest.Key, Object>> immutable =
                Collections.unmodifiableList(params);
        return new CaptureStageImpl() {
            @Override
            public int getId() {
                return id;
            }

            @Override
            public List<Pair<CaptureRequest.Key, Object>> getParameters() {
                return immutable;
            }
        };
    }

    static List<CaptureRequest.Key> availableRequestKeys() {
        return Collections.unmodifiableList(Arrays.<CaptureRequest.Key>asList(
                CaptureRequest.CONTROL_AF_MODE,
                CaptureRequest.CONTROL_AF_TRIGGER,
                CaptureRequest.CONTROL_AF_REGIONS,
                CaptureRequest.CONTROL_AE_REGIONS,
                CaptureRequest.CONTROL_AE_EXPOSURE_COMPENSATION,
                CaptureRequest.CONTROL_AE_LOCK,
                CaptureRequest.CONTROL_AWB_LOCK,
                CaptureRequest.CONTROL_ZOOM_RATIO,
                CaptureRequest.SCALER_CROP_REGION,
                CaptureRequest.FLASH_MODE,
                CaptureRequest.JPEG_QUALITY,
                CaptureRequest.JPEG_ORIENTATION
        ));
    }

    static List<CaptureResult.Key> availableResultKeys() {
        return Collections.unmodifiableList(Arrays.<CaptureResult.Key>asList(
                CaptureResult.CONTROL_AF_STATE,
                CaptureResult.CONTROL_AE_STATE,
                CaptureResult.CONTROL_AWB_STATE,
                CaptureResult.CONTROL_ZOOM_RATIO,
                CaptureResult.FLASH_STATE,
                CaptureResult.SENSOR_EXPOSURE_TIME,
                CaptureResult.SENSOR_SENSITIVITY,
                CaptureResult.LENS_FOCUS_DISTANCE
        ));
    }
}
