// Two-process harness for debugging GBA game link sessions (Pokémon
// Emerald trade/battle, an Advance Wars link battle) over the IPC and
// socket cable transports.
//
// Forks two full GBA cores, loads the same ROM with per-player battery
// files, establishes the requested link transport, then drives each core
// from a per-player input script while pacing both processes to the same
// wall-clock frame rate. Frames can be dumped as PNGs for inspection and
// the SIO register block is diff-traced per frame to stderr. For
// per-transfer visibility set VBAM_TRACE_CABLE=1 (core-side tracing in
// gbaLink.cpp) — the per-frame trace here is far too coarse for a game
// that clocks nine transfers per frame.
//
// It needs a commercial ROM, so the game itself is only run as a test (the
// link.emerald.* trade and battle scenarios) when TEST_EMERALD_ROM
// points at one (see CMakeLists.txt and emerald-fixtures.md); the
// recordings of those sessions replay without it.
//
// Usage:
//   emerald_link_runner --mode ipc|socket|buttons|rollback --rom <path>
//                       --sav0 <path> --sav1 <path>
//                       --script0 <path> --script1 <path>
//                       [--link cable|rfu] [--savetype 1|2|3]
//                       [--flash-size 0x10000|0x20000] [--no-rtc]
//                       [--dump <dir>] [--speed <x>] [--bios <path>]
//                       [--timeout <ms>] [--watchdog <s>] [--trace]
//                       [--watch NAME=0xADDR[:n]]...
//                       [--player-obj 0xADDR] [--player-avatar 0xADDR]
//                       [--link-objs 0xADDR] [--capture <prefix>]
//                       [--latency-ms <ms>] [--net <profile>]
//                       [--min-fps <fps>] [--pace <x>]
//                       [--live] [--buffer <frames>]
//   emerald_link_runner --mode ipc|socket --replay <prefix>
//                       [--session-transfers <n>] [--latency-ms <ms>]
//                       [--net <profile>]
//                       [--speed <x>] [--timeout <ms>] [--trace]
//
// --mode rollback links over the network as socket does, with the server
// offering the rollback link (doc/link-rollback.md), which both games must
// then be on; at the end each reports what it went back and waited.
//
// --mode buttons links in button press mode (linkButtons.h): player 0 is
// the server and runs player 1's game as well, in a thread of its own, and
// player 1's process steps that game a frame at a time over
// the connection, reads its memory for the script and dumps the picture it
// receives. Its battery is a copy of --sav1 in the --dump directory.
//
// Either form takes --remote-listen ADDR[:PORT] or --remote-connect
// HOST[:PORT] to run one player on this host and the other on another host,
// started with the same arguments and the other option (link_remote.h);
// player 0 is the one that listens.
//
// --player-obj, --player-avatar and --link-objs locate gObjectEvents,
// gPlayerAvatar and gLinkPlayerObjectEvents for the overworld commands
// (defaults: Emerald US rev 0). In a cable club room the local avatar is
// the link player object whose link id is this GBA's multiplayer id (SIOCNT
// bits 4-5).
//
// --capture records both players' link sessions and --replay plays such a
// recording back with no ROM (see "Link capture and replay" below); the
// replay is what the link.emerald.*.replay tests run, from the recordings
// vendored next to this file. --latency-ms puts that many milliseconds of
// delay each way between the players of a socket session, through a
// loopback proxy (link_latency_proxy.h): an Internet link, on one machine;
// --net gives the proxy a whole profile (jitter, stalls, a rate limit, split
// and merged reads, a path slower one way). --min-fps fails the run when the
// game, over any few seconds, ran fewer frames a second than that, and
// --min-avg-fps when it did on average (link_fps_meter.h).
//
// --no-cartridge starts player 1 without a game: its BIOS waits for one from
// player 0 (a Single-Pak link). --bios0 and --bios1 give one player a BIOS
// file; the other has the built-in one.
//
// --sound-paced paces the frames in the sound driver, as the frontends do,
// instead of between them.
//
// --link rfu drives the wireless-adapter (RFU) transport instead of the
// cable (the link.emerald.*.rfu.* tests); combine with VBAM_TRACE_RFU=1
// for per-transfer adapter traces.
// --savetype selects the battery type (default 3 = flash 128K, as used
// by Emerald; Digimon Racing wants 1 = EEPROM), --flash-size the flash
// chip for a game started without a battery (a battery file's own size
// picks it otherwise: 0x10000 for Advance Wars), --no-rtc leaves out the
// cartridge clock Emerald has. "--sav0 none" (or --sav1) boots that
// player with no battery file, from a new game: savewrite keeps what the
// game saves, to make a fixture from.
//
// The overworld commands below know Emerald's RAM; scenarios for other
// games navigate by the memory commands (waitmem, mashmem, tapmem, expect)
// against addresses documented in their scripts.
//
// Script commands (one per line, '#' comments):
//   run N            run N frames with the currently-held keys
//   press KEYS N     4 idle frames, N frames with KEYS held, 4 idle
//   hold KEYS        set held-key mask ('none' clears)
//   release          clear held-key mask
//   dump NAME        write <dump>/p<id>_<frame>_NAME.png
//   expectpicture    fail unless the screen shows more than one colour
//   savewrite NAME   write battery to <dump>/p<id>_NAME.sav (never touches
//                    the input .sav; use to persist a better start position)
//   speed X          change pacing multiplier (0 = unthrottled)
//   pause N          stop emulating for N ms of wall time (the peer keeps
//                    running) — simulates a GUI window losing focus with
//                    pause-when-inactive, a drag, or any one-sided stall
//   msg TEXT         log TEXT to stderr with the current frame number
//   waitpeer [run]   pipe barrier with the peer; pumps the IPC link while
//                    waiting, so safe mid-session (see Barrier::sync); with
//                    "run" the game runs on while it waits, which the cable
//                    over sockets needs once the games talk
//   include FILE     run FILE's commands here (path relative to this
//                    script's directory)
//   rollback CMD     CMD only in --mode rollback on the cable; norollback
//                    CMD, only otherwise
//   expectpeer NAME ADDR N
//                    fail the run unless the N bytes at ADDR are the peer's
//                    N bytes of its expectpeer NAME (each player gives its
//                    own ADDR): both games hold the same data. The bytes are
//                    taken when the command runs, and the game runs on until
//                    the peer's arrive
//   expectsave NAME OFFSET HH...
//                    as expect, on the battery save in this process: a button
//                    press client's own, as it sent it or as it came back
//   expect NAME ADDR HH...
//                    fail the run (and dump a PNG) unless the RAM bytes at
//                    ADDR match; "??" matches any byte, and "!ADDR" asks
//                    for anything but those bytes. ADDR and every
//                    address below are GBA bus addresses in EWRAM/IWRAM
//                    (or, for expect and waitmem, the I/O registers)
//   waitmem MAXFRAMES ADDR HH...
//                    run until the bytes match; fail after MAXFRAMES
//   mashmem KEYS MAXFRAMES ADDR HH...
//                    tap KEYS until the bytes match (menu input a game may
//                    drop while the menu is opening)
//   tapmem KEYS PERIOD MAXFRAMES ADDR HH...
//                    the same, one tap every PERIOD frames (mashmem's is 30)
// Overworld commands; positions are the player's map and tile, read from
// the game's object events (Emerald addresses by default, see
// --player-obj / --player-avatar / --link-objs):
//   walk DIR N       walk N tiles (UP/DOWN/LEFT/RIGHT), retrying around
//                    NPCs in the way; fail if stuck
//   enter DIR G N    hold DIR until on map (G,N): doors, stairs
//   waitmap G N [MAXFRAMES]
//                    run until on map (G,N) (default 600 frames)
//   mashmap KEYS G N [MAXFRAMES]
//                    tap KEYS until on map (G,N) (default 3600 frames):
//                    dialogue of link-dependent length
//   where            log the map and tile
//   objs             list the active object events (authoring aid)
//   memdump NAME     write EWRAM/IWRAM to <dump>/p<id>_NAME.{ewram,iwram}
// Authoring aids, for driving a game by hand (not for fixtures):
//   peek ADDR N      print N (<= 4096) bytes of EWRAM/IWRAM to stdout as
//                    "@peek ADDR HEX"
//   savestate NAME   keep the game as it is now under NAME
//   loadstate NAME   go back to it. A generator script must not load one:
//                    its inputs alone have to reach the fixture. On POSIX
//                    a saved game is a stopped fork() of this process, so
//                    going back is exact; on Windows it is a save state
//                    (<dump>/p<id>_NAME.sgm), which leaves out some of the
//                    core's timing state (its event scheduler and cycle
//                    counters among them), so play after a loadstate can
//                    go differently from the same input played straight
//                    through, and the recording may not replay
// "--script0 -" (or --script1) reads that player's commands from standard
// input, answering each with "@done FRAME" on stdout; a failed waitmem,
// mashmem, tapmem or expect then answers "@fail ..." instead of ending the
// run, so a driver program can try something else.
// After EOF the process dumps a final frame and exits.
//
// KEYS: comma-separated from A,B,SELECT,START,RIGHT,LEFT,UP,DOWN,R,L
//
// --watch NAME=0xADDR[:n] prints n bytes (default 4) of EWRAM/IWRAM every
// frame they change; addresses are GBA bus addresses (0x02...../0x03.....).

#include <algorithm>
#include <cstdarg>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <process.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <zlib.h>

#include "link_latency_proxy.h"
#include "link_fps_meter.h"

// ---- Platform shims ----------------------------------------------------------

#if defined(_WIN32)
#define strcasecmp _stricmp

static void set_env(const char* name, const char* value) {
    // _putenv() rather than _putenv_s(), which Windows XP's msvcrt lacks.
    _putenv((std::string(name) + "=" + value).c_str());
}

static int proc_pid() { return _getpid(); }

static void sleep_us(unsigned us) {
    if (us >= 1000) {
        Sleep(us / 1000);
        return;
    }
    // Shorter than Sleep() goes: spin.
    const auto end =
        std::chrono::steady_clock::now() + std::chrono::microseconds(us);
    while (std::chrono::steady_clock::now() < end) {
    }
}
#else
static void set_env(const char* name, const char* value) {
    setenv(name, value, 1);
}

static int proc_pid() { return (int)getpid(); }

static void sleep_us(unsigned us) { usleep(us); }
#endif

#include "core/base/sound_driver.h"
#include "core/base/system.h"
#include "core/gba/gba.h"
#include "core/gba/gbaEeprom.h"
#include "core/gba/gbaFlash.h"
#include "core/gba/gbaGlobals.h"
#include "core/gba/gbaLink.h"
#include "core/gba/internal/linkButtonsInternal.h"
#include "core/gba/linkButtons.h"

#include "link_remote.h"
#include "core/gba/gbaRtc.h"
#include "core/gba/gbaSound.h"
#include "core/gb/gb.h"

GB& CurrentGB();
GBA& CurrentGBA();

// ---- System-callback stubs --------------------------------------------------

static uint32_t g_joy_mask = 0;
static int g_player = 0;      // 0 = parent/master/server, 1 = child/slave
static long g_frame = 0;
static const char* g_dump_dir = ".";
// --mode buttons, player 1: the game runs on the server, in a thread of its own
// (linkButtons.h); this process only steps it and reads its memory.
static bool g_buttons_client = false;
// --live: the button press client as the frontends run it, a frame of its
// own for each of the server's as they come, not in lockstep; --buffer:
// the frames it keeps waiting (SetLinkButtonsClientBuffer()).
static bool g_live = false;
static int g_buffer = -1;
// --mode buttons, player 0: the server, with player 1's game in a thread.
static bool g_buttons_server = false;

struct CoreOptions coreOptions;

namespace {
class TestHost : public EmulatorHost {
public:
    void Message(int, const char* text) override {
        fprintf(stderr, "[P%d f%06ld] systemMessage: %s\n", g_player, g_frame, text);
    }
    void Log(const char* text) override {
        fprintf(stderr, "[P%d f%06ld] corelog: %s", g_player, g_frame, text);
    }
    uint32_t ReadJoypad(int) override;
    std::unique_ptr<SoundDriver> SoundInit() override;
    void ScreenMessage(const char* msg) override;
};
}  // namespace

uint32_t TestHost::ReadJoypad(int) { return g_joy_mask; }
namespace {
class NullSoundDriver : public SoundDriver {
  public:
    bool init(long) override { return true; }
    void pause() override {}
    void reset() override {}
    void resume() override {}
    void write(uint16_t*, int) override;
    void setThrottle(unsigned short) override {}
};
} // namespace
std::unique_ptr<SoundDriver> TestHost::SoundInit() {
    return std::unique_ptr<SoundDriver>(new NullSoundDriver);
}
void TestHost::ScreenMessage(const char* msg) {
    fprintf(stderr, "[P%d f%06ld] screenMessage: %s\n", g_player, g_frame, msg);
}

namespace {
TestHost g_host_instance;
const bool g_host_registered = (SetEmulatorHost(&g_host_instance), true);
}  // namespace

GB& CurrentGB()
{
    static GB* gb = new GB(&g_host_instance);
    return *gb;
}

GBA& CurrentGBA()
{
    static GBA* gba = new GBA(&g_host_instance);
    return *gba;
}


uint8_t  systemColorMap8[0x10000];
uint16_t systemColorMap16[0x10000];
uint32_t systemColorMap32[0x10000];
uint16_t systemGbPalette[24];
int systemRedShift = 0;
int systemGreenShift = 0;
int systemBlueShift = 0;
int systemColorDepth = 32;
int systemVerbose = 0;
int systemFrameSkip = 0;
int systemSpeed = 0;
int emulating = 0;

// Real GBA frame: 228 scanlines x 1232 ticks (same value suite_runner uses).
static constexpr int TICKS_PER_FRAME = 280896;

// Both processes run this binary (fork() on POSIX, a re-run on Windows);
// once the second exists a failure must not unwind into the other role's
// cleanup, so every post-start error path uses this. The screen at the time
// goes to the dump directory, for the post-mortem.
static void dump_png(const char* path);

static void die(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    fprintf(stderr, "[P%d f%06ld] FATAL: ", g_player, g_frame);
    vfprintf(stderr, fmt, args);
    fprintf(stderr, "\n");
    va_end(args);
    char out[512];
    snprintf(out, sizeof(out), "%s/p%d_%06ld_fatal.png", g_dump_dir, g_player,
        g_frame);
    dump_png(out);
    _exit(1);
}

// ---- Key names --------------------------------------------------------------

static const struct { const char* name; uint32_t bit; } kKeys[] = {
    { "A", 1u << 0 }, { "B", 1u << 1 }, { "SELECT", 1u << 2 },
    { "START", 1u << 3 }, { "RIGHT", 1u << 4 }, { "LEFT", 1u << 5 },
    { "UP", 1u << 6 }, { "DOWN", 1u << 7 }, { "R", 1u << 8 },
    { "L", 1u << 9 },
};

static uint32_t parse_keys(const char* s) {
    if (!strcasecmp(s, "none"))
        return 0;
    uint32_t mask = 0;
    char buf[256]; // as large as the callers' %255s arguments
    snprintf(buf, sizeof(buf), "%s", s);
    for (char* tok = strtok(buf, ","); tok; tok = strtok(nullptr, ",")) {
        bool found = false;
        for (const auto& k : kKeys)
            if (!strcasecmp(tok, k.name)) {
                mask |= k.bit;
                found = true;
            }
        if (!found)
            die("unknown key '%s'", tok);
    }
    return mask;
}

// ---- PNG dump (2x nearest-neighbor scale for readable dialog text) ----------

static constexpr int kW = 240, kH = 160;

