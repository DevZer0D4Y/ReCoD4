# COD4Android

The Android port of COD4iOS: Call of Duty 4: Modern Warfare (PC, 2007) single-player
and CoD4x multiplayer in one app, with touch controls and gamepad support. It runs the
same engine sources and port code as the iOS app; only what iOS does through Apple
frameworks is replaced.

**You need your own copy of the original PC game.** Modern Warfare Remastered files will
not work. The source and APK do not include any game data.

## Status

Test build. What has been verified, using a PC copy of the game on the Linux host
runner (same engine libraries, same GLES backend, Mesa's software GLES):

- Single player: main menu, profile creation, loading and playing `killhouse`.
- Multiplayer: main menu with the CoD4x patch loaded, and `mp_crash` on a local server.
- Both texture paths (native S3TC and the CPU DXT decoder used on GPUs without it),
  with GL error checking on every command and no errors.
- CPU-side cost: with rasterization skipped, `killhouse` at 1920x1080 runs at 94-122 fps
  on a 2.1 GHz virtualized Xeon core set, with the GL thread busy 6.5-9.5 ms per frame.

On hardware, the game has been reported running well on an Anbernic RG406V (Unisoc T820,
Android 13). Other devices have not been tested yet; please report results with the
device model and `kisakcod.log`.

## Requirements

- Android 7.0 (API 24) or later on a 64-bit ARM device (`arm64-v8a`), with OpenGL ES 3.0 or later.
- Your PC game's `main` folder, `zone` folder and `localization.txt`, plus enough free
  storage for them (about 7 GB for a full installation).
- Internet access for multiplayer and the first CoD4x patch download.

## Install

The release APK is signed; install it by opening it on the device (allow installs from
your browser or file manager when Android asks), or with `adb install COD4Android.apk`.
Updates must be signed with the same key; otherwise uninstall first. **Uninstalling
deletes the copied game files and your saves**, as deleting the iOS app does.

## Copy the game files

The game reads its files from the app's own folder:

```text
Android/data/com.devz.cod4android/files/
├── localization.txt
├── main/          # every .iwd archive, localized archives and video/
└── zone/
    └── english/   # your language folder: campaign, multiplayer and patch .ff files
```

Either:

- **Import on the device:** put `localization.txt`, `main` and `zone` in any folder (for
  example `Download/COD4`), open the app, tap **Import game folder…** and choose that
  folder. A folder that contains a `Call of Duty 4` folder with the files also works.
  Interrupted imports resume where they stopped. If the folder is a copy of the iPhone's
  COD4iOS folder, its multiplayer server lists (`cod4x_servers.txt` and `servercache.dat`)
  come along too, and so do its `players` profiles and saves when this device has none yet.
- **Copy over USB:** connect the phone to a computer in file-transfer mode and copy the
  three items into `Android/data/com.devz.cod4android/files/` (open the app once first
  so the folder exists).

Keep the names and folder structure intact and do not extract `.iwd` or `.ff` files.

### Cutscenes

As on iOS, the Bink movies must be converted to H.264/AAC `.mp4` files with the same
base names in `main/video/`; without them movies are skipped. Use the same script:

```sh
bash ports/ios/scripts/convert_videos.sh "/path/to/Call of Duty 4" all
```

## Playing

The app starts in single player on a fresh install (the iOS app starts in multiplayer).
Choosing **Multiplayer** or **Single Player** in the game menu switches engines: the two
cannot share a process, so the app offers to restart itself and loads the selected engine.

On the first multiplayer launch the app downloads and verifies the public CoD4x
compatibility patch (`cod4x_patchv2.ff`, pinned revision, SHA-256 checked), exactly like
the iOS app. Server filtering, authentication behaviour and mod/custom-map downloads are
the same as on iOS (see the main README): a fresh install lists the servers from the
built-in verified list that the CoD4x master currently reports, plus servers you joined
in the last 14 days (`cod4x_servers.txt`). The first refresh also turns off the stock
browser filters that hide modded and non-pure servers (most CoD4x servers run a mod);
later changes in the Filter menu are kept. If the master cannot be reached (some networks
block its TCP port 20810) and nothing is cached yet, the verified and recently joined
servers are listed anyway instead of an empty browser.

To see exactly what your iPhone lists, copy `cod4x_servers.txt` and `servercache.dat`
(the browser's cached Internet servers and Favourites) from the iPhone's COD4iOS folder
into the game folder, or import a folder that contains them. `show_all_servers=1` (below)
lists every server the master reports instead; servers that require Steam will refuse
the connection.

### Controls

Touch controls and gamepad bindings match the iOS app (same layout, same Xbox-style
defaults). Touch controls appear when no gamepad is connected; connecting one hides them.
Android-specific additions:

- **Back** (button or gesture) opens and closes the pause menu.
- A **two-finger tap** in menus shows or hides the keyboard; it also appears by itself
  when a game text field starts editing.

### Performance options

The engine frame rate is uncapped (`com_maxfps 0`) and presentation does not wait for
vertical blank; the app also asks for the display's highest refresh rate. Actual FPS
depends on the device.

What the app adjusts by itself, from the GPU and memory it finds at start:

- **Render resolution.** Flagship-class GPUs (Adreno 640 and newer, Mali-G77/G78/G610 and
  newer, Immortalis, Xclipse) render at native resolution. Other GPUs render with the
  short side capped at 720 pixels, and the display hardware scales the image up; on a
  720p screen, as on most retro handhelds, nothing changes.
- **Textures without DXT hardware** (most Mali GPUs): opaque DXT1 textures are stored as
  RGB565 instead of RGBA8, halving their memory and bandwidth. DXT1 colours are 5:6:5 to
  begin with, so the difference is barely visible.
- **Low memory:** below about 4.5 GB of RAM on such GPUs, texture detail is reduced one
  step (`r_picmip 1`).

Overrides, in `android_settings.txt` in the game folder (one `key=value` per line):

```text
render_scale=0.75      # 0.25 to 1.0 of native resolution; 1.0 forces native
texture_quality=high   # keep full-precision textures on GPUs without DXT support
show_all_servers=1     # list every CoD4x server, not only verified compatible ones
commandline=+set cg_drawFPS Verbose
```

In-game, turning off shadows, depth of field, glow and specular maps in Options →
Graphics helps slower GPUs most. FPS is logged to `kisakcod.log` and logcat every ten
seconds, together with how long the GL thread was busy per frame.

## Logs

Console output is written to `kisakcod.log` in the game folder (the previous session is
kept as `kisakcod.previous.log`) and mirrored to logcat under the tag `COD4Android`.

## Build from source

Requirements: JDK 17 or later, the Android SDK (platform 35, build-tools 35), NDK
28.2.13676358 and CMake 3.31.6 (both installable with `sdkmanager`).

```sh
cd ports/android
export ANDROID_HOME=/path/to/android-sdk
./gradlew assembleRelease
```

The unsigned APK is `app/build/outputs/apk/release/app-release-unsigned.apk`. Sign it with
your own key:

```sh
apksigner sign --ks my.keystore --out COD4Android.apk app/build/outputs/apk/release/app-release-unsigned.apk
```

or pass `-Pcod4.keystore=... -Pcod4.storePassword=... -Pcod4.keyAlias=... -Pcod4.keyPassword=...`
to Gradle. Both engines build with optimizations in debug APKs too.

### Linux host runner

`ports/android/CMakeLists.txt` also builds `kisakcod_host_sp` / `kisakcod_host_mp` on
Linux: the same engine and GLES backend running headlessly on Mesa (llvmpipe), for
testing changes against real game data without a device.

```sh
sudo apt install libegl-dev libgles-dev libegl-mesa0 libopenal-dev zlib1g-dev
cmake -S ports/android -B build/host-linux -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build/host-linux --target kisakcod_host_sp
ALSOFT_DRIVERS=null KISAK_AUTO_PROFILE=test build/host-linux/kisakcod_host_sp \
    --data "/path/to/Call of Duty 4" --seconds 300 --cmd "+devmap killhouse" --shot 200:/tmp/frame.ppm
```

Software rendering is slow; the runner checks correctness, not device performance.

## How the port is put together

| Piece | iOS | Android |
| --- | --- | --- |
| Engine and D3D9 object model | `src/`, `ports/ios/d3d9/d3d9_apple.cpp` | same files |
| GPU backend | Metal (`ports/ios/d3d9/metal`) | OpenGL ES 3 (`gles/gles_backend.cpp`) |
| Shader translation | DX9 SM3 → MSL | DX9 SM3 → GLSL ES 3.00 (`gles/dx9_glsl_translator.cpp`) |
| Fastfile loading, scripts, saves, CoD4x networking, controller logic, touch layout | `ports/ios/*` | same files |
| Cinematics | AVFoundation | MediaPlayer + AImageReader (`platform/android_video.cpp`) |
| HTTP downloads | NSURLSession | HttpURLConnection via JNI (`platform/android_download.cpp`) |
| Audio | OpenAL Soft (CoreAudio) | OpenAL Soft (OpenSL ES) |
| App shell | UIKit (`ports/ios/app`) | Java activity + JNI (`app/`, `app_native/android_main.cpp`) |

The GLES backend runs every GL call on a dedicated thread that owns the EGL context: the
engine creates resources on its loader threads and draws on its renderer thread, and GL
contexts are bound to one thread. Calls are recorded into an ordered queue, much like
Metal command buffers, which also lets the engine and the GL driver work in parallel.
Linked programs are cached with `glProgramBinary`, so shader compilation stalls happen
once per device and driver version.

Engine changes needed for Android and Linux (they are no-ops on Windows and Apple, where
the affected types already had the expected size):

- `long double` is `double` on MSVC and Apple arm64 but a 128-bit software type on
  Android arm64; the engine now spells it `double`.
- `va_list` and `jmp_buf` were passed as `char *`/`int *`, which only works where those
  are the underlying types.
- Pointer differences between unrelated objects were stored in `int`; that only holds
  while both live within 2 GB of each other, as on iOS.
- Plain `char` is signed on Windows and Apple but unsigned on Android arm64; the port
  builds with `-fsigned-char`.
