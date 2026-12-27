#include "core/gba/internal/gbaBios.h"

#include <cmath>
#include <cstdlib>
#include <cstring>

#include "core/gba/gba.h"
#include "core/gba/gbaGlobals.h"
#include "core/gba/gbaInline.h"


// 2020-08-12 - negativeExponent
// Fix ArcTan and ArcTan2 based on mgba's hle bios fixes
// https://github.com/mgba-emu/mgba/commit/14dc01409c9e971ea0697f5017b45d0db6a7faf5#diff-8f06a143a9fd912c83209f935d3aca25
// https://github.com/mgba-emu/mgba/commit/b154457857d3367a4c0196a4abadeeb6c850ffdf#diff-8f06a143a9fd912c83209f935d3aca25

void GBA::BIOS_ArcTan()
{
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("ArcTan: %08x (VCOUNT=%2d)\n",
            reg[0].I,
            VCOUNT);
    }
#endif

    // Use uint32_t for the multiply to get defined 2's-complement wraparound
    // (matching the real ARM7 32-bit `mul` low-word). Plain `int32_t * int32_t`
    // here is signed-overflow UB for inputs like 0xC000 (49152² > INT32_MAX),
    // which `-O3` is allowed to "optimize" into wrong values — that's why the
    // release build was failing 24 ArcTan edge-case tests while debug passed.
    // Cast back to int32_t before the `>> 14` so the shift is arithmetic
    // (matching ARM `asr`, which is what the real BIOS uses).
    int32_t i = (int32_t)reg[0].I;
    int32_t a = -((int32_t)((uint32_t)i * (uint32_t)i) >> 14);
    int32_t b = ((int32_t)((uint32_t)0xA9 * (uint32_t)a) >> 14) + 0x390;
    b = ((int32_t)((uint32_t)b * (uint32_t)a) >> 14) + 0x91C;
    b = ((int32_t)((uint32_t)b * (uint32_t)a) >> 14) + 0xFB6;
    b = ((int32_t)((uint32_t)b * (uint32_t)a) >> 14) + 0x16AA;
    b = ((int32_t)((uint32_t)b * (uint32_t)a) >> 14) + 0x2081;
    b = ((int32_t)((uint32_t)b * (uint32_t)a) >> 14) + 0x3651;
    b = ((int32_t)((uint32_t)b * (uint32_t)a) >> 14) + 0xA2F9;
    reg[0].I = (uint32_t)((int32_t)((uint32_t)i * (uint32_t)b) >> 16);
    reg[1].I = (uint32_t)a;
    reg[3].I = (uint32_t)b;

#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("ArcTan: return=%08x\n",
            reg[0].I);
    }
#endif
}

void GBA::BIOS_ArcTan2()
{
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("ArcTan2: %08x,%08x (VCOUNT=%2d)\n",
            reg[0].I,
            reg[1].I,
            VCOUNT);
    }
#endif

    int32_t x = reg[0].I;
    int32_t y = reg[1].I;
    int32_t res = 0;
    if (y == 0) {
        res = ((x >> 16) & 0x8000);
    } else {
        if (x == 0) {
            res = ((y >> 16) & 0x8000) + 0x4000;
        } else {
            // Use uint32_t for abs() to avoid UB on INT32_MIN, and cast
            // shifts to uint32_t to avoid signed-overflow UB (ARM lsl wraps).
            uint32_t ax = (uint32_t)(x < 0 ? -x : x);
            uint32_t ay = (uint32_t)(y < 0 ? -y : y);
            if ((ax > ay) || ((ax == ay) && (!((x < 0) && (y < 0))))) {
                reg[1].I = (uint32_t)x;
                reg[0].I = (uint32_t)((int32_t)((uint32_t)y << 14));
                BIOS_Div();
                BIOS_ArcTan();
                if (x < 0)
                    res = 0x8000 + reg[0].I;
                else
                    res = (((y >> 16) & 0x8000) << 1) + reg[0].I;
            } else {
                reg[0].I = (uint32_t)((int32_t)((uint32_t)x << 14));
                BIOS_Div();
                BIOS_ArcTan();
                res = (0x4000 + ((y >> 16) & 0x8000)) - reg[0].I;
            }
        }
    }
    reg[0].I = res;
    reg[3].I = 0x170;

#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("ArcTan2: return=%08x\n",
            reg[0].I);
    }
#endif
}

void GBA::BIOS_BitUnPack()
{
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("BitUnPack: %08x,%08x,%08x (VCOUNT=%2d)\n",
            reg[0].I,
            reg[1].I,
            reg[2].I,
            VCOUNT);
    }
#endif

    uint32_t source = reg[0].I;
    uint32_t dest = reg[1].I;
    uint32_t header = reg[2].I;

    int len = CPUReadHalfWord(header);
    // check address
    if (((source & 0xe000000) == 0) || ((source + len) & 0xe000000) == 0)
        return;

    int bits = CPUReadByte(header + 2);
    int revbits = 8 - bits;
    // uint32_t value = 0;
    uint32_t base = CPUReadMemory(header + 4);
    bool addBase = (base & 0x80000000) ? true : false;
    base &= 0x7fffffff;
    int dataSize = CPUReadByte(header + 3);

    int data = 0;
    int bitwritecount = 0;
    while (1) {
        len -= 1;
        if (len < 0)
            break;
        int mask = 0xff >> revbits;
        uint8_t b = CPUReadByte(source);
        source++;
        int bitcount = 0;
        while (1) {
            if (bitcount >= 8)
                break;
            uint32_t d = b & mask;
            uint32_t temp = d >> bitcount;
            if (d || addBase) {
                temp += base;
            }
            data |= temp << bitwritecount;
            bitwritecount += dataSize;
            if (bitwritecount >= 32) {
                CPUWriteMemory(dest, data);
                dest += 4;
                data = 0;
                bitwritecount = 0;
            }
            mask <<= bits;
            bitcount += bits;
        }
    }
}

void GBA::BIOS_GetBiosChecksum()
{
    reg[0].I = 0xBAAE187F;
}

void GBA::BIOS_BgAffineSet()
{
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("BgAffineSet: %08x,%08x,%08x (VCOUNT=%2d)\n",
            reg[0].I,
            reg[1].I,
            reg[2].I,
            VCOUNT);
    }
#endif

    uint32_t src = reg[0].I;
    uint32_t dest = reg[1].I;
    int num = reg[2].I;

    for (int i = 0; i < num; i++) {
        int32_t cx = CPUReadMemory(src);
        src += 4;
        int32_t cy = CPUReadMemory(src);
        src += 4;
        int16_t dispx = (int16_t)CPUReadHalfWordSigned(src);
        src += 2;
        int16_t dispy = (int16_t)CPUReadHalfWordSigned(src);
        src += 2;
        int16_t rx = (int16_t)CPUReadHalfWordSigned(src);
        src += 2;
        int16_t ry = (int16_t)CPUReadHalfWordSigned(src);
        src += 2;
        uint16_t theta = DowncastU16(CPUReadHalfWord(src) >> 8);
        src += 4; // keep structure alignment
        int32_t a = sineTable[(theta + 0x40) & 255];
        int32_t b = sineTable[theta];

        int16_t dx = Downcast16((rx * a) >> 14);
        int16_t dmx = Downcast16((rx * b) >> 14);
        int16_t dy = Downcast16((ry * b) >> 14);
        int16_t dmy = Downcast16((ry * a) >> 14);

        CPUWriteHalfWord(dest, dx);
        dest += 2;
        CPUWriteHalfWord(dest, -dmx);
        dest += 2;
        CPUWriteHalfWord(dest, dy);
        dest += 2;
        CPUWriteHalfWord(dest, dmy);
        dest += 2;

        int32_t startx = cx - dx * dispx + dmx * dispy;
        int32_t starty = cy - dy * dispx - dmy * dispy;

        CPUWriteMemory(dest, startx);
        dest += 4;
        CPUWriteMemory(dest, starty);
        dest += 4;
    }
}

