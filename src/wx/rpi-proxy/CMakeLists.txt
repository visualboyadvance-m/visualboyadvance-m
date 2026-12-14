# RPI Proxy - Cross-architecture filter plugin support
# This allows 64-bit VBA-M builds to load 32-bit RPI filter plugins

if(NOT WIN32)
    return()
endif()

include(ExternalProject)

# The proxy client is only needed in 64-bit builds
if(X86_64 OR ARM64)
    # Add the proxy client library
    add_library(vbam-rpi-proxy STATIC
        RpiProxyClient.cpp
        RpiProxyClient.h
        SharedFilterBuffer.h
        rpi-host-rc.h
    )

    target_include_directories(vbam-rpi-proxy PUBLIC
        ${CMAKE_SOURCE_DIR}/src
    )

    # RpiProxyClient.h includes wx headers, so its users need them too.
    # vcpkg puts them on the global include path, MinGW does not.
    target_include_directories(vbam-rpi-proxy BEFORE PUBLIC
        ${wxWidgets_INCLUDE_DIRS}
    )
    target_compile_options(vbam-rpi-proxy PUBLIC ${wxWidgets_CXX_FLAGS})

    target_link_libraries(vbam-rpi-proxy
        ${wxWidgets_LIBRARIES}
        shlwapi
    )

    target_compile_definitions(vbam-rpi-proxy PRIVATE
        ${wxWidgets_DEFINITIONS}
    )

    # Directory where the 32-bit host will be built/found
    set(RPI_HOST_BUILD_DIR "${CMAKE_BINARY_DIR}/rpi-host-x86")
    set(RPI_HOST_EXE_OUTPUT "${RPI_HOST_BUILD_DIR}/vbam-rpi-host.exe")

    # Check if user provided a pre-built host exe path
    if(NOT DEFINED RPI_HOST_EXE_PATH)
        # Default locations to check for pre-built host
        if(EXISTS "${CMAKE_SOURCE_DIR}/win32-deps/rpi-host/vbam-rpi-host.exe")
            set(RPI_HOST_EXE_PATH "${CMAKE_SOURCE_DIR}/win32-deps/rpi-host/vbam-rpi-host.exe")
            message(STATUS "Using pre-built RPI Host from win32-deps: ${RPI_HOST_EXE_PATH}")
        endif()
    endif()

    # If no pre-built host found, try to build it automatically with MSVC
    if(NOT RPI_HOST_EXE_PATH AND MSVC)
        message(VERBOSE "Will build 32-bit RPI Host automatically using MSVC x86 toolchain")

        # Determine the generator to use for the 32-bit build
        # For Visual Studio generators, we use the same generator with -A Win32
        if(CMAKE_GENERATOR MATCHES "Visual Studio")
            set(RPI_HOST_GENERATOR "${CMAKE_GENERATOR}")
            set(RPI_HOST_GENERATOR_PLATFORM "Win32")
        elseif(CMAKE_GENERATOR STREQUAL "Ninja" OR CMAKE_GENERATOR STREQUAL "Ninja Multi-Config")
            # For Ninja, we need to find the x86 MSVC toolchain
            set(RPI_HOST_GENERATOR "Ninja")
            set(RPI_HOST_GENERATOR_PLATFORM "")
        else()
            set(RPI_HOST_GENERATOR "NMake Makefiles")
            set(RPI_HOST_GENERATOR_PLATFORM "")
        endif()

        # Create a minimal CMakeLists.txt for the host build
        # This avoids needing the full VBA-M CMake configuration
        set(RPI_HOST_CMAKELISTS_CONTENT [=[
cmake_minimum_required(VERSION 3.15)
project(vbam-rpi-host C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Use static CRT linking to avoid conflicts with plugins that use different CRT versions
# Some plugins use legacy msvcrt.dll while modern MSVC uses UCRT - static linking avoids this
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_executable(vbam-rpi-host
    ${SOURCE_DIR}/src/wx/rpi-proxy/host/rpi-host-main.cpp
)

target_include_directories(vbam-rpi-host PRIVATE
    ${SOURCE_DIR}/src
)

target_link_libraries(vbam-rpi-host
    kernel32
)

# Note: We use main() not WinMain(), so don't set WIN32_EXECUTABLE
# The host hides its console window programmatically with FreeConsole()

install(TARGETS vbam-rpi-host RUNTIME DESTINATION .)
# 32-bit plugin the proxy test loads through the host.
add_library(vbam-rpi-test-plugin MODULE
    ${SOURCE_DIR}/src/wx/rpi-proxy/test/rpi-test-plugin.cpp
)
target_include_directories(vbam-rpi-test-plugin PRIVATE
    ${SOURCE_DIR}/src
)
set_target_properties(vbam-rpi-test-plugin PROPERTIES PREFIX "" SUFFIX ".rpi")
install(TARGETS vbam-rpi-test-plugin LIBRARY DESTINATION .)
]=])

        # Write the CMakeLists.txt for the external project
        file(MAKE_DIRECTORY "${RPI_HOST_BUILD_DIR}")
        string(REPLACE "\${SOURCE_DIR}" "${CMAKE_SOURCE_DIR}" RPI_HOST_CMAKELISTS_FINAL "${RPI_HOST_CMAKELISTS_CONTENT}")
        file(WRITE "${RPI_HOST_BUILD_DIR}/CMakeLists.txt" "${RPI_HOST_CMAKELISTS_FINAL}")

        # Determine build type for the external project
        if(CMAKE_BUILD_TYPE)
            set(RPI_HOST_BUILD_TYPE "${CMAKE_BUILD_TYPE}")
        else()
            set(RPI_HOST_BUILD_TYPE "Release")
        endif()

        # For Visual Studio generators, use ExternalProject with platform specification
        if(CMAKE_GENERATOR MATCHES "Visual Studio")
            ExternalProject_Add(vbam-rpi-host-build
                SOURCE_DIR "${RPI_HOST_BUILD_DIR}"
                BINARY_DIR "${RPI_HOST_BUILD_DIR}/build"
                CMAKE_GENERATOR "${RPI_HOST_GENERATOR}"
                CMAKE_GENERATOR_PLATFORM "${RPI_HOST_GENERATOR_PLATFORM}"
                CMAKE_ARGS
                    -DCMAKE_BUILD_TYPE=${RPI_HOST_BUILD_TYPE}
                    -DCMAKE_INSTALL_PREFIX=${RPI_HOST_BUILD_DIR}/install
                BUILD_COMMAND ${CMAKE_COMMAND} --build . --config ${RPI_HOST_BUILD_TYPE}
                INSTALL_COMMAND ${CMAKE_COMMAND} --install . --config ${RPI_HOST_BUILD_TYPE}
                BUILD_BYPRODUCTS
                    "${RPI_HOST_BUILD_DIR}/install/vbam-rpi-host.exe"
                    "${RPI_HOST_BUILD_DIR}/install/vbam-rpi-test-plugin.rpi"
                DOWNLOAD_COMMAND ""
                UPDATE_COMMAND ""
            )
            set(RPI_HOST_EXE_OUTPUT "${RPI_HOST_BUILD_DIR}/install/vbam-rpi-host.exe")
        else()
            # For Ninja/NMake, we need to set up the x86 environment
            # Find vcvarsall.bat to set up the x86 environment
            get_filename_component(MSVC_COMPILER_DIR "${CMAKE_CXX_COMPILER}" DIRECTORY)

            # Try to find vcvarsall.bat
            # It's typically in VC/Auxiliary/Build relative to the VS installation
            set(VCVARSALL_SEARCH_PATHS
                "${MSVC_COMPILER_DIR}/../../../../../../Auxiliary/Build"
                "${MSVC_COMPILER_DIR}/../../../Auxiliary/Build"
                "$ENV{VSINSTALLDIR}/VC/Auxiliary/Build"
                "$ENV{VS2022INSTALLDIR}/VC/Auxiliary/Build"
                "$ENV{VS2019INSTALLDIR}/VC/Auxiliary/Build"
                "C:/Program Files/Microsoft Visual Studio/2022/Enterprise/VC/Auxiliary/Build"
                "C:/Program Files/Microsoft Visual Studio/2022/Professional/VC/Auxiliary/Build"
                "C:/Program Files/Microsoft Visual Studio/2022/Community/VC/Auxiliary/Build"
                "C:/Program Files (x86)/Microsoft Visual Studio/2019/Enterprise/VC/Auxiliary/Build"
                "C:/Program Files (x86)/Microsoft Visual Studio/2019/Professional/VC/Auxiliary/Build"
                "C:/Program Files (x86)/Microsoft Visual Studio/2019/Community/VC/Auxiliary/Build"
            )

            unset(VCVARSALL_BAT)
            foreach(SEARCH_PATH ${VCVARSALL_SEARCH_PATHS})
                if(EXISTS "${SEARCH_PATH}/vcvarsall.bat")
                    get_filename_component(VCVARSALL_BAT "${SEARCH_PATH}/vcvarsall.bat" ABSOLUTE)
                    break()
                endif()
            endforeach()

            if(VCVARSALL_BAT)
                message(VERBOSE "Found vcvarsall.bat: ${VCVARSALL_BAT}")

                # Create a batch script that sets up x86 environment and builds.
                # The vcvarsall banner and the inner configure, build and
                # install go to log files, shown only on failure.  vcvarsall
                # has a file of its own: a process it leaves running keeps the
                # handle it inherited open, so the next step could not append.
                file(TO_NATIVE_PATH "${RPI_HOST_BUILD_DIR}/build-x86.log" RPI_HOST_BUILD_LOG)
                file(TO_NATIVE_PATH "${RPI_HOST_BUILD_DIR}/vcvarsall-x86.log" RPI_HOST_VCVARS_LOG)
                set(BUILD_SCRIPT_CONTENT "@echo off
set VBAM_RPI_HOST_LOG=\"${RPI_HOST_BUILD_LOG}\"
set VBAM_RPI_VCVARS_LOG=\"${RPI_HOST_VCVARS_LOG}\"
call \"${VCVARSALL_BAT}\" x86 > %VBAM_RPI_VCVARS_LOG% 2>&1
type nul > %VBAM_RPI_HOST_LOG%
cd /d \"${RPI_HOST_BUILD_DIR}/build\"
cmake -G \"${RPI_HOST_GENERATOR}\" -DCMAKE_BUILD_TYPE=${RPI_HOST_BUILD_TYPE} -DCMAKE_INSTALL_PREFIX=\"${RPI_HOST_BUILD_DIR}/install\" \"${RPI_HOST_BUILD_DIR}\" >> %VBAM_RPI_HOST_LOG% 2>&1 || goto fail
cmake --build . --config ${RPI_HOST_BUILD_TYPE} >> %VBAM_RPI_HOST_LOG% 2>&1 || goto fail
cmake --install . --config ${RPI_HOST_BUILD_TYPE} >> %VBAM_RPI_HOST_LOG% 2>&1 || goto fail
exit /b 0
:fail
type %VBAM_RPI_VCVARS_LOG% %VBAM_RPI_HOST_LOG%
exit /b 1
")
                file(WRITE "${RPI_HOST_BUILD_DIR}/build-x86.bat" "${BUILD_SCRIPT_CONTENT}")

                # Use add_custom_command/target instead of ExternalProject for better control
                file(MAKE_DIRECTORY "${RPI_HOST_BUILD_DIR}/build")

                add_custom_command(
                    OUTPUT "${RPI_HOST_BUILD_DIR}/install/vbam-rpi-host.exe"
                    BYPRODUCTS "${RPI_HOST_BUILD_DIR}/install/vbam-rpi-test-plugin.rpi"
                    COMMAND cmd /c "${RPI_HOST_BUILD_DIR}/build-x86.bat"
                    DEPENDS
                        "${CMAKE_CURRENT_SOURCE_DIR}/host/rpi-host-main.cpp"
                        "${CMAKE_CURRENT_SOURCE_DIR}/SharedFilterBuffer.h"
                        "${CMAKE_CURRENT_SOURCE_DIR}/test/rpi-test-plugin.cpp"
                    WORKING_DIRECTORY "${RPI_HOST_BUILD_DIR}"
                    COMMENT "Building 32-bit RPI Host with MSVC x86 toolchain"
                    VERBATIM
                )

                add_custom_target(vbam-rpi-host-build
                    DEPENDS "${RPI_HOST_BUILD_DIR}/install/vbam-rpi-host.exe"
                )

                set(RPI_HOST_EXE_OUTPUT "${RPI_HOST_BUILD_DIR}/install/vbam-rpi-host.exe")
            else()
                message(WARNING "Could not find vcvarsall.bat - cannot automatically build 32-bit RPI Host")
                message(WARNING "Please build vbam-rpi-host.exe manually with 32-bit toolchain")
            endif()
        endif()

        # Set the path to the built host exe (will be available after build)
        if(TARGET vbam-rpi-host-build)
            set(RPI_HOST_EXE_PATH "${RPI_HOST_EXE_OUTPUT}")
            set(RPI_HOST_AUTO_BUILD TRUE)

            # Make the proxy library depend on the host build
            add_dependencies(vbam-rpi-proxy vbam-rpi-host-build)
        endif()
    endif()

    # Configure the proxy based on whether we have a host exe
    if(RPI_HOST_EXE_PATH)
        if(RPI_HOST_AUTO_BUILD)
            message(VERBOSE "RPI Host will be built automatically: ${RPI_HOST_EXE_PATH}")
        else()
            message(STATUS "RPI Host exe found: ${RPI_HOST_EXE_PATH}")
        endif()

        set(VBAM_HAS_RPI_PROXY TRUE PARENT_SCOPE)
        # Export RPI_HOST_EXE_PATH to parent scope for resource dependency tracking
        set(RPI_HOST_EXE_PATH "${RPI_HOST_EXE_PATH}" PARENT_SCOPE)

        # Generate the resource include path header in the build tree; the
        # parent (src/wx) adds this directory to wxvbam.rc's include path.
        file(TO_NATIVE_PATH "${RPI_HOST_EXE_PATH}" RPI_HOST_EXE_NATIVE_PATH)
        string(REPLACE "\\" "/" RPI_HOST_EXE_RC_PATH "${RPI_HOST_EXE_NATIVE_PATH}")

        configure_file(
            ${CMAKE_CURRENT_SOURCE_DIR}/rpi-host-path.h.in
            ${CMAKE_CURRENT_BINARY_DIR}/rpi-host-path.h
            @ONLY
        )
        set(RPI_HOST_PATH_H_DIR "${CMAKE_CURRENT_BINARY_DIR}" PARENT_SCOPE)

        # Launch the 32-bit host from a 64-bit process, complete a command
        # round trip over its shared memory, and -- when the host was built
        # here, so its test plugin was too -- load that plugin and run pixels
        # through it. Proves the host builds, starts (under x86 emulation on
        # arm64), signals ready, answers, and that a plugin's output makes it
        # back across the boundary. Only where the binary can run here.
        if(BUILD_TESTING AND (NOT CMAKE_CROSSCOMPILING OR CMAKE_CROSSCOMPILING_EMULATOR))
            set(_rpi_proxy_test_args "${RPI_HOST_EXE_PATH}")
            if(RPI_HOST_AUTO_BUILD)
                list(APPEND _rpi_proxy_test_args "${RPI_HOST_BUILD_DIR}/install/vbam-rpi-test-plugin.rpi")
            endif()
            add_executable(rpi_proxy_test test/rpi_proxy_test.cpp)
            target_link_libraries(rpi_proxy_test PRIVATE vbam-rpi-proxy)
            target_compile_definitions(rpi_proxy_test PRIVATE ${wxWidgets_DEFINITIONS})
            if(TARGET vbam-rpi-host-build)
                add_dependencies(rpi_proxy_test vbam-rpi-host-build)
            endif()
            set(_rpi_proxy_test rpi_proxy_test)
            if(MINGW AND MINGW_TEST_WRAPPER)
                set(_rpi_proxy_test "${MINGW_TEST_WRAPPER}" $<TARGET_FILE:rpi_proxy_test>)
            endif()
            add_test(NAME rpi.proxy.host COMMAND ${_rpi_proxy_test} ${_rpi_proxy_test_args})
            set_tests_properties(rpi.proxy.host PROPERTIES TIMEOUT 60)
        endif()
    else()
        message(STATUS "RPI Host exe not found - 32-bit plugin support disabled")
        message(STATUS "To enable: build vbam-rpi-host.exe with 32-bit toolchain")
        message(STATUS "and set RPI_HOST_EXE_PATH or place in win32-deps/rpi-host/")
        set(VBAM_HAS_RPI_PROXY FALSE PARENT_SCOPE)
        # Define NO_RPI_PROXY so the resource compiler skips the RPI proxy section
        add_compile_definitions(NO_RPI_PROXY)
    endif()
else()
    # 32-bit builds don't use the proxy, they load plugins directly
    set(VBAM_HAS_RPI_PROXY FALSE PARENT_SCOPE)
endif()

# The host executable is built when we're in a 32-bit build
# It will be embedded as a resource in 64-bit builds
if(X86 AND NOT X86_64)
    add_subdirectory(host)
endif()
