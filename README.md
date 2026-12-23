# The Chronicles of Riddick: Escape from Butcher Bay - XBE Recomp

An unofficial native PC port of the original Xbox version of The Chronicles of Riddick: Escape from Butcher Bay (USA), for Windows and Linux, with extended graphics options and other enhancements.

<a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

This port was created using the [Xbox XBE Recomp](https://github.com/TGP482/XboxXBE-Recomp) tool.

> [!NOTE]
> This project does not include any game assets. You must provide the files from your own legally acquired copy of the game to install or build.

## Installation

- Put your game files in the `assets` folder. This can be an ISO, or the extracted data files.
- Run `Riddick.exe`. The first start compiles the game's code for your PC, this only happens once.
- Recomp settings can be adjusted in `settings.toml` beside the exe.

### Linux
- Extract `Riddick-<version>-Linux-x64.tar.xz` and put your game files in its `assets` folder, as above.
- Run `./Riddick`. The first start compiles the game's code for your PC. If the release has no `compiler/llvm` folder,
  this needs Clang and LLD from your system (`sudo apt install clang lld`, `sudo dnf install clang lld` or
  `sudo pacman -S clang lld`).
- The Linux build draws with Vulkan only. The FSR and XeSS upscalers are part of the Direct3D 12 renderer and are not
  available; everything else on the Recomp pages works the same. See the `README.txt` in the release for more.

### RecompLauncher
The release carries a `recomplauncher.json`, so [RecompLauncher](https://recomplauncher.com) can set the game up from your
copy, build its code, show these settings on the game's page and back up your saves. Started by the launcher, the game
keeps everything it writes (settings, saves, logs, caches and its built code) in the launcher's data folder instead of
beside the exe. The same works by hand:

- `--game <path>` - the game's disc image (.iso) or extracted folder, instead of the `assets` folder.
- `--data <folder>` - where the game writes, instead of beside the exe.
- `--prepare` - builds the game's code with no window, printing its progress, and exits.

## Features

All of these are set in the game's own Options menu, on the added **Recomp** pages, and kept in `settings.toml`.

![The Recomp page](recomp-menu.png)

### Display
- **Widescreen** - 4:3 or 16:9.
- **Display Mode** - windowed, borderless fullscreen or exclusive fullscreen.
- **Framerate Cap** - 30, 60 or 120, with frame pacing.
- **VSync**
- **HDR10** output on HDR displays.

### Graphics
- **Resolution Scale** - 50% to 400% of the output's height.
- **Upscaler** - Off, AMD FSR 1 or Intel XeSS, with **Performance**, **Balanced**, **Quality** and **Full** presets.
- **HDR** - HDR output when Windows HDR is on for the display, with a brightness setting (100 to 400 nits).
- **Field of View** - 70 to 120 degrees (the game's own is 80).
- Shaders are compiled in the background.

### Cheats
On the Cheats page, behind the second Recomp page. Both are off at first, work at once and stay as you leave them:
- **Invincibility** - you take hits but lose no health. Missions can still fail, for example when someone you need dies.
- **Unlimited Ammo** - your guns do not use up rounds, and an empty one can be fired again. Enemies still run out.

### Language
- **Language** - as on the console, the game plays in the language chosen for the system, when it has it. At the first
  start the port takes your computer's language; after that the choice is yours, on the second Recomp page or as
  `language` in `settings.toml` (`'en'`, `'de'`, `'fr'`, `'es'`, `'it'`, ...). The game itself has English, German,
  French, Spanish and Italian, and each needs that language's files in your copy of the game (`Content_Ger`,
  `Content_Fre`, `Content_Spa`, `Content_Ita` beside `Content`): the USA disc has English alone. Chinese, Hindi,
  Arabic, Bengali, Portuguese, Russian and Urdu are on the list as placeholders and play in English. A change takes
  effect when the game is next started.

![Field of view 110](fov-110.png)

### Controller
Supports Xbox, PlayStation and Switch controllers, with hot plugging and rumble. The keyboard also works as a controller
(see `src/common/pad_input.cpp` for the keys).

### General
- **Skip Intro Videos**

### Miscellaneous
- **Boot Splash** - Place a `splash.png` (or `.bmp`) beside the exe to display a splash screen at launch.

## System Requirements

### Minimum
- **OS**
  - Windows 10 64-bit
  - Linux, 64-bit x86, with glibc 2.35 or newer (Ubuntu 22.04, Debian 12, Fedora 36, SteamOS 3 and later), X11 or Wayland
- **GPU** with support for Direct3D 12, Direct3D 11 or Vulkan 1.3 (on Linux: Vulkan 1.3)

## Building

### 1. Clone the Repository
Clone this repository using [Git](https://git-scm.com/).

### 2. Add the Required Game Files
Place your extracted game data files in the `assets` folder. `default.xbe` must be there, with the game's folders beside it.

### 3. Install Dependencies
Install Visual Studio 2022 with **Desktop development with C++**, **C++ Clang tools for Windows** and **C++ CMake tools for Windows** (`build.bat` offers to add the last two).

### 4. Intel XeSS (optional)
To build with the XeSS upscaler, download the [XeSS SDK](https://github.com/intel/xess/releases) and unpack it to
`third_party/xess` (so that `third_party/xess/inc/xess/xess_d3d12.h` exists). Without it the port builds with FSR only.

### 5. Build the Project
Run `build.bat`. The first build recompiles the game and takes a while. The exe is written to `out\build\release`.

### Building on Linux
Install Clang, LLD, CMake, Ninja, Git, Python 3 and the development packages SDL builds against. On Ubuntu or Debian:

```
sudo apt install clang lld cmake ninja-build git python3 pkg-config libx11-dev libxext-dev libxrandr-dev \
    libxcursor-dev libxi-dev libxkbcommon-dev libwayland-dev libdecor-0-dev libasound2-dev libpulse-dev libpipewire-0.3-dev
```

Extract `default.xbe` from your disc image (`python3 tools/xiso.py extract <your disc image.iso> assets`), then run
`tools/build.sh`. The executable is written to `out/build/linux-release`; start it with
`./Riddick --game <your disc image.iso>`. `tools/package-linux.sh <version>` packs a release archive.

## Layout
- `src/` - this port's code: game settings, the Recomp menu pages, input and function overrides.
- `config/game.toml` - the recompiler's configuration for this game.
- `sdk/` - a copy of Xbox XBE Recomp (MIT, see `sdk/LICENSE`) with this port's changes to the renderer: the FSR and XeSS
  passes, frame pacing and background shader compilation.
- `tools/` - build and test scripts.

## Credits

- [Xbox XBE Recomp](https://github.com/TGP482/XboxXBE-Recomp), the recompiler and runtime this is built on.
- [XenonRecomp](https://github.com/hedge-dev/XenonRecomp) for the overridable function layout and instruction hooks.
- [Zydis](https://github.com/zyantific/zydis) for decoding x86 instructions, [toml++](https://github.com/marzer/tomlplusplus) for the configs, [Dear ImGui](https://github.com/ocornut/imgui) for the settings overlay and [SDL](https://github.com/libsdl-org/SDL) for the window, input and controllers.
