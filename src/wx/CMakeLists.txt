if(NOT TRANSLATIONS_ONLY AND NOT ENABLE_WX)
    return()
endif()

add_compile_definitions(${VBAM_FRONTEND_DEFINITIONS})

# Do not use this file directly.  Always use the top level CMakeLists.txt file
include(VbamFunctions)

set(VBAM_WX_COMMON
    audio/audio.cpp
    audio/audio.h
    audio/internal/aaudio.cpp
    audio/internal/aaudio.h
    audio/internal/coreaudio.cpp
    audio/internal/macos-io-cycle.cpp
    audio/internal/macos-io-cycle.h
    audio/internal/sdl.cpp
    audio/internal/sdl.h
    audio/internal/soundmanager.cpp
    audio/internal/soundmanager.h
    background-input.cpp
    background-input.h
    cmdevents.cpp
    dialogs/accel-config.cpp
    dialogs/accel-config.h
    dialogs/base-dialog.cpp
    dialogs/base-dialog.h
    dialogs/directories-config.cpp
    dialogs/directories-config.h
    dialogs/display-config.cpp
    dialogs/display-config.h
    dialogs/game-boy-config.cpp
    dialogs/game-boy-config.h
    dialogs/game-maker.cpp
    dialogs/game-maker.h
    dialogs/gb-rom-info.cpp
    dialogs/gb-rom-info.h
    dialogs/joypad-config.cpp
    dialogs/joypad-config.h
    dialogs/sound-config.cpp
    dialogs/sound-config.h
    dialogs/speedup-config.cpp
    dialogs/speedup-config.h
    drawing.h
    extra-translations.cpp
    gfxviewers.cpp
    guiinit.cpp
    hdr.cpp
    hdr.h
    ioregs.h
    language-compat.cpp
    language-compat.h
    opts.cpp
    opts.h
    panel.cpp
    rpi.h
    sys.cpp
    viewers.cpp
    viewsupt.cpp
    viewsupt.h
    wayland.cpp
    wayland.h
    wxhead.h
    wxlogdebug.h
    wxvbam.cpp
    wxvbam.h
    x11keymap.h
    xrc/visualboyadvance-m.xpm
    # Generated files.
    ${VBAM_GENERATED_DIR}/wx/builtin-xrc.h
    ${VBAM_GENERATED_DIR}/wx/builtin-over.h
    ${VBAM_GENERATED_DIR}/wx/cmdhandlers.h
    ${VBAM_GENERATED_DIR}/wx/cmd-evtable.h
    ${VBAM_GENERATED_DIR}/wx/gb-builtin-over.h
)

find_program(XGETTEXT xgettext)
find_program(MSGINIT  msginit)

