// Cinematic playback for Android (ports/ios/engine/video_player_apple.h).
//
// Mirrors the AVFoundation design: a platform media player (android.media.MediaPlayer,
// driven through NativeBridge) decodes the converted video/*.mp4, plays the soundtrack
// through the system mixer and keeps audio and video in sync, while the frames land in
// an ImageReader the engine pulls planar YUV 4:2:0 from (works from Android 7.0). The engine's OpenAL
// mixer never sees movie audio, matching Bink through Miles on PC.
//
// The Linux host runner has no media framework: movies report "not found" there and
// the engine skips them, as it does on any platform without converted movies.

#include "video_player_apple.h"
#include "android_jni.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#if defined(__ANDROID__)
#include <android/log.h>
#include <time.h>
#include <unistd.h>

namespace {
double Now()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

jmethodID Method(JNIEnv *env, const char *name, const char *signature)
{
    jmethodID method = env->GetStaticMethodID(kisak::android::Bridge(), name, signature);
    kisak::android::CheckException(env, name);
    return method;
}
} // namespace

struct KisakVideoPlayer
{
    int id = 0;                     // NativeBridge media player handle
    std::vector<uint8_t> chroma[2]; // de-interleaved Cb/Cr for semi-planar output
    double duration = -1.0;
    double openTime = 0.0;
    double lastFrameTime = 0.0;
    bool started = false;
};

extern "C" KisakVideoPlayer *KisakVideo_Open(const char *path, float volume)
{
    if (!path || !*path || access(path, R_OK) != 0)
        return nullptr;
    JNIEnv *env = kisak::android::Env();
    if (!env || !kisak::android::Bridge())
        return nullptr;
    jmethodID open = Method(env, "videoOpen", "(Ljava/lang/String;F)I");
    if (!open)
        return nullptr;
    jstring file = env->NewStringUTF(path);
    const int id = env->CallStaticIntMethod(kisak::android::Bridge(), open, file, volume);
    env->DeleteLocalRef(file);
    if (kisak::android::CheckException(env, "videoOpen") || id <= 0)
        return nullptr;
    auto *player = new KisakVideoPlayer();
    player->id = id;
    if (jmethodID duration = Method(env, "videoDurationMsec", "(I)I"))
    {
        const int msec = env->CallStaticIntMethod(kisak::android::Bridge(), duration, id);
        if (!kisak::android::CheckException(env, "videoDurationMsec") && msec > 0)
            player->duration = msec / 1000.0;
    }
    player->openTime = player->lastFrameTime = Now();
    return player;
}

extern "C" void KisakVideo_Close(KisakVideoPlayer *player)
{
    if (!player)
        return;
    if (JNIEnv *env = kisak::android::Env())
        if (jmethodID close = Method(env, "videoClose", "(I)V"))
        {
            env->CallStaticVoidMethod(kisak::android::Bridge(), close, player->id);
            kisak::android::CheckException(env, "videoClose");
        }
    delete player;
}

// The planes point into the Java Image, which stays open until the next call
// (or Close) - the same lifetime contract as the iOS player's pixel buffer.
extern "C" int KisakVideo_NextFrame(KisakVideoPlayer *player, KisakVideoFrame *frame)
{
    if (!player || !frame)
        return 0;
    JNIEnv *env = kisak::android::Env();
    jmethodID latest = env ? Method(env, "videoLatestFrame", "(I[I)[Ljava/nio/ByteBuffer;") : nullptr;
    if (!latest)
        return 0;
    jintArray infoArray = env->NewIntArray(12);
    auto buffers = static_cast<jobjectArray>(env->CallStaticObjectMethod(kisak::android::Bridge(), latest, player->id, infoArray));
    if (kisak::android::CheckException(env, "videoLatestFrame") || !buffers)
    {
        env->DeleteLocalRef(infoArray);
        return 0;
    }
    jint info[12] = {};
    env->GetIntArrayRegion(infoArray, 0, 12, info);
    env->DeleteLocalRef(infoArray);
    const uint8_t *base[3] = {};
    for (int plane = 0; plane < 3; ++plane)
    {
        jobject buffer = env->GetObjectArrayElement(buffers, plane);
        base[plane] = buffer ? static_cast<const uint8_t *>(env->GetDirectBufferAddress(buffer)) : nullptr;
        if (buffer)
            env->DeleteLocalRef(buffer);
    }
    env->DeleteLocalRef(buffers);
    if (!base[0] || !base[1] || !base[2])
        return 0;
    player->started = true;
    player->lastFrameTime = Now();

    int cropLeft = info[8], cropTop = info[9], lumaWidth = info[10], lumaHeight = info[11];
    if (lumaWidth <= 0 || lumaHeight <= 0)
    {
        cropLeft = cropTop = 0;
        lumaWidth = info[0];
        lumaHeight = info[1];
    }
    const int chromaWidth = (lumaWidth + 1) / 2, chromaHeight = (lumaHeight + 1) / 2;
    for (int plane = 0; plane < 3; ++plane)
    {
        const int rowStride = info[2 + plane * 2], pixelStride = std::max<int>(info[3 + plane * 2], 1);
        const int cropX = plane == 0 ? cropLeft : cropLeft / 2;
        const int cropY = plane == 0 ? cropTop : cropTop / 2;
        const int planeWidth = plane == 0 ? lumaWidth : chromaWidth;
        const int planeHeight = plane == 0 ? lumaHeight : chromaHeight;
        const uint8_t *origin = base[plane] + static_cast<size_t>(cropY) * rowStride + static_cast<size_t>(cropX) * pixelStride;
        if (pixelStride == 1)
        {
            frame->planes[plane] = origin;
            frame->strides[plane] = static_cast<size_t>(rowStride);
        }
        else
        {
            // Semi-planar decoder output (NV12/NV21): gather every other byte.
            std::vector<uint8_t> &packed = player->chroma[plane == 2 ? 1 : 0];
            packed.resize(static_cast<size_t>(planeWidth) * planeHeight);
            for (int y = 0; y < planeHeight; ++y)
            {
                const uint8_t *row = origin + static_cast<size_t>(y) * rowStride;
                uint8_t *out = packed.data() + static_cast<size_t>(y) * planeWidth;
                for (int x = 0; x < planeWidth; ++x)
                    out[x] = row[static_cast<size_t>(x) * pixelStride];
            }
            frame->planes[plane] = packed.data();
            frame->strides[plane] = static_cast<size_t>(planeWidth);
        }
        frame->widths[plane] = planeWidth;
        frame->heights[plane] = planeHeight;
    }
    return 1;
}

