// SPDX-License-Identifier: GPL-3.0-or-later
package org.pokopia.input;

import android.content.Context;
import android.hardware.input.InputManager;
import android.os.Handler;
import android.os.Looper;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import java.util.HashSet;
import java.util.Set;

/** Activity-owned bridge. Construct only after loading the native runtime library. */
public final class GamepadBridge implements InputManager.InputDeviceListener, AutoCloseable {
    private final InputManager manager;
    private final Set<Integer> devices = new HashSet<>();
    private boolean resumed, focused, closed;

    public GamepadBridge(Context context) {
        manager = (InputManager) context.getSystemService(Context.INPUT_SERVICE);
        nativeInstall();
        nativeClear();
        manager.registerInputDeviceListener(this, new Handler(Looper.getMainLooper()));
        for (int id : manager.getInputDeviceIds()) onInputDeviceAdded(id);
    }

    private static boolean gamepad(InputDevice device) {
        return device != null && !device.isVirtual()
            && (device.supportsSource(InputDevice.SOURCE_GAMEPAD)
                || device.supportsSource(InputDevice.SOURCE_JOYSTICK));
    }

    @Override public void onInputDeviceAdded(int id) {
        if (!closed && gamepad(manager.getInputDevice(id)) && nativeDevice(id, true))
            devices.add(id);
    }
    @Override public void onInputDeviceRemoved(int id) {
        if (closed) return;
        devices.remove(id);
        nativeDevice(id, false);
    }
    @Override public void onInputDeviceChanged(int id) {
        onInputDeviceRemoved(id);
        onInputDeviceAdded(id);
    }

    public boolean dispatchKeyEvent(KeyEvent event) {
        if (closed || !devices.contains(event.getDeviceId())) return false;
        int action = event.getAction();
        if (action != KeyEvent.ACTION_DOWN && action != KeyEvent.ACTION_UP) return false;
        // A canceled up event still releases the native button.
        return nativeKey(event.getDeviceId(), event.getKeyCode(), action == KeyEvent.ACTION_DOWN);
    }

    private static InputDevice.MotionRange range(InputDevice device, MotionEvent event, int axis) {
        InputDevice.MotionRange result = device.getMotionRange(axis, event.getSource());
        return result != null ? result : device.getMotionRange(axis);
    }
    private static float centered(InputDevice device, MotionEvent event, int axis) {
        InputDevice.MotionRange r = range(device, event, axis);
        if (r == null) return 0;
        float value = event.getAxisValue(axis);
        float flat = Math.max(0, r.getFlat());
        if (!Float.isFinite(value) || Math.abs(value) <= flat) return 0;
        float limit = value < 0 ? -r.getMin() : r.getMax();
        if (limit <= flat) return 0;
        return Math.copySign(Math.min(1, (Math.abs(value) - flat) / (limit - flat)), value);
    }
    private static float trigger(InputDevice device, MotionEvent event, int axis) {
        InputDevice.MotionRange r = range(device, event, axis);
        if (r == null || r.getRange() <= 0) return 0;
        float value = event.getAxisValue(axis);
        if (!Float.isFinite(value)) return 0;
        return Math.max(0, Math.min(1, (value - r.getMin()) / r.getRange()));
    }

    public boolean onGenericMotionEvent(MotionEvent event) {
        if (closed || !devices.contains(event.getDeviceId())
                || !event.isFromSource(InputDevice.SOURCE_JOYSTICK)) return false;
        if (event.getActionMasked() == MotionEvent.ACTION_CANCEL) {
            onInputDeviceChanged(event.getDeviceId());
            return true;
        }
        if (event.getActionMasked() != MotionEvent.ACTION_MOVE) return false;
        InputDevice device = event.getDevice();
        if (device == null) return false;
        int rx = range(device, event, MotionEvent.AXIS_Z) != null ? MotionEvent.AXIS_Z : MotionEvent.AXIS_RX;
        int ry = range(device, event, MotionEvent.AXIS_RZ) != null ? MotionEvent.AXIS_RZ : MotionEvent.AXIS_RY;
        return nativeMotion(event.getDeviceId(),
            centered(device, event, MotionEvent.AXIS_X), centered(device, event, MotionEvent.AXIS_Y),
            centered(device, event, rx), centered(device, event, ry),
            Math.max(trigger(device, event, MotionEvent.AXIS_LTRIGGER), trigger(device, event, MotionEvent.AXIS_BRAKE)),
            Math.max(trigger(device, event, MotionEvent.AXIS_RTRIGGER), trigger(device, event, MotionEvent.AXIS_GAS)),
            centered(device, event, MotionEvent.AXIS_HAT_X), centered(device, event, MotionEvent.AXIS_HAT_Y));
    }

    public void onResume() {
        if (closed) return;
        resumed = true;
        // Reconcile removal while the Activity was paused without replacing surviving slots.
        for (int id : new HashSet<>(devices))
            if (!gamepad(manager.getInputDevice(id))) onInputDeviceRemoved(id);
        for (int id : manager.getInputDeviceIds()) onInputDeviceAdded(id);
        nativeLifecycle(resumed, focused);
    }
    public void onPause() {
        if (closed) return;
        resumed = false;
        nativeLifecycle(false, focused);
    }
    public void onWindowFocusChanged(boolean value) {
        focused = value;
        if (!closed) nativeLifecycle(resumed, focused);
    }
    @Override public void close() {
        if (closed) return;
        closed = true;
        manager.unregisterInputDeviceListener(this);
        devices.clear();
        nativeClear();
    }

    private static native void nativeInstall();
    private static native boolean nativeDevice(int id, boolean connected);
    private static native boolean nativeKey(int id, int code, boolean down);
    private static native boolean nativeMotion(int id, float lx, float ly, float rx, float ry,
                                               float lt, float rt, float hx, float hy);
    private static native void nativeLifecycle(boolean resumed, boolean focused);
    private static native void nativeClear();
}
