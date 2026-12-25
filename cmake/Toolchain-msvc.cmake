# Link the C++ and VS runtimes the way the packages this build links were
# built: statically (/MT, /MTd) against a static-CRT vcpkg triplet, dynamically
# (/MD, /MDd) against a dynamic one.
#
# Both halves of a mismatch here link without a word and then misbehave, because
# each C runtime has its own heap, FILE table and errno: an x64-windows build
# with /MT forced hands libpng a FILE* from a CRT libpng16.dll does not share.
# VBAM_VCPKG_CRT_LINKAGE is read out of the triplet file by
# Set-Toolchain-vcpkg.cmake, vcpkg.cmake itself settling nothing about the
# runtime library. A build with no vcpkg triplet has nothing to follow and keeps
# the static runtime this has always defaulted to.
#
# FORCE because CMake's own default is the dynamic runtime, and the cache entry
# it writes would win on the next configure.
if(VBAM_VCPKG_CRT_LINKAGE STREQUAL "dynamic")
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:DEBUG>:Debug>DLL" CACHE STRING "" FORCE)
else()
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:DEBUG>:Debug>"    CACHE STRING "" FORCE)
endif()

if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    # MSVC-specific flags (not supported by clang-cl).
    add_compile_options(/nologo)
    if (NOT CMAKE_GENERATOR MATCHES "Ninja")
        # Multi-processor compilation does not work well with Ninja.
        add_compile_options(/MP)
    endif()
endif()

include_directories("${CMAKE_SOURCE_DIR}/win32-deps/msvc")

add_compile_definitions(
    _FORCENAMELESSUNION
    WIN32_LEAN_AND_MEAN
    WIN32
    _WINDOWS
    __STDC_LIMIT_MACROS
    __STDC_CONSTANT_MACROS
    _CRT_SECURE_NO_WARNINGS
    _UNICODE
    UNICODE
    WINVER=0x0A00
    NTDDI_VERSION=0x0A000007
    NOMINMAX
)
add_compile_options(
    /W4
    /GR
    /EHsc
    # A constant condition: C++14 has no "if constexpr" to write those with.
    $<$<COMPILE_LANGUAGE:CXX>:/wd4127>
)

# Treat warnings as errors in CI
if(ENABLE_WERROR)
    add_compile_options(/WX)
endif()

if (CMAKE_BUILD_TYPE STREQUAL "Debug")
    add_compile_definitions(_DEBUG)
    add_compile_options(/Ob0 /Od /RTC1)
    if (CMAKE_CXX_COMPILER_ID STREQUAL "MSVC" AND NOT ENABLE_ASAN)
        # Use Edit and Continue with MSVC.
        set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "EditAndContinue" CACHE STRING "" FORCE)
    else()
        set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "ProgramDatabase" CACHE STRING "" FORCE)
    endif()
else()
    add_compile_options(/Oi /Gy)
    add_link_options(/OPT:REF /OPT:ICF)
    set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "ProgramDatabase" CACHE STRING "" FORCE)

    if (CMAKE_BUILD_TYPE STREQUAL "MinSizeRel")
        add_compile_options(/O1 /Ob1)
    elseif(CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo")
        add_compile_options(/O2 /Ob1)
    else()
        add_compile_options(/O2)
    endif()
endif()

# ccache does not cache /Zi ("Compiler option -Zi is unsupported"), where every
# compile of a target writes into one PDB, so with it the debug information goes
# into the objects (/Z7) and the linker still writes the PDB from them. Edit and
# Continue needs /ZI, which it does not cache either, so a Debug build with MSVC
# keeps that.
if(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT STREQUAL "ProgramDatabase"
   AND (CMAKE_C_COMPILER_LAUNCHER MATCHES "ccache" OR CMAKE_CXX_COMPILER_LAUNCHER MATCHES "ccache"))
    set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "Embedded" CACHE STRING "" FORCE)
endif()

if(CMAKE_VERSION VERSION_LESS "3.25")
    # Backwards-compatible way of setting the /Z option.
    if(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT STREQUAL "EditAndContinue")
        add_compile_options(/ZI)
    elseif(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT STREQUAL "ProgramDatabase")
        add_compile_options(/Zi)
    elseif(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT STREQUAL "Embedded")
        add_compile_options(/Z7)
    else()
        message(FATAL_ERROR "Unknown value for CMAKE_MSVC_DEBUG_INFORMATION_FORMAT: ${CMAKE_MSVC_DEBUG_INFORMATION_FORMAT}")
    endif()
endif()

# UPSTREAM_RELEASE optimizations: Core2 architecture with SSE3
if(UPSTREAM_RELEASE)
    if(X86_64)
        # For 64-bit: tune for Intel processors (Core2 baseline)
        # Note: SSE2 is already baseline for x64, compiler may use SSE3/SSSE3 opportunistically
        add_compile_options(/favor:INTEL64)
    elseif(X86_32)
        # For 32-bit: use baseline x86 with MMX only (no SSE)
        # Note: MMX is part of baseline x86 in MSVC, no /arch flag needed
    endif()
endif()

set(CMAKE_RC_FLAGS "-c65001 /DWIN32" CACHE STRING "" FORCE)

# We need to explicitly set all of these to override the CMake defaults.
set(CMAKE_CXX_FLAGS "" CACHE STRING "" FORCE)
set(CMAKE_C_FLAGS "" CACHE STRING "" FORCE)
set(CMAKE_CXX_FLAGS_DEBUG "" CACHE STRING "" FORCE)
set(CMAKE_C_FLAGS_DEBUG "" CACHE STRING "" FORCE)
set(CMAKE_CXX_FLAGS_RELEASE "" CACHE STRING "" FORCE)
set(CMAKE_C_FLAGS_RELEASE "" CACHE STRING "" FORCE)
set(CMAKE_CXX_FLAGS_RELWITHDEBINFO "" CACHE STRING "" FORCE)
set(CMAKE_C_FLAGS_RELWITHDEBINFO "" CACHE STRING "" FORCE)
set(CMAKE_CXX_FLAGS_MINSIZEREL "" CACHE STRING "" FORCE)
set(CMAKE_C_FLAGS_MINSIZEREL "" CACHE STRING "" FORCE)

# Suppress duplicate symbol linker warnings
set(CMAKE_STATIC_LINKER_FLAGS "${CMAKE_STATIC_LINKER_FLAGS} /IGNORE:4006")