static int VideoState(const KisakVideoPlayer *player)
{
    JNIEnv *env = kisak::android::Env();
    jmethodID state = env ? Method(env, "videoState", "(I)I") : nullptr;
    if (!state)
        return 2;
    const int result = env->CallStaticIntMethod(kisak::android::Bridge(), state, player->id);
    return kisak::android::CheckException(env, "videoState") ? 2 : result;
}

// Errs towards "finished", like the iOS player: a movie that never ends would
// leave a black full-screen quad over the game.
extern "C" int KisakVideo_AtEnd(const KisakVideoPlayer *player)
{
    if (!player)
        return 1;
    const int state = VideoState(player); // 0 playing, 1 completed, 2 error, 3 paused
    if (state == 1 || state == 2)
        return 1;
    const double now = Now();
    const double elapsed = now - player->openTime;
    if (player->duration > 0.0)
    {
        if (elapsed > player->duration + 2.0 && state != 3)
            return 1;
    }
    else if (elapsed > 60.0)
        return 1;
    if (!player->started)
        return elapsed > 5.0 ? 1 : 0;
    if (state == 3)
        return 0;
    return now - player->lastFrameTime > 2.0 ? 1 : 0;
}

extern "C" uint32_t KisakVideo_TimeMsec(const KisakVideoPlayer *player)
{
    if (!player)
        return 0;
    JNIEnv *env = kisak::android::Env();
    jmethodID position = env ? Method(env, "videoPositionMsec", "(I)I") : nullptr;
    if (!position)
        return 0;
    const int msec = env->CallStaticIntMethod(kisak::android::Bridge(), position, player->id);
    return kisak::android::CheckException(env, "videoPositionMsec") || msec < 0 ? 0 : static_cast<uint32_t>(msec);
}

extern "C" void KisakVideo_SetPaused(KisakVideoPlayer *player, int paused)
{
    if (!player)
        return;
    if (JNIEnv *env = kisak::android::Env())
        if (jmethodID pause = Method(env, "videoSetPaused", "(IZ)V"))
        {
            env->CallStaticVoidMethod(kisak::android::Bridge(), pause, player->id, static_cast<jboolean>(paused != 0));
            kisak::android::CheckException(env, "videoSetPaused");
        }
}

#else // Linux host runner: no media framework

struct KisakVideoPlayer
{
};

extern "C" KisakVideoPlayer *KisakVideo_Open(const char *path, float volume)
{
    (void)volume;
    static bool reported = false;
    if (path && !reported)
    {
        reported = true;
        fprintf(stderr, "Video: host runner skips cinematics (%s)\n", path);
    }
    return nullptr;
}
extern "C" void KisakVideo_Close(KisakVideoPlayer *) {}
extern "C" int KisakVideo_NextFrame(KisakVideoPlayer *, KisakVideoFrame *) { return 0; }
extern "C" int KisakVideo_AtEnd(const KisakVideoPlayer *) { return 1; }
extern "C" uint32_t KisakVideo_TimeMsec(const KisakVideoPlayer *) { return 0; }
extern "C" void KisakVideo_SetPaused(KisakVideoPlayer *, int) {}

#endif
