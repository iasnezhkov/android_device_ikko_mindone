// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

package org.mindone.keyhandler;

import android.Manifest;
import android.content.Context;
import android.content.Intent;
import android.hardware.camera2.CameraManager;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.PowerManager;
import android.os.SystemClock;
import android.os.UserHandle;
import android.provider.Settings;
import android.util.Log;
import android.view.InputDevice;
import android.view.KeyEvent;

import com.android.internal.os.DeviceKeyHandler;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.util.Arrays;
import java.util.Collections;
import java.util.HashSet;
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;

public class CameraFlipKeyHandler implements DeviceKeyHandler {
    private static final String TAG = "MindOneCameraFlip";

    private static final String CAMERA_CALLBACK_THREAD = "CameraFlipKeyHandler";

    private static final int POSITION_FOR_KEYCODE_F2 = CameraFlipContract.POSITION_BACK;

    private static final String HALL_POSITION_PATH =
            "/sys/devices/platform/soc/10010000.kp/hall_position";

    private static final String ACTION_SCREEN_CAMERA_GESTURE =
            "lineageos.intent.action.SCREEN_CAMERA_GESTURE";

    private static final long CAMERA_LAUNCH_WAKELOCK_MS = 3000L;
    private static final long CAMERA_LAUNCH_PENDING_TIMEOUT_MS = 1800L;
    private static final long CAMERA_RELEASE_HYSTERESIS_MS = 500L;

    private final Context mContext;
    private final CameraManager mCameraManager;
    private final PowerManager mPowerManager;
    private final PowerManager.WakeLock mCameraWakeLock;
    private final Set<String> mCameraInUse = ConcurrentHashMap.newKeySet();
    private final HandlerThread mCameraCallbackThread;
    private volatile Set<String> mKnownCameraIds = Collections.emptySet();
    private volatile boolean mCameraLaunchConsumed;
    private volatile long mLaunchPendingUntilMs;
    private volatile long mLastCameraReleasedMs;

    private final CameraManager.AvailabilityCallback mCameraAvailabilityCallback =
            new CameraManager.AvailabilityCallback() {
                @Override
                public void onCameraAvailable(String cameraId) {
                    if (mCameraInUse.remove(cameraId) && mCameraInUse.isEmpty()) {
                        mLastCameraReleasedMs = SystemClock.elapsedRealtime();
                    }
                }

                @Override
                public void onCameraUnavailable(String cameraId) {
                    final Set<String> known = mKnownCameraIds;
                    if (!known.isEmpty() && !known.contains(cameraId)) {
                        return;
                    }
                    mCameraInUse.add(cameraId);
                    mLaunchPendingUntilMs = 0L;
                }
            };

    public CameraFlipKeyHandler(Context context) {
        mContext = context;
        mPowerManager = context.getSystemService(PowerManager.class);
        if (mPowerManager != null) {
            mCameraWakeLock = mPowerManager.newWakeLock(
                    PowerManager.PARTIAL_WAKE_LOCK, "MindOneKeyHandler:CameraLaunch");
            mCameraWakeLock.setReferenceCounted(false);
        } else {
            mCameraWakeLock = null;
        }
        mCameraManager = context.getSystemService(CameraManager.class);
        if (mCameraManager != null) {
            mCameraCallbackThread = new HandlerThread(CAMERA_CALLBACK_THREAD);
            mCameraCallbackThread.start();
            final Handler handler = new Handler(mCameraCallbackThread.getLooper());
            handler.post(this::cacheCameraIds);
            try {
                mCameraManager.registerAvailabilityCallback(
                        mCameraAvailabilityCallback, handler);
            } catch (Exception e) {
                Log.w(TAG, "failed to register camera availability callback", e);
                mCameraCallbackThread.quitSafely();
            }
        } else {
            mCameraCallbackThread = null;
        }
        tryInitializeFromKernelBootState();
    }

    private void cacheCameraIds() {
        try {
            final String[] ids = mCameraManager.getCameraIdList();
            if (ids != null && ids.length != 0) {
                mKnownCameraIds = Collections.unmodifiableSet(new HashSet<>(Arrays.asList(ids)));
            }
        } catch (Exception e) {
            Log.w(TAG, "failed to enumerate cameras; treating every id as in use", e);
        }
    }

