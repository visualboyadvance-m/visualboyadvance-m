cmake_minimum_required(VERSION 3.19)
cmake_policy(VERSION 3.19...3.28.3)

# Use new link library de-duplication behavior.
if(POLICY CMP0156)
    cmake_policy(SET CMP0156 NEW)
endif()
if(POLICY CMP0179)
    cmake_policy(SET CMP0179 NEW)
endif()
#if(POLICY CMP0181)
#    cmake_policy(SET CMP0181 NEW)
#endif()

set(CMAKE_MODULE_PATH ${CMAKE_SOURCE_DIR}/cmake)

# Silence the "Looking for <symbol>" / "<symbol> - found" pairs that the
# Check* modules print. Only the progress lines go away; a failing check
# still reports, and the find_package summaries are unaffected.
set(CMAKE_REQUIRED_QUIET TRUE)

# find_program() caches what it found, and hands that back on every later
# configure whether or not it is still there. PowerShell installed from the
# Store lives under a WindowsApps directory stamped with its version, so an
# update moves the executable and leaves the cache naming a path that no
# longer exists -- and every execute_process() that runs it then fails to
# start, with "no such file or directory" in place of an exit code. The vcpkg
# binary package code reads that as the tool having answered, so each port
# looks uninstalled and is downloaded again, and nothing is ever unpacked.
# Drop a cached path that has stopped existing and let the search run again.
if(POWERSHELL AND NOT EXISTS "${POWERSHELL}")
    message(STATUS "PowerShell has moved from ${POWERSHELL}; looking for it again.")
    unset(POWERSHELL CACHE)
endif()

if(WIN32)
    include(RemoveStrawberryPerlFromPATH)

    find_program(POWERSHELL
        NAMES pwsh.exe powershell.exe
        HINTS
            "/Program Files/PowerShell/7"
            "/Windows/System32/WindowsPowerShell/v1.0"
        REQUIRED)
