cmake_minimum_required(VERSION 3.20)

project(ECWSynthNative LANGUAGES CXX ASM)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "ecwsynth-worker must be built as a 32-bit Windows target")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(ECWSYNTH_ENABLE_LTO "Enable interprocedural optimization for Release builds when supported" ON)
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

set(ECW_NATIVE_COMMON_OPTIONS
    "$<$<CONFIG:Release>:-O3>"
    "$<$<CONFIG:MinSizeRel>:-Os>"
    "$<$<CONFIG:Debug>:-O2>"
    "$<$<CONFIG:Debug>:-fno-omit-frame-pointer>"
    -march=i686
    -mtune=generic
    -mstackrealign
)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    list(APPEND ECW_NATIVE_COMMON_OPTIONS -O2 -fno-omit-frame-pointer)
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    list(APPEND ECW_NATIVE_COMMON_OPTIONS -ffunction-sections -fdata-sections)
endif()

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
    "$<$<OR:$<CONFIG:Release>,$<CONFIG:MinSizeRel>>:-Wl,--gc-sections>"
    "$<$<OR:$<CONFIG:Release>,$<CONFIG:MinSizeRel>>:-Wl,-s>"
)

set_target_properties(ecwsynth-worker PROPERTIES
    OUTPUT_NAME "ecwsynth-worker"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/bin"
)