void GBA::BIOS_CpuSet()
{
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("CpuSet: 0x%08x,0x%08x,0x%08x (VCOUNT=%d)\n", reg[0].I, reg[1].I,
            reg[2].I, VCOUNT);
    }
#endif

    uint32_t source = reg[0].I;
    uint32_t dest = reg[1].I;
    uint32_t cnt = reg[2].I;

    if (((source & 0xe000000) == 0) || ((source + (((cnt << 11) >> 9) & 0x1fffff)) & 0xe000000) == 0)
        return;

    int count = cnt & 0x1FFFFF;

    // BIOS CpuSet pre-aligns source/destination the same way the real
    // BIOS does (`bic rX, rX, #3` for 32-bit; `#1` for 16-bit). Hardware
    // exception: the SRAM region (0x0E.../0x0F...) sits on an 8-bit bus
    // where each byte address returns a distinct value, so we skip the
    // source-alignment there — matches mGBA's SRAM / SRAM-mirror tests.
    // The SRAM mirror at 0x0F000000 is valid on hardware, so we extend
    // the open-bus threshold past it.
    const uint32_t kSourceOpenBus = 0x0FFFFFFF;
    const uint8_t src_region = source >> 24;
    const uint8_t dst_region = dest >> 24;
    const bool src_is_sram = (src_region == 0x0E) || (src_region == 0x0F);
    const bool dst_is_sram = (dst_region == 0x0E) || (dst_region == 0x0F);

    // 32-bit ?
    if ((cnt >> 26) & 1) {
        if (!src_is_sram) source &= 0xFFFFFFFC;
        if (!dst_is_sram) dest &= 0xFFFFFFFC;
        // fill ?
        if ((cnt >> 24) & 1) {
            uint32_t value = (source > kSourceOpenBus ? 0x1CAD1CAD : CPUReadMemory(source));
            while (count) {
                CPUWriteMemory(dest, value);
                dest += 4;
                count--;
            }
        } else {
            // copy
            while (count) {
                CPUWriteMemory(dest, (source > kSourceOpenBus ? 0x1CAD1CAD : CPUReadMemory(source)));
                source += 4;
                dest += 4;
                count--;
            }
        }
    } else {
        // Real BIOS CpuSet's 16-bit path does NOT pre-align source/dest
        // (it just uses `ldrh`/`strh` which on ARM7TDMI produce a ROR'd
        // halfword read and a low-halfword store). Our CPUReadHalfWord
        // already models the ROR, and CPUWriteHalfWord handles region
        // quirks — so we pass addresses through unmodified.
        (void)src_is_sram; (void)dst_is_sram;
        // 16-bit fill?
        if ((cnt >> 24) & 1) {
            uint16_t value = (source > kSourceOpenBus ? 0x1CAD : DowncastU16(CPUReadHalfWord(source)));
            while (count) {
                CPUWriteHalfWord(dest, value);
                dest += 2;
                count--;
            }
        } else {
            // copy
            while (count) {
                CPUWriteHalfWord(dest, (source > kSourceOpenBus ? 0x1CAD : DowncastU16(CPUReadHalfWord(source))));
                source += 2;
                dest += 2;
                count--;
            }
        }
    }
}

void GBA::BIOS_CpuFastSet()
{
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("CpuFastSet: 0x%08x,0x%08x,0x%08x (VCOUNT=%d)\n", reg[0].I, reg[1].I,
            reg[2].I, VCOUNT);
    }
#endif

    uint32_t source = reg[0].I;
    uint32_t dest = reg[1].I;
    uint32_t cnt = reg[2].I;

    if (((source & 0xe000000) == 0) || ((source + (((cnt << 11) >> 9) & 0x1fffff)) & 0xe000000) == 0)
        return;

    // The fill's word is read with LDR, which rotates one that is not
    // aligned. The copy uses LDM, which does not.
    const uint32_t fill_rotate = (source & 3) * 8;
    const uint8_t src_region = source >> 24;
    const uint8_t dst_region = dest >> 24;
    const bool src_is_sram = (src_region == 0x0E) || (src_region == 0x0F);
    const bool dst_is_sram = (dst_region == 0x0E) || (dst_region == 0x0F);

    // Source/destination alignment is the real BIOS's `bic r?, r?, #3`,
    // except for the 8-bit-bus SRAM region where each byte address
    // yields a distinct read/write slot (see BIOS_CpuSet above).
    if (!src_is_sram) source &= 0xFFFFFFFC;
    if (!dst_is_sram) dest &= 0xFFFFFFFC;

    int count = cnt & 0x1FFFFF;
    const uint32_t kSourceOpenBus = 0x0FFFFFFF;

    // fill?
    if ((cnt >> 24) & 1) {
        while (count > 0) {
            // BIOS always transfers 32 bytes at a time
            uint32_t value = (source > kSourceOpenBus ? 0xBAFFFFFB : CPUReadMemory(source));
            if (fill_rotate && !src_is_sram)
                value = (value >> fill_rotate) | (value << (32 - fill_rotate));
            for (int i = 0; i < 8; i++) {
                CPUWriteMemory(dest, value);
                dest += 4;
            }
            count -= 8;
        }
    } else {
        // copy
        while (count > 0) {
            // BIOS always transfers 32 bytes at a time
            for (int i = 0; i < 8; i++) {
                CPUWriteMemory(dest, (source > kSourceOpenBus ? 0xBAFFFFFB : CPUReadMemory(source)));
                source += 4;
                dest += 4;
            }
            count -= 8;
        }
    }
}

void GBA::BIOS_Diff8bitUnFilterWram()
{
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("Diff8bitUnFilterWram: 0x%08x,0x%08x (VCOUNT=%d)\n", reg[0].I,
            reg[1].I, VCOUNT);
    }
#endif

    uint32_t source = reg[0].I;
    uint32_t dest = reg[1].I;

    uint32_t header = CPUReadMemory(source);
    source += 4;

    if (((source & 0xe000000) == 0) || (((source + ((header >> 8) & 0x1fffff)) & 0xe000000) == 0))
        return;

    int len = header >> 8;

    uint8_t data = CPUReadByte(source++);
    CPUWriteByte(dest++, data);
    len--;

    while (len > 0) {
        uint8_t diff = CPUReadByte(source++);
        data += diff;
        CPUWriteByte(dest++, data);
        len--;
    }
}

