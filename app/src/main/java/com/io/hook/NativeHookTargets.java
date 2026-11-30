package com.io.hook;

/**
 * Targets of the C++ (dex-free) Java hook self-test. The tests themselves live in
 * native code: app/src/main/cpp/selftest_java_hook.cpp.
 */
public final class NativeHookTargets {

    public static int counter;

    public static int computeValue(int a, int b) {
        return a + b;
    }

    public int instanceValue(int x) {
        return x * 2;
    }

    // Depends on the receiver, unlike instanceValue(): this is what the receiver tests look at.
    public int tagValue(int x) {
        return tag * 100 + x;
    }

    // Native to begin with (implemented in native-lib.cpp): hooking it has to keep this
    // original reachable and leave its native flag alone.
    public static native int nativeSum(int a, int b);

    // The stack as seen from inside that native original, as "class.method:line;...".
    public static String nativeTraceInside() {
        return dump(nativeTrace());
    }

    private static native StackTraceElement[] nativeTrace();

    // Fifteen parameters: more integer and float arguments than there are registers.
    public static long mixed(int a, long b, String c, double d, float f, boolean z, byte y, char ch,
                             short s, int i10, double d11, float f12, Object o13, long j14, int i15) {
        return a + b + c.length() + (int) d + (int) f + (z ? 1 : 0) + y + ch + s + i10 + (int) d11
                + (int) f12 + (o13 == null ? 0 : 1) + j14 + i15;
    }

    public static double fp(double a, float b, double c) {
        return a * 2 + b + c * 3;
    }

    public static String str(String s) {
        return "[" + s + "]";
    }

    public static Object obj(Object o) {
        return o;
    }

    public static boolean boolValue() { return false; }
    public static byte byteValue() { return 1; }
    public static char charValue() { return 'a'; }
    public static short shortValue() { return 2; }
    public static int intValue() { return 3; }
    public static long longValue() { return 4; }
    public static float floatValue() { return 5; }
    public static double doubleValue() { return 6; }

    public static void nothing(int a) {
        counter += a;
    }

    public static int thrower() {
        throw new IllegalStateException("original");
    }

    public static synchronized int synced(int x) {
        return x + 1;
    }

    public static int over(int a) {
        return a;
    }

    public static int over(int a, int b) {
        return a + b;
    }

    public static int callee(int x) {
        return x * 10;
    }

    // Small enough for the JIT to inline callee() once this is hot.
    public static int caller(int x) {
        return callee(x) + callee(x + 1);
    }

    public final int tag;

    public NativeHookTargets(int tag) {
        this.tag = tag;
    }

    // Frames of a trace taken while the method itself runs, as "class.method:line;...".
    public static String traceInside() {
        return dump(new Throwable().getStackTrace());
    }

    public static String dump(StackTraceElement[] trace) {
        StringBuilder out = new StringBuilder();
        for (StackTraceElement element : trace) {
            out.append(element.getClassName()).append('.').append(element.getMethodName())
                    .append(':').append(element.getLineNumber()).append(';');
        }
        return out.toString();
    }

    // "modifiers|toString|native-or-not" of the freshly reflected (II)I method `name`.
    public static String modifiersOf(String name) {
        try {
            java.lang.reflect.Method method = NativeHookTargets.class.getDeclaredMethod(name, int.class, int.class);
            int modifiers = method.getModifiers();
            return modifiers + "|" + method + "|" + (java.lang.reflect.Modifier.isNative(modifiers) ? "native" : "not-native");
        } catch (NoSuchMethodException e) {
            return "missing";
        }
    }
}
