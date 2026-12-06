// COD4 for Nintendo Switch: the homebrew entry point (cod4sp.nro / cod4mp.nro).
//
// The counterpart of ports/ios/app/engine_app.mm and the Android activity
// (ports/android/app_native/android_main.cpp). It checks the game data, starts
// the engine on its own thread with the libnx window as the render target,
// and turns Joy-Con / Pro Controller input, the handheld touchscreen and the
// software keyboard into the same calls the iOS and Android shells make.
//
// Exiting needs care on the Switch: an NRO runs inside the homebrew loader's
// process, and returning to the loader while engine threads still exist is
// unsafe (their stacks are mapped from heap memory the next program reuses,
// and Horizon cannot end another thread). So every exit() from another thread
// is handed to this thread (--wrap=exit), which stops the GL thread and shows
// any message (a fatal error, or how to open the other engine), then ends the
// whole process: the software closes and the console returns to the HOME Menu.

#include <switch.h>

#include <AL/al.h>
#include <AL/alc.h>
#include <curl/curl.h>
#include <mbedtls/sha256.h>

#include <dirent.h>
#include <malloc.h>
#include <pthread.h>
#include <sys/iosupport.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "controller_input.h"
#include "gles_platform.h"
#include "switch_platform.h"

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

#ifdef KISAK_MP
#define COD4_ENGINE_NAME "multiplayer"
#else
#define COD4_ENGINE_NAME "single player"
#endif

namespace {

// ---------------------------------------------------------------------------
// Threads: every thread may run on all three application cores, starting
// round-robin, and gets a desktop-sized stack.

Handle g_mainThread = INVALID_HANDLE;
std::atomic<unsigned> g_nextCore{0};

struct ThreadStart
{
    void *(*function)(void *);
    void *argument;
    int core;
};

void *ThreadTrampoline(void *raw)
{
    const ThreadStart start = *static_cast<ThreadStart *>(raw);
    delete static_cast<ThreadStart *>(raw);
    KisakSwitch_SpreadThread(start.core);
    return start.function(start.argument);
}

// ---------------------------------------------------------------------------
// Exit hand-over

std::atomic<bool> g_exitRequested{false};
std::atomic<int> g_exitCode{0};
bool g_engineStarted = false;
std::mutex g_messageLock;
std::string g_fatalMessage; // engine error text, shown after the engine stopped
std::string g_exitNotice;   // shown before leaving (e.g. how to switch engines)

// kisakcod.log. stdout and stderr reach it through a device of their own in
// libnx's device table (see OpenLog), so the console can take them over
// whenever a message has to be shown on screen.
FILE *g_logFile = nullptr;

} // namespace

