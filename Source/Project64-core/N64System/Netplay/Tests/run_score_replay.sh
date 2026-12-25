#!/bin/sh
# Replays recordings of the real game's memory through the score reader
# (Linux; see NetplayScoreReplay.cpp for what a recording is and how to make one):
#   sh Source/Project64-core/N64System/Netplay/Tests/run_score_replay.sh TRACE...
#   RECORDER=trace.so sh .../run_score_replay.sh     builds the recording library instead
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
ln -s "$Here/NetplayScoreReplay.cpp" "$Work/NetplayScoreReplay.cpp"
if [ -n "$RECORDER" ]; then
    ${CXX:-g++} -std=c++14 -O2 -Wall -Wextra -pthread -shared -fPIC -DSCORE_TRACE_RECORDER -I"$Work" -I"$Source" "$Work"/*.cpp -o "$RECORDER"
    exit 0
fi
${CXX:-g++} -std=c++14 -O2 -Wall -Wextra -pthread -I"$Work" -I"$Source" "$Work"/*.cpp -o "$Work/score_replay"
"$Work/score_replay" "$@"