static void png_chunk(FILE* f, const char* type, const uint8_t* data, uint32_t len) {
    uint8_t hdr[8] = { (uint8_t)(len >> 24), (uint8_t)(len >> 16),
                       (uint8_t)(len >> 8), (uint8_t)len,
                       (uint8_t)type[0], (uint8_t)type[1],
                       (uint8_t)type[2], (uint8_t)type[3] };
    fwrite(hdr, 1, 8, f);
    if (len)
        fwrite(data, 1, len, f);
    uLong crc = crc32(0, hdr + 4, 4);
    if (len)
        crc = crc32(crc, data, len);
    uint8_t cb[4] = { (uint8_t)(crc >> 24), (uint8_t)(crc >> 16),
                      (uint8_t)(crc >> 8), (uint8_t)crc };
    fwrite(cb, 1, 4, f);
}

static void dump_png(const char* path) {
    if (!CurrentGBA().g_pix)
        return;
    const int W = kW * 2, H = kH * 2;
    // Raw image: per-row filter byte + RGB triples.
    std::vector<uint8_t> raw((size_t)H * (1 + W * 3));
    const uint32_t* src = (const uint32_t*)CurrentGBA().g_pix + 241; // skip pad row
    for (int y = 0; y < H; ++y) {
        uint8_t* out = raw.data() + (size_t)y * (1 + W * 3);
        *out++ = 0; // filter: none
        const uint32_t* row = src + 241 * (y / 2);
        for (int x = 0; x < W; ++x) {
            uint32_t px = row[x / 2];
            *out++ = (uint8_t)(px);
            *out++ = (uint8_t)(px >> 8);
            *out++ = (uint8_t)(px >> 16);
        }
    }
    uLongf zlen = compressBound((uLong)raw.size());
    std::vector<uint8_t> z(zlen);
    if (compress2(z.data(), &zlen, raw.data(), (uLong)raw.size(), 6) != Z_OK)
        return;
    FILE* f = fopen(path, "wb");
    if (!f)
        return;
    static const uint8_t sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    fwrite(sig, 1, 8, f);
    uint8_t ihdr[13] = {
        (uint8_t)((W >> 24) & 0xff), (uint8_t)((W >> 16) & 0xff),
        (uint8_t)((W >> 8) & 0xff), (uint8_t)(W & 0xff),
        (uint8_t)((H >> 24) & 0xff), (uint8_t)((H >> 16) & 0xff),
        (uint8_t)((H >> 8) & 0xff), (uint8_t)(H & 0xff),
        8, 2 /* truecolor */, 0, 0, 0
    };
    png_chunk(f, "IHDR", ihdr, 13);
    png_chunk(f, "IDAT", z.data(), (uint32_t)zlen);
    png_chunk(f, "IEND", nullptr, 0);
    fclose(f);
    fprintf(stderr, "[P%d f%06ld] dumped %s\n", g_player, g_frame, path);
}

// ---- SIO / RAM tracing -------------------------------------------------------

static bool g_trace = false;

static uint16_t io16(uint32_t off) {
    if (g_buttons_client) {
        // The server's game's registers, not the idle one's here.
        uint8_t b[2] = { 0, 0 };
        if (!LinkButtonsClientPeek(0x04000000 + off, 2, b))
            die("the button press server did not answer a register read");
        return (uint16_t)(b[0] | (b[1] << 8));
    }
    return (uint16_t)(CurrentGBA().g_ioMem[off] | (CurrentGBA().g_ioMem[off + 1] << 8));
}

static void trace_sio() {
    static uint16_t last[8] = { 0xdead, 0xdead, 0xdead, 0xdead,
                                0xdead, 0xdead, 0xdead, 0xdead };
    // SIOMULTI0-3, SIOCNT, SIODATA8, RCNT
    uint16_t cur[8] = { io16(0x120), io16(0x122), io16(0x124), io16(0x126),
                        io16(0x128), io16(0x12a), io16(0x134), 0 };
    if (memcmp(cur, last, sizeof(cur)) != 0) {
        fprintf(stderr,
            "[P%d f%06ld] M0=%04x M1=%04x M2=%04x M3=%04x SIOCNT=%04x "
            "DATA8=%04x RCNT=%04x\n",
            g_player, g_frame, cur[0], cur[1], cur[2], cur[3], cur[4],
            cur[5], cur[6]);
        memcpy(last, cur, sizeof(cur));
    }
}

// Watched GBA RAM ranges: printed on any change, once per frame.
struct Watch {
    std::string name;
    uint32_t addr = 0;
    int len = 4;
    std::vector<uint8_t> last;
};
static std::vector<Watch> g_watches;

static const uint8_t* gba_ram_ptr(uint32_t addr, int len) {
    if (g_buttons_client) {
        // The server's copy of the game, read over the connection. A few
        // buffers, as a caller may hold one pointer while it asks for more.
        static uint8_t buf[8][4096];
        static int next = 0;
        if (len <= 0 || len > (int)sizeof(buf[0]))
            return nullptr;
        if (!(addr >= 0x02000000 && addr + len <= 0x02040000)
            && !(addr >= 0x03000000 && addr + len <= 0x03008000)
            && !(addr >= 0x04000000 && addr + len <= 0x04000400)
            && !(addr >= 0x0e000000 && addr + len <= 0x0e020000))
            return nullptr;
        uint8_t* b = buf[next];
        next = (next + 1) % 8;
        if (!LinkButtonsClientPeek(addr, (uint16_t)len, b))
            die("the button press server did not answer a memory read");
        return b;
    }
    if (addr >= 0x02000000 && addr + len <= 0x02040000 && CurrentGBA().g_workRAM)
        return CurrentGBA().g_workRAM + (addr - 0x02000000);
    if (addr >= 0x03000000 && addr + len <= 0x03008000 && CurrentGBA().g_internalRAM)
        return CurrentGBA().g_internalRAM + (addr - 0x03000000);
    if (addr >= 0x04000000 && addr + len <= 0x04000400 && CurrentGBA().g_ioMem)
        return CurrentGBA().g_ioMem + (addr - 0x04000000);
    if (addr >= 0x0e000000 && addr + len <= 0x0e020000)
        return CurrentGBA().flashSaveMemory + (addr - 0x0e000000); // SRAM, and flash as one
    return nullptr;
}

// "ADDR HH HH ..." from a script line: EWRAM/IWRAM bytes to compare, with
// "??" matching any byte; "!ADDR ..." matches while the bytes are anything
// else (a screen that has to go away, a value that has to change).
struct MemPattern {
    uint32_t addr = 0;
    std::vector<int> want; // -1 = any
    bool negate = false;

    bool parse(const char* s) {
        unsigned long a = 0;
        int adv = 0;
        while (*s == ' ' || *s == '\t')
            s++;
        if (*s == '!') {
            negate = true;
            s++;
        }
        if (sscanf(s, " %lx%n", &a, &adv) != 1)
            return false;
        addr = (uint32_t)a;
        s += adv;
        char tok[8];
        while (want.size() < 64 && sscanf(s, " %7s%n", tok, &adv) == 1) {
            want.push_back(!strcmp(tok, "??") ? -1 : (int)strtol(tok, nullptr, 16));
            s += adv;
        }
        return !want.empty() && gba_ram_ptr(addr, (int)want.size());
    }
    bool matches() const {
        const uint8_t* m = gba_ram_ptr(addr, (int)want.size());
        if (!m)
            return false;
        for (size_t i = 0; i < want.size(); ++i)
            if (want[i] >= 0 && m[i] != want[i])
                return negate;
        return !negate;
    }
    std::string got() const {
        const uint8_t* m = gba_ram_ptr(addr, (int)want.size());
        std::string s;
        char b[4];
        for (size_t i = 0; m && i < want.size(); ++i) {
            snprintf(b, sizeof(b), i ? " %02x" : "%02x", m[i]);
            s += b;
        }
        return s;
    }
};

static void check_watches() {
    for (auto& w : g_watches) {
        const uint8_t* p = gba_ram_ptr(w.addr, w.len);
        if (!p)
            continue;
        if (w.last.size() == (size_t)w.len && !memcmp(w.last.data(), p, w.len))
            continue;
        w.last.assign(p, p + w.len);
        char hex[3 * 64 + 1] = { 0 };
        for (int i = 0; i < w.len && i < 64; ++i)
            snprintf(hex + 3 * i, 4, "%02x ", p[i]);
        fprintf(stderr, "[P%d f%06ld] watch %s @%08x: %s\n", g_player,
            g_frame, w.name.c_str(), w.addr, hex);
    }
}

// ---- Watchdog ----------------------------------------------------------------

// A wedged run (deadlocked barrier, hung semaphore wait) is killed by the
// watchdog; dump the screen first so the post-mortem has evidence. It is
// not async-signal-safe (fopen/zlib), but the process is about to die
// anyway and the evidence is the whole point of this tool.
[[noreturn]] static void watchdog_body() {
    char out[512];
    snprintf(out, sizeof(out), "%s/p%d_%06ld_watchdog.png", g_dump_dir,
        g_player, g_frame);
    dump_png(out);
    if (CurrentGBA().g_ioMem)
        fprintf(stderr,
            "[P%d f%06ld] WATCHDOG: M0=%04x M1=%04x M2=%04x M3=%04x "
            "SIOCNT=%04x DATA8=%04x RCNT=%04x IF=%04x IE=%04x\n",
            g_player, g_frame, io16(0x120), io16(0x122), io16(0x124),
            io16(0x126), io16(0x128), io16(0x12a), io16(0x134),
            io16(0x202), io16(0x200));
    _exit(2);
}

#if defined(_WIN32)
static DWORD WINAPI watchdog_thread(LPVOID arg) {
    Sleep((DWORD)(uintptr_t)arg * 1000);
    watchdog_body();
}

static void arm_watchdog(unsigned seconds) {
    HANDLE t = CreateThread(NULL, 0, watchdog_thread,
        (LPVOID)(uintptr_t)seconds, 0, NULL);
    if (t != NULL)
        CloseHandle(t);
}
#else
static void watchdog_fire(int) { watchdog_body(); }

static void arm_watchdog(unsigned seconds) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = watchdog_fire;
    sigaction(SIGALRM, &sa, nullptr);
    alarm(seconds);
}
#endif

// ---- Frame pacing / running --------------------------------------------------

// --min-fps: the frame rate the game must keep (link_fps_meter.h).
static LinkFpsMeter g_fps;

static double g_speed = 3.0; // x realtime; 0 = unthrottled

