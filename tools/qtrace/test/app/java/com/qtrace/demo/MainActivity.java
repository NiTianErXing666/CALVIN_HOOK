package com.qtrace.demo;

import android.app.Activity;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.widget.TextView;

// Calls the native environment check once per second, so the tracer has a
// steady stream of real JNI invocations to observe.
public class MainActivity extends Activity {
    private final Handler handler = new Handler(Looper.getMainLooper());
    private int ticks;

    private final Runnable tick = new Runnable() {
        @Override
        public void run() {
            String result = Detect.nativeCheckEnv();
            Log.i("qtrace-demo", "check #" + (++ticks) + ": " + result);
            handler.postDelayed(this, 1000);
        }
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        TextView tv = new TextView(this);
        tv.setText("qtrace demo: native environment check every second");
        setContentView(tv);
        System.loadLibrary("detect");
        handler.post(tick);
    }

    @Override
    protected void onDestroy() {
        handler.removeCallbacks(tick);
        super.onDestroy();
    }
}