void GBA::BIOS_Diff8bitUnFilterVram()
{
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("Diff8bitUnFilterVram: 0x%08x,0x%08x (VCOUNT=%d)\n", reg[0].I,
            reg[1].I, VCOUNT);
    }
#endif

    uint32_t source = reg[0].I;
    uint32_t dest = reg[1].I;

    uint32_t header = CPUReadMemory(source);
    source += 4;

    if (((source & 0xe000000) == 0) || ((source + ((header >> 8) & 0x1fffff)) & 0xe000000) == 0)
        return;

    int len = header >> 8;

    uint8_t data = CPUReadByte(source++);
    uint16_t writeData = data;
    int shift = 8;
    int bytes = 1;

    while (len >= 2) {
        uint8_t diff = CPUReadByte(source++);
        data += diff;
        writeData |= (data << shift);
        bytes++;
        shift += 8;
        if (bytes == 2) {
            CPUWriteHalfWord(dest, writeData);
            dest += 2;
            len -= 2;
            bytes = 0;
            writeData = 0;
            shift = 0;
        }
    }
}

void GBA::BIOS_Diff16bitUnFilter()
{
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("Diff16bitUnFilter: 0x%08x,0x%08x (VCOUNT=%d)\n", reg[0].I,
            reg[1].I, VCOUNT);
    }
#endif

    uint32_t source = reg[0].I;
    uint32_t dest = reg[1].I;

    uint32_t header = CPUReadMemory(source);
    source += 4;

    if (((source & 0xe000000) == 0) || ((source + ((header >> 8) & 0x1fffff)) & 0xe000000) == 0)
        return;

    int len = header >> 8;

    uint16_t data = DowncastU16(CPUReadHalfWord(source));
    source += 2;
    CPUWriteHalfWord(dest, data);
    dest += 2;
    len -= 2;

    while (len >= 2) {
        uint16_t diff = DowncastU16(CPUReadHalfWord(source));
        source += 2;
        data += diff;
        CPUWriteHalfWord(dest, data);
        dest += 2;
        len -= 2;
    }
}

void GBA::BIOS_Div()
{
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("Div: 0x%08x,0x%08x (VCOUNT=%d)\n",
            reg[0].I,
            reg[1].I,
            VCOUNT);
    }
#endif

    int32_t numer = (int32_t)reg[0].I;
    int32_t denom = (int32_t)reg[1].I;
    if (denom == 0) {
        // Real BIOS hangs for |numer| > 1; HLE approximation to avoid infinite loop.
        reg[0].I = (numer >= 0) ? 1u : (uint32_t)-1;
        reg[1].I = (uint32_t)numer;
        reg[3].I = 1;
    } else if (denom == -1 && numer == INT32_MIN) {
        // abs(INT32_MIN) overflows; BIOS RSB wraps to INT32_MIN. Match that.
        reg[0].I = (uint32_t)INT32_MIN;
        reg[1].I = 0;
        reg[3].I = (uint32_t)INT32_MIN;
    } else {
        div_t result = div((int)numer, (int)denom);
        reg[0].I = (uint32_t)result.quot;
        reg[1].I = (uint32_t)result.rem;
        reg[3].I = (uint32_t)abs(result.quot);
    }
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("Div: return=0x%08x,0x%08x,0x%08x\n",
            reg[0].I,
            reg[1].I,
            reg[3].I);
    }
#endif
}

void GBA::BIOS_DivARM()
{
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("DivARM: 0x%08x, (VCOUNT=%d)\n",
            reg[0].I,
            VCOUNT);
    }
#endif

    uint32_t temp = reg[0].I;
    reg[0].I = reg[1].I;
    reg[1].I = temp;
    BIOS_Div();
}

void GBA::BIOS_HuffUnComp()
{
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("HuffUnComp: 0x%08x,0x%08x (VCOUNT=%d)\n",
            reg[0].I,
            reg[1].I,
            VCOUNT);
    }
#endif

    uint32_t source = reg[0].I;
    uint32_t dest = reg[1].I;

    uint32_t header = CPUReadMemory(source);
    source += 4;

    if (((source & 0xe000000) == 0) || ((source + ((header >> 8) & 0x1fffff)) & 0xe000000) == 0)
        return;

    uint8_t treeSize = CPUReadByte(source++);

    uint32_t treeStart = source;

    source += ((treeSize + 1) << 1) - 1; // minus because we already skipped one byte

    int len = header >> 8;

    uint32_t mask = 0x80000000;
    uint32_t data = CPUReadMemory(source);
    source += 4;

    int pos = 0;
    uint8_t rootNode = CPUReadByte(treeStart);
    uint8_t currentNode = rootNode;
    bool writeData = false;
    int byteShift = 0;
    int byteCount = 0;
    uint32_t writeValue = 0;

    if ((header & 0x0F) == 8) {
        while (len > 0) {
            // take left
            if (pos == 0)
                pos++;
            else
                pos += (((currentNode & 0x3F) + 1) << 1);

            if (data & mask) {
                // right
                if (currentNode & 0x40)
                    writeData = true;
                currentNode = CPUReadByte(treeStart + pos + 1);
            } else {
                // left
                if (currentNode & 0x80)
                    writeData = true;
                currentNode = CPUReadByte(treeStart + pos);
            }

            if (writeData) {
                writeValue |= (currentNode << byteShift);
                byteCount++;
                byteShift += 8;

                pos = 0;
                currentNode = rootNode;
                writeData = false;

                if (byteCount == 4) {
                    byteCount = 0;
                    byteShift = 0;
                    CPUWriteMemory(dest, writeValue);
                    writeValue = 0;
                    dest += 4;
                    len -= 4;
                }
            }
            mask >>= 1;
            if (mask == 0) {
                mask = 0x80000000;
                data = CPUReadMemory(source);
                source += 4;
            }
        }
    } else {
        int halfLen = 0;
        int value = 0;
        while (len > 0) {
            // take left
            if (pos == 0)
                pos++;
            else
                pos += (((currentNode & 0x3F) + 1) << 1);

            if ((data & mask)) {
                // right
                if (currentNode & 0x40)
                    writeData = true;
                currentNode = CPUReadByte(treeStart + pos + 1);
            } else {
                // left
                if (currentNode & 0x80)
                    writeData = true;
                currentNode = CPUReadByte(treeStart + pos);
            }

            if (writeData) {
                if (halfLen == 0)
                    value |= currentNode;
                else
                    value |= (currentNode << 4);

                halfLen += 4;
                if (halfLen == 8) {
                    writeValue |= (value << byteShift);
                    byteCount++;
                    byteShift += 8;

                    halfLen = 0;
                    value = 0;

                    if (byteCount == 4) {
                        byteCount = 0;
                        byteShift = 0;
                        CPUWriteMemory(dest, writeValue);
                        dest += 4;
                        writeValue = 0;
                        len -= 4;
                    }
                }
                pos = 0;
                currentNode = rootNode;
                writeData = false;
            }
            mask >>= 1;
            if (mask == 0) {
                mask = 0x80000000;
                data = CPUReadMemory(source);
                source += 4;
            }
        }
    }
}

