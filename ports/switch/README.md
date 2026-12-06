# COD4Switch

The Nintendo Switch port of COD4iOS: Call of Duty 4: Modern Warfare (PC, 2007) single
player and CoD4x multiplayer as homebrew, played with Joy-Con, handheld controls or a Pro
Controller. It runs the same engine sources, port code and OpenGL ES backend as the
Android version; only the platform shell is Switch-specific.

**You need your own copy of the original PC game.** Modern Warfare Remastered files will
not work. The source and the NRO files do not include any game data.

**You need a Switch that runs homebrew** (custom firmware such as Atmosphère, with the
Homebrew Menu). This port does not run on an unmodified console.

## Status

Test build: it has not run on a Switch yet. What has been checked:

- Both engines, the GLES backend and the Switch shell compile with devkitA64 (GCC 15) and
  link into `cod4sp.nro` and `cod4mp.nro` against libnx and devkitPro's Mesa, OpenAL Soft,
  SDL2, curl, FFmpeg and zlib.
- The engine and GLES backend are the ones the Android port uses, and run with real game
  data on the Linux host runner (see `ports/android/README.md`).

Not yet verified: anything that needs the console. That covers start-up, rendering through
Mesa on the Tegra X1, frame rates, audio, input, the keyboard, cinematics, downloads and
memory use. Please report results with `kisakcod.log`.

## Requirements

- A Switch with custom firmware and the Homebrew Menu.
- **Title takeover:** open the Homebrew Menu by holding **R** while starting any game. Opened
  from the Album (applet mode), homebrew gets too little memory, and COD4 says so and exits.
- About 7 GB free on the microSD card for the game files.
- Internet access for multiplayer and the first CoD4x patch download.

## Install

1. Copy `cod4sp.nro` and `cod4mp.nro` to `sdmc:/switch/cod4/` on the microSD card.
2. From your PC game, copy `localization.txt`, the `main` folder and the `zone` folder into the
   same folder:

   ```text
   sdmc:/switch/cod4/
   ├── cod4sp.nro
   ├── cod4mp.nro
   ├── localization.txt
   ├── main/          # every .iwd archive, localized archives and video/
   └── zone/
       └── english/   # your language folder
   ```

   Keep the names and folder structure intact and do not extract `.iwd` or `.ff` files.

3. Optional, for cutscenes: the converted `.mp4` movies in `main/video/`, made with the same
   script as for iOS and Android (`ports/ios/scripts/convert_videos.sh`). Without them,
   movies are skipped.

Coming from COD4iOS or COD4Android? Their game folders have the same layout. Copy
`cod4x_servers.txt` and `servercache.dat` along to get the same multiplayer server list,
and `players/` for profiles and saves.

## Playing

Open the Homebrew Menu with title takeover and choose **COD4 Single Player** or
**COD4 Multiplayer**. They are two programs, as on the other platforms the two engines are
two libraries. Choosing the other mode in the game menu closes the software with a note
saying which one to open next.

On the first multiplayer start the CoD4x compatibility patch (`cod4x_patchv2.ff`, pinned
revision, SHA-256 checked) is downloaded into your `zone` language folder, as the iOS and
Android apps do. Server filtering and mod downloads are the same as on iOS and Android.

### Controls

Buttons follow the Xbox layout by position, like the controller support on iOS and Android,
so in-game actions match the game's controller layout (and your changes in Options →
Controls):

| Switch | Xbox position | In menus |
| --- | --- | --- |
| B (bottom) | A | Select |
| A (right) | B | Back |
| Y (left) | X | Select |
| X (top) | Y | |
| L / R | LB / RB | Previous / next |
| ZL / ZR | LT / RT | Page up / down |
| Stick clicks | LS / RS | |
| + | Start | Pause menu |
| − | Back | Back (scoreboard in multiplayer) |

Note that confirming is **B** and going back is **A**, the reverse of most Switch software.

