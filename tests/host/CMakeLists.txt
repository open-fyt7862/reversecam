# cmake -S tests/host -B /tmp/reversecam-cmake && cmake --build /tmp/reversecam-cmake && ctest --test-dir /tmp/reversecam-cmake --output-on-failure
cmake_minimum_required(VERSION 3.16)
project(reversecam_host_tests CXX)

# REVERSECAM_SANITIZE: "address" (ASan + UBSan, default), "thread" (TSan) or "none".
set(REVERSECAM_SANITIZE "address" CACHE STRING "address | thread | none")
if(REVERSECAM_SANITIZE STREQUAL "address")
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
  add_link_options(-fsanitize=address,undefined)
elseif(REVERSECAM_SANITIZE STREQUAL "thread")
  add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
  add_link_options(-fsanitize=thread)
endif()

add_subdirectory(../.. reversecam_core)

add_executable(reversecam_host_tests
  main.cpp
  test_state_machine.cpp
  test_frames.cpp
  test_config.cpp
  test_settings.cpp
  test_view.cpp
  test_integration.cpp
  test_review.cpp
)
target_include_directories(reversecam_host_tests PRIVATE .)
target_link_libraries(reversecam_host_tests PRIVATE reversecam_core)
target_compile_options(reversecam_host_tests PRIVATE ${REVERSECAM_WARNINGS})

enable_testing()
add_test(NAME reversecam_host_tests COMMAND reversecam_host_tests)