extern "C" {
int __real_pthread_create(pthread_t *thread, const pthread_attr_t *attributes, void *(*function)(void *), void *argument);
void __real_exit(int code) __attribute__((noreturn));

int __wrap_pthread_create(pthread_t *thread, const pthread_attr_t *attributes, void *(*function)(void *), void *argument)
{
    auto *start = new ThreadStart{function, argument, static_cast<int>(g_nextCore.fetch_add(1) % 3)};
    // libnx's default stack is small; the engine and its libraries expect desktop-sized stacks.
    constexpr size_t kMinimumStack = 1024 * 1024;
    size_t stack = 0;
    if (attributes)
        pthread_attr_getstacksize(attributes, &stack);
    pthread_attr_t local;
    const pthread_attr_t *use = attributes;
    if (stack < kMinimumStack)
    {
        if (attributes)
            local = *attributes;
        else
            pthread_attr_init(&local);
        pthread_attr_setstacksize(&local, kMinimumStack);
        use = &local;
    }
    const int result = __real_pthread_create(thread, use, ThreadTrampoline, start);
    if (result != 0)
        delete start;
    return result;
}

void __wrap_exit(int code)
{
    if (threadGetCurHandle() == g_mainThread || !g_engineStarted)
        __real_exit(code);
    // An engine or worker thread: let the main thread stop everything, and
    // wait here until it ends the process.
    bool expected = false;
    if (g_exitRequested.compare_exchange_strong(expected, true))
        g_exitCode = code;
    for (;;)
        svcSleepThread(1000000000LL);
}

void KisakSwitch_SetFatalMessage(const char *message)
{
    std::lock_guard<std::mutex> guard(g_messageLock);
    g_fatalMessage = message ? message : "";
}

// Single player and multiplayer are separate programs (their engines cannot
// share a binary), and the engine cannot be unloaded safely (see above), so
// the menu's Single Player / Multiplayer choice closes this one with directions.
void KisakSwitch_RequestEngineSwitch(const char *mode)
{
    const bool toSingle = mode && strcmp(mode, "sp") == 0;
    {
        std::lock_guard<std::mutex> guard(g_messageLock);
        g_exitNotice = std::string(toSingle ? "Single player" : "Multiplayer") +
                       " is a separate program. Open the Homebrew Menu again\n(hold R while starting a game) and choose " +
                       (toSingle ? "COD4 Single Player (cod4sp)." : "COD4 Multiplayer (cod4mp).");
    }
    fprintf(stderr, "Engine switch to %s requested\n", toSingle ? "single player" : "multiplayer");
    exit(0);
}

// Logs where a crash happened before Horizon closes the software.
alignas(16) u8 __nx_exception_stack[0x4000];
u64 __nx_exception_stack_size = sizeof(__nx_exception_stack);

void __libnx_exception_handler(ThreadExceptionDump *context)
{
    const uint64_t base = KisakSwitch_ModuleBase();
    fprintf(stderr, "Crash: exception 0x%x, pc nro+0x%llx, lr nro+0x%llx, address 0x%llx\n", context->error_desc,
            static_cast<unsigned long long>(context->pc.x - base), static_cast<unsigned long long>(context->lr.x - base),
            static_cast<unsigned long long>(context->far.x));
    fflush(stderr);
    fflush(stdout);
    if (g_logFile)
        fflush(g_logFile);
}
} // extern "C"

namespace {

// ---------------------------------------------------------------------------
// Console screens (before the engine owns the display, and after it stopped)

bool g_console = false;
devoptab_t g_logDevice;

ssize_t LogWrite(struct _reent *, void *, const char *data, size_t length)
{
    if (g_logFile)
        fwrite(data, 1, length, g_logFile);
    return static_cast<ssize_t>(length);
}

void RouteOutputToLog()
{
    if (!g_logFile)
        return;
    devoptab_list[STD_OUT] = &g_logDevice;
    devoptab_list[STD_ERR] = &g_logDevice;
}

void FlushLog()
{
    fflush(stdout);
    fflush(stderr);
    if (g_logFile)
        fflush(g_logFile);
}

// consoleInit points stdout and stderr at the screen; ConsoleClose gives them back to the log.
void ConsoleOpen()
{
    if (!g_console)
    {
        FlushLog();
        consoleInit(nullptr);
        g_console = true;
    }
}

void ConsoleClose()
{
    if (g_console)
    {
        consoleExit(nullptr);
        g_console = false;
        RouteOutputToLog();
    }
}

// Shows `text` and waits for + (or for the system to close the software).
void MessageScreen(const std::string &title, const std::string &text)
{
    ConsoleOpen();
    printf("\x1b[2J\x1b[1;1H");
    printf("COD4 for Nintendo Switch (%s)\n\n%s\n\n%s\n\nPress + to exit.\n", COD4_ENGINE_NAME, title.c_str(), text.c_str());
    consoleUpdate(nullptr);
    PadState pad;
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);
    while (appletMainLoop())
    {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_Plus)
            break;
        consoleUpdate(nullptr);
        svcSleepThread(16000000);
    }
}

void Status(const char *format, ...)
{
    ConsoleOpen();
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
    consoleUpdate(nullptr);
}

// ---------------------------------------------------------------------------
// Files and settings

std::string g_root;

bool Exists(const std::string &path)
{
    struct stat info;
    return stat(path.c_str(), &info) == 0;
}

struct Settings
{
    int width = 1280, height = 720;
    bool performance = true; // graphics=performance (default) or graphics=quality
    std::string commandLine;
};

