cmake_minimum_required(VERSION 3.20)

project(ECWSynthNative LANGUAGES CXX ASM)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "ecwsynth-worker must be built as a 32-bit Windows target")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(ECW_NATIVE_COMMON_OPTIONS -O2 -mstackrealign -fno-omit-frame-pointer)

add_library(ecw_synth_core STATIC
    src/image_loader.cpp
    src/synth_core.cpp
    src/vxd_compiled.cpp
    src/x86_helpers.S
)
target_include_directories(ecw_synth_core PUBLIC src)
# The original VxD renderer runs the x87 unit in 24-bit (single) precision;
# SSE matches that per-operation rounding and avoids 80-bit x87 drift.
set_source_files_properties(src/vxd_compiled.cpp PROPERTIES COMPILE_OPTIONS "-msse2;-mfpmath=sse")

target_compile_options(ecw_synth_core PRIVATE ${ECW_NATIVE_COMMON_OPTIONS})

add_executable(ecwsynth-worker
    src/worker_main.cpp
)
target_link_libraries(ecwsynth-worker PRIVATE ecw_synth_core shell32)
target_compile_options(ecwsynth-worker PRIVATE ${ECW_NATIVE_COMMON_OPTIONS})
target_link_options(ecwsynth-worker PRIVATE
    -static -static-libgcc -static-libstdc++
    -Wl,--stack,4194304
    -Wl,--disable-dynamicbase,--image-base=0x400000
)

set_target_properties(ecwsynth-worker PROPERTIES
    OUTPUT_NAME "ecwsynth-worker"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/bin"
)
