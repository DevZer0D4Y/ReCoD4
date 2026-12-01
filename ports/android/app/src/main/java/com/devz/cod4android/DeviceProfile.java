package com.devz.cod4android;

import android.app.ActivityManager;
import android.content.Context;
import android.opengl.EGL14;
import android.opengl.EGLConfig;
import android.opengl.EGLContext;
import android.opengl.EGLDisplay;
import android.opengl.EGLSurface;
import android.opengl.GLES20;

import java.util.Locale;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * What the device can afford, measured once before the engine starts: the GPU
 * (from a throwaway OpenGL ES context), whether it decodes DXT textures in
 * hardware, and how much memory the device has. Older and budget GPUs get a
 * lower default render resolution; devices with little memory get reduced
 * texture detail. android_settings.txt overrides both.
 */
final class DeviceProfile {
    final String renderer;
    final boolean s3tc;
    final boolean fastGpu;
    final long totalMemoryBytes;

    private DeviceProfile(String renderer, boolean s3tc, long totalMemoryBytes) {
        this.renderer = renderer;
        this.s3tc = s3tc;
        this.fastGpu = isFastGpu(renderer);
        this.totalMemoryBytes = totalMemoryBytes;
    }

    /** Shortest render dimension used when render_scale is not set. */
    int defaultRenderShortSide() {
        // Flagship-class GPUs render at native resolution, like the iOS app. Older and
        // budget GPUs (Adreno 3xx-63x, most Mali, PowerVR Rogue) are capped at 720p;
        // on a 720p panel such as most retro handhelds that changes nothing.
        return fastGpu ? Integer.MAX_VALUE : 720;
    }

    boolean lowMemory() {
        return totalMemoryBytes > 0 && totalMemoryBytes < 4500L * 1024 * 1024;
    }

    static DeviceProfile probe(Context context) {
        long totalMemory = 0;
        ActivityManager activities = (ActivityManager) context.getSystemService(Context.ACTIVITY_SERVICE);
        if (activities != null) {
            ActivityManager.MemoryInfo info = new ActivityManager.MemoryInfo();
            activities.getMemoryInfo(info);
            totalMemory = info.totalMem;
        }
        String renderer = "";
        String extensions = "";
        EGLDisplay display = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY);
        if (display != EGL14.EGL_NO_DISPLAY && EGL14.eglInitialize(display, new int[1], 0, new int[1], 0)) {
            int[] attributes = {EGL14.EGL_RENDERABLE_TYPE, 0x0040 /* EGL_OPENGL_ES3_BIT_KHR */, EGL14.EGL_SURFACE_TYPE,
                    EGL14.EGL_PBUFFER_BIT, EGL14.EGL_NONE};
            EGLConfig[] configs = new EGLConfig[1];
            int[] count = new int[1];
            if (EGL14.eglChooseConfig(display, attributes, 0, configs, 0, 1, count, 0) && count[0] > 0) {
                EGLContext context3 = EGL14.eglCreateContext(display, configs[0], EGL14.EGL_NO_CONTEXT,
                        new int[] {EGL14.EGL_CONTEXT_CLIENT_VERSION, 3, EGL14.EGL_NONE}, 0);
                EGLSurface surface = EGL14.eglCreatePbufferSurface(display, configs[0],
                        new int[] {EGL14.EGL_WIDTH, 1, EGL14.EGL_HEIGHT, 1, EGL14.EGL_NONE}, 0);
                if (context3 != EGL14.EGL_NO_CONTEXT && surface != EGL14.EGL_NO_SURFACE
                        && EGL14.eglMakeCurrent(display, surface, surface, context3)) {
                    String value = GLES20.glGetString(GLES20.GL_RENDERER);
                    renderer = value != null ? value : "";
                    value = GLES20.glGetString(GLES20.GL_EXTENSIONS);
                    extensions = value != null ? value : "";
                    EGL14.eglMakeCurrent(display, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT);
                }
                if (surface != EGL14.EGL_NO_SURFACE)
                    EGL14.eglDestroySurface(display, surface);
                if (context3 != EGL14.EGL_NO_CONTEXT)
                    EGL14.eglDestroyContext(display, context3);
            }
            EGL14.eglTerminate(display);
        }
        boolean s3tc = extensions.contains("GL_EXT_texture_compression_s3tc") || extensions.contains("GL_NV_texture_compression_s3tc");
        return new DeviceProfile(renderer, s3tc, totalMemory);
    }

    private static int number(Pattern pattern, String text) {
        Matcher matcher = pattern.matcher(text);
        return matcher.find() ? Integer.parseInt(matcher.group(1)) : -1;
    }

    private static final Pattern ADRENO = Pattern.compile("adreno[^0-9]*([0-9]{3})");
    private static final Pattern MALI_G = Pattern.compile("mali-g([0-9]{2,3})");

    static boolean isFastGpu(String renderer) {
        String r = renderer.toLowerCase(Locale.ROOT);
        if (r.isEmpty())
            return true; // unknown: keep native resolution
        int adreno = number(ADRENO, r);
        if (adreno > 0)
            return adreno >= 640;
        if (r.contains("immortalis") || r.contains("xclipse"))
            return true;
        int mali = number(MALI_G, r);
        if (mali > 0) {
            // Valhall/5th-gen flagships: G77, G78, G610+, G710+, G720, G925...
            return mali == 77 || mali == 78 || mali >= 610;
        }
        if (r.contains("mali") || r.contains("powervr") || r.contains("vivante") || r.contains("tegra 3"))
            return false;
        return true;
    }
}
