# The frontend selection drives which ports end up in VCPKG_DEPS and
# VCPKG_DEPS_OPTIONAL. The top-level CMakeLists.txt includes this module and
# builds those lists from the same options, but include it here as well so this
# file does not silently depend on that ordering.
include(FrontendOptions)

if(TRANSLATIONS_ONLY)
    return()
endif()

# On Windows, if cl.exe is not already in the PATH but Visual Studio is installed,
# automatically load the VS build environment for the host architecture.
# Skip this when running inside an MSYS2 shell (MinGW/UCRT64/etc.).
if(WIN32 AND "$ENV{MSYSTEM}" STREQUAL "")
    find_program(VBAM_CL_EXE_CHECK NAME cl.exe HINTS ENV PATH)

    if(NOT VBAM_CL_EXE_CHECK)
        # Locate vswhere.exe, which ships with VS 2017+ installer.
        # $ENV{ProgramFiles(x86)} is not valid CMake syntax; use cmd to expand it.
        execute_process(
            COMMAND cmd /c "echo %ProgramFiles(x86)%"
            OUTPUT_VARIABLE VBAM_PROG_FILES_X86
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET
        )

        find_program(VBAM_VSWHERE
            NAME vswhere.exe
            HINTS "${VBAM_PROG_FILES_X86}/Microsoft Visual Studio/Installer"
            NO_DEFAULT_PATH
        )

        unset(VBAM_PROG_FILES_X86)

        unset(VBAM_VS_INSTALL_PATH)

        if(VBAM_VSWHERE)
            execute_process(
                COMMAND "${VBAM_VSWHERE}" -latest -property installationPath
                OUTPUT_VARIABLE VBAM_VS_INSTALL_PATH
                OUTPUT_STRIP_TRAILING_WHITESPACE
                ERROR_QUIET
            )
        endif()

        unset(VBAM_VSWHERE CACHE)

        # Fallback: check registry for VS 2015.
        if(NOT VBAM_VS_INSTALL_PATH)
            get_filename_component(VBAM_VS2015_INSTALLDIR
                "[HKEY_LOCAL_MACHINE\\SOFTWARE\\WOW6432Node\\Microsoft\\VisualStudio\\14.0;InstallDir]"
                ABSOLUTE CACHE
            )

            if(VBAM_VS2015_INSTALLDIR AND EXISTS "${VBAM_VS2015_INSTALLDIR}")
                # InstallDir is the IDE directory; go up three levels to reach the install root.
                get_filename_component(VBAM_VS_INSTALL_PATH "${VBAM_VS2015_INSTALLDIR}/../../.." ABSOLUTE)
            endif()

            unset(VBAM_VS2015_INSTALLDIR CACHE)
        endif()

        if(VBAM_VS_INSTALL_PATH)
            # VS 2017+: vcvarsall.bat lives under VC/Auxiliary/Build/.
            set(VBAM_VCVARSALL "${VBAM_VS_INSTALL_PATH}/VC/Auxiliary/Build/vcvarsall.bat")

            # VS 2015 and earlier: vcvarsall.bat lives directly under VC/.
            if(NOT EXISTS "${VBAM_VCVARSALL}")
                set(VBAM_VCVARSALL "${VBAM_VS_INSTALL_PATH}/VC/vcvarsall.bat")
            endif()

            if(EXISTS "${VBAM_VCVARSALL}")
                # Select the native host architecture for the VS toolchain.
                if("$ENV{PROCESSOR_ARCHITECTURE}" STREQUAL "AMD64"
                        OR DEFINED ENV{PROCESSOR_ARCHITEW6432})
                    set(VBAM_VS_ARCH x64)
                elseif("$ENV{PROCESSOR_ARCHITECTURE}" STREQUAL "ARM64")
                    set(VBAM_VS_ARCH arm64)
                else()
                    set(VBAM_VS_ARCH x86)
                endif()

                message(STATUS "Loading Visual Studio ${VBAM_VS_ARCH} environment from: ${VBAM_VCVARSALL}")

                # Write a temporary batch file so cmd quoting is unambiguous.
                set(VBAM_VS_ENV_SCRIPT "${CMAKE_BINARY_DIR}/vbam_vs_env.bat")
                file(WRITE "${VBAM_VS_ENV_SCRIPT}"
                    "@echo off\r\ncall \"${VBAM_VCVARSALL}\" ${VBAM_VS_ARCH}\r\nset\r\n"
                )

                execute_process(
                    COMMAND cmd /c "${VBAM_VS_ENV_SCRIPT}"
                    OUTPUT_VARIABLE VBAM_VS_ENV
                    OUTPUT_STRIP_TRAILING_WHITESPACE
                    RESULT_VARIABLE VBAM_VS_ENV_RESULT
                    ERROR_QUIET
                )

                file(REMOVE "${VBAM_VS_ENV_SCRIPT}")
                unset(VBAM_VS_ENV_SCRIPT)

                if(VBAM_VS_ENV_RESULT EQUAL 0 AND VBAM_VS_ENV)
                    # Save the original PATH so tools like git are not lost when
                    # vcvarsall.bat replaces it with VS-only directories.
                    set(VBAM_ORIGINAL_PATH "$ENV{PATH}")

                    # Write to a temp file and use file(STRINGS) to parse line-by-line.
                    # This avoids the CMake list-separator bug: PATH, LIB, INCLUDE, etc.
                    # all contain semicolons in their values, which string(REPLACE) would
                    # turn into CMake list separators and shred the values.
                    set(VBAM_VS_ENV_FILE "${CMAKE_BINARY_DIR}/vbam_vs_env_output.txt")
                    file(WRITE "${VBAM_VS_ENV_FILE}" "${VBAM_VS_ENV}")
                    unset(VBAM_VS_ENV)

                    file(STRINGS "${VBAM_VS_ENV_FILE}" VBAM_VS_ENV_LINES)
                    file(REMOVE "${VBAM_VS_ENV_FILE}")
                    unset(VBAM_VS_ENV_FILE)

                    foreach(line IN LISTS VBAM_VS_ENV_LINES)
                        if(line MATCHES "^([^=]+)=(.*)")
                            set(ENV{${CMAKE_MATCH_1}} "${CMAKE_MATCH_2}")
                        endif()
                    endforeach()

                    unset(VBAM_VS_ENV_LINES)

                    # Save VS-only tool paths (before restoring original PATH) so
                    # the build-time wrapper can prepend them to PATH for tools
                    # like dumpbin that vcpkg post-build scripts depend on.
                    set(VBAM_VS_TOOL_PATHS "$ENV{PATH}" CACHE STRING "" FORCE)

                    # Append the original PATH so pre-existing tools remain reachable.
                    set(ENV{PATH} "$ENV{PATH};${VBAM_ORIGINAL_PATH}")
                    unset(VBAM_ORIGINAL_PATH)

                    message(STATUS "Visual Studio environment loaded successfully.")

                    # Cache INCLUDE and LIB so CMakeLists.txt can embed them as
                    # explicit compile/link flags. The build step (ninja) runs in a
                    # separate process that does not inherit cmake's environment.
                    set(VBAM_VS_INCLUDE_DIRS $ENV{INCLUDE} CACHE STRING "" FORCE)
                    set(VBAM_VS_LIB_DIRS     $ENV{LIB}     CACHE STRING "" FORCE)
                else()
                    message(WARNING "Failed to load Visual Studio environment (exit code: ${VBAM_VS_ENV_RESULT}).")
                endif()

                unset(VBAM_VS_ENV)
                unset(VBAM_VS_ENV_RESULT)
                unset(VBAM_VS_ARCH)
            endif()

            unset(VBAM_VCVARSALL)
            unset(VBAM_VS_INSTALL_PATH)
        endif()
    endif()

    unset(VBAM_CL_EXE_CHECK CACHE)
endif()

if(NOT DEFINED VCPKG_TARGET_TRIPLET)
    if(NOT WIN32)
        return()
    endif()

    # Check if we are in an MSVC environment.
    find_program(cl_exe_path NAME cl.exe HINTS ENV PATH)

    if(ENV{CXX} MATCHES "cl.exe$" OR cl_exe_path)
        # Infer the architecture from the LIB folders.
        foreach(lib $ENV{LIB})
            if(lib MATCHES "x64$")
                set(VBAM_VCPKG_PLATFORM "x64-windows-static")
                break()
            endif()
            if(lib MATCHES "x86$")
                set(VBAM_VCPKG_PLATFORM "x86-windows-static")
                break()
            endif()
            if(lib MATCHES "ARM64$")
                set(VBAM_VCPKG_PLATFORM "arm64-windows-static")
                break()
            endif()
        endforeach()

        # If all else fails, try to use a sensible default.
        if(NOT DEFINED VBAM_VCPKG_PLATFORM)
            set(VBAM_VCPKG_PLATFORM "x64-windows-static")
        endif()

        unset(cl_exe_path)
    elseif (NOT DEFINED CMAKE_CXX_COMPILER)
        # No way to infer the compiler.
        return()

    elseif(${CMAKE_CXX_COMPILER} MATCHES "clang-cl.exe$" OR ${CMAKE_CXX_COMPILER} MATCHES "clang-cl$")
        # For stand-alone clang-cl, assume x64.
        set(VBAM_VCPKG_PLATFORM "x64-windows-static")
    endif()

    if (NOT DEFINED VBAM_VCPKG_PLATFORM)
        # Probably not an MSVC environment.
        return()
    endif()

    set(VCPKG_TARGET_TRIPLET ${VBAM_VCPKG_PLATFORM} CACHE STRING "Vcpkg target triplet (ex. x64-windows-static)" FORCE)
    message(STATUS "Inferred VCPKG_TARGET_TRIPLET=${VCPKG_TARGET_TRIPLET}")
endif()

# vcpkg's community arm-android triplet still passes -DANDROID_ARM_NEON=OFF, and
# NDK r29 removed that opt-out: android-legacy.toolchain.cmake now fails outright
# with "Disabling Neon is no longer supported", so compiler detection dies before
# anything is built. arm-neon-android is the same triplet with Neon on, and it is
# the only armeabi-v7a configuration the NDK still accepts -- every armv7 device
# Android still supports has Neon, which is why the opt-out went away. Take the
# old name and build the one that works, so existing invocations keep running.
if(VCPKG_TARGET_TRIPLET STREQUAL "arm-android")
    set(VCPKG_TARGET_TRIPLET "arm-neon-android"
        CACHE STRING "Vcpkg target triplet (ex. x64-windows-static)" FORCE)
    message(STATUS
        "Triplet arm-android rewritten to arm-neon-android: NDK r29 requires Neon on armeabi-v7a")
endif()

# The triplet for the machine running the build, settled here alongside the
# target one and always set, whatever the target turns out to be.
#
# vcpkg.cmake has no host triplet of its own to fall back on: without one it
# forces VCPKG_USE_HOST_TOOLS off and puts the *target* triplet's tools
# directory on CMAKE_PROGRAM_PATH, so in a cross build every find_program()
# hands the build an executable this machine cannot run -- an arm64
# glslangValidator on an x64 host, which Windows refuses ("not compatible with
# the version of Windows you're running"), or an Android one, which it cannot
# make sense of at all. The build does run glslangValidator, so this is not
# theoretical.
#
# This is a property of the machine and nothing else, so it is read off the
# machine: x64-windows on Windows unless the host really is arm64, and the
# equivalent elsewhere. The architecture is asked of the environment rather
# than of CMAKE_HOST_SYSTEM_PROCESSOR, which project() has not set yet at this
# point.
if(NOT DEFINED VCPKG_HOST_TRIPLET OR VCPKG_HOST_TRIPLET STREQUAL "")
    if(CMAKE_HOST_WIN32)
        set(vbam_host_machine "$ENV{PROCESSOR_ARCHITECTURE}$ENV{PROCESSOR_ARCHITEW6432}")
        set(vbam_host_os      windows)
    else()
        execute_process(
            COMMAND uname -m
            OUTPUT_VARIABLE vbam_host_machine
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET
        )

        if(CMAKE_HOST_APPLE)
            set(vbam_host_os osx)
        else()
            set(vbam_host_os linux)
        endif()
    endif()

    if(vbam_host_machine MATCHES "[aA][rR][mM]64|[aA][aA][rR][cC][hH]64")
        set(vbam_host_arch arm64)
    else()
        set(vbam_host_arch x64)
    endif()

    set(VCPKG_HOST_TRIPLET "${vbam_host_arch}-${vbam_host_os}"
        CACHE STRING "Vcpkg host triplet" FORCE)

    unset(vbam_host_machine)
    unset(vbam_host_os)
    unset(vbam_host_arch)
endif()

set(VCPKG_USE_HOST_TOOLS ON CACHE BOOL "Use vcpkg host tools" FORCE)

if(VCPKG_HOST_TRIPLET STREQUAL VCPKG_TARGET_TRIPLET)
    message(STATUS "Native build for ${VCPKG_TARGET_TRIPLET}")
else()
    message(STATUS
        "Building for ${VCPKG_TARGET_TRIPLET}: host tools come from ${VCPKG_HOST_TRIPLET}")
endif()

# Remember a toolchain file the caller already selected.
#
# vcpkg_set_toolchain() below points CMAKE_TOOLCHAIN_FILE at vcpkg.cmake, which
# would throw away the caller's choice - and with it the cross-compilation
# setup. Qt's qt-cmake wrapper passes qt.toolchain.cmake through the
# CMAKE_TOOLCHAIN_FILE *environment* variable rather than -D, so without this
# an Android configure silently falls back to the host compiler.
#
# When one is found it stays as CMAKE_TOOLCHAIN_FILE and vcpkg.cmake is included
# next to it at the bottom of this file, which is all vcpkg needs for its
# find_package() integration and prefix paths.
if(NOT DEFINED VBAM_OUTER_TOOLCHAIN_FILE)
    set(vbam_outer_toolchain "")

    if(NOT "${CMAKE_TOOLCHAIN_FILE}" STREQUAL "")
        set(vbam_outer_toolchain "${CMAKE_TOOLCHAIN_FILE}")
    elseif(NOT "$ENV{CMAKE_TOOLCHAIN_FILE}" STREQUAL "")
        set(vbam_outer_toolchain "$ENV{CMAKE_TOOLCHAIN_FILE}")
    endif()

    # vcpkg's own toolchain is not an "outer" one, we load it unconditionally.
    if(vbam_outer_toolchain MATCHES "buildsystems/vcpkg\\.cmake$")
        set(vbam_outer_toolchain "")
    endif()

    # Cached because CMAKE_TOOLCHAIN_FILE gets rewritten below, and re-configures
    # of an existing build directory are usually run through plain cmake rather
    # than the qt-cmake wrapper that set the environment variable.
    set(VBAM_OUTER_TOOLCHAIN_FILE "${vbam_outer_toolchain}"
        CACHE INTERNAL "Caller-supplied toolchain file loaded alongside vcpkg")

    unset(vbam_outer_toolchain)
endif()

if(VBAM_OUTER_TOOLCHAIN_FILE)
    message(STATUS "Using caller-supplied toolchain file: ${VBAM_OUTER_TOOLCHAIN_FILE}")
endif()

