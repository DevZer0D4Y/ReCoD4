package com.devz.cod4android;

import android.view.Surface;

/**
 * JNI surface of the engine libraries (ports/android/app_native/android_main.cpp)
 * and the Java services the native platform modules call back into
 * (ports/android/platform: downloads, cinematics, engine-mode switching).
 *
 * Exactly one engine library is loaded per process, libkisakcod_sp.so or
 * libkisakcod_mp.so; both implement these natives.
 */
final class NativeBridge {
    private NativeBridge() {}

    // ----- engine -----
    static native boolean nativeIsMultiplayer();
    static native void nativeStart(String dataDir, String cacheDir, String commandLine, Surface surface,
                                   int renderWidth, int renderHeight, float safeHorizontal, float safeVertical);
    static native void nativeSetSurface(Surface surface);
    static native void nativeSetActive(boolean active);
    static native float nativeFps();
    static native void nativeEscape();
    /** Sets an environment variable for the native side before nativeStart. */
    static native void nativeSetEnv(String name, String value);

    // ----- menu cursor and text input -----
    static native void nativeTouch(int phase, float x, float y, float viewWidth, float viewHeight);
    static native void nativeTextInput(String text);
    static native void nativeTextBackspace();
    static native void nativeTextReturn();
    static native boolean nativeTextInputActive();
    /** 0 menus, 1 gameplay, 2 cinematic. */
    static native int nativeTouchContext();

    // ----- touch overlay (shared layout with iOS: ports/ios/input/TouchControls.h) -----
    static native int nativeOverlayCount();
    static native String nativeOverlayLabel(int index);
    static native void nativeOverlayBounds(float x, float y, float width, float height);
    static native int nativeOverlayHit(float x, float y);
    static native void nativeOverlayDown(int id, float x, float y);
    static native void nativeOverlayMove(int id, float x, float y);
    static native void nativeOverlayUp(int id, boolean cancelled);
    static native void nativeOverlayCancelAll();
    static native int nativeOverlayState(float[] out);

    // ----- controller -----
    /** axes: left x/y, right x/y (up positive), left/right trigger; buttons: kisak::controller::Button bits. */
    static native void nativePublish(boolean padConnected, float[] axes, int buttons);

    // ----- called from native code -----

    static int downloadBegin(String localPath, String url) { return Downloads.begin(localPath, url); }
    static int downloadPoll(int id) { return Downloads.poll(id); }
    static void downloadCancel(int id) { Downloads.cancel(id); }
    static long[] downloadProgress(int id) { return Downloads.progress(id); }

    static int videoOpen(String path, float volume) { return Videos.open(path, volume); }
    static java.nio.ByteBuffer[] videoLatestFrame(int id, int[] info) { return Videos.latestFrame(id, info); }
    static int videoDurationMsec(int id) { return Videos.durationMsec(id); }
    static void videoClose(int id) { Videos.close(id); }
    static int videoState(int id) { return Videos.state(id); }
    static int videoPositionMsec(int id) { return Videos.positionMsec(id); }
    static void videoSetPaused(int id, boolean paused) { Videos.setPaused(id, paused); }

    static void onEngineSwitchRequested(String mode) {
        EngineActivity activity = EngineActivity.current();
        if (activity != null)
            activity.runOnUiThread(() -> activity.promptEngineRestart(mode));
    }
}
