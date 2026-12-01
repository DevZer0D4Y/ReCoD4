// JNI entry points of the Android engine libraries (libkisakcod_sp.so / libkisakcod_mp.so).
//
// The counterpart of ports/ios/app/engine_app.mm. The Java activity
// (ports/android/app, com.devz.cod4android) owns the window, the touch overlay
// view and gamepad events; this file turns them into the same calls the iOS
// shell makes into the engine: KisakApple_SetRenderWindow, KisakApple_TouchEvent,
// the text-input functions, and KisakApple_ControllerSubmit with a snapshot that
// merges the touch overlay (the shared kisak::touch::State layout) and the pad.
// Exactly one of the two libraries is loaded per process, so both export the
// same JNI symbols.

#include <jni.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>

#include <AL/al.h>
#include <AL/alc.h>
#include <AL/alext.h>

#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#include "controller_input.h"
#include "TouchControls.h"
#include "../gles/gles_platform.h"
#include "../platform/android_jni.h"

// Engine side (ports/ios/engine/apple_sys.cpp, controller_input.cpp)
int KisakApple_RunEngine(const char *commandLine);
void KisakApple_SetRenderWindow(void *view, int width, int height);
void KisakApple_SetDisplaySafeArea(float horizontal, float vertical);
void KisakApple_TouchEvent(int phase, float x, float y);
void KisakApple_TextInput(const char *utf8);
void KisakApple_TextBackspace();
void KisakApple_TextReturn();
int KisakApple_TextInputActive();
void KisakApple_EscapeKey();

#define LOG_TAG "COD4Android"