# Android: hand the NDK toolchain to vcpkg. Nothing else selects a cross
# compiler - the vcpkg triplet only sets VCPKG_CMAKE_SYSTEM_NAME for vcpkg's own
# port builds, and the Qt toolchain chainloads whatever
# VCPKG_CHAINLOAD_TOOLCHAIN_FILE names, so setting it here serves both.
# ANDROID_SDK_ROOT is part of what this block exports, so a build directory
# configured before it was set here has to be able to pick it up: run again when
# it is missing, even though VCPKG_CHAINLOAD_TOOLCHAIN_FILE is already cached.
# Rediscovery is only environment lookups and one glob.
if(VCPKG_TARGET_TRIPLET MATCHES "-android$"
        AND (NOT VCPKG_CHAINLOAD_TOOLCHAIN_FILE OR NOT ANDROID_SDK_ROOT))
    set(vbam_android_ndk "")

    foreach(ndk_var CMAKE_ANDROID_NDK ANDROID_NDK_ROOT ANDROID_NDK ANDROID_NDK_HOME)
        if(NOT "${${ndk_var}}" STREQUAL "")
            set(vbam_android_ndk "${${ndk_var}}")
            break()
        endif()

        if(NOT "$ENV{${ndk_var}}" STREQUAL "")
            set(vbam_android_ndk "$ENV{${ndk_var}}")
            break()
        endif()
    endforeach()

    # The SDK root is wanted in its own right, not just as somewhere to look for
    # an NDK: Qt's androiddeployqt support reads ANDROID_SDK_ROOT to find
    # build-tools and the platform jars, and fails with 'Could not locate
    # Android SDK build tools under "/build-tools"' when it is unset.
    set(vbam_android_sdk "")

    foreach(sdk_var ANDROID_SDK_ROOT ANDROID_HOME ANDROID_SDK_HOME)
        if(NOT "${${sdk_var}}" STREQUAL "")
            set(vbam_android_sdk "${${sdk_var}}")
            break()
        endif()

        if(NOT "$ENV{${sdk_var}}" STREQUAL "")
            set(vbam_android_sdk "$ENV{${sdk_var}}")
            break()
        endif()
    endforeach()

    # Fall back to the newest NDK installed under the SDK root.
    if(vbam_android_ndk STREQUAL "" AND vbam_android_sdk)
        file(GLOB vbam_android_ndks "${vbam_android_sdk}/ndk/*")
        list(FILTER vbam_android_ndks INCLUDE REGEX "/[0-9]")
        list(SORT  vbam_android_ndks COMPARE NATURAL)
        list(POP_BACK vbam_android_ndks vbam_android_ndk)
        unset(vbam_android_ndks)
    endif()

    # And the other way round: an NDK installed at <sdk>/ndk/<version> names the
    # SDK it belongs to, which covers pointing only ANDROID_NDK_HOME at it.
    if(vbam_android_sdk STREQUAL "" AND vbam_android_ndk MATCHES "^(.+)/ndk/[^/]+/?$")
        set(vbam_android_sdk "${CMAKE_MATCH_1}")
    endif()

    if(NOT vbam_android_ndk OR NOT EXISTS "${vbam_android_ndk}/build/cmake/android.toolchain.cmake")
        message(FATAL_ERROR
            "Triplet '${VCPKG_TARGET_TRIPLET}' needs the Android NDK, but no NDK was found. "
            "Set ANDROID_NDK_HOME (or -DANDROID_NDK_ROOT=<path>) to an NDK containing "
            "build/cmake/android.toolchain.cmake."
        )
    endif()

    set(VCPKG_CHAINLOAD_TOOLCHAIN_FILE "${vbam_android_ndk}/build/cmake/android.toolchain.cmake"
        CACHE FILEPATH "Toolchain file chainloaded by vcpkg" FORCE)

    message(STATUS "Android NDK toolchain: ${VCPKG_CHAINLOAD_TOOLCHAIN_FILE}")

    # Qt's Android support and androiddeployqt look the SDK and NDK up under
    # these names, and the NDK toolchain itself reads ANDROID_ABI.
    if(NOT ANDROID_NDK_ROOT)
        set(ANDROID_NDK_ROOT "${vbam_android_ndk}" CACHE PATH "Path to the Android NDK" FORCE)
    endif()

    if(NOT ANDROID_SDK_ROOT AND vbam_android_sdk)
        set(ANDROID_SDK_ROOT "${vbam_android_sdk}" CACHE PATH "Path to the Android SDK" FORCE)
    endif()

    # ANDROID_ABI is what the NDK toolchain reads, and it has no idea about the
    # vcpkg triplet: left unset it defaults to armeabi-v7a, so an arm64-android
    # configure would quietly build 32-bit ARM code against 64-bit vcpkg
    # packages. This runs before project(), so CMAKE_ANDROID_ARCH_ABI is not set
    # yet either and the triplet is the only thing naming the target.
    if(NOT ANDROID_ABI)
        if(CMAKE_ANDROID_ARCH_ABI)
            set(vbam_android_abi "${CMAKE_ANDROID_ARCH_ABI}")
        elseif(VCPKG_TARGET_TRIPLET STREQUAL "arm64-android")
            set(vbam_android_abi "arm64-v8a")
        elseif(VCPKG_TARGET_TRIPLET STREQUAL "arm-neon-android")
            set(vbam_android_abi "armeabi-v7a")
        elseif(VCPKG_TARGET_TRIPLET STREQUAL "x64-android")
            set(vbam_android_abi "x86_64")
        elseif(VCPKG_TARGET_TRIPLET STREQUAL "x86-android")
            set(vbam_android_abi "x86")
        elseif(VCPKG_TARGET_TRIPLET STREQUAL "riscv64-android")
            set(vbam_android_abi "riscv64")
        else()
            set(vbam_android_abi "")
        endif()

        if(vbam_android_abi)
            set(ANDROID_ABI "${vbam_android_abi}" CACHE STRING "Android ABI" FORCE)
            message(STATUS "Android ABI for triplet ${VCPKG_TARGET_TRIPLET}: ${ANDROID_ABI}")
        endif()

        unset(vbam_android_abi)
    endif()

    # The API level to compile against. Every vcpkg *-android triplet builds its
    # ports against API 28 (VCPKG_CMAKE_SYSTEM_VERSION), which is also the app's
    # own minimum (QT_ANDROID_MIN_SDK_VERSION in src/wx/CMakeLists.txt), but the
    # NDK toolchain defaults to the oldest API it still supports. Compiling at
    # that older level against API-28 ports breaks at link time on symbols the
    # older headers define as macros -- stdin, stderr, __fread_chk and friends.
    if(NOT ANDROID_PLATFORM AND NOT ANDROID_NATIVE_API_LEVEL AND NOT CMAKE_SYSTEM_VERSION)
        set(ANDROID_PLATFORM "android-28" CACHE STRING "Android API level" FORCE)
        message(STATUS "Android API level: ${ANDROID_PLATFORM}")
    endif()

    unset(vbam_android_ndk)
    unset(vbam_android_sdk)
endif()

if(WIN32 AND VCPKG_TARGET_TRIPLET MATCHES "^x86-mingw")
    find_program(make_path NAME mingw32-make.exe)

    if(NOT make_path)
        # Assume MSYS2 MinGW32 toolchain.
        set(ENV{PATH} "C:/msys64/mingw32/bin;$ENV{PATH}")
    endif()
endif()

if(WIN32 AND VCPKG_TARGET_TRIPLET MATCHES "^x64-mingw")
    find_program(make_path NAME mingw32-make.exe)

    if(NOT make_path)
        # Assume MSYS2 MinGW32 toolchain.
        set(ENV{PATH} "C:/msys64/clang64/bin;$ENV{PATH}")
    endif()
endif()

# Detect MSVC toolkit version for binary package URL path.
# v143 = VS 2022 (VCToolsVersion env var starts with 14.3).
# No trailing separator: vcpkg_binary_package_dir() appends one only when there
# is a subdirectory, so a URL never ends up with an empty path part.
set(VBAM_VCPKG_TOOLKIT_SUBDIR "")
if("$ENV{VCToolsVersion}" MATCHES "^14\\.[34]")
    set(VBAM_VCPKG_TOOLKIT_SUBDIR "v143")
endif()

function(vcpkg_check_git_status git_status)
    # The VS vcpkg component cannot be written to without elevation.
    if(NOT git_status EQUAL 0 AND NOT VCPKG_ROOT MATCHES "Visual Studio")
        message(FATAL_ERROR "Error updating vcpkg from git, please make sure git for windows is installed correctly, it can be installed from Visual Studio components")
    endif()
endfunction()



function(vcpkg_is_installed pkg_name pkg_ver pkg_triplet powershell outvar)
    set(${outvar} FALSE PARENT_SCOPE)

    unset(CMAKE_MATCH_1)
    string(REGEX REPLACE "-r([0-9]+)\$" "" pkg_ver ${pkg_ver})
    set(pkg_rev ${CMAKE_MATCH_1})

    string(REPLACE "-" "." pkg_ver ${pkg_ver})

    if(NOT DEFINED VCPKG_INSTALLED_COUNT)
        execute_process(
            COMMAND ${powershell}
                -executionpolicy bypass -noprofile
                -command "import-module '${CMAKE_BINARY_DIR}/vcpkg-binpkg/vcpkg-binpkg.psm1'; vcpkg-list"
            OUTPUT_VARIABLE vcpkg_list_text
        )

        string(REGEX REPLACE "\r?\n" ";" vcpkg_list_raw "${vcpkg_list_text}")

        set(VCPKG_INSTALLED_COUNT 0 CACHE INTERNAL "Number of installed vcpkg packages" FORCE)
        set(VCPKG_INSTALLED_FEATURES "")

        foreach(pkg ${vcpkg_list_raw})
            # A feature is listed under its port as a row of its own, carrying
            # a description where the port carries a version -- so the match
            # below, which wants a version, never sees one. Which features a
            # port was built with is the one thing its name does not say, and
            # the only place it is written down.
            if(pkg MATCHES "^([A-Za-z0-9_.+-]+)\\[([^]]+)\\]:([^ ]+)")
                list(APPEND VCPKG_INSTALLED_FEATURES
                     "${CMAKE_MATCH_1}[${CMAKE_MATCH_2}]:${CMAKE_MATCH_3}")
                continue()
            endif()

            if(NOT pkg MATCHES "^([^:[]+)[^:]*:([^ ]+) +([0-9][^ ]*) +.*\$")
                continue()
            endif()
            set(inst_pkg_name    ${CMAKE_MATCH_1})
            set(inst_pkg_ver     ${CMAKE_MATCH_3})
            set(inst_pkg_triplet ${CMAKE_MATCH_2})

            unset(CMAKE_MATCH_1)
            string(REGEX REPLACE "#([0-9]+)\$" "" inst_pkg_ver ${inst_pkg_ver})
            if(CMAKE_MATCH_1)
                set(inst_pkg_rev ${CMAKE_MATCH_1})
            else()
                set(inst_pkg_rev FALSE)
            endif()

            string(REPLACE "-" "." inst_pkg_ver ${inst_pkg_ver})

            list(APPEND VCPKG_INSTALLED ${inst_pkg_name} ${inst_pkg_ver} ${inst_pkg_rev} ${inst_pkg_triplet})
            math(EXPR VCPKG_INSTALLED_COUNT "${VCPKG_INSTALLED_COUNT} + 1")
        endforeach()
        set(VCPKG_INSTALLED           ${VCPKG_INSTALLED}           CACHE INTERNAL "List of installed vcpkg packages"   FORCE)
        set(VCPKG_INSTALLED_COUNT     ${VCPKG_INSTALLED_COUNT}     CACHE INTERNAL "Number of installed vcpkg packages" FORCE)
        set(VCPKG_INSTALLED_FEATURES "${VCPKG_INSTALLED_FEATURES}" CACHE INTERNAL "Installed vcpkg port features"     FORCE)
    endif()

    if(NOT VCPKG_INSTALLED_COUNT GREATER 0)
        return()
    endif()

    math(EXPR idx_max "(${VCPKG_INSTALLED_COUNT} - 1) * 4")

    foreach(idx RANGE 0 ${idx_max} 4)
        math(EXPR idx_ver     "${idx} + 1")
        math(EXPR idx_rev     "${idx} + 2")
        math(EXPR idx_triplet "${idx} + 3")
        list(GET VCPKG_INSTALLED ${idx}         inst_pkg_name)
        list(GET VCPKG_INSTALLED ${idx_ver}     inst_pkg_ver)
        list(GET VCPKG_INSTALLED ${idx_rev}     inst_pkg_rev)
        list(GET VCPKG_INSTALLED ${idx_triplet} inst_pkg_triplet)

        if(NOT inst_pkg_triplet STREQUAL pkg_triplet)
            continue()
        endif()

        # The name has to hold for either arm. AND binds tighter than OR, so
        # written without the outer parentheses this asked for the name on the
        # first arm only, and any package of the triplet carrying the same
        # version satisfied the second.
        if(inst_pkg_name STREQUAL pkg_name
            AND (pkg_ver VERSION_LESS inst_pkg_ver
                OR (pkg_ver VERSION_EQUAL inst_pkg_ver
                    AND ((NOT pkg_rev AND NOT inst_pkg_rev)
                        OR (pkg_rev AND inst_pkg_rev AND (NOT pkg_rev GREATER inst_pkg_rev))))))

            set(${outvar} TRUE PARENT_SCOPE)
            return()
        endif()
    endforeach()
endfunction()

# Path under the binary package host for one triplet. The toolkit
# subdirectory applies only to the triplet being built for, and is appended
# only when there is one.
function(vcpkg_binary_package_dir triplet outvar)
    set(pkg_dir "${triplet}")

    if(triplet STREQUAL VCPKG_TARGET_TRIPLET AND VBAM_VCPKG_TOOLKIT_SUBDIR)
        set(pkg_dir "${triplet}/${VBAM_VCPKG_TOOLKIT_SUBDIR}")
    endif()

    set(${outvar} "${pkg_dir}" PARENT_SCOPE)
endfunction()

# How long a downloaded package listing stays good, in seconds. The host
# rebuilds nightly, so this is a few hours: long enough that the configure a
# build runs on its way past does not go to the network every time, short
# enough that a listing is never far behind what the host actually has. Set it
# to 0 to fetch a fresh listing on every configure.
if(NOT DEFINED VCPKG_PACKAGE_LIST_MAX_AGE)
    set(VCPKG_PACKAGE_LIST_MAX_AGE 14400)
endif()

