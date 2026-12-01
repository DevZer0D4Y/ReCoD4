// Cinematic playback for Android (ports/ios/engine/video_player_apple.h).
//
// Mirrors the AVFoundation design: a platform media player (android.media.MediaPlayer,
// driven through NativeBridge) decodes the converted video/*.mp4, plays the soundtrack
// through the system mixer and keeps audio and video in sync, while the frames land in
// a native AImageReader the engine pulls planar YUV 4:2:0 from. The engine's OpenAL
// mixer never sees movie audio, matching Bink through Miles on PC.
//
// The Linux host runner has no media framework: movies report "not found" there and
// the engine skips them, as it does on any platform without converted movies.

#include "video_player_apple.h"
#include "android_jni.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#if defined(__ANDROID__)
#include <android/log.h>
#include <android/native_window_jni.h>
#include <media/NdkImage.h>
#include <media/NdkImageReader.h>
#include <media/NdkMediaExtractor.h>
#include <media/NdkMediaFormat.h>
#include <fcntl.h>
#include <sys/stat.h>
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

bool VideoSize(const char *path, int &width, int &height, double &duration)
{
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    struct stat info{};
    fstat(fd, &info);
    AMediaExtractor *extractor = AMediaExtractor_new();
    bool found = false;
    if (AMediaExtractor_setDataSourceFd(extractor, fd, 0, info.st_size) == AMEDIA_OK)
    {
        const size_t tracks = AMediaExtractor_getTrackCount(extractor);
        for (size_t i = 0; i < tracks && !found; ++i)
        {
            AMediaFormat *format = AMediaExtractor_getTrackFormat(extractor, i);
            const char *mime = nullptr;
            int32_t w = 0, h = 0;
            int64_t durationUs = 0;
            if (AMediaFormat_getString(format, AMEDIAFORMAT_KEY_MIME, &mime) && mime && strncmp(mime, "video/", 6) == 0
                && AMediaFormat_getInt32(format, AMEDIAFORMAT_KEY_WIDTH, &w) && AMediaFormat_getInt32(format, AMEDIAFORMAT_KEY_HEIGHT, &h) && w > 0
                && h > 0)
            {
                width = w;
                height = h;
                duration = AMediaFormat_getInt64(format, AMEDIAFORMAT_KEY_DURATION, &durationUs) ? durationUs / 1e6 : -1.0;
                found = true;
            }
            AMediaFormat_delete(format);
        }
    }
    AMediaExtractor_delete(extractor);
    close(fd);
    return found;
}
} // namespace

struct KisakVideoPlayer
{
    int id = 0;                 // NativeBridge media player handle
    AImageReader *reader = nullptr;
    AImage *image = nullptr;    // current frame, kept until the next one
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
    int width = 0, height = 0;
    double duration = -1.0;
    if (!VideoSize(path, width, height, duration))
    {
        __android_log_print(ANDROID_LOG_WARN, "COD4Android", "Video: %s has no readable video track", path);
        return nullptr;
    }
    JNIEnv *env = kisak::android::Env();
    if (!env || !kisak::android::Bridge())
        return nullptr;
    auto *player = new KisakVideoPlayer();
    player->duration = duration;
    if (AImageReader_new(width, height, AIMAGE_FORMAT_YUV_420_888, 4, &player->reader) != AMEDIA_OK)
    {
        delete player;
        return nullptr;
    }
    ANativeWindow *window = nullptr;
    AImageReader_getWindow(player->reader, &window);
    jobject surface = window ? ANativeWindow_toSurface(env, window) : nullptr;
    jmethodID open = Method(env, "videoOpen", "(Ljava/lang/String;Landroid/view/Surface;F)I");
    if (surface && open)
    {
        jstring file = env->NewStringUTF(path);
        player->id = env->CallStaticIntMethod(kisak::android::Bridge(), open, file, surface, volume);
        env->DeleteLocalRef(file);
        if (kisak::android::CheckException(env, "videoOpen"))
            player->id = 0;
    }
    if (surface)
        env->DeleteLocalRef(surface);
    if (player->id <= 0)
    {
        AImageReader_delete(player->reader);
        delete player;
        return nullptr;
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
    if (player->image)
        AImage_delete(player->image);
    AImageReader_delete(player->reader);
    delete player;
}

extern "C" int KisakVideo_NextFrame(KisakVideoPlayer *player, KisakVideoFrame *frame)
{
    if (!player || !frame)
        return 0;
    AImage *image = nullptr;
    if (AImageReader_acquireLatestImage(player->reader, &image) != AMEDIA_OK || !image)
        return 0;
    if (player->image)
        AImage_delete(player->image);
    player->image = image;
    player->started = true;
    player->lastFrameTime = Now();

    AImageCropRect crop{};
    int32_t width = 0, height = 0;
    AImage_getWidth(image, &width);
    AImage_getHeight(image, &height);
    if (AImage_getCropRect(image, &crop) != AMEDIA_OK || crop.right <= crop.left || crop.bottom <= crop.top)
        crop = {0, 0, width, height};
    const int lumaWidth = crop.right - crop.left, lumaHeight = crop.bottom - crop.top;
    const int chromaWidth = (lumaWidth + 1) / 2, chromaHeight = (lumaHeight + 1) / 2;

    for (int plane = 0; plane < 3; ++plane)
    {
        uint8_t *data = nullptr;
        int length = 0, rowStride = 0, pixelStride = 1;
        if (AImage_getPlaneData(image, plane, &data, &length) != AMEDIA_OK || !data)
            return 0;
        AImage_getPlaneRowStride(image, plane, &rowStride);
        AImage_getPlanePixelStride(image, plane, &pixelStride);
        const int cropX = plane == 0 ? crop.left : crop.left / 2;
        const int cropY = plane == 0 ? crop.top : crop.top / 2;
        const int planeWidth = plane == 0 ? lumaWidth : chromaWidth;
        const int planeHeight = plane == 0 ? lumaHeight : chromaHeight;
        const uint8_t *origin = data + static_cast<size_t>(cropY) * rowStride + static_cast<size_t>(cropX) * pixelStride;
        if (pixelStride == 1)
        {
            frame->planes[plane] = origin;
            frame->strides[plane] = static_cast<size_t>(rowStride);
        }
        else
        {
            // Semi-planar decoder output (NV12/NV21): gather every other byte.
            std::vector<uint8_t> &packed = player->chroma[plane - 1 >= 0 ? plane - 1 : 0];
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
