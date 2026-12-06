#pragma once
// Switch services the engine and the shared port code call through plain C
// functions, so that engine translation units never include <switch.h> (its
// u8/u32/... typedefs collide with the engine's Windows prelude).

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Physical memory available to this process (title takeover: about 3.2 GB) and used so far.
uint64_t KisakSwitch_TotalMemory(void);
uint64_t KisakSwitch_UsedMemory(void);

// Lets the calling thread run on any of the three application cores, starting
// on `preferredCore` (0-2, or -1 to keep the current one). Horizon does not
// migrate a thread off its creation core unless its affinity mask allows it.
void KisakSwitch_SpreadThread(int preferredCore);

// CPU boost while loading (Horizon raises the CPU clock and lowers the GPU's).
void KisakSwitch_SetLoadingBoost(int enabled);

// Load address of this program's code (for crash offsets).
uintptr_t KisakSwitch_ModuleBase(void);

// Kernel id of the calling thread.
uint32_t KisakSwitch_CurrentThreadId(void);

// Root folder of the game data: "/switch/cod4" on the SD card.
const char *KisakSwitch_DataRoot(void);

// Implemented by the shell (ports/switch/app/switch_main.cpp):
// - stop this engine and start the other one's NRO ("sp" or "mp");
// - remember the text of a fatal engine error, shown after the engine stops.
void KisakSwitch_RequestEngineSwitch(const char *mode);
void KisakSwitch_SetFatalMessage(const char *message);

// Stops every cinematic decoder thread (switch_video.cpp), before exit.
void KisakSwitch_StopVideos(void);

#ifdef __cplusplus
}
#endif