static double now_seconds() {
    return std::chrono::duration<double>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

static double g_next_frame_at = 0;
// --sound-paced: the frames are paced where the frontends pace them, by the
// sound driver waiting for room, inside the frame.
static bool g_sound_paced = false;
// When the frames began to be paced at g_speed, and the frame then.
static double g_paced_since = 0;
static long g_paced_from = 0;

// Whether this host has kept to that pace since: a busy one may take longer
// over the frames than they last, and has no time to spare.
static bool kept_pace() {
    if (g_speed <= 0 || g_paced_since <= 0)
        return false;
    return (now_seconds() - g_paced_since) * 60.0 * g_speed < (g_frame - g_paced_from) * 1.05;
}

static void wait_for_frame_time(bool idle) {
    double now = now_seconds();
    if (g_next_frame_at <= 0) {
        g_next_frame_at = now;
        g_paced_since = now;
        g_paced_from = g_frame;
    }
    if (now < g_next_frame_at) {
        // Linked in rollback mode, the link uses the time.
        const double ms = (g_next_frame_at - now) * 1e3;
        if (idle && LinkRollbackActive() && ms >= 1)
            LinkRollbackIdle((int)ms);
        now = now_seconds();
        if (now < g_next_frame_at)
            sleep_us((unsigned)((g_next_frame_at - now) * 1e6));
    }
    g_next_frame_at += 1.0 / (60.0 * g_speed);
    // Never build up a backlog after a blocking link wait.
    if (g_next_frame_at < now_seconds() - 0.25)
        g_next_frame_at = now_seconds();
}

namespace {
void NullSoundDriver::write(uint16_t*, int) {
    if (g_sound_paced && g_speed > 0)
        wait_for_frame_time(false);
}
}  // namespace

#if !defined(_WIN32)
// The forked child's parent: a parent that failed (any die()) must not
// leave the child emulating until its watchdog -- under ctest that turns a
// quick failure into a long hang. The child checks once a second of frames.
// (Windows puts the child in a kill-on-close job instead; see spawn_child.)
static int g_parent_pid = 0;
#endif

// Called before every emulated frame (and every frame of link time a replay
// plays back): the parent check and the wall-clock pacing.
static void pace_frame() {
#if !defined(_WIN32)
    if (g_parent_pid && (g_frame % 60) == 0 && getppid() != g_parent_pid)
        die("parent process vanished");
#endif
    g_fps.Frame();
    if (g_speed > 0 && !g_sound_paced)
        wait_for_frame_time(true);
}

// What the frontends do while a dropped connection is being resumed: run no
// frames, and drive the resume (IsLinkResuming).
// Set once this side's script is done: a button press server whose player
// then leaves (its own script done too) does not wait for it to come back.
static bool g_script_done = false;

// The game is not to be run: a button press server whose player has left
// after the script (the game would wait forever on player 2's, paused).
static bool server_left_alone() {
    return g_script_done && g_buttons_server && !LinkButtonsServerPlayerConnected();
}

static void hold_for_resume() {
    while (IsLinkResuming()) {
        if (server_left_alone())
            return;
        CheckLinkConnection();
        sleep_us(5000);
        g_next_frame_at = 0;
    }
}

// Across hosts (link_remote.h) the two players' frame counts, for the
// scripts' frame limits (WaitBudget); defined after Barrier.
static void report_frames();
static long peer_frames();
static bool remote_frames();
static void keep_with_peer();

// The scripts' frame limits say how long a wait for the game may take,
// in frames both players have run: on one host the two run about in
// step, across hosts not -- in a cable session over a real round trip the
// clocking game waits out every transfer and the other runs on, and in
// button press mode player 1's game is stepped once a round trip while
// player 0's runs at the pace -- and the player that ran ahead failed a
// wait for something the other was still on its way to (the Cable Club
// desk's "Please wait"). So across hosts each reports its frame count
// every frame, and a wait runs until both have run its limit, or
// this one ten times it (a peer that has stopped running frames).
class WaitBudget {
  public:
    explicit WaitBudget(long max_frames)
        : max_(max_frames), own0_(g_frame), peer0_(peer_frames())
    {
        if (peer0_ < 0 && remote_frames())
            peer0_ = 0; // the peer has not reported yet
    }

    // True while the wait may run another frame.
    bool left() const {
        const long own = g_frame - own0_;
        if (own < max_)
            return true;
        if (peer0_ < 0 || own >= 10 * max_)
            return false;
        return peer_frames() - peer0_ < max_;
    }

  private:
    long max_, own0_, peer0_;
};

// A button press client whose connection is gone reconnects, as the
// frontends' does from CheckLinkConnection(); true once it is back.
static bool buttons_reconnect(double seconds) {
    const double until = now_seconds() + seconds;
    while (now_seconds() < until) {
        CheckLinkConnection();
        if (!LinkButtonsClientActive())
            return false; // the link closed instead
        if (LinkButtonsClientPoll() && !IsLinkReconnecting())
            return true;
        sleep_us(10000);
    }
    return false;
}

// Frames the rollback link ran of its own, to catch up with the other side
// (two in one call), that the script has not counted yet.
static int64_t g_frames_ahead = 0;

static void run_frames(long n) {
    for (long i = 0; i < n; ++i) {
        report_frames();
        keep_with_peer();
        // A frame the game has run already: the script's frame is the
        // game's, or its button presses, timed by the frame, land where
        // the game no longer is (FFTA's link menu took a press meant for
        // the dialogue before it, and one player asked for a mission and
        // the other for a trade).
        if (g_frames_ahead > 0) {
            --g_frames_ahead;
            ++g_frame;
            check_watches();
            continue;
        }
        if (g_buttons_client && g_live) {
            pace_frame();
            LinkButtonsClientFrame(CurrentGBA(), false);
            if (!LinkButtonsClientActive())
                die("the button press server is gone");
            ++g_frame;
            continue;
        }
        if (g_buttons_client) {
            pace_frame();
            // A lost connection: the frame again, once back.
            while (!LinkButtonsClientStep(CurrentGBA(), g_joy_mask)) {
                // Not gone: a step that got no frame. Say where it stood.
                fprintf(stderr, "[P%d f%06ld] a step failed: %s\n", g_player, g_frame,
                    LinkButtonsClientState().c_str());
                if (!buttons_reconnect(60.0))
                    die("the button press server is gone");
            }
            ++g_frame;
            check_watches();
            continue;
        }
        hold_for_resume();
        if (server_left_alone())
            return;
        pace_frame();
        // The rollback link may wait on the other side and run no frame:
        // a script's frame is the game's.
        LinkRollbackStats rb;
        const int64_t ran = GetLinkRollbackStats(&rb) ? rb.frames : -1;
        CurrentGBA().emuMain(TICKS_PER_FRAME);
        while (ran >= 0 && GetLinkRollbackStats(&rb) && rb.frames == ran)
            CurrentGBA().emuMain(TICKS_PER_FRAME);
        if (ran >= 0 && GetLinkRollbackStats(&rb) && rb.frames > ran + 1)
            g_frames_ahead += rb.frames - ran - 1;
        ++g_frame;
        // What the frontends do after every frame: while a session
        // reconnects, the core's frame does not.
        if (IsLinkReconnecting())
            CheckLinkConnection();
        if (g_trace)
            trace_sio();
        check_watches();
    }
}

// ---- Closed-loop navigation ---------------------------------------------------
//
// Frame-counted walking breaks as soon as a wandering NPC steps into the
// path, or a core timing change shifts where the NPCs are. The navigation
// commands instead read the player's own object from RAM and steer by it.
// The addresses are pokeemerald's, for Pokémon Emerald US rev 0 (BPEE):
// gObjectEvents (0x24-byte objects), gPlayerAvatar, whose objectEventId
// (+5) is the player's object, and gLinkPlayerObjectEvents (4-byte entries:
// active, linkPlayerId, objEventId, movementMode). In the cable club rooms
// the player object stays put and each link player walks its own avatar,
// listed in gLinkPlayerObjectEvents by link id -- the id the game itself
// reads from SIOCNT. The map still comes from the player object (the link
// avatars carry none). --player-obj, --player-avatar and --link-objs
// override the bases for another revision. Object fields: mapNum at +9,
// mapGroup at +0xA, currentCoords (two s16 tiles) at +0x10.
static uint32_t g_player_obj = 0x02037350;
static uint32_t g_player_avatar = 0x02037590;
static uint32_t g_link_objs = 0x02032308;

struct PlayerPos {
    int group, num, x, y;
};

static const uint8_t* object_slot(int slot) {
    if (slot < 0 || slot >= 16) // OBJECT_EVENTS_COUNT
        return nullptr;
    return gba_ram_ptr(g_player_obj + 0x24u * slot, 0x24);
}

static PlayerPos read_player() {
    PlayerPos p = { -1, -1, -1, -1 };
    const uint8_t* av = gba_ram_ptr(g_player_avatar, 8);
    const uint8_t* o = object_slot(av ? av[5] : 0);
    if (!o)
        o = object_slot(0);
    if (!o)
        return p;
    p.num = o[9];
    p.group = o[0xA];
    const uint8_t* link = gba_ram_ptr(g_link_objs, 16);
    // The game's multiplayer id: SIOCNT's on the cable. The wireless adapter
    // runs SIO in normal mode, and its id is the RFU library's: 0 for the
    // group's leader, which is player 0 here, and 1 for the member.
    const LinkMode lm = GetLinkMode();
    const int mid = (lm == LINK_RFU_IPC || lm == LINK_RFU_SOCKET)
        ? g_player
        : (io16(0x128) >> 4) & 3;
    if (link && link[mid * 4] && link[mid * 4 + 1] == mid) {
        const uint8_t* lo = object_slot(link[mid * 4 + 2]);
        if (lo && (lo[0] & 1))
            o = lo;
    }
    p.x = (int16_t)(o[0x10] | (o[0x11] << 8));
    p.y = (int16_t)(o[0x12] | (o[0x13] << 8));
    return p;
}

// Walk n tiles in one direction. The key stays held until the coordinate
// has advanced n tiles; the step to the last tile is already under way when
// its coordinate updates, so releasing then stops exactly there. If nothing
// moves for a while (an NPC in the way, or a dialog the walk ran into), the
// key is released so the obstacle can move on, and the walk resumes. A walk
// that still cannot finish fails the run: the script's map knowledge is wrong.
// The rollback link: until the history is confirmed up to the present and
// the player has stood still a while. What a game shows can be a guess that
// a rollback corrects; in the cable club rooms the player's own steps go
// through the link, so a walk read off guesses overshoots.
static bool g_rollback = false;
// The rollback link's waits go by the history both sides confirm: a guessed
// one can show a press taking where the confirmed one does not, and a
// state that lasts a few frames can come and go in frames run again, which
// the script does not see. Each frame, as it was last run, from the link's
// frame hook: whether the awaited bytes match, and where the player is.
static const MemPattern* g_watch = nullptr;
static std::map<int64_t, bool> g_watch_seen;
static bool g_watch_player = false;
static std::map<int64_t, PlayerPos> g_player_seen;

static void watch_frame(int64_t frame) {
    if (g_watch)
        g_watch_seen[frame] = g_watch->matches();
    if (g_watch_player)
        g_player_seen[frame] = read_player();
}

// Lets go of the keys and runs until the history both sides confirm is 24
// frames past then, with the player standing still in it for those 24, and
// returns where it stands there: the newest frame is a guess, and a walk
// that went by it could step back off a step it never took (in Emerald's
// link rooms, onto the exit, which asks to end the link).
static PlayerPos settle() {
    const uint32_t keys = g_joy_mask;
    g_joy_mask = 0;
    LinkRollbackStats rb;
    GetLinkRollbackStats(&rb);
    const int64_t stopped = rb.frames;
    g_player_seen.clear();
    g_watch_player = true;
    SetLinkRollbackFrameHook(watch_frame);
    PlayerPos at = read_player();
    bool done = false;
    int i = 0;
    for (; i < 3000 && !done; i++) {
        run_frames(1);
        GetLinkRollbackStats(&rb);
        const int64_t final_frames = rb.final_frames;
        if (final_frames < stopped + 24)
            continue;
        auto last = g_player_seen.find(final_frames - 1);
        if (last == g_player_seen.end())
            continue;
        done = true;
        for (int64_t f = final_frames - 24; f < final_frames && done; f++) {
            auto it = g_player_seen.find(f);
            done = it != g_player_seen.end() && it->second.x == last->second.x && it->second.y == last->second.y
                && it->second.group == last->second.group && it->second.num == last->second.num;
        }
        if (done)
            at = last->second;
    }
    g_watch_player = false;
    if (!done)
        fprintf(stderr, "[P%d f%06ld] settle gave up: %lld frames, %lld final, stopped at %lld\n", g_player,
            g_frame, (long long)rb.frames, (long long)rb.final_frames, (long long)stopped);
    else if (i >= 300)
        fprintf(stderr, "[P%d f%06ld] settled after %d frames at (%d,%d)\n", g_player, g_frame, i, at.x, at.y);
    g_joy_mask = keys;
    return done ? at : read_player();
}

// Until a frame run from now on matches and is final; tapping keys (5
// frames down, at most every period) while the frames run. A tap waits
// for the history both sides confirm to take in the one before it: the
// newest frame can lose a match to a correction, and a tap for that would
// carry the game past it (a menu's cursor a place too far).
static bool wait_final(const MemPattern& pat, uint32_t keys, long period, long maxf, long* frames) {
    LinkRollbackStats rb;
    GetLinkRollbackStats(&rb);
    const int64_t from = rb.frames;
    g_watch = &pat;
    g_watch_seen.clear();
    SetLinkRollbackFrameHook(watch_frame);
    bool found = false;
    long i = 0, tap = 0;
    int64_t tapped = -1; // the link frame the last tap ended in
    for (WaitBudget budget(maxf); budget.left(); ++i) {
        GetLinkRollbackStats(&rb);
        for (auto it = g_watch_seen.lower_bound(from); it != g_watch_seen.end() && it->first < rb.final_frames; ++it)
            if (it->second) {
                found = true;
                break;
            }
        if (found)
            break;
        if (keys) {
            if (tap > 0) {
                if (tap < 5) {
                    tap++; // the tap goes on
                } else {
                    g_joy_mask = 0;
                    tapped = rb.frames;
                    tap = 0;
                }
            } else if (!pat.matches() && (tapped < 0 || (rb.final_frames > tapped + 8
                                                          && rb.frames >= tapped + period - 5))) {
                g_joy_mask = keys;
                tap = 1;
            }
        }
        run_frames(1);
    }
    g_watch = nullptr;
    g_joy_mask = 0;
    *frames = i;
    return found;
}

// Where the last rollback walk was going, on its map: the next one goes on
// from there, not from where the player ended up.
static bool g_walked = false;
static PlayerPos g_walked_to;

static void walk_rollback(const char* dir, uint32_t key, int dx, int dy, long n) {
    // From where the player stands in the confirmed history: the guessed
    // one may have it a step on already.
    const PlayerPos start = settle();
    // Only from a walk that ended a step away at most (past its target):
    // the player may have come back to the map since.
    const bool chain = g_walked && g_walked_to.group == start.group && g_walked_to.num == start.num
        && std::abs(g_walked_to.x - start.x) + std::abs(g_walked_to.y - start.y) <= 1;
    const int fx = chain ? g_walked_to.x : start.x, fy = chain ? g_walked_to.y : start.y;
    const int tx = fx + dx * (int)n, ty = fy + dy * (int)n;
    g_walked = true;
    g_walked_to = start;
    g_walked_to.x = tx;
    g_walked_to.y = ty;
    int back_tries = 0;
    // Each try taps the key for this many frames, under a step's 16: in
    // Emerald's link rooms a player's own step shows in the newest frame
    // only once the other side's words come back, a round trip on, and
    // holding the key until then walked the player several tiles in the
    // history both sides confirm. A try that did not move it taps longer,
    // an overshoot shorter.
    static int tap = 8;
    PlayerPos before = start, end = start;
    for (int tries = 0;; tries++) {
        const PlayerPos p = settle();
        end = p;
        if (p.group != start.group || p.num != start.num)
            die("walk %s %ld: left map (%d,%d)", dir, n, start.group, start.num);
        if (tries > 0) {
            const int want = std::abs(before.x - tx) + std::abs(before.y - ty);
            const int left = std::abs(p.x - tx) + std::abs(p.y - ty);
            const bool overshot = (dx && (p.x - tx) * dx > 0) || (dy && (p.y - ty) * dy > 0);
            if (overshot)
                tap = std::max(tap - 3, 4);
            else if (left >= want)
                tap = std::min(tap + 3, 15);
        }
        before = p;
        if (p.x == tx && p.y == ty)
            break;
        // Past the target the way it walks: a step back may not be taken
        // where the step past it started something (the Trade Center's
        // chair opens the trade screen). The next walk goes on from the
        // target anyway.
        if ((dx && (p.x - tx) * dx > 0 && p.y == ty) || (dy && (p.y - ty) * dy > 0 && p.x == tx)) {
            if (++back_tries > 6) {
                fprintf(stderr, "[P%d f%06ld] walk %s %ld: past (%d,%d) at (%d,%d), going on\n", g_player,
                    g_frame, dir, n, tx, ty, p.x, p.y);
                break;
            }
        } else
            back_tries = 0;
        if (tries > 40)
            die("walk %s %ld: stuck at (%d,%d) on the way to (%d,%d)", dir, n, p.x, p.y, tx, ty);
        if (tries > 0)
            fprintf(stderr, "[P%d f%06ld] walk %s %ld: at (%d,%d), try %d, tapping %d frames\n", g_player,
                g_frame, dir, n, p.x, p.y, tries + 1, tap);
        // A step toward the target (back, after an overshoot).
        const int sx = (tx > p.x) - (tx < p.x), sy = (ty > p.y) - (ty < p.y);
        g_joy_mask = sx > 0 ? (1u << 4) : sx < 0 ? (1u << 5) : sy < 0 ? (1u << 6) : (1u << 7);
        run_frames(tap);
        g_joy_mask = 0;
    }
    (void)key;
    g_joy_mask = 0;

    fprintf(stderr, "[P%d f%06ld] walk %s %ld: (%d,%d) -> (%d,%d)\n", g_player,
        g_frame, dir, n, start.x, start.y, end.x, end.y);
}

static void walk(const char* dir, long n) {
    uint32_t key = parse_keys(dir);
    int dx = 0, dy = 0;
    if (key == (1u << 4)) dx = 1;       // RIGHT
    else if (key == (1u << 5)) dx = -1; // LEFT
    else if (key == (1u << 6)) dy = -1; // UP
    else if (key == (1u << 7)) dy = 1;  // DOWN
    else
        die("walk: direction must be one of UP, DOWN, LEFT, RIGHT");
    if (g_rollback) {
        walk_rollback(dir, key, dx, dy, n);
        return;
    }

    PlayerPos start = read_player();
    long done = 0, stalled = 0, retries = 0;
    PlayerPos last = start;
    g_joy_mask = key;
    while (done < n) {
        run_frames(1);
        PlayerPos p = read_player();
        if (p.group != start.group || p.num != start.num)
            die("walk %s %ld: left map (%d,%d) at step %ld", dir, n,
                start.group, start.num, done);
        if (p.x != last.x || p.y != last.y) {
            done = dx ? (p.x - start.x) * dx : (p.y - start.y) * dy;
            last = p;
            stalled = 0;
            continue;
        }
        // A step takes 16 frames; 64 without one means something blocks.
        if (++stalled >= 64) {
            if (++retries > 20)
                die("walk %s %ld: stuck at (%d,%d) after %ld of %ld steps",
                    dir, n, p.x, p.y, done, n);
            g_joy_mask = 0;
            run_frames(40);
            g_joy_mask = key;
            stalled = 0;
        }
    }
    g_joy_mask = 0;
    // Let the last step finish so the next command starts on a whole tile.
    run_frames(20);
    PlayerPos end = read_player();
    fprintf(stderr, "[P%d f%06ld] walk %s %ld: (%d,%d) -> (%d,%d)\n", g_player,
        g_frame, dir, n, start.x, start.y, end.x, end.y);
}

// Run until the player is on map (group, num) -- after a door, stairs or a
// cable club warp -- or fail after max_frames.
static void waitmap(int group, int num, long max_frames) {
    for (WaitBudget budget(max_frames); budget.left();) {
        PlayerPos p = read_player();
        if (p.group == group && p.num == num) {
            // Let the fade-in finish before the next command.
            run_frames(30);
            PlayerPos q = read_player();
            fprintf(stderr, "[P%d f%06ld] on map (%d,%d) at (%d,%d)\n",
                g_player, g_frame, group, num, q.x, q.y);
            return;
        }
        run_frames(1);
    }
    PlayerPos p = read_player();
    die("waitmap %d %d: still on map (%d,%d) at (%d,%d) after %ld frames",
        group, num, p.group, p.num, p.x, p.y, max_frames);
}

// Tap a button (5 frames down, 115 up) until the player is on map (group,
// num), for dialogue whose length depends on the link: the Cable Club
// desk's "Please wait" lasts as long as the two games' handshake.
static void mashmap(const char* button, int group, int num, long max_frames) {
    const uint32_t key = parse_keys(button);
    WaitBudget budget(max_frames);
    for (long i = 0; budget.left(); ++i) {
        PlayerPos p = read_player();
        if (p.group == group && p.num == num) {
            g_joy_mask = 0;
            waitmap(group, num, 1);
            return;
        }
        g_joy_mask = (i % 120) < 5 ? key : 0;
        run_frames(1);
    }
    g_joy_mask = 0;
    PlayerPos p = read_player();
    die("mashmap %s %d %d: still on map (%d,%d) at (%d,%d) after %ld frames",
        button, group, num, p.group, p.num, p.x, p.y, max_frames);
}

// Walk through a door or onto stairs: hold the direction until the warp
// lands on map (group, num).
static void enter(const char* dir, int group, int num) {
    uint32_t key = parse_keys(dir);
    for (long i = 0; i < 600; ++i) {
        PlayerPos p = read_player();
        if (p.group == group && p.num == num)
            break;
        g_joy_mask = key;
        run_frames(1);
    }
    g_joy_mask = 0;
    waitmap(group, num, 1);
}

// ---- Barrier (pipe pair) ------------------------------------------------------
//
// A pipe pair between the two processes, carrying 5-byte messages: 'S' for
// a rendezvous, and 'P' with a 32-bit value for a replay's progress through
// its recording (see "Link capture and replay"). Messages are taken in as
// they come, without blocking, so a rendezvous never parks this process:
// on the IPC link the peer's clock and semaphores only advance while this
// process pumps the link, and a parked process would block the peer against
// it -- the stall that once made waitpeer "pre-link phases only". The
// socket link paces each process's own core, so it needs no pumping. (The
// wireless adapter wants more than pumping: see waitpeer.)
class Barrier {
  public:
#if defined(_WIN32)
    // The parent's side, on anonymous pipes. The child gets its two ends as
    // handle values on the command line (CreateProcess inherits them); only
    // those are inheritable.
    Barrier() {
        SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
        if (!CreatePipe(&p2c_[0], &p2c_[1], &sa, 0)
            || !CreatePipe(&c2p_[0], &c2p_[1], &sa, 0))
            die("CreatePipe: %lu", GetLastError());
        SetHandleInformation(p2c_[1], HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(c2p_[0], HANDLE_FLAG_INHERIT, 0);
    }

    // The child's side, from the handles the parent passed it.
    Barrier(HANDLE read_end, HANDLE write_end) : child_(true) {
        p2c_[0] = read_end;
        c2p_[1] = write_end;
    }

    // The child's ends, as the parent's command line carries them.
    std::string child_ends() const {
        char buf[64];
        snprintf(buf, sizeof(buf), "%llu %llu",
            (unsigned long long)(uintptr_t)p2c_[0],
            (unsigned long long)(uintptr_t)c2p_[1]);
        return buf;
    }

    // Once the child has its own copies: drop the parent's copies of the
    // child's ends, so the child sees a broken pipe if this process dies.
    void child_started() {
        CloseHandle(p2c_[0]);
        CloseHandle(c2p_[1]);
        p2c_[0] = c2p_[1] = NULL;
    }
#else
    // Construct before fork().
    Barrier() {
        if (pipe(p2c_) != 0 || pipe(c2p_) != 0) {
            perror("pipe");
            _exit(1);
        }
    }

    // Call once right after fork(): fixes the role and closes the fd ends
    // this side doesn't use, so a dead peer turns "hang until watchdog"
    // into an immediate EOF/EPIPE.
    void set_child(bool is_child) {
        child_ = is_child;
        close(child_ ? p2c_[1] : p2c_[0]);
        close(child_ ? c2p_[0] : c2p_[1]);
    }
#endif

    void send(char type, uint32_t value) {
        const uint8_t m[5] = { (uint8_t)type, (uint8_t)value,
            (uint8_t)(value >> 8), (uint8_t)(value >> 16),
            (uint8_t)(value >> 24) };
        if (!write_all(m, sizeof(m)))
            die("barrier peer vanished");
    }

    // Take in every message that has arrived.
    void poll() {
        uint8_t buf[256];
        int n;
        while ((n = read_available(buf, sizeof(buf))) > 0)
            in_.insert(in_.end(), buf, buf + n);
        size_t i = 0;
        for (; i + 5 <= in_.size(); i += 5) {
            const uint32_t v = (uint32_t)in_[i + 1] | ((uint32_t)in_[i + 2] << 8)
                | ((uint32_t)in_[i + 3] << 16) | ((uint32_t)in_[i + 4] << 24);
            if (in_[i] == 'S')
                ++syncs_;
            else if (in_[i] == 'P')
                peer_progress_ = v;
            else if (in_[i] == 'F')
                peer_frames_ = (long)v;
            else if (in_[i] == 'D') {
                // v bytes follow.
                if (in_.size() - (i + 5) < v)
                    break;
                blobs_.emplace_back(in_.begin() + i + 5, in_.begin() + i + 5 + v);
                i += v;
            } else
                die("barrier: bad message 0x%02x", in_[i]);
        }
        in_.erase(in_.begin(), in_.begin() + i);
    }

    // Some bytes for the peer, which it takes with take_blob().
    void send_blob(const std::vector<uint8_t>& data) {
        send('D', (uint32_t)data.size());
        if (!data.empty() && !write_all(data.data(), data.size()))
            die("barrier peer vanished");
    }

    // The peer's next send_blob(), if it has come.
    bool take_blob(std::vector<uint8_t>* out) {
        poll();
        if (blobs_.empty()) {
            if (closed_)
                die("barrier peer vanished");
            return false;
        }
        *out = std::move(blobs_.front());
        blobs_.pop_front();
        return true;
    }

    // The peer's last reported progress ('P'); dies if the peer is gone
    // without having reached `at_least`.
    uint32_t peer_progress(uint32_t at_least) {
        poll();
        if (peer_progress_ < at_least && closed_)
            die("barrier peer vanished");
        return peer_progress_;
    }

    // The peer's frame count, as it last reported it ('F'), or -1.
    long peer_frames() {
        poll();
        return peer_frames_;
    }

    // Rendezvous, pumping the IPC link while waiting (see above).
    void sync() {
        send('S', 0);
        while (!take_sync()) {
            wait_readable();
            if (GetLinkMode() == LINK_CABLE_IPC)
                LinkUpdate(CurrentGBA(), 4096);
        }
    }

    // End-of-script rendezvous that KEEPS EMULATING while waiting: a plain
    // sync() would park this process while its game is still linked, and
    // whichever side finished first in wall time would then CloseLink and
    // rip the session out from under the peer's still-running game (the
    // in-game "Communication error..." artifact at every run's tail).
    // run_frame is called until the peer's rendezvous arrives.
    void sync_running(void (*run_frame)()) {
        send('S', 0);
        while (!take_sync()) {
            run_frame();
#if defined(_WIN32)
            Sleep(1);
#endif
        }
    }

  private:
    bool take_sync() {
        poll();
        if (syncs_ > 0) {
            --syncs_;
            return true;
        }
        if (closed_)
            die("barrier peer vanished");
        return false;
    }

#if defined(_WIN32)
    bool write_all(const uint8_t* p, size_t n) {
        if (RemotePeer::Get().active())
            return RemotePeer::Get().WriteAll(p, n);
        DWORD done = 0;
        return WriteFile(child_ ? c2p_[1] : p2c_[1], p, (DWORD)n, &done, NULL)
            && done == n;
    }

    // Bytes read, or 0 when none are waiting (closed_ once the peer is gone).
    int read_available(uint8_t* buf, size_t cap) {
        if (RemotePeer::Get().active()) {
            const int got = RemotePeer::Get().ReadAvailable(buf, cap);
            closed_ = closed_ || got < 0;
            return got < 0 ? 0 : got;
        }
        HANDLE rd = child_ ? p2c_[0] : c2p_[0];
        DWORD avail = 0;
        if (closed_ || !PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL)) {
            closed_ = true;
            return 0;
        }
        if (avail == 0)
            return 0;
        DWORD n = 0;
        if (!ReadFile(rd, buf, (DWORD)std::min<size_t>(avail, cap), &n, NULL)) {
            closed_ = true;
            return 0;
        }
        return (int)n;
    }

    void wait_readable() {
        if (RemotePeer::Get().active())
            RemotePeer::Get().WaitReadable(1);
        else
            Sleep(1);
    }

    HANDLE p2c_[2] = { NULL, NULL };
    HANDLE c2p_[2] = { NULL, NULL };
#else
    bool write_all(const uint8_t* p, size_t n) {
        if (RemotePeer::Get().active())
            return RemotePeer::Get().WriteAll(p, n);
        return write(child_ ? c2p_[1] : p2c_[1], p, n) == (ssize_t)n;
    }

    // Bytes read, or 0 when none are waiting (closed_ once the peer is gone).
    int read_available(uint8_t* buf, size_t cap) {
        if (RemotePeer::Get().active()) {
            const int got = RemotePeer::Get().ReadAvailable(buf, cap);
            closed_ = closed_ || got < 0;
            return got < 0 ? 0 : got;
        }
        if (closed_)
            return 0;
        struct pollfd pf = { child_ ? p2c_[0] : c2p_[0], POLLIN, 0 };
        if (::poll(&pf, 1, 0) <= 0)
            return 0;
        const ssize_t n = read(pf.fd, buf, cap);
        if (n <= 0) {
            closed_ = true;
            return 0;
        }
        return (int)n;
    }

    // Up to a millisecond for the peer's next message.
    void wait_readable() {
        if (RemotePeer::Get().active()) {
            RemotePeer::Get().WaitReadable(1);
            return;
        }
        struct pollfd pf = { child_ ? p2c_[0] : c2p_[0], POLLIN, 0 };
        ::poll(&pf, 1, 1);
    }

    int p2c_[2];
    int c2p_[2];
#endif
    bool child_ = false;
    bool closed_ = false;
    long syncs_ = 0;
    uint32_t peer_progress_ = 0;
    long peer_frames_ = -1;
    std::vector<uint8_t> in_;
    std::deque<std::vector<uint8_t>> blobs_;
};

// The frame counts for WaitBudget (see above).
static Barrier* g_frames_barrier = nullptr;

static void report_frames() {
    if (!g_frames_barrier)
        return;
    g_frames_barrier->send('F', (uint32_t)g_frame);
    (void)g_frames_barrier->peer_frames();
}

static long peer_frames() {
    return g_frames_barrier ? g_frames_barrier->peer_frames() : -1;
}

static bool remote_frames() {
    return g_frames_barrier != nullptr;
}

// Across hosts, keep within kPeerAhead frames of the peer's count while
// the peer runs. The two players' scripts go by frame counts, and the one
// that ran ahead pressed its buttons on screens the other had not reached
// yet (over a real round trip the cable's master runs a few frames a
// second, and in button press mode player 1's game is stepped once a round
// trip), or ran tens of thousands of frames waiting at a "waitpeer run" --
// Final Fantasy Tactics Advance's trade screen did not survive it. A peer
// that has not moved for a quarter of a second may be waiting for this
// game (a transfer it answers): then one frame runs, and the wait starts
// over.
static void keep_with_peer() {
    static constexpr long kPeerAhead = 120;
    static long last_peer = -1;
    static double moved_at = 0;
    for (;;) {
        const long peer = peer_frames();
        if (peer < 0 || g_frame <= peer + kPeerAhead)
            return;
        if (peer != last_peer) {
            last_peer = peer;
            moved_at = now_seconds();
        }
        if (now_seconds() - moved_at >= 0.25) {
            moved_at = now_seconds();
            return;
        }
        sleep_us(1000);
    }
}

// ---- Main --------------------------------------------------------------------

struct Args {
    const char* mode = "ipc";
    const char* link = "cable"; // cable | rfu (wireless adapter)
    const char* rom = nullptr;
    const char* sav[2] = { nullptr, nullptr };
    const char* script[2] = { nullptr, nullptr };
    const char* dump = ".";
    const char* bios[2] = { nullptr, nullptr };
    bool no_cartridge = false; // player 1 is to get its program from player 0
    int savetype = 3; // 1 = EEPROM, 2 = SRAM, 3 = flash
    int flash_size = 0x20000; // savetype 3: 0x10000 (512K) or 0x20000 (1M)
    bool rtc = true;
    int timeout_ms = 1000;
    unsigned watchdog_s = 900;
    const char* capture = nullptr; // record the link session (see below)
    const char* replay = nullptr;  // play a recorded one back, without a ROM
    NetProfile net;       // socket mode: the path (--latency-ms, --net)
    const char* host_patch = nullptr; // --mode buttons: applied to player 1's game
    long session_transfers = 0;    // replay: transfers kept per session
};

static void pump_connect(const char* what) {
    char msg[256] = { 0 };
    double deadline = now_seconds() + 30.0;
    for (;;) {
        ConnectionState st = ConnectLinkUpdate(msg, sizeof(msg));
        if (st == LINK_OK)
            return;
        if (st != LINK_NEEDS_UPDATE)
            die("%s connect failed: %d (%s)", what, (int)st, msg);
        if (now_seconds() > deadline)
            die("%s connect timed out (%s)", what, msg);
        sleep_us(20 * 1000);
    }
}

// Button press mode, player 0: wait until player 1's thread listens, so
// that the client (or the latency proxy, which takes its connection at once
// and drops it when the thread is not there yet) finds it.
static void wait_buttons_listening() {
    char msg[256] = { 0 };
    const double deadline = now_seconds() + 30.0;
    for (;;) {
        ConnectionState st = ConnectLinkUpdate(msg, sizeof(msg));
        if (st != LINK_NEEDS_UPDATE)
            die("server connect failed: %d (%s)", (int)st, msg);
        if (!strncmp(msg, "Waiting for the other player", 28))
            return;
        if (now_seconds() > deadline)
            die("server connect timed out (%s)", msg);
        sleep_us(20 * 1000);
    }
}

// ---- Link capture and replay ---------------------------------------------------
//
// --capture PREFIX records what each player's game does on the link to
// PREFIX_p<id>.linktrace.gz: every write it makes to SIOCNT, SIODATA8
// (SIOMLT_SEND) and RCNT, and every transfer the link completes with the
// words it delivered, timed in emulated cycles (gbaLink.h's link observer),
// plus the points where the two scripts meet (waitpeer, and the end).
//
// --replay PREFIX plays two such recordings back over the requested
// transport with no ROM and no CPU: each process makes its game's register
// writes itself and checks that the link delivers the recorded words. A
// game drives its link from the serial interrupt, so a write is timed from
// the event before it, and a completed transfer is waited for rather than
// expected at a clock: the replay follows the transfers wherever the link
// puts them, as the game would. What is checked is the link's own job:
// every transfer the master starts completes on both sides, in order, with
// each side's word as its game had written it when the transfer happened.
//
// Trace lines, one event each, <d> being cycles since the previous event
// (or since the meeting point before it ended):
//   W <d> c|d|r <value>          write to SIOCNT, SIODATA8 or RCNT
//   C <d> <siocnt> <m0> <m1> <m2> <m3>
//                                a transfer completed with SIOMULTI0-3
//   B <d>                        waitpeer
//   E <d>                        the end of the session
// Values are hex; '#' lines are comments.

static gzFile g_capture = nullptr;
static uint64_t g_capture_anchor = 0;

static char reg_letter(uint16_t addr) {
    switch (addr) {
    case COMM_SIOCNT:
        return 'c';
    case COMM_SIODATA8:
        return 'd';
    default:
        return 'r';
    }
}

static void capture_observe(const LinkObservation& e) {
    const unsigned long long d = e.clock - g_capture_anchor;
    g_capture_anchor = e.clock;
    if (e.kind == LINK_OBSERVED_WRITE)
        gzprintf(g_capture, "W %llu %c %x\n", d, reg_letter(e.addr), e.value);
    else
        gzprintf(g_capture, "C %llu %x %x %x %x %x\n", d, e.value, e.multi[0],
            e.multi[1], e.multi[2], e.multi[3]);
}

static void capture_start(const char* prefix) {
    char path[1024];
    snprintf(path, sizeof(path), "%s_p%d.linktrace.gz", prefix, g_player);
    g_capture = gzopen(path, "wb9");
    if (!g_capture)
        die("cannot write %s", path);
    gzprintf(g_capture,
        "# vbam link trace v1, player %d: W <d> c|d|r <v>, "
        "C <d> <siocnt> <m0> <m1> <m2> <m3>, B <d>, E <d>\n", g_player);
    g_capture_anchor = 0;
    SetLinkObserver(capture_observe);
    fprintf(stderr, "[P%d] capturing the link session to %s\n", g_player, path);
}

// A meeting point of the two scripts: `kind` is written when this side
// reaches it, and the next event is timed from where it was left.
static void capture_meet_enter(char kind) {
    if (!g_capture)
        return;
    const uint64_t now = GetLinkObserverClock();
    gzprintf(g_capture, "%c %llu\n", kind,
        (unsigned long long)(now - g_capture_anchor));
    g_capture_anchor = now;
}

static void capture_meet_leave() {
    if (g_capture)
        g_capture_anchor = GetLinkObserverClock();
}

static void capture_finish() {
    if (!g_capture)
        return;
    SetLinkObserver(nullptr);
    gzclose(g_capture);
    g_capture = nullptr;
}

struct TraceEvent {
    char kind = 0; // W, C, B, E
    uint64_t d = 0;
    char reg = 0;
    uint16_t value = 0;
    uint16_t multi[4] = { 0, 0, 0, 0 };
    long line = 0;
};

static std::vector<TraceEvent> load_trace(const char* prefix, int player) {
    char path[1024];
    snprintf(path, sizeof(path), "%s_p%d.linktrace.gz", prefix, player);
    gzFile f = gzopen(path, "rb");
    if (!f)
        die("cannot open trace %s", path);
    std::vector<TraceEvent> events;
    char line[256];
    long n = 0;
    while (gzgets(f, line, sizeof(line))) {
        ++n;
        if (line[0] == '#' || line[0] == '\n')
            continue;
        TraceEvent e;
        e.line = n;
        e.kind = line[0];
        unsigned long long d = 0;
        unsigned v[5] = { 0, 0, 0, 0, 0 };
        bool ok = false;
        switch (e.kind) {
        case 'W':
            ok = sscanf(line + 1, "%llu %c %x", &d, &e.reg, &v[0]) == 3
                && (e.reg == 'c' || e.reg == 'd' || e.reg == 'r');
            e.value = (uint16_t)v[0];
            break;
        case 'C':
            ok = sscanf(line + 1, "%llu %x %x %x %x %x", &d, &v[0], &v[1],
                     &v[2], &v[3], &v[4]) == 6;
            e.value = (uint16_t)v[0];
            for (int i = 0; i < 4; i++)
                e.multi[i] = (uint16_t)v[i + 1];
            break;
        case 'B':
        case 'E':
            ok = sscanf(line + 1, "%llu", &d) == 1;
            break;
        }
        if (!ok)
            die("%s:%ld: bad trace line", path, n);
        e.d = d;
        events.push_back(e);
    }
    gzclose(f);
    if (events.empty() || events.back().kind != 'E')
        die("%s: no end of session (E) line", path);
    return events;
}

// Where the master's replay must wait for the slave's.
//
// The recordings replay open-loop, and before a link session starts the two
// sides run free: nothing ties one side's clock to the other's until
// transfers flow. The games themselves do not depend on that: the master
// opens a session with a handshake that waits for the slave's game to
// answer. A replay has no handshake, so where a session starts the master's
// replay waits instead: it makes the write that starts transfer k only once
// the slave's replay has made every write it made before that transfer
// arrived. Where the slave's game only loaded its next reply since the
// transfer before (SIODATA8 writes from its serial interrupt, the steady
// state of a session) there is no wait: keeping the two in step there is
// the link's own job, and what the replay tests.
//
// Returns, for each of the master's events, the slave progress (1 + the
// index of the slave's event for transfer k; see replay_events) it must
// wait for, or 0.
//
// The slave's side of it: for each of its transfers, 1 + the index of its
// event, where the master waits for that transfer, or 0.
static std::vector<uint32_t> session_start_transfers(
    const std::vector<TraceEvent>& slave) {
    std::vector<uint32_t> slave_at;
    bool setup = true; // everything before the first transfer
    int last_siocnt = -1;
    for (size_t i = 0; i < slave.size(); ++i) {
        const TraceEvent& e = slave[i];
        if (e.kind == 'C') {
            slave_at.push_back(setup ? (uint32_t)i + 1 : 0);
            setup = false;
        } else if (e.kind == 'W' && e.reg == 'c' && e.value == last_siocnt) {
            // SIOCNT written again with the value it had: nothing about
            // the link changed. Advance Wars' slave does this after every
            // transfer, re-arming its serial interrupt; counting it as
            // setup would make every transfer a session start.
        } else if (!(e.kind == 'W' && e.reg == 'd')) {
            setup = true;
        }
        if (e.kind == 'W' && e.reg == 'c')
            last_siocnt = e.value;
    }
    return slave_at;
}

static std::vector<uint32_t> session_start_gates(
    const std::vector<TraceEvent>& master, const std::vector<TraceEvent>& slave) {
    const std::vector<uint32_t> slave_at = session_start_transfers(slave);
    std::vector<uint32_t> gates(master.size(), 0);
    size_t k = 0;
    long start = -1; // the master's write that starts transfer k
    for (size_t i = 0; i < master.size(); ++i) {
        const TraceEvent& e = master[i];
        if (e.kind == 'W' && e.reg == 'c' && (e.value & 0x80)
            && ((e.value >> 12) & 3) == 2) // multiplayer, start
            start = (long)i;
        else if (e.kind == 'C') {
            if (k < slave_at.size() && start >= 0)
                gates[start] = slave_at[k];
            ++k;
            start = -1;
        }
    }
    return gates;
}

// --session-transfers N: keep only the first N transfers of every session
// (and every session's setup), so a replay over a slow link still covers
// each session start and end in reasonable time. A transfer costs the link
// a round trip, so over 50 ms each way a whole trade (36622 transfers)
// would take half an hour. Both sides cut at the same transfers: sessions
// start where the slave's recording shows setup (session_start_transfers).
// A cut is invisible to the link: the master stops starting transfers and,
// a while later, sets up the next session.
static std::vector<TraceEvent> trim_sessions(const std::vector<TraceEvent>& ev,
    const std::vector<uint32_t>& slave_at, long keep) {
    std::vector<long> starts; // 1-based transfer numbers
    for (size_t k = 0; k < slave_at.size(); ++k)
        if (slave_at[k])
            starts.push_back((long)k + 1);
    auto kept = [&](long t) { // transfer t
        long start = 1;
        for (long s : starts)
            if (s <= t)
                start = s;
        return t - start < keep;
    };
    std::vector<TraceEvent> out;
    long c = 0; // transfers before this event
    for (const TraceEvent& e : ev) {
        if (e.kind == 'C') {
            ++c;
            if (kept(c))
                out.push_back(e);
        } else if (e.kind != 'W' || kept(c + 1)) {
            // Writes belong with the transfer they lead up to; the
            // meeting points stay.
            out.push_back(e);
        }
    }
    return out;
}

// The transfers the link completed during the replay, with the replay clock
// at the time, waiting to be matched against the recording.
struct ReplayCommit {
    uint64_t clock;
    LinkObservation e;
};
static std::deque<ReplayCommit> g_replay_commits;
static uint64_t g_replay_clock = 0;

static void replay_observe(const LinkObservation& e) {
    if (e.kind == LINK_OBSERVED_COMMIT)
        g_replay_commits.push_back({ g_replay_clock, e });
}

// Link time in slices no longer than the core's own between interrupts
// (a scanline is 1232 cycles), each frame of it paced like a real one.
static constexpr uint64_t kReplaySlice = 256;

static void replay_step(uint64_t ticks) {
    const uint64_t frame_before = g_replay_clock / TICKS_PER_FRAME;
    LinkUpdate(CurrentGBA(), (int)ticks);
    g_replay_clock += ticks;
    if (g_replay_clock / TICKS_PER_FRAME != frame_before) {
        // What the core does at the end of every frame (CPULoop).
        CheckLinkConnection();
        ++g_frame;
        pace_frame();
    }
}

static void replay_advance_to(uint64_t clock) {
    while (g_replay_clock < clock)
        replay_step(std::min<uint64_t>(kReplaySlice, clock - g_replay_clock));
}

static void replay_frame() {
    replay_advance_to(g_replay_clock + TICKS_PER_FRAME);
}

// A game's write to a link register, as the CPU would make it (gba.cpp's
// CPUUpdateRegister).
static void replay_write(char which, uint16_t value) {
    switch (which) {
    case 'c':
        StartLink(CurrentGBA(), value);
        break;
    case 'd':
        if (((io16(COMM_SIOCNT) >> 12) & 3) != 3) { // not UART
            CurrentGBA().g_ioMem[COMM_SIODATA8] = (uint8_t)value;
            CurrentGBA().g_ioMem[COMM_SIODATA8 + 1] = (uint8_t)(value >> 8);
        }
        break;
    case 'r':
        StartGPLink(CurrentGBA(), value);
        break;
    }
}

// How long, in seconds of wall time, a replay waits for the next recorded
// transfer (or the master for the slave) before calling it lost. Wall time,
// not emulated: how fast each side's emulated time passes while it waits
// depends on the link (an idle socket slave polls, a master on a slow link
// waits a round trip per transfer).
static constexpr double kReplayWaitSeconds = 120;

// gates: session_start_gates() for the master; reports:
// session_start_transfers() for the slave, which tells the master when it
// gets to those transfers (and only those: the master reads the pipe only
// where it waits, and a pipe holds a few kilobytes).
static void replay_events(const std::vector<TraceEvent>& events,
    const std::vector<uint32_t>& gates, const std::vector<uint32_t>& reports,
    Barrier& b) {
    uint64_t anchor = 0;
    long commits = 0;
    long waits = 0;
    int64_t early = 0, late = 0; // commit clocks against the recording
    for (size_t i = 0; i < events.size(); ++i) {
        const TraceEvent& e = events[i];
        switch (e.kind) {
        case 'W':
            replay_advance_to(anchor + e.d);
            if (i < gates.size() && gates[i]) {
                ++waits;
                const double deadline = now_seconds() + kReplayWaitSeconds;
                while (b.peer_progress(gates[i]) < gates[i]) {
                    if (now_seconds() >= deadline)
                        die("replay: the slave never got to transfer %ld",
                            commits + 1);
                    replay_step(kReplaySlice);
                }
            }
            replay_write(e.reg, e.value);
            if (g_trace)
                fprintf(stderr, "[P%d f%06ld] replay: @%llu write %c %04x\n",
                    g_player, g_frame, (unsigned long long)g_replay_clock,
                    e.reg, e.value);
            anchor = g_replay_clock;
            break;
        case 'C': {
            if ((size_t)commits < reports.size() && reports[commits])
                b.send('P', reports[commits]);
            const double deadline = now_seconds() + kReplayWaitSeconds;
            while (g_replay_commits.empty()) {
                if (now_seconds() >= deadline)
                    die("replay: transfer %ld (trace line %ld) never came; "
                        "SIOCNT=%04x RCNT=%04x", commits + 1, e.line,
                        io16(COMM_SIOCNT), io16(COMM_RCNT));
                replay_step(kReplaySlice);
            }
            const ReplayCommit got = g_replay_commits.front();
            g_replay_commits.pop_front();
            ++commits;
            if (g_trace)
                fprintf(stderr,
                    "[P%d f%06ld] replay: @%llu transfer %ld %04x %04x "
                    "(recorded +%llu, came +%lld)\n",
                    g_player, g_frame, (unsigned long long)got.clock, commits,
                    got.e.multi[0], got.e.multi[1], (unsigned long long)e.d,
                    (long long)got.clock - (long long)anchor);
            if (memcmp(got.e.multi, e.multi, sizeof(e.multi)) != 0)
                die("replay: transfer %ld (trace line %ld) delivered "
                    "%04x %04x %04x %04x, the recording has %04x %04x %04x %04x",
                    commits, e.line, got.e.multi[0], got.e.multi[1],
                    got.e.multi[2], got.e.multi[3], e.multi[0], e.multi[1],
                    e.multi[2], e.multi[3]);
            const int64_t off = (int64_t)got.clock - (int64_t)(anchor + e.d);
            early = std::min(early, off);
            late = std::max(late, off);
            anchor = got.clock;
            break;
        }
        case 'B':
            replay_advance_to(anchor + e.d);
            fprintf(stderr, "[P%d f%06ld] replay: waitpeer\n", g_player, g_frame);
            b.sync();
            anchor = g_replay_clock;
            break;
        case 'E':
            if (!g_replay_commits.empty())
                die("replay: %zu transfer(s) past the recording's %ld",
                    g_replay_commits.size(), commits);
            break;
        }
    }
    fprintf(stderr,
        "[P%d f%06ld] replay: %ld transfers delivered as recorded "
        "(completion clocks %+lld..%+lld cycles from the recording's; "
        "%ld session starts waited for the slave)\n",
        g_player, g_frame, commits, (long long)early, (long long)late, waits);
}

#if !defined(_WIN32)
// savestate/loadstate on POSIX: the saved game is a fork() of this process,
// stopped in sigwait() until a loadstate wakes it with SIGUSR1. It then
// forks a copy that carries on with the session (the same standard input
// and output) and goes back to waiting, so it can be loaded again; the
// process that asked exits. Everything is restored, the core's timing
// state included, which a save state file leaves out. PIDFILE names the
// waiting process; a saved game ends when the session's standard input
// is closed.
static void fork_savestate(const char* pidfile) {
    if (FILE* f = fopen(pidfile, "r")) {
        int old = 0;
        if (fscanf(f, "%d", &old) == 1 && old > 0)
            kill(old, SIGKILL);
        fclose(f);
    }
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGUSR1);
    sigprocmask(SIG_BLOCK, &set, nullptr);
    fflush(stdout);
    fflush(stderr);
    const pid_t pid = fork();
    if (pid < 0)
        die("fork failed");
    if (pid > 0) {
        FILE* f = fopen(pidfile, "w");
        if (!f)
            die("cannot write %s", pidfile);
        fprintf(f, "%d\n", (int)pid);
        fclose(f);
        return;
    }
    alarm(0);
    // A second at a time: take a pending SIGUSR1 (macOS has no
    // sigtimedwait()), else poll() for the session's standard input closing
    // (no events asked for, so only a hangup or error wakes it early). The
    // load that comes as the driver closes its end is still taken.
    auto take_load = [&set]() {
        sigset_t pending;
        sigemptyset(&pending);
        int sig = 0;
        return sigpending(&pending) == 0 && sigismember(&pending, SIGUSR1)
            && sigwait(&set, &sig) == 0 && sig == SIGUSR1;
    };
    for (;;) {
        if (take_load()) {
            const pid_t c = fork();
            if (c < 0)
                die("fork failed");
            if (c == 0)
                return;
            continue;
        }
        struct pollfd in = { 0, 0, 0 };
        if (poll(&in, 1, 1000) > 0 && (in.revents & (POLLHUP | POLLERR | POLLNVAL))) {
            usleep(100000); // a loadstate racing the close
            sigset_t pending;
            sigemptyset(&pending);
            if (sigpending(&pending) != 0 || !sigismember(&pending, SIGUSR1))
                _exit(0);
        }
    }
}

