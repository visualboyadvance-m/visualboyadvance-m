#ifndef VBAM_CORE_GBA_GBAEEPROM_H_
#define VBAM_CORE_GBA_GBAEEPROM_H_

#include <cstdint>

#if !defined(__LIBRETRO__)
#include <zlib.h>
#endif  // defined(__LIBRETRO__)

#if defined(__LIBRETRO__)

#else

#endif





#define EEPROM_IDLE 0
#define EEPROM_READADDRESS 1
#define EEPROM_READDATA 2
#define EEPROM_READDATA2 3
#define EEPROM_WRITEDATA 4

#endif  // VBAM_CORE_GBA_GBAEEPROM_H_