namespace {

// ---------------------------------------------------------------------------
// Console log: stdout/stderr go to kisakcod.log in the game data folder (as the
// iOS app writes Documents/kisakcod.log) and are mirrored to logcat.

int g_logFile = -1;

void *LogPump(void *argument)
{
    const int readEnd = static_cast<int>(reinterpret_cast<intptr_t>(argument));
    char buffer[2048];
    std::string line;
    for (;;)
    {
        const ssize_t got = read(readEnd, buffer, sizeof(buffer));
        if (got <= 0)
            break;
        if (g_logFile >= 0)
            write(g_logFile, buffer, static_cast<size_t>(got));
        line.append(buffer, static_cast<size_t>(got));
        size_t newline;
        while ((newline = line.find('\n')) != std::string::npos)
        {
            __android_log_write(ANDROID_LOG_INFO, LOG_TAG, line.substr(0, newline).c_str());
            line.erase(0, newline + 1);
        }
        if (line.size() > 4096)
        {
            __android_log_write(ANDROID_LOG_INFO, LOG_TAG, line.c_str());
            line.clear();
        }
    }
    return nullptr;
}

void RedirectConsole(const std::string &root)
{
    const std::string logPath = root + "/kisakcod.log";
    const std::string previous = root + "/kisakcod.previous.log";
    // Keep the prior session, including failures, when the app is reopened.
    if (access(logPath.c_str(), F_OK) == 0)
    {
        remove(previous.c_str());
        rename(logPath.c_str(), previous.c_str());
    }
    g_logFile = open(logPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    int pipeFds[2];
    if (pipe(pipeFds) != 0)
        return;
    dup2(pipeFds[1], STDOUT_FILENO);
    dup2(pipeFds[1], STDERR_FILENO);
    close(pipeFds[1]);
    setvbuf(stdout, nullptr, _IOLBF, 0);
    setvbuf(stderr, nullptr, _IONBF, 0);
    pthread_t thread;
    pthread_create(&thread, nullptr, LogPump, reinterpret_cast<void *>(static_cast<intptr_t>(pipeFds[0])));
    pthread_detach(thread);
}

// ---------------------------------------------------------------------------
// Engine thread and window

std::string g_commandLine;
bool g_started = false;
std::mutex g_windowLock;
ANativeWindow *g_window = nullptr;
int g_renderWidth = 0, g_renderHeight = 0;

void *EngineThread(void *)
{
    KisakApple_RunEngine(g_commandLine.c_str());
    return nullptr;
}

std::string JavaString(JNIEnv *env, jstring text)
{
    if (!text)
        return {};
    const char *chars = env->GetStringUTFChars(text, nullptr);
    std::string result = chars ? chars : "";
    if (chars)
        env->ReleaseStringUTFChars(text, chars);
    return result;
}

void ReplaceWindow(JNIEnv *env, jobject surface)
{
    ANativeWindow *window = surface ? ANativeWindow_fromSurface(env, surface) : nullptr;
    ANativeWindow *old;
    {
        std::lock_guard<std::mutex> guard(g_windowLock);
        old = g_window;
        g_window = window;
        // A device created after this point starts on the current window.
        KisakApple_SetRenderWindow(window, g_renderWidth, g_renderHeight);
    }
    // Returns once the GL thread no longer uses `old`.
    kisak::gles::SetNativeWindow(window);
    if (old)
        ANativeWindow_release(old);
}

void SetAudioPaused(bool paused)
{
    ALCcontext *context = alcGetCurrentContext();
    ALCdevice *device = context ? alcGetContextsDevice(context) : nullptr;
    if (!device || !alcIsExtensionPresent(device, "ALC_SOFT_pause_device"))
        return;
    using PauseFn = void(ALC_APIENTRY *)(ALCdevice *);
    auto fn = reinterpret_cast<PauseFn>(alcGetProcAddress(device, paused ? "alcDevicePauseSOFT" : "alcDeviceResumeSOFT"));
    if (fn)
        fn(device);
}

double Now()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

// ---------------------------------------------------------------------------
// Touch overlay (UI thread only), the Android twin of KISTouchControls.

kisak::touch::State g_overlay;
bool g_overlayAvailable = false;
int g_overlayContext = 0;
bool g_active = true;

void SetOverlayAvailable(bool available, int context)
{
    if (g_overlayAvailable == available && g_overlayContext == context)
        return;
    g_overlayAvailable = available;
    g_overlayContext = context;
    g_overlay.SetContext(available && context != 2, context == 1);
}

} // namespace

// ---------------------------------------------------------------------------
// JNI

#define BRIDGE(name) Java_com_devz_cod4android_NativeBridge_##name

extern "C" JNIEXPORT jint JNI_OnLoad(JavaVM *vm, void *)
{
    JNIEnv *env = nullptr;
    if (vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6) != JNI_OK)
        return JNI_ERR;
    jclass bridge = env->FindClass("com/devz/cod4android/NativeBridge");
    if (!bridge)
        return JNI_ERR;
    kisak::android::InitJni(vm, static_cast<jclass>(env->NewGlobalRef(bridge)));
    return JNI_VERSION_1_6;
}

extern "C" JNIEXPORT jboolean JNICALL BRIDGE(nativeIsMultiplayer)(JNIEnv *, jclass)
{
#ifdef KISAK_MP
    return JNI_TRUE;
#else
    return JNI_FALSE;
#endif
}

extern "C" JNIEXPORT void JNICALL BRIDGE(nativeStart)(JNIEnv *env, jclass, jstring dataDir, jstring cacheDir, jstring commandLine,
                                                     jobject surface, jint renderWidth, jint renderHeight, jfloat safeHorizontal,
                                                     jfloat safeVertical)
{
    if (g_started)
        return;
    g_started = true;
    const std::string root = JavaString(env, dataDir);
    RedirectConsole(root);
    setenv("KISAK_INSTALL_PATH", root.c_str(), 1);
    if (chdir(root.c_str()) != 0)
        fprintf(stderr, "chdir %s failed\n", root.c_str());
    const std::string cache = JavaString(env, cacheDir);
    if (!cache.empty())
        kisak::gles::SetShaderCacheDirectory((cache + "/shaders").c_str());
    g_commandLine = JavaString(env, commandLine);
    g_renderWidth = renderWidth;
    g_renderHeight = renderHeight;
    ReplaceWindow(env, surface);
    KisakApple_SetDisplaySafeArea(safeHorizontal, safeVertical);
    fprintf(stderr, "COD4 Android: %s engine, render %dx%d, data %s\n",
#ifdef KISAK_MP
            "multiplayer",
#else
            "singleplayer",
#endif
            renderWidth, renderHeight, root.c_str());

    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    // The decompiled engine keeps large buffers on its main thread's stack.
    pthread_attr_setstacksize(&attributes, 16 * 1024 * 1024);
    pthread_t thread;
    if (pthread_create(&thread, &attributes, EngineThread, nullptr) == 0)
        pthread_detach(thread);
    else
        fprintf(stderr, "Could not start the engine thread.\n");
    pthread_attr_destroy(&attributes);
}