// switch_settings.txt in the game folder, one key=value per line:
//   resolution=1280x720     render size (960x540 is faster; 1920x1080 sharper when docked)
//   graphics=performance    lighter effects for the Tegra X1; "quality" leaves them to the game's options
//   commandline=+set cg_drawFPS 1
Settings ReadSettings()
{
    Settings settings;
    FILE *file = fopen((g_root + "/switch_settings.txt").c_str(), "r");
    if (!file)
        return settings;
    char line[1024];
    while (fgets(line, sizeof(line), file))
    {
        std::string text(line);
        while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' '))
            text.pop_back();
        if (text.empty() || text[0] == '#')
            continue;
        const size_t equals = text.find('=');
        if (equals == std::string::npos)
            continue;
        const std::string key = text.substr(0, equals), value = text.substr(equals + 1);
        if (key == "resolution")
        {
            int w = 0, h = 0;
            if (sscanf(value.c_str(), "%dx%d", &w, &h) == 2 && w >= 640 && h >= 360 && w <= 1920 && h <= 1080)
            {
                settings.width = w & ~1;
                settings.height = h & ~1;
            }
        }
        else if (key == "graphics")
            settings.performance = value != "quality";
        else if (key == "commandline")
            settings.commandLine = value;
    }
    fclose(file);
    return settings;
}

// main/kisak_switch.cfg, which the engine runs after the profile's settings
// and after autoconfigure (src/qcommon/common.cpp, com_playerprofile.cpp).
// The effects it turns off cost the Tegra X1 the most: shadow maps, depth of
// field, glow and distortion are extra full-screen or extra-geometry passes.
void WriteGraphicsConfig(const Settings &settings)
{
    const std::string path = g_root + "/main/kisak_switch.cfg";
    if (!settings.performance)
    {
        remove(path.c_str());
        return;
    }
    FILE *file = fopen(path.c_str(), "w");
    if (!file)
        return;
    fputs("// Written by COD4Switch at every start (graphics=performance in switch_settings.txt).\n"
          "// Set graphics=quality there to use the game's own graphics options instead.\n"
          "set sm_enable 0\n"
          "set r_dof_enable 0\n"
          "set r_glow 0\n"
          "set r_distortion 0\n"
          "set r_zFeather 0\n"
          "set r_specular 0\n"
          "set r_detail 0\n"
          "set r_texFilterAnisoMax 2\n"
          "set r_lodScaleRigid 1.5\n"
          "set r_lodScaleSkinned 1.5\n",
          file);
    fclose(file);
}

// Console output goes to kisakcod.log in the game folder (the previous
// session's log is kept as kisakcod.previous.log), flushed once a second.
// stdout and stderr stay unbuffered: each write lands in the log file's
// buffer, and the console, when shown, sees text as soon as it is printed.
void OpenLog()
{
    const std::string log = g_root + "/kisakcod.log", previous = g_root + "/kisakcod.previous.log";
    if (Exists(log))
    {
        remove(previous.c_str());
        rename(log.c_str(), previous.c_str());
    }
    g_logFile = fopen(log.c_str(), "w");
    if (!g_logFile)
        return;
    setvbuf(g_logFile, nullptr, _IOFBF, 32768);
    g_logDevice = devoptab_t{};
    g_logDevice.name = "kisaklog";
    g_logDevice.write_r = LogWrite;
    setvbuf(stdout, nullptr, _IONBF, 0);
    setvbuf(stderr, nullptr, _IONBF, 0);
    if (!g_console)
        RouteOutputToLog();
}

// ---------------------------------------------------------------------------
// CoD4x compatibility patch (multiplayer), as the iOS and Android apps do it:
// only the public patch from a pinned revision, verified by size and SHA-256.

#ifdef KISAK_MP
constexpr size_t kPatchSize = 550611;
constexpr const char *kPatchSha256 = "02a834ca1c1278ec9bd2113f402850454f5c39aa787603dc5132cbb114fda01a";
constexpr const char *kPatchUrl =
    "https://raw.githubusercontent.com/callofduty4x/CoD4x_Client_pub/dbb2eccfd0f6914d580aacae6d6193eb7060891e/assets/cod4x/zone/cod4x_patchv2.ff";

