#ifndef VBAM_CORE_GBA_GBAFLASH_H_
#define VBAM_CORE_GBA_GBAFLASH_H_

#include <cstdint>

#if !defined(__LIBRETRO__)
#include <zlib.h>
#endif  // defined(__LIBRETRO__)

#define FLASH_128K_SZ 0x20000

// The flash chip's command states.
#define FLASH_READ_ARRAY 0
#define FLASH_CMD_1 1
#define FLASH_CMD_2 2
#define FLASH_AUTOSELECT 3
#define FLASH_CMD_3 4
#define FLASH_CMD_4 5
#define FLASH_CMD_5 6
#define FLASH_ERASE_COMPLETE 7
#define FLASH_PROGRAM 8
#define FLASH_SETBANK 9


#if defined(__LIBRETRO__)

#else

#endif





#endif // VBAM_CORE_GBA_GBAFLASH_H_
