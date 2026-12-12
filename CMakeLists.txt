# WinTask: CMake Build Configuration
# Builds exactly one C++ executable from WinTask.cpp. The remaining C++ files are headers included by that translation unit; they are listed for IDE visibility but are not separate compilation units or build targets. 
# The validator and benchmark are runtime menu operations in WinTask.exe. Visualizer.py is a separate offline Python utility and is intentionally not copied, compiled, or required during CMake configuration/build. 
# Authoritative Windows toolchain: 64-bit Clang-cl 23.1.5+ with the Microsoft STL and Visual Studio 2026 Build Tools where C++26 is mandatory.

cmake_minimum_required(VERSION 4.3.2)

project(WinTask
    VERSION 0.1.0
    DESCRIPTION "High-Performance Priority-Based Task Scheduler & Processor for Windows"
    LANGUAGES CXX
)

# -----------------------------------------------------------------------------
# Mandatory language configuration
# -----------------------------------------------------------------------------
# Use explicit compiler-driver standard flags below. This avoids relying on
# the CMake release's CXX_STANDARD 26 mapping for clang-cl.
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

option(WINTASK_ENABLE_AVX2
    "Enable AVX2 for the 32-byte queue-slot transfer path"
    ON
)

# -----------------------------------------------------------------------------
# Compiler and platform checks
# -----------------------------------------------------------------------------
if(NOT CMAKE_CXX_COMPILER_ID MATCHES "^(Clang|GNU)$")
    message(FATAL_ERROR
        "WinTask supports Clang. The authoritative Windows build requires "
        "clang-cl; detected ${CMAKE_CXX_COMPILER_ID}."
    )
endif()

if(WIN32)
    if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
        message(FATAL_ERROR "WinTask requires a 64-bit Windows target.")
    endif()

    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR
       NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        message(FATAL_ERROR
            "The Windows build must use clang-cl (Clang's MSVC-compatible frontend)."
        )
    endif()

    if(CMAKE_CXX_COMPILER_VERSION VERSION_LESS "23.1.5")
        message(FATAL_ERROR
            "WinTask requires Clang 23.1.5 or newer; detected "
            "${CMAKE_CXX_COMPILER_VERSION}."
        )
    endif()

    # Confirm that clang-cl is using the Microsoft STL, not libc++ or libstdc++.
    include(CheckCXXSourceCompiles)
    check_cxx_source_compiles([[
        #include <yvals_core.h>
        #ifndef _MSVC_STL_VERSION
        #error "Microsoft STL is required for the Windows target."
        #endif
        int main() { return 0; }
    ]] WINTASK_USES_MICROSOFT_STL)

    if(NOT WINTASK_USES_MICROSOFT_STL)
        message(FATAL_ERROR
            "The Windows build requires the Microsoft STL. Check the "
            "Visual Studio 2026 Build Tools environment and clang-cl setup."
        )
    endif()
else()
    message(WARNING
        "Configuring a non-Windows development build. This is useful for "
        "portable checks, but it is not the authoritative Windows target build."
    )
endif()

# No external C++ dependencies are required. The application uses only the
# selected compiler's standard library and Windows system libraries.

# -----------------------------------------------------------------------------
# The single application target
# -----------------------------------------------------------------------------
add_executable(WinTask
    WinTask.cpp
    SystemInterface.hpp
    WinTaskValidator.hpp
    WinTaskBenchmark.hpp
    WinTaskUtilities.hpp
    WinTaskEngine.hpp
)

target_include_directories(WinTask
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
)

if(WIN32)
    target_link_libraries(WinTask PRIVATE kernel32)
endif()

set_target_properties(WinTask PROPERTIES
    CXX_SCAN_FOR_MODULES OFF
    # The validator locates Visualizer.py beside the project root.  This also
    # keeps benchmark CSV output in the repository root when launched from a
    # Visual Studio debugger configuration.
    VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)

# -----------------------------------------------------------------------------
# Compiler-specific options
# -----------------------------------------------------------------------------
if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    # clang-cl / MSVC-compatible driver options.
    target_compile_options(WinTask
        PRIVATE
            /std:c++latest
            /W4
            /EHsc
    )

    if(WINTASK_ENABLE_AVX2)
        target_compile_options(WinTask PRIVATE /arch:AVX2)
    endif()
else()
    # GNU-style Clang/GCC options for non-Windows development builds.
    target_compile_options(WinTask
        PRIVATE
            -std=c++2c
            -Wall
            -Wextra
            -Wpedantic
    )

    if(WINTASK_ENABLE_AVX2)
        target_compile_options(WinTask PRIVATE -mavx2)
    endif()
endif()

# -----------------------------------------------------------------------------
# Configuration Summary
# -----------------------------------------------------------------------------
if(WINTASK_ENABLE_AVX2)
    set(_wintask_avx2_status "Enabled (runtime CPU/OS check remains in the engine)")
else()
    set(_wintask_avx2_status "Disabled (reference slot-copy path)")
endif()

if(WIN32)
    set(_wintask_platform_status "Windows x64 — authoritative target")
else()
    set(_wintask_platform_status "${CMAKE_SYSTEM_NAME} — portable development build")
endif()

message(STATUS "WinTask Configuration:")
message(STATUS "Version             : ${PROJECT_VERSION}")
message(STATUS "Platform            : ${_wintask_platform_status}")
message(STATUS "C++ compiler        : ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
message(STATUS "Compiler frontend   : ${CMAKE_CXX_COMPILER_FRONTEND_VARIANT}")
message(STATUS "C++ standard        : C++26 (explicit compiler flag; no fallback)")
message(STATUS "Build generator     : ${CMAKE_GENERATOR}")
message(STATUS "AVX2                : ${_wintask_avx2_status}")
message(STATUS "Build target        : WinTask (single executable)")
message(STATUS "Validation          : WinTask menu option 1")
message(STATUS "Benchmark           : WinTask menu option 2")
message(STATUS "Full evaluation     : WinTask menu option 3")
message(STATUS "Offline visualizer  : Run Visualizer.py separately from the project root")
message(STATUS "CTest targets      : None (validation is run through WinTask)")