else()
    find_program(POWERSHELL pwsh)

    # PowerShell drives the vcpkg binary package tooling, and without it
    # Set-Toolchain-vcpkg.cmake stops with "Powershell is required to use
    # vcpkg binaries". Few Linux or macOS systems have it, and some have no
    # package for it at all, so fetch the upstream portable build into the
    # build tree rather than failing.
    #
    # Only when vcpkg is actually in use: Set-Toolchain-vcpkg.cmake returns
    # early off Windows unless VCPKG_TARGET_TRIPLET is set, and every other
    # user of POWERSHELL here is Windows-only, so an ordinary build is not
    # made to pull down an archive it would never run.
    #
    # Upstream publishes .tar.gz for these platforms; the .zip archives are
    # Windows-only.
    if(DEFINED VCPKG_TARGET_TRIPLET
       AND (CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux"
            OR CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin"))
        if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
            set(vbam_pwsh_os osx)
        else()
            set(vbam_pwsh_os linux)
        endif()

        if(CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
            set(vbam_pwsh_arch x64)
        elseif(CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
            set(vbam_pwsh_arch arm64)
        endif()

        set(vbam_pwsh_dir "${CMAKE_BINARY_DIR}/pwsh")
        set(vbam_pwsh_exe "${vbam_pwsh_dir}/pwsh")

        if(NOT POWERSHELL AND NOT EXISTS "${vbam_pwsh_exe}")
            if(NOT vbam_pwsh_arch)
                message(WARNING
                    "No PowerShell build for ${CMAKE_HOST_SYSTEM_PROCESSOR}, "
                    "install pwsh to use vcpkg binary packages.")
            else()
                # Resolve the current release. Upstream's own machine-readable
                # endpoint, rather than the GitHub API, which is rate limited
                # per IP and would be unreliable from CI.
                set(vbam_pwsh_buildinfo "${CMAKE_BINARY_DIR}/pwsh-buildinfo.json")

                file(DOWNLOAD
                    "https://aka.ms/pwsh-buildinfo-stable"
                    "${vbam_pwsh_buildinfo}"
                    STATUS vbam_pwsh_status
                )
                list(GET vbam_pwsh_status 0 vbam_pwsh_rc)

                if(NOT vbam_pwsh_rc EQUAL 0)
                    list(GET vbam_pwsh_status 1 vbam_pwsh_error)
                    file(REMOVE "${vbam_pwsh_buildinfo}")
                    message(FATAL_ERROR
                        "Failed to look up the current PowerShell release: ${vbam_pwsh_error}")
                endif()

                file(READ "${vbam_pwsh_buildinfo}" vbam_pwsh_buildinfo_json)
                file(REMOVE "${vbam_pwsh_buildinfo}")

                string(JSON vbam_pwsh_tag
                       ERROR_VARIABLE vbam_pwsh_json_error
                       GET "${vbam_pwsh_buildinfo_json}" ReleaseTag)

                if(vbam_pwsh_json_error OR NOT vbam_pwsh_tag)
                    message(FATAL_ERROR
                        "Could not read ReleaseTag from the PowerShell build info: ${vbam_pwsh_json_error}")
                endif()

                string(REGEX REPLACE "^v" "" vbam_pwsh_version "${vbam_pwsh_tag}")

                set(vbam_pwsh_archive
                    "powershell-${vbam_pwsh_version}-${vbam_pwsh_os}-${vbam_pwsh_arch}.tar.gz")
                set(vbam_pwsh_tarball "${CMAKE_BINARY_DIR}/${vbam_pwsh_archive}")

                message(STATUS "Downloading ${vbam_pwsh_archive}")

                file(DOWNLOAD
                    "https://github.com/PowerShell/PowerShell/releases/download/${vbam_pwsh_tag}/${vbam_pwsh_archive}"
                    "${vbam_pwsh_tarball}"
                    STATUS vbam_pwsh_status
                )
                list(GET vbam_pwsh_status 0 vbam_pwsh_rc)

                if(NOT vbam_pwsh_rc EQUAL 0)
                    list(GET vbam_pwsh_status 1 vbam_pwsh_error)
                    file(REMOVE "${vbam_pwsh_tarball}")
                    message(FATAL_ERROR
                        "Failed to download PowerShell: ${vbam_pwsh_error}")
                endif()

                file(MAKE_DIRECTORY "${vbam_pwsh_dir}")
                file(ARCHIVE_EXTRACT
                    INPUT "${vbam_pwsh_tarball}"
                    DESTINATION "${vbam_pwsh_dir}")
                file(REMOVE "${vbam_pwsh_tarball}")

                # The archive does not carry a mode bit the extractor keeps.
                file(CHMOD "${vbam_pwsh_exe}"
                     PERMISSIONS
                     OWNER_READ OWNER_WRITE OWNER_EXECUTE
                     GROUP_READ GROUP_EXECUTE
                     WORLD_READ WORLD_EXECUTE)
            endif()
        endif()

        # Also on reconfigure, when the download above is skipped: $ENV{PATH}
        # does not persist across runs.
        if(EXISTS "${vbam_pwsh_exe}")
            set(POWERSHELL "${vbam_pwsh_exe}"
                CACHE FILEPATH "PowerShell executable" FORCE)
            set(ENV{PATH} "${vbam_pwsh_dir}:$ENV{PATH}")
        endif()
    endif()
endif()

if(UPDATE_APPCAST)
    include(UpdateAppcast)
endif()

if(TAG_RELEASE)
    include(MakeReleaseCommitAndTag)
endif()

set(MSYS2 OFF CACHE BOOL "Building in an MSYS2 environment" FORCE)
if(NOT "$ENV{MSYSTEM_PREFIX}" STREQUAL "")
    set(MSYS2 ON CACHE BOOL "Building in an MSYS2 environment" FORCE)
    # Clear env vars from Windows native dev environments that can break the build.
    unset(ENV{LIB})
    unset(ENV{INCLUDE})
endif()

option(VCPKG_BINARY_PACKAGES "Use vcpkg binary packages" TRUE)

# Which frontends are being built decides which dependencies are worth
# installing and probing for. This has to be known before the vcpkg lists
# below, hence a separate module included ahead of project()/Options.cmake.
include(FrontendOptions)

# Core dependencies. vbam-core and its file extractors are built for every
# frontend selection.
set(VCPKG_DEPS zlib bzip2 "liblzma[tools]" pthreads)

# The online updater's libraries: expat parses the appcast, and libcurl is
# its HTTP client where the OS's own isn't used. wxSparkle downloads through
# wxWebRequest or the OS (WinHTTP, NSURLSession) on Windows and macOS, so
# libcurl is only needed for the Windows XP build, Android and the other
# Unix-likes.
#
# They used to be named under a condition that tried to work out, before
# project() and before the options are read, whether this build would have
# wxSparkle in it -- from the command line if ENABLE_WXSPARKLE was given,
# otherwise from the triplet. Asking a question that early got it wrong in both
# directions and is not worth the two ports it saves: they are small, and a
# build that ends up without the updater has lost nothing by having them.
# Which platform a build is for, from the triplet, is safe to ask.
#
# curl asks for [core,openssl]: one TLS backend, rather than a backend added
# to whatever the port already defaults to. Naming a feature does not displace
# the defaults, and curl's default feature is ssl, which resolves to sspi --
# schannel -- on Windows. core turns the defaults off and leaves openssl alone.
#
# The XP target cannot use schannel at all: XP's negotiates TLS 1.0 at best and
# validates SHA-1 chains, which no server still accepts, so a curl built on it
# connects to nothing. OpenSSL carries its own TLS, and wxSparkle gives it the
# CA certificates it embeds.
#
# Ports this build used to ask for and no longer does go in VCPKG_RETIRED_DEPS,
# dependents before what they depend on: Set-Toolchain-vcpkg takes them out of
# a tree that still has them, unless something installed depends on them. curl
# and the OpenSSL it brought are those on Windows and macOS.
unset(VCPKG_RETIRED_DEPS)
list(APPEND VCPKG_DEPS expat)
if(VBAM_TARGET_WINXP OR NOT (VBAM_TARGET_WIN32 OR VBAM_TARGET_APPLE))
    list(APPEND VCPKG_DEPS "curl[core,openssl]")
else()
    list(APPEND VCPKG_RETIRED_DEPS curl openssl)
endif()

# Ports the build *runs* rather than links: glslangValidator compiles the DLSS NR
# shaders. In a cross build the target triplet's copy is an executable for the
# target, so these are installed for the host triplet as well.
set(VCPKG_HOST_DEPS glslang[tools])

# The wxWidgets frontend. Qt is the wx backend on Android (wxQt), and nanosvg
# is what the vcpkg wxWidgets port wants for SVG art.
#
# [core] is not a feature but vcpkg's way of spelling "without the default
# ones", which for the wxWidgets port are sound and debug-support. Nothing here
# calls wxSound -- audio goes through SDL, OpenAL or FAudio -- and nothing calls
# wxDebugContext. It has to be said, and said the same way the binary packages
# were built, because asking for a port whose defaults are not installed is
# asking for a rebuild of it from source.
if(ENABLE_WX)
    list(APPEND VCPKG_DEPS "wxwidgets[core]" nanosvg)

    if(VBAM_TARGET_ANDROID)
        list(APPEND VCPKG_DEPS qtbase qttools)
    endif()
endif()

# The Qt frontend. qttools supplies lrelease/lupdate for its translations.
if(ENABLE_QT)
    list(APPEND VCPKG_DEPS qtbase qttools)
endif()

# Lua scripting and the Vulkan renderer belong to whichever GUI is built: both
# ports have them (src/wx/lua and src/qt/lua, the wx and Qt Vulkan panels).
# ENABLE_LUA and ENABLE_VULKAN each default to whether the package was found,
# so a build that never asked for it is not an error -- the feature is just
# absent from the binary, and a Qt-only build came out without either and said
# nothing about it.
if(ENABLE_WX OR ENABLE_QT)
    list(APPEND VCPKG_DEPS lua)

    # Vulkan is headers plus a loader resolved at run time, and only some
    # targets take them from vcpkg. Apple goes through MoltenVK, which is not a
    # vcpkg port here, and Android takes the headers and libvulkan.so from the
    # NDK sysroot (see the ANDROID branch in cmake/Options.cmake), so asking for
    # the port there builds it for a target that never looks at it.
    #
    # 32 bit Windows has no Vulkan renderer at all -- cmake/Options.cmake keeps
    # ENABLE_VULKAN off for X86 AND WIN32, and the XP build could never use it,
    # XP having no Vulkan drivers -- so the port would be built for nothing.
    # The triplet stands in for X86 here, which is not known before project().
    if(NOT VBAM_TARGET_APPLE AND NOT VBAM_TARGET_ANDROID
            AND NOT (VBAM_TARGET_WIN32 AND VCPKG_TARGET_TRIPLET MATCHES "^x86-"))
        list(APPEND VCPKG_DEPS vulkan)
    endif()
endif()

if(VBAM_NEED_NLS)
    list(APPEND VCPKG_DEPS gettext-libintl)
endif()

unset(VCPKG_DEPS_OPTIONAL)

# SDL is the SDL port's toolkit and the wx port's audio/game controller
# backend, so either frontend pulls it in.
#
# libusb is SDL_HIDAPI_LIBUSB, the controller backend that talks to the device
# over raw USB. Two targets do not take it.
#
# Android: the HID backend there is the Java one under org/libsdl/app that the
# APK carries itself, and the port is not platform-gated, so asking for it
# there builds libusb for a target that never links it.
#
# Windows XP: libusb imports CancelIoEx and the condition variable API
# statically -- InitializeConditionVariable, SleepConditionVariableCS,
# WakeAllConditionVariable -- and all four are Vista or later. A static import
# of a missing function stops the binary loading at all rather than failing
# when it is called, so the XP build died on startup naming CancelIoEx. They
# are the only Vista-or-later imports in the whole link, and libusb is the only
# thing that asks for them. Without the feature SDL keeps its native Windows
# HID backend, so what goes is the raw USB path and not controller support.
if(VBAM_NEED_SDL)
    if(VBAM_TARGET_ANDROID OR VBAM_TARGET_WINXP)
        list(APPEND VCPKG_DEPS_OPTIONAL "sdl3[vulkan]"        ENABLE_SDL3)
    else()
        list(APPEND VCPKG_DEPS_OPTIONAL "sdl3[vulkan,libusb]" ENABLE_SDL3)
    endif()
endif()

# Sound backends and A/V recording are features of the wx and Qt frontends.
if(ENABLE_WX OR ENABLE_QT)
    list(APPEND VCPKG_DEPS_OPTIONAL
        openal-soft         ENABLE_OPENAL
        "ffmpeg[x264,x265]" ENABLE_FFMPEG
        faudio              ENABLE_FAUDIO
    )
endif()

# The ports the binary packages on the nightly server are built from, which a
# build consuming them has to resolve against; see setup_vcpkg_overlay() in
# Set-Toolchain-vcpkg. A directory is used as it stands, a GitHub URL is
# downloaded as an archive of its master branch, and any other git URL is
# cloned. Empty builds against vcpkg's own ports, and VCPKG_OVERLAY_PORTS in
# the environment overrides this whatever it says.
if(NOT DEFINED VCPKG_OVERLAY_PORTS)
    set(VCPKG_OVERLAY_PORTS "https://github.com/visualboyadvance-m/vcpkg-overlay")
endif()

include(Set-Toolchain-vcpkg)

# Use ccache if available and not already enabled on the command line.
# This has to be done before the project() call.
if(NOT CMAKE_CXX_COMPILER_LAUNCHER)
    find_program(CCACHE_EXECUTABLE ccache)
    if(CCACHE_EXECUTABLE)
        message(VERBOSE "Enabling ccache")

        set(CMAKE_C_COMPILER_LAUNCHER        ${CCACHE_EXECUTABLE} CACHE STRING "C compiler launcher"     FORCE)
        set(CMAKE_CXX_COMPILER_LAUNCHER      ${CCACHE_EXECUTABLE} CACHE STRING "C++ compiler launcher"   FORCE)
        set(CMAKE_ASM_NASM_COMPILER_LAUNCHER ${CCACHE_EXECUTABLE} CACHE STRING "nasm assembler launcher" FORCE)
    endif()
endif()

find_package(Git)

# Make sure we pull in the submodules on windows and mingw.
if(GIT_FOUND AND WIN32)
    # Win32 deps submodule
    set(SUBMODULE_MANUAL_UPDATE FALSE)

    if(EXISTS "${CMAKE_SOURCE_DIR}/.git" AND NOT EXISTS "${CMAKE_SOURCE_DIR}/win32-deps/mingw-xaudio/include")
        set(SUBMODULE_MANUAL_UPDATE TRUE)
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" submodule update --init --recursive -- win32-deps
            RESULT_VARIABLE SUBMODULE_UPDATE_STATUS
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        )
    endif()

    if(NOT EXISTS "${CMAKE_SOURCE_DIR}/win32-deps/mingw-xaudio/include")
        if(NOT (SUBMODULE_MANUAL_UPDATE AND SUBMODULE_UPDATE_STATUS EQUAL 0))
            message(FATAL_ERROR "Please pull in git submodules, e.g.\nrun: git submodule update --init --remote --recursive")
        endif()
    endif()
endif()

set(CMAKE_CXX_STANDARD 14)
set(CMAKE_CXX_STANDARD_REQUIRED True)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED True)

project(VBA-M C CXX)

# FindThreads saves and overwrites CMAKE_REQUIRED_QUIET with its own
# Threads_FIND_QUIETLY, so the setting above never reaches it and its probe
# announces itself as "Performing Test CMAKE_HAVE_LIBC_PTHREAD". Ask for it
# quietly here, before anything pulls it in transitively: the probe results are
# cached, so the later transitive find_package(Threads) reuses them and stays
# quiet too. QUIET also hides a failure, so on failure ask again loudly and let
# the module report why.
find_package(Threads QUIET)

if(NOT Threads_FOUND)
    find_package(Threads)
endif()

# DJGPP: FindThreads fails because GNU Pth's libpthread also needs the
# socket stub library. That is fine: the port is single-threaded and must not
# link Pth at all; src/sdl/dos-libstdcxx-shims.c covers what libstdc++ wants
# from it and explains why linking it crashes at startup.

if(APPLE)
    enable_language(OBJC)
    enable_language(OBJCXX)
    # Suppress "dylib was built for newer macOS version than being linked" and
    # other ld warnings that fire when linking against Homebrew libraries.
    # Apple's linker has no per-warning suppression for these diagnostics.
    add_link_options(-Wl,-w)
endif()

# When VS environment was auto-loaded by Set-Toolchain-vcpkg.cmake, embed the
# MSVC standard include and lib paths as explicit flags. ninja runs in a separate
# process that does not inherit cmake's environment, so INCLUDE/LIB would be unset.
if(MSVC AND DEFINED VBAM_VS_INCLUDE_DIRS)
    foreach(inc_dir ${VBAM_VS_INCLUDE_DIRS})
        string(APPEND VBAM_MSVC_INC_FLAGS " /I\"${inc_dir}\"")
    endforeach()
    set(CMAKE_C_FLAGS   "${VBAM_MSVC_INC_FLAGS} ${CMAKE_C_FLAGS}")
    set(CMAKE_CXX_FLAGS "${VBAM_MSVC_INC_FLAGS} ${CMAKE_CXX_FLAGS}")
    # RC compilation uses cmcldeps which runs cl.exe for dependency scanning;
    # it needs the same include paths.
    set(CMAKE_RC_FLAGS  "${VBAM_MSVC_INC_FLAGS} ${CMAKE_RC_FLAGS}")
    unset(VBAM_MSVC_INC_FLAGS)
endif()

if(MSVC AND DEFINED VBAM_VS_LIB_DIRS)
    foreach(lib_dir ${VBAM_VS_LIB_DIRS})
        string(APPEND VBAM_MSVC_LIB_FLAGS " /LIBPATH:\"${lib_dir}\"")
    endforeach()
    set(CMAKE_EXE_LINKER_FLAGS    "${VBAM_MSVC_LIB_FLAGS} ${CMAKE_EXE_LINKER_FLAGS}")
    set(CMAKE_SHARED_LINKER_FLAGS "${VBAM_MSVC_LIB_FLAGS} ${CMAKE_SHARED_LINKER_FLAGS}")
    set(CMAKE_MODULE_LINKER_FLAGS "${VBAM_MSVC_LIB_FLAGS} ${CMAKE_MODULE_LINKER_FLAGS}")
    unset(VBAM_MSVC_LIB_FLAGS)
endif()

# When VS environment was auto-loaded, generate wrappers that prepend VS tool
# paths (containing dumpbin, etc.) to PATH at build time.  vcpkg's applocal.ps1
# post-build script needs dumpbin, but neither ninja nor the powershell process
# it spawns inherit cmake's configure-time environment.
if(MSVC AND DEFINED VBAM_VS_TOOL_PATHS)
    # VBAM_VS_TOOL_PATHS is stored as a CMake list (semicolons become separators);
    # string(JOIN) reconstitutes the semicolon-separated Windows PATH string.
    string(JOIN ";" VBAM_VS_TOOL_PATHS_STR ${VBAM_VS_TOOL_PATHS})

    # Wrap the build tool (ninja) so cmake --build gets VS tools in PATH.
    if(NOT CMAKE_GENERATOR MATCHES "Visual Studio")
        if(NOT DEFINED VBAM_REAL_NINJA)
            set(VBAM_REAL_NINJA "${CMAKE_MAKE_PROGRAM}" CACHE FILEPATH "" FORCE)
        endif()
        file(TO_NATIVE_PATH "${VBAM_REAL_NINJA}" VBAM_NINJA_NATIVE)
        set(VBAM_BUILD_WRAPPER "${CMAKE_BINARY_DIR}/vbam_build.cmd")
        file(WRITE "${VBAM_BUILD_WRAPPER}"
            "@echo off\r\nset \"PATH=${VBAM_VS_TOOL_PATHS_STR};%PATH%\"\r\n\"${VBAM_NINJA_NATIVE}\" %*\r\n"
        )
        set(CMAKE_MAKE_PROGRAM "${VBAM_BUILD_WRAPPER}" CACHE FILEPATH "" FORCE)
        unset(VBAM_NINJA_NATIVE)
    endif()

    # Override vcpkg's powershell path with a wrapper that prepends VS tool paths.
    # vcpkg's z_vcpkg_set_powershell_path() skips setup when Z_VCPKG_POWERSHELL_PATH
    # is already defined, so pre-defining it here makes every applocal.ps1 invocation
    # run with dumpbin available — even when ninja is called directly.
    file(TO_NATIVE_PATH "${POWERSHELL}" VBAM_PS_NATIVE)
    set(VBAM_PS_WRAPPER "${CMAKE_BINARY_DIR}/vbam_powershell.cmd")
    file(WRITE "${VBAM_PS_WRAPPER}"
        "@echo off\r\nset \"PATH=${VBAM_VS_TOOL_PATHS_STR};%PATH%\"\r\n\"${VBAM_PS_NATIVE}\" %*\r\n"
    )
    set(Z_VCPKG_POWERSHELL_PATH "${VBAM_PS_WRAPPER}" CACHE INTERNAL "" FORCE)

    unset(VBAM_VS_TOOL_PATHS_STR)
    unset(VBAM_PS_NATIVE)
endif()

if(APPLE)
    # ENABLE_METAL: build the Metal shaders (the wx port's Metal renderer).
    # Left to its default, a Metal compiler that is missing or does not run
    # only turns it off, with a warning; set ON on the command line, either
    # stops the configure (the nightly builds, which must ship it).
    if(DEFINED ENABLE_METAL)
        if(NOT DEFINED VBAM_ENABLE_METAL_DEFAULTED OR NOT ENABLE_METAL)
            set(VBAM_ENABLE_METAL_DEFAULTED FALSE CACHE INTERNAL "")
        endif()
    else()
        set(VBAM_ENABLE_METAL_DEFAULTED TRUE CACHE INTERNAL "")
    endif()
    option(ENABLE_METAL "Build the Metal shaders for the Metal renderer" ON)

    # Turned off after a configure that found the compiler: the ports go by
    # CMAKE_Metal_COMPILER.
    if(NOT ENABLE_METAL)
        unset(CMAKE_Metal_COMPILER)
        unset(CMAKE_Metal_COMPILER CACHE)
    endif()
endif()

if(APPLE AND ENABLE_METAL)
    include(CheckLanguage)
    include(MetalShaderSupport)

    # Locate the Metal compiler via the system xcrun with DEVELOPER_DIR unset.
    # The Nix build ships its own xcrun reimplementation (no metal tool) and
    # points DEVELOPER_DIR at the Nix SDK; using the host /usr/bin/xcrun finds
    # the real Xcode Metal toolchain, which is self-contained for the air64
    # target. The compiler is only used to build the shader metallib.
    execute_process(
        COMMAND ${CMAKE_COMMAND} -E env --unset=DEVELOPER_DIR
                /usr/bin/xcrun -f metal
        OUTPUT_STRIP_TRAILING_WHITESPACE
        OUTPUT_VARIABLE CMAKE_Metal_COMPILER
        ERROR_QUIET
    )

    if(NOT CMAKE_Metal_COMPILER)
        check_language(Metal)
    endif()

    # Since Xcode 26 the Metal compiler is a separate download (the Metal
    # Toolchain component) and xcrun finds a stub without it, which fails
    # every command: enable_language() would then stop the configure with
    # an error that does not say why.
    set(_metal_problem "")
    if(NOT CMAKE_Metal_COMPILER)
        set(_metal_problem "No Metal compiler was found")
    else()
        execute_process(
            COMMAND ${CMAKE_COMMAND} -E env --unset=DEVELOPER_DIR
                    "${CMAKE_Metal_COMPILER}" --version
            RESULT_VARIABLE _metal_version_result
            OUTPUT_QUIET
            ERROR_QUIET
        )
        if(NOT _metal_version_result EQUAL 0)
            set(_metal_problem
                "The Metal compiler at ${CMAKE_Metal_COMPILER} does not run")
        endif()
        unset(_metal_version_result)
    endif()

    if(_metal_problem)
        if(NOT VBAM_ENABLE_METAL_DEFAULTED)
            message(FATAL_ERROR "ENABLE_METAL is ON, but: ${_metal_problem}. "
                "Install it with: xcodebuild -downloadComponent MetalToolchain")
        endif()
        message(WARNING "${_metal_problem}; building without the Metal "
            "shaders. Install it with: xcodebuild -downloadComponent "
            "MetalToolchain")
        unset(CMAKE_Metal_COMPILER)
        unset(CMAKE_Metal_COMPILER CACHE)
    endif()
    unset(_metal_problem)

    if(CMAKE_Metal_COMPILER)
        enable_language(Metal)
    endif()
endif()

include(CTest)
include(FetchContent)
include(GNUInstallDirs)
include(Architecture)
# Before Options: option defaults such as ENABLE_LTO go by the build type.
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "Debug" CACHE STRING "Build Type" FORCE)
elseif(NOT CMAKE_BUILD_TYPE MATCHES "^(Release|Debug|RelWithDebInfo|MinSizeRel)$")
    message(FATAL_ERROR "Invalid CMAKE_BUILD_TYPE: '${CMAKE_BUILD_TYPE}', must be one of: 'Release', 'Debug', 'RelWithDebInfo' or 'MinSizeRel'")
endif()

include(Options)
include(Toolchain)
include(Dependencies)

# We target Windows XP for 32 bit Windows builds. Define WINXP here too so the
# compile macro always tracks the _WIN32_WINNT=0x0501 target; the WINXP CMake
# variable (set in Architecture.cmake) governs build-time logic separately.
if(WIN32 AND X86)
    add_compile_definitions(-DWINVER=0x0501 -D_WIN32_WINNT=0x0501 -DWINXP)
endif()

# Disable tests when not in a git checkout.
if(NOT EXISTS "${CMAKE_SOURCE_DIR}/.git")
    set(BUILD_TESTING OFF)
endif()

# The test executables are host binaries by nature -- ctest runs them on the
# machine doing the build -- so cross-compiling them for a phone produces
# something that cannot be run. They also link wx directly, without the
# wxQt/Android shims in src/wx/android-compat.cpp that the app target pulls in,
# so they do not even link. tools/android/build-android.sh passes
# -DBUILD_TESTING=OFF for this reason. The same goes for a classic Mac OS
# (Retro68) build, whose newlib does not have what googletest needs either.
if(ANDROID OR RETRO68)
    set(BUILD_TESTING OFF)
endif()

# Configure gtest
if(BUILD_TESTING)
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)

    if(NOT EXISTS ${CMAKE_SOURCE_DIR}/third_party/googletest/CMakeLists.txt)
        execute_process(
            COMMAND git submodule update --init --recursive -- third_party/googletest
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        )
    endif()

    if(EXISTS ${CMAKE_SOURCE_DIR}/third_party/googletest/CMakeLists.txt)
        add_subdirectory(./third_party/googletest)

        # Make sure not use fast-math optimizations for gtest
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" OR CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
            target_compile_options(gtest      PRIVATE -O3 -fno-fast-math -Wno-error -w -DGTEST_API_=/**/)
            target_compile_options(gtest_main PRIVATE -O3 -fno-fast-math -Wno-error -w -DGTEST_API_=/**/)
            target_compile_options(gmock      PRIVATE -O3 -fno-fast-math -Wno-error -w -DGTEST_API_=/**/)
            target_compile_options(gmock_main PRIVATE -O3 -fno-fast-math -Wno-error -w -DGTEST_API_=/**/)

            add_compile_definitions(-DGTEST_API_=/**/)
        endif()

        include(GoogleTest)
        include(GTestDiscoverTests)
    else()
        set(BUILD_TESTING OFF)
    endif()
