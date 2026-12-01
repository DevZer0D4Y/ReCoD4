// Engine switching on the Switch (ports/ios/platform/apple_engine_mode.h).
//
// Single player and multiplayer are separate NROs (cod4sp.nro, cod4mp.nro):
// their struct layouts differ, so they can never share a binary. Choosing the
// other mode in the game menu asks the shell (ports/switch/app/switch_main.cpp)
// to stop this engine and have the homebrew loader start the other NRO.

#include "apple_engine_mode.h"
#include "switch_platform.h"

#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

namespace {
std::mutex g_modeLock;
char g_mode[4] = "";

std::string ModeFilePath()
{
    return std::string(KisakSwitch_DataRoot()) + "/engine_mode.txt";
}
} // namespace

extern "C" void KisakApple_SetEngineMode(const char *mode)
{
    if (!mode || (strcmp(mode, "sp") != 0 && strcmp(mode, "mp") != 0))
        return;
    std::lock_guard<std::mutex> guard(g_modeLock);
    strcpy(g_mode, mode);
    if (FILE *file = fopen(ModeFilePath().c_str(), "w"))
    {
        fputs(mode, file);
        fclose(file);
    }
}

extern "C" const char *KisakApple_GetEngineMode()
{
    std::lock_guard<std::mutex> guard(g_modeLock);
    if (!g_mode[0])
    {
        strcpy(g_mode, "sp");
        if (FILE *file = fopen(ModeFilePath().c_str(), "r"))
        {
            char text[8] = {};
            if (fgets(text, sizeof(text), file) && strncmp(text, "mp", 2) == 0)
                strcpy(g_mode, "mp");
            fclose(file);
        }
    }
    return g_mode;
}

extern "C" void KisakApple_PromptEngineRestart(const char *mode)
{
    KisakSwitch_RequestEngineSwitch(mode && strcmp(mode, "sp") == 0 ? "sp" : "mp");
}
