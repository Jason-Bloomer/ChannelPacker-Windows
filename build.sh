#!/usr/bin/env bash
# Build Channel Packer.
#   ./build.sh          Windows exes (ChannelPacker.exe + chpack.exe) with MinGW-w64, plus a native chpack for tests
#   ./build.sh test     ...and run the pixel-exact test suite against the native chpack
# Needs: x86_64-w64-mingw32-gcc / windres (Debian/Ubuntu: apt install mingw-w64), gcc, python3 + numpy + Pillow + pypng for tests.
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p build

CORE="src/core/cp_image.c src/core/cp_pack.c src/core/cp_dds.c"
WARN="-Wall -Wextra -Wno-unused-function -Wno-unused-parameter -Wno-missing-field-initializers -Wno-sign-compare"
CC=x86_64-w64-mingw32-gcc
WINDRES=x86_64-w64-mingw32-windres
WINFLAGS="-O2 -std=c11 -municode -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -DUNICODE -D_UNICODE -static -s"

echo "== resources"
$WINDRES -I src/gui/res -I src/jabmenu -i src/gui/res/app.rc -o build/app_res.o

echo "== ChannelPacker.exe (GUI)"
$CC $WINFLAGS $WARN -mwindows -o build/ChannelPacker.exe \
    src/gui/main.c src/gui/shell.c src/jabmenu/jabmenu.c $CORE src/core/cp_wic.c build/app_res.o \
    -lcomctl32 -lcomdlg32 -lshell32 -lshlwapi -lole32 -luuid -lwindowscodecs -lgdi32 -luser32 -ladvapi32

echo "== chpack.exe (CLI)"
$CC ${WINFLAGS/-municode/} $WARN -o build/chpack.exe \
    src/cli/chpack.c $CORE src/core/cp_wic.c \
    -lshell32 -lole32 -luuid -lwindowscodecs

echo "== chpack (native, for tests)"
gcc -O2 -std=c99 -D_POSIX_C_SOURCE=200809L $WARN -o build/chpack src/cli/chpack.c $CORE -lm

ls -la build/*.exe build/chpack

if [[ "${1:-}" == "test" ]]; then
    python3 tests/run_tests.py build/chpack
fi