static void fork_loadstate(const char* pidfile) {
    int pid = 0;
    FILE* f = fopen(pidfile, "r");
    if (!f || fscanf(f, "%d", &pid) != 1 || pid <= 0)
        die("no saved game %s", pidfile);
    fclose(f);
    fflush(stdout);
    fflush(stderr);
    if (kill(pid, SIGUSR1) != 0)
        die("saved game %s (pid %d) is gone", pidfile, pid);
    _exit(0);
}
#endif

static void run_script_file(const Args& a, Barrier& b, const std::string& path,
    int depth) {
    // "-": commands from standard input, one at a time, each answered with
    // "@done FRAME" on standard output once it has run (an authoring
    // session driven by another program; see "peek").
    const bool interactive = path == "-";
    FILE* f = interactive ? stdin : fopen(path.c_str(), "r");
    if (!f)
        die("cannot open script %s", path.c_str());
    // Unbuffered: a forked saved game (fork_savestate) must not hold
    // commands read ahead from the pipe.
    if (interactive)
        setvbuf(stdin, nullptr, _IONBF, 0);
    char line[512];
    for (bool first = true; ; first = false) {
        if (interactive && !first) {
            printf("@done %ld\n", g_frame);
            fflush(stdout);
        }
        if (!fgets(line, sizeof(line), f))
            break;
        char* p = line;
        while (*p == ' ' || *p == '\t')
            p++;
        if (*p == '#' || *p == '\n' || *p == '\0')
            continue;
        char cmd[64], arg1[256];
        long n = 0;
        if (sscanf(p, "%63s", cmd) != 1)
            continue;
        // "rollback CMD" / "norollback CMD": CMD only in --mode rollback on
        // the cable, or only otherwise. (On the wireless adapter next to
        // nothing is guessed, and the games keep other things elsewhere.)
        if (!strcmp(cmd, "rollback") || !strcmp(cmd, "norollback")) {
            if ((cmd[0] == 'r') != (g_rollback && GetLinkMode() == LINK_CABLE_SOCKET))
                continue;
            p += strlen(cmd);
            while (*p == ' ' || *p == '\t')
                p++;
            if (sscanf(p, "%63s", cmd) != 1)
                continue;
        }
        if (!strcmp(cmd, "run")) {
            if (sscanf(p, "%*s %ld", &n) == 1)
                run_frames(n);
        } else if (!strcmp(cmd, "press")) {
            if (sscanf(p, "%*s %255s %ld", arg1, &n) == 2) {
                g_joy_mask = 0;
                run_frames(4);
                g_joy_mask = parse_keys(arg1);
                run_frames(n);
                g_joy_mask = 0;
                run_frames(4);
            }
        } else if (!strcmp(cmd, "hold")) {
            if (sscanf(p, "%*s %255s", arg1) == 1)
                g_joy_mask = parse_keys(arg1);
        } else if (!strcmp(cmd, "release")) {
            g_joy_mask = 0;
        } else if (!strcmp(cmd, "objs")) {
            // Authoring aid: every active object event (flags bit 0).
            const uint8_t* av = gba_ram_ptr(g_player_avatar, 8);
            fprintf(stderr, "[P%d f%06ld] objs (avatar slot %d):\n", g_player,
                g_frame, av ? av[5] : -1);
            for (int i = 0; i < 16; ++i) {
                const uint8_t* o = gba_ram_ptr(g_player_obj + 0x24u * i, 0x24);
                if (!o || !(o[0] & 1))
                    continue;
                fprintf(stderr,
                    "  slot %2d: localId %3d gfx %3d map (%d,%d) at (%d,%d)\n",
                    i, o[8], o[5], o[0xA], o[9],
                    (int16_t)(o[0x10] | (o[0x11] << 8)),
                    (int16_t)(o[0x12] | (o[0x13] << 8)));
            }
        } else if (g_buttons_client && (!strcmp(cmd, "memdump") || !strcmp(cmd, "savestate")
                       || !strcmp(cmd, "loadstate"))) {
            die("%s is not available to a button press client", cmd);
        } else if (!strcmp(cmd, "memdump")) {
            // Authoring aid: raw EWRAM and IWRAM, for finding game state
            // offline.
            if (sscanf(p, "%*s %255s", arg1) == 1) {
                const struct { const char* ext; const uint8_t* mem; size_t len; } r[] = {
                    { "ewram", CurrentGBA().g_workRAM, 0x40000 }, { "iwram", CurrentGBA().g_internalRAM, 0x8000 },
                };
                for (const auto& m : r) {
                    char out[512];
                    snprintf(out, sizeof(out), "%s/p%d_%s.%s", a.dump, g_player,
                        arg1, m.ext);
                    FILE* out_f = m.mem ? fopen(out, "wb") : nullptr;
                    if (out_f) {
                        fwrite(m.mem, 1, m.len, out_f);
                        fclose(out_f);
                    }
                }
            }
        } else if (!strcmp(cmd, "waitmem") || !strcmp(cmd, "mashmem")
            || !strcmp(cmd, "tapmem")) {
            // waitmem MAXFRAMES ADDR HH...: run until the bytes match.
            // mashmem KEYS MAXFRAMES ADDR HH...: tap KEYS (5 frames down,
            // 25 up) until they match -- menu input that a game may drop
            // while the menu is still opening.
            // tapmem KEYS PERIOD MAXFRAMES ADDR HH...: the same, a tap
            // every PERIOD frames, for a cursor that takes longer than 30
            // frames to show where a tap took it (one more tap would carry
            // it past).
            const bool mash = cmd[0] != 'w';
            long maxf = 0, period = 30;
            int used = 0;
            if (cmd[0] == 't'
                    ? sscanf(p, "%*s %255s %ld %ld%n", arg1, &period, &maxf, &used) < 3
                        || period < 6
                    : mash ? sscanf(p, "%*s %255s %ld%n", arg1, &maxf, &used) < 2
                           : sscanf(p, "%*s %ld%n", &maxf, &used) < 1)
                die("usage: %s", cmd[0] == 't'
                        ? "tapmem KEYS PERIOD MAXFRAMES ADDR HH [HH...]"
                        : mash ? "mashmem KEYS MAXFRAMES ADDR HH [HH...]"
                               : "waitmem MAXFRAMES ADDR HH [HH...]");
            MemPattern pat;
            if (!pat.parse(p + used))
                die("%s: bad address or byte list", cmd);
            const uint32_t key = mash ? parse_keys(arg1) : 0;
            long i = 0;
            bool matched;
            if (g_rollback) {
                matched = wait_final(pat, mash ? key : 0, period, maxf, &i);
            } else {
                for (WaitBudget budget(maxf); budget.left() && !pat.matches(); ++i) {
                    if (mash)
                        g_joy_mask = (i % period) < 5 ? key : 0;
                    run_frames(1);
                }
                matched = pat.matches();
            }
            g_joy_mask = 0;
            if (!matched) {
                // Interactively, report it and go on: the session (and its
                // state) is worth more than the command.
                if (!interactive)
                    die("%s %08x: got %s after %ld frames", cmd, pat.addr,
                        pat.got().c_str(), maxf);
                printf("@fail %s %08x: got %s\n", cmd, pat.addr,
                    pat.got().c_str());
                fflush(stdout);
                continue;
            }
            fprintf(stderr, "[P%d f%06ld] %s %08x: %s after %ld frames\n",
                g_player, g_frame, cmd, pat.addr, pat.got().c_str(), i);
        } else if (!strcmp(cmd, "expect")) {
            // expect NAME ADDR HH HH ... -- assert EWRAM/IWRAM bytes; "??"
            // matches any byte. A mismatch fails the run with both values.
            char name[64];
            int used = 0;
            if (sscanf(p, "%*s %63s%n", name, &used) < 1)
                die("usage: expect NAME ADDR HH [HH...]");
            MemPattern pat;
            if (!pat.parse(p + used))
                die("expect %s: bad address or byte list", name);
            const bool ok = pat.matches();
            const std::string got = pat.got();
            const unsigned long addr = pat.addr;
            if (!ok) {
                char out[512];
                snprintf(out, sizeof(out), "%s/p%d_%06ld_expect_%s.png", a.dump,
                    g_player, g_frame, name);
                dump_png(out);
                if (!interactive)
                    die("expect %s failed at %08lx: got %s", name, addr,
                        got.c_str());
                printf("@fail expect %s: got %s\n", name, got.c_str());
                fflush(stdout);
                continue;
            }
            fprintf(stderr, "[P%d f%06ld] expect %s ok: %s\n", g_player, g_frame,
                name, got.c_str());
        } else if (!strcmp(cmd, "expectpeer")) {
            // expectpeer NAME ADDR N -- the N bytes at ADDR must be the
            // peer's N bytes of its expectpeer NAME: the two games hold the
            // same thing (the same battle, seen from both sides). Each side
            // gives its own ADDR, so a game that keeps the other player's
            // data elsewhere can be compared with the peer's own. The bytes
            // are taken when the command runs; the game then runs on until
            // the peer's arrive, as a parked game would starve the peer's.
            char name[64];
            unsigned long addr = 0;
            if (sscanf(p, "%*s %63s %lx %ld", name, &addr, &n) != 3 || n < 1
                || n > 4096 || !gba_ram_ptr((uint32_t)addr, (int)n))
                die("usage: expectpeer NAME ADDR N (EWRAM/IWRAM, N <= 4096)");
            const uint8_t* m = gba_ram_ptr((uint32_t)addr, (int)n);
            std::vector<uint8_t> mine(name, name + strlen(name) + 1);
            mine.insert(mine.end(), m, m + n);
            b.send_blob(mine);
            std::vector<uint8_t> theirs;
            g_fps.ExcludeBegin();
            while (!b.take_blob(&theirs))
                run_frames(1);
            g_fps.ExcludeEnd();
            const size_t name_len = strlen(name) + 1;
            if (theirs.size() < name_len || memcmp(theirs.data(), name, name_len))
                die("expectpeer %s: the peer compared something else (%s)", name,
                    theirs.empty() ? "" : (const char*)theirs.data());
            std::string diff;
            if (theirs.size() != mine.size()) {
                diff = "the peer compared " + std::to_string(theirs.size() - name_len)
                    + " bytes, this side " + std::to_string(n);
            } else {
                long first_diff = -1, count = 0;
                for (long i = 0; i < n; ++i)
                    if (mine[name_len + i] != theirs[name_len + i]) {
                        if (first_diff < 0)
                            first_diff = i;
                        ++count;
                    }
                if (count) {
                    char buf[160];
                    snprintf(buf, sizeof(buf),
                        "%ld of %ld bytes differ, first at +0x%lx: %02x here, "
                        "%02x on the peer", count, n, first_diff,
                        mine[name_len + first_diff], theirs[name_len + first_diff]);
                    diff = buf;
                }
            }
            if (!diff.empty()) {
                char out[512];
                snprintf(out, sizeof(out), "%s/p%d_%06ld_expectpeer_%s.png", a.dump,
                    g_player, g_frame, name);
                dump_png(out);
                if (!interactive)
                    die("expectpeer %s failed at %08lx: %s", name, addr, diff.c_str());
                printf("@fail expectpeer %s: %s\n", name, diff.c_str());
                fflush(stdout);
                continue;
            }
            fprintf(stderr, "[P%d f%06ld] expectpeer %s ok: %ld bytes\n", g_player,
                g_frame, name, n);
        } else if (!strcmp(cmd, "expectsave")) {
            // expectsave NAME OFFSET HH HH ... -- as expect, on the battery
            // save in this process: for a button press client, its own, as
            // it sent it or as the server sent it back.
            char name[64];
            int used = 0;
            unsigned long at = 0;
            if (sscanf(p, "%*s %63s %lx%n", name, &at, &used) != 2)
                die("usage: expectsave NAME OFFSET HH [HH...]");
            const std::vector<uint8_t> battery = link_buttons::GetBattery(nullptr, &CurrentGBA());
            unsigned want = 0;
            int more = 0;
            for (const char* q = p + used; sscanf(q, "%x%n", &want, &more) == 1; q += more, ++at) {
                if (at >= battery.size() || battery[at] != want)
                    die("expectsave %s failed at %lx of %zu: got %02x, want %02x", name, at,
                        battery.size(), at < battery.size() ? battery[at] : 0, want);
            }
            fprintf(stderr, "[P%d f%06ld] expectsave %s ok\n", g_player, g_frame, name);
        } else if (!strcmp(cmd, "peek")) {
            // peek ADDR N: N bytes of EWRAM/IWRAM, on standard output (for
            // a program driving an interactive session) and in the log.
            unsigned long addr = 0;
            if (sscanf(p, "%*s %lx %ld", &addr, &n) != 2 || n < 1 || n > 4096
                || !gba_ram_ptr((uint32_t)addr, (int)n))
                die("usage: peek ADDR N (EWRAM/IWRAM, N <= 4096)");
            const uint8_t* m = gba_ram_ptr((uint32_t)addr, (int)n);
            std::string hex;
            char h[4];
            for (long i = 0; i < n; ++i) {
                snprintf(h, sizeof(h), "%02x", m[i]);
                hex += h;
            }
            printf("@peek %08lx %s\n", addr, hex.c_str());
            fflush(stdout);
            fprintf(stderr, "[P%d f%06ld] peek %08lx: %s\n", g_player, g_frame,
                addr, hex.c_str());
        } else if (!strcmp(cmd, "savestate") || !strcmp(cmd, "loadstate")) {
            // Authoring aids, to try a move again from. A generator script
            // must not load one: it plays from a new game.
            if (sscanf(p, "%*s %255s", arg1) != 1)
                die("usage: %s NAME", cmd);
            char out[512];
#if defined(_WIN32)
            snprintf(out, sizeof(out), "%s/p%d_%s.sgm", a.dump, g_player, arg1);
            const bool ok = cmd[0] == 's' ? CurrentGBA().CPUWriteState(out) : CurrentGBA().CPUReadState(out);
            if (!ok)
                die("%s %s failed", cmd, out);
#else
            snprintf(out, sizeof(out), "%s/p%d_%s.pid", a.dump, g_player, arg1);
            if (cmd[0] == 's')
                fork_savestate(out);
            else
                fork_loadstate(out);
#endif
            g_joy_mask = 0;
        } else if (!strcmp(cmd, "where")) {
            PlayerPos q = read_player();
            fprintf(stderr, "[P%d f%06ld] where: map (%d,%d) at (%d,%d)\n",
                g_player, g_frame, q.group, q.num, q.x, q.y);
        } else if (!strcmp(cmd, "walk")) {
            if (sscanf(p, "%*s %255s %ld", arg1, &n) != 2 || n < 1)
                die("usage: walk UP|DOWN|LEFT|RIGHT N");
            walk(arg1, n);
        } else if (!strcmp(cmd, "enter")) {
            int g = 0, m = 0;
            if (sscanf(p, "%*s %255s %d %d", arg1, &g, &m) != 3)
                die("usage: enter DIR GROUP NUM");
            enter(arg1, g, m);
        } else if (!strcmp(cmd, "waitmap")) {
            int g = 0, m = 0;
            long maxf = 600;
            if (sscanf(p, "%*s %d %d %ld", &g, &m, &maxf) < 2)
                die("usage: waitmap GROUP NUM [MAXFRAMES]");
            waitmap(g, m, maxf);
        } else if (!strcmp(cmd, "mashmap")) {
            int g = 0, m = 0;
            long maxf = 3600;
            if (sscanf(p, "%*s %255s %d %d %ld", arg1, &g, &m, &maxf) < 3)
                die("usage: mashmap BUTTON GROUP NUM [MAXFRAMES]");
            mashmap(arg1, g, m, maxf);
        } else if (!strcmp(cmd, "caughtup")) {
            // The rollback link has run at least so many frames to keep up
            // with the other side. One that takes all its time for its own
            // frames runs none, rightly.
            LinkRollbackStats st;
            if (!GetLinkRollbackStats(&st))
                die("caughtup: not linked in rollback mode");
            long least = 0;
            sscanf(p, "%*s %ld", &least);
            fprintf(stderr, "[P%d f%06ld] caughtup: %lld frames, %.1f ahead\n", g_player, g_frame,
                (long long)st.catch_ups, st.ahead);
            if (st.catch_ups < least && !kept_pace())
                fprintf(stderr, "[P%d f%06ld] caughtup: not judged, this host is too slow\n", g_player, g_frame);
            else if (st.catch_ups < least)
                die("caughtup: fewer than %ld frames", least);
        } else if (!strcmp(cmd, "behind")) {
            // The rollback link's other side is at most so many frames
            // further on.
            LinkRollbackStats st;
            if (!GetLinkRollbackStats(&st))
                die("behind: not linked in rollback mode");
            long most = 0;
            sscanf(p, "%*s %ld", &most);
            fprintf(stderr, "[P%d f%06ld] behind: %.1f frames\n", g_player, g_frame, -st.ahead);
            if (-st.ahead > most)
                die("behind: more than %ld frames", most);
        } else if (!strcmp(cmd, "relink")) {
            // The path breaks (--net cut): the rollback link must notice,
            // and be up again, a new session, within so many frames.
            long most = 1800;
            sscanf(p, "%*s %ld", &most);
            long left = most;
            while (LinkRollbackActive() && left-- > 0)
                run_frames(1);
            if (LinkRollbackActive())
                die("relink: the link was not lost in %ld frames", most);
            const long lost = g_frame;
            while (!LinkRollbackActive() && left-- > 0) {
                if (GetOpenLinkMode() == LINK_DISCONNECTED)
                    die("relink: the link closed instead of reconnecting");
                run_frames(1);
            }
            if (!LinkRollbackActive())
                die("relink: not linked again in %ld frames", most);
            fprintf(stderr, "[P%d f%06ld] relink: linked again after %ld frames\n", g_player, g_frame,
                g_frame - lost);
        } else if (!strcmp(cmd, "expectpicture")) {
            // The screen shows something, not one colour all over: in
            // button press mode, the server's frames arrive and are drawn.
            const uint32_t* px = CurrentGBA().g_pix ? (const uint32_t*)CurrentGBA().g_pix + 241 : nullptr;
            bool varied = false;
            for (int y = 0; px && y < 160 && !varied; ++y)
                for (int x = 0; x < 240 && !varied; ++x)
                    varied = ((px[y * 241 + x] ^ px[0]) & 0xffffff) != 0;
            if (!varied)
                die("expectpicture: the screen is one colour");
            fprintf(stderr, "[P%d f%06ld] expectpicture ok\n", g_player, g_frame);
        } else if (!strcmp(cmd, "playout")) {
            // --live: what the client's playout did with the frames, and,
            // with a number, that it showed at least that many.
            LinkButtonsClientStats st;
            if (!GetLinkButtonsClientStats(&st))
                die("playout: not a live button press client");
            fprintf(stderr,
                "[P%d f%06ld] playout: shown %lld, shown again %lld, skipped %lld, keeps %d\n",
                g_player, g_frame, (long long)st.shown, (long long)st.repeats,
                (long long)st.skipped, st.kept);
            long least = 0;
            if (sscanf(p, "%*s %ld", &least) == 1 && st.shown < least)
                die("playout: %lld frames shown, fewer than %ld", (long long)st.shown, least);
        } else if (!strcmp(cmd, "dump")) {
            if (sscanf(p, "%*s %255s", arg1) == 1) {
                char out[512];
                snprintf(out, sizeof(out), "%s/p%d_%06ld_%s.png", a.dump,
                    g_player, g_frame, arg1);
                dump_png(out);
            }
        } else if (!strcmp(cmd, "savewrite")) {
            if (sscanf(p, "%*s %255s", arg1) == 1) {
                char out[512];
                snprintf(out, sizeof(out), "%s/p%d_%s.sav", a.dump,
                    g_player, arg1);
                if (CurrentGBA().CPUWriteBatteryFile(out))
                    fprintf(stderr, "[P%d f%06ld] battery written to %s\n",
                        g_player, g_frame, out);
                else
                    fprintf(stderr, "[P%d f%06ld] battery write FAILED: %s\n",
                        g_player, g_frame, out);
            }
        } else if (!strcmp(cmd, "speed")) {
            double s = 0;
            if (sscanf(p, "%*s %lf", &s) == 1) {
                g_speed = s;
                g_next_frame_at = 0;
            }
        } else if (!strcmp(cmd, "pause")) {
            if (sscanf(p, "%*s %ld", &n) == 1) {
                fprintf(stderr, "[P%d f%06ld] pausing %ld ms\n", g_player,
                    g_frame, n);
                g_fps.ExcludeBegin();
                sleep_us((unsigned)(n * 1000));
                g_fps.ExcludeEnd();
                g_next_frame_at = 0;
            }
        } else if (!strcmp(cmd, "pc")) {
            fprintf(stderr,
                "[P%d f%06ld] pc=%08x r0=%08x r1=%08x r2=%08x r3=%08x "
                "lr=%08x sp=%08x\n",
                g_player, g_frame, CurrentGBA().armNextPC, CurrentGBA().reg[0].I, CurrentGBA().reg[1].I, CurrentGBA().reg[2].I,
                CurrentGBA().reg[3].I, CurrentGBA().reg[14].I, CurrentGBA().reg[13].I);
        } else if (!strcmp(cmd, "msg")) {
            char* nl = strchr(p, '\n');
            if (nl)
                *nl = 0;
            char* text = p + strlen("msg");
            while (*text == ' ' || *text == '\t')
                text++;
            fprintf(stderr, "[P%d f%06ld] script: %s\n", g_player, g_frame,
                text);
        } else if (!strcmp(cmd, "dropconn")) {
            // Button press mode's client: the connection cut, and back in
            // the same session (the server's game ran on meanwhile).
            if (!g_buttons_client)
                die("dropconn: only the button press client has a connection to drop");
            const uint64_t session = LinkButtonsClientSession();
            const double t0 = now_seconds();
            LinkButtonsClientDropConnection();
            (void)LinkButtonsClientStep(CurrentGBA(), g_joy_mask); // finds it gone
            if (!buttons_reconnect(60.0))
                die("dropconn: the client did not reconnect");
            if (session == 0 || LinkButtonsClientSession() != session)
                die("dropconn: a new session %016llx, was %016llx",
                    (unsigned long long)LinkButtonsClientSession(), (unsigned long long)session);
            fprintf(stderr, "[P%d f%06ld] dropconn: back in the session after %.0f ms\n", g_player,
                g_frame, (now_seconds() - t0) * 1000);
        } else if (!strcmp(cmd, "waitpeer")) {
            // The wireless adapter is up from boot, and its games run on
            // while they wait, as a player's would: a parked game starves
            // the peer. Over sockets the client waits for each frame of
            // the server's, and a server pumped only between pipe polls
            // (a scheduler tick apart on Windows) sent it a few dozen a
            // second where the game wants thousands.
            // "waitpeer run" does the same on any link, for a barrier
            // once the games talk: on the cable over sockets a game parked
            // here stops answering, and the peer's game sits in a transfer
            // waiting for it and never reaches the barrier. A recording
            // leaves it out: the game went on with its transfers, which
            // keep a replay in step by themselves.
            char how[16] = "";
            sscanf(p, "%*s %15s", how);
            const bool running = !strcmp(how, "run");
            if (!running)
                capture_meet_enter('B');
            const LinkMode lm = GetLinkMode();
            g_fps.ExcludeBegin();
            // The rollback link runs no frame past where its peer's history
            // has to catch up: a game parked here would hold the peer's
            // game short of the barrier.
            if (lm == LINK_RFU_IPC || lm == LINK_RFU_SOCKET || running || g_rollback)
                b.sync_running([] { run_frames(1); });
            else
                b.sync();
            g_fps.ExcludeEnd();
            if (!running)
                capture_meet_leave();
        } else if (!strcmp(cmd, "include")) {
            if (sscanf(p, "%*s %255s", arg1) != 1)
                die("usage: include FILE");
            if (depth >= 8)
                die("include %s: nested too deeply", arg1);
            // Relative to the including script's directory.
            std::string inc = arg1;
            const size_t slash = path.find_last_of("/\\");
            if (slash != std::string::npos && inc[0] != '/' && inc[0] != '\\'
                && !(inc.size() > 1 && inc[1] == ':'))
                inc = path.substr(0, slash + 1) + inc;
            run_script_file(a, b, inc, depth + 1);
        } else {
            die("unknown script command '%s'", cmd);
        }
    }
    if (!interactive)
        fclose(f);
}

