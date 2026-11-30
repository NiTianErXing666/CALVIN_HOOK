package com.io.hook;

import android.os.Bundle;
import android.widget.Button;
import android.widget.ScrollView;
import android.widget.TextView;

import androidx.appcompat.app.AppCompatActivity;

import com.io.hook.databinding.ActivityMainBinding;

/**
 * Runs the two engines' self-tests and prints the reports.
 */
public class MainActivity extends AppCompatActivity {

    private static final String TAG = "HookDemo";

    static {
        System.loadLibrary("hook");
    }

    private ActivityMainBinding binding;
    private TextView tvOutput;
    private ScrollView scrollOutput;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        binding = ActivityMainBinding.inflate(getLayoutInflater());
        setContentView(binding.getRoot());

        tvOutput = binding.tvOutput;
        scrollOutput = binding.scrollOutput;

        binding.btnRunAll.setOnClickListener(v -> run(true, true, true));
        binding.btnRunInline.setOnClickListener(v -> run(true, false, false));
        binding.btnRunJava.setOnClickListener(v -> run(false, true, false));
        binding.btnRunNative.setOnClickListener(v -> run(false, false, true));

        appendOutput("LSPlant: " + (HookBridge.isInitialized() ? "initialized" : "FAILED"));

        // `am start -n com.io.hook/.MainActivity --ez selftest true` runs both suites unattended.
        if (getIntent().getBooleanExtra("selftest", false)) run(true, true, true);
    }

    // The suites block for a moment (thread suspension, hook loops), so they run off the UI thread.
    private void run(boolean inline, boolean javaHook, boolean nativeHook) {
        setButtonsEnabled(false);
        appendOutput(">>> running...");
        new Thread(() -> {
            StringBuilder result = new StringBuilder();
            if (inline) result.append(nativeRunInlineTests()).append("\n\n");
            if (javaHook) result.append(JavaHookTest.run()).append("\n\n");
            if (nativeHook) result.append(nativeRunNativeHookTests()).append("\n\n");
            runOnUiThread(() -> {
                appendOutput(result.toString());
                setButtonsEnabled(true);
            });
        }, "hook-self-test").start();
    }

    private void setButtonsEnabled(boolean enabled) {
        binding.btnRunAll.setEnabled(enabled);
        binding.btnRunInline.setEnabled(enabled);
        binding.btnRunJava.setEnabled(enabled);
        binding.btnRunNative.setEnabled(enabled);
    }

    private void appendOutput(String text) {
        tvOutput.append(text.endsWith("\n") || text.isEmpty() ? text : text + "\n");
        scrollOutput.post(() -> scrollOutput.fullScroll(ScrollView.FOCUS_DOWN));
    }

    private static native String nativeRunInlineTests();

    private static native String nativeRunNativeHookTests();
}
