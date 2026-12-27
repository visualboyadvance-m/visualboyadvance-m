// A game that one console sends to another without a cartridge, with the
// built-in BIOS on both sides: its MultiBoot call, and what it runs with
// nothing in the slot. For the runners of the cable link (link_ipc_test,
// link_socket_runner), once their link is up. The sender's part of it that is a
// game's own, the start of the exchange, is done here.
//
// The sender takes a BIOS file from VBAM_TEST_GBA_BIOS; the receiver does not,
// as that BIOS wants the logo in the game.

#pragma once

#include <vector>

#include "core/base/port.h"

#include "link_test_support.h"

namespace multiboot {

constexpr uint32_t kProgram = 0x02000000;
constexpr uint32_t kHeader = 0xc0;
constexpr uint32_t kSize = 0xc0 + 0x1000;
constexpr uint32_t kParam = 0x03000200;
constexpr uint32_t kCode = 0x03000100;
constexpr uint32_t kDone = 0x03001000; // where the program says that it runs

inline uint8_t* At(uint32_t address)
{
    GBA& gba = TestGBA();
    return address >> 24 == 2 ? &gba.g_workRAM[address & 0x3ffff]
                              : &gba.g_internalRAM[address & 0x7fff];
}
inline void Write32(uint32_t address, uint32_t value) { WRITE32LE((uint32_t*)At(address), value); }
inline uint32_t Read32(uint32_t address) { return READ32LE((uint32_t*)At(address)); }

// The program: words that no other place has, and the code that says it runs.
inline uint32_t Word(uint32_t offset)
{
    switch (offset) {
    case 0xc0: return 0xea000006; // b 0xe0
    case 0xe0: return 0xe59f0008; // ldr r0, [pc, #8]
    case 0xe4: return 0xe59f1008; // ldr r1, [pc, #8]
    case 0xe8: return 0xe5801000; // str r1, [r0]
    case 0xec: return 0xeafffffe; // b .
    case 0xf0: return kDone;
    case 0xf4: return 0x600d600d;
    default: return offset * 2654435761u;
    }
}

// Starts this side's console: from a cartridge that does nothing, or without
// one. After the link is up, which decides what a console without one does.
inline void Start(bool cartridge)
{
    GBA& gba = TestGBA();
    coreOptions.skipBios = true;
    if (cartridge) {
        std::vector<char> rom(0x400, 0);
        const uint32_t loop = 0xeafffffe; // b .
        for (int i = 0; i < 4; i++)
            rom[i] = (char)(loop >> (i * 8));
        CHECK(gba.CPULoadRomData(rom.data(), (int)rom.size()), "cannot load the ROM");
    } else {
        CHECK(gba.CPULoadNoCartridge(), "cannot start without a cartridge");
    }
    const char* bios = cartridge ? getenv("VBAM_TEST_GBA_BIOS") : nullptr;
    gba.CPUInit(bios ? bios : "", bios != nullptr);
    soundInit();
    gba.CPUReset();
    emulating = 1;
}

inline uint16_t Exchange(uint16_t word)
{
    GBA& gba = TestGBA();
    gba.CPULoop(2000); // the other side's time to get its answer ready
    gba.CPUUpdateRegister(COMM_SIODATA8, word);
    gba.CPUUpdateRegister(COMM_SIOCNT, 0x2083);
    const double deadline = now_seconds() + 20.0;
    while (io_read16(COMM_SIOCNT) & 0x80) {
        CHECK(now_seconds() < deadline, "a transfer of %04x does not end", word);
        gba.CPULoop(500);
    }
    return io_read16(COMM_SIOMULTI1);
}

// Sends the program. The other side runs Receive().
inline void Send()
{
    GBA& gba = TestGBA();
    gba.CPUUpdateRegister(COMM_RCNT, 0);
    gba.CPUUpdateRegister(COMM_SIOCNT, 0x2003);

    // Until the other side is there, some times over.
    const double deadline = now_seconds() + 30.0;
    for (int answered = 0; answered < 15;) {
        CHECK(now_seconds() < deadline, "nobody answers");
        answered = Exchange(0x6200) == 0x7202 ? answered + 1 : 0;
    }
    uint16_t got = Exchange(0x6102);
    CHECK(got == 0x7202, "before the header: %04x", got);
    for (uint32_t i = 0; i < kHeader; i += 2) {
        got = Exchange((uint16_t)(Word(i & ~3u) >> (i & 2) * 8));
        CHECK(got == ((kHeader - i) / 2 << 8 | 2), "header, %x: %04x", (unsigned)i, got);
    }
    got = Exchange(0x6200);
    CHECK(got == 0x0002, "after the header: %04x", got);
    got = Exchange(0x6202);
    CHECK(got == 0x7202, "with the header: %04x", got);
    const uint8_t palette = 0xc1;
    int tries = 0;
    do {
        got = Exchange(0x6300 | palette);
        CHECK(++tries < 20, "no random number: %04x", got);
    } while (got >> 8 != 0x73);
    const uint8_t client = (uint8_t)got;
    const uint8_t handshake = (uint8_t)(0x11 + client + 0xff + 0xff);
    got = Exchange(0x6400 | handshake);
    CHECK(got >> 8 == 0x73, "handshake: %04x", got);

    // The rest is the BIOS's.
    for (uint32_t i = 0; i < kSize; i += 4)
        Write32(kProgram + 0x10000 + i, Word(i));
    for (uint32_t i = 0; i < 0x50; i += 4)
        Write32(kParam + i, 0);
    *At(kParam + 0x14) = handshake;
    *At(kParam + 0x19) = client;
    *At(kParam + 0x1a) = 0xff;
    *At(kParam + 0x1b) = 0xff;
    *At(kParam + 0x1c) = palette;
    *At(kParam + 0x1e) = 2;
    Write32(kParam + 0x20, kProgram + 0x10000 + kHeader);
    Write32(kParam + 0x24, kProgram + 0x10000 + kSize);
    Write32(kCode, 0x46c0df25); // swi 0x25; nop
    Write32(kCode + 4, 0xe7fee7fe); // b .
    gba.reg[0].I = kParam;
    gba.reg[1].I = 1; // multiplayer mode
    gba.armState = false;
    gba.armNextPC = kCode;
    gba.reg[15].I = kCode + 2;
    gba.cpuPrefetch[0] = 0xdf25;
    gba.cpuPrefetch[1] = 0x46c0;
    const double end = now_seconds() + 60.0;
    while (gba.armNextPC < kCode + 4 || gba.armNextPC > kCode + 6) {
        CHECK(now_seconds() < end, "the MultiBoot call does not return");
        gba.CPULoop(5000);
    }
    CHECK(gba.reg[0].I == 0, "the MultiBoot call failed");
    // The game goes on: the link holds the other side for one that does not.
    for (int i = 0; i < 1000; i++)
        gba.CPULoop(5000);
}

// Gets the program from Send(), and runs it.
inline void Receive()
{
    const double deadline = now_seconds() + 60.0;
    while (Read32(kDone) != 0x600d600d) {
        CHECK(now_seconds() < deadline, "the program does not run");
        TestGBA().CPULoop(5000);
    }
    for (uint32_t i = 4; i < kSize; i += 4) {
        // How it was started, and as which player.
        const uint32_t want = i == 0xc4 ? (Word(i) & 0xffff0000) | 0x0103 : Word(i);
        CHECK(Read32(kProgram + i) == want, "%x: %08x, not %08x", (unsigned)i,
            (unsigned)Read32(kProgram + i), (unsigned)want);
    }
}

// Words in normal mode, as the games then send the rest of their data: at both
// speeds, of 32 and 8 bits, one after the other at a time that the other side
// needs for no more than taking them.
constexpr int kNormalWords = 400;

inline uint16_t NormalSiocnt(int i)
{
    return (uint16_t)((i % 100 < 70 ? 0x1000 : 0) | (i % 50 < 25 ? 2 : 0));
}

inline void SendNormal()
{
    GBA& gba = TestGBA();
    for (int i = 0; i < 100; i++)
        gba.CPULoop(5000); // the other side's time to get ready
    for (int i = 0; i < kNormalWords; i++) {
        const uint32_t word = Word((uint32_t)i * 4 + 0x100);
        gba.CPUUpdateRegister(COMM_SIOCNT, NormalSiocnt(i) | 1);
        if (NormalSiocnt(i) & 0x1000) {
            gba.CPUUpdateRegister(COMM_SIODATA32_L, (uint16_t)word);
            gba.CPUUpdateRegister(COMM_SIODATA32_H, (uint16_t)(word >> 16));
        } else {
            gba.CPUUpdateRegister(COMM_SIODATA8, (uint16_t)(word & 0xff));
        }
        gba.CPUUpdateRegister(COMM_SIOCNT, NormalSiocnt(i) | 0x81);
        for (int j = 0; io_read16(COMM_SIOCNT) & 0x80; j++) {
            CHECK(j < 100, "normal mode transfer %d does not end", i);
            gba.CPULoop(100);
        }
        const uint32_t got = NormalSiocnt(i) & 0x1000
            ? io_read16(COMM_SIODATA32_L) | (uint32_t)io_read16(COMM_SIODATA32_H) << 16
            : io_read16(COMM_SIODATA8) & 0xffu;
        CHECK(got == 0, "the sender got %08x: its SI is grounded", (unsigned)got);
        gba.CPULoop(1000);
    }
    for (int i = 0; i < 1000; i++)
        gba.CPULoop(5000);
}

inline void ReceiveNormal()
{
    GBA& gba = TestGBA();
    for (int i = 0; i < kNormalWords; i++) {
        gba.CPUUpdateRegister(COMM_SIOCNT, NormalSiocnt(i));
        gba.CPUUpdateRegister(COMM_SIOCNT, NormalSiocnt(i) | 0x80);
        const double deadline = now_seconds() + 20.0;
        while (io_read16(COMM_SIOCNT) & 0x80) {
            CHECK(now_seconds() < deadline, "normal mode word %d does not come", i);
            gba.CPULoop(100);
        }
        uint32_t want = Word((uint32_t)i * 4 + 0x100);
        uint32_t got = io_read16(COMM_SIODATA32_L) | (uint32_t)io_read16(COMM_SIODATA32_H) << 16;
        if (!(NormalSiocnt(i) & 0x1000)) {
            want &= 0xff;
            got = io_read16(COMM_SIODATA8) & 0xff;
        }
        CHECK(got == want, "normal mode word %d: %08x, not %08x", i, (unsigned)got, (unsigned)want);
    }
}

} // namespace multiboot
