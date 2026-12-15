include(VbamFunctions)

if(TRANSLATIONS_ONLY)
    return()
endif()

# Look for some dependencies using CMake scripts.
#
# Everything here is gated on the frontends that actually use it: the
# VBAM_NEED_* predicates come from FrontendOptions.cmake. Only zlib and the
# archive libraries used by the file extractors are unconditional, since
# vbam-core is built for every frontend selection.
find_package(ZLIB REQUIRED)

# Classic Mac OS (Retro68): pthreads-retro68. Every C++ source force-includes
# src/core/base/retro68/prefix.h, which picks the pthread-backed std::mutex
# & co. on VBAM_RETRO68_PTHREADS, so the definition and the include path are
# global; vbam-core-base links the library for everything built on the core.
# The PowerPC target brings ThreadsLib with it.
set(VBAM_RETRO68_PTHREADS FALSE)
if(RETRO68 AND ENABLE_RETRO68_PTHREADS)
    find_package(pthreads-retro68 CONFIG QUIET)

    if(TARGET pthreads-retro68::pthread)
        set(VBAM_RETRO68_PTHREADS TRUE)
        add_compile_definitions(VBAM_RETRO68_PTHREADS)
        get_target_property(_vbam_pthread_inc pthreads-retro68::pthread INTERFACE_INCLUDE_DIRECTORIES)
        include_directories(SYSTEM ${_vbam_pthread_inc})
        unset(_vbam_pthread_inc)
        message(STATUS "Using pthreads-retro68 ${pthreads-retro68_VERSION}")
    else()
        message(WARNING "pthreads-retro68 not found for ${CMAKE_SYSTEM_NAME}; building single-threaded (install it into the Retro68 sysroot or pass -DENABLE_RETRO68_PTHREADS=OFF)")
    endif()
endif()

# OpenGL: one check for the three GL APIs the renderers use, reported on one
# line.
#
#   - Desktop OpenGL (VBAM_OPENGL_FOUND): the wx, Qt and SDL ports' OpenGL
#     renderers. Without it, or with DISABLE_OPENGL, they are compiled out:
#     NO_OGL (wx, Qt) and NO_OPENGL (SDL) are defined everywhere.
#   - OpenGL ES 2 (VBAM_GLES2_FOUND): the wx port's GLES renderer on Linux,
#     which calls it directly (src/wx/gles-panel.cpp). The GLES renderers that
#     run on Qt -- the wx port's on Android, the Qt port's -- reach it through
#     Qt instead, whose Gui module needs it on Android.
#   - EGL (VBAM_EGL_FOUND): wx's OpenGL canvas on Wayland, where the wx port
#     uses it directly (HAVE_EGL: swap interval, HDR surfaces), the wx port's
#     GLES renderer on Linux, which makes its context and surface with it, and
#     the context OpenGL ES comes from on Android.
#
# A plain find_package(OpenGL) looks for all three on Linux, the BSDs and
# Android (the EGL and GLES2 paths since CMake 3.27, so they are searched for
# here when it does not), and gives the same desktop libraries as before.
# Asking it for the EGL or GLES2 components would change those: with EGL
# requested it stops requiring GLX. Qt looks all three up again for itself
# (FindWrapOpenGL, FindEGL, FindGLESv2); vbam_find_qt6() keeps that quiet, so
# the line below is the one place the result is reported.
set(VBAM_OPENGL_FOUND OFF)
set(VBAM_GLES2_FOUND  OFF)
set(VBAM_EGL_FOUND    OFF)
unset(VBAM_GLES2_LIBRARIES)
unset(VBAM_GLES2_INCLUDE_DIRS)
unset(VBAM_EGL_LIBRARIES)
unset(VBAM_EGL_INCLUDE_DIRS)