void GBA::BIOS_LZ77UnCompVram()
{
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("LZ77UnCompVram: 0x%08x,0x%08x (VCOUNT=%d)\n",
            reg[0].I,
            reg[1].I,
            VCOUNT);
    }
#endif

    uint32_t source = reg[0].I;
    uint32_t dest = reg[1].I;

    uint32_t header = CPUReadMemory(source);
    source += 4;

    if (((source & 0xe000000) == 0) || ((source + ((header >> 8) & 0x1fffff)) & 0xe000000) == 0)
        return;

    int byteCount = 0;
    int byteShift = 0;
    uint32_t writeValue = 0;

    int len = header >> 8;

    while (len > 0) {
        uint8_t d = CPUReadByte(source++);

        for (int i = 0; i < 8; i++) {
            if (d & 0x80) {
                uint16_t data = CPUReadByte(source++) << 8;
                data |= CPUReadByte(source++);
                int length = (data >> 12) + 3;
                int offset = (data & 0x0FFF);
                uint32_t windowOffset = dest + byteCount - offset - 1;
                for (int i2 = 0; i2 < length; i2++) {
                    // VRAM can only be written as halfwords, so one byte may
                    // sit unflushed in writeValue. If the LZ77 back-reference
                    // points into that pending byte, read it from writeValue
                    // rather than VRAM (where the write hasn't happened yet).
                    uint8_t b;
                    if (byteCount > 0 && windowOffset >= dest && windowOffset < dest + (uint32_t)byteCount) {
                        b = (uint8_t)(writeValue >> ((windowOffset - dest) * 8));
                    } else {
                        b = CPUReadByte(windowOffset);
                    }
                    windowOffset++;
                    writeValue |= (b << byteShift);
                    byteShift += 8;
                    byteCount++;

                    if (byteCount == 2) {
                        CPUWriteHalfWord(dest, DowncastU16(writeValue));
                        dest += 2;
                        byteCount = 0;
                        byteShift = 0;
                        writeValue = 0;
                    }
                    len--;
                }
            } else {
                writeValue |= (CPUReadByte(source++) << byteShift);
                byteShift += 8;
                byteCount++;
                if (byteCount == 2) {
                    CPUWriteHalfWord(dest, DowncastU16(writeValue));
                    dest += 2;
                    byteCount = 0;
                    byteShift = 0;
                    writeValue = 0;
                }
                len--;
            }

            d <<= 1;

            if (len <= 0) {
                // This can happen if the parameter was incorrectly set. Real
                // hardware does a buffer overflow so we do it here too.
                break;
            }
        }
    }

    reg[0].I = source;
    reg[1].I = dest;
    reg[3].I = 0;
}

void GBA::BIOS_LZ77UnCompWram()
{
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("LZ77UnCompWram: 0x%08x,0x%08x (VCOUNT=%d)\n", reg[0].I, reg[1].I,
            VCOUNT);
    }
#endif

    uint32_t source = reg[0].I;
    uint32_t dest = reg[1].I;

    uint32_t header = CPUReadMemory(source);
    source += 4;

    if (((source & 0xe000000) == 0) || ((source + ((header >> 8) & 0x1fffff)) & 0xe000000) == 0)
        return;

    int len = header >> 8;

    while (len > 0) {
        uint8_t d = CPUReadByte(source++);

        for (int i = 0; i < 8; i++) {
            if (d & 0x80) {
                uint16_t data = CPUReadByte(source++) << 8;
                data |= CPUReadByte(source++);
                int length = (data >> 12) + 3;
                int offset = (data & 0x0FFF);
                uint32_t windowOffset = dest - offset - 1;
                for (int i2 = 0; i2 < length; i2++) {
                    CPUWriteByte(dest++, CPUReadByte(windowOffset++));
                    len--;
                }
            } else {
                CPUWriteByte(dest++, CPUReadByte(source++));
                len--;
            }

            d <<= 1;

            if (len <= 0) {
                // This can happen if the parameter was incorrectly set. Real
                // hardware does a buffer overflow so we do it here too.
                break;
            }
        }
    }

    reg[0].I = source;
    reg[1].I = dest;
    reg[3].I = 0;
}

void GBA::BIOS_ObjAffineSet()
{
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("ObjAffineSet: 0x%08x,0x%08x,0x%08x,0x%08x (VCOUNT=%d)\n",
            reg[0].I,
            reg[1].I,
            reg[2].I,
            reg[3].I,
            VCOUNT);
    }
#endif

    uint32_t src = reg[0].I;
    uint32_t dest = reg[1].I;
    int num = reg[2].I;
    int offset = reg[3].I;

    for (int i = 0; i < num; i++) {
        int16_t rx = (int16_t)CPUReadHalfWordSigned(src);
        src += 2;
        int16_t ry = (int16_t)CPUReadHalfWordSigned(src);
        src += 2;
        uint16_t theta = DowncastU16(CPUReadHalfWord(src) >> 8);
        src += 4; // keep structure alignment

        int32_t a = (int32_t)sineTable[(theta + 0x40) & 255];
        int32_t b = (int32_t)sineTable[theta];

        int16_t dx = Downcast16((((int32_t)rx * a) >> 14));
        int16_t dmx = Downcast16(((int32_t)rx * b) >> 14);
        int16_t dy = Downcast16(((int32_t)ry * b) >> 14);
        int16_t dmy = Downcast16(((int32_t)ry * a) >> 14);

        CPUWriteHalfWord(dest, dx);
        dest += offset;
        CPUWriteHalfWord(dest, -dmx);
        dest += offset;
        CPUWriteHalfWord(dest, dy);
        dest += offset;
        CPUWriteHalfWord(dest, dmy);
        dest += offset;
    }
}

void GBA::BIOS_RegisterRamReset(uint32_t flags)
{
    // no need to trace here. this is only called directly from GBA.cpp
    // to emulate bios initialization

    CPUUpdateRegister(0x0, 0x80);

    if (flags) {
        if (flags & 0x01) {
            // clear work RAM
            memset(g_workRAM, 0, SIZE_WRAM);
        }
        if (flags & 0x02) {
            // clear internal RAM
            memset(g_internalRAM, 0, 0x7e00); // don't clear 0x7e00-0x7fff
        }
        if (flags & 0x04) {
            // clear palette RAM
            memset(g_paletteRAM, 0, 0x400);
        }
        if (flags & 0x08) {
            // clear VRAM
            memset(g_vram, 0, 0x18000);
        }
        if (flags & 0x10) {
            // clean OAM
            memset(g_oam, 0, 0x400);
        }

        if (flags & 0x80) {
            int i;
            for (i = 0; i < 0x10; i++)
                CPUUpdateRegister(0x200 + i * 2, 0);

            for (i = 0; i < 0xF; i++)
                CPUUpdateRegister(0x4 + i * 2, 0);

            for (i = 0; i < 0x20; i++)
                CPUUpdateRegister(0x20 + i * 2, 0);

            for (i = 0; i < 0x18; i++)
                CPUUpdateRegister(0xb0 + i * 2, 0);

            CPUUpdateRegister(0x130, 0);
            CPUUpdateRegister(0x20, 0x100);
            CPUUpdateRegister(0x30, 0x100);
            CPUUpdateRegister(0x26, 0x100);
            CPUUpdateRegister(0x36, 0x100);
        }

        if (flags & 0x20) {
            int i;
            for (i = 0; i < 8; i++)
                CPUUpdateRegister(0x110 + i * 2, 0);
            CPUUpdateRegister(0x134, 0x8000);
            for (i = 0; i < 7; i++)
                CPUUpdateRegister(0x140 + i * 2, 0);
        }

        if (flags & 0x40) {
            int i;
            CPUWriteByte(0x4000084, 0);
            CPUWriteByte(0x4000084, 0x80);
            CPUWriteMemory(0x4000080, 0x880e0000);
            CPUUpdateRegister(0x88, CPUReadHalfWord(0x4000088) & 0x3ff);
            CPUWriteByte(0x4000070, 0x70);
            for (i = 0; i < 8; i++)
                CPUUpdateRegister(0x90 + i * 2, 0);
            CPUWriteByte(0x4000070, 0);
            for (i = 0; i < 8; i++)
                CPUUpdateRegister(0x90 + i * 2, 0);
            CPUWriteByte(0x4000084, 0);
        }
    }
}

