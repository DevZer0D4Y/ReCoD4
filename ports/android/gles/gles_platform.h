#pragma once
// Hooks the Android activity glue and the Linux host runner use to drive the
// GLES backend. The engine itself only sees the kisak::metal interface
// (ports/ios/d3d9/metal/metal_backend.h), which gles_backend.cpp implements.

#include <cstdint>

namespace kisak::gles {

// Replaces the presentation window (ANativeWindow* on Android, NWindow* on the Switch). Passing null
// releases the current surface; the call returns once the GL thread no longer
// uses the old window, as Android's surfaceDestroyed requires. Presents block
// while no window is set, which pauses the engine with the activity.
void SetNativeWindow(void *window);

// Directory for linked program binaries (glProgramBinary cache). Optional.
void SetShaderCacheDirectory(const char *path);

// Host runner (no window): render presents into an offscreen surface and write
// the next presented frame as a binary PPM to `path`.
void RequestScreenshot(const char *path);

struct FrameStats
{
    uint64_t frames = 0;        // frames presented since startup
    double lastSecondFps = 0.0; // frames presented during the most recent whole second
    uint32_t drawsLastFrame = 0;
    uint32_t programsLinked = 0;
    double glBusyMsPerFrame = 0.0; // GL thread time spent executing commands, per presented frame
};
FrameStats GetFrameStats();

// Stops the GL thread and releases the window and EGL (Switch exit path).
// Returns false if the GL thread did not finish within a few seconds.
bool Shutdown();

// Renderer and version strings of the active context ("" before initialization).
const char *RendererDescription();

} // namespace kisak::gles