endif()

if(NOT CMAKE_PREFIX_PATH AND (NOT ("$ENV{CMAKE_PREFIX_PATH}" STREQUAL "")))
    set(CMAKE_PREFIX_PATH "$ENV{CMAKE_PREFIX_PATH}")
endif()

if(EXISTS "${CMAKE_SOURCE_DIR}/.git")
    include(GitTagVersion)
    git_version(VBAM_VERSION VBAM_REVISION VBAM_VERSION_RELEASE)

    # only use the plugin to tie the configure state to the sha to force rebuilds
    # of files that depend on version.h
    include(GetGitRevisionDescription)
    get_git_head_revision(REFSPEC COMMITHASH)

    # Make sure old tags are gone from all clones.
    execute_process(
        COMMAND ${GIT_EXECUTABLE} tag -l
        OUTPUT_VARIABLE git_tags
        OUTPUT_STRIP_TRAILING_WHITESPACE
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    )

    string(REGEX REPLACE ";"     "\\\\;" git_tags_lines "${git_tags}")
    string(REGEX REPLACE "\r?\n" ";"     git_tags_lines "${git_tags_lines}")

    set(found_old_tags FALSE)

    foreach(tag ${git_tags_lines})
        if(NOT tag MATCHES "^v[0-9]")
            set(found_old_tags TRUE)
            break()
        endif()
    endforeach()

    if(found_old_tags)
        # Delete all tags and fetch them from the origin.

        foreach(tag ${git_tags_lines})
            execute_process(
                COMMAND ${GIT_EXECUTABLE} tag -d ${tag}
                OUTPUT_QUIET
                ERROR_QUIET
                WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
            )
        endforeach()

        execute_process(
            COMMAND ${GIT_EXECUTABLE} fetch --tags origin
            OUTPUT_QUIET
            ERROR_QUIET
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        )
    endif()