void GBA::BIOS_RegisterRamReset()
{
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("RegisterRamReset: 0x%08x (VCOUNT=%d)\n",
            reg[0].I,
            VCOUNT);
    }
#endif

    BIOS_RegisterRamReset(reg[0].I);
}

void GBA::BIOS_RLUnCompVram()
{
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("RLUnCompVram: 0x%08x,0x%08x (VCOUNT=%d)\n",
            reg[0].I,
            reg[1].I,
            VCOUNT);
    }
#endif

    uint32_t source = reg[0].I;
    uint32_t dest = reg[1].I;

    uint32_t header = CPUReadMemory(source & 0xFFFFFFFC);
    source += 4;

    if (((source & 0xe000000) == 0) || ((source + ((header >> 8) & 0x1fffff)) & 0xe000000) == 0)
        return;

    int len = header >> 8;
    int byteCount = 0;
    int byteShift = 0;
    uint32_t writeValue = 0;

    while (len > 0) {
        uint8_t d = CPUReadByte(source++);
        int l = d & 0x7F;
        if (d & 0x80) {
            uint8_t data = CPUReadByte(source++);
            l += 3;
            for (int i = 0; i < l; i++) {
                writeValue |= (data << byteShift);
                byteShift += 8;
                byteCount++;

                if (byteCount == 2) {
                    CPUWriteHalfWord(dest, DowncastU16(writeValue));
                    dest += 2;
                    byteCount = 0;
                    byteShift = 0;
                    writeValue = 0;
                }
                len--;
                if (len == 0)
                    return;
            }
        } else {
            l++;
            for (int i = 0; i < l; i++) {
                writeValue |= (CPUReadByte(source++) << byteShift);
                byteShift += 8;
                byteCount++;
                if (byteCount == 2) {
                    CPUWriteHalfWord(dest, DowncastU16(writeValue));
                    dest += 2;
                    byteCount = 0;
                    byteShift = 0;
                    writeValue = 0;
                }
                len--;
                if (len == 0)
                    return;
            }
        }
    }
}

void GBA::BIOS_RLUnCompWram()
{
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("RLUnCompWram: 0x%08x,0x%08x (VCOUNT=%d)\n",
            reg[0].I,
            reg[1].I,
            VCOUNT);
    }
#endif

    uint32_t source = reg[0].I;
    uint32_t dest = reg[1].I;

    uint32_t header = CPUReadMemory(source & 0xFFFFFFFC);
    source += 4;

    if (((source & 0xe000000) == 0) || ((source + ((header >> 8) & 0x1fffff)) & 0xe000000) == 0)
        return;

    int len = header >> 8;

    while (len > 0) {
        uint8_t d = CPUReadByte(source++);
        int l = d & 0x7F;
        if (d & 0x80) {
            uint8_t data = CPUReadByte(source++);
            l += 3;
            for (int i = 0; i < l; i++) {
                CPUWriteByte(dest++, data);
                len--;
                if (len == 0)
                    return;
            }
        } else {
            l++;
            for (int i = 0; i < l; i++) {
                CPUWriteByte(dest++, CPUReadByte(source++));
                len--;
                if (len == 0)
                    return;
            }
        }
    }
}

void GBA::BIOS_SoftReset()
{
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("SoftReset: (VCOUNT=%d)\n", VCOUNT);
    }
#endif

    armState = true;
    armMode = 0x1F;
    armIrqEnable = true;
    C_FLAG = V_FLAG = N_FLAG = Z_FLAG = false;
    for (int i = 0; i <= 12; i++)
        reg[i].I = 0;
    reg[13].I = 0x03007F00;
    reg[16].I = 0x00000000;
    reg[R13_IRQ].I = 0x03007FA0;
    reg[R14_IRQ].I = 0x00000000;
    reg[SPSR_IRQ].I = 0x00000000;
    reg[R13_SVC].I = 0x03007FE0;
    reg[R14_SVC].I = 0x00000000;
    reg[SPSR_SVC].I = 0x00000000;
    uint8_t b = g_internalRAM[0x7ffa];

    memset(&g_internalRAM[0x7e00], 0, 0x200);

    if (b)
        armNextPC = 0x02000000;
    else
        armNextPC = no_cartridge ? (uint32_t)kJoyBootAddress : 0x08000000;
    reg[14].I = armNextPC;
    reg[15].I = armNextPC + 4;
}

void GBA::BIOS_Sqrt()
{
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("Sqrt: %08x (VCOUNT=%2d)\n",
            reg[0].I,
            VCOUNT);
    }
#endif
    reg[0].I = (uint32_t)sqrt((double)reg[0].I);
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("Sqrt: return=%08x\n",
            reg[0].I);
    }
#endif
}

#define ADBITS_MASK 0x3FU


bool GBA::BIOS_SndDriver_ba4(uint32_t r0, uint32_t r4r12)
{
    if (r4r12) {
        r4r12 = r4r12 & ~0xFE000000;
        r4r12 += r0;
        if (!((r0 & 0x0E000000) && (r4r12 & 0x0E000000)))
            return true;
    }

    return false;
}

void GBA::BIOS_SndDriver_b4c(uint32_t r0, uint32_t r1, uint32_t r2)
{
    // @r4
    uint32_t r4 = 4 * r2 & 0x7FFFFF;
    bool ok = BIOS_SndDriver_ba4(r0, r4); // aka b9c

#if 0
    int v3; // r4@1
    int v4; // r0@1
    int v5; // r1@1
    int v6; // r2@1
    char v7; // zf@1
    signed int v8; // r5@2
    int v9; // r5@4
    int v10; // r3@6
    int v11; // r3@10
    unsigned int v12; // r4@11
    unsigned short v13; // r3@13
#endif

    // 0b56
    if (!ok) {
        uint32_t r5 = 0; //v8
        if (r2 >= (1 << (27 - 1))) //v6
        {
            r5 = r1 + r4;
            if (r2 >= (1 << (25 - 1))) {
                uint32_t r3 = CPUReadMemory(r0);
                while (r1 < r5) {
                    CPUWriteMemory(r1, r3);
                    r1 += 4;
                }
            } else // @todo 0b6e
            {
#if 0
          while ( v5 < v9 )
          {
            v11 = *(_DWORD *)v4;
            v4 += 4;
            *(_DWORD *)v5 = v11;
            v5 += 4;
          }
#endif
            }
        } else // @todo 0b78
        {
#if 0
        v12 = (unsigned int)v3 >> 1;
        if ( __CFSHR__(v6, 25) )
        {
          v13 = *(_WORD *)v4;
          while ( v8 < (signed int)v12 )
          {
            *(_WORD *)(v5 + v8) = v13;
            v8 += 2;
          }
        }
        else
        {
          while ( v8 < (signed int)v12 )
          {
            *(_WORD *)(v5 + v8) = *(_WORD *)(v4 + v8);
            v8 += 2;
          }
        }
#endif
        }
    }
    // 0x0b96
}

