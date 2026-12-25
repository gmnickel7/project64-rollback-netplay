#!/bin/sh
# Builds and runs the leaderboard soak test (Linux, about three minutes):
#   sh Source/Project64-core/N64System/Netplay/Tests/run_score_soak_tests.sh
# It starts the real server program again and again on free loopback ports
# and compares its boards with a second, independent scorer. Needs g++, git
# and gzip; no network. As root it also tries a full and a read-only disk.
#   SOAK_RESULTS=50000   more random matches (default 4000)
#   SOAK_CRASHES=200     more kills while writing (default 24)
#   SOAK_SEED=7          other random numbers
#   SOAK_KEEP=1          keep the scratch folder (its path is printed)
#   ... run_score_soak_tests.sh BD    only these phases (letters A to G)
set -e
Here=$(cd "$(dirname "$0")" && pwd)
Root=$(cd "$Here/../../../../.." && pwd)
Work=$(mktemp -d)
finish() {
    grep -q " $Work" /proc/mounts && umount "$Work"/run/*-small-disk 2>/dev/null
    if [ -n "$SOAK_KEEP" ]; then echo "Kept: $Work"; else rm -rf "$Work"; fi
}
trap finish EXIT
trap 'exit 130' INT TERM

# Copies of just what the server is built from, so the repository's own
# folder (and its board table) stays untouched
NetPath=Source/Project64-core/N64System/Netplay
for Copy in now next asan; do
    mkdir -p "$Work/$Copy/$NetPath/Tests" "$Work/$Copy/Source/NetplayServer"
    cp "$Root/$NetPath"/*.cpp "$Root/$NetPath"/*.h "$Work/$Copy/$NetPath/"
    cp "$Here/stdafx.h" "$Work/$Copy/$NetPath/Tests/"
    cp "$Root/Source/NetplayServer/NetplayServer.cpp" "$Root/Source/NetplayServer/build.sh" "$Work/$Copy/Source/NetplayServer/"
done
# The made-up next version: an eleventh board, a higher app version and
# another matchmaking protocol number
Next=$Work/next/$NetPath
sed -i 's/^\( *\){Game_MinigameMaster64, 10, .*$/&\n\1{Game_MinigameMaster64, 11, "Soak Test Board", 1, true, 0, 500, 1, 30 * TicksPerSecond},/' "$Next/NetplayScoreBoards.cpp"
grep -q 'Soak Test Board' "$Next/NetplayScoreBoards.cpp"
sed -i 's/ProtocolVersion = [0-9]*/ProtocolVersion = 99/' "$Next/NetplayLink.h"
grep -q 'ProtocolVersion = 99' "$Next/NetplayLink.h"
sed -i 's/^    Version = [0-9]*,/    Version = 99,/' "$Next/NetplayMatch.h"
grep -q '^    Version = 99,' "$Next/NetplayMatch.h"

echo "Building..."
Build=Source/NetplayServer/build.sh
sh "$Work/now/$Build" > "$Work/now.txt" 2>&1 & A=$!
sh "$Work/next/$Build" > "$Work/next.txt" 2>&1 & B=$!
CXX="${CXX:-g++} -g -fsanitize=address,undefined -fno-omit-frame-pointer" sh "$Work/asan/$Build" > "$Work/asan.txt" 2>&1 & C=$!
wait $A || { cat "$Work/now.txt"; exit 1; }
wait $B || { cat "$Work/next.txt"; exit 1; }
wait $C || { cat "$Work/asan.txt"; exit 1; }
${CXX:-g++} -std=c++14 -O2 -Wall -Wextra -shared -fPIC "$Here/NetplayScoreSoakShim.cpp" -o "$Work/shim.so" -ldl

mkdir "$Work/test" "$Work/run"
for f in NetplayMatch NetplaySocket NetplayScoreBoards NetplayScoreClient NetplayScoreService; do
    ln -s "$Root/$NetPath/$f.cpp" "$Work/test/$f.cpp"
    ln -s "$Root/$NetPath/$f.h" "$Work/test/$f.h"
done
for f in NetplayWire.h NetplaySha256.h NetplayScoreWire.h; do
    ln -s "$Root/$NetPath/$f" "$Work/test/$f"
done
ln -s "$Here/stdafx.h" "$Work/test/stdafx.h"
ln -s "$Here/NetplayScoreSoakTest.cpp" "$Work/test/NetplayScoreSoakTest.cpp"
${CXX:-g++} -std=c++14 -O2 -Wall -Wextra -pthread -I"$Work/test" "$Work/test"/*.cpp -o "$Work/soak_test"

NETPLAY_SOAK_SERVER="$Work/now/Source/NetplayServer/netplay-server" \
    NETPLAY_SOAK_NEXT="$Work/next/Source/NetplayServer/netplay-server" \
    NETPLAY_SOAK_ASAN="$Work/asan/Source/NetplayServer/netplay-server" \
    NETPLAY_SOAK_SHIM="$Work/shim.so" NETPLAY_SOAK_OPS="$Root/Source/NetplayServer" NETPLAY_SOAK_DIR="$Work/run" \
    "$Work/soak_test" "$@"
