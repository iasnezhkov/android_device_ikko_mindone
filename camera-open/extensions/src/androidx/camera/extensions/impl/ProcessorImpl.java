/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

package androidx.camera.extensions.impl;

import android.util.Size;
import android.view.Surface;

public interface ProcessorImpl {
    void onOutputSurface(Surface surface, int imageFormat);
    void onResolutionUpdate(Size size);
    void onImageFormatUpdate(int imageFormat);
}
