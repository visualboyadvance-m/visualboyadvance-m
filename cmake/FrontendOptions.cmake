# Frontend selection, and the predicates used to gate dependency probes on it.
#
# This file is included twice: once from the top-level CMakeLists.txt before
# Set-Toolchain-vcpkg.cmake, and once from Options.cmake. include_guard()
# makes the second include a no-op.
#
# The frontend options cannot live in Options.cmake with the rest of them: the
# vcpkg dependency lists are built - and vcpkg is bootstrapped and told what to
# install - before project(), which is long before Options.cmake runs. Since
# every dependency should only be installed and probed for when a frontend that
# actually uses it is being built, the selection has to be known this early.

include_guard(GLOBAL)

option(TRANSLATIONS_ONLY "Build only the translations.zip" OFF)

if(TRANSLATIONS_ONLY)
    set(VBAM_BUILD_DEFAULT OFF)
else()
    set(VBAM_BUILD_DEFAULT ON)
endif()

# On the first include we run before project(), so the usual platform
# variables are either unset or describe the host rather than the target:
# CMake pre-defines WIN32/APPLE from the host, and ANDROID comes from the NDK
# toolchain file, which has not been loaded yet. The vcpkg triplet, the
# toolchain file name and an explicitly passed CMAKE_SYSTEM_NAME are the only
# things that name the target this early, so consult those too. This only
# affects the *defaults* of the options below; both includes see the same
# values because option() takes the cached value on the second pass.
set(VBAM_TARGET_ANDROID OFF)
set(VBAM_TARGET_WIN32   ${WIN32})
set(VBAM_TARGET_APPLE   ${APPLE})
set(VBAM_TARGET_WINXP   OFF)

# Classic Mac OS (System 7 to Mac OS 9) through the Retro68 toolchain: 68k
# (Retro68) or PowerPC CFM/PEF (RetroPPC). There are no preemptive threads,
# no OpenGL, no sockets and no clipboard there; the wx port is the frontend,
# on the wxRetro68 (wxUniversal + QuickDraw) port, with SDL3 for sound.
set(VBAM_TARGET_RETRO68 OFF)
if(CMAKE_SYSTEM_NAME MATCHES "^Retro(68|PPC)$"
        OR CMAKE_TOOLCHAIN_FILE MATCHES "retro(68|ppc)\\.toolchain\\.cmake$")
    set(VBAM_TARGET_RETRO68 ON)
endif()

if(ANDROID OR CMAKE_SYSTEM_NAME STREQUAL "Android"
        OR VCPKG_TARGET_TRIPLET MATCHES "-android$")
    set(VBAM_TARGET_ANDROID ON)
    set(VBAM_TARGET_WIN32   OFF)
    set(VBAM_TARGET_APPLE   OFF)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Windows"
        OR VCPKG_TARGET_TRIPLET MATCHES "-(windows|mingw|uwp)"
        OR CMAKE_TOOLCHAIN_FILE MATCHES "[Mm]in[Gg][Ww]|mxe")
    set(VBAM_TARGET_WIN32 ON)
    set(VBAM_TARGET_APPLE OFF)

    # 32 bit Windows built with MinGW, which is the one configuration
    # Architecture.cmake later sets WINXP for. Derived here as well because the
    # vcpkg dependency list is settled before project(), where there is no
    # compiler to ask about pointer size -- only the triplet, as above.
    if(VCPKG_TARGET_TRIPLET MATCHES "^x86-mingw")
        set(VBAM_TARGET_WINXP ON)
    endif()
elseif(CMAKE_SYSTEM_NAME MATCHES "Darwin|iOS"
        OR VCPKG_TARGET_TRIPLET MATCHES "-(osx|ios)")
    set(VBAM_TARGET_WIN32 OFF)
    set(VBAM_TARGET_APPLE ON)
endif()

# The SDL port is a secondary frontend: on Windows and macOS the wx port is
# the deliverable, and on Android it is the wxQt app.
set(ENABLE_SDL_DEFAULT ${VBAM_BUILD_DEFAULT})

if(VBAM_TARGET_WIN32 OR VBAM_TARGET_APPLE OR VBAM_TARGET_ANDROID
        OR VBAM_TARGET_RETRO68)
    set(ENABLE_SDL_DEFAULT OFF)
endif()

# A libretro core is a shared library, which Retro68 cannot make.
set(ENABLE_LIBRETRO_DEFAULT ${VBAM_BUILD_DEFAULT})
if(VBAM_TARGET_RETRO68)
    set(ENABLE_LIBRETRO_DEFAULT OFF)
endif()

