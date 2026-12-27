cmake_minimum_required(VERSION 3.20)

project(ECWSynthCpp LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" ECW_SYSTEM_PROCESSOR_LOWER)
set(ECW_IS_X86 OFF)
if(ECW_SYSTEM_PROCESSOR_LOWER MATCHES "^(i[3-6]86|x86|x86_64|amd64)$")
    set(ECW_IS_X86 ON)
endif()
if(WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 4)
    set(ECW_IS_X86 ON)
endif()
option(ECWSYNTH_ENABLE_LTO "Enable interprocedural optimization for Release builds when supported" ON)
option(ECWSYNTH_BUILD_WORKER
    "Build/use the 32-bit native worker on x86 targets (OFF selects direct compiled CTAUD9X)" ON)

set(ECW_COMPILED_DIRECT OFF)
if(ECW_SYSTEM_PROCESSOR_LOWER MATCHES "^(arm|arm64|aarch64|armv)")
    set(ECW_COMPILED_DIRECT ON)
elseif(APPLE OR (NOT WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 4))
    set(ECW_COMPILED_DIRECT ON)
endif()
if(ECW_IS_X86 AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND NOT ECWSYNTH_BUILD_WORKER)
    set(ECW_COMPILED_DIRECT ON)
endif()
if(ECWSYNTH_ENABLE_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT ECW_IPO_SUPPORTED OUTPUT ECW_IPO_OUTPUT LANGUAGES CXX)
    if(ECW_IPO_SUPPORTED)
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_MINSIZEREL TRUE)
    else()
        message(STATUS "LTO unavailable: ${ECW_IPO_OUTPUT}")
    endif()
endif()

# Release builds prioritize both playback throughput and binary size:
# -O3 for hot synth/audio paths, section GC + LTO to remove unused code,
# and stripped shared/executable outputs. Frame pointers stay enabled only in
# debug builds.
set(ECW_OPTIMIZATION_OPTIONS
    "$<$<CONFIG:Release>:-O3>"
    "$<$<CONFIG:MinSizeRel>:-Os>"
    "$<$<CONFIG:Debug>:-O2>"
    "$<$<CONFIG:Debug>:-fno-omit-frame-pointer>"
)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    list(APPEND ECW_OPTIMIZATION_OPTIONS -O2 -fno-omit-frame-pointer)
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    list(APPEND ECW_OPTIMIZATION_OPTIONS -ffunction-sections -fdata-sections)
endif()
if(ECW_IS_X86)
    # Keep CI/release binaries on the oldest x86 ISA supported by these targets:
    # x86-64 for 64-bit builds and i686 for 32-bit Windows/Linux. Toolchains or
    # distributions whose default is newer (for example x86-64-v3) would otherwise
    # produce binaries that fail on older CPUs with glibc's "CPU ISA level is lower
    # than required" error.
    if(CMAKE_SIZEOF_VOID_P EQUAL 8)
        list(APPEND ECW_OPTIMIZATION_OPTIONS -march=x86-64 -mtune=generic)
    else()
        list(APPEND ECW_OPTIMIZATION_OPTIONS -march=i686 -mtune=generic)
    endif()
endif()
set(ECW_NATIVE_OPTIONS ${ECW_OPTIMIZATION_OPTIONS})
if(ECW_IS_X86)
    list(APPEND ECW_NATIVE_OPTIONS -mstackrealign)
endif()

function(ecw_apply_release_link_options target)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        if(APPLE)
            target_link_options(${target} PRIVATE
                "$<$<OR:$<CONFIG:Release>,$<CONFIG:MinSizeRel>>:-Wl,-dead_strip>"
                "$<$<OR:$<CONFIG:Release>,$<CONFIG:MinSizeRel>>:-Wl,-x>"
            )
        else()
            target_link_options(${target} PRIVATE
                "$<$<OR:$<CONFIG:Release>,$<CONFIG:MinSizeRel>>:-Wl,--gc-sections>"
                "$<$<OR:$<CONFIG:Release>,$<CONFIG:MinSizeRel>>:-Wl,-s>"
            )
        endif()
    endif()
endfunction()
set(ECW_BIN_DIR "${CMAKE_BINARY_DIR}/bin")

if(WIN32)
    add_compile_definitions(NOMINMAX)
endif()

