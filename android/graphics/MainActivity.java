// SPDX-License-Identifier: GPL-3.0-or-later
package org.pokopia.graphics;

import android.app.Activity;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;
import java.io.File;

public final class MainActivity extends Activity implements SurfaceHolder.Callback {
    static { System.loadLibrary("pokopia_graphics"); }
    private static native void publishSurface(Surface surface);
    private static native void publishActive(boolean active);
    private static native String pollStatus();
    private static native void configureStorage(String directory);

    private final Handler ui = new Handler(Looper.getMainLooper());
    private LinearLayout layout;
    private SurfaceView surface;
    private TextView output;
    private boolean resumed, focused;
    private final Runnable refresh = new Runnable() {
        @Override public void run() {
            output.setText(pollStatus());
            ui.postDelayed(this, 250);
        }
    };

    private void updateActive() { publishActive(resumed && focused); }
    private void addSurface() {
        surface = new SurfaceView(this);
        surface.getHolder().addCallback(this);
        layout.addView(surface, 0, new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, 0, 1));
    }

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        File storage = new File(getFilesDir(), "asset-free-graphics");
        if (!storage.isDirectory() && !storage.mkdirs())
            throw new IllegalStateException("Cannot create isolated graphics proof storage");
        configureStorage(storage.getAbsolutePath());
        layout = new LinearLayout(this);
        layout.setOrientation(LinearLayout.VERTICAL);
        output = new TextView(this);
        output.setTextSize(15);
        // Status updates must not resize the SurfaceView and trigger another GPU rebuild.
        output.setLines(14);
        output.setPadding(16, 16, 16, 16);
        layout.addView(output);
        Button recreate = new Button(this);
        recreate.setText("Recreate native surface");
        recreate.setOnClickListener(view -> {
            layout.removeView(surface);
            addSurface();
        });
        layout.addView(recreate);
        Button recreateActivity = new Button(this);
        recreateActivity.setText("Recreate Activity");
        recreateActivity.setOnClickListener(view -> recreate());
        layout.addView(recreateActivity);
        addSurface();
        setContentView(layout);
        ui.post(refresh);
    }

    @Override public void onResume() {
        super.onResume();
        resumed = true;
        // A recreated Activity can inherit an already-focused preserved window.
        focused = hasWindowFocus();
        updateActive();
    }
    @Override public void onPause() { resumed = false; updateActive(); super.onPause(); }
    @Override public void onWindowFocusChanged(boolean value) {
        super.onWindowFocusChanged(value);
        focused = value;
        updateActive();
    }
    @Override public void surfaceCreated(SurfaceHolder holder) { publishSurface(holder.getSurface()); }
    @Override public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        publishSurface(holder.getSurface());
    }
    @Override public void surfaceDestroyed(SurfaceHolder holder) { publishSurface(null); }
    @Override public void onDestroy() {
        ui.removeCallbacks(refresh);
        publishActive(false);
        publishSurface(null);
        super.onDestroy();
    }
}