option(ENABLE_WX       "Build the wxWidgets port" ${VBAM_BUILD_DEFAULT})
option(ENABLE_SDL      "Build the SDL port"       ${ENABLE_SDL_DEFAULT})
option(ENABLE_LIBRETRO "Build the libretro core"  ${ENABLE_LIBRETRO_DEFAULT})

# The Qt port (src/qt) is a separate desktop frontend with the same feature
# set as the wx port, built on Qt 6 Widgets. Off by default; it is an
# alternative to the wx port rather than a replacement.
option(ENABLE_QT       "Build the Qt port"        OFF)

# GBA cable link is a core feature rather than a frontend, but it is the only
# consumer of gettext/libintl besides the wx port, so its value is needed here
# to decide whether libintl is a dependency at all.
#
# The bundled SFML it builds on has no Android backend vendored here (and cable
# link is not meaningful on a phone), so it is off by default there. Classic
# Mac OS (Retro68) has it: SFML's sockets run on MacTCP there, so the network
# link works; the same-machine (IPC) link does not exist on that platform.
if(TRANSLATIONS_ONLY OR VBAM_TARGET_ANDROID)
    set(ENABLE_LINK_DEFAULT OFF)
else()
    set(ENABLE_LINK_DEFAULT ON)
endif()

option(ENABLE_LINK "Enable GBA linking functionality" ${ENABLE_LINK_DEFAULT})

# UPnP port mapping for the network link server and the link dialog's public
# address, on the vendored miniupnpc (third_party/miniupnpc). Only meaningful
# with the network link; off on Classic Mac OS, whose MacTCP layer has no
# multicast for SSDP discovery.
if(ENABLE_LINK AND NOT VBAM_TARGET_RETRO68)
    set(ENABLE_UPNP_DEFAULT ON)
else()
    set(ENABLE_UPNP_DEFAULT OFF)
endif()

option(ENABLE_UPNP "Map the link server port on the router with UPnP" ${ENABLE_UPNP_DEFAULT})

# --- Dependency predicates -------------------------------------------------
#
# Which third-party libraries are worth looking for follows from the frontend
# selection. Everything not listed here is either a core dependency (zlib,
# bzip2, liblzma) or already scoped to one frontend's own CMakeLists.txt.
#
# The libretro core deliberately appears in none of them: it compiles its own
# copy of the emulator sources and links no external library.

# SDL is shared. The SDL port is built on it; the wx and Qt ports use it for
# audio output and game controller input, as does vbam-sdl-motion in the core.
set(VBAM_NEED_SDL OFF)
if(ENABLE_WX OR ENABLE_SDL OR ENABLE_QT)
    set(VBAM_NEED_SDL ON)
endif()

# OpenGL is a renderer backend in every desktop frontend.
set(VBAM_NEED_OPENGL OFF)
if((ENABLE_WX OR ENABLE_SDL OR ENABLE_QT) AND NOT VBAM_TARGET_RETRO68)
    set(VBAM_NEED_OPENGL ON)
endif()

# The GUI-frontend-only libraries (ffmpeg, OpenAL, FAudio, XAudio2, Lua) are
# used by both the wx and the Qt port.
set(VBAM_NEED_GUI_DEPS OFF)
if(ENABLE_WX OR ENABLE_QT)
    set(VBAM_NEED_GUI_DEPS ON)
endif()

# gettext/libintl: the wx port's translations and the link code's messages.
set(VBAM_NEED_NLS OFF)
if(ENABLE_WX OR ENABLE_LINK)
    set(VBAM_NEED_NLS ON)
endif()

# Everything else - wxWidgets, nanosvg, Vulkan/MoltenVK, Wayland, Direct3D -
# belongs to the wx port alone.
set(VBAM_NEED_WX_DEPS ${ENABLE_WX})

# Force a wx-only feature off when the wx port is not being built, and say so
# if it was asked for explicitly. Used for the options whose defaults come
# from a dependency probe we are about to skip.
function(vbam_disable_option_without_wx name)
    if(NOT ${name})
        return()
    endif()

    message(WARNING
        "${name} is only used by the wxWidgets frontend, which is not being "
        "built (ENABLE_WX=OFF). Disabling it.")

    set(${name} OFF PARENT_SCOPE)
endfunction()

# Same, for the features shared by the wx and Qt ports.
function(vbam_disable_option_without_gui name)
    if(NOT ${name})
        return()
    endif()

    message(WARNING
        "${name} is only used by the wxWidgets and Qt frontends, neither of "
        "which is being built (ENABLE_WX=OFF, ENABLE_QT=OFF). Disabling it.")

    set(${name} OFF PARENT_SCOPE)
endfunction()