bool PatchValid(const std::vector<uint8_t> &data)
{
    if (data.size() != kPatchSize)
        return false;
    unsigned char digest[32] = {};
    mbedtls_sha256(data.data(), data.size(), digest, 0); // void in mbedTLS 2.x, int in 3.x

    char hex[65];
    for (int i = 0; i < 32; ++i)
        snprintf(hex + i * 2, 3, "%02x", digest[i]);
    return strcmp(hex, kPatchSha256) == 0;
}

std::vector<uint8_t> ReadFile(const std::string &path, size_t limit)
{
    std::vector<uint8_t> data;
    FILE *file = fopen(path.c_str(), "rb");
    if (!file)
        return data;
    fseek(file, 0, SEEK_END);
    const long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    if (size > 0 && static_cast<size_t>(size) <= limit)
    {
        data.resize(static_cast<size_t>(size));
        if (fread(data.data(), 1, data.size(), file) != data.size())
            data.clear();
    }
    fclose(file);
    return data;
}

size_t AppendBody(char *data, size_t size, size_t count, void *user)
{
    auto *body = static_cast<std::vector<uint8_t> *>(user);
    if (body->size() + size * count > kPatchSize * 2)
        return 0;
    body->insert(body->end(), data, data + size * count);
    return size * count;
}

// Returns "" on success, or the message to show.
std::string PrepareClientPatch()
{
    static const char *languages[] = {"english", "french", "german", "italian", "spanish", "british", "russian",
                                      "polish", "korean", "taiwanese", "japanese", "chinese", "czech"};
    std::vector<std::string> paths;
    if (DIR *zone = opendir((g_root + "/zone").c_str()))
    {
        while (dirent *entry = readdir(zone))
        {
            std::string name = entry->d_name;
            std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            for (const char *language : languages)
                if (name == language)
                    paths.push_back(g_root + "/zone/" + entry->d_name + "/cod4x_patchv2.ff");
        }
        closedir(zone);
    }
    if (paths.empty())
        return "No supported game language folder was found in zone/.";
    std::vector<uint8_t> valid;
    bool allValid = true;
    for (const std::string &path : paths)
    {
        std::vector<uint8_t> data = ReadFile(path, kPatchSize * 2);
        if (PatchValid(data))
            valid = std::move(data);
        else
            allValid = false;
    }
    if (allValid)
        return "";
    if (valid.empty())
    {
        Status("Downloading the CoD4x compatibility patch...\n");
        std::vector<uint8_t> body;
        bool ok = false;
        curl_global_init(CURL_GLOBAL_DEFAULT);
        if (CURL *curl = curl_easy_init())
        {
            curl_easy_setopt(curl, CURLOPT_URL, kPatchUrl);
            curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
            curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
            curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 30L);
            curl_easy_setopt(curl, CURLOPT_TIMEOUT, 120L);
            // The file is pinned by size and SHA-256 below, so integrity does
            // not depend on the console's certificate store.
            curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
            curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
            curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, AppendBody);
            curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
            const CURLcode result = curl_easy_perform(curl);
            ok = result == CURLE_OK;
            if (!ok)
                fprintf(stderr, "CoD4x patch download failed: %s\n", curl_easy_strerror(result));
            curl_easy_cleanup(curl);
        }
        if (!ok)
            return "The CoD4x compatibility patch could not be downloaded. Check the internet connection, or copy "
                   "cod4x_patchv2.ff into zone/<language>/ yourself.";
        if (!PatchValid(body))
            return "The downloaded CoD4x patch did not pass verification.";
        valid = std::move(body);
    }
    for (const std::string &path : paths)
    {
        if (PatchValid(ReadFile(path, kPatchSize * 2)))
            continue;
        if (Exists(path))
        {
            // Keep the player's existing file rather than silently replacing it.
            const std::string backup = path + ".before-cod4switch-client-patch";
            if (!Exists(backup) && rename(path.c_str(), backup.c_str()) != 0)
                return "Could not back up " + path + ".";
        }
        const std::string temporary = path + ".tmp";
        FILE *file = fopen(temporary.c_str(), "wb");
        if (!file || fwrite(valid.data(), 1, valid.size(), file) != valid.size())
        {
            if (file)
                fclose(file);
            return "Could not save " + path + ".";
        }
        fclose(file);
        remove(path.c_str());
        if (rename(temporary.c_str(), path.c_str()) != 0 || !PatchValid(ReadFile(path, kPatchSize * 2)))
            return "Could not save " + path + ".";
    }
    return "";
}
#endif

