#ifndef VBAM_CORE_GB_GBCHEATS_H_
#define VBAM_CORE_GB_GBCHEATS_H_

#include <cstdint>

#if !defined(__LIBRETRO__)
#include <zlib.h>
#endif  // defined(__LIBRETRO__)

#include "core/base/system.h"

struct gbXxCheat {
    char cheatDesc[100];
    char cheatCode[20];
};

struct gbCheat {
    char cheatCode[20];
    char cheatDesc[32];
    uint16_t address;
    int code;
    uint8_t compare;
    uint8_t value;
    bool enabled;
};


#endif // VBAM_CORE_GB_GBCHEATS_H_
