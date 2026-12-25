#!/bin/sh
# Builds and runs the whole-match high score tests on Linux (no Project64
# needed): simulated netplay matches whose scores come out of rolled-back
# game memory and go to a real leaderboard server on this PC.
#   sh Source/Project64-core/N64System/Netplay/Tests/run_score_match_tests.sh
#   sh .../run_score_match_tests.sh four-lag rejoin      only these cases
#   sh .../run_score_match_tests.sh list                 the case names
#   JOBS=2 sh .../run_score_match_tests.sh               cases at once (default 8; they mostly wait for the simulated network)
#   KEEP_LOGS=DIR sh .../run_score_match_tests.sh        keep every case's output
#
# The lines of NetplayDriver.cpp that turn a finished minigame into a report
# are not copied into the test: they are cut out of that file here and
# compiled as they are, so the test cannot drift away from the app.
set -e
Here=$(cd "$(dirname "$0")" && pwd)
Src=$(dirname "$Here")
Work=$(mktemp -d)
trap 'rm -rf "$Work"' EXIT
for f in NetplayDtls NetplayInputs NetplayLink NetplayMatch NetplayLoop NetplaySession NetplaySocket \
    NetplayScoreReader NetplayScoreOverlay NetplayHighScores NetplayScoreBoards NetplayScoreStore \
    NetplayScoreServer NetplayScoreClient NetplayScoreService NetplayNameFilter; do
    ln -s "$Src/$f.cpp" "$Work/$f.cpp"
    ln -s "$Src/$f.h" "$Work/$f.h"
done
for f in NetplayWire.h NetplaySha256.h NetplayScoreWire.h; do
    ln -s "$Src/$f" "$Work/$f"
done
ln -s "$Here/stdafx.h" "$Work/stdafx.h"
ln -s "$Here/NetplayScoreMatchTest.cpp" "$Work/NetplayScoreMatchTest.cpp"
mkdir "$Work/Project64-plugin-spec"
ln -s "$(cd "$Src/../../.." && pwd)/Project64-plugin-spec/NetplayOverlay.h" "$Work/Project64-plugin-spec/NetplayOverlay.h"

# From the "Global high scores" heading up to the function after OnScoreResult
tr -d '\r' < "$Src/NetplayDriver.cpp" | sed -n '/^\/\/ Global high scores$/,/^void CNetplayDriver::HideScoreOverlay/p' | sed '$d' > "$Work/NetplayDriverScores.inc"
for f in ScoreLogLine TickObserved TicksConfirmed StartScoreServer PumpScoreServer ScoreBackTicks OnScoreResult; do
    grep -q "^void CNetplayDriver::$f(" "$Work/NetplayDriverScores.inc" || {
        echo "NetplayDriver.cpp has changed: $f was not found where this script looks for it"
        exit 1
    }
done

# Mbed TLS (Source/3rdParty/mbedtls), compiled once per run in parallel
Mbed=$(cd "$Src/../../../3rdParty/mbedtls" && pwd)
mkdir "$Work/obj"
ls "$Mbed"/library/*.c | xargs -P 4 -I{} sh -c '${CC:-gcc} -O2 -c -I"$1/include" -I"$1/library" "$2" -o "$3/mbed_$(basename "$2" .c).o"' sh "$Mbed" {} "$Work/obj"
ls "$Work"/*.cpp | xargs -P 4 -I{} sh -c '${CXX:-g++} -std=c++14 -O2 -Wall -Wextra -pthread -I"$1" -I"$2/include" -c "$3" -o "$1/obj/$(basename "$3" .cpp).o"' sh "$Work" "$Mbed" {}
${CXX:-g++} -pthread "$Work"/obj/*.o -o "$Work/score_match_test"

if [ "$1" = list ]; then
    "$Work/score_match_test" list
    exit 0
fi
if [ $# -gt 0 ]; then
    Cases="$*"
else
    Cases=$("$Work/score_match_test" list | sed 's/ .*//')
fi
Logs=${KEEP_LOGS:-$Work/logs}
mkdir -p "$Logs"
Start=$(date +%s)
# The matches mostly wait for the simulated network, so several run at once
echo $Cases | tr ' ' '\n' | xargs -P "${JOBS:-8}" -I{} sh -c '"$1" "$2" > "$3/$2.txt" 2>&1; echo $? > "$3/$2.exit"' sh "$Work/score_match_test" {} "$Logs"
Bad=0
for c in $Cases; do
    cat "$Logs/$c.txt"
    if [ "$(cat "$Logs/$c.exit")" != 0 ]; then
        Bad=$((Bad + 1))
        echo "  ^ case $c FAILED"
    fi
done
echo "$(echo $Cases | wc -w) case(s) in $(($(date +%s) - Start)) s, $Bad failed"
[ $Bad = 0 ]