// ---------------------------------------------------------------------------
// Input

using kisak::controller::Snapshot;

uint32_t MapButtons(u64 held)
{
    using namespace kisak::controller;
    // Positions, not labels: Nintendo's B is the bottom button (Xbox A), and so on,
    // as in the iOS and Android controller support.
    struct Pair
    {
        u64 nx;
        Button button;
    };
    static const Pair pairs[] = {
        {HidNpadButton_B, South},     {HidNpadButton_A, East},      {HidNpadButton_Y, West},
        {HidNpadButton_X, North},     {HidNpadButton_L, L1},        {HidNpadButton_R, R1},
        {HidNpadButton_StickL, L3},   {HidNpadButton_StickR, R3},   {HidNpadButton_Plus, Menu},
        {HidNpadButton_Minus, Options}, {HidNpadButton_Up, Up},     {HidNpadButton_Down, Down},
        {HidNpadButton_Left, Left},   {HidNpadButton_Right, Right},
    };
    uint32_t buttons = 0;
    for (const Pair &pair : pairs)
        if (held & pair.nx)
            buttons |= 1u << pair.button;
    return buttons;
}

// What the controller reported recently, for the log (see the FPS line).
struct PadReport
{
    u32 style = 0;
    float leftMax = 0, rightMax = 0;
} g_padReport;

Snapshot ReadPad(PadState &pad)
{
    Snapshot sample;
    padUpdate(&pad);
    sample.connected = padIsConnected(&pad);
    g_padReport.style = padGetStyleSet(&pad);
    if (!sample.connected)
        return sample;
    const u64 held = padGetButtons(&pad);
    const HidAnalogStickState left = padGetStickPos(&pad, 0), right = padGetStickPos(&pad, 1);
    g_padReport.leftMax = std::max(g_padReport.leftMax, std::hypot(left.x / 32767.0f, left.y / 32767.0f));
    g_padReport.rightMax = std::max(g_padReport.rightMax, std::hypot(right.x / 32767.0f, right.y / 32767.0f));
    sample.leftX = left.x / 32767.0f;
    sample.leftY = left.y / 32767.0f; // up is positive, as the shared controller code expects
    sample.rightX = right.x / 32767.0f;
    sample.rightY = right.y / 32767.0f;
    sample.leftTrigger = (held & HidNpadButton_ZL) ? 1.0f : 0.0f;
    sample.rightTrigger = (held & HidNpadButton_ZR) ? 1.0f : 0.0f;
    sample.buttons = MapButtons(held);
    return sample;
}

// The handheld touchscreen works like touches on iOS: menus can be tapped.
struct TouchTracker
{
    bool down = false;
    float x = 0, y = 0;
};

void ReadTouch(TouchTracker &touch, int renderWidth, int renderHeight)
{
    HidTouchScreenState state = {};
    if (!hidGetTouchScreenStates(&state, 1))
        return;
    if (state.count > 0)
    {
        // Touch coordinates are in the 1280x720 screen space.
        touch.x = state.touches[0].x * renderWidth / 1280.0f;
        touch.y = state.touches[0].y * renderHeight / 720.0f;
        KisakApple_TouchEvent(touch.down ? 1 : 0, touch.x, touch.y);
        touch.down = true;
    }
    else if (touch.down)
    {
        KisakApple_TouchEvent(2, touch.x, touch.y);
        touch.down = false;
    }
}