function(get_triplet_package_list triplet)
    set(pkg_list_file "${CMAKE_BINARY_DIR}/binary_package_list_${triplet}.html")

    # A listing is a snapshot of what the host had when it was fetched, and the
    # host rebuilds. Once a port's version moves, the zip the old listing names
    # is gone and the download of it 404s -- which reads here as a package that
    # failed rather than a listing that expired, and every port it happens to
    # gets built from source instead. Kept for the life of the build directory,
    # as it was, that is where a listing ends up. So it expires.
    set(pkg_list_stale_copy "")

    if(EXISTS "${pkg_list_file}")
        file(TIMESTAMP "${pkg_list_file}" pkg_list_mtime "%s" UTC)
        string(TIMESTAMP pkg_list_now "%s" UTC)

        # Neither should come back empty, but a timestamp that could not be
        # read is no reason to throw away a listing that would otherwise have
        # been kept.
        if(NOT pkg_list_mtime OR NOT pkg_list_now)
            return()
        endif()

        math(EXPR pkg_list_age "${pkg_list_now} - ${pkg_list_mtime}")

        if(pkg_list_age LESS "${VCPKG_PACKAGE_LIST_MAX_AGE}")
            return()
        endif()

        # Held onto until a fresh one is in hand. The fetch below removes what
        # a failed download left behind, and with the host unreachable the
        # listing from last time still names most of what is there: going from
        # a stale listing to none would turn a configure that is merely behind
        # into one that builds every port from source.
        set(pkg_list_stale_copy "${pkg_list_file}.stale")
        file(REMOVE "${pkg_list_stale_copy}")
        file(RENAME "${pkg_list_file}" "${pkg_list_stale_copy}")

        math(EXPR pkg_list_age_hours "${pkg_list_age} / 3600")

        message(STATUS
            "The vcpkg binary package list for '${triplet}' is "
            "${pkg_list_age_hours}h old; fetching it again.")
    endif()

    vcpkg_binary_package_dir("${triplet}" pkg_dir)

    # A file(DOWNLOAD) with no timeout waits for the other end forever, and a
    # configure that has reached this point has already said what it is doing,
    # so a server that accepts the connection and then goes quiet reads as a
    # build hung after the overlay checkout.
    #
    # Asked for more than once, and with a ceiling low enough that failing is
    # quick. A listing is a few kilobytes and arrives in a tenth of a second
    # over a path that works, so fifteen seconds is not a slow reply but a
    # reply that is never coming -- and a retry is worth more than the wait,
    # because each attempt opens its own connection from a new source port.
    # Where a route is chosen per flow, that is a fresh draw rather than
    # another go at the same broken path: three draws leave a couple of percent
    # of the failure a single one has.
    #
    # The ceiling has to be a plain TIMEOUT. INACTIVITY_TIMEOUT measures a
    # transfer that has slowed to nothing, and a connection that is never
    # answered has no transfer to measure -- it would sit through the kernel's
    # own SYN retries instead, some two minutes of them.
    set(pkg_list_attempts 3)

    foreach(pkg_list_attempt RANGE 1 ${pkg_list_attempts})
        file(
            DOWNLOAD "https://nightly.visualboyadvance-m.org/vcpkg/${pkg_dir}" "${pkg_list_file}"
            STATUS pkg_list_status
            INACTIVITY_TIMEOUT 10
            TIMEOUT 15
        )
        list(GET pkg_list_status 1 pkg_list_error)
        list(GET pkg_list_status 0 pkg_list_code)

        if(pkg_list_code EQUAL 0)
            if(pkg_list_stale_copy)
                file(REMOVE "${pkg_list_stale_copy}")
            endif()

            return()
        endif()

        # Whatever arrived before it failed is not a listing, and the caller
        # reads the file being there as the download having worked.
        file(REMOVE "${pkg_list_file}")

        if(pkg_list_attempt LESS pkg_list_attempts)
            message(STATUS
                "Download of the vcpkg binary package list failed "
                "(${pkg_list_error}), attempt ${pkg_list_attempt} of "
                "${pkg_list_attempts}; trying again.")
        endif()
    endforeach()

    # Put back the one that was here. Its mtime comes back with it, so the
    # next configure is due another go rather than settling for this.
    if(pkg_list_stale_copy)
        file(RENAME "${pkg_list_stale_copy}" "${pkg_list_file}")

        message(STATUS
            "Failed to refresh the vcpkg binary package list "
            "(${pkg_list_code} - ${pkg_list_error}); going on with the "
            "${pkg_list_age_hours}h-old one already here.")

        return()
    endif()

    message(STATUS
        "Failed to download vcpkg binary package list: "
        "${pkg_list_code} - ${pkg_list_error}")
endfunction()

function(download_package pkg pkgs_dir)
    string(REGEX REPLACE "^[^_]+_[^_]+_([^.]+)[.]zip\$" "\\1" pkg_triplet ${pkg})

    vcpkg_binary_package_dir("${pkg_triplet}" pkg_dir)

    message(STATUS "Downloading https://nightly.visualboyadvance-m.org/vcpkg/${pkg_dir}/${pkg} ...")

    # INACTIVITY_TIMEOUT and not TIMEOUT: a package runs to tens of megabytes,
    # and no ceiling fits both a fast link and a slow one. What is wanted is an
    # end to a transfer that has stopped moving, which is the one this measures.
    #
    # Tried more than once, because what follows a package that did not arrive
    # is the port built from source, and losing wxWidgets to a single stalled
    # socket costs a great deal more than asking again. A failed download also
    # leaves the part of the file that did arrive, and the caller reads the file
    # being there as the download having worked, so it goes.
    set(pkg_attempts 3)

    foreach(pkg_attempt RANGE 1 ${pkg_attempts})
        file(
            DOWNLOAD "https://nightly.visualboyadvance-m.org/vcpkg/${pkg_dir}/${pkg}" "${pkgs_dir}/${pkg}"
            STATUS pkg_download_status
            INACTIVITY_TIMEOUT 30
        )
        list(GET pkg_download_status 1 pkg_download_error)
        list(GET pkg_download_status 0 pkg_download_code)

        if(pkg_download_code EQUAL 0)
            message(STATUS "done.")
            return()
        endif()

        file(REMOVE "${pkgs_dir}/${pkg}")

        if(pkg_attempt LESS pkg_attempts)
            message(STATUS
                "Download of '${pkg}' failed (${pkg_download_error}), "
                "attempt ${pkg_attempt} of ${pkg_attempts}; trying again.")
        endif()
    endforeach()

    message(STATUS "Failed to download vcpkg binary package '${pkg}': ${pkg_download_code} - ${pkg_download_error}")
endfunction()

# The features of a port spec that the status database does not have installed
# for a triplet.
#
# `core` is never among them: it is not a feature but vcpkg's way of asking for
# a port without its default ones, so it is never installed under that name and
# looking for it would report every such port as short a feature forever.
#
# Reading the status database is the only way to ask. A package is named for
# its port, its version and its triplet, and nothing in that says which of the
# port's features are built into it, so two builds of one version that differ
# only in features are indistinguishable until one is installed.
function(vcpkg_missing_features spec triplet outvar)
    set(${outvar} "" PARENT_SCOPE)

    if(NOT spec MATCHES "^([^[]+)\\[([^]]+)\\]\$")
        return()
    endif()

    set(port "${CMAKE_MATCH_1}")

    string(REPLACE "," ";" features "${CMAKE_MATCH_2}")

    set(missing "")

    foreach(feature ${features})
        if(feature STREQUAL "core")
            continue()
        endif()

        if(NOT "${port}[${feature}]:${triplet}" IN_LIST VCPKG_INSTALLED_FEATURES)
            list(APPEND missing "${feature}")
        endif()
    endforeach()

    set(${outvar} "${missing}" PARENT_SCOPE)
endfunction()

# Of the packages named after one port, the one with the highest version.
#
# A directory can hold more than one version of a port -- an upload that failed
# to clear the previous one is enough -- and then taking whichever was listed
# first, or refusing to choose between them, leaves the newest unused. The
# version carries no underscore, so the three fields of the name are
# unambiguous.
function(vcpkg_newest_package port packages outvar)
    set(${outvar} "" PARENT_SCOPE)

    set(best     "")
    set(best_ver "")
    set(best_rev "")

    foreach(pkg ${packages})
        if(NOT pkg MATCHES "^${port}_([^_]+)_[^_]+[.]zip$")
            continue()
        endif()

        set(ver "${CMAKE_MATCH_1}")

        unset(CMAKE_MATCH_1)
        string(REGEX REPLACE "-r([0-9]+)$" "" ver_num "${ver}")
        set(rev "${CMAKE_MATCH_1}")

        if(NOT rev)
            set(rev 0)
        endif()

        # A version can carry dashes of its own (3.3.4-17); compare it as the
        # dotted number it stands for.
        string(REPLACE "-" "." ver_num "${ver_num}")

        if(NOT best
                OR ver_num VERSION_GREATER best_ver
                OR (ver_num VERSION_EQUAL best_ver AND rev GREATER best_rev))
            set(best     "${pkg}")
            set(best_ver "${ver_num}")
            set(best_rev "${rev}")
        endif()
    endforeach()

    set(${outvar} "${best}" PARENT_SCOPE)
endfunction()

# The packages installed for one triplet, read from the listing
# vcpkg_is_installed() caches.
function(vcpkg_installed_ports triplet outvar)
    set(${outvar} "" PARENT_SCOPE)

    if(NOT DEFINED VCPKG_INSTALLED_COUNT)
        # Any query populates the cache; the answer is not wanted.
        vcpkg_is_installed(vcpkg-cmake 0 ${triplet} ${POWERSHELL} vcpkg_installed_ports_ignored)
    endif()

    if(NOT VCPKG_INSTALLED_COUNT GREATER 0)
        return()
    endif()

    math(EXPR idx_max "(${VCPKG_INSTALLED_COUNT} - 1) * 4")
    set(ports "")

    foreach(idx RANGE 0 ${idx_max} 4)
        math(EXPR idx_triplet "${idx} + 3")
        list(GET VCPKG_INSTALLED ${idx}         inst_pkg_name)
        list(GET VCPKG_INSTALLED ${idx_triplet} inst_pkg_triplet)

        if(inst_pkg_triplet STREQUAL triplet)
            list(APPEND ports "${inst_pkg_name}")
        endif()
    endforeach()

    list(REMOVE_DUPLICATES ports)
    set(${outvar} "${ports}" PARENT_SCOPE)
endfunction()

# Of a set of ports, those with nothing installed for a triplet.
#
# Read from installed/vcpkg/info, which carries one .list per installed
# package. Neither vcpkg nor vcpkg-binpkg is run to read it, because the caller
# asks at a point where reaching the server has already failed and the tool may
# never have been fetched.
#
# By name, not by version or by feature: the question is whether a port is
# there at all. Which version ought to be there is a question about what the
# server has, and this is asked precisely when the server could not be asked.
function(vcpkg_ports_not_installed ports triplet outvar)
    set(absent "")

    foreach(port ${ports})
        file(GLOB port_lists
             "${VCPKG_ROOT}/installed/vcpkg/info/${port}_*_${triplet}.list")

        if(NOT port_lists)
            list(APPEND absent "${port}")
        endif()
    endforeach()

    set(${outvar} "${absent}" PARENT_SCOPE)
endfunction()

# Takes the ports in VCPKG_RETIRED_DEPS -- ones this build used to ask for
# and no longer does for this target -- out of the target triplet's tree.
#
# Left alone they cost more than the space: get_binary_packages() offers
# every installed package for an upgrade whether it is wanted or not, so a
# retired port would be downloaded again each time the server rebuilt it, for
# as long as the server still had it.
#
# A plain `vcpkg remove`, without --recurse, refuses while anything installed
# depends on the port, so a port another one still needs -- or one the user
# installed for a reason of their own that another port records -- stays, and
# so does one a frontend selection still names. The list goes dependents
# first, so curl goes before the openssl it was holding.
#
# What a configured build directory cached about a removed package -- the
# paths find_package() and find_library() found -- would now point at files
# that are gone, and a cached path is never searched for again, so those
# entries are dropped for the find_*() calls to start over.
function(remove_retired_ports)
    if(NOT VCPKG_RETIRED_DEPS OR NO_VCPKG_UPDATES)
        return()
    endif()

    set(wanted "")
    foreach(dep ${VCPKG_DEPS})
        string(REGEX REPLACE "\\[.*\\]" "" port_name "${dep}")
        list(APPEND wanted "${port_name}")
    endforeach()

    list(LENGTH VCPKG_DEPS_OPTIONAL optionals_len)
    if(optionals_len GREATER 0)
        math(EXPR optionals_last "${optionals_len} - 1")

        foreach(i RANGE 0 ${optionals_last} 2)
            list(GET VCPKG_DEPS_OPTIONAL ${i} dep)
            string(REGEX REPLACE "\\[.*\\]" "" port_name "${dep}")
            list(APPEND wanted "${port_name}")
        endforeach()
    endif()

    set(removed FALSE)

    foreach(port ${VCPKG_RETIRED_DEPS})
        if(port IN_LIST wanted)
            continue()
        endif()

        vcpkg_ports_not_installed("${port}" "${VCPKG_TARGET_TRIPLET}" port_absent)

        if(port_absent)
            continue()
        endif()

        execute_process(
            COMMAND ${VCPKG_PROGRAM_EXECUTABLE} remove "${port}:${VCPKG_TARGET_TRIPLET}"
            WORKING_DIRECTORY ${VCPKG_ROOT}
            RESULT_VARIABLE remove_status
            OUTPUT_VARIABLE remove_output
            ERROR_VARIABLE  remove_output
        )

        if(remove_status EQUAL 0)
            message(STATUS "Removed '${port}:${VCPKG_TARGET_TRIPLET}', which this build no longer uses.")
            set(removed TRUE)
        else()
            message(STATUS "Keeping '${port}:${VCPKG_TARGET_TRIPLET}', which this build no longer uses: other installed packages depend on it.")
        endif()
    endforeach()

    if(NOT removed)
        return()
    endif()

    # The cached listing predates the removal.
    unset(VCPKG_INSTALLED       CACHE)
    unset(VCPKG_INSTALLED_COUNT CACHE)

    file(TO_CMAKE_PATH "${VCPKG_ROOT}/installed/${VCPKG_TARGET_TRIPLET}/" installed_prefix)
    string(TOLOWER "${installed_prefix}" installed_prefix)

    get_cmake_property(cache_vars CACHE_VARIABLES)

    foreach(var ${cache_vars})
        get_property(var_type CACHE ${var} PROPERTY TYPE)

        if(NOT var_type MATCHES "^(FILEPATH|PATH|UNINITIALIZED|STRING)$")
            continue()
        endif()

        file(TO_CMAKE_PATH "${${var}}" value)
        string(TOLOWER "${value}" value_lower)
        string(FIND "${value_lower}" "${installed_prefix}" at)

        if(at EQUAL 0 AND NOT EXISTS "${value}")
            unset(${var} CACHE)
        endif()
    endforeach()
endfunction()

function(zip_is_installed zip outvar)
    if(NOT zip MATCHES "([^_]+)_([^_]+)_([^.]+)[.]zip")
        return()
    endif()
    set(pkg_name    ${CMAKE_MATCH_1})
    set(pkg_version ${CMAKE_MATCH_2})
    set(pkg_triplet ${CMAKE_MATCH_3})

    vcpkg_is_installed(${pkg_name} ${pkg_version} ${pkg_triplet} ${POWERSHELL} pkg_installed)

    set(${outvar} ${pkg_installed} PARENT_SCOPE)
endfunction()

# Days from 1970-01-01 to a date in the proleptic Gregorian calendar.
#
# Hinnant's days_from_civil. The era is four hundred years, the one span over
# which the leap rule repeats, and the year is taken to start in March so that
# the leap day falls at its end and no other month's length turns on it.
#
# Years before the epoch are not handled, because the dates reaching this are
# the ones a directory listing printed.
function(vcpkg_civil_days year month day outvar)
    if(month LESS_EQUAL 2)
        math(EXPR year "${year} - 1")
    endif()

    math(EXPR era "${year} / 400")
    math(EXPR yoe "${year} - ${era} * 400")

    if(month GREATER 2)
        math(EXPR mp "${month} - 3")
    else()
        math(EXPR mp "${month} + 9")
    endif()

    math(EXPR doy  "(153 * ${mp} + 2) / 5 + ${day} - 1")
    math(EXPR doe  "${yoe} * 365 + ${yoe} / 4 - ${yoe} / 100 + ${doy}")
    math(EXPR days "${era} * 146097 + ${doe} - 719468")

    set(${outvar} "${days}" PARENT_SCOPE)
