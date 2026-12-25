#!/bin/sh
# Builds and runs the nickname filter tests on Linux or macOS (needs only a C++14 compiler):
#   sh Source/Project64-core/N64System/Netplay/Tests/run_name_filter_tests.sh
#
# The must-allow lists are in the test file. The must-block cases are made at run time from the
# readable master list, which is kept in the private project files and never in the repository.
# To run them too:
#   NAME_FILTER_MASTER_LIST=/path/to/name-filter-master-list.txt sh .../run_name_filter_tests.sh
# Without the variable that part is skipped, and the output says so.
set -e
Here=$(cd "$(dirname "$0")" && pwd)
Src=$(dirname "$Here")
Work=$(mktemp -d)
trap 'rm -rf "$Work"' EXIT
${CXX:-g++} -std=c++14 -O2 -Wall -Wextra -I"$Src" "$Here/NetplayNameFilterTest.cpp" "$Src/NetplayNameFilter.cpp" -o "$Work/name_filter_test"
"$Work/name_filter_test" "$@"