// Game text fields (profile names, server addresses, chat) use the system keyboard.
void RunKeyboard()
{
    SwkbdConfig keyboard;
    if (R_FAILED(swkbdCreate(&keyboard, 0)))
        return;
    swkbdConfigMakePresetDefault(&keyboard);
    swkbdConfigSetStringLenMax(&keyboard, 127);
    char text[512] = {};
    const Result result = swkbdShow(&keyboard, text, sizeof(text));
    swkbdClose(&keyboard);
    if (R_SUCCEEDED(result))
    {
        if (text[0])
            KisakApple_TextInput(text);
        KisakApple_TextReturn();
    }
    else
        KisakApple_EscapeKey(); // cancelled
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

// ---------------------------------------------------------------------------
// Engine

std::string g_commandLine;

void *EngineThread(void *)
{
    KisakApple_RunEngine(g_commandLine.c_str());
    // RunEngine only returns if the engine loop ends without exit(); treat it as a quit.
    exit(0);
    return nullptr;
}

// Ends the software once the engine asked to exit (or the system did): the
// display is handed back from EGL so a message can be shown, then the whole
// process ends, which also ends every engine thread.
[[noreturn]] void LeaveSoftware(bool showMessages)
{
    fprintf(stderr, "Exiting (code %d)\n", g_exitCode.load());
    FlushLog();
    SetAudioPaused(true);
    const bool displayFree = kisak::gles::Shutdown();
    if (!displayFree)
        fprintf(stderr, "GL thread did not stop in time\n");
    KisakSwitch_StopVideos();
    std::string fatal, notice;
    {
        std::lock_guard<std::mutex> guard(g_messageLock);
        fatal = g_fatalMessage;
        notice = g_exitNotice;
    }
    FlushLog();
    if (showMessages && displayFree)
    {
        if (!fatal.empty())
            MessageScreen("The game stopped with an error:", fatal + "\n\nThe log is sdmc:/switch/cod4/kisakcod.log.");
        else if (!notice.empty())
            MessageScreen("", notice);
    }
    FlushLog();
    svcExitProcess();
}

} // namespace

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    g_mainThread = threadGetCurHandle();

    // Applet mode (opening homebrew from the Album) leaves too little memory.
    const AppletType appletType = appletGetAppletType();
    if (appletType != AppletType_Application && appletType != AppletType_SystemApplication)
    {
        MessageScreen("Not enough memory in applet mode.",
                      "Start the Homebrew Menu with title takeover: hold R while opening any game,\n"
                      "then open COD4 from there.");
        ConsoleClose();
        return 0;
    }

    g_root = KisakSwitch_DataRoot();
    if (!Exists(g_root + "/main") || !Exists(g_root + "/zone") || !Exists(g_root + "/localization.txt"))
    {
        MessageScreen("Game files not found.",
                      "Copy these from your PC copy of Call of Duty 4: Modern Warfare (2007)\n"
                      "to sdmc:/switch/cod4/ on the microSD card:\n\n"
                      "  localization.txt\n  main/   (all .iwd files, and video/ for cutscenes)\n  zone/   (your language folder)\n");
        ConsoleClose();
        return 0;
    }
    mkdir((g_root + "/shadercache").c_str(), 0755);
    OpenLog();
    fprintf(stderr, "COD4 for Nintendo Switch: %s engine, %llu MB available\n", COD4_ENGINE_NAME,
            static_cast<unsigned long long>(KisakSwitch_TotalMemory() / (1024 * 1024)));

    // Network: larger UDP receive buffers than the default, for the server browser.
    SocketInitConfig socketConfig = *socketGetDefaultInitConfig();
    socketConfig.udp_rx_buf_size = 0x20000;
    const bool network = R_SUCCEEDED(socketInitialize(&socketConfig)) || R_SUCCEEDED(socketInitializeDefault());
    const bool tls = R_SUCCEEDED(sslInitialize(3));
    fprintf(stderr, "Network %s, TLS %s\n", network ? "ready" : "unavailable", tls ? "ready" : "unavailable");

#ifdef KISAK_MP
    const std::string patchError = PrepareClientPatch();
    if (!patchError.empty())
    {
        fprintf(stderr, "CoD4x patch: %s\n", patchError.c_str());
        FlushLog();
        MessageScreen("Multiplayer cannot start.", patchError);
        ConsoleClose();
        if (tls)
            sslExit();
        if (network)
            socketExit();
        return 0;
    }
