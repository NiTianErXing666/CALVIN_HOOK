package com.qtrace.demo;

public final class Detect {
    private Detect() {}

    // Environment check implemented in libdetect.so.
    public static native String nativeCheckEnv();
}
