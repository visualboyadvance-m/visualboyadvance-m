/*
 *  This file is part of wxSparkle, a wxWidgets port of WinSparkle
 *  (https://winsparkle.org)
 *
 *  Copyright (C) 2009-2026 Vaclav Slavik
 *  SPDX-License-Identifier: MIT (see COPYING)
 */

#ifndef _fs_h_
#define _fs_h_

// winsparkle::fs is std::filesystem, or ghc::filesystem in C++14, which has
// none, and where the C++ library has none for the deployment target: Apple's
// libc++ only provides it from macOS 10.15 on.

#ifdef __APPLE__
    #include <Availability.h>
#endif

#if (defined(_MSVC_LANG) && _MSVC_LANG < 201703L) || (!defined(_MSVC_LANG) && __cplusplus < 201703L)
    #define WXSPARKLE_GHC_FILESYSTEM
#elif defined(__APPLE__) && defined(__MAC_OS_X_VERSION_MIN_REQUIRED) \
    && __MAC_OS_X_VERSION_MIN_REQUIRED < 101500
    #define WXSPARKLE_GHC_FILESYSTEM
#endif

#ifdef WXSPARKLE_GHC_FILESYSTEM
    // (a ghc-filesystem target puts the ghc directory itself on the path)
    #if __has_include(<ghc/filesystem.hpp>)
        #include <ghc/filesystem.hpp>
    #elif __has_include(<filesystem.hpp>)
        #include <filesystem.hpp>
    #else
        #error "std::filesystem needs C++17 and macOS 10.15; ghc::filesystem is required otherwise"
    #endif
    namespace winsparkle
    {
        namespace fs = ghc::filesystem;
        // (std::ifstream takes no path of another library's)
        using PathIfstream = ghc::filesystem::ifstream;
    }
#else
    #include <filesystem>
    #include <fstream>
    namespace winsparkle
    {
        namespace fs = std::filesystem;
        using PathIfstream = std::ifstream;
    }
#endif

#endif // _fs_h_
