#ifndef VBAM_CORE_BASE_TIME_UTIL_H_
#define VBAM_CORE_BASE_TIME_UTIL_H_

#include <ctime>

// The local time of `t`, into `out`: localtime() returns one buffer for the
// whole process on POSIX, which emulators running at once in threads would
// share. Windows' C runtime keeps one per thread.
inline void VbamLocalTime(const time_t& t, struct tm& out)
{
#if defined(_WIN32)
    out = *localtime(&t);
#else
    localtime_r(&t, &out);
#endif
}

#endif  // VBAM_CORE_BASE_TIME_UTIL_H_