endfunction()

# A directory listing's date, as seconds since the epoch.
#
# Two orders are in the field: "2026-Sep-19 02:50" from nginx-fancyindex and
# "19-Sep-2026 02:50" from nginx's own autoindex. Anything else yields nothing,
# and whatever asked is then left with no date rather than a wrong one.
#
# Read as UTC. A listing does not say whether its dates are UTC or the server's
# own local time, and the comparison this feeds allows for either.
function(vcpkg_date_seconds text outvar)
    set(${outvar} "" PARENT_SCOPE)

    string(STRIP "${text}" text)

    if(text MATCHES "^([0-9][0-9][0-9][0-9])-([A-Za-z][A-Za-z][A-Za-z])-([0-9][0-9]) ([0-9][0-9]):([0-9][0-9])$")
        set(year "${CMAKE_MATCH_1}")
        set(mon  "${CMAKE_MATCH_2}")
        set(day  "${CMAKE_MATCH_3}")
        set(hour "${CMAKE_MATCH_4}")
        set(min  "${CMAKE_MATCH_5}")
    elseif(text MATCHES "^([0-9][0-9])-([A-Za-z][A-Za-z][A-Za-z])-([0-9][0-9][0-9][0-9]) ([0-9][0-9]):([0-9][0-9])$")
        set(day  "${CMAKE_MATCH_1}")
        set(mon  "${CMAKE_MATCH_2}")
        set(year "${CMAKE_MATCH_3}")
        set(hour "${CMAKE_MATCH_4}")
        set(min  "${CMAKE_MATCH_5}")
    else()
        return()
    endif()

    string(TOLOWER "${mon}" mon)

    set(month_names jan feb mar apr may jun jul aug sep oct nov dec)

    list(FIND month_names "${mon}" month)

    if(month EQUAL -1)
        return()
    endif()

    math(EXPR month "${month} + 1")

    vcpkg_civil_days("${year}" "${month}" "${day}" days)

    math(EXPR seconds "${days} * 86400 + ${hour} * 3600 + ${min} * 60")

    set(${outvar} "${seconds}" PARENT_SCOPE)
endfunction()

# The date a directory listing carries for each package, as a flat list of name
# and seconds pairs.
#
# A package is named for its port, its version and its triplet, and a rebuild
# changes none of the three: a port relinked against a dependency whose ABI
# moved is uploaded under the name it already had. So the name does not say
# which build of a version is on offer, and the date is the only thing in a
# listing that tells one from another.
#
# A row whose date this cannot read is left out, and whatever asks about that
# package is told nothing rather than told wrongly.
function(vcpkg_package_dates raw_html outvar)
    set(dates "")

    # Anchored on the link and carried across the two cells that follow it.
    # Neither [^>]* nor [^<]* crosses a tag, so a match cannot run out of one
    # row's name and into another row's date.
    string(REGEX MATCHALL
        "href=\"[^\"]+[.]zip\"[^>]*>[^<]*</a></td><td class=\"size\">[^<]*</td><td class=\"date\">[^<]*"
        rows "${raw_html}")

    foreach(row ${rows})
        if(NOT row MATCHES "href=\"([^\"]+[.]zip)\"")
            continue()
        endif()

        set(pkg "${CMAKE_MATCH_1}")

        if(NOT row MATCHES "<td class=\"date\">(.*)$")
            continue()
        endif()

        vcpkg_date_seconds("${CMAKE_MATCH_1}" pkg_date)

        if(pkg_date)
            list(APPEND dates "${pkg}" "${pkg_date}")
        endif()
    endforeach()

    set(${outvar} "${dates}" PARENT_SCOPE)
endfunction()

# The date a listing gives for one package, or nothing when it gives none.
function(vcpkg_listed_date pkg dates outvar)
    set(${outvar} "" PARENT_SCOPE)

    list(FIND dates "${pkg}" idx)

    if(idx EQUAL -1)
        return()
    endif()

    math(EXPR idx "${idx} + 1")

    list(GET dates ${idx} pkg_date)

    set(${outvar} "${pkg_date}" PARENT_SCOPE)
endfunction()

# When the copy of a package installed here was put there, as seconds since the
# epoch, or nothing when the port has nothing installed for the triplet.
#
# Read from the .list under installed/vcpkg/info, which vcpkg writes as the
# last step of an install and which vcpkg_stamp_installed_packages() touches
# after unpacking one. Before it has been touched it says something else: a
# package carries the mtimes its files had when it was built, that .list among
# them, so a package built a while before it was uploaded arrives already
# looking its age. Older than the truth is the safe direction here -- it costs
# one download, and the touch that follows settles it.
function(vcpkg_package_install_time pkg outvar)
    set(${outvar} "" PARENT_SCOPE)

    if(NOT pkg MATCHES "^([^_]+)_([^_]+)_([^.]+)[.]zip$")
        return()
    endif()

    set(port    "${CMAKE_MATCH_1}")
    set(triplet "${CMAKE_MATCH_3}")

    file(GLOB port_lists "${VCPKG_ROOT}/installed/vcpkg/info/${port}_*_${triplet}.list")

    set(newest "")

    foreach(port_list ${port_lists})
        file(TIMESTAMP "${port_list}" port_list_time "%s" UTC)

        if(NOT port_list_time)
            continue()
        endif()

        if(NOT newest OR port_list_time GREATER newest)
            set(newest "${port_list_time}")
        endif()
    endforeach()

    set(${outvar} "${newest}" PARENT_SCOPE)
endfunction()

# Whether the copy of a package installed here is older than the one on offer.
#
# The version comparison that runs first cannot see this. A rebuild keeps the
# version it had, so a port relinked against a dependency whose ABI moved -- an
# ffmpeg from before X265_BUILD went from 215 to 217 -- answers "installed"
# against a listing that is offering something else, and what is left is a tree
# whose packages no longer agree with each other. Nothing says so until the
# link, which reports an undefined x265_api_get_215 against an x265 that is
# sitting right there.
#
# A day and a half of margin, because the two times are not quite one clock: a
# listing may be rendered in the server's own local time, which the zones put
# up to fourteen hours either side of the UTC a file's mtime is read as. What
# the margin costs is a rebuild noticed a configure late, which is nothing
# beside fetching a package again because a clock is off by an hour.
function(vcpkg_package_is_stale pkg dates outvar)
    set(${outvar} FALSE PARENT_SCOPE)

    vcpkg_listed_date("${pkg}" "${dates}" listed_date)

    if(NOT listed_date)
        return()
    endif()

    vcpkg_package_install_time("${pkg}" install_time)

    if(NOT install_time)
        return()
    endif()

    math(EXPR cutoff "${install_time} + 129600")

    if(listed_date GREATER cutoff)
        set(${outvar} TRUE PARENT_SCOPE)
    endif()
endfunction()

# Mark the packages just unpacked as having arrived now.
#
# A package carries the mtimes its files had when it was built and unpacking
# puts them back, so one uploaded a while after it was built arrives looking
# older than the listing offering it -- and would be fetched again on the next
# configure, and on every configure after that one. The install is the single
# moment known to be later than the upload, so that is what the .list is left
# saying.
#
# Only the .list is touched. The rest of a package keeps the times it came
# with, which is what anything reading the installed tree expects of it.
function(vcpkg_stamp_installed_packages pkgs)
    foreach(pkg ${pkgs})
        if(NOT pkg MATCHES "^([^_]+)_([^_]+)_([^.]+)[.]zip$")
            continue()
        endif()

        file(GLOB port_lists
             "${VCPKG_ROOT}/installed/vcpkg/info/${CMAKE_MATCH_1}_*_${CMAKE_MATCH_3}.list")

        if(port_lists)
            file(TOUCH ${port_lists})
        endif()
    endforeach()
endfunction()

function(cleanup_binary_packages)
    file(REMOVE_RECURSE "${CMAKE_BINARY_DIR}/vcpkg-binary-packages")

    unset(VCPKG_INSTALLED       CACHE)
    unset(VCPKG_INSTALLED_COUNT CACHE)
endfunction()

# Install the host tools the target packages ask for from binary packages rather
# than leaving vcpkg to build them. Cross-compiling for Android needs a host Qt
# to run moc and androiddeployqt, and building one from source costs more than
# the rest of the dependency set together, once per ABI.
#
# Android asks for the direct host dependencies only, matching how the nightly
# packages them. The transitive closure is the right answer for a host expected
# to build those tools from nothing, and the wrong one there: a Qt in the set
# drags its whole desktop stack in behind it -- fontconfig, dbus, libsystemd --
# which the host already has and no APK put on the server. Every other cross
# target keeps the closure.
#
# Called after the target set is installed because vcpkg-listhostdeps reads
# those packages' entries out of the vcpkg status file.
function(get_host_binary_packages wanted_ports outvar)
    set(${outvar} TRUE PARENT_SCOPE)

    set(host_deps "")

    # A native build has no host dependencies to work out: a port declares
    # them for a host that is not the target, and when the two are the same
    # triplet vcpkg has installed them already. The tools the build runs are
    # wanted all the same, and are still nobody's declared dependency, so the
    # rest of this runs with the target triplet standing in as the host one.
    if(NOT VCPKG_HOST_TRIPLET STREQUAL VCPKG_TARGET_TRIPLET)
        # Ask only about ports that actually made it in; listhostdeps errors out on
        # a package that is not installed.
        set(qualified "")

        foreach(port ${wanted_ports})
            vcpkg_is_installed(${port} 0 ${VCPKG_TARGET_TRIPLET} ${POWERSHELL} port_installed)

            if(port_installed)
                list(APPEND qualified "${port}:${VCPKG_TARGET_TRIPLET}")
            endif()
        endforeach()

        if(NOT qualified)
            return()
        endif()

        string(REPLACE ";" " " qualified_args "${qualified}")

        if(VCPKG_TARGET_TRIPLET MATCHES "-android$")
            set(host_deps_scope "-Direct ")
        else()
            set(host_deps_scope "")
        endif()

        execute_process(
            COMMAND ${POWERSHELL}
                -executionpolicy bypass -noprofile
                -command "import-module '${CMAKE_BINARY_DIR}/vcpkg-binpkg/vcpkg-binpkg.psm1'; vcpkg-listhostdeps ${host_deps_scope}${qualified_args}"
            OUTPUT_VARIABLE host_deps
            RESULT_VARIABLE host_deps_status
            ERROR_VARIABLE  host_deps_error
        )

        if(NOT host_deps_status EQUAL 0)
            string(STRIP "${host_deps_error}" host_deps_error)
            message(STATUS "Could not list host dependencies (${host_deps_error}); vcpkg will build any that are missing.")
            set(${outvar} FALSE PARENT_SCOPE)
            return()
        endif()

        string(REGEX REPLACE "\r?\n" ";" host_deps "${host_deps}")
        list(FILTER host_deps EXCLUDE REGEX "^ *$")
    endif()

    # The tools the build runs itself are nobody's declared host dependency, so
    # listhostdeps never names them; they are wanted for the host all the same.
    foreach(dep ${VCPKG_HOST_DEPS})
        string(REGEX REPLACE "\\[.*\\]" "" port_name "${dep}")
        list(APPEND host_deps "${port_name}")
    endforeach()

    if(NOT host_deps)
        return()
    endif()

    list(REMOVE_DUPLICATES host_deps)

    get_triplet_package_list(${VCPKG_HOST_TRIPLET})

    if(NOT EXISTS "${CMAKE_BINARY_DIR}/binary_package_list_${VCPKG_HOST_TRIPLET}.html")
        message(STATUS "No binary package list for host triplet '${VCPKG_HOST_TRIPLET}'; vcpkg will build the host tools.")
        set(${outvar} FALSE PARENT_SCOPE)
        return()
    endif()

    file(READ "${CMAKE_BINARY_DIR}/binary_package_list_${VCPKG_HOST_TRIPLET}.html" raw_html)

    vcpkg_package_dates("${raw_html}" host_package_dates)

    set(host_pkgs_dir ${CMAKE_BINARY_DIR}/vcpkg-host-binary-packages)
    file(REMOVE_RECURSE ${host_pkgs_dir})
    file(MAKE_DIRECTORY ${host_pkgs_dir})

    set(host_all_found TRUE)
    set(host_to_install "")

    foreach(dep ${host_deps})
        vcpkg_is_installed(${dep} 0 ${VCPKG_HOST_TRIPLET} ${POWERSHELL} dep_installed)

        string(REGEX MATCHALL "<a href=\"${dep}_[^\"]+[.]zip\"" links "${raw_html}")
        list(LENGTH links links_count)

        if(NOT links_count EQUAL 1)
            # One that is installed and has nothing on offer needs nothing from
            # anybody; one that is not installed has to come from somewhere.
            if(NOT dep_installed)
                message(STATUS "No single binary package for host dependency '${dep}:${VCPKG_HOST_TRIPLET}', will build from source.")
                set(host_all_found FALSE)
            endif()

            continue()
        endif()

        string(REGEX REPLACE "<a href=\"([^\"]+[.]zip)\"" "\\1" pkg ${links})

        # Asked of the package on offer and not of the port, for the reason the
        # target triplet's packages are: a host tool rebuilt on the server is
        # installed here under the name it already had.
        if(dep_installed)
            vcpkg_package_is_stale("${pkg}" "${host_package_dates}" dep_stale)

            if(NOT dep_stale)
                continue()
            endif()

            message(STATUS
                "Host tool '${dep}:${VCPKG_HOST_TRIPLET}' has been rebuilt on the "
                "server, reinstalling it.")
        endif()

        download_package("${pkg}" "${host_pkgs_dir}")

        if(EXISTS "${host_pkgs_dir}/${pkg}")
            list(APPEND host_to_install ${pkg})
        else()
            message(STATUS "Failed to download host dependency '${pkg}', will build from source.")
            set(host_all_found FALSE)
        endif()
    endforeach()

    if(host_to_install)
        execute_process(
            COMMAND ${POWERSHELL}
                -executionpolicy bypass -noprofile
                -command "import-module '${CMAKE_BINARY_DIR}/vcpkg-binpkg/vcpkg-binpkg.psm1'; vcpkg-instpkg ."
            WORKING_DIRECTORY ${host_pkgs_dir}
        )

        vcpkg_stamp_installed_packages("${host_to_install}")
    endif()

    file(REMOVE_RECURSE ${host_pkgs_dir})

    if(NOT host_all_found)
        set(${outvar} FALSE PARENT_SCOPE)
    endif()
endfunction()

# git, told not to ask. A repository that is private, renamed or misspelled is
# one the server declines to describe rather than one it says is absent, so git
# asks for a username -- and execute_process() has the terminal, so configure
# stops dead on a prompt for credentials to a repository nobody meant to name.
# GIT_TERMINAL_PROMPT covers git's own asking, an empty credential.helper the
# helper that would otherwise answer for it, and the unset ASKPASS variables
# the program that would put up a window.
function(git_no_prompt outvar)
    set(${outvar}
        ${CMAKE_COMMAND} -E env GIT_TERMINAL_PROMPT=0
                                --unset=GIT_ASKPASS
                                --unset=SSH_ASKPASS
        ${GIT_EXECUTABLE} -c credential.helper=
        PARENT_SCOPE
    )
