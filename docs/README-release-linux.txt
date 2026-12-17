THE CHRONICLES OF RIDDICK: ESCAPE FROM BUTCHER BAY (XBOX) - RECOMPILED, LINUX BUILD
An unofficial native Linux port of the original Xbox version of the game.
https://github.com/jeremybris/Riddick-Recompiled

This download contains NO game code and NO game data. You need your own copy of the game:
a disc image (.iso) of "The Chronicles of Riddick: Escape from Butcher Bay (USA)" for the
original Xbox, made from your own disc, or its extracted files.
Not affiliated with or endorsed by Starbreeze, Tigon, Vivendi or Microsoft.


HOW TO START

1. Extract the whole archive into a folder you can write to:  tar -xf Riddick-*-Linux-x64.tar.xz
2. Copy your disc image (.iso) into the "assets" folder.
3. Start Riddick (from a terminal: ./Riddick).

The FIRST start translates the game's code from your disc image for your PC. A progress window
shows while it works; it takes several minutes and happens only once.

Only the USA release is supported.


REQUIREMENTS

A 64-bit x86 Linux with glibc 2.35 or newer (Ubuntu 22.04, Debian 12, Fedora 36, SteamOS 3 and later).
A graphics card and driver with Vulkan 1.3. X11 or Wayland. About 5 GB of free space including your
disc image.

If the archive has no "compiler/llvm" folder, the first start needs Clang and LLD from your system:
  Ubuntu / Debian:  sudo apt install clang lld
  Fedora:           sudo dnf install clang lld
  Arch:             sudo pacman -S clang lld


CONTROLS

A controller works as on the console. The keyboard always works too:

  W A S D ............ left stick          I J K L ........... right stick
  Arrow keys ......... D-pad               Enter / Backspace . START / BACK
  Space, E, Q, R ..... A, B, X, Y          1, 2 .............. White, Black
  Z, C ............... left, right trigger F, V .............. stick clicks


SETTINGS

The game's own Options menu has added "Recomp" pages: widescreen, display mode, frame rate cap,
vertical sync, resolution scale, field of view, HDR, language and skipping the intro videos. They
are kept in settings.toml beside the executable.

The language is taken from your system (LANGUAGE, LC_ALL, LC_MESSAGES, LANG) at the first start and
is yours to change after that. The game has English, German, French, Spanish and Italian, each only
when your copy of the game has that language's files; the USA disc has English alone. The other
languages on the list are placeholders and play in English. A change takes effect at the next start.

The Linux build always draws with Vulkan. The FSR and XeSS upscalers belong to the Windows build's
Direct3D 12 renderer: the Upscaler setting stays off here.


WHERE THINGS ARE

  hdd/E/UDATA/ ........... your save games
  hdd/Z/ ................. the game's own cache (safe to delete)
  settings.toml .......... your settings
  logs/riddick.log ....... the log of the last run
  Riddick.so ............. the game's code, translated on your PC at the first start

Keep Riddick, libdxcompiler.so and the compiler and assets folders together.
Saves are the same files as the Windows build's: copy "hdd" across to carry on.


KNOWN ISSUES

The Linux build is new. It has been run on a software Vulkan driver (llvmpipe) under X11 only,
through the intro videos and the menus. A real graphics card, Wayland, controllers, HDR and play
past the menus are untested.

Under RecompLauncher (recomplauncher.com) all of the above are in the launcher's data folder
instead, and the launcher asks for your disc image, so nothing goes in "assets".

To use a disc image where it is, without copying it:  ./Riddick --game "/path/Riddick.iso"

To report a problem, describe where you were and attach logs/riddick.log:
https://github.com/jeremybris/Riddick-Recompiled/issues


CREDITS AND LICENCES

Built on Xbox XBE Recomp by TGP482 (MIT): https://github.com/TGP482/XboxXBE-Recomp
The libraries built into the program are listed in compiler/THIRD_PARTY.txt. When the compiler
folder holds Clang and LLD, they are from the LLVM project (compiler/llvm/LLVM-LICENSE.txt).
libdxcompiler.so is Microsoft's DirectX Shader Compiler. The Chronicles of Riddick belongs to
its owners.
