cmake_minimum_required(VERSION 3.16)
project(StemStudioLiveEngine CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(PORTAUDIO REQUIRED IMPORTED_TARGET portaudio-2.0)
pkg_check_modules(SAMPLERATE REQUIRED IMPORTED_TARGET samplerate)
pkg_check_modules(RUBBERBAND IMPORTED_TARGET rubberband)
find_package(Threads REQUIRED)

add_compile_options(-Wall -Wextra -Wno-unused-parameter)

add_library(stemlive_core STATIC
  src/wav.cpp
  src/audio_set.cpp
  src/engine.cpp
  src/recorder.cpp
  src/control.cpp
  src/device.cpp
)
target_include_directories(stemlive_core PUBLIC src)
target_link_libraries(stemlive_core PUBLIC PkgConfig::PORTAUDIO PkgConfig::SAMPLERATE Threads::Threads)

add_executable(stemlive-engine src/main.cpp)
target_link_libraries(stemlive-engine PRIVATE stemlive_core)

# Test helpers: synthetic stems, loop/seam/take/dropout checks.
add_executable(stemlive-tools tools/stemlive_tools.cpp)
target_link_libraries(stemlive-tools PRIVATE stemlive_core)

# Slowed practice versions (needs Rubber Band 3: pacman -S rubberband).
if(RUBBERBAND_FOUND)
  add_executable(stemlive-stretch tools/stemlive_stretch.cpp)
  target_link_libraries(stemlive-stretch PRIVATE stemlive_core PkgConfig::RUBBERBAND)
else()
  message(WARNING "Rubber Band not found: stemlive-stretch (75% practice versions) will not be built")
endif()

enable_testing()
add_executable(engine_tests tests/engine_tests.cpp)
target_link_libraries(engine_tests PRIVATE stemlive_core)
add_test(NAME engine_tests COMMAND engine_tests)