int32_t GBA::BIOS_SndDriver_3e4(uint32_t const r0a, uint32_t const r1a)
{
    int32_t r0 = (int32_t)r1a;
    int32_t r1 = (int32_t)r0a;
    uint32_t v5 = r0 & 0x80000000;
    int32_t r12;
    int32_t r2;
    bool gtr;

    if ((r1 & 0x80000000) != 0)
        r1 = -r1;
    r12 = r0; //v5 ^ (r0 >> 32);
    if (r0 < 0)
        r0 = -r0;
    r2 = r1;

    do {
        int32_t r0_rsh = ((uint32_t)r0 >> 1);
        gtr = (r2 >= r0_rsh);
        if (r2 <= r0_rsh)
            r2 *= 2;
    } while (!gtr);

    while (1) {
        v5 += (r0 >= r2) + v5;
        if (r0 >= r2)
            r0 -= r2;
        if (r2 == r1)
            break;
        r2 = ((uint32_t)r2 >> 1);
    }

    if ((r12 << 1) == 0)
        return 0 - v5;

    return v5;
}

void GBA::BIOS_SndDriverSub1(uint32_t p1)
{
    uint8_t local1 = DowncastU8((p1 & 0x000F0000) >> 16); // param is r0
    uint32_t const puser1 = CPUReadMemory(0x3007FF0); // 7FC0 + 0x30

    // Store something
    CPUWriteByte(puser1 + 8, local1);

    // Samples in a frame, for the frequencies 5734 to 42048 Hz.
    static const uint16_t kSamples[12] = {
        96, 132, 176, 224, 264, 304, 352, 448, 528, 608, 672, 704
    };
    uint32_t r0 = (local1 >= 1 && local1 <= 12) ? kSamples[local1 - 1] : 0;
    if (r0 == 0)
        return;
    CPUWriteMemory(puser1 + 0x10, r0);

    uint32_t r1 = 0x630;
    uint32_t const r4 = r0;

    // 0x172c
    r0 = BIOS_SndDriver_3e4(r0, r1);
    CPUWriteByte(puser1 + 0xB, DowncastU8(r0));

    uint32_t x = 0x91d1b * r4;
    r1 = x + 0x1388;
    r0 = 0x1388 << 1;
    r0 = BIOS_SndDriver_3e4(r0, r1);
    CPUWriteMemory(puser1 + 0x14, r0);

    r1 = 1 << 24;
    r0 = BIOS_SndDriver_3e4(r0, r1) + 1;
    r0 /= 2;
    CPUWriteMemory(puser1 + 0x18, r0);

    // 0x1750
    uint32_t r4basesnd = 0x4000100;
    r0 = r4;
    r1 = 0x44940;
    CPUWriteHalfWord(r4basesnd + 2, 0);
    r0 = BIOS_SndDriver_3e4(r0, r1);
    r0 = (1 << 16) - r0;
    CPUWriteHalfWord(r4basesnd + 0, DowncastU16(r0));

    // sub 0x18c8 is unrolled here
    r1 = 0x5b << 9;
    CPUWriteHalfWord(base1 + 6, DowncastU16(r1));
    CPUWriteHalfWord(base1 + 0x12, DowncastU16(r1));

    // 0x176a, @todo busy loop here
    r0 = 0x4000000;
    //do
    {
        r1 = CPUReadByte(r0 + 6);
    } //while (r1 != 0x9F);

    CPUWriteHalfWord(r4basesnd + 2, 0x80);
}

void GBA::BIOS_SndDriverInit()
{
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("SndDriverInit: WaveData=%08x mk=%08x fp=%08x\n",
            reg[0].I,
            reg[1].I,
            reg[2].I);
    }
#endif

    // 7FC0 + 0x30
    uint32_t const puser1 = 0x3007FF0;
    uint32_t const user1 = reg[0].I;

    uint32_t base3 = 0x040000BC;
    //uint32_t base4 = 0x03007FF0;

    CPUWriteHalfWord(base1 + 6, 0);
    CPUWriteHalfWord(base1 + 0x12, 0);

    CPUWriteHalfWord(base2 + 4, 0x8F);
    CPUWriteHalfWord(base2 + 2, 0xA90E);

    uint16_t val9 = DowncastU16(CPUReadHalfWord(base2 + 9));
    CPUWriteHalfWord(base2 + 9, val9 & ADBITS_MASK); // DA?

    CPUWriteMemory(base3 + 0, (user1 + 0x350)); //0x350, 640int
    CPUWriteMemory(base1 + 0, 0x40000A0);
    CPUWriteMemory(base1 + 8, user1 + 0x980); // the right channel's buffer
    CPUWriteMemory(base1 + 12, 0x40000A4);
    CPUWriteMemory(puser1, user1);

    uint32_t const r2 = 0x050003EC;
    uint32_t const sp = reg[13].I; // 0x03003c98;
    CPUWriteMemory(sp, 0);
    BIOS_SndDriver_b4c(sp, user1, r2);

    // 0x16b0
    CPUWriteByte(user1 + 0x6, 0x8);
    CPUWriteByte(user1 + 0x7, 0xF);
    CPUWriteMemory(user1 + 0x38, 0x2425);
    CPUWriteMemory(user1 + 0x28, 0x1709);
    CPUWriteMemory(user1 + 0x2C, 0x1709);
    CPUWriteMemory(user1 + 0x30, 0x1709);
    CPUWriteMemory(user1 + 0x3C, 0x1709);
    CPUWriteMemory(user1 + 0x34, 0x3738);

    BIOS_SndDriverSub1(0x40000);

    CPUWriteMemory(user1, 0x68736D53); // this ret is common among funcs
}

