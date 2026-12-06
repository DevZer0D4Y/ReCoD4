// Linux host runner for the Android port.
//
// Runs the same engine libraries and GLES backend the APK uses, headlessly on
// Mesa's software GLES implementation, so changes can be checked against real
// game data without a device: it starts the engine on its own thread, optionally
// feeds console commands (KISAK_TEST_COMMANDS, handled in apple_sys.cpp), writes
// screenshots of the presented back buffer at given times, and reports frame
// statistics. It is a test tool, not a desktop port: there is no window or input.
//
//   kisakcod_host_sp --data /path/to/cod4 --seconds 120 --shot 60:/tmp/a.ppm \
//       --cmd "+set r_fullscreen 0" [--width 1280 --height 720]

#include "gles_platform.h"
#include "controller_input.h"

#include <pthread.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

int KisakApple_RunEngine(const char *commandLine);
void KisakApple_SetRenderWindow(void *view, int width, int height);
void KisakApple_SetDisplaySafeArea(float horizontal, float vertical);

namespace {
std::string g_commandLine;

void *EngineThread(void *)
{
    KisakApple_RunEngine(g_commandLine.c_str());
    return nullptr;
}

struct Shot
{
    double seconds;
    std::string path;
    bool taken = false;
};
} // namespace

int main(int argc, char **argv)
{
    std::string data = getenv("KISAK_DATA") ? getenv("KISAK_DATA") : ".";
    int width = 1280, height = 720;
    double seconds = 60.0;
    std::vector<Shot> shots;
    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (arg == "--data")
            data = next();
        else if (arg == "--width")
            width = atoi(next().c_str());
        else if (arg == "--height")
            height = atoi(next().c_str());
        else if (arg == "--seconds")
            seconds = atof(next().c_str());
        else if (arg == "--cmd")
            g_commandLine += (g_commandLine.empty() ? "" : " ") + next();
        else if (arg == "--shot")
        {
            const std::string spec = next();
            const size_t colon = spec.find(':');
            if (colon != std::string::npos)
                shots.push_back({atof(spec.substr(0, colon).c_str()), spec.substr(colon + 1)});
        }
        else
        {
            fprintf(stderr, "unknown argument %s\n", arg.c_str());
            return 2;
        }
    }
    if (chdir(data.c_str()) != 0)
    {
        perror("chdir");
        return 1;
    }
    char cwd[4096];
    setenv("KISAK_INSTALL_PATH", getcwd(cwd, sizeof(cwd)) ? cwd : data.c_str(), 1);
    setvbuf(stdout, nullptr, _IOLBF, 0);

    KisakApple_SetRenderWindow(reinterpret_cast<void *>(1), width, height);
    KisakApple_SetDisplaySafeArea(0.0f, 0.0f);
    kisak::gles::SetShaderCacheDirectory((std::string(cwd) + "/shadercache").c_str());

    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, 16 * 1024 * 1024); // as on iOS and Android
    pthread_t thread;
    if (pthread_create(&thread, &attributes, EngineThread, nullptr) != 0)
    {
        fprintf(stderr, "could not start the engine thread\n");
        return 1;
    }
    pthread_attr_destroy(&attributes);

    // KISAK_HOST_PAD=1: report a connected gamepad with nothing pressed, as a
    // handheld with built-in controls does, so controller prompts are drawn.
    // KISAK_HOST_PAD=forward: the same, holding the left stick forward from
    // KISAK_HOST_PAD_AFTER seconds on (to check that the player moves).
    const char *padMode = getenv("KISAK_HOST_PAD");
    const bool pad = padMode && (padMode[0] == '1' || !strcmp(padMode, "forward"));
    const bool padForward = padMode && !strcmp(padMode, "forward");
    const double padForwardAfter = getenv("KISAK_HOST_PAD_AFTER") ? atof(getenv("KISAK_HOST_PAD_AFTER")) : 0.0;
    const auto start = std::chrono::steady_clock::now();
    double lastReport = 0.0;
    for (;;)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
        const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        if (pad)
        {
            kisak::controller::Snapshot sample;
            sample.connected = true;
            if (padForward && now >= padForwardAfter)
                sample.leftY = 1.0f;
            KisakApple_ControllerSubmit(sample);
        }
        for (Shot &shot : shots)
            if (!shot.taken && now >= shot.seconds)
            {
                kisak::gles::RequestScreenshot(shot.path.c_str());
                shot.taken = true;
            }
        if (now - lastReport >= 5.0)
        {
            lastReport = now;
            const auto stats = kisak::gles::GetFrameStats();
            fprintf(stderr, "host: t=%.0fs frames=%llu fps=%.1f draws=%u gl=%.2fms programs=%u\n", now,
                    static_cast<unsigned long long>(stats.frames), stats.lastSecondFps, stats.drawsLastFrame, stats.glBusyMsPerFrame,
                    stats.programsLinked);
        }
        if (now >= seconds)
        {
            fflush(stdout);
            fflush(stderr);
            _exit(0);
        }
    }
}
