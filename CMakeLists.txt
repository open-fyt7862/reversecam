# Host build of the portable reverse-camera core (no Android, no binder, no device nodes). The Android build will
# use Android.bp instead; see README.md.
cmake_minimum_required(VERSION 3.16)
project(reversecam_core CXX)

add_library(reversecam_core STATIC
  hal/FlatJson.cpp
  hal/Config.cpp
  hal/GpioRequest.cpp
  hal/Settings.cpp
  hal/EventLog.cpp
  hal/FrameValidator.cpp
  hal/FramePool.cpp
  hal/FramePath.cpp
  hal/StateMachine.cpp
  view/PowerRequest.cpp
  view/ConsumerWatchdog.cpp
  view/RvSf1.cpp
)
find_package(Threads REQUIRED)
target_link_libraries(reversecam_core PUBLIC Threads::Threads)
target_include_directories(reversecam_core PUBLIC hal view)
target_compile_features(reversecam_core PUBLIC cxx_std_17)
# One warning set for the core and its tests (also used by tests/host/run_tests.sh).
set(REVERSECAM_WARNINGS -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion -Werror
    CACHE INTERNAL "reversecam warning flags")
target_compile_options(reversecam_core PRIVATE ${REVERSECAM_WARNINGS})