if(CMAKE_HOST_WIN32 AND (NOT XGETTEXT OR NOT MSGINIT))
    # Install gettext tools from nuget.

    # First fetch the nuget binary.
    #
    # Removed again if the download fails: file(DOWNLOAD) leaves a truncated
    # file behind, and the guard above would then take it for a good one on
    # every later configure and never fetch it again.
    if(NOT EXISTS ${CMAKE_BINARY_DIR}/nuget.exe)
        file(DOWNLOAD "https://dist.nuget.org/win-x86-commandline/latest/nuget.exe"
            ${CMAKE_BINARY_DIR}/nuget.exe
            STATUS nuget_download
        )

        list(GET nuget_download 0 nuget_download_code)

        if(NOT nuget_download_code EQUAL 0)
            list(GET nuget_download 1 nuget_download_message)
            file(REMOVE ${CMAKE_BINARY_DIR}/nuget.exe)
            message(FATAL_ERROR "downloading nuget.exe failed: ${nuget_download_message}")
        endif()
    endif()

    # Both calls name it by full path. execute_process() resolves a command
    # against PATH and not against WORKING_DIRECTORY, so a bare "nuget.exe"
    # never finds the one just downloaded here -- it finds only a nuget that
    # happens to be installed on the machine, which is why this worked on the
    # nightly builder and failed anywhere else with "Could NOT find Gettext"
    # twenty lines further down.

    # Add nuget package source. Left unchecked on purpose: every configure
    # after the first fails it with "the source specified has already been
    # added to the list of available package sources", which is not a problem.
    execute_process(
        COMMAND ${CMAKE_BINARY_DIR}/nuget.exe sources add
                -Name "NuGet official package source"
                -Source "https://api.nuget.org/v3/index.json"
        OUTPUT_QUIET
        ERROR_QUIET
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    )

    # Install the Gettext.Tools package.
    #
    # Checked, because the glob below finds nothing when this fails and the
    # only symptom left is find_package(Gettext REQUIRED) failing for what
    # looks like an unrelated reason.
    execute_process(
        COMMAND ${CMAKE_BINARY_DIR}/nuget.exe install Gettext.Tools
                -OutputDirectory ${CMAKE_BINARY_DIR}/nuget
        RESULT_VARIABLE nuget_result
        OUTPUT_VARIABLE nuget_output
        ERROR_VARIABLE  nuget_output
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    )

    if(NOT nuget_result EQUAL 0)
        message(FATAL_ERROR
            "installing the Gettext.Tools nuget package failed (${nuget_result}):
${nuget_output}")
    endif()

    # Find the path to the binaries in the package and add them to find path.
    file(GLOB pkg ${CMAKE_BINARY_DIR}/nuget/Gettext.Tools*)

    list(APPEND CMAKE_PROGRAM_PATH ${pkg}/tools/bin)
endif()

unset(XGETTEXT)
unset(MSGINIT)

find_package(Gettext REQUIRED)
find_program(XGETTEXT xgettext)
find_program(MSGINIT  msginit)

if(NOT XGETTEXT OR NOT MSGINIT)
    message(SEND_ERROR "Cannot find gettext xgettext:'${XGETTEXT}' msginit:'${MSGINIT}'")
endif()

# Make the translations.zip
add_custom_command(
    OUTPUT ${CMAKE_BINARY_DIR}/translations.zip
    COMMAND ${CMAKE_COMMAND} -D "ZIP_PROGRAM=${ZIP_PROGRAM}" -D "SRC_DIR=${CMAKE_SOURCE_DIR}" -P ${CMAKE_CURRENT_SOURCE_DIR}/make-translations-zip.cmake
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    DEPENDS translations make-translations-zip.cmake ${ZIP_PROGRAM_TARGET}
)
add_custom_target(
    translations-zip
    ALL
    SOURCES ${CMAKE_BINARY_DIR}/translations.zip
)

if(TRANSLATIONS_ONLY)
    # Nothing more to do if we are only building the translations.zip file.
    return()
endif()

# wxWidgets configuration.
set(wxWidgets_USE_UNICODE ON)
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(wxWidgets_USE_DEBUG ON) # noop if wx is compiled with --disable-debug, like in Mac Homebrew atm
endif()
if(ENABLE_STATIC)
    set(wxWidgets_USE_STATIC ON)
endif()

unset(wx_find_extra)
if(CMAKE_TOOLCHAIN_FILE MATCHES "vcpkg")
    set(wx_find_extra NO_DEFAULT_PATH)
    set(wxWidgets_DIR "${VCPKG_ROOT}/installed/${VCPKG_TARGET_TRIPLET}/share/wxwidgets")
    # vcpkg's nanosvg port installs NanoSVGConfig.cmake, so the CMake package
    # name is NanoSVG even though the port (and VCPKG_DEPS entry) is lowercase.
    if(NOT LINUX)
        find_package(NanoSVG)

        # Built against whichever NDK the package server used, which is not
        # necessarily the one here; see vbam_drop_missing_link_items().
        vbam_drop_missing_link_items(NanoSVG::nanosvg NanoSVG::nanosvgrast)
    endif()

    # The Android branch below drives wx-config directly instead of going
    # through FindwxWidgets (see the comment there). The vcpkg wxwidgets port
    # installs it under tools/, so a vcpkg build needs nothing passed in: the
    # installed prefix supplies wx and, through find_package(Qt6), the Qt it is
    # built on.
    if(ANDROID AND NOT wxWidgets_CONFIG_EXECUTABLE)
        set(wx_vcpkg_tools "${VCPKG_ROOT}/installed/${VCPKG_TARGET_TRIPLET}/tools/wxwidgets")
        set(wx_vcpkg_config "${wx_vcpkg_tools}/wx-config")

        if(CMAKE_BUILD_TYPE STREQUAL "Debug" AND EXISTS "${wx_vcpkg_tools}/debug/wx-config")
            set(wx_vcpkg_config "${wx_vcpkg_tools}/debug/wx-config")
        endif()

        if(EXISTS "${wx_vcpkg_config}")
            set(wxWidgets_CONFIG_EXECUTABLE "${wx_vcpkg_config}" CACHE FILEPATH
                "path to wx-config script for the desired wxWidgets configuration")
            message(STATUS "Using the vcpkg wx-config: ${wxWidgets_CONFIG_EXECUTABLE}")
        endif()

        unset(wx_vcpkg_tools)
        unset(wx_vcpkg_config)
    endif()
endif()

if(APPLE)
    find_library(MAC_SYSTEM System)
    find_library(COREAUDIO CoreAudio)
    find_library(COREFOUNDATION CoreFoundation)
    find_library(QUARTZCORE QuartzCore)
    find_library(AUDIOTOOLBOX AudioToolbox)
    find_library(METAL Metal)
    find_library(METALKIT MetalKit)
    find_library(IOSURFACE IOSurface)
    find_library(IOKIT IOKit)
endif()

# Vulkan::Vulkan imported target (set by find_package in Options.cmake) covers
# both SDK-path (VULKAN_SDK) and vcpkg (vulkan-headers + vulkan-loader) installs.

set(ENABLE_OPENGL TRUE)
# `stc` (wxStyledTextCtrl, the Scintilla wrapper) is requested as an
# optional component for the Lua editor's syntax highlighting. It's
# part of every standard wxWidgets install but some minimal builds
# omit it; the editor falls back to a plain wxTextCtrl in that case
# (see src/wx/lua/lua_editor.cpp).
if(ANDROID)
    # The wxQt Android build's wx-config emits Qt5-style `-lQt5Core ...` link
    # flags even though this is a Qt6 build whose libraries are ABI-suffixed
    # (e.g. libQt6Core_armeabi-v7a.so). CMake's FindwxWidgets validates every
    # `-l` entry with find_library() and declares wx "not found" when those
    # bogus Qt5 names fail to resolve. Qt is linked instead through
    # find_package(Qt6) and the Qt6:: imported targets further below, so we
    # query wx-config directly here and drop the redundant Qt5 flags.
    #
    # The wx 'gl' component is intentionally omitted: the desktop GL canvas
    # isn't used on Android (Vulkan/software renderers cover it) and its .a is
    # not shipped -- requesting it would put a nonexistent lib on the link line.
    if(NOT wxWidgets_CONFIG_EXECUTABLE)
        message(FATAL_ERROR
            "No wx-config for the Android wxQt build. A vcpkg build takes it from "
            "the installed prefix (tools/wxwidgets/wx-config) once the wxwidgets "
            "port is built for ${VCPKG_TARGET_TRIPLET}; otherwise pass "
            "-DwxWidgets_CONFIG_EXECUTABLE=<prefix>/bin/wx-config.")
    endif()

    execute_process(
        COMMAND sh "${wxWidgets_CONFIG_EXECUTABLE}" --version
        OUTPUT_VARIABLE wxWidgets_VERSION OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE _wx_rc)
    if(NOT _wx_rc EQUAL 0)
        message(FATAL_ERROR "Failed to run ${wxWidgets_CONFIG_EXECUTABLE} --version")
    endif()

    # Parse --cxxflags into include dirs, compile definitions and other flags.
    execute_process(
        COMMAND sh "${wxWidgets_CONFIG_EXECUTABLE}" --cxxflags
        OUTPUT_VARIABLE _wx_cxxflags OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE _wx_rc)
    if(NOT _wx_rc EQUAL 0)
        message(FATAL_ERROR "Failed to run ${wxWidgets_CONFIG_EXECUTABLE} --cxxflags")
    endif()
    separate_arguments(_wx_cxxflags_list NATIVE_COMMAND "${_wx_cxxflags}")
    unset(wxWidgets_INCLUDE_DIRS)
    unset(wxWidgets_DEFINITIONS)
    unset(wxWidgets_CXX_FLAGS)
    foreach(_arg IN LISTS _wx_cxxflags_list)
        if(_arg MATCHES "^-I(.*)$")
            list(APPEND wxWidgets_INCLUDE_DIRS "${CMAKE_MATCH_1}")
        elseif(_arg MATCHES "^-D(.*)$")
            list(APPEND wxWidgets_DEFINITIONS "${CMAKE_MATCH_1}")
        else()
            list(APPEND wxWidgets_CXX_FLAGS "${_arg}")
        endif()
    endforeach()

    # Prefer building with the optional stc (wxStyledTextCtrl) component; fall
    # back to the base set if this wx build doesn't ship it.
    set(_wx_components "xrc,xml,html,adv,net,core,base,stc")
    execute_process(
        COMMAND sh "${wxWidgets_CONFIG_EXECUTABLE}" --libs ${_wx_components}
        OUTPUT_VARIABLE _wx_libs OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE _wx_rc ERROR_QUIET)
    if(_wx_rc EQUAL 0)
        set(VBAM_HAVE_WXSTC TRUE)
    else()
        set(VBAM_HAVE_WXSTC FALSE)
        set(_wx_components "xrc,xml,html,adv,net,core,base")
        execute_process(
            COMMAND sh "${wxWidgets_CONFIG_EXECUTABLE}" --libs ${_wx_components}
            OUTPUT_VARIABLE _wx_libs OUTPUT_STRIP_TRAILING_WHITESPACE
            RESULT_VARIABLE _wx_rc)
        if(NOT _wx_rc EQUAL 0)
            message(FATAL_ERROR "Failed to run ${wxWidgets_CONFIG_EXECUTABLE} --libs ${_wx_components}")
        endif()
    endif()

    # Drop the bogus `-lQt5*` entries; Qt6 is linked via imported targets below.
    #
    # Some wx builds also emit a bare `-` in ldlibs_core (a dependency whose
    # own --libs query came back empty leaves the dash of its flag behind; the
    # armeabi-v7a wxwidgets vcpkg port does this). clang reads a lone `-` as
    # "read from stdin" and dies with "-E or -x required when input is from
    # standard input", which breaks every try_compile() that inherits
    # CMAKE_REQUIRED_LIBRARIES -- including the check_cxx_source_compiles() in
    # Qt's FindGLESv2, making find_package(Qt6 COMPONENTS Gui) fail. Drop any
    # token that is not a usable link item.
    #
    # wx-config also bakes in the absolute path of the NDK sysroot libc.so it
    # was configured against, which is a per-API-level stub directory (the
    # vcpkg wxwidgets ports here recorded .../<triple>/28/libc.so). Linking
    # that stub while targeting a newer ANDROID_PLATFORM hides everything
    # bionic added since: on armeabi-v7a the API 28 stub has no
    # __tls_get_addr, so any dynamic-TLS reference -- e.g. the thread_local
    # singleton in src/components/filters_scalefx/scalefx_manager.cpp -- fails
    # to link. The clang driver already links libc from the correct
    # per-API-level directory, so drop the pinned copy.
    #
    # Finally, some ports record an absolute library path that does not exist:
    # the riscv64-android wxwidgets port writes nanosvg into ldlibs_core with a
    # stray `l` glued to the file name, `${prefix}/lib/llibnanosvg.a` for
    # `${prefix}/lib/libnanosvg.a`, left over from wx prefixing `-l` to an
    # already absolute path. CMake treats an absolute link item as a file
    # dependency, so ninja aborts with "missing and no known rule to make it"
    # in every try_compile() that inherits CMAKE_REQUIRED_LIBRARIES -- again
    # taking out FindGLESv2 and with it find_package(Qt6 COMPONENTS Gui).
    # Repair the name when the de-`l`-ed path is a real library, otherwise drop
    # the item with a warning instead of poisoning every link line.
    separate_arguments(_wx_libs_list NATIVE_COMMAND "${_wx_libs}")
    unset(wxWidgets_LIBRARIES)
    foreach(_arg IN LISTS _wx_libs_list)
        if(_arg MATCHES "^-lQt[0-9]")
            continue()
        endif()
        # A raw CMake target name, `-lNanoSVG::nanosvg`: wx's wx_get_dependencies
        # writes the target itself when an imported dependency has no
        # IMPORTED_LOCATION. It is not a link item at all -- CMake fails the
        # target_link_libraries() in every try_compile() that inherits
        # CMAKE_REQUIRED_LIBRARIES with "the target was not found". The real
        # imported targets are added after the loop.
        if(_arg MATCHES "^-l[A-Za-z0-9_+.-]+::[A-Za-z0-9_+.-]+$")
            continue()
        endif()
        if(_arg MATCHES "/sysroot/usr/lib/[^/]+/[0-9]+/libc\\.so$")
            continue()
        endif()
        string(STRIP "${_arg}" _arg_stripped)
        if(_arg_stripped STREQUAL "" OR _arg_stripped STREQUAL "-")
            continue()
        endif()
        if(_arg MATCHES "^/.*\\.(a|so)$" AND NOT EXISTS "${_arg}")
            get_filename_component(_wx_lib_dir  "${_arg}" DIRECTORY)
            get_filename_component(_wx_lib_name "${_arg}" NAME)
            set(_wx_lib_fixed "")
            if(_wx_lib_name MATCHES "^l(lib.+)$")
                set(_wx_lib_fixed "${_wx_lib_dir}/${CMAKE_MATCH_1}")
            endif()
            if(_wx_lib_fixed AND EXISTS "${_wx_lib_fixed}")
                message(STATUS "wx-config: repairing link item ${_arg} -> ${_wx_lib_fixed}")
                set(_arg "${_wx_lib_fixed}")
            else()
                message(WARNING "wx-config: dropping nonexistent link item ${_arg}")
                continue()
            endif()
        endif()
        list(APPEND wxWidgets_LIBRARIES "${_arg}")
    endforeach()
    unset(_arg_stripped)
    unset(_wx_lib_dir)
    unset(_wx_lib_name)
    unset(_wx_lib_fixed)

    # wx links nanosvg for its SVG art support. Its wx-config cannot name the
    # libraries (see the target-name case above), and the vcpkg wxwidgets port
    # strips those entries precisely because they break downstream links --
    # relying instead on its FindwxWidgets wrapper to re-add the imported
    # targets, which this path does not go through. So add them here.
    foreach(_nanosvg_target NanoSVG::nanosvg NanoSVG::nanosvgrast)
        if(TARGET ${_nanosvg_target})
            list(APPEND wxWidgets_LIBRARIES ${_nanosvg_target})
        endif()
    endforeach()
    unset(_nanosvg_target)

    set(wxWidgets_FOUND TRUE)
    set(ENABLE_OPENGL FALSE)
elseif(RETRO68)
    # wxRetro68: classic Mac OS, wxUniversal on QuickDraw. Use the sysroot's
    # wx-config, never one found on the host PATH, and ask only for what the
    # port builds: no net (wxUSE_SOCKETS=0), gl or stc.
    find_program(wxWidgets_CONFIG_EXECUTABLE wx-config
        PATHS "${CMAKE_SYSTEM_PREFIX_PATH}/bin"
        NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)

    if(NOT wxWidgets_CONFIG_EXECUTABLE)
        message(FATAL_ERROR "No wx-config in ${CMAKE_SYSTEM_PREFIX_PATH}/bin; build and install wxWidgets for Retro68 first")
    endif()

    find_package(wxWidgets COMPONENTS xrc xml html adv core base REQUIRED)
    set(VBAM_HAVE_WXSTC FALSE)
    set(ENABLE_OPENGL FALSE)
else()
    find_package(wxWidgets COMPONENTS xrc xml html adv net core base gl stc ${wx_find_extra})
    set(VBAM_HAVE_WXSTC ${wxWidgets_FOUND})

    if(NOT wxWidgets_FOUND)
        find_package(wxWidgets COMPONENTS xrc xml html adv net core base gl ${wx_find_extra})
    endif()
    if(NOT wxWidgets_FOUND)
        find_package(wxWidgets COMPONENTS xrc xml html adv net core base ${wx_find_extra} REQUIRED)
        set(ENABLE_OPENGL FALSE)
    endif()
endif()

# ENABLE_OPENGL so far says whether wx has its OpenGL canvas (the `gl`
# component). The OpenGL renderer also needs desktop OpenGL from the OpenGL
# check in cmake/Dependencies.cmake.
set(VBAM_WX_GL_CANVAS ${ENABLE_OPENGL})
if(NOT VBAM_OPENGL_FOUND)
    set(ENABLE_OPENGL FALSE)
endif()

# The OpenGL ES 2 renderer (ENABLE_GLES, cmake/Options.cmake): on Android it
# draws through Qt, elsewhere (GTK) it makes its own EGL display, context and
# surface (gles-panel.cpp), on an X11 child window or a Wayland subsurface, so
# it needs OpenGL ES 2 and EGL but not wx's OpenGL canvas, and on Wayland
# libwayland-egl.
set(VBAM_WX_GLES OFF)
if(ENABLE_GLES)
    if(ANDROID)
        set(VBAM_WX_GLES ON)
    elseif(VBAM_GLES2_FOUND AND VBAM_EGL_FOUND)
        set(VBAM_WX_GLES ON)
    else()
        message(STATUS "OpenGL ES 2 renderer: off, it needs OpenGL ES 2 and EGL")
    endif()
endif()

# wx-config for a wxQt build echoes Qt's INTERFACE_COMPILE_DEFINITIONS
# verbatim, unevaluated generator expressions included (Qt6::Test contributes a
# QT_TESTCASE_BUILDDIR one). They mean nothing outside Qt's own test targets,
# and the literal '$' breaks the build.ninja that try_compile() generates, so
# drop any flag carrying one.
foreach(_wx_flag_var wxWidgets_DEFINITIONS wxWidgets_DEFINITIONS_DEBUG wxWidgets_CXX_FLAGS)
    if(${_wx_flag_var})
        list(FILTER ${_wx_flag_var} EXCLUDE REGEX "\\$<")
    endif()
endforeach()
unset(_wx_flag_var)

# Fixup wxWidgets paths for vcpkg debug builds.
if(CMAKE_BUILD_TYPE STREQUAL "Debug" AND CMAKE_TOOLCHAIN_FILE MATCHES "vcpkg")
    set(wxWidgets_ROOT_DIR "${wxWidgets_ROOT_DIR}/debug" CACHE INTERNAL "wxWidgets root directory" FORCE)
    string(REGEX REPLACE "/lib$" "/debug/lib" wxWidgets_LIB_DIR "${wxWidgets_LIB_DIR}")
    set(wxWidgets_LIB_DIR "${wxWidgets_LIB_DIR}" CACHE INTERNAL "wxWidgets library directory" FORCE)
endif()

if(CMAKE_TOOLCHAIN_FILE MATCHES "vcpkg")
    string(REGEX REPLACE "([0-9]+\.[0-9]+).*" "\\1" wx_version_major_minor "${wxWidgets_VERSION}")
    set(wxWidgets_INCLUDE_DIRS "${VCPKG_ROOT}/installed/${VCPKG_TARGET_TRIPLET}/include/wx-${wx_version_major_minor}" CACHE INTERNAL "wxWidgets include directories" FORCE)
endif()

# vcpkg's wxWidgets imported targets carry the whole static link chain in
# INTERFACE_LINK_LIBRARIES, and alongside vcpkg's own config-wrapped archives
# they name some libraries by absolute host path. Most are host-coupled system
# libraries -- libGL, libX11, libwayland-*, libxkbcommon, libc -- which have to
# come from the host and must be left alone.
#
# But wx also records host copies of libraries vcpkg itself built, and by
# versioned soname (/usr/lib64/libtiff.so.6.2.0) when the machine wx was built
# on had no development symlink for the linker to prefer. Those drag a host
# shared library into an otherwise static build, and a distro upgrade of one
# leaves the path dangling -- which breaks every try_compile() inheriting
# CMAKE_REQUIRED_LIBRARIES below, including the check_cxx_symbol_exists()
# probes for __WXGTK3__ and friends, whose failure then surfaces as the
# unrelated-looking "Could not find gtk".
#
# So for any host path naming a library vcpkg also has a static archive for,
# drop the host copy and make sure vcpkg's archive is linked in its place.
# Whether vcpkg provides the library is the whole test: the ones it does not
# are untouched, which is what keeps the genuinely-system ones working.
if(CMAKE_TOOLCHAIN_FILE MATCHES "vcpkg")
    if(VCPKG_INSTALLED_DIR)
        set(_wx_vcpkg_prefix "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}")
    else()
        set(_wx_vcpkg_prefix "${VCPKG_ROOT}/installed/${VCPKG_TARGET_TRIPLET}")
    endif()

    get_property(_wx_imported_targets DIRECTORY PROPERTY IMPORTED_TARGETS)

    foreach(_wx_target IN LISTS _wx_imported_targets)
        if(NOT _wx_target MATCHES "^wx::")
            continue()
        endif()

        get_target_property(_wx_ill ${_wx_target} INTERFACE_LINK_LIBRARIES)
        if(NOT _wx_ill)
            continue()
        endif()

        unset(_wx_ill_kept)
        unset(_wx_replaced_libs)

        foreach(_wx_lib IN LISTS _wx_ill)
            # Only bare absolute paths outside the vcpkg prefix. vcpkg's own
            # entries are generator expressions, so they start with '$' and are
            # skipped here, as are plain link flags and target names.
            string(FIND "${_wx_lib}" "${_wx_vcpkg_prefix}/" _wx_in_vcpkg)

            if(_wx_lib MATCHES "^/" AND NOT _wx_in_vcpkg EQUAL 0)
                get_filename_component(_wx_lib_name "${_wx_lib}" NAME)

                # lib<name> up to the first dot, so libtiff.so.6.2.0,
                # libpng16.so.16 and libfoo.6.dylib all yield <name>.
                if(_wx_lib_name MATCHES "^lib([^.]+)\\.")
                    set(_wx_lib_stem "${CMAKE_MATCH_1}")

                    if(EXISTS "${_wx_vcpkg_prefix}/lib/lib${_wx_lib_stem}.a")
                        message(STATUS
                            "wx: dropping host ${_wx_lib} from ${_wx_target}, "
                            "vcpkg provides lib${_wx_lib_stem}.a")
                        list(APPEND _wx_replaced_libs "${_wx_lib_stem}")
                        continue()
                    endif()
                endif()
            endif()

            list(APPEND _wx_ill_kept "${_wx_lib}")
        endforeach()

        # Only a redundancy removal when the target already references vcpkg's
        # archive, which is the normal case since the port records its own
        # dependencies. Append it when it does not, so dropping the host copy
        # can never lose the library.
        foreach(_wx_lib_stem IN LISTS _wx_replaced_libs)
            string(FIND "${_wx_ill_kept}" "/lib${_wx_lib_stem}.a" _wx_have_release)
            string(FIND "${_wx_ill_kept}" "/lib${_wx_lib_stem}d.a" _wx_have_debug)

            if(_wx_have_release EQUAL -1 AND _wx_have_debug EQUAL -1)
                message(STATUS
                    "wx: adding ${_wx_vcpkg_prefix}/lib/lib${_wx_lib_stem}.a to ${_wx_target}")
                list(APPEND _wx_ill_kept "${_wx_vcpkg_prefix}/lib/lib${_wx_lib_stem}.a")
            endif()
        endforeach()

        set_property(TARGET ${_wx_target}
                     PROPERTY INTERFACE_LINK_LIBRARIES "${_wx_ill_kept}")
    endforeach()

    unset(_wx_vcpkg_prefix)
    unset(_wx_imported_targets)
    unset(_wx_ill)
    unset(_wx_ill_kept)
    unset(_wx_in_vcpkg)
    unset(_wx_lib_name)
    unset(_wx_lib_stem)
    unset(_wx_replaced_libs)
    unset(_wx_have_release)
    unset(_wx_have_debug)
endif()

# Workaround for wx trying to link dynamic lzma on MSYS2.
# Also extract -L flags into link_directories() to avoid Windows path
# colon mangling when arguments are passed on the command line (test
# targets don't use response files).
if(ENABLE_STATIC AND MSYS2)
    unset(cleaned_up_wx_libs)
    foreach(lib ${wxWidgets_LIBRARIES})
        if(lib MATCHES "lzma")
            set(lib "liblzma.a")
        elseif(lib MATCHES "^-L(.+)")
            link_directories("${CMAKE_MATCH_1}")
            continue()
        endif()

        list(APPEND cleaned_up_wx_libs "${lib}")
    endforeach()

    set(wxWidgets_LIBRARIES "${cleaned_up_wx_libs}")
endif()

list(APPEND CMAKE_REQUIRED_LIBRARIES ${wxWidgets_LIBRARIES})
list(APPEND CMAKE_REQUIRED_INCLUDES ${wxWidgets_INCLUDE_DIRS})
list(APPEND CMAKE_REQUIRED_FLAGS ${wxWidgets_CXX_FLAGS})
foreach(DEF ${wxWidgets_DEFINITIONS})
    list(APPEND CMAKE_REQUIRED_DEFINITIONS "-D${DEF}")
endforeach()

# Configure common settings for wx-based targets, like linking, include
# directories, compile options, and definitions.
function(configure_wx_target target)
    get_target_property(target_type ${target} TYPE)
    if(target_type STREQUAL "EXECUTABLE")
        set(target_is_executable TRUE)
    elseif(target_type STREQUAL "INTERFACE_LIBRARY")
        set(target_is_executable FALSE)
        set(target_is_interface_library TRUE)
    elseif(target_type STREQUAL "OBJECT_LIBRARY")
        set(target_is_executable FALSE)
        set(target_is_object_library TRUE)
    else()
        set(target_is_executable FALSE)
    endif()

    function(_add_link_libraries)
        if(${target_is_executable})
            target_link_libraries(${target} ${ARGN})
        elseif(${target_is_interface_library})
            target_link_libraries(${target} INTERFACE ${ARGN})
        else()
            # For object libraries and static/shared libraries, use PUBLIC
            target_link_libraries(${target} PUBLIC ${ARGN})
        endif()
    endfunction()

    function(_add_include_directories)
        if(${target_is_executable})
            target_include_directories(${target} PRIVATE ${ARGN})
        else()
            target_include_directories(${target} PUBLIC ${ARGN})
        endif()
    endfunction()

    function(_add_compile_options)
        if(${target_is_executable})
            target_compile_options(${target} PRIVATE ${ARGN})
        else()
            target_compile_options(${target} PUBLIC ${ARGN})
        endif()
    endfunction()

    function(_add_compile_definitions)
        if(${target_is_executable})
            target_compile_definitions(${target} PRIVATE ${ARGN})
        else()
            target_compile_definitions(${target} PUBLIC ${ARGN})
        endif()
    endfunction()

    # Core emulator.
    _add_link_libraries(vbam-core nonstd-lib ghc-filesystem)

    # wxWidgets.
    _add_link_libraries(${wxWidgets_LIBRARIES})
    # Prepend the wxWidgets include directories so that a wx/setup.h from an
    # unrelated dependency prefix (e.g. a vcpkg tree used for other
    # dependencies) cannot shadow the one matching ${wxWidgets_LIBRARIES}.
    if(${target_is_executable})
        target_include_directories(${target} BEFORE PRIVATE ${wxWidgets_INCLUDE_DIRS})
    else()
        target_include_directories(${target} BEFORE PUBLIC ${wxWidgets_INCLUDE_DIRS})
    endif()
    _add_compile_options(${wxWidgets_CXX_FLAGS})
    _add_compile_definitions(${wxWidgets_DEFINITIONS})
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        _add_compile_definitions(${wxWidgets_DEFINITIONS_DEBUG})
    endif()

    # Generic file dialogs
    if (ENABLE_GENERIC_FILE_DIALOGS)
        _add_compile_definitions(USE_GENERIC_FILE_DIALOGS)
    endif()

    # Force disable Wayland
    if(NO_WAYLAND)
        _add_compile_definitions(NO_WAYLAND)
    endif()

    # No Metal
    if(NOT CMAKE_Metal_COMPILER)
        _add_compile_definitions(NO_METAL)
    endif()

    # OpenAL.
    if(ENABLE_OPENAL)
        _add_compile_definitions(VBAM_ENABLE_OPENAL)
        if(OPENAL_STATIC)
            _add_compile_definitions(AL_LIBTYPE_STATIC)
        endif()

        if(CMAKE_BUILD_TYPE STREQUAL "Debug")
            find_library(FMT_LIBRARY NAMES fmtd fmt)
        else()
            find_library(FMT_LIBRARY fmt)
        endif()

        if(FMT_LIBRARY)
            list(APPEND OPENAL_LIBRARY ${FMT_LIBRARY})
        endif()

        if(WIN32)
            list(APPEND OPENAL_LIBRARY avrt)
        endif()

        _add_include_directories(${OPENAL_INCLUDE_DIR})
        _add_link_libraries(${OPENAL_LIBRARY})
    endif()

    # XAudio2.
    if(ENABLE_XAUDIO2)
        _add_compile_definitions(VBAM_ENABLE_XAUDIO2)
    endif()

    # FAudio.
    if(ENABLE_FAUDIO)
        _add_compile_definitions(VBAM_ENABLE_FAUDIO)

        if(APPLE AND NOT CMAKE_TOOLCHAIN_FILE MATCHES "vcpkg")
            _add_link_libraries(FAudio)
        else()
            if(ENABLE_STATIC)
                _add_link_libraries(FAudio::FAudio-static)
            else()
                _add_link_libraries(FAudio::FAudio)
            endif()
        endif()

        if(WIN32)
            _add_link_libraries(dxguid uuid winmm ole32 advapi32 user32 mfplat mfreadwrite mfuuid propsys)
        endif()
    endif()

    # AAudio (Android only). The driver TU and the kAAudio option value are both
    # compiled out when this is off; the sound dialog hides its radio button.
    if(ENABLE_AAUDIO)
        _add_compile_definitions(VBAM_ENABLE_AAUDIO)
    endif()

    # OpenGL ES 2 renderer (VBAM_WX_GLES above). Compiles out the GLES drawing
    # panel, its Qt widget (widgets/android-gl.cpp) or EGL panel
    # (gles-panel.cpp), and the kGLES render method. Off Android the panel calls
    # OpenGL ES 2 and EGL itself.
    if(VBAM_WX_GLES)
        _add_compile_definitions(VBAM_ENABLE_GLES)

        if(NOT ANDROID)
            _add_include_directories(${VBAM_GLES2_INCLUDE_DIRS})
            _add_link_libraries(${VBAM_GLES2_LIBRARIES})
        endif()
    endif()

    # Vukan.
    if(NOT ENABLE_VULKAN)
        _add_compile_definitions(NO_VULKAN)
    endif()

    # Direct3D.
    if(NOT ENABLE_DIRECT3D)
        _add_compile_definitions(NO_D3D)
    else()
        _add_link_libraries(d3d9)
    endif()

    if(NOT ENABLE_DIRECT3D12)
        _add_compile_definitions(NO_D3D12)
    else()
        _add_link_libraries(d3d12)
    endif()

    # D3D11 (software "Simple" HDR path). The device is loaded dynamically
    # (LoadLibrary d3d11.dll), like the D3D12 path, so no import library is
    # linked here.
    if(NOT ENABLE_DIRECT3D11)
        _add_compile_definitions(NO_D3D11)
    endif()

    # SDL.
    _add_link_libraries(${VBAM_SDL_LIBS})

    if(ENABLE_VULKAN)
        # DLSS NR display filter (the libdlssnr archive comes with the component).
        if(TARGET vbam-components-filters-dlssnr)
            _add_link_libraries(vbam-components-filters-dlssnr)
        endif()

        if(APPLE AND ENABLE_MOLTENVK)
            _add_link_libraries($<LINK_LIBRARY:WEAK_LIBRARY,${MOLTENVK}>)
        elseif(APPLE)
            _add_link_libraries(Vulkan::Vulkan)
        endif()
        # On Windows and Linux the Vulkan loader is resolved at run time
        # (wxDynamicLibrary + vkGetInstanceProcAddr; see panel.cpp), so the import
        # library is intentionally NOT linked -- the loader is never a load-time
        # dependency and is never bundled. Only the headers are needed, added via
        # target_include_directories below.
    endif()

    if(APPLE AND NOT NIX AND NOT CMAKE_TOOLCHAIN_FILE MATCHES "vcpkg")
        _add_link_libraries(sharpyuv)
    endif()

    # OpenGL.
    if(ENABLE_OPENGL)
        _add_link_libraries(${OPENGL_LIBRARIES})
    else()
        _add_compile_definitions(NO_OGL)
    endif()

    # Metal
    if(APPLE)
        _add_link_libraries(${MAC_SYSTEM})
        _add_link_libraries(${COREFOUNDATION})
        _add_link_libraries(${QUARTZCORE})
        _add_link_libraries(${COREAUDIO})
        _add_link_libraries(${AUDIOTOOLBOX})
        _add_link_libraries(${IOSURFACE})
        _add_link_libraries(${IOKIT})

        if(CMAKE_Metal_COMPILER)
            _add_link_libraries($<LINK_LIBRARY:WEAK_FRAMEWORK,${METAL}>)
            _add_link_libraries($<LINK_LIBRARY:WEAK_FRAMEWORK,${METALKIT}>)
        endif()
    endif()

endfunction()

# Handle errors from system headers on macOS.
if(APPLE)
    add_compile_options(
        $<$<COMPILE_LANGUAGE:OBJC,OBJCXX>:-Wno-missing-method-return-type>
        $<$<COMPILE_LANGUAGE:OBJC,OBJCXX>:-Wno-availability>
        $<$<COMPILE_LANGUAGE:OBJC,OBJCXX>:-Wno-unguarded-availability-new>
    )
endif()

# Sub-projects.
add_subdirectory(test)
add_subdirectory(config)

# RPI proxy for 32-bit plugin support from 64-bit builds (Windows only)
# Must be before widgets so VBAM_HAS_RPI_PROXY is set for widget library compilation
if(WIN32)
    add_subdirectory(rpi-proxy)
endif()

add_subdirectory(widgets)

# Add RPI proxy support compile definition to widgets library if proxy is available
# This enables the proxy functions in render-plugin.cpp
if(VBAM_HAS_RPI_PROXY)
    target_link_libraries(vbam-wx-widgets PUBLIC vbam-rpi-proxy)
    target_compile_definitions(vbam-wx-widgets PUBLIC VBAM_RPI_PROXY_SUPPORT)
endif()

set(VBAM_ICON visualboyadvance-m.icns)
set(VBAM_ICON_PATH ${CMAKE_CURRENT_SOURCE_DIR}/icons/${VBAM_ICON})

if(COMPILE_ONLY)
    add_library(visualboyadvance-m OBJECT)
elseif(ANDROID)
    # wxWidgets is the wxQt backend here; Qt-for-Android turns the "executable"
    # into a shared module (lib<name>_<abi>.so) loaded by the Qt Java activity,
    # and qt_add_executable wires up androiddeployqt to build the APK.
    # PrintSupport is needed because the wxQt build references QPrinter/QPrinterInfo.
    # OpenGLWidgets is only required by the GLES renderer (widgets/android-gl.cpp).
    set(_vbam_qt_components Core Gui Widgets PrintSupport)
    if(VBAM_WX_GLES)
        list(APPEND _vbam_qt_components OpenGLWidgets)
    endif()
    vbam_find_qt6(REQUIRED COMPONENTS ${_vbam_qt_components})
    unset(_vbam_qt_components)

    # Take the values of the QT_ANDROID_* path properties set below as they are,
    # rather than through the conversion Qt applies to keep Windows paths from
    # breaking the JSON of the deployment settings. The properties here are
    # plain POSIX paths with no generator expressions, so both behaviours agree;
    # opting in just settles the policy and silences the QTP0002 warning.
    # QT_KNOWN_POLICY_<policy> is how Qt says it knows a policy, so this stays
    # quiet on a Qt too old to have it.
    if(QT_KNOWN_POLICY_QTP0002)
        qt_policy(SET QTP0002 NEW)
    endif()

    qt_add_executable(visualboyadvance-m)
else()
    add_executable(
        visualboyadvance-m
        WIN32
        MACOSX_BUNDLE
    )
endif()

# The release archives are made POST_BUILD on this target, so the zip program
# has to be ready before it finishes.
if(ZIP_PROGRAM_TARGET)
    add_dependencies(visualboyadvance-m ${ZIP_PROGRAM_TARGET})
endif()

if(APPLE AND NOT COMPILE_ONLY)
    if(CMAKE_Metal_COMPILER)
        set(VBAM_SHADER default.metallib)

        set(ShaderBase_HEADERS
            AAPLShaderTypes.h
        )

        set(ShaderBase_SOURCES
            AAPLShaders.metal
        )

        add_metal_shader_library(default
            STANDARD macos-metal1.1
            ${ShaderBase_SOURCES}
            ${ShaderBase_HEADERS}
        )

        target_embed_metal_shader_libraries(visualboyadvance-m
            default
        )
    endif()
endif()

if(APPLE)
    set_source_files_properties(audio/internal/coreaudio.cpp PROPERTIES
        COMPILE_OPTIONS "-Wno-elaborated-enum-base;-Wno-availability")
endif()

if(ANDROID)
    # builtin-translations.cpp reads the compiled catalogs out of the copy of
    # translations.zip embedded in the binary; an APK has no share/locale.
    target_sources(visualboyadvance-m PRIVATE ${VBAM_WX_COMMON} android-compat.cpp
        android-iconv.cpp builtin-translations.cpp builtin-translations.h
        ${VBAM_GENERATED_DIR}/wx/builtin-translations-data.h)

    # bionic's iconv() cannot decode U+0000 from UTF-8: it consumes no input and
    # returns E2BIG, so wxMBConv_iconv::ToWChar()'s "retry while E2BIG" sizing
    # loop spins forever and the app never paints. Redirect the wxWidgets static
    # libraries' iconv calls to the NUL-safe wrappers in android-iconv.cpp.
    target_link_options(visualboyadvance-m PRIVATE
        -Wl,--wrap=iconv -Wl,--wrap=iconv_open -Wl,--wrap=iconv_close)

    if(VBAM_WX_GLES)
        target_sources(visualboyadvance-m PRIVATE widgets/android-gl.cpp)
    endif()
else()
    target_sources(visualboyadvance-m PRIVATE ${VBAM_WX_COMMON} ${VBAM_ICON_PATH})

    if(VBAM_WX_GLES)
        target_sources(visualboyadvance-m PRIVATE gles-panel.cpp)
    endif()
endif()

# On Android the target is a MODULE library and Qt's finalizer links it with the
# keyword signature, so keyword must be used consistently (CMake forbids mixing
# plain and keyword target_link_libraries on one target). Empty on desktop keeps
# the existing plain signature.
if(ANDROID)
    set(VBAM_WX_TLL_SCOPE PUBLIC)
else()
    set(VBAM_WX_TLL_SCOPE "")
endif()

if(ANDROID)
    # On Android qt_add_executable makes this a MODULE library, so
    # _add_link_libraries uses the keyword (PUBLIC) signature and Qt's finalizer
    # links with keywords too. Use the keyword signature here to match (CMake
    # forbids mixing plain and keyword target_link_libraries on one target).
    target_link_libraries(visualboyadvance-m PUBLIC
        Qt6::Core Qt6::Gui Qt6::Widgets Qt6::PrintSupport android)

    # QOpenGLWidgets is only pulled in by the GLES renderer.
    if(VBAM_WX_GLES)
        target_link_libraries(visualboyadvance-m PUBLIC Qt6::OpenGLWidgets)
    endif()

    # EGL is what OpenGL ES runs on here; Qt makes the GLES renderer's context
    # with it, and HAVE_EGL says the same as on Linux.
    if(VBAM_EGL_FOUND)
        target_include_directories(visualboyadvance-m PRIVATE ${VBAM_EGL_INCLUDE_DIRS})
        target_link_libraries(visualboyadvance-m PUBLIC ${VBAM_EGL_LIBRARIES})
        target_compile_definitions(visualboyadvance-m PRIVATE HAVE_EGL)
    endif()

    if(ENABLE_AAUDIO)
        target_link_libraries(visualboyadvance-m PUBLIC aaudio)
    endif()

    # androiddeployqt bundles the Java activity template and any extra shared
    # libraries the app dlopen()s. When SDL3 comes from the NDK sysroot (or any
    # prefix providing libSDL3.so) it must travel in the APK; a static SDL3 is
    # linked into our own module .so and VBAM_SDL3_ANDROID_LIB is left empty.
    set_target_properties(visualboyadvance-m PROPERTIES
        QT_ANDROID_PACKAGE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/android"
        QT_ANDROID_MIN_SDK_VERSION 28
        QT_ANDROID_TARGET_SDK_VERSION 34)

    if(VBAM_SDL3_ANDROID_LIB)
        set_property(TARGET visualboyadvance-m PROPERTY
            QT_ANDROID_EXTRA_LIBS "${VBAM_SDL3_ANDROID_LIB}")
    endif()

    # androiddeployqt leaves the package deep in the build tree, at
    # src/wx/android-build/visualboyadvance-m.apk (its own copy of gradle's
    # android-build-release-unsigned.apk). Put it at the top of the build
    # directory under a name that says which ABI it holds, using the same
    # ARCH_NAME the libretro core uses for its release archives.
    #
    # This hangs off the .apk file rather than off Qt's apk target: that target
    # is created by a deferred finalizer and so does not exist yet here, but the
    # file is a known OUTPUT in this directory, which is enough for the
    # dependency to resolve at generate time.
    set(vbam_apk_built "${CMAKE_CURRENT_BINARY_DIR}/android-build/visualboyadvance-m.apk")
    set(vbam_apk_named "${CMAKE_BINARY_DIR}/visualboyadvance-m-${ARCH_NAME}.apk")

    # Signing. What gradle leaves behind is signed by nobody, and Android
    # installs no such thing, so a package meant to be handed to someone has to
    # be signed before it is of any use. UPSTREAM_RELEASE is what says this
    # build is meant to be handed to someone; anything else is told what to run
    # and left alone, since a developer's key is not something to assume.
    if(NOT DEFINED ENV{HOME})
        set(vbam_home "$ENV{USERPROFILE}")
    else()
        set(vbam_home "$ENV{HOME}")
    endif()

    set(ANDROID_KEYSTORE "${vbam_home}/.codesign/android_debug.keystore"
        CACHE FILEPATH "Keystore the Android APK is signed with")
    set(ANDROID_KEY_ALIAS "androiddebugkey"
        CACHE STRING "Key in ANDROID_KEYSTORE the APK is signed with")
    set(ANDROID_KEYSTORE_PASS "android"
        CACHE STRING "Password for ANDROID_KEYSTORE and its key")

    # apksigner ships per build-tools release, so take the newest installed
    # rather than whichever the glob happens to list first. NATURAL so 37.0.0
    # sorts above 9.0.0.
    file(GLOB vbam_build_tools LIST_DIRECTORIES true "${ANDROID_SDK_ROOT}/build-tools/*")
    list(SORT vbam_build_tools COMPARE NATURAL ORDER DESCENDING)

    find_program(APKSIGNER
        NAMES apksigner apksigner.bat
        HINTS ${vbam_build_tools}
    )

    # apksigner runs a JVM of its own, and a recent one answers every
    # invocation with four lines about conscrypt reaching System::loadLibrary --
    # a restricted native access that a later release says it will refuse
    # outright. The flag the warning itself names is what turns it off.
    #
    # Not a flag every JDK knows, so ask this one: an option it does not
    # recognise is a JVM that refuses to start, which would turn every signing
    # into a failure. The wrapper reads -J options as JVM options only while
    # they come ahead of the subcommand, and `version` is the cheapest one to
    # put behind them.
    if(APKSIGNER AND NOT DEFINED APKSIGNER_JVM_OPTS)
        set(vbam_native_access -J-enable-native-access=ALL-UNNAMED)

        execute_process(
            COMMAND "${APKSIGNER}" ${vbam_native_access} version
            RESULT_VARIABLE vbam_native_access_status
            OUTPUT_QUIET
            ERROR_QUIET
        )

        if(NOT vbam_native_access_status EQUAL 0)
            set(vbam_native_access "")
        endif()

        set(APKSIGNER_JVM_OPTS "${vbam_native_access}" CACHE INTERNAL
            "JVM options apksigner is invoked with")
    endif()

    set(vbam_sign_apk FALSE)

    if(UPSTREAM_RELEASE)
        if(NOT APKSIGNER)
            message(WARNING
                "No apksigner in ${ANDROID_SDK_ROOT}/build-tools or on the PATH; "
                "the APK will be left unsigned.")
        elseif(NOT EXISTS "${ANDROID_KEYSTORE}")
            message(WARNING
                "No keystore at ${ANDROID_KEYSTORE}; the APK will be left "
                "unsigned. Point ANDROID_KEYSTORE at one, or make this one "
                "with: keytool -genkeypair -keystore ${ANDROID_KEYSTORE} "
                "-storetype PKCS12 -storepass ${ANDROID_KEYSTORE_PASS} "
                "-keypass ${ANDROID_KEYSTORE_PASS} "
                "-alias ${ANDROID_KEY_ALIAS} -keyalg RSA -keysize 4096 "
                "-validity 10950 -- the password has to be "
                "'${ANDROID_KEYSTORE_PASS}', which is what "
                "ANDROID_KEYSTORE_PASS says to sign with, or set that to "
                "whatever the keystore was made with instead.")
        else()
            set(vbam_sign_apk TRUE)
        endif()
    endif()

    if(vbam_sign_apk)
        # Signed straight to the destination rather than copied and then signed
        # in place: a signing that fails then leaves no package at all, instead
        # of an unsigned one carrying the name of a signed one.
        set(vbam_apk_commands
            COMMAND "${APKSIGNER}" ${APKSIGNER_JVM_OPTS} sign
                    --ks       "${ANDROID_KEYSTORE}"
                    --ks-pass  "pass:${ANDROID_KEYSTORE_PASS}"
                    --key-pass "pass:${ANDROID_KEYSTORE_PASS}"
                    --ks-key-alias "${ANDROID_KEY_ALIAS}"
                    # v4 is a detached signature in a .idsig beside the package,
                    # read by adb for incremental installs and by nothing else.
                    # Only the .apk is ever published, so the file left next to
                    # it would be one nothing goes on to use.
                    --v4-signing-enabled false
                    --out "${vbam_apk_named}"
                    "${vbam_apk_built}"
        )
        set(vbam_apk_comment "Signing APK to ${vbam_apk_named}")
    else()
        set(vbam_apk_commands
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                    "${vbam_apk_built}" "${vbam_apk_named}"
            COMMAND "${CMAKE_COMMAND}" -E echo
                    "  ${vbam_apk_named} is unsigned and Android will not install it."
            COMMAND "${CMAKE_COMMAND}" -E echo
                    "  Sign it with: apksigner ${APKSIGNER_JVM_OPTS} sign --ks ${ANDROID_KEYSTORE} --ks-key-alias ${ANDROID_KEY_ALIAS} ${vbam_apk_named}"
            COMMAND "${CMAKE_COMMAND}" -E echo
                    "  or configure with -DUPSTREAM_RELEASE=TRUE to have the build sign it."
        )
        set(vbam_apk_comment "Copying APK to ${vbam_apk_named}")
    endif()

    add_custom_command(
        OUTPUT  "${vbam_apk_named}"
        ${vbam_apk_commands}
        DEPENDS "${vbam_apk_built}"
        COMMENT "${vbam_apk_comment}"
        VERBATIM
    )

    add_custom_target(vbam-android-apk ALL DEPENDS "${vbam_apk_named}")
endif()

if(ENABLE_VULKAN AND APPLE)
    target_sources(visualboyadvance-m PRIVATE VKMetalLayer.mm)
endif()

if(ENABLE_VULKAN)
    # Headers only; on Windows/Linux the loader is linked nowhere and resolved at
    # run time (see the Vulkan link block above and panel.cpp). macOS links it.
    target_include_directories(visualboyadvance-m PRIVATE ${Vulkan_INCLUDE_DIRS})
endif()

if(ENABLE_SDL3)
    target_include_directories(visualboyadvance-m PRIVATE ${SDL3_INCLUDE_DIRS})
else()
    target_include_directories(visualboyadvance-m PRIVATE ${SDL2_INCLUDE_DIRS})
endif()

if(ENABLE_SDL3)
    target_compile_definitions(visualboyadvance-m PRIVATE ENABLE_SDL3)
endif()

if(ENABLE_LUA)
    target_sources(visualboyadvance-m PRIVATE
        lua/lua_engine.cpp
        lua/lua_engine.h
        lua/lua_internal.h
        lua/lua_api_emu.cpp
        lua/lua_api_memory.cpp
        lua/lua_api_joypad.cpp
        lua/lua_api_gui.cpp
        lua/lua_api_savestate.cpp
        lua/lua_api_rom.cpp
        lua/lua_api_bit.cpp
        lua/lua_console.cpp
        lua/lua_console.h
        lua/lua_editor.cpp
        lua/lua_editor.h
        lua/lua_overlay.cpp
    )
    target_link_libraries(     visualboyadvance-m ${vbam-sdl-motion} ${VBAM_WX_TLL_SCOPE} ${LUA_LIBRARIES})
    target_include_directories(visualboyadvance-m PRIVATE ${LUA_INCLUDE_DIR})
    target_compile_definitions(visualboyadvance-m PRIVATE ENABLE_LUA)
    if(VBAM_HAVE_WXSTC)
        target_compile_definitions(visualboyadvance-m PRIVATE VBAM_HAVE_WXSTC)
    endif()

    # Standalone smoke-test driver: builds the engine + every binding
    # without the wx GUI and runs a Lua test script. Used by ctest.
    if(BUILD_TESTING)
        add_executable(lua_test_runner
            lua/test/lua_test_runner.cpp
            lua/lua_engine.cpp
            lua/lua_api_emu.cpp
            lua/lua_api_memory.cpp
            lua/lua_api_joypad.cpp
            lua/lua_api_gui.cpp
            lua/lua_api_savestate.cpp
            lua/lua_api_rom.cpp
            lua/lua_api_bit.cpp
            lua/lua_overlay.cpp
        )
        target_link_libraries(     lua_test_runner PRIVATE ${LUA_LIBRARIES})
        target_include_directories(lua_test_runner PRIVATE ${LUA_INCLUDE_DIR} "${CMAKE_SOURCE_DIR}/src")
        target_link_libraries(lua_test_runner PRIVATE vbam-core vbam-core-fake)
        if(APPLE)
            # Link iconv by its resolved path (the SDK .tbd) rather than a
            # bare `-liconv`; non-Apple toolchains do not implicitly search
            # the macOS SDK's usr/lib for `-l` flags.
            if(NOT LIBICONV_LIB)
                find_library(LIBICONV_LIB NAMES libiconv iconv)
            endif()
            target_link_libraries(lua_test_runner PRIVATE
                "-framework CoreFoundation" ${LIBICONV_LIB})
        endif()
        # Inherit the global LTO setting: this runner links vbam-core, whose
        # archive is LLVM bitcode when LTO is on. Forcing IPO off here makes
        # the clang driver skip the LTO plugin, so GNU ld (bfd) rejects the
        # bitcode archive with "file format not recognized".
        # Only register the test when we can actually run the binary. When
        # cross-compiling (e.g. ARM64 on an x64 CI host) the executable still
        # builds — which validates linking — but the host can't launch it, so
        # ctest would report BAD_COMMAND / "Process not started".
        if(NOT CMAKE_CROSSCOMPILING)
            add_test(NAME wx.lua.api
                     COMMAND lua_test_runner
                         "${CMAKE_CURRENT_SOURCE_DIR}/lua/test/lua_api_test.lua")
        endif()
    endif()
endif()

# The Languages menu is described by three separate lists keyed by the same XRC
# ids (menu items, command handlers, radio state). Nothing in the compile catches
# a mismatch -- it just applies a language other than the one clicked -- so check
# them against each other. Source-only, so it also runs when cross-compiling.
if(BUILD_TESTING)
    add_test(NAME wx.language-menu
             COMMAND ${CMAKE_COMMAND} -D "SRC_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
                     -P ${CMAKE_CURRENT_SOURCE_DIR}/check-language-menu.cmake)
endif()

# Setting an SDL audio device by name segfaults on FreeBSD.
if(CMAKE_SYSTEM_NAME STREQUAL "FreeBSD")
    target_compile_definitions(visualboyadvance-m PRIVATE ONLY_DEFAULT_AUDIO_DEVICE)
endif()

if(ENABLE_OPENAL)
    find_package(OpenAL REQUIRED)

    target_sources(visualboyadvance-m PRIVATE
        audio/internal/openal.cpp
        audio/internal/openal.h
    )

    target_compile_definitions(visualboyadvance-m PRIVATE VBAM_ENABLE_OPENAL)
endif()


if(NOT COMPILE_ONLY)
    target_link_libraries(
        visualboyadvance-m
        ${VBAM_WX_TLL_SCOPE}
        vbam-components-draw-text
        vbam-components-filters
        vbam-components-filters-agb
        vbam-components-filters-cgb
        vbam-components-filters-interframe
        vbam-components-filters-scalefx
        vbam-components-user-config
        vbam-wx-config
        vbam-wx-widgets
    )
endif()

# adjust link command when making a static binary for gcc
# (Retro68 links nothing but static libraries, and has no libpthread.)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND ENABLE_STATIC AND NOT RETRO68)
    if(MSYS2)
        add_custom_command(
            TARGET visualboyadvance-m PRE_LINK
            COMMAND ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_SOURCE_DIR}/msys-link-static.cmake
            WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
        )
    else()
        add_custom_command(
            TARGET visualboyadvance-m PRE_LINK
            COMMAND ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_SOURCE_DIR}/link-static.cmake
            WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
        )
    endif()
