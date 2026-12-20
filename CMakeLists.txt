cmake_minimum_required(VERSION 3.20)

project(ECWSynthCpp LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(ECW_NATIVE_OPTIONS -O2 -mstackrealign -fno-omit-frame-pointer)
set(ECW_BIN_DIR "${CMAKE_BINARY_DIR}/bin")

if(WIN32)
    add_compile_definitions(NOMINMAX)
endif()

# The Creative driver code is 32-bit x86 Windows code. A 32-bit Windows build
# links it directly into the CLI and VST2; 64-bit Windows CLI/VST2 and POSIX
# CLI builds use the worker process. VST2 is built for Windows (PE32/PE32+),
# not Linux/macOS.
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
    set_source_files_properties(native/src/vxd_compiled.cpp PROPERTIES
        COMPILE_OPTIONS "-msse2;-mfpmath=sse")
    target_compile_options(ecw_synth_core PRIVATE ${ECW_NATIVE_OPTIONS})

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

if(WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 4)
    target_compile_definitions(ecwsynth PRIVATE ECW_DIRECT_NATIVE=1)
    target_link_libraries(ecwsynth PRIVATE ecw_synth_core winmm)
    target_compile_options(ecwsynth PRIVATE ${ECW_NATIVE_OPTIONS})
    target_link_options(ecwsynth PRIVATE
        -static -static-libgcc -static-libstdc++
        -Wl,--stack,4194304
        -Wl,--disable-dynamicbase,--image-base=0x400000
    )
else()
    message(STATUS "64-bit/POSIX CLI build: uses the 32-bit native worker process")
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

if(WIN32)
    add_library(ecwsynth-vst2 MODULE cpp/vst2/plugin.cpp
        cpp/src/config.cpp
        cpp/src/platform.cpp
    )
    target_include_directories(ecwsynth-vst2 PRIVATE cpp/vst2 cpp/src native/src)
    if(CMAKE_SIZEOF_VOID_P EQUAL 4)
        target_link_libraries(ecwsynth-vst2 PRIVATE ecw_synth_core)
    else()
        # 64-bit VST2 compiles the decompiled VxD reconstruction directly so
        # the default decompiled engine needs no worker process. The worker
        # backend is still included for explicit mapped VxD/WDM configs.
        target_sources(ecwsynth-vst2 PRIVATE
            cpp/src/synth_backend.cpp
            native/src/vxd_compiled.cpp
        )
        set_source_files_properties(native/src/vxd_compiled.cpp PROPERTIES
            COMPILE_OPTIONS "-msse2;-mfpmath=sse")
    endif()
    target_compile_options(ecwsynth-vst2 PRIVATE ${ECW_NATIVE_OPTIONS})
    target_link_options(ecwsynth-vst2 PRIVATE
        -static-libgcc -static-libstdc++
        -Wl,--push-state,-Bstatic,--whole-archive,-lwinpthread,--no-whole-archive,--pop-state
        -Wl,--stack,4194304
    )
    set_target_properties(ecwsynth-vst2 PROPERTIES
        PREFIX ""
        OUTPUT_NAME "ECWSynth"
        SUFFIX ".dll"
        LIBRARY_OUTPUT_DIRECTORY "${ECW_BIN_DIR}"
        RUNTIME_OUTPUT_DIRECTORY "${ECW_BIN_DIR}"
    )
else()
    message(STATUS "VST2 DLL is only built for Windows targets")
endif()
