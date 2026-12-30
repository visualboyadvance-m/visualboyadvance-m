// Two-process harness for Game Boy (Color) game link sessions -- the
// Pokémon Crystal trade and battle (link.crystal.*) -- over the IPC and
// socket Game Boy link (LINK_GAMEBOY_IPC, LINK_GAMEBOY_SOCKET). The Game Boy
// counterpart of emerald_link_runner.cpp, whose design it follows.
//
// Starts two full GB cores (the second process is a fork() on POSIX, the
// executable run again on Windows), loads the same ROM with per-player
// battery files, links them, and drives each from a per-player input script,
// pacing both processes to the same wall-clock frame rate. Frames can be
// dumped as PNGs for inspection.
//
// The game itself needs a commercial ROM, so it only runs as a test when
// TEST_CRYSTAL_ROM points at one (see CMakeLists.txt and
// crystal-fixtures.md); recordings of the sessions replay without it.
//
// Usage:
//   gb_link_runner --mode ipc|socket|buttons --rom <path>
//                  --sav0 <path>|none --sav1 <path>|none
//                  --script0 <path> --script1 <path>
//                  [--dump <dir>] [--speed <x>] [--timeout <ms>]
//                  [--watchdog <s>] [--pos-addr BB:AAAA] [--capture <prefix>]
//                  [--latency-ms <ms>] [--net <profile>] [--no-link]
//                  [--flee-battles BB:AAAA] [--min-fps <fps>] [--trace]
//                  [--pace <x>]
//   gb_link_runner --mode ipc|socket --replay <prefix>
//                  [--session-bytes <n>] [--latency-ms <ms>] [--net <profile>]
//                  [--speed <x>] [--timeout <ms>] [--trace]
//
// --players 3 or 4 (rollback and buttons) puts that many games on a Four
// Player Adapter (gbFourPlayer.h), each in a process of its own, with
// --script2 and --script3 (default: player 1's), and no battery files. A
// player's script goes by the number the link gives it. --agree ADDR LEN
// (rollback) names the RAM a game has what everyone sent in: in each frame,
// once final, it must be the same in all the games, but for a byte that comes
// a frame sooner or later in one.
//
// --mode buttons links in button press mode (linkButtons.h), as
// emerald_link_runner's does: player 1's game runs in a thread beside
// player 0's, and player 1 steps it over the
// connection.
//
// Either form takes --remote-listen ADDR[:PORT] or --remote-connect
// HOST[:PORT] to run one player on this host and the other on another host,
// started with the same arguments and the other option (link_remote.h);
// player 0 is the one that listens.
//
// "none" for a battery file starts that player with no save (a new game,
// for making fixtures); --no-link runs both players unlinked. --pos-addr
// locates the four bytes map group, map number, y, x the overworld commands
// steer by (default 01:dcb5, wMapGroup in Pokémon Crystal 1.1). --capture
// and --replay record and play back the link session ("Link capture and
// replay" below); --latency-ms puts that many milliseconds of delay each
// way between the players of a socket session (link_latency_proxy.h), and
// --net gives that path a whole profile (jitter, stalls, split reads...).
// --flee-battles names the byte that is nonzero during a battle (01:d22d,
// wBattleMode, in Crystal): a walk interrupted by a wild battle runs from
// it (making fixtures). --min-fps fails the run when the game, over any
// few seconds, ran fewer frames a second than that, and --min-avg-fps when
// it did on average (link_fps_meter.h). --live runs button press mode's
// client as the frontends do, in real time (no script commands that read
// the game's memory).
//
// Addresses: "BB:AAAA" is WRAM bank BB at AAAA (D000-DFFF; banks 1-7 on a
// Game Boy Color), as the pokecrystal symbol files write them. A plain
// address is C000-CFFF (WRAM bank 0), D000-DFFF (bank 1) or FF80-FFFE
// (HRAM).
//
// Script commands (one per line, '#' comments):
//   run N            run N frames with the currently-held keys
//   press KEYS N     4 idle frames, N frames with KEYS held, 4 idle
//   hold KEYS        set held-key mask ('none' clears)
//   release          clear held-key mask
//   dump NAME        write <dump>/p<id>_<frame>_NAME.png
//   expectpicture    fail unless the screen shows more than one colour
//   savewrite NAME   write the battery to <dump>/p<id>_NAME.sav (never the
//                    input .sav)
//   statesave NAME / stateload PATH
//                    save state to <dump>/p<id>_NAME.sgm / load one
//                    (authoring aids; the tests never use them)
//   poke ADDR HH...  write RAM bytes (authoring aid)
//   speed X          change pacing multiplier (0 = unthrottled)
//   pause N          stop emulating for N ms of wall time (the peer keeps
//                    running): a window losing focus, a drag, any stall
//   msg TEXT         log TEXT to stderr with the current frame number
//   waitpeer         rendezvous with the peer
//   relink [N]       --mode rollback, --net cut=MS: the connection breaks, and
//                    the link is up again, all within N frames (1800)
//   dropconn         --mode buttons, a client: cut the connection, and come
//                    back to the same session
//   include FILE     run FILE's commands here (relative to this script)
//   includeif FILE ADDR HH...
//                    include FILE only if the RAM bytes at ADDR match (a
//                    branch on what the game decided, e.g. which player is
//                    the link's clock master)
//   expectsave NAME OFFSET HH...
//                    as expect, on the battery save in this process: a button
//                    press client's own, as it sent it or as it came back
//   expect NAME ADDR HH...
//                    fail the run (and dump a PNG) unless the RAM bytes at
//                    ADDR match; "??" matches any byte
//   waitmem MAXFRAMES ADDR HH...
//                    run until the bytes match; fail after MAXFRAMES
//   mashmem KEYS MAXFRAMES ADDR HH...
//                    tap KEYS until the bytes match
//   walk DIR N       walk N tiles (UP/DOWN/LEFT/RIGHT), waiting out NPCs in
//                    the way; fail if stuck
//   enter DIR G N    hold DIR until on map (G,N): doors, stairs
//   waitmap G N [MAXFRAMES]
//                    run until on map (G,N) (default 600 frames)
//   mashmap KEYS G N [MAXFRAMES]
//                    tap KEYS until on map (G,N) (default 3600 frames)
//   where            log the map and tile
//   memdump NAME     write WRAM (banks 0-7) and FF00-FFFF to
//                    <dump>/p<id>_NAME.{wram,hram}
// After EOF the process dumps a final frame and exits.
//
// KEYS: comma-separated from A,B,SELECT,START,RIGHT,LEFT,UP,DOWN

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <thread>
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
    _putenv((std::string(name) + "=" + value).c_str());
}

static int proc_pid() { return _getpid(); }

static void sleep_us(unsigned us) {
    if (us >= 1000) {
        Sleep(us / 1000);
        return;
    }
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
#include "core/gb/gb.h"
#include "core/gb/gbGlobals.h"
#include "core/gb/gbMemory.h"
#include "core/gba/gbaSound.h" // soundInit()
#include "core/gba/gbaLink.h"
#include "core/gba/internal/linkButtonsInternal.h"
#include "core/gba/linkButtons.h"

#include "link_remote.h"
#include "core/gba/gba.h"

GB& CurrentGB();
GBA& CurrentGBA();


// ---- System-callback stubs --------------------------------------------------

static uint32_t g_joy_mask = 0;
static int g_player = 0; // 0 = parent (IPC link id 0, socket server), 1 = child
static long g_frame = 0;
static const char* g_dump_dir = ".";
// --mode buttons, player 1: the game runs on the server, in a thread of its own
// (linkButtons.h); this process only steps it and reads its memory.
static bool g_buttons_client = false;
// --live: the button press client as the frontends run it, showing the
// frames as they come, instead of stepping the game.
static bool g_live = false;
// --mode buttons, player 0: the server, with player 1's game in a thread.
static bool g_buttons_server = false;
// Set once this side's script is done: a button press server whose player
// then leaves (its own script done too) does not wait for it to come back.
static bool g_script_done = false;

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
    void write(uint16_t*, int) override {}
    void setThrottle(unsigned short) override {}
};
} // namespace
std::unique_ptr<SoundDriver> TestHost::SoundInit() {
    return std::unique_ptr<SoundDriver>(new NullSoundDriver);
}
void TestHost::ScreenMessage(const char* msg) {
    fprintf(stderr, "[P%d f%06ld] screenMessage: %s\n", g_player, g_frame, msg);
    // Players leave once everyone's script is done. One of four who asked for
    // one more frame just then would not get it: the games are paused.
    if (g_buttons_client && g_script_done && !strncmp(msg, "Another player is gone", 22)) {
        fprintf(stderr, "[P%d f%06ld] done, and another player has left\n", g_player, g_frame);
        _exit(0);
    }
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


uint8_t systemColorMap8[0x10000];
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

// One Game Boy frame: 154 lines x 456 cycles.
static constexpr int TICKS_PER_FRAME = 70224;

static void dump_png(const char* path);
static void capture_abort();

// Both processes run this binary; once the second exists a failure must
// not unwind into the other role's cleanup. The screen at the time goes to
// the dump directory, for the post-mortem.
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
    capture_abort();
    _exit(1);
}

