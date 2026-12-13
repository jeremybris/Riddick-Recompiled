#!/bin/sh
# Configures and builds the port on Linux. Output: Riddick in out/build/linux-release (or $RIDDICK_BUILD_DIR), with
# libdxcompiler.so and the compiler folder it needs beside it. Needs clang, lld, cmake, ninja, git and the development
# packages SDL builds against (X11, Wayland, ALSA/PulseAudio/PipeWire); README.md lists them. Run it again after
# changing the sources.
set -e
root="$(cd "$(dirname "$0")/.." && pwd)"
if [ ! -f "$root/assets/default.xbe" ]; then
    echo "assets/default.xbe is missing: extract it from your disc image first:"
    echo "  python3 tools/xiso.py extract <your disc image.iso> assets"
    exit 1
fi
cd "$root"
build="${RIDDICK_BUILD_DIR:-out/build/linux-release}"
[ -f "$build/build.ninja" ] || cmake --preset linux-release -B "$build"
cmake --build "$build" "$@"
echo BUILD OK
