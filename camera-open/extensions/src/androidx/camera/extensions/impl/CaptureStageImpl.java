/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

package androidx.camera.extensions.impl;

import android.hardware.camera2.CaptureRequest;
import android.util.Pair;
import java.util.List;

public interface CaptureStageImpl {
    int getId();
    List<Pair<CaptureRequest.Key, Object>> getParameters();
}
