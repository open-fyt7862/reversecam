#!/usr/bin/env bash
# Builds and runs the reverse-camera host tests with the system C++ compiler (no CMake needed).
#   ./run_tests.sh                   all tests, ASan + UBSan
#   ./run_tests.sh view_v5           only tests whose name contains "view_v5"
#   SANITIZE=thread ./run_tests.sh   TSan (the thread_* tests are the interesting ones)
#   CXX=g++ SANITIZE=none ./run_tests.sh
# The warning flags match REVERSECAM_WARNINGS in CMakeLists.txt.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
core="$here/../.."
mode="${SANITIZE:-address}"
out="${REVERSECAM_TEST_OUT:-${TMPDIR:-/tmp}/reversecam-host-tests-$mode}"
cxx="${CXX:-c++}"
flags=(-std=c++17 -O1 -g -pthread -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion -Werror)
case "$mode" in
  address|1) flags+=(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all) ;;
  thread) flags+=(-fsanitize=thread -fno-omit-frame-pointer) ;;
  none|0) ;;
  *) echo "SANITIZE must be address, thread or none" >&2; exit 2 ;;
esac

mkdir -p "$out"
"$cxx" "${flags[@]}" -I"$core/hal" -I"$core/view" -I"$here" \
  "$core"/hal/*.cpp "$core"/view/*.cpp "$here"/*.cpp \
  -o "$out/reversecam_host_tests"
"$out/reversecam_host_tests" "$@"