void GBA::BIOS_SndDriverMode()
{
    uint32_t input = reg[0].I;
    uint32_t const puser1 = CPUReadMemory(0x3007FF0); // 7FC0 + 0x30
    uint32_t user1 = CPUReadMemory(puser1);

    if (user1 == 0x68736D53) {
        CPUWriteMemory(puser1, (++user1)); // this guard is common for funcs, unify

        // reverb values at bits 0...7
        uint8_t revb = (input & 0xFF);
        if (revb) {
            revb &= 0x7F; // without the enable bit
            CPUWriteByte(puser1 + 5, revb);
        }
        // direct sound multi channels at bits 8...11
        uint8_t chc = (input & 0xF00) >> 8;
        if (chc > 0) {
            CPUWriteByte(puser1 + 6, chc);
            uint32_t puser2 = puser1 + 7 + 0x49;
            int count = 12;
            while (count--) {
                CPUWriteByte(puser2, 0);
                puser2 += 0x40;
            }
        }
        // direct sound master volume at bits 12...15
        uint8_t chv = (input & 0xF000) >> 12;
        if (chv > 0) {
            CPUWriteByte(puser1 + 7, chv);
        }
        // DA converter bits at bits 20...23
        uint32_t dab = (input & 0x00B00000);
        if (dab) {
            // Bits 14 and 15 of SOUNDBIAS, the amplitude resolution.
            const uint32_t bias = CPUReadHalfWord(0x4000088) & 0x3FFF;
            CPUWriteHalfWord(0x4000088, DowncastU16(bias | ((dab & 0x00300000) >> 6)));
        }
        // Playback frequency at bits 16...19
        uint32_t pbf = (input & 0x000F0000);
        if (pbf) {
            // Modifies puser1/user1
            BIOS_SndDriverVSyncOff();

            // another sub at 180c
            BIOS_SndDriverSub1(pbf);
        }
        CPUWriteMemory(puser1, (--user1));
    }
}

// Mixes a frame's samples of the direct sound channels. The BIOS also calls the
// game's own functions for the music and for the Game Boy's channels, at 0x20
// and 0x28, which this does not.
void GBA::BIOS_SndDriverMain()
{
    uint32_t const puser1 = CPUReadMemory(0x3007FF0); // the driver's state
    uint32_t const ident = 0x68736D53;
    uint32_t const other_channel = 0x630; // from the right's buffer to the left's

    if (CPUReadMemory(puser1) != ident)
        return;
    CPUWriteMemory(puser1, ident + 1); // busy

    uint8_t const counter = CPUReadByte(puser1 + 0x4);
    uint8_t const reverb = CPUReadByte(puser1 + 0x5);
    uint8_t const channels = CPUReadByte(puser1 + 0x6);
    uint32_t const master_volume = CPUReadByte(puser1 + 0x7) + 1;
    uint32_t const samples = CPUReadMemory(puser1 + 0x10);
    uint32_t const pcm_freq = CPUReadMemory(puser1 + 0x14);
    uint32_t const div_freq = CPUReadMemory(puser1 + 0x18);

    // The buffer is for as many frames as the DMA counter counts.
    uint32_t const first = puser1 + 0x350;
    uint32_t out = first;
    if (counter > 1)
        out += samples * (CPUReadByte(puser1 + 0xB) - (counter - 1));

    if (pcm_freq == 0 || samples > other_channel) {
        CPUWriteMemory(puser1, ident); // not set up
        return;
    }

    for (uint32_t i = 0; i < samples; i++) {
        int32_t value = 0;
        if (reverb) {
            // The frame that is there now, the oldest, and the one after it.
            uint32_t const next = (counter == 2 ? first : out + samples) + i;
            value = (int8_t)CPUReadByte(out + i) + (int8_t)CPUReadByte(out + i + other_channel)
                + (int8_t)CPUReadByte(next) + (int8_t)CPUReadByte(next + other_channel);
            value = (value * reverb) >> 9;
            if (value & 0x80)
                value++;
        }
        CPUWriteByte(out + i, (uint8_t)value);
        CPUWriteByte(out + i + other_channel, (uint8_t)value);
    }

    enum { kStart = 0x80, kStop = 0x40, kLoop = 0x10, kEcho = 0x04,
        kEnvelope = 0x03, kAttack = 3, kDecay = 2 };

    for (uint32_t i = 0; i < channels; i++) {
        uint32_t const ch = puser1 + 0x50 + i * 0x40;
        uint8_t status = CPUReadByte(ch);
        uint32_t const wave = CPUReadMemory(ch + 0x24);
        uint32_t volume = CPUReadByte(ch + 0x9);
        uint32_t const echo_volume = CPUReadByte(ch + 0xC);

        if (!(status & (kStart | kStop | kEcho | kEnvelope)))
            continue;

        bool stopped = false;
        bool attack = false;
        bool fade_out = false;
        if (status & kStart) {
            if (status & kStop) {
                stopped = true;
            } else {
                status = kAttack;
                CPUWriteMemory(ch + 0x28, wave + 0x10);
                CPUWriteMemory(ch + 0x18, CPUReadMemory(wave + 0xC));
                CPUWriteMemory(ch + 0x1C, 0);
                volume = 0;
                if (CPUReadByte(wave + 0x3) & 0xC0)
                    status |= kLoop;
                attack = true;
            }
        } else if (status & kEcho) {
            uint8_t const left = (uint8_t)(CPUReadByte(ch + 0xD) - 1);
            CPUWriteByte(ch + 0xD, left);
            stopped = left == 0 || left == 0xFF;
        } else if (status & kStop) {
            volume = (volume * CPUReadByte(ch + 0x7)) >> 8;
            fade_out = volume <= echo_volume;
        } else if ((status & kEnvelope) == kDecay) {
            uint32_t const sustain = CPUReadByte(ch + 0x6);
            volume = (volume * CPUReadByte(ch + 0x5)) >> 8;
            if (volume <= sustain) {
                volume = sustain;
                if (sustain == 0)
                    fade_out = true;
                else
                    status--;
            }
        } else if ((status & kEnvelope) == kAttack) {
            attack = true;
        }
        if (attack) {
            volume += CPUReadByte(ch + 0x4);
            if (volume >= 0xFF) {
                volume = 0xFF;
                status--;
            }
        }
        if (fade_out) {
            volume = echo_volume;
            if (volume == 0)
                stopped = true;
            else
                status |= kEcho;
        }
        if (stopped) {
            CPUWriteByte(ch, 0);
            continue;
        }

        CPUWriteByte(ch, status);
        CPUWriteByte(ch + 0x9, DowncastU8(volume));
        uint32_t const level = (master_volume * volume) >> 4;
        int32_t const right = (uint8_t)((CPUReadByte(ch + 0x2) * level) >> 8);
        int32_t const left = (uint8_t)((CPUReadByte(ch + 0x3) * level) >> 8);
        CPUWriteByte(ch + 0xA, (uint8_t)right);
        CPUWriteByte(ch + 0xB, (uint8_t)left);

        uint32_t loop_start = 0;
        uint32_t loop_size = 0;
        if (status & kLoop) {
            loop_start = CPUReadMemory(wave + 0x8);
            loop_size = CPUReadMemory(wave + 0xC) - loop_start;
            loop_start += wave + 0x10;
        }

        uint32_t left_over = CPUReadMemory(ch + 0x18); // of the wave
        uint32_t at = CPUReadMemory(ch + 0x28);
        uint32_t phase = CPUReadMemory(ch + 0x1C);
        uint32_t const freq = CPUReadMemory(ch + 0x20);
        bool const fixed = (CPUReadByte(ch + 0x1) & 8) != 0;

        // On to a later sample of the wave, or of the loop in it. False at the
        // wave's end.
        auto advance = [&](uint32_t steps) {
            if (steps < left_over) {
                left_over -= steps;
                at += steps;
            } else if (loop_size) {
                steps = (steps - left_over) % loop_size;
                left_over = loop_size - steps;
                at = loop_start + steps;
            } else {
                return false;
            }
            return true;
        };

        for (uint32_t n = 0; n < samples && !stopped; n++) {
            // The step after a frame's last sample is left for the next frame.
            if (!fixed && phase >= pcm_freq) {
                stopped = !advance(phase / pcm_freq);
                phase %= pcm_freq;
                if (stopped)
                    break;
            }
            int32_t value = (int8_t)CPUReadByte(at);
            if (!fixed) {
                int32_t const step = (int8_t)CPUReadByte(at + 1) - value;
                value += (int32_t)((uint32_t)step * phase * div_freq) >> 23;
                phase += freq;
            }
            uint32_t const r = out + n;
            uint32_t const l = r + other_channel;
            CPUWriteByte(r, (uint8_t)(CPUReadByte(r) + ((value * right) >> 8)));
            CPUWriteByte(l, (uint8_t)(CPUReadByte(l) + ((value * left) >> 8)));
            if (fixed)
                stopped = !advance(1);
        }
        if (stopped) {
            CPUWriteByte(ch, 0);
            continue;
        }

        CPUWriteMemory(ch + 0x1C, phase);
        CPUWriteMemory(ch + 0x18, left_over);
        CPUWriteMemory(ch + 0x28, at);
    }

    CPUWriteMemory(puser1, ident);
}