static void run_script(const Args& a, Barrier& b) {
    // Across hosts the waits count both players' frames (WaitBudget).
    if (RemotePeer::Get().active())
        g_frames_barrier = &b;
    run_script_file(a, b, a.script[g_player], 0);
    g_frames_barrier = nullptr;
    fprintf(stderr, "[P%d f%06ld] script finished\n", g_player, g_frame);
}

static void parse_watch(const char* spec) {
    // NAME=0xADDR[:n]
    Watch w;
    const char* eq = strchr(spec, '=');
    if (!eq) {
        fprintf(stderr, "bad --watch spec '%s' (want NAME=0xADDR[:n])\n", spec);
        exit(1);
    }
    w.name.assign(spec, eq - spec);
    char* end = nullptr;
    w.addr = (uint32_t)strtoul(eq + 1, &end, 0);
    if (end && *end == ':')
        w.len = atoi(end + 1);
    if (w.len < 1 || w.len > 64) {
        fprintf(stderr, "--watch %s: len must be 1..64\n", spec);
        exit(1);
    }
    if (!((w.addr >= 0x02000000 && w.addr < 0x02040000) ||
          (w.addr >= 0x03000000 && w.addr < 0x03008000))) {
        fprintf(stderr, "--watch %s: address must be EWRAM/IWRAM\n", spec);
        exit(1);
    }
    g_watches.push_back(std::move(w));
}