// ---- Key names --------------------------------------------------------------

static const struct { const char* name; uint32_t bit; } kKeys[] = {
    { "A", 1u << 0 }, { "B", 1u << 1 }, { "SELECT", 1u << 2 },
    { "START", 1u << 3 }, { "RIGHT", 1u << 4 }, { "LEFT", 1u << 5 },
    { "UP", 1u << 6 }, { "DOWN", 1u << 7 },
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

// ---- PNG dump (2x nearest-neighbor) -----------------------------------------

static constexpr uint32_t kW = 160, kH = 144;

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

// The GB core draws a line into g_pix at a pitch of gbBorderLineSkip + 1
// pixels, one row and one column in (gb_suite_runner's fb_px).
static uint32_t fb_px(int x, int y) {
    const uint32_t* fb = (const uint32_t*)CurrentGB().g_pix;
    return fb[(CurrentGB().gbBorderLineSkip + 1) * (y + CurrentGB().gbBorderRowSkip + 1)
        + CurrentGB().gbBorderColumnSkip + x];
}

static void dump_png(const char* path) {
    if (!CurrentGB().g_pix)
        return;
    const uint32_t W = kW * 2, H = kH * 2;
    std::vector<uint8_t> raw((size_t)H * (1 + W * 3));
    for (uint32_t y = 0; y < H; ++y) {
        uint8_t* out = raw.data() + (size_t)y * (1 + W * 3);
        *out++ = 0; // filter: none
        for (uint32_t x = 0; x < W; ++x) {
            const uint32_t px = fb_px((int)x / 2, (int)y / 2); // 0x..RRGGBB
            *out++ = (uint8_t)(px >> 16);
            *out++ = (uint8_t)(px >> 8);
            *out++ = (uint8_t)px;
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

// ---- RAM access ----------------------------------------------------------------

// An address as the scripts give it: bank << 16 | address (see the top).
static bool parse_addr(const char* s, uint32_t* out, int* used) {
    unsigned long bank = 0, addr = 0;
    int n = 0;
    if (sscanf(s, " %lx:%lx%n", &bank, &addr, &n) == 2) {
        if (addr < 0xd000 || addr > 0xdfff || bank < 1 || bank > 7)
            return false;
    } else if (sscanf(s, " %lx%n", &addr, &n) == 1) {
        bank = 0; // the scan above took the address for one
        if (addr >= 0xd000 && addr <= 0xdfff)
            bank = 1;
        else if (!(addr >= 0xa000 && addr <= 0xbfff) // cartridge RAM, bank 0
            && !(addr >= 0xc000 && addr <= 0xcfff)
            && !(addr >= 0xff80 && addr <= 0xfffe))
            return false;
    } else {
        return false;
    }
    *out = (uint32_t)(bank << 16 | addr);
    if (used)
        *used = n;
    return true;
}

static std::string addr_str(uint32_t a) {
    char buf[16];
    if (a >> 16)
        snprintf(buf, sizeof(buf), "%02x:%04x", (unsigned)(a >> 16),
            (unsigned)(a & 0xffff));
    else
        snprintf(buf, sizeof(buf), "%04x", (unsigned)a);
    return buf;
}

static uint8_t* gb_ram_ptr(uint32_t a, int len) {
    const uint32_t bank = a >> 16, addr = a & 0xffff;
    if (g_buttons_client) {
        // The server's copy of the game, read over the connection. A few
        // buffers, as a caller may hold one pointer while it asks for more.
        static uint8_t buf[8][4096];
        static int next = 0;
        if (len <= 0 || len > (int)sizeof(buf[0]))
            return nullptr;
        if (!(addr >= 0xff80 && addr + len <= 0xffff) && !(addr >= 0xa000 && addr + len <= 0xe000))
            return nullptr;
        uint8_t* b = buf[next];
        next = (next + 1) % 8;
        if (!LinkButtonsClientPeek(a, (uint16_t)len, b))
            die("the button press server did not answer a memory read");
        return b;
    }
    if (addr >= 0xff80 && addr + len <= 0xffff)
        return CurrentGB().gbMemory ? CurrentGB().gbMemory + addr : nullptr;
    if (addr >= 0xa000 && addr + len <= 0xc000) {
        const size_t at = (size_t)bank * 0x2000 + (addr - 0xa000);
        return CurrentGB().gbRam && at + len <= CurrentGB().g_gbCartData.ram_size() ? CurrentGB().gbRam + at : nullptr;
    }
    // WRAM bank 0 is in gbMemory, banks 1-7 in gbWram (gb.cpp's memory
    // map; the libretro core maps them differently, but does not use this).
    if (addr >= 0xc000 && addr + len <= 0xd000)
        return CurrentGB().gbMemory ? CurrentGB().gbMemory + addr : nullptr;
    if (addr >= 0xd000 && addr + len <= 0xe000) {
        if (CurrentGB().gbWram)
            return CurrentGB().gbWram + bank * 0x1000 + (addr - 0xd000);
        return (bank == 1 && CurrentGB().gbMemory) ? CurrentGB().gbMemory + addr : nullptr;
    }
    return nullptr;
}

// "ADDR HH HH ..." from a script line, "??" matching any byte.
struct MemPattern {
    uint32_t addr = 0;
    std::vector<int> want; // -1 = any

    bool parse(const char* s) {
        int adv = 0;
        if (!parse_addr(s, &addr, &adv))
            return false;
        s += adv;
        char tok[8];
        while (want.size() < 64 && sscanf(s, " %7s%n", tok, &adv) == 1) {
            want.push_back(!strcmp(tok, "??") ? -1 : (int)strtol(tok, nullptr, 16));
            s += adv;
        }
        return !want.empty() && gb_ram_ptr(addr, (int)want.size());
    }
    bool matches() const {
        const uint8_t* m = gb_ram_ptr(addr, (int)want.size());
        for (size_t i = 0; m && i < want.size(); ++i)
            if (want[i] >= 0 && m[i] != want[i])
                return false;
        return m != nullptr;
    }
    std::string got() const {
        const uint8_t* m = gb_ram_ptr(addr, (int)want.size());
        std::string s;
        char b[4];
        for (size_t i = 0; m && i < want.size(); ++i) {
            snprintf(b, sizeof(b), i ? " %02x" : "%02x", m[i]);
            s += b;
        }
        return s;
    }
};

// ---- Watchdog ----------------------------------------------------------------

[[noreturn]] static void watchdog_body() {
    char out[512];
    snprintf(out, sizeof(out), "%s/p%d_%06ld_watchdog.png", g_dump_dir,
        g_player, g_frame);
    dump_png(out);
    if (CurrentGB().gbMemory)
        fprintf(stderr, "[P%d f%06ld] WATCHDOG: SB=%02x SC=%02x IF=%02x IE=%02x\n",
            g_player, g_frame, CurrentGB().gbMemory[0xff01], CurrentGB().gbMemory[0xff02],
            CurrentGB().gbMemory[0xff0f], CurrentGB().gbMemory[0xffff]);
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

// --mode rollback: the rollback link (doc/link-rollback.md).
static bool g_rollback = false;
// Frames it ran more to catch up, which the script has not counted yet.
static int64_t g_frames_ahead = 0;

#if !defined(_WIN32)
// A parent that failed must not leave the forked child emulating until its
// watchdog (Windows puts the child in a kill-on-close job instead).
static int g_parent_pid = 0;
#endif

static void pace_frame() {
#if !defined(_WIN32)
    if (g_parent_pid && (g_frame % 60) == 0 && getppid() != g_parent_pid)
        die("parent process vanished");
#endif
    g_fps.Frame();
    if (g_speed > 0) {
        double now = now_seconds();
        if (g_next_frame_at <= 0)
            g_next_frame_at = now;
        if (now < g_next_frame_at) {
            const double ms = (g_next_frame_at - now) * 1e3;
            if (LinkRollbackActive() && ms >= 1)
                LinkRollbackIdle((int)ms); // the link uses the time
            now = now_seconds();
            if (now < g_next_frame_at)
                sleep_us((unsigned)((g_next_frame_at - now) * 1e6));
        }
        g_next_frame_at += 1.0 / (60.0 * g_speed);
        if (g_next_frame_at < now_seconds() - 0.25)
            g_next_frame_at = now_seconds();
    }
}

// What the frontends do while a dropped connection is being resumed: run no
// frames, and drive the resume (IsLinkResuming).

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

// The scripts' frame limits say how long a wait for the game may take, in
// frames both players have run: on one host the two run about in step,
// across hosts not (in button press mode player 1's game is stepped once
// a round trip while player 0's runs at the pace), and the player that ran
// ahead failed a wait for something the other was still on its way to.
// So across hosts each reports its frame count every frame, and a wait
// runs until both have run its limit, or this one ten times it (a peer
// that has stopped running frames). As emerald_link_runner's.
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

// The script waits for the rollback link to go and come back (relink).
static bool g_relinking = false;

static void run_frames(long n) {
    for (long i = 0; i < n; ++i) {
        report_frames();
        keep_with_peer();
        if (g_frames_ahead > 0) {
            --g_frames_ahead;
            ++g_frame;
            continue;
        }
        if (g_buttons_client && g_live) {
            pace_frame();
            LinkButtonsClientFrame(CurrentGB(), true);
            if (!LinkButtonsClientActive())
                die("the button press server is gone");
            ++g_frame;
            continue;
        }
        if (g_buttons_client) {
            pace_frame();
            if (!LinkButtonsClientStep(CurrentGB(), g_joy_mask))
                die("the button press server is gone");
            ++g_frame;
            continue;
        }
        hold_for_resume();
        if (server_left_alone())
            return;
        pace_frame();
        // The rollback link may wait on the other side and run no frame, or
        // run one more: a script's frame is the game's.
        LinkRollbackStats rb;
        const int64_t ran = GetLinkRollbackStats(&rb) ? rb.frames : -1;
        CurrentGB().emuMain(TICKS_PER_FRAME);
        while (ran >= 0 && GetLinkRollbackStats(&rb) && rb.frames == ran)
            CurrentGB().emuMain(TICKS_PER_FRAME);
        if (ran >= 0 && GetLinkRollbackStats(&rb) && rb.frames > ran + 1)
            g_frames_ahead += rb.frames - ran - 1;
        if (g_rollback && !LinkRollbackActive() && !g_script_done && !g_relinking)
            die("the rollback link is over");
        ++g_frame;
        // What the frontends do after every frame of a Game Boy game.
        if (GetOpenLinkMode() != LINK_DISCONNECTED)
            CheckLinkConnection();
    }
}

// ---- Closed-loop navigation ---------------------------------------------------
//
// The overworld commands steer by the player's map and tile in RAM rather
// than by frame counts, which break as soon as an NPC wanders into the path
// or the link's timing shifts the game. In Pokémon Crystal the four bytes
// wMapGroup, wMapNumber, wYCoord, wXCoord are consecutive (01:dcb5 in 1.1),
// and in the Cable Club rooms each game walks its own player, so the same
// bytes serve there.
static uint32_t g_pos_addr = 0x1dcb5;

struct PlayerPos {
    int group, num, x, y;
};

static PlayerPos read_player() {
    PlayerPos p = { -1, -1, -1, -1 };
    const uint8_t* m = gb_ram_ptr(g_pos_addr, 4);
    if (!m)
        return p;
    p.group = m[0];
    p.num = m[1];
    p.y = m[2];
    p.x = m[3];
    return p;
}

// --flee-battles BB:AAAA: the byte that is nonzero while a battle is on
// (wBattleMode, 01:d22d in Crystal 1.1). A walk that runs into a wild
// Pokémon then picks RUN until the battle is over, and walks on. For
// playing a new game to make a fixture: the tests walk no tall grass.
static uint32_t g_battle_addr = 0;

static bool in_battle() {
    const uint8_t* m = g_battle_addr ? gb_ram_ptr(g_battle_addr, 1) : nullptr;
    return m && *m != 0;
}

static void flee_battle() {
    fprintf(stderr, "[P%d f%06ld] a battle: running away\n", g_player, g_frame);
    for (long i = 0; in_battle(); ++i) {
        if (i >= 6000)
            die("flee: still in a battle after %ld frames", i);
        // Text needs A; the battle menu's RUN is bottom right.
        const long t = i % 48;
        g_joy_mask = t < 4 ? (1u << 7) : t < 12 ? 0 : t < 16 ? (1u << 4)
            : t < 24 ? 0 : t < 28 ? 1u : 0;
        run_frames(1);
    }
    g_joy_mask = 0;
    run_frames(60);
}

// Walk n tiles in one direction. The key stays held until the coordinate
// has advanced n tiles; releasing it then stops on that tile. If nothing
// moves for a while (an NPC in the way), the key is released so the
// obstacle can move on, and the walk resumes; a walk that still cannot
// finish fails the run.
static void walk(const char* dir, long n) {
    uint32_t key = parse_keys(dir);
    int dx = 0, dy = 0;
    if (key == (1u << 4)) dx = 1;       // RIGHT
    else if (key == (1u << 5)) dx = -1; // LEFT
    else if (key == (1u << 6)) dy = -1; // UP
    else if (key == (1u << 7)) dy = 1;  // DOWN
    else
        die("walk: direction must be one of UP, DOWN, LEFT, RIGHT");

    PlayerPos start = read_player();
    long done = 0, stalled = 0, retries = 0;
    PlayerPos last = start;
    g_joy_mask = key;
    while (done < n) {
        if (g_rollback) {
            // A step at a time, the key up well before its end: the link may
            // run a frame more than the script sees, with the key down.
            g_joy_mask = key;
            run_frames(4);
            g_joy_mask = 0;
            run_frames(19);
        }
        run_frames(1);
        if (in_battle()) {
            flee_battle();
            g_joy_mask = key;
            stalled = 0;
        }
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

// The rollback link's waits go by the history both sides confirm: what the
// newest frames show can be a guess (emerald_link_runner's wait_final()).
// Each frame, as it was last run, from the link's frame hook: whether the
// awaited thing is so.
static std::function<bool()> g_watch;
static std::map<int64_t, bool> g_watch_seen;

// --agree: those bytes, in each frame as it was last run.
static uint32_t g_agree_addr = 0;
static int g_agree_len = 0;
static std::vector<uint8_t> g_agree;

static void watch_frame(int64_t frame) {
    if (g_agree_len) {
        const uint8_t* m = gb_ram_ptr(g_agree_addr, g_agree_len);
        g_agree.resize(std::max(g_agree.size(), (size_t)(frame + 1) * g_agree_len));
        memcpy(&g_agree[(size_t)frame * g_agree_len], m, (size_t)g_agree_len);
    }
    if (g_watch)
        g_watch_seen[frame] = g_watch();
}

static std::string agree_path(int player) {
    return std::string(g_dump_dir) + "/p" + std::to_string(player) + ".agree";
}

static void agree_write() {
    LinkRollbackStats rb;
    if (!g_agree_len || !GetLinkRollbackStats(&rb))
        return;
    g_agree.resize(std::min(g_agree.size(), (size_t)rb.final_frames * g_agree_len));
    FILE* f = fopen(agree_path(g_player).c_str(), "wb");
    if (!f || fwrite(g_agree.data(), 1, g_agree.size(), f) != g_agree.size() || fclose(f) != 0)
        die("cannot write %s", agree_path(g_player).c_str());
}

// Once all the players are done.
static void agree_check(int players) {
    if (!g_agree_len)
        return;
    const size_t len = (size_t)g_agree_len;
    std::vector<std::vector<uint8_t>> of((size_t)players);
    size_t frames = SIZE_MAX;
    for (int p = 0; p < players; p++) {
        FILE* f = fopen(agree_path(p).c_str(), "rb");
        if (!f)
            die("cannot read %s", agree_path(p).c_str());
        uint8_t buf[4096];
        for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0;)
            of[(size_t)p].insert(of[(size_t)p].end(), buf, buf + n);
        fclose(f);
        frames = std::min(frames, of[(size_t)p].size() / len);
    }
    long changes = 0;
    const std::vector<uint8_t>& one = of[0];
    for (size_t i = len; i + len < frames * len; i++) {
        changes += one[i] != one[i - len];
        for (int p = 1; p < players; p++) {
            const uint8_t v = of[(size_t)p][i];
            // (The adapter's pings have the player's number in the low digit.)
            auto same = [v, p](uint8_t w) {
                return v == w || ((w & 0x0f) == 1 && v == (w & 0xf0) + p + 1);
            };
            if (!same(one[i]) && !same(one[i - len]) && !same(one[i + len]))
                die("the games do not agree: frame %zu, byte %zu: %02x, and player %d's %02x",
                    i / len, i % len, one[i], p + 1, v);
        }
    }
    fprintf(stderr, "[P0] the games agree: %zu frames, %ld changes\n", frames, changes);
    if (changes < 100)
        die("hardly anything was sent");
}

// Until a frame run from now on is so and is final; tapping keys (5 frames
// down, every period) meanwhile, each only once the last is final too.
static bool wait_final(const std::function<bool()>& so, uint32_t keys, long period, long maxf, long* frames) {
    LinkRollbackStats rb;
    GetLinkRollbackStats(&rb);
    int64_t next = rb.frames, tapped = -1;
    g_watch = so;
    g_watch_seen.clear();
    SetLinkRollbackFrameHook(watch_frame);
    // The frames before it are final when the present is, if it is so now.
    bool found = false;
    long i = 0, tap = 0;
    for (WaitBudget budget(maxf); budget.left(); ++i) {
        GetLinkRollbackStats(&rb);
        for (; next < rb.final_frames && !found; ++next) {
            auto it = g_watch_seen.find(next);
            found = it != g_watch_seen.end() && it->second;
        }
        if (found)
            break;
        if (keys && tap > 0 && ++tap > 5) {
            g_joy_mask = 0;
            tapped = rb.frames;
            tap = 0;
        } else if (keys && !tap && !so()
                   && (tapped < 0 || (rb.final_frames > tapped + 8 && rb.frames >= tapped + period - 5))) {
            g_joy_mask = keys;
            tap = 1;
        }
        run_frames(1);
    }
    g_watch = nullptr;
    g_joy_mask = 0;
    if (frames)
        *frames = i;
    return found;
}

// Until what the game shows now is final, or was corrected: before a script
// looks at it.
static void settle() {
    if (!g_rollback)
        return;
    LinkRollbackStats rb;
    GetLinkRollbackStats(&rb);
    const int64_t now = rb.frames;
    for (int i = 0; i < 3000 && GetLinkRollbackStats(&rb) && rb.final_frames < now; ++i)
        run_frames(1);
}

static void waitmap(int group, int num, long max_frames) {
    if (g_rollback)
        wait_final([group, num] { const PlayerPos p = read_player(); return p.group == group && p.num == num; },
            0, 60, std::max(max_frames, 600L), nullptr);
    for (WaitBudget budget(max_frames); budget.left();) {
        PlayerPos p = read_player();
        if (p.group == group && p.num == num) {
            run_frames(30); // the fade-in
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

static void mashmap(const char* button, int group, int num, long max_frames) {
    const uint32_t key = parse_keys(button);
    if (g_rollback) {
        if (wait_final([group, num] { const PlayerPos p = read_player(); return p.group == group && p.num == num; },
                key, 60, max_frames, nullptr))
            max_frames = 1;
    }
    WaitBudget budget(max_frames);
    for (long i = 0; budget.left(); ++i) {
        PlayerPos p = read_player();
        if (p.group == group && p.num == num) {
            g_joy_mask = 0;
            waitmap(group, num, 1);
            return;
        }
        g_joy_mask = (i % 60) < 5 ? key : 0;
        run_frames(1);
    }
    g_joy_mask = 0;
    PlayerPos p = read_player();
    die("mashmap %s %d %d: still on map (%d,%d) at (%d,%d) after %ld frames",
        button, group, num, p.group, p.num, p.x, p.y, max_frames);
}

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
// A pipe pair between the two processes carrying 5-byte messages: 'S' for a
// rendezvous and 'P' with a 32-bit value for a replay's progress through its
// recording. Messages are taken in as they come, without blocking.
class Barrier {
  public:
#if defined(_WIN32)
    Barrier() {
        SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
        if (!CreatePipe(&p2c_[0], &p2c_[1], &sa, 0)
            || !CreatePipe(&c2p_[0], &c2p_[1], &sa, 0))
            die("CreatePipe: %lu", GetLastError());
        SetHandleInformation(p2c_[1], HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(c2p_[0], HANDLE_FLAG_INHERIT, 0);
    }

    Barrier(HANDLE read_end, HANDLE write_end) : child_(true) {
        p2c_[0] = read_end;
        c2p_[1] = write_end;
    }

    std::string child_ends() const {
        char buf[64];
        snprintf(buf, sizeof(buf), "%llu %llu",
            (unsigned long long)(uintptr_t)p2c_[0],
            (unsigned long long)(uintptr_t)c2p_[1]);
        return buf;
    }

    void child_started() {
        CloseHandle(p2c_[0]);
        CloseHandle(c2p_[1]);
        p2c_[0] = c2p_[1] = NULL;
    }
#else
    Barrier() {
        if (pipe(p2c_) != 0 || pipe(c2p_) != 0) {
            perror("pipe");
            _exit(1);
        }
    }

    void set_child(bool is_child) {
        child_ = is_child;
        int& a = child_ ? p2c_[1] : p2c_[0];
        int& b = child_ ? c2p_[0] : c2p_[1];
        close(a);
        close(b);
        a = b = -1;
    }
#endif

    void send(char type, uint32_t value) {
        const uint8_t m[5] = { (uint8_t)type, (uint8_t)value,
            (uint8_t)(value >> 8), (uint8_t)(value >> 16),
            (uint8_t)(value >> 24) };
        if (!write_all(m, sizeof(m)))
            die("barrier peer vanished");
    }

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
            else
                die("barrier: bad message 0x%02x", in_[i]);
        }
        in_.erase(in_.begin(), in_.begin() + i);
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

    // With more than two players, the parent's barriers to the others: a
    // rendezvous with this one is then one of all of them.
    void add(Barrier* other) { others_.push_back(other); }

#if !defined(_WIN32)
    // In a child: another child's.
    void close_all() {
        for (int fd : { p2c_[0], p2c_[1], c2p_[0], c2p_[1] })
            if (fd >= 0)
                close(fd);
    }
#endif

    // Rendezvous. The Game Boy link moves only when a game clocks a byte,
    // and nothing here does, so a waiting process needs no pumping.
    void sync() {
        if (!others_.empty()) {
            sync_running([] { sleep_us(1000); });
            return;
        }
        send('S', 0);
        while (!take_sync())
            wait_readable();
    }

    // A rendezvous that keeps running run_frame until the peer arrives: at
    // the end of a script, where the peer's game may still be clocking
    // bytes this side's game has to answer.
    void sync_running(void (*run_frame)()) {
        if (!others_.empty()) {
            // All of them have come before any goes on.
            while (!take_sync())
                run_frame();
            for (Barrier* other : others_)
                while (!other->take_sync())
                    run_frame();
            send('S', 0);
            for (Barrier* other : others_)
                other->send('S', 0);
            return;
        }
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
    std::vector<Barrier*> others_;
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
// the peer runs, as emerald_link_runner does (see its keep_with_peer()).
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
    const char* rom = nullptr;
    int players = 2;
    const char* sav[4] = { nullptr, nullptr, "none", "none" };
    const char* script[4] = { nullptr, nullptr, nullptr, nullptr };
    const char* dump = ".";
    int timeout_ms = 1000;
    unsigned watchdog_s = 900;
    bool no_link = false;
    const char* capture = nullptr;
    const char* replay = nullptr;
    NetProfile net; // socket mode: the path (--latency-ms, --net)
    long session_bytes = 0;
};

// What the link said as it was made.
static char g_connected[256];

static void pump_connect(const char* what) {
    char (&msg)[256] = g_connected;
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
        if (!strncmp(msg, "Waiting for the other player", 28) || !strncmp(msg, "Waiting for players", 19))
            return;
        if (now_seconds() > deadline)
            die("server connect timed out (%s)", msg);
        sleep_us(20 * 1000);
    }
}

// ---- Link capture and replay ---------------------------------------------------
//
// --capture PREFIX records what went through each player's link to
// PREFIX_p<id>.linktrace.gz: every byte the game clocked out itself
// (internal clock: gbStartLink, the game's write of SC bit 7 with bit 0
// set) and every byte the peer clocked in (external clock: gbLinkUpdate),
// with the byte sent and the byte received, plus the points where the two
// scripts meet (waitpeer, and the end). That is the link's whole job on a
// Game Boy: no register writes are recorded because the link sees none --
// the core hands it the byte to send and takes the byte it returns.
//
// Trace lines, one event each, <d> being frames since the previous event:
//   X <d> <sent> <got> <answered>   this side clocked a byte (answered 0:
//                                   nobody did on the other side, and the
//                                   link timed out and made up 0xff)
//   R <d> <sent> <got>              the peer clocked one
//   B <d>                           waitpeer
//   E <d>                           the end of the session
// Values are hex; '#' lines are comments.
//
// --replay PREFIX plays two such recordings back over the requested
// transport with no ROM and no CPU (see replay_session).

static gzFile g_capture = nullptr;
static long g_capture_anchor = 0;

static void capture_observe(const LinkObservation& e) {
    const long d = g_frame - g_capture_anchor;
    g_capture_anchor = g_frame;
    if (e.kind == LINK_OBSERVED_GB_EXCHANGE)
        gzprintf(g_capture, "X %ld %x %x %d\n", d, e.value, e.multi[0],
            e.addr ? 1 : 0);
    else if (e.kind == LINK_OBSERVED_GB_RECEIVE)
        gzprintf(g_capture, "R %ld %x %x\n", d, e.value, e.multi[0]);
}

static void capture_start(const char* prefix) {
    char path[1024];
    snprintf(path, sizeof(path), "%s_p%d.linktrace.gz", prefix, g_player);
    g_capture = gzopen(path, "wb9");
    if (!g_capture)
        die("cannot write %s", path);
    gzprintf(g_capture,
        "# vbam gb link trace v1, player %d: X <d> <sent> <got> <answered>, "
        "R <d> <sent> <got>, B <d>, E <d>\n", g_player);
    g_capture_anchor = g_frame;
    SetLinkObserver(capture_observe);
    fprintf(stderr, "[P%d] capturing the link session to %s\n", g_player, path);
}

static void capture_meet(char kind) {
    if (!g_capture)
        return;
    gzprintf(g_capture, "%c %ld\n", kind, g_frame - g_capture_anchor);
    g_capture_anchor = g_frame;
}

// A failed run's capture, for the post-mortem: what it has so far.
static void capture_abort() {
    if (g_capture) {
        gzclose(g_capture);
        g_capture = nullptr;
    }
}

static void capture_finish() {
    if (!g_capture)
        return;
    SetLinkObserver(nullptr);
    gzclose(g_capture);
    g_capture = nullptr;
}

struct TraceEvent {
    char kind = 0; // X, R, B, E
    long d = 0;
    uint8_t sent = 0, got = 0;
    bool answered = true;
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
        unsigned v[3] = { 0, 0, 1 };
        bool ok = false;
        switch (e.kind) {
        case 'X':
            ok = sscanf(line + 1, "%ld %x %x %u", &e.d, &v[0], &v[1], &v[2]) == 4;
            break;
        case 'R':
            ok = sscanf(line + 1, "%ld %x %x", &e.d, &v[0], &v[1]) == 3;
            break;
        case 'B':
        case 'E':
            ok = sscanf(line + 1, "%ld", &e.d) == 1;
            break;
        }
        if (!ok)
            die("%s:%ld: bad trace line", path, n);
        e.sent = (uint8_t)v[0];
        e.got = (uint8_t)v[1];
        e.answered = v[2] != 0;
        events.push_back(e);
    }
    gzclose(f);
    if (events.empty() || events.back().kind != 'E')
        die("%s: no end of session (E) line", path);
    return events;
}

static bool g_trace = false;

static void link_bringup(const Args& a, Barrier& b);

// Replay: each process plays its own recording back through the real link
// functions, with no ROM and no CPU -- an X is gbStartLink(sent), as the
// game's SC write makes it, and an R is gbLinkUpdate(sent) polled until
// the peer's byte arrives, as gb.cpp's serial tick does for a transfer
// armed with the external clock. The link's own blocking pairs them up:
// the k-th byte one side clocks is the k-th the other takes (or, when both
// clocked at once, its k-th clocked byte too). What came back has to be
// what the game got in the recording, on both sides, so a byte the link
// drops, duplicates or reorders fails the replay; the frame gaps (d) are
// not replayed, the link has no notion of them. --session-bytes N stops
// both sides after their first N bytes (the latency runs, where every
// byte is a round trip through the proxy).
static void replay_session(const Args& a, Barrier& b) {
    std::vector<TraceEvent> events = load_trace(a.replay, g_player);
    link_bringup(a, b);
    gbInitLink();
    fprintf(stderr, "[P%d] replaying %zu events from %s_p%d.linktrace.gz\n",
        g_player, events.size(), a.replay, g_player);

    long bytes = 0;
    for (const TraceEvent& e : events) {
        if (e.kind == 'B') {
            b.sync();
            continue;
        }
        if (e.kind == 'E')
            break;
        if (a.session_bytes > 0 && bytes >= a.session_bytes)
            break;
        g_frame = e.line; // for the log lines: the recording's line
        if (e.kind == 'X') {
            const uint8_t got = gbStartLink(e.sent);
            if (got != e.got)
                die("byte %ld (line %ld): sent %02x, got %02x, the recording "
                    "got %02x%s", bytes, e.line, e.sent, got, e.got,
                    e.answered ? "" : " (unanswered)");
        } else {
            const auto start = std::chrono::steady_clock::now();
            uint16_t r = 0;
            for (long spins = 0;; ++spins) {
                r = gbLinkUpdate(e.sent, 1);
                if (r & 1)
                    break;
                if (std::chrono::steady_clock::now() - start
                    > std::chrono::seconds(60))
                    die("byte %ld (line %ld): no byte from the peer in 60 s",
                        bytes, e.line);
                if (spins > 1000)
                    std::this_thread::sleep_for(std::chrono::microseconds(200));
                else
                    std::this_thread::yield();
            }
            if ((uint8_t)(r >> 8) != e.got)
                die("byte %ld (line %ld): received %02x, the recording "
                    "received %02x", bytes, e.line, (unsigned)(r >> 8), e.got);
        }
        ++bytes;
        if (g_trace)
            fprintf(stderr, "[P%d] %c %02x %02x\n", g_player, e.kind, e.sent,
                e.got);
    }
    b.sync();
    fprintf(stderr, "[P%d] replayed %ld bytes\n", g_player, bytes);
    CloseLink();
}

static void run_script_file(const Args& a, Barrier& b, const std::string& path,
    int depth) {
    FILE* f = fopen(path.c_str(), "r");
    if (!f)
        die("cannot open script %s", path.c_str());
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char* p = line;
        while (*p == ' ' || *p == '\t')
            p++;
        if (*p == '#' || *p == '\n' || *p == '\r' || *p == '\0')
            continue;
        char cmd[64], arg1[256];
        long n = 0;
        if (sscanf(p, "%63s", cmd) != 1)
            continue;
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
        } else if (g_buttons_client && (!strcmp(cmd, "memdump") || !strcmp(cmd, "poke")
                       || !strcmp(cmd, "statesave")
                       || !strcmp(cmd, "stateload"))) {
            die("%s is not available to a button press client", cmd);
        } else if (!strcmp(cmd, "memdump")) {
            // WRAM as banks 0-7 of 4K each (bank 0 is C000-CFFF), then
            // FF00-FFFF.
            if (sscanf(p, "%*s %255s", arg1) == 1 && CurrentGB().gbMemory) {
                char out[512];
                snprintf(out, sizeof(out), "%s/p%d_%s.wram", a.dump, g_player,
                    arg1);
                FILE* out_f = fopen(out, "wb");
                if (out_f) {
                    fwrite(CurrentGB().gbMemory + 0xc000, 1, 0x1000, out_f);
                    if (CurrentGB().gbWram)
                        fwrite(CurrentGB().gbWram + 0x1000, 1, 0x7000, out_f);
                    else
                        fwrite(CurrentGB().gbMemory + 0xd000, 1, 0x1000, out_f);
                    fclose(out_f);
                }
                snprintf(out, sizeof(out), "%s/p%d_%s.hram", a.dump, g_player,
                    arg1);
                out_f = fopen(out, "wb");
                if (out_f) {
                    fwrite(CurrentGB().gbMemory + 0xff00, 1, 0x100, out_f);
                    fclose(out_f);
                }
            }
        } else if (!strcmp(cmd, "poke")) {
            MemPattern pat;
            if (!pat.parse(p + strlen("poke")))
                die("usage: poke ADDR HH [HH...]");
            uint8_t* m = gb_ram_ptr(pat.addr, (int)pat.want.size());
            for (size_t i = 0; i < pat.want.size(); ++i)
                if (pat.want[i] >= 0)
                    m[i] = (uint8_t)pat.want[i];
        } else if (!strcmp(cmd, "waitmem") || !strcmp(cmd, "mashmem")) {
            const bool mash = cmd[0] == 'm';
            long maxf = 0;
            int used = 0;
            if (mash ? sscanf(p, "%*s %255s %ld%n", arg1, &maxf, &used) < 2
                     : sscanf(p, "%*s %ld%n", &maxf, &used) < 1)
                die("usage: %s", mash ? "mashmem KEYS MAXFRAMES ADDR HH [HH...]"
                                      : "waitmem MAXFRAMES ADDR HH [HH...]");
            MemPattern pat;
            if (!pat.parse(p + used))
                die("%s: bad address or byte list", cmd);
            const uint32_t key = mash ? parse_keys(arg1) : 0;
            long i = 0;
            if (g_rollback && wait_final([&pat] { return pat.matches(); }, key, 30, maxf, &i))
                maxf = 0;
            for (WaitBudget budget(maxf); budget.left() && !pat.matches(); ++i) {
                if (mash)
                    g_joy_mask = (i % 30) < 5 ? key : 0;
                run_frames(1);
            }
            g_joy_mask = 0;
            if (!pat.matches())
                die("%s %s: got %s after %ld frames", cmd, addr_str(pat.addr).c_str(),
                    pat.got().c_str(), maxf);
            fprintf(stderr, "[P%d f%06ld] %s %s: %s after %ld frames\n",
                g_player, g_frame, cmd, addr_str(pat.addr).c_str(), pat.got().c_str(), i);
        } else if (!strcmp(cmd, "expect")) {
            char name[64];
            int used = 0;
            if (sscanf(p, "%*s %63s%n", name, &used) < 1)
                die("usage: expect NAME ADDR HH [HH...]");
            MemPattern pat;
            if (!pat.parse(p + used))
                die("expect %s: bad address or byte list", name);
            settle();
            if (!pat.matches()) {
                char out[512];
                snprintf(out, sizeof(out), "%s/p%d_%06ld_expect_%s.png", a.dump,
                    g_player, g_frame, name);
                dump_png(out);
                die("expect %s failed at %s: got %s", name,
                    addr_str(pat.addr).c_str(),
                    pat.got().c_str());
            }
            fprintf(stderr, "[P%d f%06ld] expect %s ok: %s\n", g_player, g_frame,
                name, pat.got().c_str());
        } else if (!strcmp(cmd, "expectsave")) {
            // expectsave NAME OFFSET HH HH ... -- as expect, on the battery
            // save in this process: for a button press client, its own, as
            // it sent it or as the server sent it back.
            char name[64];
            int used = 0;
            unsigned long at = 0;
            if (sscanf(p, "%*s %63s %lx%n", name, &at, &used) != 2)
                die("usage: expectsave NAME OFFSET HH [HH...]");
            const std::vector<uint8_t> battery = link_buttons::GetBattery(&CurrentGB(), nullptr);
            unsigned want = 0;
            int more = 0;
            for (const char* q = p + used; sscanf(q, "%x%n", &want, &more) == 1; q += more, ++at) {
                if (at >= battery.size() || battery[at] != want)
                    die("expectsave %s failed at %lx of %zu: got %02x, want %02x", name, at,
                        battery.size(), at < battery.size() ? battery[at] : 0, want);
            }
            fprintf(stderr, "[P%d f%06ld] expectsave %s ok\n", g_player, g_frame, name);
        } else if (!strcmp(cmd, "where")) {
            settle();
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
        } else if (!strcmp(cmd, "expectpicture")) {
            // The screen shows something, not one colour all over: in
            // button press mode, the server's frames arrive and are drawn.
            bool varied = false;
            for (int y = 0; CurrentGB().g_pix && y < (int)kH && !varied; ++y)
                for (int x = 0; x < (int)kW && !varied; ++x)
                    varied = ((fb_px(x, y) ^ fb_px(0, 0)) & 0xffffff) != 0;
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
        } else if (!strcmp(cmd, "relink")) {
            long most = 1800;
            sscanf(p, "%*s %ld", &most);
            long left = most;
            g_relinking = true;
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
            g_relinking = false;
            fprintf(stderr, "[P%d f%06ld] relink: linked again after %ld frames\n", g_player, g_frame,
                g_frame - lost);
        } else if (!strcmp(cmd, "dropconn")) {
            if (!g_buttons_client)
                die("dropconn: only the button press client has a connection to drop");
            const uint64_t session = LinkButtonsClientSession();
            const double t0 = now_seconds();
            LinkButtonsClientDropConnection();
            (void)LinkButtonsClientStep(CurrentGB(), g_joy_mask); // finds it gone
            if (!buttons_reconnect(60.0))
                die("dropconn: the client did not reconnect");
            if (session == 0 || LinkButtonsClientSession() != session)
                die("dropconn: a new session %016llx, was %016llx",
                    (unsigned long long)LinkButtonsClientSession(), (unsigned long long)session);
            fprintf(stderr, "[P%d f%06ld] dropconn: back in the session after %.0f ms\n", g_player,
                g_frame, (now_seconds() - t0) * 1000);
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
                snprintf(out, sizeof(out), "%s/p%d_%s.sav", a.dump, g_player,
                    arg1);
                if (CurrentGB().emuWriteBattery(out))
                    fprintf(stderr, "[P%d f%06ld] battery written to %s\n",
                        g_player, g_frame, out);
                else
                    die("battery write failed: %s", out);
            }
        } else if (!strcmp(cmd, "statesave")) {
            if (sscanf(p, "%*s %255s", arg1) == 1) {
                char out[512];
                snprintf(out, sizeof(out), "%s/p%d_%s.sgm", a.dump, g_player,
                    arg1);
                if (!CurrentGB().emuWriteState(out))
                    die("state write failed: %s", out);
                fprintf(stderr, "[P%d f%06ld] state written to %s\n", g_player,
                    g_frame, out);
            }
        } else if (!strcmp(cmd, "stateload")) {
            if (sscanf(p, "%*s %255s", arg1) == 1 && !CurrentGB().emuReadState(arg1))
                die("state load failed: %s", arg1);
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
        } else if (!strcmp(cmd, "msg")) {
            char* nl = strpbrk(p, "\r\n");
            if (nl)
                *nl = 0;
            char* text = p + strlen("msg");
            while (*text == ' ' || *text == '\t')
                text++;
            fprintf(stderr, "[P%d f%06ld] script: %s\n", g_player, g_frame,
                text);
        } else if (!strcmp(cmd, "waitpeer")) {
            capture_meet('B');
            g_fps.ExcludeBegin();
            // The rollback link holds the peer's game a window past this
            // one's: parked here, it would never let it get to the barrier.
            // So does a Four Player Adapter's.
            if (g_rollback || a.players > 2)
                b.sync_running([] { run_frames(1); });
            else
                b.sync();
            g_fps.ExcludeEnd();
            if (g_capture)
                g_capture_anchor = g_frame;
        } else if (!strcmp(cmd, "include") || !strcmp(cmd, "includeif")) {
            int used = 0;
            if (sscanf(p, "%*s %255s%n", arg1, &used) != 1)
                die("usage: include FILE / includeif FILE ADDR HH...");
            if (cmd[7] == 'i') {
                MemPattern pat;
                if (!pat.parse(p + used))
                    die("includeif %s: bad address or byte list", arg1);
                settle();
                fprintf(stderr, "[P%d f%06ld] includeif %s: %s\n", g_player,
                    g_frame, arg1, pat.matches() ? "yes" : "no");
                if (!pat.matches())
                    continue;
            }
            if (depth >= 8)
                die("include %s: nested too deeply", arg1);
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
    fclose(f);
}

static void run_session(const Args& a, Barrier& b) {
    if (a.replay) {
        replay_session(a, b);
        return;
    }

    // ---- Core bring-up ----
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

    systemColorDepth = 32;
    systemRedShift = 19;
    systemGreenShift = 11;
    systemBlueShift = 3;
    for (uint32_t i = 0; i < 0x10000; ++i) {
        const uint32_t r = i & 0x1F, g = (i >> 5) & 0x1F, bl = (i >> 10) & 0x1F;
        systemColorMap32[i] = 0xFF000000u | (r << 19) | (g << 11) | (bl << 3);
    }

    // The DMG's greyscale, white to black, for a game that is not a Color
    // one (a Color game ignores it).
    systemGbPalette[0] = 0x7fff;
    systemGbPalette[1] = 0x56b5;
    systemGbPalette[2] = 0x294a;
    systemGbPalette[3] = 0x0000;
    for (int i = 4; i < 24; ++i)
        systemGbPalette[i] = systemGbPalette[i & 3];
    gbEmulatorType = 0; // automatic: a Game Boy Color for a CGB cartridge
    coreOptions.useBios = false;
    coreOptions.skipBios = true;
    if (!CurrentGB().gbLoadRomData(rom_buf.data(), (size_t)rom_bytes))
        die("gbLoadRomData failed");
    soundInit();
    CurrentGB().gbReset();
    const char* sav = a.sav[g_player];
    if (strcmp(sav, "none") != 0) {
        if (!CurrentGB().emuReadBattery(sav))
            die("battery load failed: %s", sav);
        // The cartridge clock (MBC3) runs on from the time the save was
        // written, by wall time: over years it would overflow its day
        // counter and the game would ask to set the clock. Start it from
        // now instead, at the time the save holds.
        time(&CurrentGB().gbDataMBC3.mapperLastTime);
        fprintf(stderr, "[P%d] loaded ROM + battery %s\n", g_player, sav);
    } else {
        fprintf(stderr, "[P%d] loaded ROM, no battery\n", g_player);
    }
    emulating = 1;

    link_bringup(a, b);
    // gbReset ran before the link existed: tell the link the game is
    // starting (gb.cpp's gbReset does this when the link is up first).
    // And clock the game's bytes through the link, as the frontends do
    // (gbStartLink for SC writes with the internal clock; gb.cpp calls
    // gbLinkUpdate itself for the external clock).
    if (!a.no_link) {
        gbInitLink();
        CurrentGB().gbSerialFunction = gbStartLink;
    }

    if (a.capture)
        capture_start(a.capture);

    // Across hosts the waits count both players' frames (WaitBudget).
    if (RemotePeer::Get().active())
        g_frames_barrier = &b;
    run_script_file(a, b, a.script[g_player], 0);
    g_frames_barrier = nullptr;
    LinkRollbackStats rb;
    if (GetLinkRollbackStats(&rb))
        fprintf(stderr,
            "[P%d] rollback: %lld frames, went back %lld times (%lld frames run again, "
            "at most %lld at once), %lld waits (%lld ms), %lld frames run to catch up, "
            "%lld transfers, %lld guessed wrong, round trip %.0f ms, window %d\n",
            g_player, (long long)rb.frames, (long long)rb.rollbacks,
            (long long)rb.frames_replayed, (long long)rb.max_depth, (long long)rb.waits,
            (long long)rb.wait_ms, (long long)rb.catch_ups, (long long)rb.transfers,
            (long long)rb.wrong_guesses, rb.rtt_ms, rb.window);
    if (!g_fps.Report(g_player))
        die("the game fell short of %.0f frames a second, or of %.0f on average", g_fps.Minimum(),
            g_fps.MinimumAverage());
    fprintf(stderr, "[P%d f%06ld] script finished\n", g_player, g_frame);

    char out[512];
    snprintf(out, sizeof(out), "%s/p%d_%06ld_final.png", a.dump, g_player,
        g_frame);
    dump_png(out);

    // Keep the game running until the peer's script is also done: its game
    // may still be clocking bytes this one has to answer.
    settle();
    agree_write(); // before the link closes
    g_script_done = true;
    b.sync_running([] { run_frames(1); });
    capture_meet('E');
    capture_finish();

    // Button press mode: the server keeps player 1's game running until
    // player 1 has gone; its last frames may still be on their way. (The
    // link stays up for player 1 to come back, until it is closed.)
    if (g_buttons_server) {
        const double until = now_seconds() + 30.0;
        while (LinkButtonsServerPlayerConnected() && now_seconds() < until)
            run_frames(1);
    }

    if (!a.no_link)
        CloseLink();
}

static LatencyProxy g_latency_proxy;

static uint16_t latency_proxy_port() {
    return RemoteProxyPort((uint16_t)(IP_LINK_PORT - 10000));
}

static void link_bringup(const Args& a, Barrier& b) {
    // Rollback mode: the socket link's, on the server's word.
    const bool rollback = !strcmp(a.mode, "rollback");
    const bool socket_mode = !strcmp(a.mode, "socket") || rollback;
    SetLinkTimeout(a.timeout_ms);
    if (a.no_link) {
        // Both players on their own: making fixtures.
    } else if (!strcmp(a.mode, "buttons")) {
        // Button press mode: player 0 is the server, and runs player 1's
        // game too, in a thread; player 1 steps that game and reads it.
        if (g_player == 0) {
            LinkButtonsHostConfig host;
            host.rom = a.rom;
            SetLinkButtonsHost(&host);
            g_buttons_server = true;
            EnableLinkServer(true, a.players - 1);
            ConnectionState st = InitLink(LINK_GAMEBOY_SOCKET, &CurrentGB(), nullptr);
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
            ConnectionState st = InitLink(LINK_GAMEBOY_SOCKET, &CurrentGB(), nullptr);
            if (st != LINK_NEEDS_UPDATE)
                die("client InitLink returned %d", (int)st);
            pump_connect("client");
            if (!LinkButtonsClientActive())
                die("the server did not link in button press mode");
            g_buttons_client = true;
        }
    } else if (socket_mode) {
        if (g_player == 0) {
            EnableLinkServer(true, a.players - 1);
            SetLinkRollback(rollback);
            ConnectionState st = InitLink(LINK_GAMEBOY_SOCKET, &CurrentGB(), nullptr);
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
            b.sync();
            EnableLinkServer(false, 0);
            SetLinkServerHost(RemoteServerHost());
            if (a.net.active())
                IP_LINK_PORT = latency_proxy_port();
            ConnectionState st = InitLink(LINK_GAMEBOY_SOCKET, &CurrentGB(), nullptr);
            if (st != LINK_NEEDS_UPDATE)
                die("client InitLink returned %d", (int)st);
            pump_connect("client");
        }
    } else {
        if (g_player == 0) {
            ConnectionState st = InitLink(LINK_GAMEBOY_IPC, &CurrentGB(), nullptr);
            if (st != LINK_OK)
                die("InitLink returned %d", (int)st);
            b.sync();
        } else {
            b.sync();
            ConnectionState st = InitLink(LINK_GAMEBOY_IPC, &CurrentGB(), nullptr);
            if (st != LINK_OK)
                die("InitLink returned %d", (int)st);
        }
    }
    if (g_player && a.players > 2) {
        // They connect in any order.
        const char* const at = strstr(g_connected, "as player ");
        g_player = at ? atoi(at + 10) - 1 : GetLinkPlayerId();
        if (g_player < 1 || g_player >= a.players)
            die("a bad player number: %d (%s)", g_player, g_connected);
    }
    if (rollback && !LinkRollbackActive())
        die("the link is not in rollback mode");
    if (g_agree_len)
        SetLinkRollbackFrameHook(watch_frame);
    g_rollback = rollback;
    if (!a.no_link)
        fprintf(stderr, "[P%d] link up (player id %d, mode %s)\n", g_player,
            GetLinkPlayerId(), a.mode);
    b.sync();
}

#if defined(_WIN32)
static HANDLE spawn_child(int argc, char** argv, Barrier& b, int player) {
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
    cmd += " --child " + std::to_string(player) + " --pipes " + b.child_ends();
    STARTUPINFOA si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    if (!CreateProcessA(NULL, &cmd[0], NULL, NULL, TRUE, CREATE_SUSPENDED,
            NULL, NULL, &si, &pi))
        die("CreateProcess failed: %lu", GetLastError());
    // The child dies with us: its job's only handle is ours.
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
    // Loopback only: a wildcard bind would make the test a network server
    // (and Windows Firewall would ask about it).
    IP_LINK_BIND_ADDRESS = "127.0.0.1";

    // A port from the parent's pid keeps parallel tests, and a real
    // emulator on the default port, apart; the child inherits it.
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
    int child_mode = 0; // a child's player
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
        else if (!strcmp(argv[i], "--rom")) a.rom = next();
        else if (!strcmp(argv[i], "--sav0")) a.sav[0] = next();
        else if (!strcmp(argv[i], "--sav1")) a.sav[1] = next();
        else if (!strcmp(argv[i], "--script0")) a.script[0] = next();
        else if (!strcmp(argv[i], "--script1")) a.script[1] = next();
        else if (!strcmp(argv[i], "--script2")) a.script[2] = next();
        else if (!strcmp(argv[i], "--script3")) a.script[3] = next();
        else if (!strcmp(argv[i], "--players")) a.players = atoi(next());
        else if (!strcmp(argv[i], "--dump")) a.dump = next();
        else if (!strcmp(argv[i], "--speed")) g_speed = atof(next());
        else if (!strcmp(argv[i], "--min-fps")) g_fps.SetMinimum(atof(next()));
        else if (!strcmp(argv[i], "--min-avg-fps")) g_fps.SetMinimumAverage(atof(next()));
        else if (!strcmp(argv[i], "--timeout")) a.timeout_ms = atoi(next());
        else if (!strcmp(argv[i], "--watchdog")) a.watchdog_s = (unsigned)atoi(next());
        else if (!strcmp(argv[i], "--trace")) g_trace = true;
        else if (!strcmp(argv[i], "--live")) g_live = true;
        else if (!strcmp(argv[i], "--no-link")) a.no_link = true;
        else if (!strcmp(argv[i], "--pos-addr")) {
            if (!parse_addr(next(), &g_pos_addr, nullptr)) {
                fprintf(stderr, "bad --pos-addr\n");
                return 1;
            }
        }
        else if (!strcmp(argv[i], "--flee-battles")) {
            if (!parse_addr(next(), &g_battle_addr, nullptr)) {
                fprintf(stderr, "bad --flee-battles\n");
                return 1;
            }
        }
        else if (!strcmp(argv[i], "--agree")) {
            const bool good = parse_addr(next(), &g_agree_addr, nullptr);
            g_agree_len = atoi(next());
            if (!good || g_agree_len < 1 || g_agree_len > 256) {
                fprintf(stderr, "bad --agree\n");
                return 1;
            }
        }
        else if (!strcmp(argv[i], "--capture")) a.capture = next();
        // --speed that a later --speed does not override (the tests add it
        // for --mode buttons ahead of their own --speed).
        else if (!strcmp(argv[i], "--pace")) pace = atof(next());
        else if (!strcmp(argv[i], "--replay")) a.replay = next();
        else if (!strcmp(argv[i], "--session-bytes"))
            a.session_bytes = atol(next());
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
            child_mode = atoi(next());
        else if (!strcmp(argv[i], "--pipes") && i + 2 < argc) {
            pipe_rd = strtoull(argv[++i], nullptr, 10);
            pipe_wr = strtoull(argv[++i], nullptr, 10);
        } else {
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
    if (pace >= 0)
        g_speed = pace;
    if (!strcmp(a.mode, "buttons") && (a.replay || a.capture)) {
        fprintf(stderr, "--mode buttons plays the game: no --replay or --capture\n");
        return 1;
    }
    const bool network = !strcmp(a.mode, "socket") || !strcmp(a.mode, "buttons") || !strcmp(a.mode, "rollback");
    if (a.net.active() && !network) {
        fprintf(stderr, "--latency-ms and --net need --mode socket, rollback or buttons\n");
        return 1;
    }
    if (a.players < 2 || a.players > 4
        || (a.players > 2 && strcmp(a.mode, "rollback") != 0 && strcmp(a.mode, "buttons") != 0)) {
        fprintf(stderr, "--players is 2 to 4, and 2 but for --mode rollback and buttons\n");
        return 1;
    }
    for (int i = 2; i < 4; i++)
        if (!a.script[i])
            a.script[i] = a.script[1];
    g_dump_dir = a.dump;

    // Across hosts (link_remote.h): this host runs one player and the other
    // host the other, with the same arguments; no second process here.
    RemoteSetUpLinkAddress();
    if (RemotePeer::Get().active()) {
        RemotePeer& remote = RemotePeer::Get();
        if (a.players > 2) {
            fprintf(stderr, "only two players cross hosts\n");
            return 1;
        }
        if (!network) {
            fprintf(stderr, "only --mode socket, rollback and buttons cross hosts\n");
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
        remote.Open(std::string("gb_link_runner mode=") + a.mode
            + " replay=" + base(a.replay) + " scripts=" + base(a.script[0])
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
    (void)pipe_rd;
    (void)pipe_wr;
    (void)child_mode;

#if defined(_WIN32)
    if (child_mode) {
        Barrier b((HANDLE)(uintptr_t)pipe_rd, (HANDLE)(uintptr_t)pipe_wr);
        g_player = child_mode;
        arm_watchdog(a.watchdog_s);
        run_session(a, b);
        _exit(0);
    }

    char ns[16];
    snprintf(ns, sizeof(ns), "gbl%d", (int)(proc_pid() % 100000));
    set_env("VBAM_LINK_NAMESPACE", ns);

    std::unique_ptr<Barrier> barrier[3];
    HANDLE child[3] = {};
    for (int i = 0; i < a.players - 1; i++) {
        barrier[i].reset(new Barrier);
        child[i] = spawn_child(argc, argv, *barrier[i], i + 1);
        barrier[i]->child_started();
        if (i)
            barrier[0]->add(barrier[i].get());
    }
    g_player = 0;
    arm_watchdog(a.watchdog_s);

    run_session(a, *barrier[0]);

    for (int i = 0; i < a.players - 1; i++) {
        if (WaitForSingleObject(child[i], INFINITE) != WAIT_OBJECT_0) {
            fprintf(stderr, "[P0] waiting for the child failed: %lu\n",
                GetLastError());
            return 1;
        }
        DWORD code = 1;
        if (!GetExitCodeProcess(child[i], &code)) {
            fprintf(stderr, "[P0] GetExitCodeProcess failed: %lu\n", GetLastError());
            return 1;
        }
        CloseHandle(child[i]);
        if (code != 0) {
            fprintf(stderr, "[P0] child exited with status 0x%lx\n",
                (unsigned long)code);
            return 1;
        }
    }
    agree_check(a.players);
    fprintf(stderr, "[P0] all players completed their scripts\n");
    return 0;
#else
    char ns[16];
    snprintf(ns, sizeof(ns), "gbl%d", (int)(proc_pid() % 100000));
    set_env("VBAM_LINK_NAMESPACE", ns);

    std::unique_ptr<Barrier> barrier[3];
    const pid_t parent = getpid();
    pid_t pid[3] = {};
    for (int i = 0; i < a.players - 1; i++) {
        barrier[i].reset(new Barrier);
        pid[i] = fork();
        if (pid[i] < 0) {
            perror("fork");
            return 1;
        }
        const bool child = (pid[i] == 0);
        barrier[i]->set_child(child);
        if (child) {
            for (int k = 0; k < i; k++)
                barrier[k]->close_all();
            g_player = i + 1;
            g_parent_pid = (int)parent;
            arm_watchdog(a.watchdog_s);
            run_session(a, *barrier[i]);
            _exit(0);
        }
        if (i)
            barrier[0]->add(barrier[i].get());
    }
    g_player = 0;
    arm_watchdog(a.watchdog_s);

    run_session(a, *barrier[0]);

    for (int i = 0; i < a.players - 1; i++) {
        int status = 0;
        waitpid(pid[i], &status, 0);
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            fprintf(stderr, "[P0] child exited with status 0x%x\n", status);
            return 1;
        }
    }
    agree_check(a.players);
    fprintf(stderr, "[P0] all players completed their scripts\n");
    return 0;
#endif
}
