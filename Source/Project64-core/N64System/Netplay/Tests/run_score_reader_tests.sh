#!/bin/sh
# Builds and runs the high-score reader, result-screen list and owner tests
# on Linux or macOS (no Project64 needed):
#   sh Source/Project64-core/N64System/Netplay/Tests/run_score_reader_tests.sh
# The netplay files include "stdafx.h" from their own folder, so they are
# linked into a scratch folder next to this folder's stand-in stdafx.h.
set -e
Here=$(cd "$(dirname "$0")" && pwd)
Src=$(dirname "$Here")
Source=$(cd "$Src/../../.." && pwd) # for <Project64-plugin-spec/NetplayOverlay.h>
Work=$(mktemp -d)
trap 'rm -rf "$Work"' EXIT
for f in NetplayScoreReader NetplayScoreOverlay NetplayHighScores NetplayScoreBoards; do
    ln -s "$Src/$f.cpp" "$Work/$f.cpp"
    ln -s "$Src/$f.h" "$Work/$f.h"
done
ln -s "$Src/NetplaySha256.h" "$Work/NetplaySha256.h"
ln -s "$Here/stdafx.h" "$Work/stdafx.h"
ln -s "$Here/NetplayScoreReaderTest.cpp" "$Work/NetplayScoreReaderTest.cpp"
mkdir "$Work/Project64-plugin-spec"
ln -s "$Source/Project64-plugin-spec/NetplayOverlay.h" "$Work/Project64-plugin-spec/NetplayOverlay.h"
${CXX:-g++} -std=c++14 -O2 -Wall -Wextra -pthread -I"$Work" "$Work"/*.cpp -o "$Work/score_reader_test"
"$Work/score_reader_test" "$@"