# The Creative driver code is 32-bit x86 Windows code. A 32-bit Windows build
# links it directly into the CLI and VST2; 64-bit x86 Windows/Linux CLI builds
# use the worker process. ARM targets (and macOS) cannot execute the original
# 32-bit x86 driver images/worker and use the compiled CTAUD9X reconstruction
# directly. VST2 is built for Windows (PE32/PE32+), not Linux/macOS.
if(WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 4)
    enable_language(ASM)
    add_library(ecw_synth_core STATIC
        native/src/image_loader.cpp
        native/src/synth_core.cpp
        native/src/vxd_compiled.cpp
        native/src/x86_helpers.S
    )
    target_include_directories(ecw_synth_core PUBLIC native/src)
    # The original VxD renderer runs the x87 unit in 24-bit (single) precision;
    # SSE matches that per-operation rounding and avoids 80-bit x87 drift.
    if(ECW_IS_X86)
        set_source_files_properties(native/src/vxd_compiled.cpp PROPERTIES
            COMPILE_OPTIONS "-msse2;-mfpmath=sse")
    endif()
    target_compile_options(ecw_synth_core PRIVATE ${ECW_NATIVE_OPTIONS})

    if(ECWSYNTH_BUILD_WORKER)
        add_executable(ecwsynth-worker native/src/worker_main.cpp)
        target_link_libraries(ecwsynth-worker PRIVATE ecw_synth_core shell32)
        target_compile_options(ecwsynth-worker PRIVATE ${ECW_NATIVE_OPTIONS})
        target_link_options(ecwsynth-worker PRIVATE
            -static -static-libgcc -static-libstdc++
            -Wl,--stack,4194304
            -Wl,--disable-dynamicbase,--image-base=0x400000
        )
        set_target_properties(ecwsynth-worker PROPERTIES
            OUTPUT_NAME "ecwsynth-worker"
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/native/bin"
        )
        ecw_apply_release_link_options(ecwsynth-worker)
    else()
        message(STATUS "Native worker excluded; 32-bit CLI/VST2/CLAP use the direct-linked engine")
    endif()
endif()

add_library(ecw_compiled_core STATIC native/src/vxd_compiled.cpp)
target_include_directories(ecw_compiled_core PUBLIC native/src)
target_compile_options(ecw_compiled_core PRIVATE ${ECW_OPTIMIZATION_OPTIONS})
if(NOT WIN32)
    set_target_properties(ecw_compiled_core PROPERTIES
        POSITION_INDEPENDENT_CODE TRUE
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN TRUE
    )
endif()
if(ECW_IS_X86)
    target_compile_options(ecw_compiled_core PRIVATE -msse2 -mfpmath=sse)
endif()

set(ECW_CLI_SOURCES
    cpp/src/cli_main.cpp
    cpp/src/cli_options.cpp
    cpp/src/config.cpp
    cpp/src/platform.cpp
    cpp/src/synth_backend.cpp
    cpp/src/synth_host.cpp
    cpp/src/wav.cpp
    cpp/src/smf.cpp
    cpp/src/audio_resampler.cpp
)

if(WIN32)
    list(APPEND ECW_CLI_SOURCES cpp/src/audio_win.cpp cpp/src/midi_win.cpp)
elseif(APPLE)
    list(APPEND ECW_CLI_SOURCES cpp/src/audio_macos.cpp cpp/src/midi_macos.cpp)
else()
    find_package(PkgConfig QUIET)
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(ALSA QUIET alsa)
    endif()
    if(ALSA_FOUND)
        list(APPEND ECW_CLI_SOURCES cpp/src/audio_alsa.cpp cpp/src/midi_alsa.cpp)
    else()
        message(STATUS "ALSA not found: live MIDI/audio disabled (offline CLI still built)")
        list(APPEND ECW_CLI_SOURCES cpp/src/audio_stub.cpp cpp/src/midi_stub.cpp)
    endif()
endif()

add_executable(ecwsynth ${ECW_CLI_SOURCES})
target_include_directories(ecwsynth PRIVATE native/src cpp/src)
set_target_properties(ecwsynth PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${ECW_BIN_DIR}"
)
target_compile_options(ecwsynth PRIVATE ${ECW_OPTIMIZATION_OPTIONS})

if(WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 4)
    target_compile_definitions(ecwsynth PRIVATE ECW_DIRECT_NATIVE=1)
    target_link_libraries(ecwsynth PRIVATE ecw_synth_core winmm)
    target_compile_options(ecwsynth PRIVATE -mstackrealign)
    target_link_options(ecwsynth PRIVATE
        -static -static-libgcc -static-libstdc++
        -Wl,--stack,4194304
        -Wl,--disable-dynamicbase,--image-base=0x400000
    )
