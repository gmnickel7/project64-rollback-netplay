#!/bin/sh
# Offline check of the netplay high-score text (no Windows, no graphics card needed).
#
#   ./run_tests.sh                      build and run the checks
#   ./run_tests.sh <design folder> <output folder>
#                                       also paint the samples over the captures in <design folder>
#                                       (the folder that holds captures/ and captures-gliden64/);
#                                       needs python3 with Pillow and numpy
set -e
here=$(cd "$(dirname "$0")" && pwd)
work=${TMPDIR:-/tmp}/netplay-overlay-test
mkdir -p "$work/dump"
rm -f "$work"/dump/*
${CXX:-g++} -std=c++14 -Wall -Wextra -Werror -O1 -o "$work/overlay_dump" \
    "$here/overlay_dump.cpp" "$here/../NetplayOverlayLayout.cpp" "$here/../NetplayOverlayFontData.cpp"
"$work/overlay_dump" "$work/dump"
if [ -n "$2" ]; then
    python3 "$here/composite.py" "$work/dump" "$1" "$2"
fi
