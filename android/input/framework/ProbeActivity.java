// SPDX-License-Identifier: GPL-3.0-or-later
package org.pokopia.inputproof;

import android.app.Activity;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.InputDevice;
import android.widget.TextView;
import java.util.Arrays;
import org.pokopia.input.GamepadBridge;

/** Asset-free observer: all input goes through the unmodified production bridge and HID service. */
public final class ProbeActivity extends Activity {
    static { System.loadLibrary("pokopia_input_framework"); }
    private GamepadBridge bridge;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private int keys, motions;
    private String previous = "";
    private TextView text;
    private final Runnable observe = new Runnable() {
        @Override public void run() {
            int devices = 0;
            for (int id : InputDevice.getDeviceIds()) {
                InputDevice device = InputDevice.getDevice(id);
                if (device != null && device.getName().startsWith("Pokopia owned fixture")) ++devices;
            }
            String state = Arrays.toString(nativeSnapshot()) + " keys=" + keys
                + " motions=" + motions + " devices=" + devices;
            if (!state.equals(previous)) {
                Log.i("PokopiaInputProof", state);
                text.setText(state);
                previous = state;
            }
            handler.postDelayed(this, 50);
        }
    };
    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        text = new TextView(this);
        setContentView(text);
        bridge = new GamepadBridge(this);
        nativeStart();
        handler.post(observe);
    }
    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        if (bridge != null && bridge.dispatchKeyEvent(event)) { ++keys; return true; }
        return super.dispatchKeyEvent(event);
    }
    @Override public boolean onGenericMotionEvent(MotionEvent event) {
        if (bridge != null && bridge.onGenericMotionEvent(event)) { ++motions; return true; }
        return super.onGenericMotionEvent(event);
    }
    @Override public void onResume() { super.onResume(); if (bridge != null) bridge.onResume(); }
    @Override public void onPause() { if (bridge != null) bridge.onPause(); super.onPause(); }
    @Override public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (bridge != null) bridge.onWindowFocusChanged(focused);
    }
    @Override public void onDestroy() {
        handler.removeCallbacks(observe);
        if (bridge != null) bridge.close();
        nativeStop();
        Log.i("PokopiaInputProof", "STOP: production HID and memory teardown returned");
        super.onDestroy();
    }
    private static native void nativeStart();
    private static native long[] nativeSnapshot();
    private static native void nativeStop();
}
