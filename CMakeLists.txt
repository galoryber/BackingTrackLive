# Copyright 2026 Gary Lobermier. Licensed under the Apache License, Version 2.0.
cmake_minimum_required(VERSION 3.16)
project(BackingTrackLive VERSION 0.1.35 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "" FORCE)
endif()

option(BT_BUILD_TESTS "Build the test suite"        ON)
option(BT_WITH_DEVICE "Build the audio device layer" ON)
option(BT_ENABLE_ASIO "Build ASIO support (needs the Steinberg SDK)" OFF)
option(BT_BUILD_FUZZ  "Build libFuzzer targets"     OFF)
option(BT_SANITIZE    "Build with ASan + UBSan"     OFF)
option(BT_TSAN        "Build with ThreadSanitizer"  OFF)
option(BT_WERROR      "Treat warnings as errors"    ON)

# ---------------------------------------------------------------- warnings
# Link the CRT statically on MSVC so a release .exe runs on a laptop with no
# Visual C++ redistributable installed. The whole point of shipping a binary is
# that the target machine needs nothing.
if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

if(MSVC)
  set(BT_WARN /W4)
  if(BT_WERROR)
    list(APPEND BT_WARN /WX)
  endif()
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
else()
  set(BT_WARN -Wall -Wextra -Wshadow -Wconversion -Wsign-conversion
              -Wpointer-arith -Wstrict-prototypes -Wmissing-prototypes
              -Wcast-qual -Wvla)
  if(BT_WERROR)
    list(APPEND BT_WARN -Werror)
  endif()
endif()

if(BT_SANITIZE AND NOT MSVC)
  add_compile_options(-fsanitize=address,undefined,float-cast-overflow
                      -fno-omit-frame-pointer -g)
  add_link_options(-fsanitize=address,undefined,float-cast-overflow)
endif()

# TSan is the only tool that reliably sees the audio thread racing the UI
# thread. It cannot be combined with ASan.
if(BT_TSAN AND NOT MSVC)
  add_compile_options(-fsanitize=thread -fno-omit-frame-pointer -g)
  add_link_options(-fsanitize=thread)
endif()

# ------------------------------------------------------------------ library
add_library(backtrack STATIC
  src/util/bt_error.c
  src/util/bt_thread.c
  src/json/bt_json.c
  src/audio/bt_wav.c
  src/audio/bt_resample.c
  src/audio/bt_peaks.c
  src/audio/bt_audio.c
  src/audio/bt_dr_impl.c
  src/model/bt_model.c
  src/model/bt_model_json.c
  src/model/bt_lightshow.c
  src/model/bt_model_write.c
  src/model/bt_validate.c
  src/model/bt_demo.c
  src/engine/bt_engine.c
  src/player/bt_player.c
  src/player/bt_loader.c
)
target_include_directories(backtrack
  PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/dr_libs)

# Vendored decoders are held to their own standards, not ours. Silencing them
# here keeps -Werror strict across every line of code we actually wrote.
if(MSVC)
  set(BT_VENDOR_QUIET /W0)
else()
  set(BT_VENDOR_QUIET -w)
endif()
set_source_files_properties(src/audio/bt_dr_impl.c PROPERTIES COMPILE_OPTIONS "${BT_VENDOR_QUIET}")
target_compile_options(backtrack PRIVATE ${BT_WARN})

if(NOT MSVC)
  find_library(BT_LIBM m)
  if(BT_LIBM)
    target_link_libraries(backtrack PUBLIC ${BT_LIBM})
  endif()
endif()

# Threads, not an audio backend: libbacktrack still has no device dependency.
find_package(Threads REQUIRED)
target_link_libraries(backtrack PUBLIC Threads::Threads)

# ------------------------------------------------------------------- tools
add_executable(btrender tools/btrender.c)
target_link_libraries(btrender PRIVATE backtrack)
target_compile_options(btrender PRIVATE ${BT_WARN})

add_executable(btcheck tools/btcheck.c)
target_link_libraries(btcheck PRIVATE backtrack)
target_compile_options(btcheck PRIVATE ${BT_WARN})