endfunction()

function(get_binary_packages)
    set(binary_packages_installed FALSE PARENT_SCOPE)

    # Build the list of wanted port names from VCPKG_DEPS and VCPKG_DEPS_OPTIONAL.
    set(wanted_ports "")

    # Add core dependencies. A package is named for its port alone, so the
    # features come off whatever is matched against the listing; the spec is
    # kept beside the name for what gets handed back to vcpkg, where they still
    # mean something.
    foreach(dep ${VCPKG_DEPS})
        string(REGEX REPLACE "\\[.*\\]" "" port_name "${dep}")
        list(APPEND wanted_ports "${port_name}")
        set(wanted_spec_${port_name} "${dep}")
    endforeach()

    # Add optional dependencies unless explicitly turned off.
    list(LENGTH VCPKG_DEPS_OPTIONAL optionals_list_len)
    if(optionals_list_len GREATER 0)
        math(EXPR optionals_list_last "${optionals_list_len} - 1")

        foreach(i RANGE 0 ${optionals_list_last} 2)
            list(GET VCPKG_DEPS_OPTIONAL ${i} dep)
            math(EXPR var_idx "${i} + 1")
            list(GET VCPKG_DEPS_OPTIONAL ${var_idx} var)

            if(NOT DEFINED ${var} OR ${var})
                string(REGEX REPLACE "\\[.*\\]" "" port_name "${dep}")
                list(APPEND wanted_ports "${port_name}")
                set(wanted_spec_${port_name} "${dep}")
            endif()
        endforeach()
    endif()

    # Handed back for the caller's use whatever happens below: when this
    # function cannot reach the packages at all it has nothing to say about
    # which ports are missing, and the ports that were wanted are then the only
    # thing left to go on.
    set(VCPKG_WANTED_PORTS "${wanted_ports}" PARENT_SCOPE)

    if(NOT wanted_ports)
        message(STATUS "No packages to install.")
        return()
    endif()

    # Download the package listing for the target triplet.
    get_triplet_package_list(${VCPKG_TARGET_TRIPLET})

    if(NOT EXISTS "${CMAKE_BINARY_DIR}/binary_package_list_${VCPKG_TARGET_TRIPLET}.html")
        message(STATUS "Failed to download binary package list for triplet '${VCPKG_TARGET_TRIPLET}'.")
        return()
    endif()

    file(READ "${CMAKE_BINARY_DIR}/binary_package_list_${VCPKG_TARGET_TRIPLET}.html" raw_html)
    string(REGEX MATCHALL "<a href=\"[^\"]+[.]zip\"" links "${raw_html}")
    set(all_packages "")
    foreach(link ${links})
        string(REGEX REPLACE "<a href=\"([^\"]+[.]zip)\"" "\\1" pkg "${link}")
        list(APPEND all_packages ${pkg})
    endforeach()

    vcpkg_package_dates("${raw_html}" package_dates)

    if(NOT all_packages)
        message(STATUS "No binary packages available for triplet '${VCPKG_TARGET_TRIPLET}'.")
        return()
    endif()

    # Match wanted ports against available binary packages.
    # Skip ports with no binary package instead of aborting; record
    # which ones missed so the caller can install just those from
    # source rather than re-running vcpkg install on the whole dep
    # set (which can cascade into rebuilding already-binary-installed
    # ports when their port-tree versions differ from the binary
    # cache versions).
    set(binary_packages "")
    set(missing_ports "")
    set(all_ports_found TRUE)
    foreach(port ${wanted_ports})
        vcpkg_newest_package("${port}" "${all_packages}" pkg)

        if(pkg)
            list(APPEND binary_packages "${pkg}")
        else()
            message(STATUS "No binary package found for port '${port}', will build from source.")

            # The spec, not the name: this list is what a source install is
            # given, and a port built without the features a frontend asked for
            # is not the port that was asked for.
            list(APPEND missing_ports "${wanted_spec_${port}}")
            set(all_ports_found FALSE)
        endif()
    endforeach()

    # Expose missing ports to the caller for surgical source-installs.
    set(VCPKG_MISSING_PORTS "${missing_ports}" PARENT_SCOPE)


    if(NOT binary_packages)
        return()
    endif()

    # Fetch vcpkg-binpkg tool. Download only when the remote head commit differs
    # from the extracted one. Not FetchContent: it stamps the URL and never
    # re-fetches a branch archive, so tool fixes never reach an existing build.
    set(vcpkg_binpkg_dir ${CMAKE_BINARY_DIR}/vcpkg-binpkg)
    set(vcpkg_binpkg_zip ${CMAKE_BINARY_DIR}/vcpkg-binpkg.zip)
    set(vcpkg_binpkg_tmp ${CMAKE_BINARY_DIR}/vcpkg-binpkg-extract)
    set(vcpkg_binpkg_url "https://github.com/rkitover/vcpkg-binpkg-prototype")

    set(vcpkg_binpkg_head "")

    find_package(Git QUIET)

    if(GIT_FOUND)
        git_no_prompt(git_cmd)

        execute_process(
            COMMAND ${git_cmd} ls-remote "${vcpkg_binpkg_url}.git" refs/heads/master
            OUTPUT_VARIABLE vcpkg_binpkg_ls_remote
            ERROR_QUIET
            RESULT_VARIABLE vcpkg_binpkg_ls_error
            OUTPUT_STRIP_TRAILING_WHITESPACE
        )

        if(vcpkg_binpkg_ls_error EQUAL 0)
            string(REGEX MATCH "^[0-9a-f]+" vcpkg_binpkg_head "${vcpkg_binpkg_ls_remote}")
        endif()
    endif()

    set(vcpkg_binpkg_have_tool FALSE)
    if(EXISTS "${vcpkg_binpkg_dir}/vcpkg-binpkg.psm1")
        set(vcpkg_binpkg_have_tool TRUE)
    endif()

    if(vcpkg_binpkg_head AND vcpkg_binpkg_have_tool
        AND vcpkg_binpkg_head STREQUAL "${VCPKG_BINPKG_COMMIT}")
        # Up to date.
    else()
        if(vcpkg_binpkg_head)
            set(vcpkg_binpkg_archive "${vcpkg_binpkg_url}/archive/${vcpkg_binpkg_head}.zip")
        else()
            # No usable remote answer; keep what is there, or fall back to
            # master if there is nothing to keep.
            if(vcpkg_binpkg_have_tool)
                message(STATUS "Could not reach vcpkg-binpkg remote; using the extracted copy.")
                set(vcpkg_binpkg_archive "")
            else()
                set(vcpkg_binpkg_archive "${vcpkg_binpkg_url}/archive/refs/heads/master.zip")
            endif()
        endif()

        if(vcpkg_binpkg_archive)
            file(DOWNLOAD "${vcpkg_binpkg_archive}" "${vcpkg_binpkg_zip}"
                STATUS vcpkg_binpkg_status
                INACTIVITY_TIMEOUT 30
                TIMEOUT 60
            )
            list(GET vcpkg_binpkg_status 0 vcpkg_binpkg_error)

            if(vcpkg_binpkg_error EQUAL 0)
                file(REMOVE_RECURSE "${vcpkg_binpkg_tmp}")
                file(MAKE_DIRECTORY "${vcpkg_binpkg_tmp}")
                file(ARCHIVE_EXTRACT INPUT "${vcpkg_binpkg_zip}" DESTINATION "${vcpkg_binpkg_tmp}")

                # Strip the archive's top-level directory.
                file(GLOB_RECURSE vcpkg_binpkg_module "${vcpkg_binpkg_tmp}/*/vcpkg-binpkg.psm1")

                if(vcpkg_binpkg_module)
                    list(GET vcpkg_binpkg_module 0 vcpkg_binpkg_module)
                    get_filename_component(vcpkg_binpkg_root "${vcpkg_binpkg_module}" DIRECTORY)
                    file(REMOVE_RECURSE "${vcpkg_binpkg_dir}")
                    file(RENAME "${vcpkg_binpkg_root}" "${vcpkg_binpkg_dir}")
                    set(vcpkg_binpkg_have_tool TRUE)
                    set(VCPKG_BINPKG_COMMIT "${vcpkg_binpkg_head}" CACHE INTERNAL
                        "Commit of the extracted vcpkg-binpkg tool")
                    if(vcpkg_binpkg_head)
                        message(VERBOSE "Updated vcpkg-binpkg tool to ${vcpkg_binpkg_head}.")
                    else()
                        message(VERBOSE "Updated vcpkg-binpkg tool from master.")
                    endif()
                else()
                    message(WARNING "vcpkg-binpkg archive has no vcpkg-binpkg.psm1.")
                endif()

                file(REMOVE_RECURSE "${vcpkg_binpkg_tmp}")
                file(REMOVE "${vcpkg_binpkg_zip}")
            elseif(NOT vcpkg_binpkg_have_tool)
                list(GET vcpkg_binpkg_status 1 vcpkg_binpkg_message)
                message(STATUS "Could not fetch vcpkg-binpkg (${vcpkg_binpkg_message}); binary packages unavailable.")
                return()
            endif()
        endif()
    endif()

    if(NOT vcpkg_binpkg_have_tool)
        message(STATUS "vcpkg-binpkg tool unavailable; binary packages unavailable.")
        return()
    endif()

    # An installed package can fall behind the server with nothing to notice.
    # A port reached only as a dependency is not in VCPKG_DEPS, so the matching
    # above never considers it, and the missing-dependency walk further down
    # sees only the dependencies of zips it has downloaded -- so when the
    # dependent is itself current, and its zip is therefore never fetched, its
    # stale dependency is invisible from every direction.
    #
    # What that leaves is a tree whose packages no longer agree with each other:
    # an fmt older than the openal-soft built against it, an x264 whose
    # X264_BUILD is a release behind the ffmpeg built against it. Neither is
    # missing, so nothing complains until the link, which then reports
    # undefined references to symbols in libraries that are right there.
    #
    # So offer everything installed for this triplet whatever the server has.
    # zip_is_installed() below keeps the ones already current.
    vcpkg_installed_ports(${VCPKG_TARGET_TRIPLET} installed_ports)

    foreach(port ${installed_ports})
        if(port IN_LIST wanted_ports)
            continue()
        endif()

        vcpkg_newest_package("${port}" "${all_packages}" pkg)

        if(pkg)
            list(APPEND binary_packages "${pkg}")
        endif()
    endforeach()

    # Filter out already-installed packages.
    foreach(pkg ${binary_packages})
        zip_is_installed(${pkg} pkg_installed)

        string(REGEX REPLACE "_.*" "" pkg_port "${pkg}")

        if(pkg_installed)
            # A version is not a build. A port rebuilt on the server -- against
            # a dependency whose ABI moved, or with a toolchain that has -- goes
            # up under the name it already had, so the comparison above answers
            # for a package that is no longer the one on offer, and the date the
            # listing carries is the only thing that says so.
            vcpkg_package_is_stale("${pkg}" "${package_dates}" pkg_stale)

            if(pkg_stale)
                message(STATUS
                    "Port '${pkg_port}' has been rebuilt on the server, reinstalling it.")

                set(pkg_installed FALSE)
            endif()
        endif()

        if(pkg_installed)
            # A version can be the wrong one in another way. Unpack the
            # package again when the port is installed without a feature that
            # was asked for: a package's CONTROL carries its features, and
            # installing is what writes them to the status database, so one
            # that has the feature settles this in a single download.
            #
            # One that does not have it says so again every configure, which is
            # what a package built from a port list that no longer agrees with
            # this one looks like from here. Only the report repeats -- the
            # port is not sent to be built from source over a feature, because
            # a disagreement about wxWidgets would then rebuild wxWidgets every
            # time rather than saying which feature it is short.
            vcpkg_missing_features("${wanted_spec_${pkg_port}}"
                                   "${VCPKG_TARGET_TRIPLET}" pkg_features_missing)

            if(pkg_features_missing)
                message(STATUS
                    "Port '${pkg_port}' is installed without feature(s) "
                    "${pkg_features_missing}, reinstalling it.")

                set(pkg_installed FALSE)
            endif()
        endif()

        if(NOT pkg_installed)
            list(APPEND to_install ${pkg})
        endif()
    endforeach()

    if(to_install)
        set(bin_pkgs_dir ${CMAKE_BINARY_DIR}/vcpkg-binary-packages)
        file(MAKE_DIRECTORY ${bin_pkgs_dir})

        foreach(pkg ${to_install})
            download_package("${pkg}" "${bin_pkgs_dir}")
            if(NOT EXISTS "${bin_pkgs_dir}/${pkg}")
                message(STATUS "Failed to download package '${pkg}', will build from source.")
                set(all_ports_found FALSE)
            endif()
        endforeach()

        # Install any missing dependencies not in the wanted list.
        # Use progress_made to terminate: if no new deps are downloaded
        # in an iteration, stop (remaining gaps handled by source install).
        while(TRUE)
            execute_process(
                COMMAND ${POWERSHELL}
                    -executionpolicy bypass -noprofile
                    -command "import-module '${CMAKE_BINARY_DIR}/vcpkg-binpkg/vcpkg-binpkg.psm1'; vcpkg-listmissing ."
                WORKING_DIRECTORY ${bin_pkgs_dir}
                OUTPUT_VARIABLE missing_deps
                RESULT_VARIABLE missing_deps_status
            )

            if(NOT missing_deps_status EQUAL 0)
                message(STATUS "Failed to determine missing dependencies, will build remaining from source.")
                set(all_ports_found FALSE)
                break()
            endif()

            string(REGEX REPLACE "\r?\n"   ";" missing_deps "${missing_deps}")
            string(REGEX REPLACE " *;+ *$" ""  missing_deps "${missing_deps}")
            list(FILTER missing_deps EXCLUDE REGEX "^$")

            if(NOT missing_deps)
                break()
            endif()

            set(progress_made FALSE)

            foreach(dep ${missing_deps})
                if(NOT dep MATCHES "^([^:]+):([^:]+)\$")
                    continue()
                endif()
                set(dep_name    ${CMAKE_MATCH_1})
                set(dep_triplet ${CMAKE_MATCH_2})

                # A dependency for another triplet is a host tool the target
                # packages were built with, which only changes what a failure to
                # find one means: vcpkg builds it if something still needs it,
                # rather than this configure building the port itself.
                set(host_dep FALSE)

                if(NOT dep_triplet STREQUAL VCPKG_TARGET_TRIPLET)
                    set(host_dep TRUE)
                endif()

                get_triplet_package_list(${dep_triplet})

                if(NOT EXISTS "${CMAKE_BINARY_DIR}/binary_package_list_${dep_triplet}.html")
                    message(STATUS "No package list for triplet '${dep_triplet}', cannot resolve missing dependency '${dep_name}'.")
                    set(all_ports_found FALSE)
                    continue()
                endif()

                file(READ "${CMAKE_BINARY_DIR}/binary_package_list_${dep_triplet}.html" raw_html)
                string(REGEX MATCHALL "<a href=\"[^\"]+[.]zip\"" links "${raw_html}")

                set(dep_packages "")

                foreach(link ${links})
                    string(REGEX REPLACE "<a href=\"([^\"]+[.]zip)\"" "\\1" dep_pkg "${link}")
                    list(APPEND dep_packages "${dep_pkg}")
                endforeach()

                vcpkg_package_dates("${raw_html}" dep_dates)

                vcpkg_newest_package("${dep_name}" "${dep_packages}" pkg)

                if(NOT pkg)
                    # Nothing on offer. Only worth saying so when the port is
                    # not there at all: one that is installed and simply has no
                    # package needs nothing from anybody.
                    vcpkg_is_installed(${dep_name} 0 ${dep_triplet} ${POWERSHELL} pkg_installed)

                    if(NOT pkg_installed)
                        if(host_dep)
                            message(STATUS "No binary package for host tool '${dep_name}:${dep_triplet}'; vcpkg will build it if it is needed.")
                        else()
                            message(STATUS "No package found for missing dependency '${dep_name}' for triplet '${dep_triplet}', will build from source.")
                        endif()

                        set(all_ports_found FALSE)
                    endif()

                    continue()
                endif()

                # Compare against the version on offer rather than asking
                # whether some version of the port is installed. A port reached
                # only as a dependency is never named in VCPKG_DEPS, so nothing
                # else ever revisits it, and treating any version as good
                # enough pinned it at whatever landed first: an fmt from before
                # the openal-soft that needs it, an x264 whose X264_BUILD is a
                # release behind the ffmpeg built against it. Both turn up as
                # undefined references at link, a long way from here.
                zip_is_installed("${pkg}" pkg_installed)

                if(pkg_installed)
                    vcpkg_package_is_stale("${pkg}" "${dep_dates}" pkg_stale)

                    if(NOT pkg_stale)
                        continue()
                    endif()

                    message(STATUS
                        "Dependency '${dep_name}:${dep_triplet}' has been rebuilt "
                        "on the server, reinstalling it.")
                endif()

                # Skip if already downloaded.
                if(EXISTS "${bin_pkgs_dir}/${pkg}")
                    continue()
                endif()

                download_package("${pkg}" "${bin_pkgs_dir}")

                if(EXISTS "${bin_pkgs_dir}/${pkg}")
                    set(progress_made TRUE)
                elseif(host_dep)
                    message(STATUS "Failed to download host tool '${pkg}'; vcpkg will build it if it is needed.")
                    set(all_ports_found FALSE)
                else()
                    message(STATUS "Failed to download missing dependency '${pkg}', will build from source.")
                    set(all_ports_found FALSE)
                endif()
            endforeach()

            if(NOT progress_made)
                break()
            endif()
        endwhile()

        # Log any packages that will be skipped due to incomplete dependencies.
        execute_process(
            COMMAND ${POWERSHELL}
                -executionpolicy bypass -noprofile
                -command "import-module '${CMAKE_BINARY_DIR}/vcpkg-binpkg/vcpkg-binpkg.psm1'; vcpkg-pruneincomplete ."
            WORKING_DIRECTORY ${bin_pkgs_dir}
            OUTPUT_VARIABLE incomplete_pkgs
        )

        string(REGEX REPLACE "\r?\n" ";" incomplete_pkgs "${incomplete_pkgs}")
        list(FILTER incomplete_pkgs EXCLUDE REGEX "^ *$")

        if(incomplete_pkgs)
            message(STATUS "Binary packages: skipping (incomplete dependencies): ${incomplete_pkgs}")
            set(all_ports_found FALSE)
        endif()

        # Install packages, skipping any with incomplete dependencies.
        execute_process(
            COMMAND ${POWERSHELL}
                -executionpolicy bypass -noprofile
                -command "import-module '${CMAKE_BINARY_DIR}/vcpkg-binpkg/vcpkg-binpkg.psm1'; vcpkg-instpkg ."
            WORKING_DIRECTORY ${bin_pkgs_dir}
        )

        # What was unpacked: everything downloaded above and every dependency
        # the walk added, less the ones instpkg passed over for the reason just
        # reported.
        file(GLOB unpacked RELATIVE "${bin_pkgs_dir}" "${bin_pkgs_dir}/*.zip")

        if(incomplete_pkgs)
            list(REMOVE_ITEM unpacked ${incomplete_pkgs})
        endif()

        vcpkg_stamp_installed_packages("${unpacked}")

        file(REMOVE_RECURSE ${bin_pkgs_dir})
    endif()

    # Everything above changed what is installed, and the listing that
    # vcpkg_is_installed() caches was read before any of it. The call below asks
    # which of the target packages made it in and gives up when the answer is
    # none, so in a vcpkg tree that started out empty it gives up every time:
    # the stale listing still says nothing is installed. What that costs is the
    # host tools, and above all the one no port declares -- a glslang[tools]
    # whose package is on the server is built from source instead.
    unset(VCPKG_INSTALLED       CACHE)
    unset(VCPKG_INSTALLED_COUNT CACHE)

    get_host_binary_packages("${wanted_ports}" host_packages_installed)

    if(NOT host_packages_installed)
        set(all_ports_found FALSE)
    endif()

    cleanup_binary_packages()

    if(all_ports_found)
        set(binary_packages_installed TRUE PARENT_SCOPE)
    endif()
