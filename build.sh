#!/usr/bin/env bash
# Builds Marxify.exe. Needs only MinGW-w64 (g++ and windres, nothing else).
set -euo pipefail
cd "$(dirname "$0")"

GXX="${GXX:-g++}"
WINDRES="${WINDRES:-$(dirname "$GXX")/windres}"
[ -x "$WINDRES" ] || WINDRES=windres

"$WINDRES" resource.rc -O coff -o resource.o

# -static keeps the MinGW runtime inside the exe, so Marxify.exe runs without
# libstdc++-6.dll / libgcc_s_seh-1.dll next to it.
"$GXX" -std=c++17 -O2 -municode -mwindows \
    -DUNICODE -D_UNICODE -Wall -Wextra \
    -static -static-libgcc -static-libstdc++ \
    -o Marxify.exe main.cpp resource.o \
    -lgdiplus -lgdi32 -luser32 -lcomdlg32 -lcomctl32 -lshell32 -lole32

rm -f resource.o
echo "Built marxify/Marxify.exe"
