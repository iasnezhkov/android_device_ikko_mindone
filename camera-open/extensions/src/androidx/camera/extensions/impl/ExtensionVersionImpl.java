/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

package androidx.camera.extensions.impl;

public class ExtensionVersionImpl {
    private static final String SUPPORTED_VERSION = "1.4.0";

    public ExtensionVersionImpl() {
    }

    public String checkApiVersion(String version) {
        if (version == null) {
            return SUPPORTED_VERSION;
        }
        String[] parts = version.split("\\.");
        if (parts.length >= 2) {
            try {
                int major = Integer.parseInt(parts[0]);
                int minor = Integer.parseInt(parts[1]);
                if (major == 1 && minor >= 1 && minor <= 3) {
                    return "1." + minor + ".0";
                }
            } catch (NumberFormatException ignored) {
            }
        }
        return SUPPORTED_VERSION;
    }

    public boolean isAdvancedExtenderImplemented() {
        return false;
    }
}
