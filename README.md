# COD4 port for iOS, Android and Nintendo Switch with multiplayer cross-play between devices (and PC players too)

[![Listed on PlayPorted](https://playported.com/badge.svg)](https://playported.com/ports/2093-call-of-duty-4-modern-warfare/)

Call of Duty 4: Modern Warfare on iPhone, iPad, Android and Nintendo Switch based on [KisakCOD](https://github.com/SwagSoftware/KisakCOD).

COD4iOS includes single-player and CoD4x multiplayer in one app, with touch controls and Xbox-style controller support. The port is still in development, so expect bugs and differences between devices and servers.

**You need your own copy of the original PC game, Call of Duty 4: Modern Warfare (2007).** Modern Warfare Remastered files will not work. The source and IPA do not include the retail game data.

**Android:** COD4Android is the same game for Android phones and handhelds. See the [Android tutorial](#android-tutorial) below.

**Nintendo Switch:** COD4Switch is the same game as homebrew for the Switch. It is a test build. See the [Nintendo Switch tutorial](#nintendo-switch-tutorial) below.

If you want to support me and remain up-to-date about this and other projects, you can in different ways:

Ko-Fi: https://ko-fi.com/dev_zer0

Discord: https://discord.gg/uFChheZEWX

YouTube: https://www.youtube.com/@develop_erZ


# iOS TUTORIAL
## What you need

- An iPhone or iPad running iOS/iPadOS 17 or later.
- Your PC game's `main` folder, `zone` folder and `localization.txt` file.
- Enough free storage for those files, converted cutscenes, saves and downloaded maps. Check the size of your game folders before transferring them.
- A Mac or Windows PC to sign/install the release IPA and transfer the files. Building from source requires a Mac.
- Internet access for multiplayer and the first CoD4x patch download.

## Install the release IPA

Download the `.ipa` attached to a GitHub release. The public IPA is **unsigned**: it needs to be signed before an iPhone can run it. Opening it in the Files app does not install it.

You can sign and install it with [Sideloadly](https://sideloadly.io/), available for macOS and Windows:

1. Install Sideloadly and follow its setup instructions for your computer.
2. Connect your iPhone by USB, unlock it and accept **Trust This Computer** if asked.
3. Select the **iPhone** in Sideloadly, load the COD4iOS IPA and sign in with the Apple Account you use for sideloading.
4. Start the installation and complete any account verification prompts.
5. If iOS asks you to trust the developer, open **Settings → General → VPN & Device Management** and trust the account used to sign the app.
6. Enable **Settings → Privacy & Security → Developer Mode** if required, then restart and confirm it. See [Apple's Developer Mode instructions](https://developer.apple.com/documentation/xcode/enabling-developer-mode-on-a-device).
7. Open COD4iOS once. A game-files message is expected until you copy the data below.

The app contains both single-player and multiplayer engine libraries. Any signing tool you use must sign the embedded libraries as well as the app.

Free-account installations normally expire after seven days. Refresh or reinstall using the same account and bundle identifier; keep a backup of your saves. See the [Sideloadly FAQ](https://sideloadly.io/faq.html) for signing, refresh and installation help.

## Copy the game files

Find the installation folder on your computer. For a Steam copy, use **Manage → Browse local files** from the game's library entry.

Copy these three items:

| Item | What to copy |
| --- | --- |
| `localization.txt` | The file from the root of your PC game installation. |
| `main/` | The whole folder, including every `.iwd` archive, localized archives and `video/`. |
| `zone/` | The whole folder, including your language folder and its campaign, multiplayer and patch `.ff` files. |

Keep the filenames and folder structure intact. Use `localization.txt` and the language assets from the same installation. Do not extract the `.iwd` or `.ff` files.

The destination is **COD4iOS's Documents folder**. In the iPhone Files app, this is **Browse → On My iPhone → COD4iOS**. It should look like this; `english` is only an example of a language folder:

```text
COD4iOS/
├── localization.txt
├── main/
│   ├── iw_00.iwd
│   ├── ...the remaining .iwd archives...
│   └── video/
│       ├── intro_movie.bik
│       ├── intro_movie.mp4       # after conversion
│       └── ...the remaining movies...
└── zone/
    └── english/
        ├── code_post_gfx.ff
        ├── ...campaign and multiplayer .ff files...
        └── cod4x_patchv2.ff      # installed by COD4iOS
```

Put `main`, `zone` and `localization.txt` directly there. An extra `Call of Duty 4/` or `Documents/` folder inside COD4iOS will prevent the app from finding them. PC executables, DLLs, Steam files and your old PC player profile are not needed.

### From a Mac

1. Close COD4iOS on the phone and keep it connected by USB.
2. Open Finder, select the iPhone in the sidebar and open **Files**.
3. Drag `localization.txt`, `main` and `zone` onto **COD4iOS**.
4. Wait for the transfer to finish, then open the app again.

Apple documents this in its [Finder file-sharing guide](https://support.apple.com/en-gb/119585).

### From Windows

Use **Apple Devices → your iPhone → Files → COD4iOS** to transfer files. See [Apple's Windows file-sharing guide](https://support.apple.com/guide/devices-windows/transfer-files-between-your-devices-mchl4bd77d3a/windows).

If your transfer tool does not accept folders, ZIP `main`, `zone` and `localization.txt` together, transfer that ZIP to COD4iOS and extract it in the iPhone Files app. Move the three items out of the extracted folder into COD4iOS's root. Check the structure above before reopening the app. ZIP transfer needs extra free space while extracting; remove the ZIP after checking the copied files.

## Enable the cutscenes

The original movies are Bink (`.bik`). COD4iOS plays converted H.264/AAC `.mp4` files instead. Without the converted files, movies are skipped.

On a Mac with `ffmpeg` installed, run this from the source folder, replacing the example path with your PC game folder:

```sh
bash ports/ios/scripts/convert_videos.sh "/path/to/Call of Duty 4" all
```

The script creates the MP4 files beside the originals in `main/video/`. Copy that updated folder to the phone. Keep the same movie names: `intro_movie.bik` becomes `intro_movie.mp4`. Using `all` converts the campaign movies too; running the script without `all` only converts the startup/menu set.

## Playing

The app starts in multiplayer on a fresh install. To switch modes, select **Single Player** or **Multiplayer** in the game menu, then close the app completely and reopen it. The selected engine loads on the next launch.

On the first multiplayer launch, COD4iOS downloads and verifies the public CoD4x compatibility patch. Let it finish before joining a server. You do not need to copy another player's patch, GUID or configuration.

The server browser filters out unknown endpoints and servers with recorded authentication rejections by default. Compatible non-Steam CoD4x servers are the intended multiplayer target. Servers requiring Steam or official-client hardware authentication may reject this client. Custom maps and mods also vary; a listed server is not a guarantee that every map or mod works.

### Controls

Touch controls appear when no supported controller is connected. Use the left stick to move and swipe the look area to aim. The on-screen buttons provide firing, aiming, weapon switching, reload/use, stance, grenades, melee, sprint, scoreboard and menu controls.

Connecting a supported controller hides the touch overlay; disconnecting it brings the overlay back. Xbox-style prompts follow the active button layout. These are the default bindings:

| Input | Action |
| --- | --- |
| Left / right stick | Move / look |
| RT / LT | Fire / aim down sights |
| A / B | Jump / change stance |
| X / Y | Use or reload / switch weapon |
| RB / LB | Frag / tactical grenade |
| Left stick click | Click to sprint; hold breath with scoped weapons |
| Right stick click | Melee |
| D-pad | Equipment/action slots |
| Start / Menu | Pause/menu |
| Back / Select / Share | Toggle scoreboard: press to open, press again to close |

Touch and controller aiming use aim assist and reduced sensitivity while aiming down sights. The engine frame limit is uncapped; actual FPS still depends on the device, display refresh rate and workload.


# Android tutorial

COD4Android is the Android version of COD4iOS: the same engine, single player and CoD4x multiplayer, touch controls and controller support. It also runs on retro handhelds with built-in controls (they are used like a connected controller).

### What you need

- An Android phone, tablet or handheld with Android 7.0 or later, a **64-bit** ARM processor and OpenGL ES 3.0. Most devices from 2017 onwards qualify; a device-info app shows `arm64-v8a` under supported ABIs.
- Your PC game's `main` folder, `zone` folder and `localization.txt` file (about 7 GB for a full installation), and that much free space on the device.
- Internet access for multiplayer and the first CoD4x patch download.

### 1. Install the APK

1. Download `COD4Android-*.apk` from the [Releases](https://github.com/DevZer0D4Y/ReCoD4/releases) page, on the device or on a computer.
2. Open it on the device. When Android asks, allow your browser or file manager to install unknown apps, then tap **Install**.
3. Open **COD4Android**. It reports that the game files are missing, which is expected.

With a computer and USB debugging enabled, `adb install COD4Android-*.apk` works as well.

### 2. Copy the game files

The app reads the game from its own folder, `Android/data/com.devz.cod4android/files/`. Put the three items directly in it, keeping their names and folders, without extracting any `.iwd` or `.ff` file:

```text
Android/data/com.devz.cod4android/files/
├── localization.txt
├── main/          # every .iwd archive, the localized archives and video/
└── zone/
    └── english/   # your language folder, e.g. italian/
```

Choose one way:

- **On the device (easiest):** copy `localization.txt`, `main` and `zone` into any ordinary folder, for example `Download/COD4` (from a computer, an SD card or a USB drive). In COD4Android tap **Import game folder…** and pick that folder. The import shows its progress and resumes if interrupted. Afterwards you can delete the copy in `Download`.
- **From a computer over USB:** open COD4Android once so its folder exists, connect the device in *File transfer* mode and copy the three items into `Android/data/com.devz.cod4android/files/`. On Android 11 and later, file-manager apps on the device usually cannot open `Android/data`, so use a computer or the import.

**Coming from COD4iOS?** Import a copy of the whole COD4iOS folder (with `main`, `zone` and `localization.txt` in it). Your multiplayer server lists come along (`cod4x_servers.txt`, the servers you joined, and `servercache.dat`, the browser's cached Internet servers and Favourites), and your `players` profiles and saves too, as long as this device has none yet. If you already imported the game, you can instead copy just `cod4x_servers.txt` and `servercache.dat` from the iPhone's COD4iOS folder into `Android/data/com.devz.cod4android/files/`.

### 3. Cutscenes (optional)

Cutscenes need the same converted `.mp4` files as on iOS. Run the conversion from [Enable the cutscenes](#enable-the-cutscenes) on a computer and copy the updated `main/video/` folder to the device. Without them, movies are skipped.

### 4. Playing

- COD4Android starts in **single player**. **Multiplayer** in the main menu switches engines; the app asks to restart and comes back in multiplayer (and the same way back).
- On the first multiplayer start the app downloads and checks the public CoD4x patch, as on iOS.
- The server browser lists compatible CoD4x servers exactly like COD4iOS: verified public servers plus the servers you have joined recently. Modded and non-pure servers are shown too (most CoD4x servers run a mod). If the CoD4x master cannot be reached from your network, the verified servers are listed anyway. To see the same list as your iPhone, bring over its server files as described above. To list every server the master reports, add `show_all_servers=1` to `android_settings.txt` (below); servers that require Steam will refuse to connect.
- **Touch controls** appear when no controller is connected and use the iOS layout. **Controllers** and handheld buttons use the bindings in [Controls](#controls).
- **Back** (button or gesture) opens and closes the pause menu. A **two-finger tap** in menus shows or hides the keyboard, which also appears by itself for game text fields. Hardware keyboards type into text fields too.

### 5. Performance and settings

The frame rate is uncapped and the app asks for the display's fastest refresh rate. The FPS counter is in the top-right corner; set `cg_drawFPS` to `Off` with the `commandline` setting below to hide it.

The app tunes itself at start: older and budget GPUs render at 720p (the screen scales it up, and 720p screens are unaffected), GPUs without DXT texture support use lighter textures, and devices with less than about 4.5 GB of RAM load lower texture detail. For more speed, turn off shadows, depth of field, glow and specular maps in **Options → Graphics**.

You can override this by creating `android_settings.txt` in the game folder, one setting per line:

```text
render_scale=0.75      # 0.25 to 1.0 of the screen resolution; 1.0 forces full resolution
texture_quality=high   # full-quality textures on GPUs without DXT support
show_all_servers=1     # list every CoD4x server
commandline=+set cg_drawFPS Off
```

### 6. Updating and backups

Install a newer APK over the current one; your game files, profiles and saves stay. Uninstalling the app **deletes** its folder, including the game files and saves, so back up `players/` first.

### If something goes wrong on Android

- **"Game files not found":** check that `localization.txt`, `main` and `zone` are directly in the app folder, not inside another folder.
- **"App not installed":** the device runs 32-bit Android, which is not supported, or an older COD4Android signed differently is installed (uninstall it after backing up `players/`).
- **Crashes or glitches:** the console log is `kisakcod.log` in the game folder (the previous run is `kisakcod.previous.log`). Include it, the device model and the Android version when reporting a bug.

Building the APK from source, and how the Android port is put together, are described in [ports/android/README.md](https://github.com/DevZer0D4Y/ReCoD4/blob/android/ports/android/README.md) on the `android` branch.

# Nintendo Switch tutorial

COD4Switch is the Nintendo Switch version of COD4iOS: the same engine, single player and CoD4x multiplayer, played with Joy-Con, handheld controls or a Pro Controller. It runs as homebrew.

**It is a test build.** It starts, reaches the menus, downloads mods, joins CoD4x servers and plays multiplayer matches; single player and cutscenes still need testing.

### What you need

- A Switch that runs homebrew: custom firmware such as Atmosphère, with the Homebrew Menu. It does not run on an unmodified console.
- Your PC game's `main` folder, `zone` folder and `localization.txt` file (about 7 GB for a full installation), and that much free space on the microSD card.
- Internet access for multiplayer and the first CoD4x patch download.

### 1. Get the NRO files

COD4Switch is two programs: `cod4sp.nro` (single player) and `cod4mp.nro` (multiplayer). Download them from the [Releases](https://github.com/DevZer0D4Y/ReCoD4/releases) page, or build them from the `switch` branch (below).

### 2. Copy the files to the microSD card

Put both NRO files and the three game items in `sdmc:/switch/cod4/`, keeping their names and folders, without extracting any `.iwd` or `.ff` file:

```text
sdmc:/switch/cod4/
├── cod4sp.nro
├── cod4mp.nro
├── localization.txt
├── main/          # every .iwd archive, the localized archives and video/
└── zone/
    └── english/   # your language folder, e.g. italian/
```

**Coming from COD4iOS or COD4Android?** The game folders have the same layout. Copy `cod4x_servers.txt` and `servercache.dat` along to get the same multiplayer server list, and `players/` for your profiles and saves.

### 3. Cutscenes (optional)

Cutscenes need the same converted `.mp4` files as on iOS. Run the conversion from [Enable the cutscenes](#enable-the-cutscenes) on a computer and copy the updated `main/video/` folder to the card. Without them, movies are skipped.

### 4. Start the game

1. Open the Homebrew Menu with **title takeover**: hold **R** while starting any game. Opened from the Album, homebrew gets too little memory, and COD4 says so and exits.
2. Choose **COD4 Multiplayer** or **COD4 Single Player**.
3. On the first multiplayer start the game downloads and checks the public CoD4x patch, as on iOS and Android.

Choosing the other mode in the game menu closes the game with a note saying which program to open next.

### 5. Playing

Buttons follow the Xbox layout by position, like the controller support on iOS and Android, so the in-game actions match the bindings in [Controls](#controls):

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

Confirming is **B** and going back is **A**, the reverse of most Switch software. In handheld mode the touchscreen works in menus. Text fields open the system keyboard.

Server filtering and mod downloads work as on iOS and Android. Servers with large mods can take a while to download the first time.

### 6. Performance and settings

The frame rate is uncapped. By default the game renders at 1280×720 and turns off the effects that cost the Switch the most (shadow maps, depth of field, glow, distortion, specular maps and detail textures).

You can change this by creating `switch_settings.txt` in `sdmc:/switch/cod4/`, one setting per line:

```text
resolution=1280x720         # 960x540 is faster, 1920x1080 sharper when docked
graphics=performance        # "quality" leaves the effects to Options -> Graphics
commandline=+set cg_drawFPS 1
```

### If something goes wrong on Switch

- **"Not enough memory in applet mode":** start the Homebrew Menu by holding R while opening a game.
- **"Game files not found":** check that `localization.txt`, `main` and `zone` are directly in `sdmc:/switch/cod4/`, not inside another folder.
- **"The CoD4x compatibility patch could not be downloaded":** check the connection, or copy `cod4x_patchv2.ff` from a CoD4x installation into `zone/<language>/`.
- **Crashes or glitches:** the console log is `sdmc:/switch/cod4/kisakcod.log` (the previous run is `kisakcod.previous.log`). Include it, and the newest file from `sdmc:/atmosphere/crash_reports/` after a crash, when reporting a bug.

Building the NRO files from source, and how the Switch port is put together, are described in [ports/switch/README.md](https://github.com/DevZer0D4Y/ReCoD4/blob/switch/ports/switch/README.md) on the `switch` branch.

## Build from source

You need macOS, Xcode with the iPhoneOS SDK and C++23 support, CMake 3.24 or later, and Python 3. This release was built with Xcode 27.0. OpenAL Soft is included in the source tree.

If you already use Homebrew, install the command-line dependencies with:

```sh
brew install cmake python
# Optional, for cutscene conversion:
brew install ffmpeg
```

Download or clone the source, open Terminal in its root folder and configure the project:

```sh
bash tools/configure-ios.sh
open build/ios/xcode-engine/KisakCOD.xcodeproj
```

In Xcode:

1. Select the **KisakCOD-Combined** scheme and your connected iPhone as the destination.
2. Select the combined app target and open **Signing & Capabilities**.
3. Choose your own development team and automatic signing. If the bundle identifier is unavailable to your team, use a unique identifier for your build.
4. Build and run, then copy your game files as described above.

The build targets retain the KisakCOD name. The installed app is **COD4iOS**; the release bundle identifier is `com.devz.cod4ios`.

To make an unsigned Release IPA with the default release identifier:

```sh
xcodebuild -project build/ios/xcode-engine/KisakCOD.xcodeproj \
  -target KisakCOD-Combined -configuration Release -sdk iphoneos \
  -jobs 1 CODE_SIGNING_ALLOWED=NO build

python3 tools/package-public-playtest.py \
  --app build/ios/xcode-engine/ports/ios/Release-iphoneos/KisakCOD.app \
  --source-root "$PWD" \
  --output release/public
```

The output is `release/public/COD4iOS-playtest-unsigned.ipa`, with a separate source archive and build report. Sign it before installing. A simulator build cannot be installed on an iPhone. The public packager expects `com.devz.cod4ios`; for a build with your own identifier, use Xcode's signing/export workflow instead.

See [BUILDING.md](docs/BUILDING.md) for configuration options and developer checks.

## If something goes wrong

- **Game files not found:** check for extra parent folders and make sure all three required items are in COD4iOS's root.
- **Missing language or asset errors:** recopy the complete `main` and `zone` folders from the same PC installation. A multiplayer-only file set is not enough for the campaign.
- **Missing cutscenes:** convert all the movies and check that the MP4 files are in `main/video/`, with their original base names.
- **CoD4x patch download/checksum error:** check internet access and reopen the app to retry. Avoid replacing the verified patch with one from an unrelated mod pack.
- **Authorization timeout:** the server may require authentication this port cannot provide. Try a compatible server; reinstalling game files will not change its authentication requirements.
- **App will not open after previously working:** check whether its signing certificate has expired and refresh the installation.

When updating, use the same signing account and bundle identifier. Back up COD4iOS's Documents first, especially your profiles and saves. Deleting the app also deletes its local game files and progress.

Report bugs through this repository's Issues tab. Include your device, iOS version, app version, mission or server/map, and the steps that reproduce it. Console output is saved as `kisakcod.log` in Documents. Check logs for private information before sharing them.

## Credits and license

Based on [KisakCOD](https://github.com/SwagSoftware/KisakCOD), with CoD4x compatibility work and touch-control layout contributions from MC360-Recomp. Original project information is preserved in [the upstream README](docs/UPSTREAM_README.md).

Source licensing and third-party notices are in [LICENSE](LICENSE) and [NOTICE.md](NOTICE.md). Call of Duty, its game data and artwork belong to their respective owners. COD4iOS is a community project and is not affiliated with Activision.
