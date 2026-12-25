#!/bin/sh
# Builds and runs the leaderboard tests on Linux or macOS (needs only a C++14 compiler; no Mbed TLS):
#   sh Source/Project64-core/N64System/Netplay/Tests/run_score_tests.sh
# The netplay files include "stdafx.h" from their own folder, so they are
# linked into a scratch folder next to this folder's stand-in stdafx.h.
# "run_score_tests.sh make-sample FILE" writes a sample journal in the
# current format (how Tests/ScoreSamples/scores-format1.journal was made).
set -e
Here=$(cd "$(dirname "$0")" && pwd)
Src=$(dirname "$Here")
Work=$(mktemp -d)
trap 'rm -rf "$Work"' EXIT
for f in NetplayMatch NetplaySocket NetplayScoreBoards NetplayScoreStore NetplayScoreServer NetplayScoreClient NetplayScoreService NetplayNameFilter; do
    ln -s "$Src/$f.cpp" "$Work/$f.cpp"
    ln -s "$Src/$f.h" "$Work/$f.h"
done
for f in NetplayWire.h NetplaySha256.h NetplayScoreWire.h; do
    ln -s "$Src/$f" "$Work/$f"
done
ln -s "$Here/stdafx.h" "$Work/stdafx.h"
ln -s "$Here/NetplayScoreTest.cpp" "$Work/NetplayScoreTest.cpp"
${CXX:-g++} -std=c++14 -O2 -Wall -Wextra -pthread -I"$Work" "$Work"/*.cpp -o "$Work/netplay_score_test"
NETPLAY_SCORE_SAMPLES="$Here/ScoreSamples" "$Work/netplay_score_test" "$@"
