// Host test for the Switch cinematic player (ports/switch/platform/switch_video.cpp),
// which uses only FFmpeg and OpenAL and so also builds on Linux:
//
//   ffmpeg -f lavfi -i testsrc=size=640x360:rate=30 -f lavfi -i sine=frequency=440:sample_rate=48000 \
//       -t 3 -c:v libx264 -pix_fmt yuv420p -c:a aac -shortest /tmp/clip.mp4
//   g++ -std=c++20 -fsanitize=address,undefined -g -O1 -Iports/ios/engine -Iports/switch/platform \
//       ports/switch/tests/VideoPlayerHostTest.cpp ports/switch/platform/switch_video.cpp \
//       $(pkg-config --cflags --libs libavformat libavcodec libswscale libswresample libavutil) -lopenal -o /tmp/videotest
//   ALSOFT_DRIVERS=null /tmp/videotest /tmp/clip.mp4

#include "video_player_apple.h"
#include "switch_platform.h"

#include <AL/al.h>
#include <AL/alc.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace {
int g_failures = 0;

void Check(bool condition, const char *what)
{
    std::printf("%s %s\n", condition ? "ok  " : "FAIL", what);
    if (!condition)
        ++g_failures;
}

double Seconds(std::chrono::steady_clock::time_point since)
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - since).count();
}

struct Run
{
    int frames = 0;
    double endedAt = -1.0;
    bool sizesOk = true;
    bool clockMonotonic = true;
    uint32_t timeDuringPause[2] = {};
};

// Plays the clip, polling like the engine does (once per ~10 ms frame).
Run Play(const char *path, bool pauseInMiddle)
{
    Run run;
    KisakVideoPlayer *player = KisakVideo_Open(path, 0.5f);
    if (!player)
        return run;
    const auto start = std::chrono::steady_clock::now();
    uint32_t lastTime = 0;
    bool paused = false, resumed = false;
    while (Seconds(start) < 10.0)
    {
        KisakVideoFrame frame{};
        if (KisakVideo_NextFrame(player, &frame))
        {
            ++run.frames;
            run.sizesOk = run.sizesOk && frame.widths[0] == 640 && frame.heights[0] == 360 && frame.widths[1] == 320 &&
                          frame.heights[2] == 180 && frame.planes[0] && frame.planes[1] && frame.planes[2] &&
                          frame.strides[0] >= 640;
        }
        const uint32_t now = KisakVideo_TimeMsec(player);
        run.clockMonotonic = run.clockMonotonic && now >= lastTime;
        lastTime = now;
        if (pauseInMiddle && !paused && Seconds(start) > 1.0)
        {
            KisakVideo_SetPaused(player, 1);
            paused = true;
            run.timeDuringPause[0] = KisakVideo_TimeMsec(player);
        }
        if (pauseInMiddle && paused && !resumed && Seconds(start) > 2.0)
        {
            run.timeDuringPause[1] = KisakVideo_TimeMsec(player);
            KisakVideo_SetPaused(player, 0);
            resumed = true;
        }
        if (KisakVideo_AtEnd(player))
        {
            run.endedAt = Seconds(start);
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    KisakVideo_Close(player);
    return run;
}
} // namespace

int main(int argc, char **argv)
{
    if (argc < 2)
    {
        std::fprintf(stderr, "usage: %s clip.mp4 (3 s, 640x360, 30 fps, with audio)\n", argv[0]);
        return 2;
    }
    ALCdevice *device = alcOpenDevice(nullptr);
    ALCcontext *context = device ? alcCreateContext(device, nullptr) : nullptr;
    if (context)
        alcMakeContextCurrent(context);
    Check(context != nullptr, "OpenAL context (soundtrack path)");

    Check(KisakVideo_Open("/nonexistent/clip.mp4", 1.0f) == nullptr, "missing file returns null");

    const Run normal = Play(argv[1], false);
    std::printf("     %d frames, ended after %.2f s\n", normal.frames, normal.endedAt);
    Check(normal.frames >= 80 && normal.frames <= 91, "about 90 frames shown for 3 s at 30 fps");
    Check(normal.sizesOk, "plane sizes and pointers");
    Check(normal.clockMonotonic, "playback clock never goes backwards");
    Check(normal.endedAt >= 2.9 && normal.endedAt <= 4.5, "ends after the clip's 3 s (with the soundtrack)");

    const Run paused = Play(argv[1], true);
    std::printf("     %d frames, ended after %.2f s, clock %u -> %u ms across the pause\n", paused.frames, paused.endedAt,
                paused.timeDuringPause[0], paused.timeDuringPause[1]);
    Check(paused.timeDuringPause[1] - paused.timeDuringPause[0] < 50, "clock stops while paused");
    Check(paused.endedAt >= 3.9 && paused.endedAt <= 5.5, "a 1 s pause delays the end by about 1 s");
    Check(paused.frames >= 80, "no frames lost across the pause");

    // Closing mid-playback, and stopping decoders for exit, must not hang or leak.
    KisakVideoPlayer *player = KisakVideo_Open(argv[1], 1.0f);
    Check(player != nullptr, "reopen");
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    KisakSwitch_StopVideos();
    KisakVideoFrame frame{};
    KisakVideo_NextFrame(player, &frame);
    KisakVideo_Close(player);
    Check(true, "stop for exit, then close");

    if (context)
    {
        alcMakeContextCurrent(nullptr);
        alcDestroyContext(context);
    }
    if (device)
        alcCloseDevice(device);
    std::printf("%s\n", g_failures ? "FAILED" : "all passed");
    return g_failures ? 1 : 0;
}
