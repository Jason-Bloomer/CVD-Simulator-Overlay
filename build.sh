#!/usr/bin/env bash
# Cross-compile CVDSimOverlay.exe from Linux/macOS/WSL with MinGW-w64.
#   Ubuntu/Debian:  sudo apt install mingw-w64
# Produces a single self-contained exe (C++ runtime linked statically); it depends
# only on DLLs that ship with Windows 10/11.
set -euo pipefail
cd "$(dirname "$0")"
CXX=${CXX:-x86_64-w64-mingw32-g++}
WINDRES=${WINDRES:-x86_64-w64-mingw32-windres}
mkdir -p build dist

$WINDRES -I res -i res/app.rc -O coff -o build/app.res.o

$CXX -std=c++17 -O2 -s -municode -mwindows \
    -DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN -DNOMINMAX -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 \
    -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -Wno-cast-function-type \
    src/main.cpp src/capture.cpp src/renderer.cpp src/simulation.cpp src/textlabel.cpp \
    src/settings.cpp src/screenshot.cpp src/log.cpp build/app.res.o \
    -o dist/CVDSimOverlay.exe \
    -static -static-libgcc -static-libstdc++ \
    -ld3d11 -ldxgi -ldcomp -lole32 -lshell32 -luser32 -lgdi32 -lwindowscodecs -luuid

echo "Built dist/CVDSimOverlay.exe"