endif()

# no git or no tags, use ChangeLog
if(NOT VBAM_VERSION)
    include(ChangeLogVersion)
    changelog_version(VBAM_VERSION VBAM_REVISION VBAM_VERSION_RELEASE)
endif()

# Enable internationalization
set(LOCALEDIR share/locale)

# Set up the zip compressor program (used for release zips and translations).
#
# Info-ZIP zip is vendored under third_party/infozip and built when the
# machine has none of its own, so that a checkout is all a build needs. The
# target has to be added on every configure, not only the one that first
# failed to find a zip, hence the ZIP_PROGRAM_TARGET flag rather than a test
# of the cache entry.
set(ZIP_PROGRAM_TARGET "")

if(NOT ZIP_PROGRAM)
    find_program(ZIP_PROGRAM zip DOC "zip compressor executable")
endif()

if(NOT ZIP_PROGRAM)
    # The build runs this program, so it has to be built for the machine
    # doing the building, which a cross toolchain cannot do.
    if(CMAKE_CROSSCOMPILING)
        message(FATAL_ERROR
            "No zip program was found. This is a cross build, so the vendored "
            "Info-ZIP zip cannot stand in for one: it would be built for the "
            "target and the build has to run it here. Install zip, or pass "
            "-DZIP_PROGRAM=<path to a zip that runs on this machine>.")
    endif()

    add_subdirectory(third_party/infozip)

    # Consumers name this in a DEPENDS list or add_dependencies() so that the
    # program is built before the first command that runs it.
    set(ZIP_PROGRAM_TARGET infozip-zip)
    set(ZIP_PROGRAM "${CMAKE_BINARY_DIR}/zip${CMAKE_EXECUTABLE_SUFFIX}")
