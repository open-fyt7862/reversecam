#!/usr/bin/env bash
# Host tests for the Android-facing reverse-camera wrappers: the portable parts of android/
# (common/, hal/*.cpp, view/*.cpp) built with the tested core, plus the static checks of the Android-only files.
#   ./run_tests.sh                   all C++ tests (ASan + UBSan) and the static checks
#   ./run_tests.sh view_             only C++ tests whose name contains "view_"
#   SANITIZE=thread ./run_tests.sh   TSan (the thread_* tests matter here)
# EpollLoop.cpp and everything under */android/ need Linux/AOSP headers and are only checked statically.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
core="$here/../.."
wrap="$core/android"
coretests="$here/../host"
mode="${SANITIZE:-address}"
out="${REVERSECAM_TEST_OUT:-${TMPDIR:-/tmp}/reversecam-android-tests-$mode}"
cxx="${CXX:-c++}"
flags=(-std=c++17 -O1 -g -pthread -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion -Werror)
case "$mode" in
  address|1) flags+=(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all) ;;
  thread) flags+=(-fsanitize=thread -fno-omit-frame-pointer) ;;
  none|0) ;;
  *) echo "SANITIZE must be address, thread or none" >&2; exit 2 ;;
esac

portable=(
  "$wrap"/common/CallerAuth.cpp "$wrap"/common/TaskQueue.cpp "$wrap"/common/CallQueue.cpp "$wrap"/common/FdWatch.cpp
  "$wrap"/hal/CaptureWorker.cpp "$wrap"/hal/GpioCdev.cpp "$wrap"/hal/HalGlue.cpp "$wrap"/hal/HalMain.cpp
  "$wrap"/hal/ServiceCore.cpp "$wrap"/hal/SysfsInputs.cpp
  "$wrap"/view/ViewController.cpp "$wrap"/view/ViewMain.cpp
)

mkdir -p "$out"
"$cxx" "${flags[@]}" -I"$core/hal" -I"$core/view" -I"$wrap/common" -I"$wrap/hal" -I"$wrap/view" \
  -I"$coretests" -I"$here" \
  "$core"/hal/*.cpp "$core"/view/*.cpp "${portable[@]}" "$coretests/main.cpp" "$here"/test_*.cpp \
  -o "$out/reversecam_android_tests"
"$out/reversecam_android_tests" "$@"

if [ $# -eq 0 ]; then
  PYTHONDONTWRITEBYTECODE=1 python3 "$here/test_static.py"
fi