static void link_bringup(const Args& a, Barrier& b);
static void replay_session(const Args& a, Barrier& b);

// Core bring-up, link bring-up, the script, and the session teardown --
// everything after the second process exists, identical for both roles
// (the role is g_player).
static void run_session(const Args& a, Barrier& b) {
    if (a.replay) {
        replay_session(a, b);
        return;
    }

    // ---- Core bring-up ----
    const char* bios = a.bios[g_player];
    const bool no_cartridge = a.no_cartridge && g_player == 1;
    FILE* rf = fopen(a.rom, "rb");
    if (!rf)
        die("cannot open ROM %s", a.rom);
    fseek(rf, 0, SEEK_END);
    long rom_bytes = ftell(rf);
    fseek(rf, 0, SEEK_SET);
    std::vector<char> rom_buf(rom_bytes);
    if (fread(rom_buf.data(), 1, rom_bytes, rf) != (size_t)rom_bytes)
        die("short ROM read");
    fclose(rf);

    coreOptions.saveType = a.savetype;
    coreOptions.useBios = bios ? 1 : 0;
    coreOptions.skipBios = true;
    coreOptions.rtcEnabled = a.rtc ? 1 : 0;

    if (!(no_cartridge ? CurrentGBA().CPULoadNoCartridge()
                       : CurrentGBA().CPULoadRomData(rom_buf.data(), (int)rom_bytes)))
        die("CPULoadRomData failed");
    if (a.savetype == 3)
        CurrentGBA().flashSetSize(a.flash_size);
    // eepromMask starts 0 (= matches every ROM address in IsEEPROM) until
    // eepromSetSize runs; the GUI calls this from LoadGame (e285d2eb) and
    // every embedder must do the same or all ROM data reads return 0.
    // The size self-corrects to 8K on the first oversized EEPROM DMA.
    if (a.savetype == 1)
        CurrentGBA().eepromSetSize(SIZE_EEPROM_512);
    CurrentGBA().rtcEnable(a.rtc);
    if (bios)
        CurrentGBA().CPUInit(bios, true);
    else
        CurrentGBA().CPUInit("", false);
    CurrentGBA().SetSaveType(no_cartridge ? 5 : a.savetype);
    soundInit();
    CurrentGBA().CPUReset();
    // "none": no battery file, the game starts from erased memory (a new
    // game; a script can play it to the game's own save point and keep
    // the battery with savewrite).
    if (strcmp(a.sav[g_player], "none") != 0
        && !CurrentGBA().CPUReadBatteryFile(a.sav[g_player]))
        die("battery load failed: %s", a.sav[g_player]);
    fprintf(stderr, "[P%d] loaded ROM + battery %s\n", g_player,
        a.sav[g_player]);
    emulating = 1;

    systemColorDepth = 32;
    systemRedShift = 3;
    systemGreenShift = 11;
    systemBlueShift = 19;
    for (int i = 0; i < 0x10000; ++i) {
        const uint32_t r5 = (uint32_t)(i & 0x1F);
        const uint32_t g5 = (uint32_t)((i >> 5) & 0x1F);
        const uint32_t b5 = (uint32_t)((i >> 11) & 0x1F);
        systemColorMap32[i] = (r5 << systemRedShift) |
            (g5 << systemGreenShift) | (b5 << systemBlueShift) | 0xFF000000u;
    }

    link_bringup(a, b);
    // What the built-in BIOS waits for depends on the link.
    if (no_cartridge)
        CurrentGBA().CPUReset();

    if (a.capture)
        capture_start(a.capture);

    run_script(a, b);
    LinkRollbackStats rb;
    if (GetLinkRollbackStats(&rb))
        fprintf(stderr,
            "[P%d] rollback: %lld frames, went back %lld times (%lld frames run again, "
            "at most %lld at once), %lld waits (%lld ms), %lld frames run to catch up, "
            "%lld transfers, %lld guessed wrong, %lld hints, round trip %.0f ms, window %d\n",
            g_player, (long long)rb.frames, (long long)rb.rollbacks,
            (long long)rb.frames_replayed, (long long)rb.max_depth, (long long)rb.waits,
            (long long)rb.wait_ms, (long long)rb.catch_ups, (long long)rb.transfers,
            (long long)rb.wrong_guesses, (long long)rb.hints, rb.rtt_ms, rb.window);
    if (!g_fps.Report(g_player))
        die("the game fell short of %.0f frames a second, or of %.0f on average", g_fps.Minimum(),
            g_fps.MinimumAverage());

    // Final screen state for post-mortem.
    char out[512];
    snprintf(out, sizeof(out), "%s/p%d_%06ld_final.png", a.dump, g_player,
        g_frame);
    dump_png(out);

    // Keep the session alive until the peer's script is also done. The
    // capture runs on to here: the peer may still be clocking transfers
    // this side has to answer.
    g_script_done = true;
    b.sync_running([] { run_frames(1); });
    capture_meet_enter('E');
    capture_finish();

    // Button press mode: the server keeps player 1's game running until
    // player 1 has gone; its last frames may still be on their way. (The
    // link stays up for player 1 to come back, until it is closed.)
    if (g_buttons_server) {
        const double until = now_seconds() + 30.0;
        while (LinkButtonsServerPlayerConnected() && now_seconds() < until)
            run_frames(1);
    }

    CloseLink();
}

