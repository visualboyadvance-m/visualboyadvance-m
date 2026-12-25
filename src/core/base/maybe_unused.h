#ifndef VBAM_CORE_BASE_MAYBE_UNUSED_H_
#define VBAM_CORE_BASE_MAYBE_UNUSED_H_

// What C++17's [[maybe_unused]] says, for C++14: before the declaration of a
// variable, a parameter or a function that some builds do not use. (MSVC
// ignores the attribute itself before C++17, with a warning.)
#if defined(_MSC_VER) && !defined(__clang__)
#define VBAM_MAYBE_UNUSED __pragma(warning(suppress : 4100 4101 4189 4505))
#else
#define VBAM_MAYBE_UNUSED __attribute__((unused))
#endif

#endif  // VBAM_CORE_BASE_MAYBE_UNUSED_H_
