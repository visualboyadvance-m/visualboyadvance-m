#ifndef VBAM_CORE_GBA_GBACHEATS_H_
#define VBAM_CORE_GBA_GBACHEATS_H_

#include <cstdint>

#include "core/base/system.h"

#if !defined(__LIBRETRO__)
#include <zlib.h>
#endif  // defined(__LIBRETRO__)

struct CheatsData {
    int code;
    int size;
    int status;
    bool enabled;
    uint32_t rawaddress;
    uint32_t address;
    uint32_t value;
    uint32_t oldValue;
    char codestring[20];
    char desc[32];
};





#ifndef __LIBRETRO__


#endif
#ifdef VBAM_ENABLE_DEBUGGER

#endif



#endif // VBAM_CORE_GBA_GBACHEATS_H_