// The replay's session: the link as above, with the recorded register
// writes in place of a game (see "Link capture and replay").
static void replay_session(const Args& a, Barrier& b) {
    // The link code needs only the I/O registers.
    CurrentGBA().g_ioMem = (uint8_t*)calloc(0x400, 1);
    if (!CurrentGBA().g_ioMem)
        die("calloc failed");
    std::vector<TraceEvent> events = load_trace(a.replay, g_player);
    std::vector<TraceEvent> slave =
        g_player == 0 ? load_trace(a.replay, 1) : events;
    if (a.session_transfers > 0) {
        const std::vector<uint32_t> sessions = session_start_transfers(slave);
        events = trim_sessions(events, sessions, a.session_transfers);
        slave = trim_sessions(slave, sessions, a.session_transfers);
    }
    std::vector<uint32_t> gates, reports;
    if (g_player == 0)
        gates = session_start_gates(events, slave);
    else
        reports = session_start_transfers(events);
    fprintf(stderr, "[P%d] replaying %zu events from %s_p%d.linktrace.gz\n",
        g_player, events.size(), a.replay, g_player);

    link_bringup(a, b);

    g_replay_clock = 0;
    SetLinkObserver(replay_observe);
    replay_events(events, gates, reports, b);
    b.sync_running(replay_frame);
    SetLinkObserver(nullptr);

    CloseLink();
}

// The path for --latency-ms and --net, in the parent; the child connects
// to it.
static LatencyProxy g_latency_proxy;

// The proxy listens 10000 below the link's own port: 10000-19999 is below
// every platform's ephemeral range too.
static uint16_t latency_proxy_port() {
    return RemoteProxyPort((uint16_t)(IP_LINK_PORT - 10000));
}

