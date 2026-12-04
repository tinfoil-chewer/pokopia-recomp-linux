// SPDX-License-Identifier: GPL-3.0-or-later
package org.pokopia.saveproof;

import android.app.Activity;
import android.os.Bundle;
import android.util.Log;
import android.widget.TextView;
import java.io.File;
import java.io.IOException;

public final class ProbeActivity extends Activity {
    private static final String TAG = "PokopiaSaveProof";
    static { System.loadLibrary("pokopia_synthetic_save"); }
    private static native String nativeRun(String directory, String stage);

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        TextView output = new TextView(this);
        output.setTextSize(17);
        output.setPadding(24, 48, 24, 24);
        output.setText("Synthetic save storage only.\nNo game save imports or guest save use.\nRunning...");
        setContentView(output);
        String requested = getIntent().getStringExtra("stage");
        final String stage = requested == null ? "seed" : requested;
        final File appFiles = getFilesDir();
        new Thread(() -> {
            try {
                if (!stage.equals("seed") && !stage.equals("uncommitted") && !stage.equals("verify")
                        && !stage.equals("self-test"))
                    throw new IllegalArgumentException("Unknown synthetic proof stage");
                // Resolve Android's framework-owned /data/user/0 alias, not the proof root itself.
                String leaf = stage.equals("self-test") ? "synthetic-save-self-test" : "synthetic-save-proof";
                String directory = new File(appFiles.getCanonicalFile(), leaf).getAbsolutePath();
                String result = nativeRun(directory, stage);
                if (result == null || !result.startsWith("PASS"))
                    throw new IllegalStateException("Native storage proof did not confirm success: " + result);
                String message = "PASS: stage=" + stage + "\n" + result;
                Log.i(TAG, message);
                runOnUiThread(() -> output.setText("Synthetic save proof; not game saves.\n\n" + message));
            } catch (IOException | RuntimeException error) {
                String message = "FAIL: stage=" + stage + ": " + error;
                Log.e(TAG, message, error);
                runOnUiThread(() -> output.setText(message));
            }
        }, "PokopiaSyntheticSave").start();
    }
}