elseif(ECW_COMPILED_DIRECT)
    message(STATUS "Compiled-native CLI build: uses the compiled CTAUD9X engine directly")
    target_compile_definitions(ecwsynth PRIVATE ECW_COMPILED_DIRECT=1)
    target_link_libraries(ecwsynth PRIVATE ecw_compiled_core)
    if(WIN32)
        target_link_libraries(ecwsynth PRIVATE winmm)
        target_link_options(ecwsynth PRIVATE -static-libgcc -static-libstdc++)
    elseif(APPLE)
        target_link_libraries(ecwsynth PRIVATE
            "-framework AudioToolbox"
            "-framework CoreAudio"
            "-framework CoreFoundation"
            "-framework CoreMIDI"
        )
    elseif(ALSA_FOUND)
        target_include_directories(ecwsynth PRIVATE ${ALSA_INCLUDE_DIRS})
        target_link_libraries(ecwsynth PRIVATE ${ALSA_LIBRARIES})
    endif()
    find_package(Threads REQUIRED)
    target_link_libraries(ecwsynth PRIVATE Threads::Threads)
else()
    message(STATUS "64-bit/POSIX CLI build: compiled CTAUD9X engine in-process; mapped VxD/WDM via the 32-bit worker")
    target_link_libraries(ecwsynth PRIVATE ecw_compiled_core)
    if(WIN32)
        target_link_libraries(ecwsynth PRIVATE winmm)
        target_link_options(ecwsynth PRIVATE -static-libgcc -static-libstdc++)
    elseif(APPLE)
        target_link_libraries(ecwsynth PRIVATE
            "-framework AudioToolbox"
            "-framework CoreAudio"
            "-framework CoreFoundation"
            "-framework CoreMIDI"
        )
    elseif(ALSA_FOUND)
        target_include_directories(ecwsynth PRIVATE ${ALSA_INCLUDE_DIRS})
        target_link_libraries(ecwsynth PRIVATE ${ALSA_LIBRARIES})
    endif()
    find_package(Threads REQUIRED)
    target_link_libraries(ecwsynth PRIVATE Threads::Threads)
endif()
ecw_apply_release_link_options(ecwsynth)

if(WIN32)
    add_library(ecwsynth-vst2 MODULE cpp/vst2/plugin.cpp
        cpp/src/config.cpp
        cpp/src/platform.cpp
    )
    target_include_directories(ecwsynth-vst2 PRIVATE cpp/vst2 cpp/src native/src)
    if(CMAKE_SIZEOF_VOID_P EQUAL 4)
        target_link_libraries(ecwsynth-vst2 PRIVATE ecw_synth_core)
    elseif(ECW_COMPILED_DIRECT)
        target_compile_definitions(ecwsynth-vst2 PRIVATE ECW_COMPILED_DIRECT=1)
        target_link_libraries(ecwsynth-vst2 PRIVATE ecw_compiled_core)
    else()
        # 64-bit x86 VST2 compiles the decompiled VxD reconstruction directly
        # so the default decompiled engine needs no worker process. The worker
        # backend is still included for explicit mapped VxD/WDM configs.
        target_sources(ecwsynth-vst2 PRIVATE
            cpp/src/synth_backend.cpp
            native/src/vxd_compiled.cpp
        )
        set_source_files_properties(native/src/vxd_compiled.cpp PROPERTIES
            COMPILE_OPTIONS "-msse2;-mfpmath=sse")
    endif()
    target_compile_options(ecwsynth-vst2 PRIVATE ${ECW_NATIVE_OPTIONS})
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        target_link_options(ecwsynth-vst2 PRIVATE
            -static-libgcc -static-libstdc++
            -Wl,--push-state,-Bstatic,--whole-archive,-lwinpthread,--no-whole-archive,--pop-state
            -Wl,--stack,4194304
        )
    else()
        target_link_options(ecwsynth-vst2 PRIVATE
            -static-libgcc -static-libstdc++
            -Wl,--stack,4194304
        )
    endif()
    set_target_properties(ecwsynth-vst2 PROPERTIES
        PREFIX ""
        OUTPUT_NAME "ECWSynth"
        SUFFIX ".dll"
        LIBRARY_OUTPUT_DIRECTORY "${ECW_BIN_DIR}"
        RUNTIME_OUTPUT_DIRECTORY "${ECW_BIN_DIR}"
    )
    ecw_apply_release_link_options(ecwsynth-vst2)
else()
    message(STATUS "VST2 DLL is only built for Windows targets")
endif()

# CLAP is multiplatform: Linux/Windows produce ECWSynth.clap shared objects,
# macOS produces an ECWSynth.clap bundle. Default compiled-VxD playback works
# natively on all targets; x86_64 Windows/Linux also include the worker backend
# for explicitly requested mapped VxD/WDM configurations.
if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/extern/clap/include/clap/entry.h")
    message(FATAL_ERROR
        "CLAP submodule is missing; run: git submodule update --init --recursive")
endif()

set(ECW_CLAP_WORKER_BACKEND OFF)
if(ECW_IS_X86 AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND NOT APPLE
   AND ECWSYNTH_BUILD_WORKER)
    set(ECW_CLAP_WORKER_BACKEND ON)