endif()

add_dependencies(visualboyadvance-m translations-zip)

# on unix we have to check for X11 before we overwrite all the compile/link
# (Android is UNIX-like in CMake but uses the wxQt backend, so skip X11/Wayland)
# flags with the wx tests
if(NOT WIN32 AND NOT APPLE AND NOT ANDROID AND NOT RETRO68)
    # QUIET: FindX11 probes a dozen functions and overrides
    # CMAKE_REQUIRED_QUIET with X11_FIND_QUIETLY, so this is the only way to
    # keep its progress lines out. X11_X11_LIB below is the actual result.
    find_package(X11 QUIET)

    if(X11_X11_LIB)
        target_include_directories(visualboyadvance-m PRIVATE ${X11_INCLUDE_DIR})
        if(NOT COMPILE_ONLY)
            target_link_libraries(visualboyadvance-m ${X11_X11_LIB})
        endif()
        target_compile_definitions(visualboyadvance-m PRIVATE HAVE_X11)
        if(X11_Xscreensaver_LIB)
            if(NOT COMPILE_ONLY)
                target_link_libraries(visualboyadvance-m ${X11_Xscreensaver_LIB})
            endif()
            target_compile_definitions(visualboyadvance-m PRIVATE HAVE_XSS)
        endif()
    endif()

    # EGL, from the OpenGL check in cmake/Dependencies.cmake: wx's OpenGL
    # canvas on Wayland (swap interval, HDR surfaces), and the GLES renderer,
    # which makes its context and surface with it.
    if(VBAM_EGL_FOUND)
        target_include_directories(visualboyadvance-m PRIVATE ${VBAM_EGL_INCLUDE_DIRS})
        if(NOT COMPILE_ONLY)
            target_link_libraries(visualboyadvance-m ${VBAM_EGL_LIBRARIES})
        endif()
        target_compile_definitions(visualboyadvance-m PRIVATE HAVE_EGL)
    endif()

    find_library(WAYLAND_LIBRARY wayland-client)
    if(WAYLAND_LIBRARY AND NOT COMPILE_ONLY)
        target_link_libraries(visualboyadvance-m ${WAYLAND_LIBRARY})
    endif()

    # libwayland-egl, for the GLES renderer's wl_egl_window on Wayland; without
    # it that renderer is X11 only.
    if(VBAM_WX_GLES)
        find_path(WAYLAND_EGL_INCLUDE_DIR wayland-egl.h)
        find_library(WAYLAND_EGL_LIBRARY wayland-egl)
        mark_as_advanced(WAYLAND_EGL_INCLUDE_DIR WAYLAND_EGL_LIBRARY)
        if(WAYLAND_LIBRARY AND WAYLAND_EGL_INCLUDE_DIR AND WAYLAND_EGL_LIBRARY)
            target_include_directories(visualboyadvance-m PRIVATE ${WAYLAND_EGL_INCLUDE_DIR})
            if(NOT COMPILE_ONLY)
                target_link_libraries(visualboyadvance-m ${WAYLAND_EGL_LIBRARY})
            endif()
            target_compile_definitions(visualboyadvance-m PRIVATE HAVE_WAYLAND_EGL_WINDOW)
        else()
            message(STATUS "libwayland-egl not found; the OpenGL ES renderer is X11 only")
        endif()
    endif()

    # Wayland protocol client glue. ENABLE_WAYLAND_PROTOCOLS (cmake/Options.cmake)
    # auto-detects the wayland-scanner toolchain as its own feature -- separate
    # from the GDK Wayland backend detection -- and exports WAYLAND_SCANNER and
    # WAYLAND_PROTOCOLS_DIR. Each protocol below is additionally gated on its XML
    # being present. HDR (color-management-v1, BT.2020 PQ) tags the OpenGL EGL
    # surface and the software "Simple" renderer's shm subsurface; viewporter
    # scales that shm buffer compositor-side. The C++ falls back when missing.
    if(ENABLE_WAYLAND_PROTOCOLS)
        set(_cm_xml
            "${WAYLAND_PROTOCOLS_DIR}/staging/color-management/color-management-v1.xml")

        if(WAYLAND_SCANNER AND WAYLAND_PROTOCOLS_DIR AND EXISTS "${_cm_xml}")
            set(_cm_hdr "${CMAKE_CURRENT_BINARY_DIR}/color-management-v1-client-protocol.h")
            set(_cm_src "${CMAKE_CURRENT_BINARY_DIR}/color-management-v1-protocol.c")

            add_custom_command(
                OUTPUT  "${_cm_hdr}"
                COMMAND "${WAYLAND_SCANNER}" client-header "${_cm_xml}" "${_cm_hdr}"
                DEPENDS "${_cm_xml}"
                VERBATIM)
            add_custom_command(
                OUTPUT  "${_cm_src}"
                COMMAND "${WAYLAND_SCANNER}" private-code "${_cm_xml}" "${_cm_src}"
                DEPENDS "${_cm_xml}"
                VERBATIM)

            target_sources(visualboyadvance-m PRIVATE "${_cm_src}" "${_cm_hdr}")
            target_include_directories(visualboyadvance-m PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
            target_compile_definitions(visualboyadvance-m PRIVATE HAVE_WAYLAND_COLOR_PROTOCOL)
        else()
            message(STATUS "Wayland color-management protocol unavailable; OpenGL HDR on Wayland disabled")
        endif()

        # Generate client glue for the stable viewporter protocol. The software
        # "Simple" Wayland HDR renderer uses it to scale a source-resolution shm
        # buffer to the window on the compositor (GPU) side, so it only has to
        # PQ-encode source pixels instead of the whole window each frame.
        # Optional: without it the renderer falls back to CPU scaling.
        set(_vp_xml "${WAYLAND_PROTOCOLS_DIR}/stable/viewporter/viewporter.xml")
        if(WAYLAND_SCANNER AND WAYLAND_PROTOCOLS_DIR AND EXISTS "${_vp_xml}")
            set(_vp_hdr "${CMAKE_CURRENT_BINARY_DIR}/viewporter-client-protocol.h")
            set(_vp_src "${CMAKE_CURRENT_BINARY_DIR}/viewporter-protocol.c")

            add_custom_command(
                OUTPUT  "${_vp_hdr}"
                COMMAND "${WAYLAND_SCANNER}" client-header "${_vp_xml}" "${_vp_hdr}"
                DEPENDS "${_vp_xml}"
                VERBATIM)
            add_custom_command(
                OUTPUT  "${_vp_src}"
                COMMAND "${WAYLAND_SCANNER}" private-code "${_vp_xml}" "${_vp_src}"
                DEPENDS "${_vp_xml}"
                VERBATIM)

            target_sources(visualboyadvance-m PRIVATE "${_vp_src}" "${_vp_hdr}")
            target_include_directories(visualboyadvance-m PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
            target_compile_definitions(visualboyadvance-m PRIVATE HAVE_WAYLAND_VIEWPORTER)
        else()
            message(STATUS "Wayland viewporter protocol unavailable; Simple Wayland HDR will CPU-scale")
        endif()
    endif()
endif()

if(WIN32)
    # The MOFILE resource list must name every catalog, so generate it from the
    # catalogs that actually exist instead of keeping a second list in sync by
    # hand -- it had already drifted (es_PE had a menu entry but no resource).
    # wxResourceTranslationsLoader looks resources up as <domain>_<lang>, and
    # the paths are relative to the build root, where windres runs, matching the
    # tree make-translations-zip.cmake lays out.
    file(GLOB vbam_po_files CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/po/wxvbam/*.po")
    set(vbam_translations_rc "")
    foreach(vbam_po IN LISTS vbam_po_files)
        get_filename_component(vbam_locale "${vbam_po}" NAME_WE)
        string(APPEND vbam_translations_rc
               "wxvbam_${vbam_locale} MOFILE \"translations/${vbam_locale}/LC_MESSAGES/wxvbam.mo\"\n")
    endforeach()
    file(GENERATE
        OUTPUT  "${CMAKE_CURRENT_BINARY_DIR}/wxvbam_translations.rc"
        CONTENT "${vbam_translations_rc}"
    )
    set_source_files_properties(
        "${CMAKE_CURRENT_BINARY_DIR}/wxvbam_translations.rc" PROPERTIES GENERATED TRUE)

    target_sources(visualboyadvance-m
        PRIVATE
        audio/internal/dsound.cpp
        wxvbam.rc
        "${CMAKE_CURRENT_BINARY_DIR}/wxvbam_translations.rc"
    )

    # Explicitly tell resource compiler to embed RPI host when proxy is available
    # Use COMPILE_FLAGS to directly pass /D to rc.exe
    if(VBAM_HAS_RPI_PROXY)
        if(MSVC)
            set_source_files_properties(wxvbam.rc PROPERTIES COMPILE_FLAGS
                "/DVBAM_EMBED_RPI_HOST /I\"${RPI_HOST_PATH_H_DIR}\"")
        else()
            # For MinGW windres
            set_source_files_properties(wxvbam.rc PROPERTIES COMPILE_FLAGS
                "-DVBAM_EMBED_RPI_HOST --include-dir=\"${RPI_HOST_PATH_H_DIR}\"")
        endif()
        message(VERBOSE "Resource compiler will embed RPI host (VBAM_EMBED_RPI_HOST defined)")
    endif()
    if(NOT COMPILE_ONLY)
        target_link_libraries(visualboyadvance-m
            dxguid dsound wsock32 ws2_32 imm32 version winmm)

        # RPI proxy support for 32-bit plugin loading from 64-bit builds
        if(VBAM_HAS_RPI_PROXY)
            message(VERBOSE "RPI Proxy enabled - Host exe path: ${RPI_HOST_EXE_PATH}")
            # Explicitly add compile definition (PUBLIC from vbam-wx-widgets may not propagate for OBJECT libraries)
            target_compile_definitions(visualboyadvance-m PRIVATE VBAM_RPI_PROXY_SUPPORT)
            # Ensure the 32-bit host is built before the main exe (needed for resource embedding)
            if(TARGET vbam-rpi-host-build)
                add_dependencies(visualboyadvance-m vbam-rpi-host-build)
            endif()
            # Force resource recompilation when host exe changes
            if(RPI_HOST_EXE_PATH)
                set_property(SOURCE wxvbam.rc APPEND PROPERTY OBJECT_DEPENDS "${RPI_HOST_EXE_PATH}")
            else()
                message(WARNING "RPI_HOST_EXE_PATH is not set - resource dependency not configured")
            endif()
        endif()

        # Force a re-link when the manifest file is modified.
        set_target_properties(visualboyadvance-m
            PROPERTIES
            LINK_DEPENDS
            "${CMAKE_CURRENT_LIST_DIR}/visualboyadvance-m.manifest")

        if(MSVC)
            # Disable the auto-generated manifest from CMake.
            target_link_options(visualboyadvance-m PRIVATE "/MANIFEST:NO")
        endif()
    endif()
endif()

if(APPLE)
    target_sources(visualboyadvance-m PRIVATE macsupport.mm)

    if(NOT COMPILE_ONLY AND NOT CMAKE_TOOLCHAIN_FILE MATCHES "vcpkg")
        target_link_libraries(visualboyadvance-m tiff)

        # libtiff may be built against libzstd and libdeflate, which then
        # have to be linked explicitly; link whichever of them exist, since
        # not every package manager builds libtiff with both (Homebrew's
        # libtiff has no libdeflate).
        if(NOT NIX)
            foreach(lib zstd deflate)
                find_library(TIFF_DEP_${lib} ${lib})

                if(TIFF_DEP_${lib})
                    target_link_libraries(visualboyadvance-m ${TIFF_DEP_${lib}})
                endif()
            endforeach()
        endif()
    endif()
endif()

# link libgcc/libstdc++ statically on mingw
# and adjust link command when making a static binary
if(CMAKE_COMPILER_IS_GNUCXX AND ENABLE_STATIC AND NOT RETRO68)
    # some dists don't have a static libpthread
    set(CMAKE_CXX_LINK_EXECUTABLE "${CMAKE_CXX_LINK_EXECUTABLE} -static-libgcc -static-libstdc++ -Wl,-Bstatic -lstdc++ -lpthread")

    if(WIN32)
        add_custom_command(
            TARGET visualboyadvance-m PRE_LINK
            COMMAND ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_SOURCE_DIR}/msys-link-static.cmake
            WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
        )
    else()
        add_custom_command(
            TARGET visualboyadvance-m PRE_LINK
            COMMAND ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_SOURCE_DIR}/link-static.cmake
            WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
        )
    endif()
endif()

# XAudio2.
if(ENABLE_XAUDIO2)
    target_sources(visualboyadvance-m PRIVATE audio/internal/xaudio2.cpp)
    target_sources(visualboyadvance-m PRIVATE audio/internal/xaudio2_7.cpp)
    if(MSVC)
        target_sources(visualboyadvance-m PRIVATE audio/internal/xaudio2_9.cpp)
    endif()
endif()

# FAudio.
if(ENABLE_FAUDIO)
    target_sources(visualboyadvance-m PRIVATE audio/internal/faudio.cpp)
endif()

configure_wx_target(visualboyadvance-m)

# Workaround for wxWidgets 3.3 Debug build linker issue with wxFormatString::Validate
# This is a known issue where the symbol is defined in both the wxWidgets library and user code
if(CMAKE_BUILD_TYPE STREQUAL "Debug" AND NOT COMPILE_ONLY)
    if(MSVC)
        target_link_options(visualboyadvance-m PRIVATE /FORCE:MULTIPLE)
    elseif(MINGW OR (WIN32 AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU"))
        target_link_options(visualboyadvance-m PRIVATE -Wl,--allow-multiple-definition)
    endif()
endif()

# we make some direct gtk/gdk calls on linux and such
# so need to link the gtk that wx was built with
if(NOT WIN32 AND NOT APPLE AND NOT ANDROID AND NOT RETRO68)
    find_package(PkgConfig REQUIRED)

    find_path(WX_SETUP_H NAMES wx/setup.h PATHS ${wxWidgets_INCLUDE_DIRS})

    if(NOT WX_SETUP_H)
        find_path(WX_CONFIG_H NAMES wx/config.h PATHS ${wxWidgets_INCLUDE_DIRS})
        if(NOT WX_CONFIG_H)
            message(FATAL_ERROR "Could not find wx/setup.h or wx/config.h in ${wxWidgets_INCLUDE_DIRS}")
        endif()
        set(WX_SETUP_H "${WX_CONFIG_H}/wx/config.h")
    else()
        set(WX_SETUP_H "${WX_SETUP_H}/wx/setup.h")
    endif()

    include(CheckCXXSymbolExists)
    check_cxx_symbol_exists(__WXGTK4__ ${WX_SETUP_H} WX_USING_GTK4)
    check_cxx_symbol_exists(__WXGTK3__ ${WX_SETUP_H} WX_USING_GTK3)
    if(WX_USING_GTK4)
        pkg_check_modules(GTK4 REQUIRED QUIET gtk+-4.0)
        if(NOT GTK4_INCLUDE_DIRS)
            message(FATAL_ERROR "Could not find gtk4")
        endif()
        target_include_directories(visualboyadvance-m PRIVATE ${GTK4_INCLUDE_DIRS})
        target_compile_options(visualboyadvance-m PRIVATE ${GTK4_CFLAGS_OTHER})
        if(NOT COMPILE_ONLY)
            target_link_directories(visualboyadvance-m PRIVATE ${GTK4_LIBRARY_DIRS})
            target_link_libraries(visualboyadvance-m ${GTK4_LIBRARIES})
        endif()
    elseif(WX_USING_GTK3)
        pkg_check_modules(GTK3 REQUIRED QUIET gtk+-3.0)
        if(NOT GTK3_INCLUDE_DIRS)
            message(FATAL_ERROR "Could not find gtk3")
        endif()
        target_include_directories(visualboyadvance-m PRIVATE ${GTK3_INCLUDE_DIRS})
        target_compile_options(visualboyadvance-m PRIVATE ${GTK3_CFLAGS_OTHER})
        if(NOT COMPILE_ONLY)
            target_link_directories(visualboyadvance-m PRIVATE ${GTK3_LIBRARY_DIRS})
            target_link_libraries(visualboyadvance-m ${GTK3_LIBRARIES})
        endif()
    else()
        check_cxx_symbol_exists(__WXGTK20__ ${WX_SETUP_H} WX_USING_GTK2)
        if(WX_USING_GTK2)
            # try to use pkg-config to find gtk2 first
            pkg_check_modules(GTK2 REQUIRED QUIET gtk+-2.0)
            if(GTK2_INCLUDE_DIRS)
                target_include_directories(visualboyadvance-m PRIVATE ${GTK2_INCLUDE_DIRS})
                target_compile_options(visualboyadvance-m PRIVATE ${GTK2_CFLAGS_OTHER})
                if(NOT COMPILE_ONLY)
                    target_link_directories(visualboyadvance-m PRIVATE ${GTK2_LIBRARY_DIRS})
                    target_link_libraries(visualboyadvance-m ${GTK2_LIBRARIES})
                endif()
            else()
                # and if that fails, use the cmake module
                find_package(GTK2 REQUIRED gtk)
                if(NOT GTK2_INCLUDE_DIRS)
                    message(FATAL_ERROR "Could not find gtk2")
                endif()
                target_include_directories(visualboyadvance-m PRIVATE ${GTK2_INCLUDE_DIRS})
                target_compile_options(visualboyadvance-m PRIVATE ${GTK2_DEFINITIONS})
                if(NOT COMPILE_ONLY)
                    target_link_libraries(visualboyadvance-m ${GTK2_LIBRARIES})
                endif()
            endif()
        else()
            find_package(GTK REQUIRED gtk)
            if(NOT GTK_INCLUDE_DIRS)
                message(FATAL_ERROR "Could not find gtk")
            endif()
            target_include_directories(visualboyadvance-m PRIVATE ${GTK_INCLUDE_DIRS})
            target_compile_options(visualboyadvance-m PRIVATE ${GTK_DEFINITIONS})
            if(NOT COMPILE_ONLY)
                target_link_libraries(visualboyadvance-m ${GTK_LIBRARIES})
            endif()
        endif()
    endif()
endif()

# FFMPeg.
if(ENABLE_FFMPEG AND NOT COMPILE_ONLY)
    # PowerPC branches (bl) reach +-32 MB, and with FFmpeg (and wxSparkle's
    # libcurl and OpenSSL) the code is over 40 MB. The compiler driver adds
    # the runtime (libstdc++, libgcc, libc) last, so operator new/delete and
    # _Unwind_Resume ended up more than 32 MB away from the application's
    # own objects at the start ("relocation truncated to fit: 0x0a").
    # Naming the runtime here, between the GUI libraries and FFmpeg, makes
    # the linker take the members needed so far from it at this point,
    # around the middle of the code, within reach of everything; the
    # driver's own copies at the end still serve what comes after. (By full
    # path: a -lc there takes nothing from libc.a.)
    if(RETRO68 AND PPC32)
        find_library(VBAM_RETRO68_LIBSTDCXX stdc++)
        find_library(VBAM_RETRO68_LIBC c)
        execute_process(
            COMMAND ${CMAKE_CXX_COMPILER} -print-libgcc-file-name
            OUTPUT_VARIABLE _vbam_ppc_libgcc
            OUTPUT_STRIP_TRAILING_WHITESPACE
        )
        if(NOT VBAM_RETRO68_LIBSTDCXX OR NOT VBAM_RETRO68_LIBC OR NOT EXISTS "${_vbam_ppc_libgcc}")
            message(FATAL_ERROR "libstdc++.a, libgcc.a or libc.a of the RetroPPC toolchain not found")
        endif()
        set(_vbam_ppc_mid_stdcxx ${VBAM_RETRO68_LIBSTDCXX} ${_vbam_ppc_libgcc} ${VBAM_RETRO68_LIBC})
        unset(_vbam_ppc_libgcc)
    endif()
    target_link_libraries(
        visualboyadvance-m
        ${VBAM_WX_TLL_SCOPE}
        vbam-components-av-recording
        ${_vbam_ppc_mid_stdcxx}
        ${FFMPEG_LIBRARIES}
    )
    unset(_vbam_ppc_mid_stdcxx)

    if(ANDROID)
        target_link_libraries(
            visualboyadvance-m
            ${VBAM_WX_TLL_SCOPE}
            mediandk
        )
    endif()

    if(FFMPEG_LDFLAGS)
        target_link_options(visualboyadvance-m PRIVATE ${FFMPEG_LDFLAGS})
    endif()
endif()

if(COMPILE_ONLY OR ANDROID)
    # ANDROID: keyword signature to match Qt's finalizer (see the Qt link above).
    target_link_libraries(visualboyadvance-m PUBLIC nonstd-lib)
else()
    target_link_libraries(visualboyadvance-m nonstd-lib)
endif()

# wxrc does not support xrs files in -c output (> 10x compression)
# we do it using the bin2c.c utility.
set(BIN2C ${CMAKE_BINARY_DIR}/bin2c)

# Name it so the host can actually run it: cmd.exe will not execute an
# extensionless file, and a cross build compiles this by hand rather than
# through add_executable(), which would have added the suffix itself.
if(CMAKE_HOST_WIN32)
    set(BIN2C ${BIN2C}.exe)
endif()
include(HostCompile)
host_compile(${CMAKE_CURRENT_SOURCE_DIR}/bin2c.c ${BIN2C})

# Override wxrc when cross-compiling.
if(CMAKE_HOST_WIN32 AND CMAKE_CROSSCOMPILING)
    set(WXRC ${CMAKE_SOURCE_DIR}/win32-deps/wxrc/wxrc.exe)
endif()

if(APPLE AND CMAKE_CROSSCOMPILING)
    find_program(HOMEBREW_EXECUTABLE brew)

    if(HOMEBREW_EXECUTABLE)
        if(NOT "$ENV{HOMEBREW_PREFIX}" STREQUAL "")
            set(MAC_HOMEBREW_PREFIX $ENV{HOMEBREW_PREFIX})
        else()
            execute_process(COMMAND ${HOMEBREW_EXECUTABLE} --prefix
                            OUTPUT_VARIABLE MAC_HOMEBREW_PREFIX
                            OUTPUT_STRIP_TRAILING_WHITESPACE)
        endif()

        file(GLOB MAC_HOMEBREW_WXWIDGETS_DIR "${MAC_HOMEBREW_PREFIX}/Cellar/wxwidgets/*")
        if(MAC_HOMEBREW_WXWIDGETS_DIR)
            list(SORT MAC_HOMEBREW_WXWIDGETS_DIR)
            list(REVERSE MAC_HOMEBREW_WXWIDGETS_DIR)
            list(GET MAC_HOMEBREW_WXWIDGETS_DIR 0 MAC_HOMEBREW_WXWIDGETS_PREFIX)
        endif()

        if(EXISTS "${MAC_HOMEBREW_WXWIDGETS_PREFIX}/bin/wxrc")
            set(WXRC "${MAC_HOMEBREW_WXWIDGETS_PREFIX}/bin/wxrc")
        endif()
    endif()
endif()

# When cross-compiling for Android, the wx-config from the target prefix reports
# a target (aarch64) wxrc, and a plain find_program() can land on the same
# binary. The host cannot run either: "cannot execute binary file", 150 targets
# into the build. wxrc compiles the XRC resources during the build, so it has
# to be a host binary. Collect the candidates -- the vcpkg host triplet's tools
# directory, then any other installed triplet's, then the host's own PATH with
# CMake's vcpkg-populated search paths excluded -- and take the first that runs.
if(ANDROID AND CMAKE_CROSSCOMPILING AND NOT WXRC AND NOT DEFINED ENV{WXRC})
    unset(_wxrc_candidates)

    if(VCPKG_INSTALLED_DIR)
        if(VCPKG_HOST_TRIPLET)
            file(GLOB _wxrc_hits
                "${VCPKG_INSTALLED_DIR}/${VCPKG_HOST_TRIPLET}/tools/wxwidgets/wxrc-[0-9].[0-9]"
                "${VCPKG_INSTALLED_DIR}/${VCPKG_HOST_TRIPLET}/tools/wxwidgets/wxrc")
            list(APPEND _wxrc_candidates ${_wxrc_hits})
        endif()

        # The host triplet's tools directory is not guaranteed to hold a wxrc,
        # so fall back to whatever other triplets have been installed; the
        # target's own tools directory is the one thing that cannot work.
        file(GLOB _wxrc_hits
            "${VCPKG_INSTALLED_DIR}/*/tools/wxwidgets/wxrc-[0-9].[0-9]"
            "${VCPKG_INSTALLED_DIR}/*/tools/wxwidgets/wxrc")
        foreach(_wxrc_hit IN LISTS _wxrc_hits)
            if(NOT _wxrc_hit MATCHES "/${VCPKG_TARGET_TRIPLET}/tools/")
                list(APPEND _wxrc_candidates "${_wxrc_hit}")
            endif()
        endforeach()
    endif()

    find_program(WXRC_HOST NAMES wxrc-3.3 wxrc
        NO_CMAKE_PATH NO_CMAKE_ENVIRONMENT_PATH NO_CMAKE_SYSTEM_PATH)
    if(WXRC_HOST)
        list(APPEND _wxrc_candidates "${WXRC_HOST}")
    endif()

    list(REMOVE_DUPLICATES _wxrc_candidates)

    # `wxrc -h` exits 0 on a wxrc the host can execute and 126 on one it cannot,
    # so running it is both the sanity check and the host-binary test.
    foreach(_wxrc_cand IN LISTS _wxrc_candidates)
        execute_process(COMMAND "${_wxrc_cand}" -h
            RESULT_VARIABLE _wxrc_rc OUTPUT_QUIET ERROR_QUIET)
        if(_wxrc_rc EQUAL 0)
            set(WXRC "${_wxrc_cand}")
            message(STATUS "Using the host wxrc: ${WXRC}")
            break()
        endif()
    endforeach()

    if(NOT WXRC)
        message(FATAL_ERROR
            "No host-runnable wxrc found for the Android build. wxrc compiles the "
            "XRC resources during the build and so must be a host binary, but the "
            "only ones available are for the target. Install wxWidgets for the "
            "host (vcpkg or the system package manager), or set WXRC / the WXRC "
            "environment variable to a host wxrc.")
    endif()

    unset(_wxrc_candidates)
    unset(_wxrc_hits)
    unset(_wxrc_hit)
    unset(_wxrc_cand)
    unset(_wxrc_rc)
endif()

# Configure wxrc.
if(WXRC AND NOT CMAKE_HOST_WIN32)
    separate_arguments(WXRC UNIX_COMMAND ${WXRC})
elseif(DEFINED ENV{WXRC})
    if(NOT CMAKE_HOST_WIN32)
        separate_arguments(WXRC UNIX_COMMAND "$ENV{WXRC}")
    else()
        set(WXRC "$ENV{WXRC}")
    endif()
elseif(wxWidgets_CONFIG_EXECUTABLE)
    execute_process(
        COMMAND ${wxWidgets_CONFIG_EXECUTABLE} --utility=wxrc
        OUTPUT_VARIABLE wxrc
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )

    # this is necessary on msys2
    if(NOT wxrc)
        execute_process(
            COMMAND sh -c "${wxWidgets_CONFIG_EXECUTABLE} --utility=wxrc"
            OUTPUT_VARIABLE wxrc
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET
        )
    endif()

    # check if the path from wx-config is good
    # and not e.g. an incompatible binary when cross-compiling
    if(EXISTS ${wxrc})
        check_clean_exit(exit_status ${wxrc} --help)

        if(exit_status EQUAL 0)
            set(WXRC ${wxrc})
        endif()
    elseif(wxrc)
        # this is necessary on msys2
        cygpath(cyg_path ${wxrc})

        if(EXISTS ${cyg_path})
            check_clean_exit(exit_status ${cyg_path} --help)

            if(exit_status EQUAL 0)
                set(WXRC ${cyg_path})
            endif()
        endif()
    endif()
endif()

if(NOT WXRC)
    find_wx_util(WXRC wxrc)
    if(NOT WXRC)
        message(FATAL_ERROR "Could not find a wxrc executable.")
    endif()
endif()

# Build the resources.
set(
    VBAM_XRC_FILES
    xrc/AccelConfig.xrc
    xrc/CheatAdd.xrc
    xrc/CheatCreate.xrc
    xrc/CheatEdit.xrc
    xrc/CheatList.xrc
    xrc/CodeSelect.xrc
    xrc/DirectoriesConfig.xrc
    xrc/Disassemble.xrc
    xrc/DisplayConfig.xrc
    xrc/DisplayConfigBasic.xrc
    xrc/DisplayConfigBitDepth.xrc
    xrc/DisplayConfigColorCorrection.xrc
    xrc/DisplayConfigDlssNr.xrc
    xrc/DisplayConfigHdr.xrc
    xrc/DisplayConfigOSD.xrc
    xrc/DisplayConfigSpeed.xrc
    xrc/DisplayConfigZoom.xrc
    xrc/ExportSPS.xrc
    xrc/GBAROMInfo.xrc
    xrc/GBColorPrefPanel.xrc
    xrc/GBDisassemble.xrc
    xrc/GBMapViewer.xrc
    xrc/GBOAMViewer.xrc
    xrc/GBPaletteViewer.xrc
    xrc/GBPrinter.xrc
    xrc/GBROMInfo.xrc
    xrc/GBTileViewer.xrc
    xrc/GameBoyAdvanceConfig.xrc
    xrc/GameBoyAdvanceConfigBootRom.xrc
    xrc/GameBoyAdvanceConfigGameOverrides.xrc
    xrc/GameBoyAdvanceConfigSaveType.xrc
    xrc/GameBoyConfig.xrc
    xrc/GameBoyConfigBootRom.xrc
    xrc/GameBoyConfigCustomColors.xrc
    xrc/GameBoyConfigSystem.xrc
    xrc/GeneralConfig.xrc
    xrc/IOViewer.xrc
    xrc/JoyPanel.xrc
    xrc/JoyPanelSpecial.xrc
    xrc/JoyPanelStandard.xrc
    xrc/JoypadConfig.xrc
    xrc/Logging.xrc
    xrc/MainFrame.xrc
    xrc/MainIcon.xrc
    xrc/MainMenu.xrc
    xrc/MapViewer.xrc
    xrc/MemSelRegion.xrc
    xrc/MemViewer.xrc
    xrc/NetLink.xrc
    xrc/OAMViewer.xrc
    xrc/PaletteViewer.xrc
    xrc/SoundConfig.xrc
    xrc/SoundConfigAdvanced.xrc
    xrc/SoundConfigBasic.xrc
    xrc/SoundConfigGameBoy.xrc
    xrc/SoundConfigGameBoyAdvance.xrc
    xrc/TileViewer.xrc
    xrc/SpeedupConfig.xrc
)

# Include the dir containing wxrc in $ENV{PATH} every run.
get_filename_component(WXRC_DIR ${WXRC} DIRECTORY)
# ENV{PATH} runs host tools, so it is the host that decides the separator.
# WIN32 is the target, and is true for a MinGW cross build from Unix.
if(CMAKE_HOST_WIN32)
    set(ENV{PATH} "${WXRC_DIR};$ENV{PATH}")
else()
    set(ENV{PATH} "${WXRC_DIR}:$ENV{PATH}")
endif()

# It is necessary to set the PATH when invoking wxrc so that it can find ZIP_PROGRAM.

# This is needed for builds in WSL.
set(path_escaped "$ENV{PATH}")
if(NOT CMAKE_HOST_WIN32)
    string(REPLACE "(" "\\(" path_escaped "${path_escaped}")
    string(REPLACE ")" "\\)" path_escaped "${path_escaped}")
endif()

add_custom_command(
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/wxvbam.xrs
    COMMAND  ${CMAKE_COMMAND} -E env "PATH=${path_escaped}" ${WXRC} ${VBAM_XRC_FILES} -o ${CMAKE_CURRENT_BINARY_DIR}/wxvbam.xrs
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    DEPENDS ${VBAM_XRC_FILES} ${ZIP_PROGRAM_TARGET}
)

add_custom_command(
    OUTPUT ${VBAM_GENERATED_DIR}/wx/builtin-xrc.h
    COMMAND ${BIN2C} ${CMAKE_CURRENT_BINARY_DIR}/wxvbam.xrs ${VBAM_GENERATED_DIR}/wx/builtin-xrc.h builtin_xrs
    DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/wxvbam.xrs ${BIN2C}
)

# Android reads the gettext catalogs from the binary itself (there is no
# share/locale in an APK), so embed the translations.zip built above.
if(ANDROID)
    add_custom_command(
        OUTPUT ${VBAM_GENERATED_DIR}/wx/builtin-translations-data.h
        COMMAND ${BIN2C} ${CMAKE_BINARY_DIR}/translations.zip ${VBAM_GENERATED_DIR}/wx/builtin-translations-data.h builtin_translations
        DEPENDS ${CMAKE_BINARY_DIR}/translations.zip ${BIN2C}
    )
endif()

# use a built-in vba-over.ini if no config file present
add_custom_command(
    OUTPUT ${VBAM_GENERATED_DIR}/wx/builtin-over.h
    COMMAND ${BIN2C} ${CMAKE_SOURCE_DIR}/src/vba-over.ini ${VBAM_GENERATED_DIR}/wx/builtin-over.h builtin_over
    DEPENDS ${CMAKE_SOURCE_DIR}/src/vba-over.ini ${BIN2C}
)

add_custom_command(
    OUTPUT ${VBAM_GENERATED_DIR}/wx/gb-builtin-over.h
    COMMAND ${BIN2C} ${CMAKE_SOURCE_DIR}/src/gb-over.ini ${VBAM_GENERATED_DIR}/wx/gb-builtin-over.h gb_builtin_over
    DEPENDS ${CMAKE_SOURCE_DIR}/src/gb-over.ini ${BIN2C}
)

set(VBAM_LOCALIZABLE_FILES ${VBAM_WX_COMMON} ${VBAM_LOCALIZABLE_WX_CONFIG_FILES})
list(APPEND VBAM_LOCALIZABLE_FILES
    audio/internal/dsound.cpp
    audio/internal/faudio.cpp
    audio/internal/xaudio2.cpp
    audio/internal/xaudio2_7.cpp
    audio/internal/xaudio2_9.cpp	
    autoupdater/autoupdater.h
    autoupdater/macos/autoupdater.cpp
    autoupdater/macos/sparkle-wrapper.h
    autoupdater/wxmsw/autoupdater.cpp
    autoupdater/wxmsw/winsparkle-rc.h
    autoupdater/wxmsw/winsparkle-wrapper.cpp
    autoupdater/wxmsw/winsparkle-wrapper.h
    autoupdater/wxsparkle/autoupdater.cpp
    widgets/dpi-support.cpp
    widgets/dpi-support-mac.mm
    ${CMAKE_SOURCE_DIR}/src/core/gba/gbaLink.cpp
)

if(APPLE)
    set(CMAKE_BUILD_WITH_INSTALL_RPATH ON)
    set(CMAKE_INSTALL_RPATH "@loader_path/../Frameworks")
endif()

# The online updater: wxSparkle (third_party/wxSparkle) on every platform,
# statically linked and built against the same wxWidgets as the application.
if(ENABLE_ONLINEUPDATES AND ENABLE_WXSPARKLE)
    if(RETRO68 AND ENABLE_LINK)
        # Retro68's libcurl networks through libmactcp, whose BSD socket
        # functions (socket, connect, select, ...) the bundled SFML's MacTCP
        # layer that the link uses defines too. That layer is a drop-in
        # replacement for libmactcp (third_party/sfml/src/SFML/Network/
        # MacTCP/include/mactcp-sockets.h), so libcurl networks through it
        # and libmactcp stays out of the link.
        set(WXSPARKLE_MACTCP_TARGET sfml-network)
    endif()

    # wxSparkle takes this instead of looking for wxWidgets itself.
    add_library(vbam-wxsparkle-wx INTERFACE)
    target_include_directories(vbam-wxsparkle-wx BEFORE INTERFACE ${wxWidgets_INCLUDE_DIRS})
    target_compile_definitions(vbam-wxsparkle-wx INTERFACE ${wxWidgets_DEFINITIONS})
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        target_compile_definitions(vbam-wxsparkle-wx INTERFACE ${wxWidgets_DEFINITIONS_DEBUG})
    endif()
    if(wxWidgets_CXX_FLAGS)
        set(_wxsparkle_wx_flags ${wxWidgets_CXX_FLAGS})
        list(FILTER _wxsparkle_wx_flags EXCLUDE REGEX "^-[ID]")
        target_compile_options(vbam-wxsparkle-wx INTERFACE ${_wxsparkle_wx_flags})
        unset(_wxsparkle_wx_flags)
    endif()
    target_link_libraries(vbam-wxsparkle-wx INTERFACE ${wxWidgets_LIBRARIES})

    set(WXSPARKLE_WX_TARGET      vbam-wxsparkle-wx)
    set(BUILD_SHARED_LIBS        OFF)
    set(WXSPARKLE_INSTALL        OFF)
    set(WXSPARKLE_BUILD_EXAMPLE  OFF)
    set(WXSPARKLE_BUILD_TOOL     OFF)
    set(WXSPARKLE_BUILD_TESTS    OFF)
    # The feed has EdDSA signatures or none; legacy DSA would need OpenSSL.
    set(WXSPARKLE_WITH_DSA       OFF)
    # Every port but Retro68's asks wxWidgets for net, which has wxWebRequest
    # where wxWidgets was built with it.
    if(NOT RETRO68)
        set(WXSPARKLE_WX_HAS_NET ON)
    endif()
    # Windows XP's Schannel has no TLS 1.2, so neither WinHTTP nor
    # wxWebRequest on it can reach anything: libcurl with OpenSSL and the
    # embedded CA certificates, on every Windows the XP build runs on.
    if(WINXP)
        set(WXSPARKLE_HTTP_BACKEND curl)
    endif()
    add_subdirectory(${CMAKE_SOURCE_DIR}/third_party/wxSparkle
                     ${CMAKE_BINARY_DIR}/third_party/wxSparkle EXCLUDE_FROM_ALL)

    # No LTO for wxSparkle under MinGW GCC. ui.cpp, like any file that uses
    # wx, carries its own copies of the inline wx code it uses -- wxHtmlWindow
    # instantiates wxScrolled<wxPanel>, wxHyperlinkCtrl brings
    # wxHyperlinkCtrlBase's vtable, and so on -- and so do the wx archives.
    # The linker keeps one of each, but GNU ld's PE backend only merges a
    # copy with one of its own kind: LTO bitcode presents its copies as
    # .gnu.linkonce.t.<name>, while wx, built without LTO, has COMDAT
    # .text$<name>. VBA-M's own objects get away with it because they come
    # before the wx archives on the link line, so theirs are seen first;
    # libwxsparkle.a comes after, and the XP link failed with 29 "multiple
    # definition" errors, one for each pair. Plain objects from wxSparkle are
    # COMDATs like wx's and merge with them. Clang and lld are not affected.
    #
    # wxsparkle_ed25519 too, although it is C and uses nothing of wx: its
    # objects go into the same archive, and with IPO off on wxsparkle CMake
    # archives it with plain ar and ranlib rather than gcc-ar, which cannot
    # index LTO bitcode ("plugin needed to handle lto object"). The link then
    # finds no ed25519_verify in libwxsparkle.a at all.
    if(MINGW AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        set_target_properties(wxsparkle wxsparkle_ed25519 PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF)
    endif()
    foreach(_wxsparkle_var WXSPARKLE_WX_TARGET WXSPARKLE_MACTCP_TARGET BUILD_SHARED_LIBS WXSPARKLE_INSTALL
            WXSPARKLE_BUILD_EXAMPLE WXSPARKLE_BUILD_TOOL WXSPARKLE_BUILD_TESTS WXSPARKLE_WITH_DSA
            WXSPARKLE_WX_HAS_NET WXSPARKLE_HTTP_BACKEND)
        unset(${_wxsparkle_var})
    endforeach()
    unset(_wxsparkle_var)

    target_sources(visualboyadvance-m PRIVATE
        autoupdater/autoupdater.h
        autoupdater/wxsparkle/autoupdater.cpp)
    target_link_libraries(visualboyadvance-m ${VBAM_WX_TLL_SCOPE} wxSparkle::wxsparkle)
    target_compile_definitions(visualboyadvance-m PRIVATE VBAM_WXSPARKLE)

    # In-place updates (autoupdater/wxsparkle/inplace-update.h): the update
    # replaces this installation and restarts it instead of opening the zip.
    if(WIN32)
        target_sources(visualboyadvance-m PRIVATE
            autoupdater/wxsparkle/inplace-update.h
            autoupdater/wxsparkle/inplace-update-win.cpp)
        target_compile_definitions(visualboyadvance-m PRIVATE VBAM_INPLACE_UPDATE)
    elseif(APPLE AND NOT RETRO68)
        target_sources(visualboyadvance-m PRIVATE
            autoupdater/wxsparkle/inplace-update.h
            autoupdater/wxsparkle/inplace-update-mac.mm)
        target_compile_definitions(visualboyadvance-m PRIVATE VBAM_INPLACE_UPDATE)

        # The sandboxed app cannot write its own bundle: this unsandboxed
        # helper does, from Contents/Helpers (codesign_app signs it without
        # the app's entitlements).
        add_executable(vbam-updater MACOSX_BUNDLE autoupdater/wxsparkle/vbam-updater.m)
        set_target_properties(vbam-updater PROPERTIES
            MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/autoupdater/wxsparkle/vbam-updater-Info.plist.in
            MACOSX_BUNDLE_SHORT_VERSION_STRING "${VBAM_VERSION}"
            MACOSX_BUNDLE_BUNDLE_VERSION "${VBAM_VERSION}"
            RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/helpers)
        target_compile_options(vbam-updater PRIVATE -fobjc-arc)
        target_link_libraries(vbam-updater PRIVATE "-framework Foundation" "-framework CoreServices")
        add_dependencies(visualboyadvance-m vbam-updater)
        add_custom_command(TARGET visualboyadvance-m POST_BUILD
            COMMAND rm -rf ${CMAKE_BINARY_DIR}/visualboyadvance-m.app/Contents/Helpers/vbam-updater.app
            COMMAND mkdir -p ${CMAKE_BINARY_DIR}/visualboyadvance-m.app/Contents/Helpers
            COMMAND cp -R $<TARGET_BUNDLE_DIR:vbam-updater> ${CMAKE_BINARY_DIR}/visualboyadvance-m.app/Contents/Helpers/
            VERBATIM)
    endif()

    if(ANDROID)
        # wxSparkle opens the downloaded APK with wxLaunchDefaultApplication(),
        # which on wxQt is QDesktopServices::openUrl(): Qt turns the file in
        # its TMPDIR (the cache directory, added to the qtprovider paths in
        # android/res/xml/qtprovider_paths.xml) into a content:// URI and sends
        # ACTION_VIEW, and the package installer only takes that from an app
        # holding this permission. INTERNET comes with Qt Core.
        qt_add_android_permission(visualboyadvance-m
            NAME android.permission.REQUEST_INSTALL_PACKAGES)
    endif()

    # Which builds the updater offers: "stable" (appcast.xml) or "nightly"
    # (this platform's newest file on nightly.visualboyadvance-m.org, where
    # there is one: Windows, macOS, Android). Empty: nightly for a nightly
    # build (NIGHTLY_BUILD, which the nightly builders pass), stable otherwise.
    set(UPDATER_CHANNEL "" CACHE STRING "Online update channel: stable, nightly or empty (by NIGHTLY_BUILD)")
    set(UPDATER_NIGHTLY_GRACE_HOURS 12 CACHE STRING
        "Hours after its build time a nightly's own file may appear on the nightly server")
    set(_updater_channel "${UPDATER_CHANNEL}")
    if(NOT _updater_channel)
        if(NIGHTLY_BUILD)
            set(_updater_channel nightly)
        else()
            set(_updater_channel stable)
        endif()
    endif()
    if(_updater_channel STREQUAL "nightly")
        # The nightly server's listing has no versions, only dates: the build
        # time (UTC; SOURCE_DATE_EPOCH if set) stands for this build's file
        # until the updater installs one. It is taken at configure time,
        # which a new commit triggers, and only this file is rebuilt when it
        # changes.
        string(TIMESTAMP _updater_build_time "%s" UTC)
        math(EXPR _updater_grace "${UPDATER_NIGHTLY_GRACE_HOURS} * 3600")
        set_property(SOURCE autoupdater/wxsparkle/autoupdater.cpp APPEND PROPERTY COMPILE_DEFINITIONS
            VBAM_UPDATER_NIGHTLY
            VBAM_UPDATER_BUILD_TIME=${_updater_build_time}
            VBAM_UPDATER_NIGHTLY_GRACE=${_updater_grace})
        unset(_updater_build_time)
        unset(_updater_grace)
    elseif(NOT _updater_channel STREQUAL "stable")
        message(FATAL_ERROR "UPDATER_CHANNEL must be stable, nightly or empty, not '${UPDATER_CHANNEL}'")
    endif()
    message(STATUS "Online updater channel: ${_updater_channel}")
    unset(_updater_channel)

    # Base64 EdDSA public key (winsparkle-tool generate-key) that the update
    # files must be signed with; empty accepts unsigned feeds, as before.
    set(UPDATER_EDDSA_PUBLIC_KEY "" CACHE STRING "EdDSA public key for verifying online updates")
    if(UPDATER_EDDSA_PUBLIC_KEY)
        target_compile_definitions(visualboyadvance-m PRIVATE
            "VBAM_UPDATER_EDDSA_PUBLIC_KEY=\"${UPDATER_EDDSA_PUBLIC_KEY}\"")
    endif()
endif()

if(WIN32 AND (X86_64 OR ARM64 OR X86) AND ENABLE_ONLINEUPDATES AND NOT ENABLE_WXSPARKLE)
    if(NOT DEFINED WINSPARKLE_BIN_RELEASE_DIR)
        set(WINSPARKLE_BIN_RELEASE_DIR ${CMAKE_SOURCE_DIR}/win32-deps/WinSparkle-0.9.1)
    endif()

    target_include_directories(
        visualboyadvance-m
        PRIVATE ${WINSPARKLE_BIN_RELEASE_DIR}/include
    )

    if(X86_64 AND MINGW)
        set(WINSPARKLE_DLL ${WINSPARKLE_BIN_RELEASE_DIR}/mingw/x86_64/WinSparkle.dll)
    elseif(X86 AND MINGW)
        set(WINSPARKLE_DLL ${WINSPARKLE_BIN_RELEASE_DIR}/mingw/i686/WinSparkle.dll)
    elseif(X86_64)
        set(WINSPARKLE_DLL ${WINSPARKLE_BIN_RELEASE_DIR}/x64/Release/WinSparkle.dll)
    elseif(ARM64)
        set(WINSPARKLE_DLL ${WINSPARKLE_BIN_RELEASE_DIR}/ARM64/Release/WinSparkle.dll)
    elseif(X86)
        set(WINSPARKLE_DLL ${WINSPARKLE_BIN_RELEASE_DIR}/Release/WinSparkle.dll)
    endif()

    target_sources(visualboyadvance-m PRIVATE
        autoupdater/wxmsw/autoupdater.cpp
        autoupdater/wxmsw/winsparkle-rc.h
        autoupdater/wxmsw/winsparkle-wrapper.cpp
        autoupdater/wxmsw/winsparkle-wrapper.h)

    configure_file(autoupdater/wxmsw/winsparkle-path.h.in ${CMAKE_SOURCE_DIR}/src/wx/winsparkle-path.h)
endif()

if(APPLE AND ENABLE_ONLINEUPDATES AND NOT ENABLE_WXSPARKLE)
    include(FetchContent)
    FetchContent_Declare(Sparkle
        URL "https://github.com/andyvand/Sparkle/releases/download/Release/Sparkle-2.7.1-MacOSX10.10.tar.xz"
        URL_HASH SHA256=2d2419118c2ee8fe6e740a953b74cfa3b367606e4bab3fe0ab63332a5324ac5f
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(Sparkle)

    target_sources(visualboyadvance-m PRIVATE
        autoupdater/autoupdater.h
        autoupdater/macos/autoupdater.cpp
        autoupdater/macos/sparkle-wrapper.h
        autoupdater/macos/sparkle-wrapper.mm)

    find_library(SPARKLE_FRAMEWORK
        NAMES Sparkle
        HINTS ${sparkle_SOURCE_DIR}
    )
    find_path(SPARKLE_INCLUDE_DIR Sparkle.h HINTS ${SPARKLE_FRAMEWORK}/Headers)
    target_include_directories(
        visualboyadvance-m
        PRIVATE ${SPARKLE_INCLUDE_DIR}
    )

    set(APPCAST_URL "https://data.visualboyadvance-m.org/appcast.xml")
    set(CCS1 rm -rf ${CMAKE_BINARY_DIR}/visualboyadvance-m.app/Contents/Frameworks/Sparkle.framework)
    set(CCS2 mkdir -p ${CMAKE_BINARY_DIR}/visualboyadvance-m.app/Contents/Frameworks)
    # The following commands *should* be run to make sure Sparkle is not going
    # to bug randomly.
    set(CCS3 cp -a ${SPARKLE_FRAMEWORK} ${CMAKE_BINARY_DIR}/visualboyadvance-m.app/Contents/Frameworks/Sparkle.framework)
    set(CCS6 defaults write ${CMAKE_BINARY_DIR}/visualboyadvance-m.app/Contents/Info.plist SUEnableAutomaticChecks -bool YES)
    #set(CCS7 defaults write ${CMAKE_BINARY_DIR}/visualboyadvance-m.app/Contents/Info.plist SUPublicEDKey -string "${PUBLIC_KEY}")
    set(CCS8 defaults write ${CMAKE_BINARY_DIR}/visualboyadvance-m.app/Contents/Info.plist SUFeedURL -string "${APPCAST_URL}")
    # Sparkle 2 needs its Installer Launcher XPC service when the app is
    # sandboxed (the mach-lookup exceptions for the installer connection
    # are in visualboyadvance-m.entitlements).
    if(ENABLE_MAC_SANDBOX)
        set(CCS9 defaults write ${CMAKE_BINARY_DIR}/visualboyadvance-m.app/Contents/Info.plist SUEnableInstallerLauncherService -bool YES)
    else()
        set(CCS9 true)
    endif()
    add_custom_command(TARGET visualboyadvance-m POST_BUILD
        COMMAND ${CCS1}
        COMMAND ${CCS2}
        COMMAND ${CCS3}
        COMMAND ${CCS6}
        #COMMAND ${CCS7}
        COMMAND ${CCS8}
        COMMAND ${CCS9}
    )

    TARGET_LINK_LIBRARIES(visualboyadvance-m $<LINK_LIBRARY:WEAK_FRAMEWORK,${SPARKLE_FRAMEWORK}>)
endif()

if(NOT WIN32 AND NOT APPLE)
    install(FILES     ${CMAKE_CURRENT_SOURCE_DIR}/visualboyadvance-m.desktop      DESTINATION share/applications)
    install(FILES     ${CMAKE_CURRENT_SOURCE_DIR}/visualboyadvance-m.metainfo.xml DESTINATION share/metainfo)
    install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/icons/sizes/                    DESTINATION share/icons/hicolor)
endif()

# Update the gettext pot source.
# Do this automatically instead of manually to make sure we don't forget to update.
add_custom_target(
    vbam-wx-xrc-strings
    COMMAND ${CMAKE_COMMAND}
        -E env
        "PATH=$ENV{PATH}"
        ${WXRC}
        -g ${VBAM_XRC_FILES}
        -o ${CMAKE_BINARY_DIR}/wx-xrc-strings.h
    BYPRODUCTS
        ${CMAKE_BINARY_DIR}/wx-xrc-strings.h
    WORKING_DIRECTORY
        ${CMAKE_CURRENT_SOURCE_DIR}
    DEPENDS
        ${VBAM_XRC_FILES}
)

add_custom_target(
    vbam-wx-pot
    COMMAND ${XGETTEXT}
        -k_ -kN_ 
        --from-code=UTF-8
        -o ${CMAKE_BINARY_DIR}/wxvbam.pot
        ${VBAM_LOCALIZABLE_FILES} ${CMAKE_BINARY_DIR}/wx-xrc-strings.h
    BYPRODUCTS
        ${CMAKE_BINARY_DIR}/wxvbam.pot
    DEPENDS
        ${VBAM_LOCALIZABLE_FILES} ${CMAKE_BINARY_DIR}/wx-xrc-strings.h
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
)

add_custom_command(
    TARGET vbam-wx-pot
    POST_BUILD
    COMMAND ${CMAKE_COMMAND}
        -DSRC_DIR=${CMAKE_SOURCE_DIR}/po/wxvbam
        -DBIN_DIR=${CMAKE_BINARY_DIR}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/check-pot-updated.cmake
)

find_program(GPG_PROGRAM gpg)
if(GPG_PROGRAM)
    execute_process(
        COMMAND ${GPG_PROGRAM} -k
        OUTPUT_VARIABLE GPG_KEYS
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
endif()

# Strip the binary at $path (relative to CMAKE_BINARY_DIR) in optimized
# builds. Keyed off the build type rather than UPSTREAM_RELEASE: a static link
# against distro-supplied libraries inherits their debug info, which can dwarf
# our own code -- a MinGW cross build against Fedora's wxWidgets is ~250MB
# unstripped and ~23MB stripped.
function(vbam_strip_release_binary path)
    # Retro68's linker output is Mac code resources (68k) or XCOFF on its way
    # to PEF, which the Rez/MakePEF steps package, not a binary to strip.
    if(MSVC OR RETRO68 OR NOT CMAKE_BUILD_TYPE MATCHES "^(Release|MinSizeRel)$")
        return()
    endif()

    # CMAKE_STRIP is the toolchain's strip. A bare find_program() finds the host
    # one, which need not understand the target's object format when cross
    # compiling, so only fall back to it.
    set(strip_program "${CMAKE_STRIP}")
    if(NOT strip_program)
        find_program(strip_program strip)
    endif()

    if(strip_program)
        add_custom_command(
            TARGET visualboyadvance-m
            POST_BUILD
            COMMAND "${strip_program}" "${path}"
            WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
        )
    endif()
endfunction()

# Nothing in an XP build may import an API that XP has not got.
#
# A static import of a missing function stops the binary loading at all rather
# than failing when it is called, so this is not a runtime problem to find
# later: the emulator dies on startup with nothing to say. libusb came in
# through SDL3's libusb feature and imported CancelIoEx and three condition
# variable calls that way, and finding it meant disassembling the import table.
#
# Nothing in this tree can call one of these -- the XP build compiles at
# _WIN32_WINNT=0x0501, where they are not declared -- so what this catches is a
# dependency built against a newer baseline, which is the only way they arrive.
#
# Before the signing and zipping below, so a binary that cannot start is not
# signed and not published.
if(WINXP)
    add_custom_command(
        TARGET visualboyadvance-m
        POST_BUILD
        COMMAND ${CMAKE_COMMAND}
                -DEXE=$<TARGET_FILE:visualboyadvance-m>
                -DFORBIDDEN=${CMAKE_SOURCE_DIR}/cmake/xp-forbidden-imports.txt
                -DEXTRA=${CMAKE_SOURCE_DIR}/cmake/xp-forbidden-imports-extra.txt
                -DOBJDUMP=${CMAKE_OBJDUMP}
                -P ${CMAKE_SOURCE_DIR}/cmake/CheckXPImports.cmake
        VERBATIM
    )
endif()

# Before the signing and zipping below: stripping invalidates a signature, and
# the zip is what gets published. POST_BUILD commands run in the order they are
# added, and with the strip last the published archive held the unstripped
# binary -- 199,765,188 bytes rather than 79,368,704 in the XP nightly.
if(WIN32)
    vbam_strip_release_binary(visualboyadvance-m.exe)
    if(TARGET vbam-link-host)
        vbam_strip_release_binary(vbam-link-host.exe)
        # The release zip carries the button press link's helper beside the
        # executable.
        set(_vbam_link_host_exe vbam-link-host.exe)
    endif()
endif()

if(UPSTREAM_RELEASE AND WIN32)
    set(home "$ENV{HOME}")

    if(NOT home OR ((MSVC OR NOT CMAKE_CROSSCOMPILING) AND NOT DEFINED ENV{MSYSTEM_PREFIX}))
        set(home "$ENV{USERPROFILE}")
    endif()

    # rewrite backslashes to slashes, needed for msys osslsigncode
    string(REGEX REPLACE "\\\\" "/" home "${home}")

    set(cert               "${home}/.codesign/windows_comodo.pkcs12")
    set(cert_password_file "${home}/.codesign/windows_comodo.pkcs12.password")

    if(EXISTS "${cert}" AND EXISTS "${cert_password_file}")
        file(STRINGS "${cert_password_file}" cert_password)

        find_program(OSSLSIGNCODE_PROGRAM osslsigncode)
        find_program(SIGNTOOL_PROGRAM     signtool)

        if(OSSLSIGNCODE_PROGRAM)
            add_custom_command(
                TARGET visualboyadvance-m
                POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E rename visualboyadvance-m.exe visualboyadvance-m-unsigned.exe
                COMMAND ${OSSLSIGNCODE_PROGRAM} sign -pkcs12 ${cert} -pass "${cert_password}" -t http://timestamp.digicert.com -n visualboyadvance-m -i https://github.com/visualboyadvance-m/visualboyadvance-m -in visualboyadvance-m-unsigned.exe -out visualboyadvance-m.exe
                WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
                )
            if(_vbam_link_host_exe)
                add_custom_command(
                    TARGET visualboyadvance-m
                    POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E rename vbam-link-host.exe vbam-link-host-unsigned.exe
                    COMMAND ${OSSLSIGNCODE_PROGRAM} sign -pkcs12 ${cert} -pass "${cert_password}" -t http://timestamp.digicert.com -n vbam-link-host -i https://github.com/visualboyadvance-m/visualboyadvance-m -in vbam-link-host-unsigned.exe -out vbam-link-host.exe
                    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
                    )
            endif()
        elseif(SIGNTOOL_PROGRAM)
            add_custom_command(
                TARGET visualboyadvance-m
                POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy visualboyadvance-m.exe visualboyadvance-m-unsigned.exe
                COMMAND ${SIGNTOOL_PROGRAM} sign /f ${cert} /fd certHash /td certHash /p "${cert_password}" /tr http://timestamp.digicert.com /du https://github.com/visualboyadvance-m/visualboyadvance-m /a visualboyadvance-m.exe
                WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
                )
            if(_vbam_link_host_exe)
                add_custom_command(
                    TARGET visualboyadvance-m
                    POST_BUILD
                    COMMAND ${SIGNTOOL_PROGRAM} sign /f ${cert} /fd certHash /td certHash /p "${cert_password}" /tr http://timestamp.digicert.com /du https://github.com/visualboyadvance-m/visualboyadvance-m /a vbam-link-host.exe
                    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
                    )
            endif()
        endif()
    endif()

    if(CMAKE_BUILD_TYPE STREQUAL Debug)
        set(exezip visualboyadvance-m-Win-${ARCH_NAME}-debug${ZIP_SUFFIX}.zip)
    else()
        set(exezip visualboyadvance-m-Win-${ARCH_NAME}${ZIP_SUFFIX}.zip)
    endif()

    unset(pdb_file)

    if(MSVC AND CMAKE_BUILD_TYPE MATCHES "^(Debug|RelWithDebInfo)$")
        set(pdb_file visualboyadvance-m.pdb)
    endif()

    add_custom_command(
        TARGET visualboyadvance-m
        POST_BUILD
        COMMAND ${ZIP_PROGRAM} -9 ${exezip} visualboyadvance-m.exe ${_vbam_link_host_exe} ${pdb_file}
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    )

    if(GPG_SIGNATURES AND GPG_KEYS)
        add_custom_command(
            OUTPUT ${CMAKE_BINARY_DIR}/translations.zip.asc
            COMMAND ${CMAKE_COMMAND} -E remove ${CMAKE_BINARY_DIR}/translations.zip.asc
#            COMMAND ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_SOURCE_DIR}/interactive-pause.cmake
            COMMAND ${GPG_PROGRAM} --detach-sign -a ${CMAKE_BINARY_DIR}/translations.zip
            DEPENDS ${CMAKE_BINARY_DIR}/translations.zip
        )

        add_custom_target(translations-zip-sig DEPENDS ${CMAKE_BINARY_DIR}/translations.zip.asc)

        add_dependencies(translations-zip translations-zip-sig)

        add_custom_command(
            TARGET visualboyadvance-m
            POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E remove ${exezip}.asc
#            COMMAND ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_SOURCE_DIR}/interactive-pause.cmake
            COMMAND ${GPG_PROGRAM} --detach-sign -a ${exezip}
            WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
        )
    endif()

endif()


# Bundle dylibs and relink them for releasing .app, but only in Release mode, also install translations into the .app.
if(APPLE)
    # This should set ROM file types correctly.
    set(MACOSX_BUNDLE_ICON_FILE ${VBAM_ICON})
    set_property(TARGET visualboyadvance-m APPEND PROPERTY MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/wxplist.in)
    set_source_files_properties(${VBAM_ICON_PATH} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)

    if(ENABLE_MAC_SANDBOX)
        # Container migration manifest: on the first sandboxed launch macOS
        # moves the unsandboxed build's config dir into the new container.
        target_sources(visualboyadvance-m PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/container-migration.plist)
        set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/container-migration.plist PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    endif()

    if(BUNDLE_DYLIBS AND CMAKE_BUILD_TYPE MATCHES "^(Release|MinSizeRel)$")
        add_custom_command(
            TARGET visualboyadvance-m POST_BUILD
            COMMAND bash ${CMAKE_SOURCE_DIR}/tools/macOS/third_party_libs_tool ./visualboyadvance-m.app
            WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        )
    endif()

    add_custom_command(
        TARGET visualboyadvance-m POST_BUILD
        COMMAND ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_SOURCE_DIR}/mac-translations.cmake
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    )

    set(ver ${VBAM_VERSION})

    if(NOT VBAM_VERSION_RELEASE)
        set(ver "${ver}-${VBAM_REVISION}")
    endif()

    add_custom_command(
        TARGET visualboyadvance-m POST_BUILD
        COMMAND defaults write ${CMAKE_BINARY_DIR}/visualboyadvance-m.app/Contents/Info.plist CFBundleIdentifier         -string "com.visualboyadvance-m.visualboyadvance-m"
        COMMAND defaults write ${CMAKE_BINARY_DIR}/visualboyadvance-m.app/Contents/Info.plist NSHumanReadableCopyright   -string "Copyright © 1999-2003 Forgotten, copyright © 2004-2006 VBA development team, copyright © 2007-2020 VBA-M development team"
        COMMAND defaults write ${CMAKE_BINARY_DIR}/visualboyadvance-m.app/Contents/Info.plist CFBundleName               -string "VisualBoyAdvance-M"
        COMMAND defaults write ${CMAKE_BINARY_DIR}/visualboyadvance-m.app/Contents/Info.plist CFBundleGetInfoString      -string "VisualBoyAdvance-M ${ver}"
        COMMAND defaults write ${CMAKE_BINARY_DIR}/visualboyadvance-m.app/Contents/Info.plist CFBundleVersion            -string "${ver}"
        COMMAND defaults write ${CMAKE_BINARY_DIR}/visualboyadvance-m.app/Contents/Info.plist CFBundleShortVersionString -string "${ver}"
        COMMAND defaults write ${CMAKE_BINARY_DIR}/visualboyadvance-m.app/Contents/Info.plist CFBundleLongVersionString -string "${ver}"
        COMMAND plutil -convert xml1 ${CMAKE_BINARY_DIR}/visualboyadvance-m.app/Contents/Info.plist
    )
endif()

# Between bundle assembly and codesigning: stripping invalidates a signature,
# and POST_BUILD commands run in the order they are added.
# The button press link's helper (src/linkhost) goes beside the app's
# executable, where the link dialog looks for it; codesign_app signs it.
if(APPLE AND TARGET vbam-link-host)
    add_dependencies(visualboyadvance-m vbam-link-host)
    add_custom_command(TARGET visualboyadvance-m POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:vbam-link-host>
            ${CMAKE_BINARY_DIR}/visualboyadvance-m.app/Contents/MacOS/
        VERBATIM)
    vbam_strip_release_binary(visualboyadvance-m.app/Contents/MacOS/vbam-link-host)
elseif(TARGET vbam-link-host)
    add_dependencies(visualboyadvance-m vbam-link-host)
endif()

if(APPLE)
    vbam_strip_release_binary(visualboyadvance-m.app/Contents/MacOS/visualboyadvance-m)
endif()

# Code signing. tools/macOS/codesign_app signs the nested code (bundled
# dylibs, Sparkle.framework and its XPC services) first and the app bundle
# last, with the App Sandbox entitlements attached to the app only -- which
# `codesign --deep` cannot do (it would put the entitlements on every nested
# item and skips loose dylibs). Release builds sign with the Developer ID
# identity and the hardened runtime; other builds get an ad-hoc signature,
# which is all the sandbox needs to be enforced locally.
if(APPLE AND (UPSTREAM_RELEASE OR ENABLE_MAC_SANDBOX))
    if(UPSTREAM_RELEASE)
        set(VBAM_CODESIGN_IDENTITY "Developer ID Application")
        set(VBAM_CODESIGN_FLAGS --hardened)
    else()
        set(VBAM_CODESIGN_IDENTITY "-")
        set(VBAM_CODESIGN_FLAGS)
    endif()

    if(ENABLE_MAC_SANDBOX)
        list(APPEND VBAM_CODESIGN_FLAGS --entitlements ${CMAKE_CURRENT_SOURCE_DIR}/visualboyadvance-m.entitlements)
        list(APPEND VBAM_CODESIGN_FLAGS --helper-entitlements ${CMAKE_SOURCE_DIR}/src/linkhost/vbam-link-host.entitlements)
    endif()

    add_custom_command(
        TARGET visualboyadvance-m
        POST_BUILD
        COMMAND sh ${CMAKE_SOURCE_DIR}/tools/macOS/codesign_app ${VBAM_CODESIGN_FLAGS} ${VBAM_CODESIGN_IDENTITY} ./visualboyadvance-m.app
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
        VERBATIM
    )
endif()

if(APPLE AND UPSTREAM_RELEASE)
    # Zip, notarize, staple to the .app and zip again

    if(CMAKE_BUILD_TYPE STREQUAL Debug)
        set(appzip visualboyadvance-m-Mac-${ARCH_NAME}-debug${ZIP_SUFFIX}.zip)
    else()
        set(appzip visualboyadvance-m-Mac-${ARCH_NAME}${ZIP_SUFFIX}.zip)
    endif()

    add_custom_command(
        TARGET visualboyadvance-m
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E remove ${appzip}
        COMMAND ${ZIP_PROGRAM} -9yr ${appzip} ./visualboyadvance-m.app
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    )

    add_custom_command(
        TARGET visualboyadvance-m
        POST_BUILD
        COMMAND xcrun notarytool submit ${appzip} --keychain-profile AC_PASSWORD --wait
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    )

    add_custom_command(
        TARGET visualboyadvance-m
        POST_BUILD
        COMMAND xcrun stapler staple ./visualboyadvance-m.app
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    )

    add_custom_command(
        TARGET visualboyadvance-m
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E remove ${appzip}
        COMMAND ${ZIP_PROGRAM} -9yr ${appzip} ./visualboyadvance-m.app
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    )

    if(GPG_KEYS)
        add_custom_command(
            TARGET visualboyadvance-m
            POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E remove ${appzip}.asc
            COMMAND ${GPG_PROGRAM} --detach-sign -a ${appzip}
            WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
        )
    endif()
endif()

# Classic Mac OS (Retro68): the linked code becomes a Mac application with
# the VBA-M icon and the Finder and Process Manager resources, as
# VisualBoyAdvance-M.bin (MacBinary), .APPL and .dsk (an HFS disk image).
if(RETRO68 AND NOT COMPILE_ONLY)
    target_sources(visualboyadvance-m PRIVATE
        retro68/posix-compat.cpp
        retro68/malloc.c
        retro68/printf-c99.cpp
        retro68/open-retry.cpp
        retro68/quickdraw-blit.cpp
        retro68/quickdraw-panel.cpp
        retro68/sdl-panel.cpp
    )

    # newlib's printf workers go through retro68/printf-c99.cpp, which gives
    # them the C99 length modifiers (%zu) this newlib was built without. On the
    # PowerPC (XCOFF) calls go to the dotted code symbols, so those are wrapped.
    if(PPC32)
        set(_printf_prefix ".")
    else()
        set(_printf_prefix "")
    endif()
    # retro68/open-retry.cpp retries creating a file once (_open_r).
    foreach(_printf_fn _svfprintf_r _vfprintf_r _svfwprintf_r _vfwprintf_r vfprintf vfwprintf _open_r)
        target_link_options(visualboyadvance-m PRIVATE "-Wl,--wrap=${_printf_prefix}${_printf_fn}")
    endforeach()

    # The 'vers' resources. A version's major number is one BCD byte, its
    # minor and bug-fix numbers a nibble each.
    string(REGEX MATCH "^([0-9]+)\\.([0-9]+)\\.?([0-9]*)" _vbam_vers "${VBAM_VERSION}")
    set(_vbam_major "${CMAKE_MATCH_1}")
    set(_vbam_minor "${CMAKE_MATCH_2}")
    set(_vbam_bugfix "${CMAKE_MATCH_3}")
    if(NOT _vbam_bugfix)
        set(_vbam_bugfix 0)
    endif()
    math(EXPR _vbam_major_bcd "((${_vbam_major} / 10) % 10) * 16 + ${_vbam_major} % 10")
    math(EXPR _vbam_minor_nibbles "(${_vbam_minor} % 16) * 16 + ${_vbam_bugfix} % 16")
    math(EXPR VBAM_VERS_MAJOR "${_vbam_major_bcd}" OUTPUT_FORMAT HEXADECIMAL)
    math(EXPR VBAM_VERS_MINOR "${_vbam_minor_nibbles}" OUTPUT_FORMAT HEXADECIMAL)
    if(VBAM_VERSION_RELEASE)
        set(VBAM_VERS_STAGE release)
    else()
        set(VBAM_VERS_STAGE development)
    endif()
    set(VBAM_VERS_SHORT "${VBAM_VERSION}")
    configure_file(retro68/vbam-version.r.in
        "${CMAKE_CURRENT_BINARY_DIR}/retro68/vbam-version.r" @ONLY)

    include(Retro68Application)
    vbam_retro68_application(visualboyadvance-m
        NAME "VisualBoyAdvance-M"
        CREATOR VBAM
        RESOURCES retro68/visualboyadvance-m.r
        REZ_INCLUDES
            "${CMAKE_CURRENT_SOURCE_DIR}/retro68"
            "${CMAKE_CURRENT_BINARY_DIR}/retro68"
    )
endif()

if(NOT WIN32 AND NOT APPLE)
    # $<TARGET_FILE:...> rather than a bare name: on Android the target is a
    # MODULE library under src/wx/ (libvisualboyadvance-m_<abi>.so), not an
    # executable at the top of the build tree.
    vbam_strip_release_binary($<TARGET_FILE:visualboyadvance-m>)
endif()

# On Android the deliverable is an APK produced by androiddeployqt (the target
# is a MODULE library, not an installable executable/bundle), so skip the
# desktop install rules entirely. The Retro68 application is packaged above,
# and its install prefix is the toolchain's sysroot.
if(NOT ANDROID AND NOT RETRO68)
    install(
        TARGETS visualboyadvance-m
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        BUNDLE  DESTINATION ${CMAKE_INSTALL_BINDIR}
    )

    # Installation scripts.
    install(
        PROGRAMS ${PROJECT_BINARY_DIR}/visualboyadvance-m${CMAKE_EXECUTABLE_SUFFIX}
        DESTINATION ${CMAKE_INSTALL_BINDIR}
    )
    install(
        FILES ${CMAKE_SOURCE_DIR}/src/vba-over.ini
        DESTINATION ${CMAKE_INSTALL_DATADIR}/vbam
    )

    if (UNIX)
        install(FILES ${CMAKE_CURRENT_LIST_DIR}/visualboyadvance-m.6 DESTINATION ${CMAKE_INSTALL_MANDIR}/man6)
    endif()
endif()

# PowerPC branches (bl) reach +-32 MB, and the RetroPPC application's code is
# bigger than that (over 40 MB with FFmpeg and the online updater). For a
# call that is out of reach Retro68's linker makes an @FIX stub, which it
# builds against the wrong TOC offset: the call then jumps through a garbage
# transition vector (SheepShaver: "EMUL_OP called with bogus selector").
# -mlongcall makes every call to another function an inline load of its
# transition vector from the TOC and a bctrl, which reaches anywhere and
# needs no stub. It is for the code that has such calls -- the GUI, near the
# start, calls the Toolbox import glue the linker puts at the very end; SFML
# and wxSparkle, linked late, call template code placed near the start --
# and costs a few cycles a call, so the emulator core and the filters keep
# direct calls. cmake/Retro68CheckFixStubs.cmake fails the build if an @FIX
# stub turns up anyway.
if(RETRO68 AND PPC32)
    foreach(_vbam_longcall_target
            visualboyadvance-m vbam-wx-config vbam-wx-widgets
            sfml-network sfml-system wxsparkle)
        if(TARGET ${_vbam_longcall_target})
            target_compile_options(${_vbam_longcall_target} PRIVATE -mlongcall)
        endif()
    endforeach()
    unset(_vbam_longcall_target)
endif()
