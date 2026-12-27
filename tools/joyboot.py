#!/usr/bin/env python3
"""Makes src/core/gba/internal/joyBoot.h, the program the built-in BIOS runs to
be started by a GameCube, from joyBoot.s. Needs clang."""

import os
import struct
import subprocess
import tempfile

TEXT = "Waiting for the GameCube"

# 5 by 7 pixels, a byte for each column with the top pixel in bit 0.
FONT = {
    " ": (0x00, 0x00, 0x00, 0x00, 0x00), "C": (0x3E, 0x41, 0x41, 0x41, 0x22),
    "G": (0x3E, 0x41, 0x49, 0x49, 0x7A), "W": (0x3F, 0x40, 0x38, 0x40, 0x3F),
    "1": (0x00, 0x42, 0x7F, 0x40, 0x00),
    "a": (0x20, 0x54, 0x54, 0x54, 0x78), "b": (0x7F, 0x48, 0x44, 0x44, 0x38),
    "e": (0x38, 0x54, 0x54, 0x54, 0x18), "f": (0x08, 0x7E, 0x09, 0x01, 0x02),
    "g": (0x18, 0xA4, 0xA4, 0xA4, 0x7C), "h": (0x7F, 0x08, 0x04, 0x04, 0x78),
    "i": (0x00, 0x44, 0x7D, 0x40, 0x00),
    "l": (0x00, 0x41, 0x7F, 0x40, 0x00), "p": (0xFC, 0x24, 0x24, 0x24, 0x18),
    "y": (0x1C, 0xA0, 0xA0, 0xA0, 0x7C), "m": (0x7C, 0x04, 0x18, 0x04, 0x78),
    "n": (0x7C, 0x08, 0x04, 0x04, 0x78), "o": (0x38, 0x44, 0x44, 0x44, 0x38),
    "r": (0x7C, 0x08, 0x04, 0x04, 0x08), "t": (0x04, 0x3F, 0x44, 0x40, 0x20),
    "u": (0x3C, 0x40, 0x40, 0x20, 0x7C),
}


def picture(text):
    columns = [c for char in text for c in FONT[char] + (0,)]
    left = (160 - len(columns)) // 2
    columns = [0] * left + columns + [0] * (160 - left - len(columns))
    words = []
    for row in range(8):
        bits = "".join(str((c >> row) & 1) for c in columns)
        words += [int(bits[i:i + 32], 2) for i in range(0, 160, 32)]
    return words


def text_section(path):
    data = open(path, "rb").read()
    shoff, = struct.unpack_from("<I", data, 32)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 46)
    sections = [struct.unpack_from("<10I", data, shoff + i * shentsize) for i in range(shnum)]
    names = sections[shstrndx][4]
    found = {}
    for s in sections:
        found[data[names + s[0]:data.index(b"\0", names + s[0])]] = s
    text = found[b".text"]
    code = list(struct.unpack_from("<%dI" % (text[5] // 4), data, text[4]))
    # The calls are left to the linker, though they stay in the section.
    rel = found.get(b".rel.text")
    for at in range(rel[4], rel[4] + rel[5], 8) if rel else ():
        offset, info = struct.unpack_from("<II", data, at)
        value, = struct.unpack_from("<I", data, found[b".symtab"][4] + (info >> 8) * 16 + 4)
        if info & 0xFF != 28:  # R_ARM_CALL
            raise SystemExit("joyBoot.s has a relocation that is not a call")
        code[offset // 4] = (code[offset // 4] & 0xFF000000) | (((value - offset - 8) >> 2) & 0xFFFFFF)
    return code


def main():
    here = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../src/core/gba/internal")
    with tempfile.TemporaryDirectory() as tmp:
        obj = os.path.join(tmp, "joyBoot.o")
        subprocess.check_call(["clang", "--target=armv4t-none-eabi", "-c", "-o", obj,
                               os.path.join(here, "joyBoot.s")])
        words = text_section(obj) + picture(TEXT)
    with open(os.path.join(here, "joyBoot.h"), "w", newline="\n") as out:
        out.write("// Made by tools/joyboot.py from joyBoot.s; not to be edited.\n\n"
                  "#ifndef VBAM_CORE_GBA_INTERNAL_JOYBOOT_H_\n"
                  "#define VBAM_CORE_GBA_INTERNAL_JOYBOOT_H_\n\n"
                  "#include <cstdint>\n\n"
                  "static const uint32_t kJoyBootCode[%d] = {\n" % len(words))
        for i in range(0, len(words), 6):
            out.write("    " + ", ".join("0x%08X" % w for w in words[i:i + 6]) + ",\n")
        out.write("};\n\n#endif  // VBAM_CORE_GBA_INTERNAL_JOYBOOT_H_\n")


if __name__ == "__main__":
    main()