    @Override
    public KeyEvent handleKeyEvent(KeyEvent event) {
        final int keyCode = event.getKeyCode();
        if (keyCode != KeyEvent.KEYCODE_F2
                && keyCode != KeyEvent.KEYCODE_F3
                && keyCode != KeyEvent.KEYCODE_CAMERA) {
            return event;
        }

        final InputDevice device = event.getDevice();
        if (device == null || !CameraFlipContract.INPUT_DEVICE_NAME.equals(device.getName())) {
            return event;
        }

        if (keyCode == KeyEvent.KEYCODE_CAMERA) {
            return handleCameraKey(event);
        }

        if (event.getAction() == KeyEvent.ACTION_DOWN) {
            final int position = (keyCode == KeyEvent.KEYCODE_F2)
                    ? POSITION_FOR_KEYCODE_F2
                    : otherPosition(POSITION_FOR_KEYCODE_F2);
            setPosition(position);
        }

        return null;
    }

    private boolean isCameraActiveOrRebinding(long nowMs) {
        if (!mCameraInUse.isEmpty()) {
            return true;
        }
        final long releasedMs = mLastCameraReleasedMs;
        return releasedMs != 0L && nowMs - releasedMs < CAMERA_RELEASE_HYSTERESIS_MS;
    }

    private KeyEvent handleCameraKey(KeyEvent event) {
        final int action = event.getAction();
        if (action == KeyEvent.ACTION_DOWN) {
            if (event.getRepeatCount() == 0) {
                final long nowMs = SystemClock.elapsedRealtime();
                if (isCameraActiveOrRebinding(nowMs)) {
                    mCameraLaunchConsumed = false;
                    return event;
                }
                mCameraLaunchConsumed = true;
                if (nowMs >= mLaunchPendingUntilMs) {
                    mLaunchPendingUntilMs = nowMs + CAMERA_LAUNCH_PENDING_TIMEOUT_MS;
                    launchCamera();
                } else {
                    Log.d(TAG, "camera button launch suppressed while pending");
                }
                return null;
            }
            return mCameraLaunchConsumed ? null : event;
        }
        if (action == KeyEvent.ACTION_UP) {
            if (mCameraLaunchConsumed) {
                mCameraLaunchConsumed = false;
                return null;
            }
            return event;
        }
        return mCameraLaunchConsumed ? null : event;
    }

    private void launchCamera() {
        if (mCameraWakeLock != null) {
            mCameraWakeLock.acquire(CAMERA_LAUNCH_WAKELOCK_MS);
        }
        if (mPowerManager != null) {
            mPowerManager.wakeUp(
                    SystemClock.uptimeMillis(),
                    PowerManager.WAKE_REASON_CAMERA_LAUNCH,
                    "org.mindone.keyhandler:CAMERA_LAUNCH");
        }
        Intent intent = new Intent(ACTION_SCREEN_CAMERA_GESTURE);
        intent.addFlags(Intent.FLAG_RECEIVER_FOREGROUND);
        mContext.sendBroadcastAsUser(
                intent, UserHandle.CURRENT, Manifest.permission.STATUS_BAR_SERVICE);
        Log.i(TAG, "camera button launch broadcast sent");
    }

    private static int otherPosition(int position) {
        return position == CameraFlipContract.POSITION_FRONT
                ? CameraFlipContract.POSITION_BACK
                : CameraFlipContract.POSITION_FRONT;
    }

    private void setPosition(int position) {
        Settings.System.putInt(mContext.getContentResolver(),
                CameraFlipContract.SETTING_CAMERA_FLIPPED, position);

        Intent intent = new Intent(CameraFlipContract.ACTION_CAMERA_FLIPPED);
        intent.putExtra(CameraFlipContract.EXTRA_POSITION, position);
        intent.setFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY | Intent.FLAG_RECEIVER_FOREGROUND);
        mContext.sendBroadcast(intent, CameraFlipContract.PERMISSION_RECEIVE);

        Log.i(TAG, "camera flip position=" + position);
    }

    private void tryInitializeFromKernelBootState() {
        try {
            String value = readFirstLine(new File(HALL_POSITION_PATH));
            if ("1".equals(value)) {
                setPosition(POSITION_FOR_KEYCODE_F2);
            } else if ("0".equals(value)) {
                setPosition(otherPosition(POSITION_FOR_KEYCODE_F2));
            } else {
                Log.d(TAG, "kernel hall position unavailable: " + value);
            }
        } catch (Exception e) {
            Log.d(TAG, "no kernel boot-time hall position available", e);
        }
    }

    private static String readFirstLine(File file) throws Exception {
        try (BufferedReader reader = new BufferedReader(new FileReader(file))) {
            String line = reader.readLine();
            return line != null ? line.trim() : null;
        }
    }
}
