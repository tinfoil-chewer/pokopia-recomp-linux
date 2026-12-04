// SPDX-License-Identifier: GPL-3.0-or-later
package org.pokopia.synthetic;

import android.app.Activity;
import android.graphics.Color;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.widget.TextView;
import android.widget.Button;
import android.widget.ScrollView;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.widget.LinearLayout;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.io.File;

public final class MainActivity extends Activity implements SurfaceHolder.Callback {
    static {
        System.loadLibrary("pokopia_lifted");
    }

    private static native String runProof(String errorContextDirectory);
    private static native void submitHostState(boolean resumed, boolean focused, boolean surface);
    private static native String pollStatus();
    private static native boolean installExitController();
    private static native int requestExit();
    private static volatile MainActivity currentActivity;
    private static void finishForNativeExit() {
        MainActivity activity = currentActivity;
        if (activity != null) activity.runOnUiThread(activity::finishAndRemoveTask);
    }
    private static boolean started;
    private static volatile String startupFailure;
    private static final ExecutorService controls = Executors.newSingleThreadExecutor(
        task -> new Thread(task, "PokopiaControl"));
    private boolean resumed, focused, surfaceAvailable;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private TextView output;
    private int ticks;
    private final Runnable refresh = new Runnable() {
        @Override public void run() {
            output.setText((startupFailure == null ? pollStatus() : startupFailure) +
                "\n\nUI heartbeat: " + ++ticks +
                "\nUse Home after READY; return to this Activity after PAUSED.");
            ui.postDelayed(this, 250);
        }
    };

    private void submit() {
        final boolean r = resumed, f = focused, s = surfaceAvailable;
        controls.execute(() -> {
            submitHostState(r, f, s);
            Log.i("PokopiaSynthetic", "HOST_STATE resumed=" + r +
                " focused=" + f + " surface=" + s);
        });
    }

    @Override public void onResume() {
        super.onResume();
        resumed = true;
        focused = hasWindowFocus();
        submit();
    }
    @Override public void onPause() {
        resumed = false;
        submit();
        super.onPause();
    }
    @Override public void onStop() {
        resumed = false;
        submit();
        super.onStop();
    }
    @Override public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        focused = hasFocus;
        submit();
    }
    @Override public void surfaceCreated(SurfaceHolder holder) {
        surfaceAvailable = true;
        submit();
    }
    @Override public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        surfaceAvailable = holder.getSurface().isValid();
        submit();
    }
    @Override public void surfaceDestroyed(SurfaceHolder holder) {
        surfaceAvailable = false;
        submit();
    }
    @Override public void onDestroy() {
        if (currentActivity == this) currentActivity = null;
        ui.removeCallbacks(refresh);
        super.onDestroy();
    }

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        currentActivity = this;
        if (!installExitController())
            throw new IllegalStateException("Own-process exit controller unavailable");
        if (getActionBar() != null) getActionBar().hide();
        output = new TextView(this);
        output.setTextColor(Color.BLACK);
        output.setBackgroundColor(Color.WHITE);
        output.setTextSize(18);
        if (Build.VERSION.SDK_INT >= 29) output.setForceDarkAllowed(false);
        output.setPadding(24, 48, 24, 24);
        output.setText("Running synthetic NSO bootstrap on an app-owned background thread...");
        ScrollView scroll = new ScrollView(this);
        scroll.setBackgroundColor(Color.WHITE);
        if (Build.VERSION.SDK_INT >= 29) scroll.setForceDarkAllowed(false);
        scroll.setOnApplyWindowInsetsListener((view, insets) -> {
            if (Build.VERSION.SDK_INT >= 30) {
                android.graphics.Insets bars = insets.getInsets(
                    WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
                view.setPadding(bars.left, bars.top, bars.right, bars.bottom);
            } else {
                view.setPadding(insets.getSystemWindowInsetLeft(), insets.getSystemWindowInsetTop(),
                    insets.getSystemWindowInsetRight(), insets.getSystemWindowInsetBottom());
            }
            return insets;
        });
        scroll.addView(output, new ScrollView.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        LinearLayout layout = new LinearLayout(this);
        layout.setOrientation(LinearLayout.VERTICAL);
        Button quit = new Button(this);
        quit.setText("Quit");
        quit.setOnClickListener(view -> controls.execute(() -> {
            int result = requestExit();
            if (result != 0) Log.e("PokopiaSynthetic", "Exit request failed: " + result);
        }));
        layout.addView(quit);
        SurfaceView surface = new SurfaceView(this);
        surface.getHolder().addCallback(this);
        layout.addView(surface, new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, 32));
        layout.addView(scroll, new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, 0, 1));
        setContentView(layout, new ViewGroup.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        scroll.requestApplyInsets();
        ui.post(refresh);
        if (!started) {
            started = true;
            submit();
            new Thread(() -> {
                try {
                    // Await only on the bootstrap worker, never on a lifecycle callback.
                    controls.submit(() -> {}).get(5, TimeUnit.SECONDS);
                } catch (Exception failure) {
                    startupFailure = "FAIL: initial lifecycle publication: " + failure;
                    Log.e("PokopiaSynthetic", startupFailure);
                    return;
                }
                Log.i("PokopiaSynthetic", "Starting native proof off the UI thread");
                String report = runProof(new File(getFilesDir(), "error-context").getAbsolutePath());
                if (report.startsWith("PASS:")) {
                    Log.i("PokopiaSynthetic", report);
                } else {
                    Log.e("PokopiaSynthetic", report);
                }
            }, "PokopiaGuestMain").start();
        }
    }
}