if(VBAM_NEED_OPENGL AND NOT DISABLE_OPENGL)
    set(OpenGL_GL_PREFERENCE GLVND)

    if(CMAKE_SYSTEM_NAME STREQUAL FreeBSD)
        set(OpenGL_GL_PREFERENCE LEGACY)
    endif()

    find_package(OpenGL QUIET)

    if(OpenGL_FOUND)
        set(VBAM_OPENGL_FOUND ON)
    endif()

    if(UNIX AND NOT APPLE)
        find_path(OPENGL_EGL_INCLUDE_DIR   EGL/egl.h)
        find_path(OPENGL_GLES2_INCLUDE_DIR GLES2/gl2.h)
        find_library(OPENGL_egl_LIBRARY   NAMES EGL)
        find_library(OPENGL_gles2_LIBRARY NAMES GLESv2)
        mark_as_advanced(OPENGL_EGL_INCLUDE_DIR OPENGL_GLES2_INCLUDE_DIR
                         OPENGL_egl_LIBRARY     OPENGL_gles2_LIBRARY)

        if(OPENGL_EGL_INCLUDE_DIR AND OPENGL_egl_LIBRARY)
            set(VBAM_EGL_FOUND ON)
            set(VBAM_EGL_INCLUDE_DIRS ${OPENGL_EGL_INCLUDE_DIR})
            set(VBAM_EGL_LIBRARIES    ${OPENGL_egl_LIBRARY})
        endif()

        if(OPENGL_GLES2_INCLUDE_DIR AND OPENGL_gles2_LIBRARY)
            set(VBAM_GLES2_FOUND ON)
            set(VBAM_GLES2_INCLUDE_DIRS ${OPENGL_GLES2_INCLUDE_DIR})
            set(VBAM_GLES2_LIBRARIES    ${OPENGL_gles2_LIBRARY})
        endif()
    endif()
endif()

if(NOT VBAM_OPENGL_FOUND)
    add_compile_definitions(NO_OPENGL NO_OGL)
endif()

if(VBAM_NEED_OPENGL)
    if(DISABLE_OPENGL)
        set(_vbam_gl_status "disabled (DISABLE_OPENGL)")
    else()
        set(_vbam_gl_found)
        if(VBAM_OPENGL_FOUND)
            list(APPEND _vbam_gl_found "desktop OpenGL")
        endif()
        if(VBAM_GLES2_FOUND)
            list(APPEND _vbam_gl_found "OpenGL ES 2")
        endif()
        if(VBAM_EGL_FOUND)
            list(APPEND _vbam_gl_found "EGL")
        endif()

        if(_vbam_gl_found)
            list(JOIN _vbam_gl_found ", " _vbam_gl_status)
        else()
            set(_vbam_gl_status "not found")
        endif()
        unset(_vbam_gl_found)
    endif()

    message(STATUS "OpenGL: ${_vbam_gl_status}")
    unset(_vbam_gl_status)
endif()

# SDL, shared by the SDL port and the wx port's audio/game controller code.
unset(VBAM_SDL_LIBS)

if(VBAM_NEED_SDL)
    # Add libsamplerate to SDL2 with vcpkg
    unset(SDL_LIBRARY_TEMP)
    if((NOT ENABLE_SDL3) AND CMAKE_TOOLCHAIN_FILE MATCHES "vcpkg")
        if(WIN32)
            unset(arch_suffix)
            unset(path_prefix)
            if(VCPKG_TARGET_TRIPLET MATCHES -static)
                set(arch_suffix  -static)
            endif()
            if(CMAKE_BUILD_TYPE STREQUAL "Debug")
                set(path_prefix debug)
            endif()

            set(samplerate_lib_name samplerate)
            set(installed_prefix    ${_VCPKG_INSTALLED_DIR}/${WINARCH}-windows${arch_suffix}/${path_prefix})

            if(MINGW)
                set(installed_prefix    ${_VCPKG_INSTALLED_DIR}/${WINARCH}-mingw${arch_suffix}/${path_prefix})
                set(samplerate_lib_name lib${samplerate_lib_name})
            endif()

            SET(SDL_LIBRARY_TEMP ${SDL_LIBRARY_TEMP} "${installed_prefix}/lib/${samplerate_lib_name}${CMAKE_STATIC_LIBRARY_SUFFIX}")
        else()
            SET(SDL_LIBRARY_TEMP ${SDL_LIBRARY_TEMP} -lsamplerate)
        endif()
    endif()

    if(ENABLE_SDL3)
        if(ENABLE_STATIC)
            set(VBAM_SDL_LIBS SDL3::SDL3-static ${SDL_LIBRARY_TEMP})
        else()
            set(VBAM_SDL_LIBS SDL3::SDL3        ${SDL_LIBRARY_TEMP})
        endif()
    else()
        if(ENABLE_STATIC)
            set(VBAM_SDL_LIBS SDL2::SDL2-static ${SDL_LIBRARY_TEMP})
        else()
            set(VBAM_SDL_LIBS SDL2::SDL2        ${SDL_LIBRARY_TEMP})
        endif()
    endif()

    if(APPLE)
        list(APPEND VBAM_SDL_LIBS "-framework System")
    endif()