endif()

# When ZIP_PROGRAM is cached, ENV{PATH} must be set every time.
if(ZIP_PROGRAM)
    get_filename_component(ZIP_PROGRAM_DIR ${ZIP_PROGRAM} DIRECTORY)
    # ENV{PATH} runs host tools, so it is the host that decides the separator.
    # WIN32 is the target, and is true for a MinGW cross build from Unix.
    if(CMAKE_HOST_WIN32)
        set(ENV{PATH} "${ZIP_PROGRAM_DIR};$ENV{PATH}")
    else()
        set(ENV{PATH} "${ZIP_PROGRAM_DIR}:$ENV{PATH}")
    endif()
endif()

if(NOT TRANSLATIONS_ONLY)
    add_subdirectory(third_party/include/nonstd)
    add_subdirectory(third_party/include/stb)
    add_subdirectory(third_party/include/ghc)

    if(ENABLE_VULKAN)
        include_directories(third_party/dlss-nr-on-vulkan/src/ref)
        # The vendored project registers its own ctest suite: a C/Python
        # reference comparison plus the publish and claims linters of its
        # source tree. Those check upstream, not us, and they need a Python
        # environment and reference blobs our build never produces, so they
        # only ever fail in `ctest` here. A normal variable, so that build
        # trees configured before this also stop registering them.
        set(NR_BUILD_TESTS OFF)
        add_subdirectory(third_party/dlss-nr-on-vulkan)
    endif()

    if(ENABLE_LINK)
        include_directories(third_party/sfml/include)
        add_subdirectory(third_party/sfml/src/SFML/System  EXCLUDE_FROM_ALL)
        add_subdirectory(third_party/sfml/src/SFML/Network EXCLUDE_FROM_ALL)
        set(SFML_INCLUDE_DIR ${CMAKE_SOURCE_DIR}/third_party/sfml/include)
        set(SFML_LIBRARIES sfml-system sfml-network)

        # No LTO for SFML under MinGW GCC, for the reason wxSparkle has none
        # (src/wx/CMakeLists.txt): GNU ld's PE backend does not merge an LTO
        # object's .gnu.linkonce copy of an inline function with a plain
        # object's COMDAT copy. In C++14 both sfml-system and wxSparkle carry
        # ghc::filesystem's inline code, and the XP link of 2026-12-25 failed
        # with "multiple definition" for each of them between SFML's Utils.cpp
        # and wxSparkle's updatedownloader.cpp. sfml-network goes with it so
        # the two archives are built alike.
        if(MINGW AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            set_target_properties(sfml-system sfml-network PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF)
        endif()
    endif()

    if(ENABLE_UPNP)
        add_subdirectory(third_party/miniupnpc EXCLUDE_FROM_ALL)
    endif()

    add_subdirectory(src/core)
    add_subdirectory(src/components)
    # The SDL and libretro frontends are desktop/RetroArch targets; the Android
    # deliverable is the wxQt app, so skip them there.
    if(NOT ANDROID)
        add_subdirectory(src/sdl)
        add_subdirectory(src/libretro)
    endif()
endif()

add_subdirectory(src/wx)
add_subdirectory(po/wxvbam)

if(NOT TRANSLATIONS_ONLY)
    add_subdirectory(src/qt)
endif()

set(CPACK_GENERATOR "ZIP")
set(CPACK_SOURCE_GENERATOR "TGZ")
set(CPACK_PACKAGE_VERSION_MAJOR "2")
set(CPACK_PACKAGE_VERSION_MINOR "0")
set(CPACK_PACKAGE_VERSION_PATCH "0-Git-${COMMITHASH}")
list(APPEND CPACK_SOURCE_IGNORE_FILES "${CMAKE_CURRENT_SOURCE_DIR}/win32-deps")
include(CPack)