static void link_bringup(const Args& a, Barrier& b) {
    const bool rfu = !strcmp(a.link, "rfu");
    const bool rollback = !strcmp(a.mode, "rollback");
    const bool socket_mode = !strcmp(a.mode, "socket") || rollback;
    SetLinkTimeout(a.timeout_ms);
    if (!strcmp(a.link, "none")) {
        // No link driver at all — for isolating link-vs-core behavior.
    } else if (!strcmp(a.mode, "buttons")) {
        // Button press mode: player 0 is the server, and runs player 1's
        // game too, in a thread; player 1 steps that game and reads it.
        if (g_player == 0) {
            LinkButtonsHostConfig host;
            host.rom = a.rom;
            if (a.host_patch)
                host.patch = a.host_patch;
            if (a.bios[0])
                host.bios = a.bios[0];
            SetLinkButtonsHost(&host);
            g_buttons_server = true;
            EnableLinkServer(true, 1);
            ConnectionState st = InitLink(rfu ? LINK_RFU_SOCKET : LINK_CABLE_SOCKET, nullptr, &CurrentGBA());
            if (st != LINK_NEEDS_UPDATE)
                die("server InitLink returned %d", (int)st);
            wait_buttons_listening();
            if (a.net.active()) {
                if (!RemoteStartProxy(g_latency_proxy, latency_proxy_port(),
                        IP_LINK_PORT, a.net))
                    die("cannot start the latency proxy on port %u",
                        (unsigned)latency_proxy_port());
                fprintf(stderr, "[P0] net: %s\n", a.net.Describe().c_str());
            }
            b.sync();
            pump_connect("server");
        } else {
            b.sync();
            EnableLinkServer(false, 0);
            SetLinkServerHost(RemoteServerHost());
            if (a.net.active())
                IP_LINK_PORT = latency_proxy_port();
            SetLinkButtonsClientLockstep(!g_live);
            if (g_buffer >= 0)
                SetLinkButtonsClientBuffer(g_buffer);
            ConnectionState st = InitLink(rfu ? LINK_RFU_SOCKET : LINK_CABLE_SOCKET, nullptr, &CurrentGBA());
            if (st != LINK_NEEDS_UPDATE)
                die("client InitLink returned %d", (int)st);
            pump_connect("client");
            if (!LinkButtonsClientActive())
                die("the server did not link in button press mode");
            g_buttons_client = true;
        }
    } else if (socket_mode) {
        if (g_player == 0) {
            EnableLinkServer(true, 1);
            SetLinkRollback(rollback);
            ConnectionState st = InitLink(rfu ? LINK_RFU_SOCKET : LINK_CABLE_SOCKET, nullptr, &CurrentGBA());
            if (st != LINK_NEEDS_UPDATE)
                die("server InitLink returned %d", (int)st);
            if (a.net.active()) {
                if (!RemoteStartProxy(g_latency_proxy, latency_proxy_port(),
                        IP_LINK_PORT, a.net))
                    die("cannot start the latency proxy on port %u",
                        (unsigned)latency_proxy_port());
                fprintf(stderr, "[P0] net: %s\n", a.net.Describe().c_str());
            }
            b.sync();
            pump_connect("server");
        } else {
            b.sync(); // wait for the server to be listening
            EnableLinkServer(false, 0);
            SetLinkServerHost(RemoteServerHost());
            if (a.net.active())
                IP_LINK_PORT = latency_proxy_port();
            ConnectionState st = InitLink(rfu ? LINK_RFU_SOCKET : LINK_CABLE_SOCKET, nullptr, &CurrentGBA());
            if (st != LINK_NEEDS_UPDATE)
                die("client InitLink returned %d", (int)st);
            pump_connect("client");
        }
    } else {
        // Deterministic role assignment: parent inits first.
        if (g_player == 0) {
            ConnectionState st = InitLink(rfu ? LINK_RFU_IPC : LINK_CABLE_IPC, nullptr, &CurrentGBA());
            if (st != LINK_OK)
                die("InitLink returned %d", (int)st);
            b.sync();
        } else {
            b.sync();
            ConnectionState st = InitLink(rfu ? LINK_RFU_IPC : LINK_CABLE_IPC, nullptr, &CurrentGBA());
            if (st != LINK_OK)
                die("InitLink returned %d", (int)st);
        }
    }
    if (rollback && !LinkRollbackActive())
        die("the link is not in rollback mode");
    g_rollback = rollback;
    fprintf(stderr, "[P%d] link up (player id %d, mode %s, link %s)\n",
        g_player, GetLinkPlayerId(), a.mode, a.link);
    b.sync();
}

#if defined(_WIN32)
// Start the second process: this executable again, with every original
// argument plus --child and the barrier's two ends as handle values
// (CreateProcess inherits them). The child re-parses the arguments in
// main(); the link namespace it picks up from the inherited environment.
static HANDLE spawn_child(int argc, char** argv, Barrier& b) {
    char exe[MAX_PATH];
    const DWORD len = GetModuleFileNameA(NULL, exe, sizeof(exe));
    if (len == 0 || len >= sizeof(exe))
        die("GetModuleFileName failed");
    std::string cmd = std::string("\"") + exe + "\"";
    for (int i = 1; i < argc; i++) {
        cmd += " \"";
        cmd += argv[i];
        cmd += "\"";
    }
    cmd += " --child --pipes " + b.child_ends();
    STARTUPINFOA si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    if (!CreateProcessA(NULL, &cmd[0], NULL, NULL, TRUE, CREATE_SUSPENDED,
            NULL, NULL, &si, &pi))
        die("CreateProcess failed: %lu", GetLastError());
    // Tie the child's life to ours: a parent that fails (any die()) must
    // not leave the child emulating until its watchdog, which under ctest
    // turns a quick failure into a long hang. The job's only handle is
    // ours, so it closes -- and kills the child -- whenever we exit.
    HANDLE job = CreateJobObjectA(NULL, NULL);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim;
        memset(&lim, 0, sizeof(lim));
        lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim,
            sizeof(lim));
        AssignProcessToJobObject(job, pi.hProcess);
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    return pi.hProcess;
}
#endif

int main(int argc, char** argv) {
    // Loopback-only listener: the socket runner does the same, and it is
    // what keeps this harness off the real interfaces. A wildcard bind
    // makes the process look like a network server (Windows Firewall asks
    // about it, and the port is reachable from the LAN); the test only
    // ever talks to its own child over 127.0.0.1.
    IP_LINK_BIND_ADDRESS = "127.0.0.1";

    // A port derived from the parent's pid keeps parallel ctest jobs, and a
    // real emulator session on the default 5738, out of each other's way.
    // The child takes it from the environment: fork() and CreateProcess
    // both inherit it, and the Windows child is a fresh process that would
    // otherwise derive another port from its own pid. 20000-29999 stays
    // below every platform's ephemeral range (as in link_socket_runner).
    const char* port_env = getenv("VBAM_LINK_TEST_PORT");
    if (port_env && *port_env) {
        IP_LINK_PORT = (uint16_t)atoi(port_env);
    } else {
        IP_LINK_PORT = FreeLinkTestPort(proc_pid());
        char buf[8];
        snprintf(buf, sizeof(buf), "%u", (unsigned)IP_LINK_PORT);
        set_env("VBAM_LINK_TEST_PORT", buf);
    }

    Args a;
    double pace = -1;
    bool child_mode = false;
    unsigned long long pipe_rd = 0, pipe_wr = 0;
    for (int i = 1; i < argc; ++i) {
        auto next = [&]() -> const char* {
            if (i + 1 >= argc) {
                fprintf(stderr, "missing value for %s\n", argv[i]);
                exit(1);
            }
            return argv[++i];
        };
        if (!strcmp(argv[i], "--mode")) a.mode = next();
        else if (!strcmp(argv[i], "--link")) a.link = next();
        else if (!strcmp(argv[i], "--savetype")) a.savetype = atoi(next());
        else if (!strcmp(argv[i], "--flash-size"))
            a.flash_size = (int)strtol(next(), nullptr, 0);
        else if (!strcmp(argv[i], "--no-rtc")) a.rtc = false;
        else if (!strcmp(argv[i], "--rom")) a.rom = next();
        else if (!strcmp(argv[i], "--sav0")) a.sav[0] = next();
        else if (!strcmp(argv[i], "--sav1")) a.sav[1] = next();
        else if (!strcmp(argv[i], "--script0")) a.script[0] = next();
        else if (!strcmp(argv[i], "--script1")) a.script[1] = next();
        else if (!strcmp(argv[i], "--dump")) a.dump = next();
        else if (!strcmp(argv[i], "--bios")) a.bios[0] = a.bios[1] = next();
        else if (!strcmp(argv[i], "--bios0")) a.bios[0] = next();
        else if (!strcmp(argv[i], "--bios1")) a.bios[1] = next();
        else if (!strcmp(argv[i], "--no-cartridge")) a.no_cartridge = true;
        else if (!strcmp(argv[i], "--speed")) g_speed = atof(next());
        else if (!strcmp(argv[i], "--live")) g_live = true;
        else if (!strcmp(argv[i], "--sound-paced")) g_sound_paced = true;
        else if (!strcmp(argv[i], "--buffer")) g_buffer = atoi(next());
        else if (!strcmp(argv[i], "--min-fps")) g_fps.SetMinimum(atof(next()));
        else if (!strcmp(argv[i], "--min-avg-fps")) g_fps.SetMinimumAverage(atof(next()));
        else if (!strcmp(argv[i], "--timeout")) a.timeout_ms = atoi(next());
        else if (!strcmp(argv[i], "--watchdog")) a.watchdog_s = (unsigned)atoi(next());
        else if (!strcmp(argv[i], "--trace")) g_trace = true;
        else if (!strcmp(argv[i], "--verbose")) systemVerbose = atoi(next());
        else if (!strcmp(argv[i], "--watch")) parse_watch(next());
        else if (!strcmp(argv[i], "--player-obj"))
            g_player_obj = (uint32_t)strtoul(next(), nullptr, 0);
        else if (!strcmp(argv[i], "--player-avatar"))
            g_player_avatar = (uint32_t)strtoul(next(), nullptr, 0);
        else if (!strcmp(argv[i], "--link-objs"))
            g_link_objs = (uint32_t)strtoul(next(), nullptr, 0);
        else if (!strcmp(argv[i], "--capture")) a.capture = next();
        else if (!strcmp(argv[i], "--host-patch")) a.host_patch = next();
        // --speed that a later --speed does not override (the tests add it
        // for --mode buttons ahead of their own --speed).
        else if (!strcmp(argv[i], "--pace")) pace = atof(next());
        else if (!strcmp(argv[i], "--replay")) a.replay = next();
        else if (!strcmp(argv[i], "--session-transfers"))
            a.session_transfers = atol(next());
        else if (!strcmp(argv[i], "--latency-ms"))
            a.net.SetDelay((unsigned)atoi(next()));
        else if (!strcmp(argv[i], "--net")) {
            std::string bad;
            if (!a.net.Parse(next(), &bad)) {
                fprintf(stderr, "--net: unknown setting %s\n", bad.c_str());
                return 1;
            }
        }
        else if (RemotePeer::Get().ParseArg(argc, argv, &i)) {
        }
        else if (!strcmp(argv[i], "--child"))
            child_mode = true;
        else if (!strcmp(argv[i], "--pipes") && i + 2 < argc) {
            pipe_rd = strtoull(argv[++i], nullptr, 10);
            pipe_wr = strtoull(argv[++i], nullptr, 10);
        }
        else {
            fprintf(stderr, "unknown arg %s\n", argv[i]);
            return 1;
        }
    }
    if (!a.replay
        && (!a.rom || !a.sav[0] || !a.sav[1] || !a.script[0] || !a.script[1])) {
        fprintf(stderr,
            "required: --rom --sav0 --sav1 --script0 --script1, or --replay\n");
        return 1;
    }
    if (a.replay && a.capture) {
        fprintf(stderr, "--replay and --capture do not go together\n");
        return 1;
    }
    if (a.net.active() && strcmp(a.mode, "socket") != 0 && strcmp(a.mode, "rollback") != 0 && strcmp(a.mode, "buttons") != 0) {
        fprintf(stderr, "--latency-ms and --net need --mode socket or buttons\n");
        return 1;
    }
    if (pace >= 0)
        g_speed = pace;
    if (!strcmp(a.mode, "buttons") && (a.replay || a.capture)) {
        fprintf(stderr, "--mode buttons plays the game: no --replay or --capture\n");
        return 1;
    }
    g_dump_dir = a.dump;

    // Across hosts (link_remote.h): this host runs one player and the other
    // host the other, with the same arguments; no second process here.
    RemoteSetUpLinkAddress();
    if (RemotePeer::Get().active()) {
        RemotePeer& remote = RemotePeer::Get();
        if (strcmp(a.mode, "socket") != 0 && strcmp(a.mode, "rollback") != 0 && strcmp(a.mode, "buttons") != 0) {
            fprintf(stderr, "only --mode socket and --mode buttons cross hosts\n");
            return 1;
        }
        // What both must agree on: the session, by file name (the paths
        // differ from host to host), and the path.
        auto base = [](const char* path) -> std::string {
            if (!path)
                return "-";
            const char* b = path;
            for (const char* c = path; *c; c++)
                if (*c == '/' || *c == '\\')
                    b = c + 1;
            return b;
        };
        remote.Open(std::string("emerald_link_runner mode=") + a.mode
            + " link=" + a.link + " replay=" + base(a.replay) + " scripts=" + base(a.script[0])
            + "," + base(a.script[1]) + " net="
            + (a.net.active() ? a.net.Spec() : std::string("none")));
        g_player = remote.player();
        arm_watchdog(a.watchdog_s);
        Barrier b;
        run_session(a, b);
        remote.Close();
        fprintf(stderr, "[P%d] this player completed its script\n", g_player);
        return 0;
    }
    // The child's arguments are only used on Windows (see below).
    (void)child_mode;
    (void)pipe_rd;
    (void)pipe_wr;

#if defined(_WIN32)
    if (child_mode) {
        // A fresh process the parent started: none of its state is here,
        // so the link namespace came through the inherited environment
        // and the barrier's ends through the command line.
        Barrier b((HANDLE)(uintptr_t)pipe_rd, (HANDLE)(uintptr_t)pipe_wr);
        g_player = 1;
        arm_watchdog(a.watchdog_s);
        run_session(a, b);
        _exit(0);
    }

    // Isolate the IPC namespace from any real emulator instances.
    char ns[16];
    snprintf(ns, sizeof(ns), "eld%d", (int)(proc_pid() % 100000));
    set_env("VBAM_LINK_NAMESPACE", ns);

    Barrier b;
    HANDLE child = spawn_child(argc, argv, b);
    b.child_started();
    g_player = 0;
    arm_watchdog(a.watchdog_s);

    run_session(a, b);

    if (WaitForSingleObject(child, INFINITE) != WAIT_OBJECT_0) {
        fprintf(stderr, "[P0] waiting for the child failed: %lu\n",
            GetLastError());
        return 1;
    }
    DWORD code = 1;
    if (!GetExitCodeProcess(child, &code)) {
        fprintf(stderr, "[P0] GetExitCodeProcess failed: %lu\n",
            GetLastError());
        return 1;
    }
    CloseHandle(child);
    if (code != 0) {
        fprintf(stderr, "[P0] child exited with status 0x%lx\n",
            (unsigned long)code);
        return 1;
    }
    fprintf(stderr, "[P0] both players completed their scripts\n");
    return 0;
#else
    // Isolate the IPC namespace from any real emulator instances.
    char ns[16];
    snprintf(ns, sizeof(ns), "eld%d", (int)(proc_pid() % 100000));
    set_env("VBAM_LINK_NAMESPACE", ns);

    Barrier b;
    const pid_t parent = getpid();
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        return 1;
    }
    bool child = (pid == 0);
    b.set_child(child);
    g_player = child ? 1 : 0;
    if (child)
        g_parent_pid = (int)parent;
    arm_watchdog(a.watchdog_s);

    run_session(a, b);

    if (child)
        _exit(0);
    int status = 0;
    waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fprintf(stderr, "[P0] child exited with status 0x%x\n", status);
        return 1;
    }
    fprintf(stderr, "[P0] both players completed their scripts\n");
    return 0;
#endif
}