endif()

if(ENABLE_FFMPEG)
    if(NOT FFMPEG_LIBRARIES)
        message(FATAL_ERROR "ENABLE_FFMPEG was specified, but required versions of ffmpeg libraries cannot be found!")
    endif()

    if(ANDROID)
        # vcpkg's ffmpeg CMake wrapper reads the codec dependency lists out of
        # the .pc files with pkg_check_modules(... IMPORTED_TARGET ...), and
        # x265's "Libs: -L${libdir} -lx265 -lc++ -lm -pthread" sends
        # find_library() after a bare "c++". The NDK's per-ABI sysroot has no
        # libc++.so -- its C++ runtime is libc++_shared.so/libc++_static.a -- so
        # the search falls through to the host toolchain's own lib directory and
        # records <ndk>/toolchains/llvm/prebuilt/<host>/lib/libc++.so, an x86-64
        # library on an aarch64 link line:
        #
        #   ld.lld: error: .../prebuilt/linux-x86_64/lib/libc++.so is
        #   incompatible with aarch64linux
        #
        # No .pc file needs to name the C++ runtime here: the clang driver links
        # it according to ANDROID_STL (this build uses -static-libstdc++). Drop
        # every link item that resolved into the host toolchain, both from the
        # list and from the imported targets whose interfaces carry them.
        get_filename_component(vbam_ndk_host_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
        get_filename_component(vbam_ndk_host_dir "${vbam_ndk_host_dir}"   DIRECTORY)
        set(vbam_ndk_host_lib "${vbam_ndk_host_dir}/lib/")

        # Plain prefix matching, not a regex: these are filesystem paths and a
        # path is not a pattern.
        macro(vbam_strip_host_libs list_var context)
            set(vbam_kept_libs "")

            foreach(vbam_lib_item IN LISTS ${list_var})
                string(FIND "${vbam_lib_item}" "${vbam_ndk_host_lib}" vbam_host_pos)

                if(vbam_host_pos EQUAL 0)
                    message(STATUS
                        "ffmpeg: dropping host-toolchain link item from ${context}: ${vbam_lib_item}")
                else()
                    list(APPEND vbam_kept_libs "${vbam_lib_item}")
                endif()
            endforeach()

            set(${list_var} "${vbam_kept_libs}")
        endmacro()

        vbam_strip_host_libs(FFMPEG_LIBRARIES "FFMPEG_LIBRARIES")

        foreach(vbam_ffmpeg_lib IN LISTS FFMPEG_LIBRARIES)
            if(NOT TARGET "${vbam_ffmpeg_lib}")
                continue()
            endif()

            get_target_property(vbam_ffmpeg_iface "${vbam_ffmpeg_lib}" INTERFACE_LINK_LIBRARIES)

            if(NOT vbam_ffmpeg_iface)
                continue()
            endif()

            vbam_strip_host_libs(vbam_ffmpeg_iface "${vbam_ffmpeg_lib}")
            set_target_properties("${vbam_ffmpeg_lib}" PROPERTIES
                INTERFACE_LINK_LIBRARIES "${vbam_ffmpeg_iface}")
        endforeach()

        unset(vbam_ndk_host_dir)
        unset(vbam_ndk_host_lib)
        unset(vbam_kept_libs)
        unset(vbam_lib_item)
        unset(vbam_host_pos)
        unset(vbam_ffmpeg_lib)
        unset(vbam_ffmpeg_iface)
    endif()

    # x265 names the C++ runtime in its pkg-config Libs, and every ffmpeg
    # module that depends on it repeats the names:
    #
    #   Libs: "-L${libdir}" -lx265 -lstdc++ -lgcc_s -lgcc_s -ladvapi32
    #
    # pkg_check_modules keeps the ones it cannot resolve to a file as plain
    # names in the imported target's interface, so they reach the link line as
    # -lstdc++ -lgcc_s. An explicit -lgcc_s wins over -static-libgcc, which is
    # a driver option and not a linker one, and MinGW's libgcc_s.a is the
    # import library for libgcc_s_sjlj-1.dll: the static build then needs a
    # MinGW runtime DLL beside it and dies on startup without one, which is
    # the whole thing -static-libgcc exists to prevent.
    #
    # Choosing the C++ runtime belongs to the link driver, which
    # Toolchain-gcc-clang.cmake has already told to link both halves
    # statically. Drop the names, from the list and from the interfaces of the
    # imported targets that carry them.
    if(ENABLE_STATIC AND NOT RETRO68
            AND (CMAKE_CXX_COMPILER_ID STREQUAL "GNU"
                 OR CMAKE_CXX_COMPILER_ID STREQUAL "Clang"))
        macro(vbam_strip_cxx_runtime list_var context)
            set(vbam_kept_libs "")

            foreach(vbam_lib_item IN LISTS ${list_var})
                if(vbam_lib_item MATCHES "^-?l?(gcc_s|gcc_eh|stdc\\+\\+|c\\+\\+)$")
                    message(STATUS
                        "ffmpeg: dropping C++ runtime link item from ${context}: ${vbam_lib_item}")
                else()
                    list(APPEND vbam_kept_libs "${vbam_lib_item}")
                endif()
            endforeach()

            set(${list_var} "${vbam_kept_libs}")
        endmacro()

        vbam_strip_cxx_runtime(FFMPEG_LIBRARIES "FFMPEG_LIBRARIES")

        foreach(vbam_ffmpeg_lib IN LISTS FFMPEG_LIBRARIES)
            if(NOT TARGET "${vbam_ffmpeg_lib}")
                continue()
            endif()

            get_target_property(vbam_ffmpeg_iface "${vbam_ffmpeg_lib}" INTERFACE_LINK_LIBRARIES)

            if(NOT vbam_ffmpeg_iface)
                continue()
            endif()

            vbam_strip_cxx_runtime(vbam_ffmpeg_iface "${vbam_ffmpeg_lib}")
            set_target_properties("${vbam_ffmpeg_lib}" PROPERTIES
                INTERFACE_LINK_LIBRARIES "${vbam_ffmpeg_iface}")
        endforeach()

        unset(vbam_kept_libs)
        unset(vbam_lib_item)
        unset(vbam_ffmpeg_lib)
        unset(vbam_ffmpeg_iface)
    endif()

    if(RETRO68)
        # FindFFmpeg links the Retro68 sysroot's static ffmpeg archives by
        # path and drops the -l dependencies of their .pc files, and static
        # archives carry no dependency list of their own, so link them here,
        # after the ffmpeg libraries:
        #  - liblzma: the TIFF decoder (libavcodec/tiff.c, lzma_stream_decoder)
        #  - libbz2:  the Matroska demuxer's bzip2 track compression, when
        #             ffmpeg's configure found libbz2 in the sysroot
        #  - ThreadsLib (PowerPC): x265's Thread Manager threads
        #    (NewThread, YieldToAnyThread); on 68k these are traps.
        find_library(VBAM_RETRO68_LZMA_LIBRARY lzma)
        if(NOT VBAM_RETRO68_LZMA_LIBRARY)
            message(FATAL_ERROR "ENABLE_FFMPEG on Retro68 needs liblzma in the sysroot, which was not found")
        endif()
        list(APPEND FFMPEG_LIBRARIES ${VBAM_RETRO68_LZMA_LIBRARY})

        find_library(VBAM_RETRO68_BZ2_LIBRARY bz2)
        if(VBAM_RETRO68_BZ2_LIBRARY)
            list(APPEND FFMPEG_LIBRARIES ${VBAM_RETRO68_BZ2_LIBRARY})
        endif()

        if(NOT M68K)
            find_library(VBAM_RETRO68_THREADSLIB ThreadsLib)
            if(NOT VBAM_RETRO68_THREADSLIB)
                message(FATAL_ERROR "ENABLE_FFMPEG on Retro68 PowerPC needs ThreadsLib (for x265), which was not found")
            endif()
            list(APPEND FFMPEG_LIBRARIES ${VBAM_RETRO68_THREADSLIB})
        endif()
    endif()

    if(APPLE)
        list(APPEND FFMPEG_LDFLAGS "SHELL:-framework CoreText" "SHELL:-framework ApplicationServices")

        if(UPSTREAM_RELEASE)
            list(APPEND FFMPEG_LDFLAGS "SHELL:-framework VideoToolbox")

            if(NOT CMAKE_TOOLCHAIN_FILE MATCHES "vcpkg")
                list(APPEND FFMPEG_LDFLAGS -ltiff -llzma -lbz2 "SHELL:-framework DiskArbitration")
            endif()
        else()
            list(APPEND FFMPEG_LDFLAGS "SHELL:-framework VideoToolbox")
        endif()
    elseif(WIN32)
        set(WIN32_MEDIA_FOUNDATION_LIBS dxva2 evr mf mfplat mfplay mfreadwrite mfuuid amstrmid strmiids)
        list(APPEND FFMPEG_LIBRARIES secur32 bcrypt ncrypt ${WIN32_MEDIA_FOUNDATION_LIBS} dwrite msimg32 ntdll crypt32 ole32)

        if(MSYS2 AND ENABLE_STATIC AND NOT CMAKE_TOOLCHAIN_FILE MATCHES "vcpkg")
            # Use --start-group/--end-group to handle circular dependencies
            # between the many transitive static libraries.
            list(APPEND FFMPEG_LIBRARIES "-Wl,--start-group")

            # gomp (OpenMP) is only available with GCC, not Clang.
            if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
                set(_msys2_omp_lib gomp)
            else()
                set(_msys2_omp_lib omp)
            endif()

            foreach(lib tiff jbig lzma aom gsm jxl jxl_cms jxl_threads hwy lcms2 mp3lame lc3 opencore-amrnb opencore-amrwb opus openjp2 rav1e speex theora SvtAv1Enc vorbis vorbisenc vpx webp webpmux sharpyuv xvidcore va vpl dav1d zvbi rsvg-2 gdk_pixbuf-2.0 cairo cairo-gobject pixman-1 soxr ${_msys2_omp_lib} xml2 modplug gme gnutls bluray srt rtmp ssh shaderc shaderc_combined SPIRV-Tools-opt SPIRV-Tools glib-2.0 gmodule-2.0 gobject-2.0 gio-2.0 brotlicommon brotlienc brotlidec ogg png tasn1 nettle gmp pango-1.0 pangocairo-1.0 pangowin32-1.0 pangoft2-1.0 fontconfig fribidi harfbuzz graphite2 freetype thai datrie mincore zstd crypto hogweed glslang unistring ffi pcre2-8 va_win32 idn2 ntdll z)
                cygpath(lib "$ENV{MSYSTEM_PREFIX}/lib/lib${lib}.a")

                list(APPEND FFMPEG_LIBRARIES "${lib}")
            endforeach()

            # Dependencies newer MSYS2 packages pull in, where they are
            # installed: ffmpeg is built with libcurl (libavformat's curl
            # protocol), which brings its own static dependencies, and
            # lame's decoder uses mpg123.
            foreach(lib curl ssh2 nghttp2 nghttp3 ngtcp2_crypto_ossl ngtcp2 psl ssl mpg123)
                set(_static_a "$ENV{MSYSTEM_PREFIX}/lib/lib${lib}.a")
                if(EXISTS "${_static_a}")
                    cygpath(_static_a "${_static_a}")
                    list(APPEND FFMPEG_LIBRARIES "${_static_a}")
                endif()
            endforeach()
            unset(_static_a)
            list(APPEND FFMPEG_LIBRARIES wldap32 iphlpapi)

            # UCRT64's ffmpeg static archives were compiled with
            # __declspec(dllimport) for transitive deps like cairo/glib/hwy.
            # The __imp_* references can only be resolved by DLL import libs.
            # lld (CLANG64) doesn't need this and treats it as an error.
            if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
                foreach(lib cairo glib-2.0 gobject-2.0 gio-2.0 hwy)
                    set(_dll_a "$ENV{MSYSTEM_PREFIX}/lib/lib${lib}.dll.a")
                    if(EXISTS "${_dll_a}")
                        cygpath(_dll_a "${_dll_a}")
                        list(APPEND FFMPEG_LIBRARIES "${_dll_a}")
                    endif()
                endforeach()
            endif()

            list(APPEND FFMPEG_LIBRARIES "-Wl,--end-group")

            add_link_options("-Wl,--allow-multiple-definition")

            if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
                add_link_options("-Wl,--error-limit=0")
            endif()

            # Create a wrapper script to suppress linker warnings but show output on error
            file(WRITE "${CMAKE_BINARY_DIR}/link_wrapper.ps1" [=[
$output = & $args[0] $args[1..($args.Length-1)] 2>&1 | Out-String
$exitCode = $LASTEXITCODE
if ($exitCode -ne 0) {
    Write-Host $output
}
exit $exitCode
]=])
            set_property(GLOBAL PROPERTY RULE_LAUNCH_LINK "\"${POWERSHELL}\" -NoProfile -ExecutionPolicy Bypass -File \"${CMAKE_BINARY_DIR}/link_wrapper.ps1\"")
        endif()
    endif()
else()
    add_compile_definitions(NO_FFMPEG)
endif()

if(ENABLE_LINK)
    # IPC linking code needs sem_timedwait which can be either in librt or
    # pthreads. Classic Mac OS (Retro68) has no IPC link and neither library.
    if(NOT WIN32 AND NOT RETRO68)
        find_library(RT_LIB rt)
        if(RT_LIB)
           set(CMAKE_REQUIRED_LIBRARIES ${CMAKE_REQUIRED_LIBRARIES} ${RT_LIB})
           set(VBAMCORE_LIBS ${VBAMCORE_LIBS} ${RT_LIB})
        endif()
    endif()

    if(NOT RETRO68)
        include(CheckFunctionExists)
        check_function_exists(sem_timedwait SEM_TIMEDWAIT)
        if(SEM_TIMEDWAIT)
            add_compile_definitions(HAVE_SEM_TIMEDWAIT)
        endif()
    endif()
else()
    add_compile_definitions(NO_LINK)
endif()

# ENABLE_LINK can still be turned off after the option is declared (DOS).
if(ENABLE_UPNP AND NOT ENABLE_LINK)
    set(ENABLE_UPNP OFF)
endif()
if(ENABLE_UPNP)
    add_compile_definitions(VBAM_ENABLE_UPNP)
endif()

# gettext/libintl: the wx port's translations and the link code's messages.
if(VBAM_NEED_NLS)
    find_path(LIBINTL_INC libintl.h)

    find_library(LIBINTL_LIB    NAMES libintl    intl)
    find_library(LIBICONV_LIB   NAMES libiconv   iconv)
    find_library(LIBCHARSET_LIB NAMES libcharset charset)
    if(LIBINTL_LIB)
        list(APPEND CMAKE_REQUIRED_LIBRARIES ${LIBINTL_LIB})
        list(APPEND NLS_LIBS                 ${LIBINTL_LIB})
    endif()
    if(LIBICONV_LIB)
        list(APPEND CMAKE_REQUIRED_LIBRARIES ${LIBICONV_LIB})
        list(APPEND NLS_LIBS                 ${LIBICONV_LIB})
    endif()
    if(LIBCHARSET_LIB)
        list(APPEND CMAKE_REQUIRED_LIBRARIES ${LIBCHARSET_LIB})
        list(APPEND NLS_LIBS                 ${LIBCHARSET_LIB})
    endif()
    # Static libintl uses CFLocale/CFPreferences to detect the user's
    # preferred languages, so it needs CoreFoundation at link time.
    if(APPLE AND LIBINTL_LIB)
        list(APPEND CMAKE_REQUIRED_LIBRARIES "-framework CoreFoundation")
        list(APPEND NLS_LIBS                 "-framework CoreFoundation")
    endif()
    include(CheckFunctionExists)
    check_function_exists(gettext GETTEXT_FN)
    if(NOT (LIBINTL_INC OR GETTEXT_FN))
        if(ANDROID OR DOS OR RETRO68)
            # The NDK, DJGPP and Retro68 have no gettext/libintl. wxWidgets
            # supplies its own _() (wxGetTranslation), so the wx frontend still
            # localizes; only the core's gettext-based strings fall back to
            # English.
            message(STATUS "gettext/libintl not available; building without NLS")
        else()
            message(FATAL_ERROR "NLS requires libintl/gettext")
        endif()
    endif()
endif()