// fully implemented @ 0x210c
void GBA::BIOS_SndDriverVSync()
{
    uint32_t const puser1 = CPUReadMemory(0x3007FF0); // @todo some sound area, make it common.
    uint32_t const user1 = CPUReadMemory(puser1);

    if (user1 == 0x68736D53) {
        uint8_t v1 = CPUReadByte(puser1 + 4);
        int8_t v1i = v1 - 1;
        CPUWriteByte(puser1 + 4, v1i);
        if (v1 <= 1) {
            uint8_t v2 = CPUReadByte(puser1 + 0xB); //11
            uint32_t base3 = 0x040000D2;
            CPUWriteByte(puser1 + 4, v2);

            CPUWriteHalfWord(base1 + 0x6, 0);
            CPUWriteHalfWord(base3, 0);
            CPUWriteHalfWord(base1 + 0x6, 0xB600);
            CPUWriteHalfWord(base3, 0xB600); //-18944
        }
    }
}

void GBA::BIOS_SndDriverVSyncOff()
{
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("SndDriverVSyncOff: (VCOUNT = %2d)\n",
            VCOUNT);
    }
#endif

    uint32_t const puser1 = CPUReadMemory(0x3007FF0); // 7FC0 + 0x30
    uint32_t user1 = CPUReadMemory(puser1);

    if (user1 == 0x68736D53 || user1 == 0x68736D54) {
        CPUWriteMemory(puser1, (++user1)); // this guard is common for funcs, unify

        CPUWriteHalfWord(base1 + 0x6, 0);
        CPUWriteHalfWord(base1 + 0x12, 0);
        CPUWriteByte(puser1 + 4, 0);

        uint32_t r1 = puser1 + 0x350;
        uint32_t r2 = 0x05000318;
        uint32_t sp = reg[13].I; //0x03003c94;

        CPUWriteMemory(sp, 0);
        BIOS_SndDriver_b4c(sp, r1, r2);

        user1 = CPUReadMemory(puser1); // 0x18aa
        CPUWriteMemory(puser1, (--user1)); // this ret is common among funcs
    }
    //0x18b0
}

void GBA::BIOS_SndDriverVSyncOn()
{
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("SndDriverVSyncOn: (VCOUNT = %2d)\n",
            VCOUNT);
    }
#endif

    const uint16_t r1 = 0xB600; // 91 << 9
    CPUWriteHalfWord(base1 + 0x6, r1);
    CPUWriteHalfWord(base1 + 0x12, r1);
}

// This functions is verified but lacks proper register settings before calling user func
// it might be that user func modifies or uses those?
// r7 should be puser1, r6 should be flags, ....
void GBA::BIOS_SndChannelClear()
{
    uint32_t const puser1 = CPUReadMemory(0x3007FF0); // 7FC0 + 0x30
    uint32_t user1 = CPUReadMemory(puser1);

    if (user1 == 0x68736D53) {
        CPUWriteMemory(puser1, (++user1));
        uint32_t puser2 = puser1 + 0x7 + 0x49;

        int count = 12;
        while (count--) {
            CPUWriteByte(puser2, 0);
            puser2 += 0x40;
        }

        reg[4].I = CPUReadMemory(puser1 + 0x1c); //r5 -> some user thing
        if (reg[4].I != 0) {
            reg[3].I = 1; // r4 -> channel counter?
            int puser4 = puser1 + 0x2c;
            //reg[0].I = reg[3].I = 1; // r0 & r4 => 1

            while (reg[3].I <= 4) {
                // @todo does user func modify these?
                reg[0].I = reg[3].I << 24;
                reg[0].I >>= 24;

                // Get ptr to user func
                reg[1].I = CPUReadMemory(puser4);

                // @todo here we jump where r1 points; user func?
                // @todo might modify r6 also?

                // After call routines
                reg[3].I += 1; // r4 -> channel counter?
                reg[4].I += 0x40; // r5 -> some user thing
            }
            CPUWriteByte(reg[4].I, 0); // terminating record?
        }
        CPUWriteMemory(puser1, 0x68736D53);
    }
}

void GBA::BIOS_MidiKey2Freq()
{
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("MidiKey2Freq: WaveData=%08x mk=%08x fp=%08x\n",
            reg[0].I,
            reg[1].I,
            reg[2].I);
    }
#endif
    // 2^31 times 2^(n / 12): the twelve notes of an octave.
    static const uint32_t kNotes[12] = {
        2147483648U, 2275179671U, 2410468894U, 2553802834U,
        2705659852U, 2866546760U, 3037000500U, 3217589947U,
        3408917802U, 3611622603U, 3826380858U, 4053909305U
    };
    const uint64_t freq = CPUReadMemory(reg[0].I + 4);
    uint32_t key = reg[1].I & 0xFF;
    uint32_t fine = reg[2].I << 24;
    if (key > 178) {
        key = 178;
        fine = 0xFF000000U;
    }
    const uint32_t low = kNotes[key % 12] >> (14 - key / 12);
    const uint32_t high = kNotes[(key + 1) % 12] >> (14 - (key + 1) / 12);
    const uint32_t step = (uint32_t)(((uint64_t)(high - low) * fine) >> 32);
    reg[0].I = (uint32_t)((freq * (low + step)) >> 32);

#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("MidiKey2Freq: return %08x\n",
            reg[0].I);
    }
#endif
}

void GBA::BIOS_SndDriverJmpTableCopy()
{
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_SWI) {
        log("SndDriverJmpTableCopy: dest=%08x\n",
            reg[0].I);
    }
#endif
    for (int i = 0; i < 0x24; i++) {
        CPUWriteMemory(reg[0].I, 0x9c);
        reg[0].I += 4;
    }
}