extern "C" JNIEXPORT void JNICALL BRIDGE(nativeSetSurface)(JNIEnv *env, jclass, jobject surface)
{
    ReplaceWindow(env, surface);
}

extern "C" JNIEXPORT void JNICALL BRIDGE(nativeSetActive)(JNIEnv *, jclass, jboolean active)
{
    g_active = active != JNI_FALSE;
    if (!g_active)
    {
        g_overlay.Cancel();
        SetOverlayAvailable(false, 0);
        KisakApple_ControllerSubmit({});
    }
    if (g_started)
        SetAudioPaused(!g_active);
}

extern "C" JNIEXPORT void JNICALL BRIDGE(nativeTouch)(JNIEnv *, jclass, jint phase, jfloat x, jfloat y, jfloat viewWidth, jfloat viewHeight)
{
    // The engine sees touches as mouse moves in render-target pixels.
    if (viewWidth <= 0 || viewHeight <= 0 || !g_renderWidth || !g_renderHeight)
        return;
    KisakApple_TouchEvent(phase, x * g_renderWidth / viewWidth, y * g_renderHeight / viewHeight);
}

extern "C" JNIEXPORT void JNICALL BRIDGE(nativeTextInput)(JNIEnv *env, jclass, jstring text)
{
    KisakApple_TextInput(JavaString(env, text).c_str());
}

extern "C" JNIEXPORT void JNICALL BRIDGE(nativeTextBackspace)(JNIEnv *, jclass)
{
    KisakApple_TextBackspace();
}

extern "C" JNIEXPORT void JNICALL BRIDGE(nativeTextReturn)(JNIEnv *, jclass)
{
    KisakApple_TextReturn();
}