# ------------------------------------------------------------------- tests
if(BT_BUILD_TESTS)
  enable_testing()

  set(BT_TESTS test_json test_wav test_tempo test_model test_engine test_golden test_resample test_player test_audio test_soak test_write test_validate test_peaks test_demo test_lightshow)
  foreach(t ${BT_TESTS})
    add_executable(${t} tests/${t}.c)
    target_link_libraries(${t} PRIVATE backtrack)
    target_include_directories(${t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(${t} PRIVATE ${BT_WARN})
    add_test(NAME ${t} COMMAND ${t})
  endforeach()

  target_compile_definitions(test_audio PRIVATE
    BT_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
  target_compile_definitions(test_write PRIVATE
    BT_EXAMPLE_SETLIST="${CMAKE_CURRENT_SOURCE_DIR}/examples/setlist/setlist.json")

  # Threaded tests need pthreads and are POSIX-only for now; the behaviour
  # they cover is platform-independent, and Windows CI still runs everything
  # else.
  if(NOT WIN32)
    add_executable(test_concurrency tests/test_concurrency.c)
    target_link_libraries(test_concurrency PRIVATE backtrack Threads::Threads)
    target_include_directories(test_concurrency PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(test_concurrency PRIVATE ${BT_WARN})
    add_test(NAME test_concurrency COMMAND test_concurrency)
  endif()

  # Two tests wrap the allocator at link time with -Wl,--wrap. That is a GNU
  # ld / lld feature: Apple's linker rejects it outright with "unknown
  # options: --wrap=malloc", and MSVC has no equivalent. What they verify is
  # platform-independent, so building them on Linux alone is sufficient
  # coverage - but they must not be built where they cannot link.
  if(NOT MSVC AND NOT APPLE)
    add_executable(test_rtsafe tests/test_rtsafe.c)
    target_link_libraries(test_rtsafe PRIVATE backtrack)
    target_include_directories(test_rtsafe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(test_rtsafe PRIVATE ${BT_WARN})
    target_link_options(test_rtsafe PRIVATE
      -Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=free)
    add_test(NAME test_rtsafe COMMAND test_rtsafe)

    add_executable(test_allocfail tests/test_allocfail.c)
    target_link_libraries(test_allocfail PRIVATE backtrack)
    target_include_directories(test_allocfail PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(test_allocfail PRIVATE ${BT_WARN})
    target_link_options(test_allocfail PRIVATE
      -Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=free)
    add_test(NAME test_allocfail COMMAND test_allocfail)
  endif()

  # UBSan prints and carries on. A test could report "runtime error: ..." on
  # every run and still be recorded as passing, which means the diagnostic
  # went somewhere nobody was looking - the same way the Actions page did.
  # Make it fatal: undefined behaviour should fail a run exactly as a wrong
  # answer does.
  if(BT_SANITIZE)
    get_property(bt_all_tests DIRECTORY PROPERTY TESTS)
    set_tests_properties(${bt_all_tests} PROPERTIES ENVIRONMENT
      "UBSAN_OPTIONS=halt_on_error=1:abort_on_error=1:print_stacktrace=1")
  endif()
endif()

# -------------------------------------------------------------------- fuzz
if(BT_BUILD_FUZZ)
  foreach(f fuzz_json fuzz_wav fuzz_setlist fuzz_audio)
    add_executable(${f} fuzz/${f}.c)
    target_link_libraries(${f} PRIVATE backtrack)
    target_compile_options(${f} PRIVATE -fsanitize=fuzzer,address,undefined -g)
    target_link_options(${f}    PRIVATE -fsanitize=fuzzer,address,undefined)
  endforeach()
endif()

# ---------------------------------------------------------------- device
#
# Kept as a SEPARATE target on purpose. libbacktrack has no platform or device
# dependency at all, which is what lets the entire engine be tested on Linux
# against a Windows target. Nothing in tests/ links this.
if(BT_WITH_DEVICE)
  include(FetchContent)

  # Pinned to a master commit rather than v19.7.0: that release is from 2021
  # and declares cmake_minimum_required(VERSION 2.8), which CMake 4 refuses
  # outright. Master requires 3.10 and carries five years of fixes, including
  # to the Windows backends this project depends on.
  set(PA_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
  set(PA_BUILD_TESTS       OFF CACHE BOOL "" FORCE)
  set(PA_BUILD_EXAMPLES    OFF CACHE BOOL "" FORCE)

  if(BT_ENABLE_ASIO)
    # The SDK is never in this repository - see docs/asio.md. Supply it out of
    # band and point ASIOSDK_PATH_HINT at it.
    set(PA_USE_ASIO ON CACHE BOOL "" FORCE)
  endif()

  FetchContent_Declare(portaudio
    GIT_REPOSITORY https://github.com/PortAudio/portaudio.git
    GIT_TAG        17967f32de95f2179e7f7caa9632a79c5d59a2ea
    GIT_SHALLOW    OFF
  )
  FetchContent_MakeAvailable(portaudio)

  add_library(backtrack_device STATIC src/device/bt_device_pa.c)
  target_include_directories(backtrack_device
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_link_libraries(backtrack_device PUBLIC backtrack PRIVATE portaudio)
  target_compile_options(backtrack_device PRIVATE ${BT_WARN})

  add_executable(btplay tools/btplay.c)
  target_link_libraries(btplay PRIVATE backtrack_device)
  target_compile_options(btplay PRIVATE ${BT_WARN})
endif()

# ----------------------------------------------------------------- midi out
#
# Its own library, Windows only, for the same reason the device layer is
# separate: libbacktrack has no platform dependency and nothing in tests/
# links either of them. This exists to drive a lighting desk - QLC+ over a
# loopMIDI port - and is output only.
if(WIN32)
  add_library(backtrack_midi STATIC src/midi/bt_midi_win.c)
  target_include_directories(backtrack_midi
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_link_libraries(backtrack_midi PUBLIC backtrack PRIVATE winmm)
  target_compile_options(backtrack_midi PRIVATE ${BT_WARN})

  add_executable(btmidi tools/btmidi.c)
  target_link_libraries(btmidi PRIVATE backtrack_midi)
  target_compile_options(btmidi PRIVATE ${BT_WARN})
endif()

# ------------------------------------------------------------------- ui
#
# The stage UI. Windows-only for now: it renders with D3D11, which is the
# only path that works on a machine with no GPU (WARP is a complete software
# rasteriser, where Windows' own OpenGL stops at 1.1). The UI code itself is
# backend-agnostic ImGui, so a GL backend for macOS/Linux is additive later.
#
# This target is C++ because Dear ImGui is C++. Everything it talks to -
# libbacktrack - is still pure C, and nothing here leaks back into the
# library.
option(BT_BUILD_UI "Build the stage UI (Windows/D3D11)" OFF)

if(BT_BUILD_UI)
  if(NOT WIN32)
    message(FATAL_ERROR "BT_BUILD_UI currently requires Windows (D3D11 backend)")
  endif()
  # The UI plays audio. Taking a device.json and then not opening a device is
  # the behaviour this requirement exists to prevent.
  if(NOT BT_WITH_DEVICE)
    message(FATAL_ERROR "BT_BUILD_UI requires BT_WITH_DEVICE=ON")
  endif()
  enable_language(CXX)
  set(CMAKE_CXX_STANDARD 17)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)

  include(FetchContent)
  FetchContent_Declare(imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG        f1cc2ae15e53a861a874c3034aae6798fde194ab  # v1.92.9b
    GIT_SHALLOW    OFF)
  FetchContent_MakeAvailable(imgui)

  add_library(imgui_d3d11 STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp)
  target_include_directories(imgui_d3d11 PUBLIC
    ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
  target_link_libraries(imgui_d3d11 PUBLIC d3d11 dxgi d3dcompiler)
  # Vendored: held to its own standards, not ours.
  if(MSVC)
    target_compile_options(imgui_d3d11 PRIVATE /W0)
  endif()

  # The thing a user double-clicks is named after the product, not after the
  # build target: "btui.exe" in a folder of four executables tells nobody
  # which one to run. The icon and version block ride along in the .rc.
  add_executable(btui
    ui/btui_main.cpp ui/bt_ui_screens.cpp ui/bt_ui_edit.cpp ui/bt_ui_start.cpp)
  if(WIN32)
    # The icon and the version Explorer shows. Generated so the version
    # follows project() above rather than being bumped by hand, which it was
    # not: 0.1.22 shipped claiming to be 0.1.7.
    set(BT_VER_MAJOR ${PROJECT_VERSION_MAJOR})
    set(BT_VER_MINOR ${PROJECT_VERSION_MINOR})
    set(BT_VER_PATCH ${PROJECT_VERSION_PATCH})
    configure_file(${CMAKE_CURRENT_SOURCE_DIR}/ui/res/btlive.rc.in
                   ${CMAKE_CURRENT_BINARY_DIR}/btlive.rc @ONLY)
    # The .ico is referenced by a bare name, so the resource compiler needs to
    # be told where to find it from the build directory.
    target_sources(btui PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/btlive.rc)
    set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/btlive.rc
        PROPERTIES COMPILE_FLAGS "/I\"${CMAKE_CURRENT_SOURCE_DIR}/ui/res\"")
    # A windowed subsystem, so double-clicking opens the UI and nothing else.
    # It used to build as a console app, which meant a black terminal window
    # alongside the program for the whole show. Keeping main() as the entry
    # point rather than writing a WinMain means the --shot and --help paths
    # are untouched; see attach_console_if_launched_from_one() for how they
    # still print.
    set_target_properties(btui PROPERTIES
      OUTPUT_NAME "BackingTrackLive"
      WIN32_EXECUTABLE TRUE)
    if(MSVC)
      target_link_options(btui PRIVATE "/ENTRY:mainCRTStartup")
    endif()
  endif()
  target_link_libraries(btui PRIVATE backtrack backtrack_device imgui_d3d11)
  # Lighting cues go out over MIDI. The target only exists on Windows, which
  # is also the only platform the UI builds on.
  if(TARGET backtrack_midi)
    target_link_libraries(btui PRIVATE backtrack_midi)
  endif()
  target_include_directories(btui PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/ui)
endif()