#endif
    ConsoleClose(); // the engine owns the display from here on

    const Settings settings = ReadSettings();
    WriteGraphicsConfig(settings);
    g_commandLine = settings.commandLine;
    setenv("KISAK_INSTALL_PATH", g_root.c_str(), 1);
    chdir(g_root.c_str());
    kisak::gles::SetShaderCacheDirectory((g_root + "/shadercache").c_str());

    NWindow *window = nwindowGetDefault();
    nwindowSetDimensions(window, settings.width, settings.height);
    KisakApple_SetRenderWindow(window, settings.width, settings.height);
    KisakApple_SetDisplaySafeArea(0.0f, 0.0f);
    kisak::gles::SetNativeWindow(window);
    fprintf(stderr, "Render %dx%d, graphics %s, command line \"%s\"\n", settings.width, settings.height,
            settings.performance ? "performance" : "quality", g_commandLine.c_str());

    PadState pad;
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);
    hidInitializeTouchScreen();

    // The decompiled engine keeps large buffers on its main thread's stack.
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, 16 * 1024 * 1024);
    pthread_t engine;
    g_engineStarted = pthread_create(&engine, &attributes, EngineThread, nullptr) == 0;
    pthread_attr_destroy(&attributes);
    if (!g_engineStarted)
    {
        MessageScreen("The engine could not start.", "Not enough memory for its thread.");
        ConsoleClose();
        return 0;
    }

    TouchTracker touch;
    bool active = true, keyboardShown = false, systemExit = false;
    bool holdUntilReleased = false; // ignore the buttons that closed the keyboard
    u64 lastFlush = armGetSystemTick(), lastStats = lastFlush;
    const u64 tickFrequency = armGetSystemTickFreq();
    while (!g_exitRequested)
    {
        if (!appletMainLoop())
        {
            systemExit = true; // the system asked the software to close
            break;
        }
        const bool focused = appletGetFocusState() == AppletFocusState_InFocus;
        if (focused != active)
        {
            active = focused;
            SetAudioPaused(!active);
            if (!active)
                KisakApple_ControllerSubmit(Snapshot{});
        }
        if (active)
        {
            Snapshot sample = ReadPad(pad);
            if (holdUntilReleased)
            {
                const bool released = !sample.buttons && !sample.leftTrigger && !sample.rightTrigger;
                if (!released)
                    sample = Snapshot{sample.connected};
                holdUntilReleased = !released;
            }
            KisakApple_ControllerSubmit(sample);
            ReadTouch(touch, settings.width, settings.height);
            if (KisakApple_TextInputActive())
            {
                if (!keyboardShown)
                {
                    keyboardShown = true;
                    // Nothing may look held while the keyboard has the controls.
                    KisakApple_ControllerSubmit(Snapshot{sample.connected});
                    RunKeyboard();
                    holdUntilReleased = true;
                }
            }
            else
                keyboardShown = false;
        }
        const u64 now = armGetSystemTick();
        if (now - lastFlush > tickFrequency)
        {
            lastFlush = now;
            FlushLog();
        }
        if (now - lastStats > tickFrequency * 10)
        {
            lastStats = now;
            const kisak::gles::FrameStats stats = kisak::gles::GetFrameStats();
            // The heap is reserved whole at start, so count what is allocated from it.
            const struct mallinfo heap = mallinfo();
            fprintf(stderr, "FPS %.0f, GL thread busy %.1f ms/frame, %u draws, heap %llu MB in use; pad style 0x%x, sticks moved up to L %.2f R %.2f\n",
                    stats.lastSecondFps, stats.glBusyMsPerFrame, stats.drawsLastFrame,
                    static_cast<unsigned long long>(heap.uordblks / (1024 * 1024)), g_padReport.style, g_padReport.leftMax,
                    g_padReport.rightMax);
            g_padReport.leftMax = g_padReport.rightMax = 0;
        }
        svcSleepThread(4000000); // input at 250 Hz
    }

    LeaveSoftware(!systemExit);
}
