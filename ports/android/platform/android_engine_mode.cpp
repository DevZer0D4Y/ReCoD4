// Which engine the activity loads next time (ports/ios/platform/apple_engine_mode.h).
//
// As on iOS, singleplayer and multiplayer are separate native libraries (their
// struct layouts differ), so switching is a restart: the running engine owns
// the GL context, the audio device and its hunk. The choice is a small file in
// the game data directory, which the Java launcher reads before choosing which
// library to load (ports/android/app: EngineMode.java). Fresh installs start in
// multiplayer, like the iOS app.

#include "apple_engine_mode.h"
#include "android_jni.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

namespace {
std::mutex g_modeLock;
char g_mode[4] = "";

std::string ModeFilePath()
{
    const char *root = getenv("KISAK_INSTALL_PATH");
    return std::string(root && *root ? root : ".") + "/engine_mode.txt";
}
} // namespace

extern "C" void KisakApple_SetEngineMode(const char *mode)
{
    if (!mode || (strcmp(mode, "sp") != 0 && strcmp(mode, "mp") != 0))
        return;
    std::lock_guard<std::mutex> guard(g_modeLock);
    strcpy(g_mode, mode);
    const std::string path = ModeFilePath();
    const std::string temporary = path + ".tmp";
    if (FILE *file = fopen(temporary.c_str(), "w"))
    {
        fputs(mode, file);
        fclose(file);
        rename(temporary.c_str(), path.c_str());
    }
}

extern "C" const char *KisakApple_GetEngineMode()
{
    std::lock_guard<std::mutex> guard(g_modeLock);
    if (!g_mode[0])
    {
        strcpy(g_mode, "mp");
        if (FILE *file = fopen(ModeFilePath().c_str(), "r"))
        {
            char text[8] = {};
            if (fgets(text, sizeof(text), file) && strncmp(text, "sp", 2) == 0)
                strcpy(g_mode, "sp");
            fclose(file);
        }
    }
    return g_mode;
}

extern "C" void KisakApple_PromptEngineRestart(const char *mode)
{
    const char *target = mode && strcmp(mode, "sp") == 0 ? "sp" : "mp";
    if (!kisak::android::CallVoidStatic("onEngineSwitchRequested", "(Ljava/lang/String;)V", target))
        fprintf(stderr, "Engine mode %s selected; restart the app to switch.\n", target);
}
