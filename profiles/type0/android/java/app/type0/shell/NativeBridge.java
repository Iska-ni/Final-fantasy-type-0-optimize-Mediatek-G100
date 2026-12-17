package app.type0.shell;

import android.view.Surface;

/** JNI bridge to libtype0shell.so. Every call is safe when the library failed to load. */
final class NativeBridge {
    static boolean loaded;
    static String loadError = "";

    static {
        try {
            System.loadLibrary("type0shell");
            loaded = true;
        } catch (Throwable t) {
            loadError = t.toString();
        }
    }

    private NativeBridge() { }

    private static native void nativeInit(String crashPath, String sessionId);
    private static native void nativeSurfaceCreated(Surface s);
    private static native void nativeSurfaceDestroyed();
    private static native int nativeState();
    private static native long nativeFrames();
    private static native String nativeStage();
    private static native String nativeLastError();
    private static native String nativeDeviceReport();
    private static native String nativeDrainLog();
    private static native void nativeCrashNow();

    static void init(String crashPath, String sessionId) { if (loaded) nativeInit(crashPath, sessionId); }
    static void surfaceCreated(Surface s) { if (loaded) nativeSurfaceCreated(s); }
    static void surfaceDestroyed() { if (loaded) nativeSurfaceDestroyed(); }
    static int state() { return loaded ? nativeState() : 0; }
    static long frames() { return loaded ? nativeFrames() : 0; }
    static String stage() { return loaded ? nativeStage() : "(native library not loaded)"; }
    static String lastError() { return loaded ? nativeLastError() : "native library not loaded: " + loadError; }
    static String deviceReport() { return loaded ? nativeDeviceReport() : ""; }
    static String drainLog() { return loaded ? nativeDrainLog() : ""; }
    static void crashNow() { if (loaded) nativeCrashNow(); }
}