endfunction()


# The overlay from a GitHub repository's archive of a branch.
#
# Downloaded only when the remote head differs from the extracted one, the way
# the vcpkg-binpkg tool above is handled: a branch archive has no version to
# stamp, so nothing else would ever refresh it.
function(fetch_vcpkg_overlay_archive repo overlay_dir)
    string(REGEX REPLACE "/+$"      "" repo "${repo}")
    string(REGEX REPLACE "[.]git$"  "" repo "${repo}")

    set(head "")

    find_package(Git QUIET)

    if(GIT_FOUND)
        git_no_prompt(git_cmd)

        execute_process(
            COMMAND ${git_cmd} ls-remote "${repo}.git" refs/heads/master
            OUTPUT_VARIABLE ls_remote
            ERROR_QUIET
            RESULT_VARIABLE ls_error
            OUTPUT_STRIP_TRAILING_WHITESPACE
        )

        if(ls_error EQUAL 0)
            string(REGEX MATCH "^[0-9a-f]+" head "${ls_remote}")
        endif()
    endif()

    file(GLOB portfiles "${overlay_dir}/*/portfile.cmake")

    if(portfiles AND head AND head STREQUAL "${VCPKG_OVERLAY_COMMIT}")
        return()
    endif()

    if(NOT head AND portfiles)
        message(STATUS "Could not reach ${repo}; using the extracted vcpkg overlay.")
        return()
    endif()

    if(head)
        set(ref "${head}")
    else()
        set(ref "refs/heads/master")
    endif()

    # GitHub serves a ref as .zip and as .tar.gz, and file(ARCHIVE_EXTRACT)
    # reads either from the bytes rather than the name. It does not serve .tgz,
    # so .tar.gz is the second name to try.
    set(fetched FALSE)

    foreach(ext zip tar.gz)
        set(archive "${CMAKE_BINARY_DIR}/vcpkg-overlay.${ext}")

        file(DOWNLOAD "${repo}/archive/${ref}.${ext}" "${archive}"
            STATUS download_status
            INACTIVITY_TIMEOUT 30
            TIMEOUT 60
        )

        list(GET download_status 0 download_error)

        if(download_error EQUAL 0)
            set(fetched TRUE)
            break()
        endif()

        list(GET download_status 1 download_message)
        file(REMOVE "${archive}")
    endforeach()

    if(NOT fetched)
        if(NOT portfiles)
            message(STATUS "Could not fetch the vcpkg overlay (${download_message}).")
        endif()

        return()
    endif()

    set(tmp "${CMAKE_BINARY_DIR}/vcpkg-overlay-extract")

    file(REMOVE_RECURSE "${tmp}")
    file(MAKE_DIRECTORY "${tmp}")
    file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${tmp}")

    # Strip the archive's top-level directory.
    file(GLOB roots LIST_DIRECTORIES true "${tmp}/*")
    set(root "")

    foreach(candidate ${roots})
        if(IS_DIRECTORY "${candidate}")
            set(root "${candidate}")
            break()
        endif()
    endforeach()

    if(root)
        file(REMOVE_RECURSE "${overlay_dir}")
        file(RENAME "${root}" "${overlay_dir}")

        set(VCPKG_OVERLAY_COMMIT "${head}" CACHE INTERNAL
            "Commit of the extracted vcpkg overlay")

        if(head)
            message(STATUS "Updated the vcpkg overlay to ${head}.")
        else()
            message(STATUS "Updated the vcpkg overlay from master.")
        endif()
    else()
        message(WARNING "The vcpkg overlay archive has no top-level directory.")
    endif()

    file(REMOVE_RECURSE "${tmp}")
    file(REMOVE "${archive}")
endfunction()

# The overlay from a git repository, for a host that serves no archive of a
# branch. Shallow, and kept shallow: what is wanted is the tip of the default
# branch and none of the history behind it.
function(clone_vcpkg_overlay repo overlay_dir)
    find_package(Git QUIET)

    if(NOT GIT_FOUND)
        message(STATUS "Git is needed to fetch the vcpkg overlay from ${repo}.")
        return()
    endif()

    git_no_prompt(git_cmd)

    if(IS_DIRECTORY "${overlay_dir}/.git")
        # Fetch and reset rather than pull: this is a mirror of a remote branch
        # that nothing here commits to, so a rewritten upstream should be taken
        # as it now stands instead of refusing to fast-forward onto it.
        execute_process(
            COMMAND ${git_cmd} -C "${overlay_dir}" fetch --depth 1 --quiet origin
            RESULT_VARIABLE fetch_error
            ERROR_VARIABLE  fetch_message
        )

        if(NOT fetch_error EQUAL 0)
            string(STRIP "${fetch_message}" fetch_message)
            message(STATUS
                "Could not update the vcpkg overlay (${fetch_message}); "
                "using the checkout at ${overlay_dir}.")
            return()
        endif()

        execute_process(
            COMMAND ${git_cmd} -C "${overlay_dir}" reset --hard --quiet FETCH_HEAD
            RESULT_VARIABLE reset_error
            ERROR_QUIET
        )

        if(reset_error EQUAL 0)
            message(STATUS "Updated the vcpkg overlay from ${repo}.")
        endif()

        return()
    endif()

    file(REMOVE_RECURSE "${overlay_dir}")

    execute_process(
        COMMAND ${git_cmd} clone --depth 1 --quiet "${repo}" "${overlay_dir}"
        RESULT_VARIABLE clone_error
        ERROR_VARIABLE  clone_message
    )

    if(clone_error EQUAL 0)
        message(STATUS "Cloned the vcpkg overlay from ${repo}.")
    else()
        string(STRIP "${clone_message}" clone_message)
        message(STATUS "Could not clone the vcpkg overlay (${clone_message}).")
    endif()
endfunction()

# Point vcpkg at the overlay the binary packages were built from.
#
# The packages on the server are built from a set of ports that is not vcpkg's,
# so a build consuming them has to resolve against the same ports. Against
# vcpkg's own tree every port the overlay carries reads as a different version,
# and the upgrade that follows an incomplete binary install rebuilds it from
# source -- wxWidgets above all, which the overlay holds at a master snapshot no
# vcpkg release matches.
#
# Which ports those are is VCPKG_OVERLAY_PORTS, from the top-level
# CMakeLists.txt: a directory to use as it stands, or a repository to fetch into
# the build directory beside the other tools. Nothing happens without it, and
# nothing happens when the environment already names an overlay -- someone with
# a checkout of it keeps theirs.
function(setup_vcpkg_overlay)
    if(NOT VCPKG_OVERLAY_PORTS)
        return()
    endif()

    if(NOT "$ENV{VCPKG_OVERLAY_PORTS}" STREQUAL "")
        return()
    endif()

    if(IS_DIRECTORY "${VCPKG_OVERLAY_PORTS}")
        set(overlay_dir "${VCPKG_OVERLAY_PORTS}")
    else()
        set(overlay_dir "${CMAKE_BINARY_DIR}/vcpkg-overlay")

        if(VCPKG_OVERLAY_PORTS MATCHES "^https?://github[.]com/")
            fetch_vcpkg_overlay_archive("${VCPKG_OVERLAY_PORTS}" "${overlay_dir}")
        else()
            clone_vcpkg_overlay("${VCPKG_OVERLAY_PORTS}" "${overlay_dir}")
        endif()
    endif()

    # An overlay is directories of portfiles. Anything else -- an extraction
    # that did not happen, a clone that failed, a directory named by mistake --
    # is one vcpkg fails on rather than ignores.
    file(GLOB overlay_portfiles "${overlay_dir}/*/portfile.cmake")

    if(NOT overlay_portfiles)
        if(IS_DIRECTORY "${overlay_dir}")
            message(STATUS
                "No vcpkg overlay ports under ${overlay_dir}; "
                "building against vcpkg's own ports.")
        else()
            message(STATUS "No vcpkg overlay; building against vcpkg's own ports.")
        endif()

        return()
    endif()

    set(ENV{VCPKG_OVERLAY_PORTS} "${overlay_dir}")

    # triplets/community, not triplets: vcpkg gives its own tree that split for
    # free but does not recurse into an overlay's, and community is where the
    # overlay's only triplet, riscv64-android, lives.
    if("$ENV{VCPKG_OVERLAY_TRIPLETS}" STREQUAL ""
            AND IS_DIRECTORY "${overlay_dir}/triplets/community")
        set(ENV{VCPKG_OVERLAY_TRIPLETS} "${overlay_dir}/triplets/community")
    endif()

    message(STATUS "Using the vcpkg overlay at ${overlay_dir}")
endfunction()

