// JNI self-test for qtrace: load the native library (its JNI_OnLoad starts the
// tracer), then call the native methods that are being traced.
public class JniTest {
    static {
        System.load("/data/local/tmp/libjniprobe.so");
    }

    static native int nativeProbe(String name, int value);
    static native String nativeName();

    public static void main(String[] args) {
        int r = nativeProbe("hello jni", 41);
        System.out.println("nativeProbe returned " + r);
        String s = nativeName();
        System.out.println("nativeName returned " + s);
    }
}