extern "C" JNIEXPORT jboolean JNICALL BRIDGE(nativeTextInputActive)(JNIEnv *, jclass)
{
    return g_started && KisakApple_TextInputActive() ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jint JNICALL BRIDGE(nativeTouchContext)(JNIEnv *, jclass)
{
    return g_started ? KisakApple_ControllerTouchContext() : 0;
}

// ----- overlay -----

extern "C" JNIEXPORT jint JNICALL BRIDGE(nativeOverlayCount)(JNIEnv *, jclass)
{
    return static_cast<jint>(kisak::touch::count);
}

extern "C" JNIEXPORT jstring JNICALL BRIDGE(nativeOverlayLabel)(JNIEnv *env, jclass, jint index)
{
    if (index < 0 || index >= static_cast<jint>(kisak::touch::count))
        return env->NewStringUTF("");
    return env->NewStringUTF(kisak::touch::controls[index].label);
}

extern "C" JNIEXPORT void JNICALL BRIDGE(nativeOverlayBounds)(JNIEnv *, jclass, jfloat x, jfloat y, jfloat w, jfloat h)
{
    g_overlay.SetBounds({x, y, w, h});
}

extern "C" JNIEXPORT jint JNICALL BRIDGE(nativeOverlayHit)(JNIEnv *, jclass, jfloat x, jfloat y)
{
    return g_overlay.Hit({x, y});
}

extern "C" JNIEXPORT void JNICALL BRIDGE(nativeOverlayDown)(JNIEnv *, jclass, jint id, jfloat x, jfloat y)
{
    g_overlay.Down(static_cast<uintptr_t>(id) + 1, {x, y}, Now());
}

extern "C" JNIEXPORT void JNICALL BRIDGE(nativeOverlayMove)(JNIEnv *, jclass, jint id, jfloat x, jfloat y)
{
    g_overlay.Move(static_cast<uintptr_t>(id) + 1, {x, y});
}

extern "C" JNIEXPORT void JNICALL BRIDGE(nativeOverlayUp)(JNIEnv *, jclass, jint id, jboolean cancelled)
{
    if (cancelled)
        g_overlay.CancelTouch(static_cast<uintptr_t>(id) + 1);
    else
        g_overlay.Up(static_cast<uintptr_t>(id) + 1);
}

extern "C" JNIEXPORT void JNICALL BRIDGE(nativeOverlayCancelAll)(JNIEnv *, jclass)
{
    g_overlay.Cancel();
}

// Fills `out` for drawing: [visible, gameplay, knobX, knobY] then per control
// [x, y, size, pressed, shown]. Returns the number of floats written.
extern "C" JNIEXPORT jint JNICALL BRIDGE(nativeOverlayState)(JNIEnv *env, jclass, jfloatArray out)
{
    const size_t needed = 4 + kisak::touch::count * 5;
    if (!out || env->GetArrayLength(out) < static_cast<jsize>(needed))
        return 0;
    float values[4 + std::size(kisak::touch::controls) * 5];
    const double now = Now();
    const bool visible = g_overlayAvailable && g_overlayContext != 2;
    values[0] = visible ? 1.0f : 0.0f;
    values[1] = g_overlayContext == 1 ? 1.0f : 0.0f;
    const kisak::touch::Point knob = g_overlay.MoveKnob();
    values[2] = knob.x;
    values[3] = knob.y;
    for (size_t i = 0; i < kisak::touch::count; ++i)
    {
        const kisak::touch::Rect frame = g_overlay.Frame(i);
        const auto &control = kisak::touch::controls[i];
        float *v = values + 4 + i * 5;
        v[0] = frame.x;
        v[1] = frame.y;
        v[2] = frame.w;
        v[3] = control.button >= 0 && g_overlay.Pressed(control.button, now) ? 1.0f : 0.0f;
        v[4] = g_overlayContext == 1 || kisak::touch::MenuControl(i) ? 1.0f : 0.0f;
    }
    env->SetFloatArrayRegion(out, 0, static_cast<jsize>(needed), values);
    return static_cast<jint>(needed);
}

// Called every display frame on the UI thread: merges the overlay and the pad
// exactly like -[KISControllerInput publish] on iOS.
extern "C" JNIEXPORT void JNICALL BRIDGE(nativePublish)(JNIEnv *env, jclass, jboolean padConnected, jfloatArray axes, jint buttons)
{
    if (!g_started)
        return;
    using namespace kisak::controller;
    const bool pad = padConnected != JNI_FALSE;
    SetOverlayAvailable(g_active && !pad && !KisakApple_TextInputActive(), KisakApple_ControllerTouchContext());
    Snapshot sample;
    if (g_active && !pad)
        sample = g_overlay.Sample(Now());
    if (g_active && pad)
    {
        float values[6] = {};
        if (axes && env->GetArrayLength(axes) >= 6)
            env->GetFloatArrayRegion(axes, 0, 6, values);
        sample.connected = true;
        sample.leftX = values[0];
        sample.leftY = values[1];
        sample.rightX = values[2];
        sample.rightY = values[3];
        sample.leftTrigger = values[4];
        sample.rightTrigger = values[5];
        sample.buttons = static_cast<uint32_t>(buttons);
    }
    KisakApple_ControllerSubmit(sample);
}

extern "C" JNIEXPORT void JNICALL BRIDGE(nativeSetEnv)(JNIEnv *env, jclass, jstring name, jstring value)
{
    const std::string key = JavaString(env, name);
    if (!key.empty())
        setenv(key.c_str(), JavaString(env, value).c_str(), 1);
}

extern "C" JNIEXPORT void JNICALL BRIDGE(nativeEscape)(JNIEnv *, jclass)
{
    if (g_started)
        KisakApple_EscapeKey();
}

extern "C" JNIEXPORT jfloat JNICALL BRIDGE(nativeFps)(JNIEnv *, jclass)
{
    return static_cast<jfloat>(kisak::gles::GetFrameStats().lastSecondFps);
}