function(vcpkg_set_toolchain)
    get_filename_component(preferred_root ${CMAKE_SOURCE_DIR}/../vcpkg ABSOLUTE)

    if(NOT DEFINED VCPKG_BINARY_PACKAGES)
        set(VCPKG_BINARY_PACKAGES TRUE)
    endif()

    if(NOT DEFINED VCPKG_SOURCE_PACKAGES)
        set(VCPKG_SOURCE_PACKAGES TRUE)
    endif()

    if(NOT DEFINED POWERSHELL AND VCPKG_BINARY_PACKAGES)
        message(FATAL_ERROR "Powershell is required to use vcpkg binaries.")
    endif()

    if(NOT DEFINED ENV{VCPKG_ROOT} OR ENV{VCPKG_ROOT} MATCHES "^ *$")
        if(WIN32)
            if(EXISTS /vcpkg)
                set(VCPKG_ROOT /vcpkg)
            elseif(EXISTS c:/vcpkg)
                set(VCPKG_ROOT c:/vcpkg)
            # Prefer the preferred root to the VS default which is more difficult to deal with, if it exists.
            elseif(EXISTS ${preferred_root})
                set(VCPKG_ROOT ${preferred_root})
            else()
                find_program(vcpkg_exe_path NAME vcpkg.exe HINTS ENV PATH)

                if(vcpkg_exe_path)
                    get_filename_component(VCPKG_ROOT ${vcpkg_exe_path} DIRECTORY)
                    get_filename_component(VCPKG_ROOT ${VCPKG_ROOT}     ABSOLUTE)
                endif()

                unset(vcpkg_exe_path)
            endif()
        endif()

        if(NOT DEFINED VCPKG_ROOT)
            set(VCPKG_ROOT ${preferred_root})
        endif()

        set(ENV{VCPKG_ROOT} ${VCPKG_ROOT})
    else()
        set(VCPKG_ROOT $ENV{VCPKG_ROOT})
    endif()

    # Avoid using Visual Studio default vcpkg, because that requires elevaction.
    if(VCPKG_ROOT MATCHES "Visual Studio")
        set(mkdir_status 0)
        if(NOT EXISTS "${preferred_root}")
            file(
                MAKE_DIRECTORY "${preferred_root}"
                RESULT mkdir_status
            )
        endif()

        if(mkdir_status EQUAL 0)
            set(VCPKG_ROOT "${preferred_root}")
            set(ENV{VCPKG_ROOT} ${VCPKG_ROOT})
        endif()
    endif()

    set(VCPKG_ROOT ${VCPKG_ROOT} CACHE FILEPATH "vcpkg installation root path" FORCE)

    if(NO_VCPKG_UPDATES AND EXISTS ${VCPKG_ROOT})
        # Leave the existing checkout exactly as-is: no fetch, no pull, no
        # re-bootstrap. A vcpkg tree with local port modifications makes
        # `git pull --rebase` fail and would otherwise break every
        # reconfigure. git_up_to_date also gates the bootstrap step below.
        set(git_up_to_date TRUE)
    elseif(NOT EXISTS ${VCPKG_ROOT})
        get_filename_component(root_parent ${VCPKG_ROOT}/.. ABSOLUTE)

        execute_process(
            COMMAND git clone https://github.com/microsoft/vcpkg.git
            RESULT_VARIABLE git_status
            WORKING_DIRECTORY ${root_parent}
        )

        vcpkg_check_git_status(${git_status})
    else()
        if(NOT EXISTS ${VCPKG_ROOT}/.git)
            set(git_commands
                "git init"
                "git remote add origin https://github.com/microsoft/vcpkg.git"
                "git fetch --all --prune"
                "git reset --hard origin/master"
                "git branch --set-upstream-to=origin/master master"
            )
            foreach(git_command ${git_commands})
                separate_arguments(git_command)

                execute_process(
                    COMMAND ${git_command}
                    RESULT_VARIABLE git_status
                    WORKING_DIRECTORY ${VCPKG_ROOT}
                )

                vcpkg_check_git_status(${git_status})
            endforeach()
        else()
            execute_process(
                COMMAND git fetch origin
                RESULT_VARIABLE git_status
                WORKING_DIRECTORY ${VCPKG_ROOT}
            )
            vcpkg_check_git_status(${git_status})

            execute_process(
                COMMAND git status
                RESULT_VARIABLE git_status
                OUTPUT_VARIABLE git_status_text
                WORKING_DIRECTORY ${VCPKG_ROOT}
            )
            vcpkg_check_git_status(${git_status})

            set(git_up_to_date FALSE)

            if(git_status_text MATCHES "Your branch is up to date with")
                set(git_up_to_date TRUE)
            endif()

            if(NOT git_up_to_date)
                execute_process(
                    COMMAND git pull --rebase
                    RESULT_VARIABLE git_status
                    WORKING_DIRECTORY ${VCPKG_ROOT}
                )

                vcpkg_check_git_status(${git_status})
            endif()
        endif()
    endif()

    # build latest vcpkg, if needed
    if(NOT git_up_to_date)
        if(WIN32)
            # Not bootstrap-vcpkg.bat: it is a one-liner that invokes
            # powershell.exe by name, and Windows PowerShell 5.1 is absent on
            # some hosts (the GitHub Windows 11 Arm images ship only pwsh 7).
            # scripts/bootstrap.ps1 is what the .bat runs anyway, and it
            # already picks the arm64 vcpkg build on arm64 hosts.
            execute_process(
                COMMAND ${POWERSHELL} -NoProfile -ExecutionPolicy Bypass
                    -File "${VCPKG_ROOT}/scripts/bootstrap.ps1" -disableMetrics
                WORKING_DIRECTORY ${VCPKG_ROOT}
                RESULT_VARIABLE vcpkg_bootstrap_status
            )
            if(NOT vcpkg_bootstrap_status EQUAL 0 OR NOT EXISTS "${VCPKG_ROOT}/vcpkg.exe")
                message(FATAL_ERROR "Bootstrapping vcpkg failed: no vcpkg.exe in ${VCPKG_ROOT}")
            endif()
        else()
            execute_process(
                COMMAND ./bootstrap-vcpkg.sh
                WORKING_DIRECTORY ${VCPKG_ROOT}
            )
        endif()
    endif()

    if(WIN32)
        set(VCPKG_PROGRAM_EXECUTABLE "${VCPKG_ROOT}/vcpkg.exe" CACHE FILEPATH "vcpkg executable" FORCE)
    else()
        set(VCPKG_PROGRAM_EXECUTABLE "${VCPKG_ROOT}/vcpkg" CACHE FILEPATH "vcpkg executable" FORCE)
    endif()

    # Report the port set the frontend selection resolved to; which ports are
    # missing from it is the usual thing to check when a dependency turns up
    # unexpectedly absent.
    set(deps_report ${VCPKG_DEPS})

    list(LENGTH VCPKG_DEPS_OPTIONAL optionals_report_len)
    if(optionals_report_len GREATER 0)
        math(EXPR optionals_report_last "${optionals_report_len} - 1")

        foreach(i RANGE 0 ${optionals_report_last} 2)
            list(GET VCPKG_DEPS_OPTIONAL ${i} dep)
            list(APPEND deps_report "${dep}?")
        endforeach()
    endif()

    message(VERBOSE
        "vcpkg ports for the selected frontends (ENABLE_WX=${ENABLE_WX} "
        "ENABLE_SDL=${ENABLE_SDL} ENABLE_LIBRETRO=${ENABLE_LIBRETRO}): "
        "${deps_report}")

    setup_vcpkg_overlay()

    # Before the binary packages, which would otherwise upgrade them.
    remove_retired_ports()

    if (NOT (NO_VCPKG_UPDATES OR (NOT VCPKG_BINARY_PACKAGES)))
        get_binary_packages()
    endif()

    # Whether anything is to be installed from source at all.
    #
    # Beyond the conditions that always governed it there is the case of the
    # binary packages having been out of reach altogether: no listing, nothing
    # in the listing, no tool to install with. Nothing then says which ports are
    # missing, and what used to be made of that was that all of them were --
    # the whole dependency set installed from source and then `vcpkg upgrade`,
    # which rebuilds every port whose version in the port tree differs from the
    # installed one. That is a long way round to the state already in place,
    # which is where a connection to the package listing that timed out would
    # leave a tree that had everything.
    #
    # A tree that has everything is left alone. One that does not still gets
    # the whole set, there being nothing better to go on.
    set(vcpkg_source_install TRUE)

    if(binary_packages_installed OR NO_VCPKG_UPDATES OR (NOT VCPKG_SOURCE_PACKAGES))
        set(vcpkg_source_install FALSE)
    elseif(NOT (DEFINED VCPKG_MISSING_PORTS AND VCPKG_MISSING_PORTS))
        vcpkg_ports_not_installed("${VCPKG_WANTED_PORTS}" "${VCPKG_TARGET_TRIPLET}"
                                  vcpkg_ports_absent)

        if(VCPKG_WANTED_PORTS AND NOT vcpkg_ports_absent)
            message(STATUS
                "Every port for ${VCPKG_TARGET_TRIPLET} is installed and none "
                "can be checked against the server; leaving them as they are.")
            set(vcpkg_source_install FALSE)
        endif()
    endif()

    if(vcpkg_source_install)
        # If get_binary_packages exposed a list of missing ports, install
        # only those from source. Running `vcpkg install ${VCPKG_DEPS}`
        # over the entire dep set would re-resolve every port against
        # the current local port tree and rebuild ports we already
        # binary-installed if their port-tree versions don't match the
        # binary-cache versions (the cascading rebuild). Restricting
        # the install to ports actually missing from the binary cache
        # keeps the others as they are. Same idea for the upgrade step:
        # skip it when we have already-installed binaries we don't want
        # touched.
        if(DEFINED VCPKG_MISSING_PORTS AND VCPKG_MISSING_PORTS)
            message(STATUS "Source-installing missing ports only: ${VCPKG_MISSING_PORTS}")
            set(_install_targets ${VCPKG_MISSING_PORTS})
            set(_skip_upgrade TRUE)
        else()
            set(_install_targets ${VCPKG_DEPS})
            set(_skip_upgrade FALSE)
        endif()

        # Install core deps (or just the missing ones).
        execute_process(
            COMMAND ${VCPKG_PROGRAM_EXECUTABLE} --triplet ${VCPKG_TARGET_TRIPLET} install ${_install_targets} --allow-unsupported --recurse --keep-going
            WORKING_DIRECTORY ${VCPKG_ROOT}
        )

        # Upgrade any outdated ports - but only when we did a full
        # source install. A surgical install of just the missing
        # ports must not be followed by `vcpkg upgrade` because that
        # walks the whole installed set and would rebuild ports we
        # were trying to keep.
        if(NOT _skip_upgrade)
            execute_process(
                COMMAND ${VCPKG_PROGRAM_EXECUTABLE} upgrade --no-dry-run --allow-unsupported --keep-going
                WORKING_DIRECTORY ${VCPKG_ROOT}
            )
        endif()

        # Install optional deps. The list is empty when no frontend that uses
        # any of them was selected, and foreach(RANGE 0 -1 2) is an error.
        list(LENGTH VCPKG_DEPS_OPTIONAL optionals_list_len)

        unset(optional_deps)

        if(optionals_list_len GREATER 0)
            math(EXPR optionals_list_last "${optionals_list_len} - 1")

            foreach(i RANGE 0 ${optionals_list_last} 2)
                list(GET VCPKG_DEPS_OPTIONAL ${i} dep)

                math(EXPR var_idx "${i} + 1")
                list(GET VCPKG_DEPS_OPTIONAL ${var_idx} var)

                if(NOT DEFINED ${var} OR ${var})
                    list(APPEND optional_deps ${dep})
                    set(${var} ON)
                else()
                    set(${var} OFF)
                endif()
            endforeach()
        endif()

        if(optional_deps)
            execute_process(
                COMMAND ${VCPKG_PROGRAM_EXECUTABLE} --triplet ${VCPKG_TARGET_TRIPLET} install ${optional_deps}
                WORKING_DIRECTORY ${VCPKG_ROOT}
            )
        endif()
    endif()

    # Tools the build runs on this machine -- glslangValidator compiles the DLSS
    # NR shaders -- have to exist for the host triplet. vcpkg installs a port's
    # *declared* host dependencies by itself, but a tool the build invokes
    # directly is nobody's dependency, so it is asked for by name. Only what is
    # still missing after the binary packages, by port and by feature: a
    # glslang without [tools] has no glslangValidator in it.
    #
    # A native build needs it every bit as much as a cross build does. Skipping
    # this when the two triplets match left the one case where nothing installs
    # the tools at all -- not vcpkg, which no port asks, and not the line below,
    # which was not reached -- and the shader step failed much later, looking
    # for a glslangValidator that nothing had ever been asked to provide.
    if(VCPKG_HOST_DEPS AND NOT NO_VCPKG_UPDATES)
        set(host_deps_wanted "")

        foreach(dep ${VCPKG_HOST_DEPS})
            string(REGEX REPLACE "\\[.*\\]" "" port_name "${dep}")
            vcpkg_ports_not_installed("${port_name}" "${VCPKG_HOST_TRIPLET}" port_absent)

            if(port_absent)
                list(APPEND host_deps_wanted "${dep}")
                continue()
            endif()

            if(POWERSHELL AND EXISTS "${CMAKE_BINARY_DIR}/vcpkg-binpkg/vcpkg-binpkg.psm1")
                # Reads the status database, which also fills the feature
                # listing vcpkg_missing_features() consults; the binary-package
                # step cleared the cached copy when it finished.
                vcpkg_is_installed(${port_name} 0 ${VCPKG_HOST_TRIPLET} ${POWERSHELL} port_installed)
                vcpkg_missing_features("${dep}" "${VCPKG_HOST_TRIPLET}" features_absent)

                if(NOT port_installed OR features_absent)
                    list(APPEND host_deps_wanted "${dep}")
                endif()
            endif()
        endforeach()

        if(host_deps_wanted)
            message(STATUS "Installing the tools the build runs for ${VCPKG_HOST_TRIPLET}: ${host_deps_wanted}")

            execute_process(
                COMMAND ${VCPKG_PROGRAM_EXECUTABLE} --triplet ${VCPKG_HOST_TRIPLET} install ${host_deps_wanted} --allow-unsupported --recurse --keep-going
                WORKING_DIRECTORY ${VCPKG_ROOT}
                RESULT_VARIABLE host_deps_status
            )
            # Unchecked, a missing vcpkg.exe or a failed port build only
            # surfaces much later as "glslangValidator not found".
            if(NOT host_deps_status EQUAL 0)
                message(FATAL_ERROR "Installing the host tools (${host_deps_wanted}) for ${VCPKG_HOST_TRIPLET} failed")
            endif()

            # The cached listing predates this install.
            unset(VCPKG_INSTALLED       CACHE)
            unset(VCPKG_INSTALLED_COUNT CACHE)
        endif()
    endif()

    if(WIN32 AND VCPKG_TARGET_TRIPLET MATCHES x64 AND CMAKE_GENERATOR MATCHES "Visual Studio")
        set(CMAKE_GENERATOR_PLATFORM x64 CACHE STRING "visual studio build architecture" FORCE)
    endif()

    if(WIN32 AND NOT CMAKE_GENERATOR MATCHES "Visual Studio" AND NOT DEFINED CMAKE_CXX_COMPILER)
        if(VCPKG_TARGET_TRIPLET MATCHES "-windows-")
            # set toolchain to VS for e.g. Ninja or jom
            set(CMAKE_C_COMPILER   cl CACHE STRING "Microsoft C/C++ Compiler" FORCE)
            set(CMAKE_CXX_COMPILER cl CACHE STRING "Microsoft C/C++ Compiler" FORCE)
        endif()
    endif()

    # Keep a caller-supplied toolchain (e.g. Qt's qt.toolchain.cmake, which
    # chainloads the Android NDK toolchain) as the project toolchain. vcpkg.cmake
    # is included directly at the bottom of this file either way, so vcpkg
    # integration is not lost by leaving CMAKE_TOOLCHAIN_FILE alone.
    if(VBAM_OUTER_TOOLCHAIN_FILE)
        set(CMAKE_TOOLCHAIN_FILE "${VBAM_OUTER_TOOLCHAIN_FILE}"                        CACHE FILEPATH  "toolchain"             FORCE)
    else()
        set(CMAKE_TOOLCHAIN_FILE "${VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake"       CACHE FILEPATH  "vcpkg toolchain"       FORCE)
    endif()

    set(CMAKE_PREFIX_PATH       "${VCPKG_ROOT}/installed/${VCPKG_TARGET_TRIPLET}/"      CACHE STRING    "vcpkg prefix path"     FORCE)

    # These may be set in an MSYS2 environment and interfere with finding packages.
    unset(ENV{PKG_CONFIG_PATH})
    unset(ENV{PKG_CONFIG_SYSTEM_LIBRARY_PATH})
    unset(ENV{PKG_CONFIG_SYSTEM_INCLUDE_PATH})
endfunction()

vcpkg_set_toolchain()