endif()

add_library(ecwsynth-clap MODULE
    cpp/clap/plugin.cpp
    cpp/src/config.cpp
    cpp/src/platform.cpp
)
target_include_directories(ecwsynth-clap PRIVATE
    cpp/src
    native/src
    "${CMAKE_CURRENT_SOURCE_DIR}/extern/clap/include"
)
target_compile_options(ecwsynth-clap PRIVATE ${ECW_NATIVE_OPTIONS})
if(NOT WIN32)
    target_compile_options(ecwsynth-clap PRIVATE
        -fvisibility=hidden
        -fvisibility-inlines-hidden
    )
endif()

if(WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 4)
    target_compile_definitions(ecwsynth-clap PRIVATE ECW_CLAP_DIRECT_NATIVE=1)
    target_link_libraries(ecwsynth-clap PRIVATE ecw_synth_core)
elseif(ECW_CLAP_WORKER_BACKEND)
    target_compile_definitions(ecwsynth-clap PRIVATE ECW_CLAP_WORKER_BACKEND=1)
    target_sources(ecwsynth-clap PRIVATE cpp/src/synth_backend.cpp)
    target_link_libraries(ecwsynth-clap PRIVATE ecw_compiled_core)
else()
    target_link_libraries(ecwsynth-clap PRIVATE ecw_compiled_core)
endif()

if(WIN32)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        target_link_options(ecwsynth-clap PRIVATE
            -static-libgcc -static-libstdc++
            -Wl,--push-state,-Bstatic,--whole-archive,-lwinpthread,--no-whole-archive,--pop-state
            -Wl,--stack,4194304
        )
    elseif(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        target_link_options(ecwsynth-clap PRIVATE
            -static-libgcc -static-libstdc++
            -Wl,--stack,4194304
        )
    endif()
else()
    find_package(Threads REQUIRED)
    target_link_libraries(ecwsynth-clap PRIVATE Threads::Threads)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_link_options(ecwsynth-clap PRIVATE
            "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/cpp/clap/linux-clap.version"
        )
    endif()
endif()

if(APPLE)
    set_target_properties(ecwsynth-clap PROPERTIES
        OUTPUT_NAME "ECWSynth"
        BUNDLE TRUE
        BUNDLE_EXTENSION clap
        MACOSX_BUNDLE_GUI_IDENTIFIER "com.ecwsynth.ecwsynth"
        MACOSX_BUNDLE_BUNDLE_NAME "ECWSynth"
        MACOSX_BUNDLE_BUNDLE_VERSION "1.0.0"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "1.0.0"
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/cpp/clap/Info.plist.in"
        LIBRARY_OUTPUT_DIRECTORY "${ECW_BIN_DIR}"
    )
else()
    set_target_properties(ecwsynth-clap PROPERTIES
        PREFIX ""
        OUTPUT_NAME "ECWSynth"
        SUFFIX ".clap"
        LIBRARY_OUTPUT_DIRECTORY "${ECW_BIN_DIR}"
        RUNTIME_OUTPUT_DIRECTORY "${ECW_BIN_DIR}"
    )
endif()
ecw_apply_release_link_options(ecwsynth-clap)

option(ECWSYNTH_BUILD_TESTS "Build Catch2 unit tests" OFF)
if(ECWSYNTH_BUILD_TESTS)
    enable_testing()
    if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/extern/Catch2/CMakeLists.txt")
        message(FATAL_ERROR
            "Catch2 submodule is missing; run: git submodule update --init --recursive")
    endif()
    set(CATCH_BUILD_TESTING OFF CACHE BOOL "" FORCE)
    set(CATCH_INSTALL_DOCS OFF CACHE BOOL "" FORCE)
    set(CATCH_INSTALL_EXTRAS OFF CACHE BOOL "" FORCE)
    add_subdirectory(extern/Catch2 EXCLUDE_FROM_ALL)
    add_executable(ecwsynth_tests tests/synth_tests.cpp)
    target_include_directories(ecwsynth_tests PRIVATE native/src)
    target_link_libraries(ecwsynth_tests PRIVATE ecw_compiled_core Catch2::Catch2WithMain)
    target_compile_definitions(ecwsynth_tests PRIVATE
        ECWSYNTH_TEST_BANK="${CMAKE_CURRENT_SOURCE_DIR}/tests/DOSTEST.ECW"
    )
    find_package(Threads REQUIRED)
    target_link_libraries(ecwsynth_tests PRIVATE Threads::Threads)
    set_target_properties(ecwsynth_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${ECW_BIN_DIR}"
    )
    add_test(NAME ecwsynth_tests COMMAND ecwsynth_tests)
endif()
