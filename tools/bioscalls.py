#!/usr/bin/env python3
"""Makes src/core/gba/internal/biosCalls.h, the GBA code of the built-in BIOS's
calls, from biosCalls.c. Needs clang and lld."""

import os
import struct
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from joyboot import picture  # noqa: E402

TEXT = "Waiting for player 1"
FLAGS = ["--target=armv4t-none-eabi", "-mcpu=arm7tdmi", "-mthumb", "-Os", "-std=c11",
         "-ffreestanding", "-fno-builtin", "-fomit-frame-pointer", "-ffunction-sections",
         "-fdata-sections", "-Wall", "-Wextra", "-Werror"]


def main():
    here = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../src/core/gba/internal")
    with tempfile.TemporaryDirectory() as tmp:
        obj, elf = os.path.join(tmp, "biosCalls.o"), os.path.join(tmp, "biosCalls.elf")
        words = ",".join("0x%Xu" % w for w in picture(TEXT))
        subprocess.check_call(["clang"] + FLAGS + ["-DPICTURE=" + words, "-c", "-o", obj,
                                                   os.path.join(here, "biosCalls.c")])
        subprocess.check_call(["ld.lld", "--gc-sections", "-T", os.path.join(here, "biosCalls.ld"),
                               "-o", elf, obj])
        if os.environ.get("KEEP_ELF"):
            subprocess.check_call(["cp", elf, os.environ["KEEP_ELF"]])
        data = open(elf, "rb").read()

    shoff, = struct.unpack_from("<I", data, 32)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 46)
    sections = [struct.unpack_from("<10I", data, shoff + i * shentsize) for i in range(shnum)]
    names = {}
    code = []
    for _, kind, flags, address, offset, size, link, _, _, _ in sections:
        if kind == 2:  # the symbols
            for at in range(offset, offset + size, 16):
                name, value = struct.unpack_from("<II", data, at)
                name += sections[link][4]
                names[data[name:data.index(b"\0", name)].decode()] = value
        elif kind == 1 and flags & 2 and size:
            assert address % 4 == 0
            words = data[offset:offset + size] + b"\0" * (-size % 4)
            code.append((address, struct.unpack("<%dI" % (len(words) // 4), words)))

    with open(os.path.join(here, "biosCalls.h"), "w", newline="\n") as out:
        out.write("// Made by tools/bioscalls.py from biosCalls.c; not to be edited.\n\n"
                  "#ifndef VBAM_CORE_GBA_INTERNAL_BIOSCALLS_H_\n"
                  "#define VBAM_CORE_GBA_INTERNAL_BIOSCALLS_H_\n\n"
                  "#include <cstdint>\n\n")
        for name in ("Entry", "CableEntry", "kCommands"):
            out.write("static const uint32_t kBios%s = 0x%X;\n" % (name.lstrip("k"), names[name]))
        out.write("\n// Runs of words: the address, how many, and the words.\n"
                  "static const uint32_t kBiosCallsCode[] = {\n")
        for address, words in sorted(code):
            out.write("    0x%X, %d,\n" % (address, len(words)))
            for i in range(0, len(words), 6):
                out.write("    " + ", ".join("0x%08X" % w for w in words[i:i + 6]) + ",\n")
        out.write("};\n\n#endif  // VBAM_CORE_GBA_INTERNAL_BIOSCALLS_H_\n")


if __name__ == "__main__":
    main()