The touchscreen works in menus in handheld mode. Text fields (profile names, server
addresses, chat) open the system keyboard.

### Settings

`switch_settings.txt` in `sdmc:/switch/cod4/`, one `key=value` per line:

```text
resolution=1280x720         # render size; 960x540 is faster, 1920x1080 sharper when docked
graphics=performance        # default; "quality" leaves effects to the game's options
commandline=+set cg_drawFPS 1
```

The frame rate is uncapped. The display still shows whole frames. With
`graphics=performance` (the default), the effects that cost the Tegra X1 the most are
turned off at every start: shadow maps, depth of field, glow, distortion, soft particle
edges, specular maps and detail textures. Anisotropic filtering drops to 2x, and models
switch to lower detail a little sooner. They are written to `main/kisak_switch.cfg`, which
the game runs after your profile's settings. Set `graphics=quality` to choose them
yourself in Options → Graphics. For more frames, lower `resolution` too.

## Logs and problems

Console output goes to `sdmc:/switch/cod4/kisakcod.log`. The previous session is kept as
`kisakcod.previous.log`. A crash adds a `Crash:` line with offsets into the NRO, which
`aarch64-none-elf-addr2line -e cod4sp.elf` resolves. FPS and memory use are logged every
ten seconds.

- *"Not enough memory in applet mode"*: start the Homebrew Menu by holding R while opening a
  game.
- *"Game files not found"*: check the folder layout above.
- *"The CoD4x compatibility patch could not be downloaded"*: check the connection, or copy
  `cod4x_patchv2.ff` from a CoD4x installation into `zone/<language>/`.

## Build from source

Requirements: devkitPro with `switch-dev` and the portlibs `switch-mesa`,
`switch-openal-soft`, `switch-sdl2`, `switch-curl`, `switch-ffmpeg`, `switch-mbedtls`,
`switch-zlib` and `switch-bzip2`. The `devkitpro/devkita64` Docker image has all of them.
CMake 3.22 or later and Ninja.

```sh
export DEVKITPRO=/opt/devkitpro
cmake -S ports/switch -B build/switch -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/Switch.cmake
cmake --build build/switch
# build/switch/cod4sp.nro and build/switch/cod4mp.nro
```

## How the port is put together

| Piece | Android | Switch |
| --- | --- | --- |
| Engines, D3D9 object model, GLES 3 backend, shader translation | `src/`, `ports/ios`, `ports/android/gles` | same files |
| Compiler | clang (NDK) | GCC 15 (devkitA64): the shared prelude spells the MSVC keywords clang accepts |
| Window and GL | ANativeWindow, EGL | libnx `NWindow`, Mesa (nouveau) EGL |
| Input | Java activity, touch overlay | libnx HID; touchscreen as touches in menus; `swkbd` for text |
| Audio | OpenAL Soft (AAudio/OpenSL ES) | OpenAL Soft (SDL2 audio) |
| Cinematics | MediaPlayer | FFmpeg on a worker thread, soundtrack through OpenAL |
| Downloads | HttpURLConnection | libcurl |
| Memory | lazily committed `mmap` | zeroed heap memory behind the same calls (`compat/include/sys/mman.h`) |
| SP/MP switch | restarts the app | separate NROs |

Switch-specific details:

- Threads may run on all three application cores (`--wrap=pthread_create`). Horizon keeps a
  thread on its creation core unless its affinity allows more. The GL thread starts on core 1.
- `exit()` from any thread is handed to the main thread (`--wrap=exit`). It releases the
  display from EGL, shows any message, and ends the process. Returning to the Homebrew Menu
  with engine threads still alive is not safe on Horizon.
- The engine keeps its own zlib 1.1.4, compiled under private names (`kisak_zlib_*`), next to
  devkitPro's zlib for curl and FFmpeg. With zlib 1.3 the engine fails to open the large
  streamed sounds in the `.iwd` archives.