include(${VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake)

# vcpkg.cmake registers exactly one tools tree on CMAKE_PROGRAM_PATH, and with
# host tools turned on that is the host's. The tools the *target* set brings in
# live in the target tree -- wxrc, msgfmt, the pcre2 and libiconv helpers --
# and for a vcpkg build that tree is the only place they appear at all, PATH
# knows nothing about them. A native build used to get them because the target
# tree was the tree that got registered; drop it and the wx build stops at
# "Could not find a wxrc executable".
#
# So put it back, behind the host's rather than in front of it: a tool that
# runs here is still found first, and one that exists only for the target is
# found rather than not found. That is also an improvement on what a cross
# build had before, where the target tree was the only one on offer and every
# hit in it was a binary this machine cannot execute.
if(DEFINED VCPKG_TARGET_TRIPLET AND NOT VCPKG_HOST_TRIPLET STREQUAL VCPKG_TARGET_TRIPLET)
    if(DEFINED VCPKG_INSTALLED_DIR)
        set(vbam_target_tools "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/tools")
    else()
        set(vbam_target_tools "${VCPKG_ROOT}/installed/${VCPKG_TARGET_TRIPLET}/tools")
    endif()

    if(IS_DIRECTORY "${vbam_target_tools}")
        list(APPEND CMAKE_PROGRAM_PATH "${vbam_target_tools}")

        # Each port's own directory, and its bin/ where it has one, the way
        # vcpkg.cmake lays out the tree it registers itself.
        file(GLOB vbam_target_tool_dirs LIST_DIRECTORIES true "${vbam_target_tools}/*")

        foreach(vbam_target_tool_dir IN LISTS vbam_target_tool_dirs)
            if(NOT IS_DIRECTORY "${vbam_target_tool_dir}")
                continue()
            endif()

            if(IS_DIRECTORY "${vbam_target_tool_dir}/bin")
                list(APPEND CMAKE_PROGRAM_PATH "${vbam_target_tool_dir}/bin")
            else()
                list(APPEND CMAKE_PROGRAM_PATH "${vbam_target_tool_dir}")
            endif()
        endforeach()

        unset(vbam_target_tool_dir)
        unset(vbam_target_tool_dirs)
    endif()

    unset(vbam_target_tools)
endif()

# ---------------------------------------------------------------------------
# The rest of the vcpkg integration
#
# Everything from here down runs at file scope rather than inside
# vcpkg_set_toolchain(), so what it sets is visible to the top-level
# CMakeLists.txt and to the toolchain modules included from it much later. It
# also runs only when vcpkg is actually in play: a build with no triplet to
# infer leaves this file at one of the returns near the top, before vcpkg.cmake
# is included at all.
# ---------------------------------------------------------------------------

# The installed tree this build consumes, picked the way the tools block above
# picks it: VCPKG_INSTALLED_DIR is vcpkg.cmake's own and is the one that moves
# in manifest mode, and the tree under VCPKG_ROOT is where it sits otherwise.
if(DEFINED VCPKG_INSTALLED_DIR)
    set(vbam_vcpkg_tree "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}")
else()
    set(vbam_vcpkg_tree "${VCPKG_ROOT}/installed/${VCPKG_TARGET_TRIPLET}")
endif()

# The triplet's CRT linkage, for Toolchain-msvc.cmake to build against.
#
# vcpkg.cmake does not settle this for its consumer -- neither VCPKG_CRT_LINKAGE
# nor CMAKE_MSVC_RUNTIME_LIBRARY occurs anywhere in the file -- so a build that
# wants to match the packages it links has to read the triplet itself. Getting
# it wrong is not a warning: a /MT program calling /MD packages carries two C
# runtimes, with a heap, a FILE table and an errno each, and the first pointer
# that crosses between them is a crash a long way from the cause.
#
# The triplet file is included rather than scanned, because the value is often
# not in the file that bears the name: the overlay's triplets are a line of
# their own plus an include() of the stock one -- triplets-v143 sets the
# toolset that way -- and a regex over the named file would see neither the
# linkage nor the include. VCPKG_ROOT_DIR is how those includes spell the root.
function(vbam_vcpkg_crt_linkage out_var)
    set(VCPKG_ROOT_DIR "${VCPKG_ROOT}")

    foreach(triplet_dir IN LISTS vbam_triplet_dirs)
        set(triplet_file "${triplet_dir}/${VCPKG_TARGET_TRIPLET}.cmake")

        if(NOT EXISTS "${triplet_file}")
            continue()
        endif()

        include("${triplet_file}")

        if(DEFINED VCPKG_CRT_LINKAGE)
            set(${out_var} "${VCPKG_CRT_LINKAGE}" PARENT_SCOPE)
            return()
        endif()
    endforeach()

    # No triplet file, or one that leaves it to vcpkg's own default. Fall back
    # to the name: of the stock triplets only the -static-md pair sets the two
    # linkages apart, and that one is the dynamic CRT, so a plain -static tail
    # is the whole of the static case.
    if(VCPKG_TARGET_TRIPLET MATCHES "-static$")
        set(${out_var} "static"  PARENT_SCOPE)
    else()
        set(${out_var} "dynamic" PARENT_SCOPE)
    endif()
endfunction()

# Overlay triplets first, the way vcpkg resolves them: the overlay is what
# VCPKG_OVERLAY_TRIPLETS points at, and on Windows setup_build_env points it at
# a per-toolkit directory. It is a native path list, so ';' separated here.
set(vbam_triplet_dirs)

if(NOT "$ENV{VCPKG_OVERLAY_TRIPLETS}" STREQUAL "")
    file(TO_CMAKE_PATH "$ENV{VCPKG_OVERLAY_TRIPLETS}" vbam_overlay_triplet_dirs)
    list(APPEND vbam_triplet_dirs ${vbam_overlay_triplet_dirs})
    unset(vbam_overlay_triplet_dirs)
endif()

list(APPEND vbam_triplet_dirs "${VCPKG_ROOT}/triplets" "${VCPKG_ROOT}/triplets/community")

vbam_vcpkg_crt_linkage(VBAM_VCPKG_CRT_LINKAGE)

unset(vbam_triplet_dirs)

# VCPKG_TOOLCHAIN is set by vcpkg.cmake itself. Testing CMAKE_TOOLCHAIN_FILE
# would miss the case where vcpkg is loaded alongside another toolchain file
# (see VBAM_OUTER_TOOLCHAIN_FILE above).
#
# This lived in the top-level CMakeLists.txt, where it ran after project() and
# could therefore test MSVC. MSVC is not set until a compiler has been
# detected, so the triplet picks the flag spelling instead; every -windows
# triplet is cl or clang-cl, and both take /I.
#
# A normal variable and not CMAKE_<LANG>_FLAGS_INIT, which is the usual way to
# seed flags from before project(). Toolchain-msvc.cmake clears the
# CMAKE_<LANG>_FLAGS *cache* entries to take the flags off CMake's own
# defaults, so an _INIT-seeded value would be wiped halfway through the
# configure. CMP0126 is NEW here -- cmake_policy(VERSION 3.19...3.28.3), at the
# top of the top-level file -- so a normal variable shadows the cache entry for
# the rest of the run and that clear cannot reach it.
#
# What the cache carries, and this therefore hides, is MSVC's own
# "/DWIN32 /D_WINDOWS" out of CMAKE_<LANG>_FLAGS_INIT. Toolchain-msvc.cmake
# defines WIN32 and _WINDOWS itself, so nothing goes missing with it.
if(VCPKG_TOOLCHAIN)
    add_compile_definitions(-DVCPKG)

    if(VCPKG_TARGET_TRIPLET MATCHES "-windows")
        set(vbam_vcpkg_include_flag "/I\"${vbam_vcpkg_tree}/include\"")
    else()
        set(vbam_vcpkg_include_flag "-I\"${vbam_vcpkg_tree}/include\"")
    endif()

    foreach(lang C CXX OBJC OBJCXX)
        set(CMAKE_${lang}_FLAGS "${vbam_vcpkg_include_flag} ${CMAKE_${lang}_FLAGS}")
    endforeach()

    unset(vbam_vcpkg_include_flag)
endif()

# With a static vcpkg triplet there are no DLL dependencies to stage next to the
# executables -- everything is linked statically, and the Vulkan loader is loaded
# dynamically (delay-loaded), not as a normal import. So vcpkg's app-local
# deployment has nothing to copy; turn it off to skip its per-target post-build
# step and the "deploying dependencies" message it prints. Dynamic triplets still
# need it, so this is gated on a static triplet.
if(VCPKG_TARGET_TRIPLET MATCHES "static")
    set(VCPKG_APPLOCAL_DEPS OFF)
endif()

# The two MinGW triplets take their LIB and INCLUDE from the vcpkg tree.
#
# These are MSVC variables, and windows-dev-guide's profile.ps1 runs
# vcvarsall.bat and imports its environment, so every shell here has them
# pointing at MSVC and the Windows SDK -- at the x64 directories, for the
# prompt the profile loads. CMake searches $ENV{LIB} in find_library() and
# $ENV{INCLUDE} in find_path() before anything else, ahead of HINTS and ahead
# of any toolchain or system path, and CMAKE_FIND_LIBRARY_SUFFIXES for MinGW
# ends in .lib, so an SDK import library matches:
#
#   find_library(... advapi32)
#     -> .../Windows Kits/10/Lib/10.0.28000.0/um/x64/AdvAPI32.Lib
#
# which is what pkg_check_modules(... IMPORTED_TARGET ...) resolves the
# -ladvapi32 in x265's pkg-config Libs to, and it reaches the link line of
# everything that links ffmpeg. binutils refuses the archive -- "recognised
# but unhandled machine type (0x8664) in Import Library Format archive" -- so
# nothing has come of it so far, but an x86_64 import library has no business
# in a MinGW link, and the same goes for the Gdi32, Ole32, OleAut32, ShLwApi,
# User32, Uuid and Vfw32 the ffmpeg .pc files name.
#
# Point both at the triplet's own directories instead. A name vcpkg does not
# ship is then simply not found, which is the right answer: pkg-config keeps
# it as a plain name, the link line gets -ladvapi32, and gcc takes it from its
# own sysroot.
#
# The two blocks that put the MinGW compiler on PATH run far above this, long
# before vcpkg_set_toolchain() has worked out where the installed tree is, so
# this half of the triplet handling has to live down here.
if(CMAKE_HOST_WIN32 AND VCPKG_TARGET_TRIPLET MATCHES "^(x86|x64)-mingw")
    # Same ordering as the bin/ directories below: the configuration's own
    # tree first, the other one after it for a package that ships only one.
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        set(vbam_vcpkg_lib_dirs "${vbam_vcpkg_tree}/debug/lib" "${vbam_vcpkg_tree}/lib")
    else()
        set(vbam_vcpkg_lib_dirs "${vbam_vcpkg_tree}/lib" "${vbam_vcpkg_tree}/debug/lib")
    endif()

    set(vbam_vcpkg_lib_native)

    foreach(lib_dir IN LISTS vbam_vcpkg_lib_dirs)
        if(IS_DIRECTORY "${lib_dir}")
            file(TO_NATIVE_PATH "${lib_dir}" lib_dir_native)
            list(APPEND vbam_vcpkg_lib_native "${lib_dir_native}")
            unset(lib_dir_native)
        endif()
    endforeach()

    string(JOIN ";" vbam_vcpkg_lib_path ${vbam_vcpkg_lib_native})
    set(ENV{LIB} "${vbam_vcpkg_lib_path}")

    file(TO_NATIVE_PATH "${vbam_vcpkg_tree}/include" vbam_vcpkg_include_native)
    set(ENV{INCLUDE} "${vbam_vcpkg_include_native}")

    message(STATUS "MinGW triplet ${VCPKG_TARGET_TRIPLET}: LIB=$ENV{LIB}")
    message(STATUS "MinGW triplet ${VCPKG_TARGET_TRIPLET}: INCLUDE=$ENV{INCLUDE}")

    unset(vbam_vcpkg_include_native)
    unset(vbam_vcpkg_lib_path)
    unset(vbam_vcpkg_lib_native)
    unset(vbam_vcpkg_lib_dirs)
endif()

# The triplet's bin/ on PATH for the rest of the configure.
#
# A dynamic triplet keeps its DLLs there, and nothing otherwise puts that
# directory in front of a process CMake starts. A try_run probe --
# check_c_source_runs() and the rest -- links against the import library,
# compiles, links, and then cannot start, which CMake reports as a plain false
# with no way to tell it from an honest negative. That is how the DLSS NR
# libpng check came to report the header and the library as different libpngs:
# they are one package, and the probe exited 0xc0000135, STATUS_DLL_NOT_FOUND.
#
# The debug tree goes first on a debug configure, since those are the DLLs such
# a probe will have linked against, and second otherwise so it is still there
# for a package that ships only a debug build of something.
#
# ninja does not inherit any of this, so the build-time half is done separately
# below, through the wrapper that already exists for the VS tools.
if(CMAKE_HOST_WIN32)
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        set(vbam_vcpkg_bin_dirs "${vbam_vcpkg_tree}/debug/bin" "${vbam_vcpkg_tree}/bin")
    else()
        set(vbam_vcpkg_bin_dirs "${vbam_vcpkg_tree}/bin" "${vbam_vcpkg_tree}/debug/bin")
    endif()

    set(vbam_vcpkg_bin_native)

    foreach(bin_dir IN LISTS vbam_vcpkg_bin_dirs)
        if(IS_DIRECTORY "${bin_dir}")
            file(TO_NATIVE_PATH "${bin_dir}" bin_dir_native)
            list(APPEND vbam_vcpkg_bin_native "${bin_dir_native}")
            unset(bin_dir_native)
        endif()
    endforeach()

    if(vbam_vcpkg_bin_native)
        string(JOIN ";" vbam_vcpkg_bin_path ${vbam_vcpkg_bin_native})
        set(ENV{PATH} "${vbam_vcpkg_bin_path};$ENV{PATH}")
        unset(vbam_vcpkg_bin_path)

        # And at build time, where PATH comes from the wrapper the top-level
        # CMakeLists.txt writes out of VBAM_VS_TOOL_PATHS -- for ninja and for
        # the powershell that runs vcpkg's post-build scripts. A dynamic
        # triplet's tools are linked against the DLLs in bin/: wxrc, msgfmt and
        # lrelease all are, and the build runs them. Nothing else puts that
        # directory in front of a build-time process.
        #
        # Guarded against repeating itself. The variable is cached, and the
        # block that writes it runs only when the VS environment had to be
        # loaded, so a plain append would add another copy per configure.
        #
        # Only reaches a build whose VS environment was auto-loaded, since that
        # is the only one the wrapper is written for. One started from a VS
        # prompt takes PATH from the shell, as it always has.
        if(DEFINED VBAM_VS_TOOL_PATHS)
            set(vbam_vs_tool_paths "${VBAM_VS_TOOL_PATHS}")

            foreach(bin_dir_native IN LISTS vbam_vcpkg_bin_native)
                if(NOT bin_dir_native IN_LIST vbam_vs_tool_paths)
                    list(APPEND vbam_vs_tool_paths "${bin_dir_native}")
                endif()
            endforeach()

            set(VBAM_VS_TOOL_PATHS "${vbam_vs_tool_paths}" CACHE STRING "" FORCE)

            unset(vbam_vs_tool_paths)
        endif()
    endif()

    unset(vbam_vcpkg_bin_native)
    unset(vbam_vcpkg_bin_dirs)
endif()

unset(vbam_vcpkg_tree)
