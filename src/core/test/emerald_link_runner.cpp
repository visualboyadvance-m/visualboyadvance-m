// Two-process harness for debugging GBA game link sessions (Pokémon
// Emerald trade/battle) over the IPC and socket cable transports.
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
// This is a debugging tool, not a ctest: it needs a commercial ROM. It is
// only registered as a test when the VBAM_TEST_EMERALD_* cache variables
// point at real files (see CMakeLists.txt).
//
// Usage:
//   emerald_link_runner --mode ipc|socket --rom <path>
//                       --sav0 <path> --sav1 <path>
//                       --script0 <path> --script1 <path>
//                       [--link cable|rfu] [--savetype 1|2|3]
//                       [--dump <dir>] [--speed <x>] [--bios <path>]
//                       [--timeout <ms>] [--watchdog <s>] [--trace]
//                       [--watch NAME=0xADDR[:n]]...
//
// --link rfu drives the wireless-adapter (RFU) transport instead of the
// cable; combine with VBAM_TRACE_RFU=1 for per-transfer adapter traces.
// --savetype selects the battery type (default 3 = flash 128K, as used
// by Emerald; Digimon Racing wants 1 = EEPROM).
//
// Script commands (one per line, '#' comments):
//   run N            run N frames with the currently-held keys
//   press KEYS N     4 idle frames, N frames with KEYS held, 4 idle
//   hold KEYS        set held-key mask ('none' clears)
//   release          clear held-key mask
//   dump NAME        write <dump>/p<id>_<frame>_NAME.png
//   savewrite NAME   write battery to <dump>/p<id>_NAME.sav (never touches
//                    the input .sav; use to persist a better start position)
//   speed X          change pacing multiplier (0 = unthrottled)
//   pause N          stop emulating for N ms of wall time (the peer keeps
//                    running) — simulates a GUI window losing focus with
//                    pause-when-inactive, a drag, or any one-sided stall
//   msg TEXT         log TEXT to stderr with the current frame number
//   waitpeer         pipe barrier with the peer; pumps the IPC link while
//                    waiting, so safe mid-session (see Barrier::sync)
// After EOF the process dumps a final frame and exits.
//
// KEYS: comma-separated from A,B,SELECT,START,RIGHT,LEFT,UP,DOWN,R,L
//
// --watch NAME=0xADDR[:n] prints n bytes (default 4) of EWRAM/IWRAM every
// frame they change; addresses are GBA bus addresses (0x02...../0x03.....).

#include <cstdarg>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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
#include "core/gba/gbaRtc.h"
#include "core/gba/gbaSound.h"

// ---- System-callback stubs --------------------------------------------------

static uint32_t g_joy_mask = 0;
static int g_player = 0;      // 0 = parent/master/server, 1 = child/slave
static long g_frame = 0;
static const char* g_dump_dir = ".";

struct CoreOptions coreOptions;

void systemMessage(int, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    fprintf(stderr, "[P%d f%06ld] systemMessage: ", g_player, g_frame);
    vfprintf(stderr, fmt, args);
    fprintf(stderr, "\n");
    va_end(args);
}
void log(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    fprintf(stderr, "[P%d f%06ld] corelog: ", g_player, g_frame);
    vfprintf(stderr, fmt, args);
    va_end(args);
}
bool systemPauseOnFrame() { return false; }
void systemGbPrint(uint8_t*, int, int, int, int, int) {}
void systemScreenCapture(int) {}
void systemDrawScreen() {}
void systemSendScreen() {}
bool systemReadJoypads() { return true; }
uint32_t systemReadJoypad(int) { return g_joy_mask; }
uint32_t systemGetClock() { return 0; }
void systemSetTitle(const char*) {}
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
std::unique_ptr<SoundDriver> systemSoundInit() {
    return std::unique_ptr<SoundDriver>(new NullSoundDriver);
}
void systemOnWriteDataToSoundBuffer(const uint16_t*, int) {}
void systemOnSoundShutdown() {}
void systemScreenMessage(const char* msg) {
    fprintf(stderr, "[P%d f%06ld] screenMessage: %s\n", g_player, g_frame, msg);
}
void systemUpdateMotionSensor() {}
int systemGetSensorX() { return 0; }
int systemGetSensorY() { return 0; }
int systemGetSensorZ() { return 0; }
uint8_t systemGetSensorDarkness() { return 0; }
void systemCartridgeRumble(bool) {}
void systemPossibleCartridgeRumble(bool) {}
void updateRumbleFrame() {}
bool systemCanChangeSoundQuality() { return false; }
void systemShowSpeed(int) {}
void system10Frames() {}
void systemFrame() {}
void systemGbBorderOn() {}
void (*dbgOutput)(const char* s, uint32_t addr) = nullptr;
void (*dbgSignal)(int sig, int number) = nullptr;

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
int systemSaveUpdateCounter = 0;
int systemSpeed = 0;
int emulating = 0;

// Real GBA frame: 228 scanlines x 1232 ticks (same value suite_runner uses).
static constexpr int TICKS_PER_FRAME = 280896;

// Both processes run this binary (fork() on POSIX, a re-run on Windows);
// once the second exists a failure must not unwind into the other role's
// cleanup, so every post-start error path uses this.
static void die(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    fprintf(stderr, "[P%d f%06ld] FATAL: ", g_player, g_frame);
    vfprintf(stderr, fmt, args);
    fprintf(stderr, "\n");
    va_end(args);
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
    char buf[128];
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
    if (!g_pix)
        return;
    const int W = kW * 2, H = kH * 2;
    // Raw image: per-row filter byte + RGB triples.
    std::vector<uint8_t> raw((size_t)H * (1 + W * 3));
    const uint32_t* src = (const uint32_t*)g_pix + 241; // skip pad row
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
        (uint8_t)(W >> 24), (uint8_t)(W >> 16), (uint8_t)(W >> 8), (uint8_t)W,
        (uint8_t)(H >> 24), (uint8_t)(H >> 16), (uint8_t)(H >> 8), (uint8_t)H,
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
    return (uint16_t)(g_ioMem[off] | (g_ioMem[off + 1] << 8));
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
    if (addr >= 0x02000000 && addr + len <= 0x02040000 && g_workRAM)
        return g_workRAM + (addr - 0x02000000);
    if (addr >= 0x03000000 && addr + len <= 0x03008000 && g_internalRAM)
        return g_internalRAM + (addr - 0x03000000);
    return nullptr;
}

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
static void watchdog_body() {
    char out[512];
    snprintf(out, sizeof(out), "%s/p%d_%06ld_watchdog.png", g_dump_dir,
        g_player, g_frame);
    dump_png(out);
    if (g_ioMem)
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
    return 0;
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

static double g_speed = 3.0; // x realtime; 0 = unthrottled

static double now_seconds() {
    return std::chrono::duration<double>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

static double g_next_frame_at = 0;

static void run_frames(long n) {
    for (long i = 0; i < n; ++i) {
        if (g_speed > 0) {
            double now = now_seconds();
            if (g_next_frame_at <= 0)
                g_next_frame_at = now;
            if (now < g_next_frame_at)
                sleep_us((unsigned)((g_next_frame_at - now) * 1e6));
            g_next_frame_at += 1.0 / (60.0 * g_speed);
            // Never build up a backlog after a blocking link wait.
            if (g_next_frame_at < now_seconds() - 0.25)
                g_next_frame_at = now_seconds();
        }
        GBASystem.emuMain(TICKS_PER_FRAME);
        ++g_frame;
        if (g_trace)
            trace_sio();
        check_watches();
    }
}

// ---- Barrier (pipe pair) ------------------------------------------------------

#if defined(_WIN32)
// Bidirectional one-byte pipe barrier between the two processes, on
// anonymous pipes. The parent constructs it before starting the child and
// hands the child its two ends as handle values on the command line
// (CreateProcess inherits them); the child's constructor rebuilds its
// side from them. Only the child's ends are inheritable.
class Barrier {
  public:
    Barrier() {
        SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
        if (!CreatePipe(&p2c_[0], &p2c_[1], &sa, 0)
            || !CreatePipe(&c2p_[0], &c2p_[1], &sa, 0))
            die("CreatePipe: %lu", GetLastError());
        // Only the child's ends go to the child.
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

    // Rendezvous that does not freeze the peer: poll the read end in short
    // slices and pump the IPC link while waiting. A blocking read would
    // park this process while its peer keeps emulating; on the IPC link the
    // peer's clock/semaphore only advance when this process pumps, so the
    // peer blocks against the shared clock and never reaches its own barrier
    // write -- the stall that made waitpeer "pre-link phases only". The
    // socket link paces each process's own core, so it needs no pumping.
    void sync() {
        HANDLE wr = child_ ? c2p_[1] : p2c_[1];
        HANDLE rd = child_ ? p2c_[0] : c2p_[0];
        uint8_t byte = 0;
        DWORD n = 0;
        if (!WriteFile(wr, &byte, 1, &n, NULL) || n != 1)
            die("barrier peer vanished");
        for (;;) {
            DWORD avail = 0;
            if (!PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL))
                die("barrier peer vanished");
            if (avail > 0) {
                if (!ReadFile(rd, &byte, 1, &n, NULL) || n != 1)
                    die("barrier peer vanished");
                return;
            }
            if (GetLinkMode() == LINK_CABLE_IPC)
                LinkUpdate(4096);
            Sleep(1);
        }
    }

    // End-of-script rendezvous that KEEPS EMULATING while waiting: a plain
    // sync() would park this process while its game is still linked, and
    // whichever side finished first in wall time would then CloseLink and
    // rip the session out from under the peer's still-running game (the
    // in-game "Communication error..." artifact at every run's tail).
    // run_frame is called until the peer's byte arrives.
    void sync_running(void (*run_frame)()) {
        HANDLE wr = child_ ? c2p_[1] : p2c_[1];
        HANDLE rd = child_ ? p2c_[0] : c2p_[0];
        uint8_t byte = 0;
        DWORD n = 0;
        if (!WriteFile(wr, &byte, 1, &n, NULL) || n != 1)
            die("barrier peer vanished");
        for (;;) {
            DWORD avail = 0;
            if (!PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL))
                die("barrier peer vanished");
            if (avail > 0) {
                if (!ReadFile(rd, &byte, 1, &n, NULL) || n != 1)
                    die("barrier peer vanished");
                break;
            }
            run_frame();
            Sleep(1);
        }
    }

  private:
    HANDLE p2c_[2] = { NULL, NULL };
    HANDLE c2p_[2] = { NULL, NULL };
    bool child_ = false;
};
#else
class Barrier {
  public:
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
    // Rendezvous that does not freeze the peer: poll the read end in short
    // slices and pump the IPC link while waiting, for the same reason as
    // the Windows side above (a parked process stops advancing the shared
    // IPC clock, and the peer then blocks against it). The socket link
    // paces each process's own core, so it needs no pumping.
    void sync() {
        int wfd = child_ ? c2p_[1] : p2c_[1];
        int rfd = child_ ? p2c_[0] : c2p_[0];
        uint8_t byte = 0;
        if (write(wfd, &byte, 1) != 1)
            die("barrier peer vanished");
        for (;;) {
            struct pollfd pf;
            pf.fd = rfd;
            pf.events = POLLIN;
            pf.revents = 0;
            int r = poll(&pf, 1, 1);
            if (r > 0) {
                if (read(rfd, &byte, 1) != 1)
                    die("barrier peer vanished");
                return;
            }
            if (r < 0 && errno != EINTR)
                die("barrier poll error");
            if (GetLinkMode() == LINK_CABLE_IPC)
                LinkUpdate(4096);
        }
    }

    // End-of-script rendezvous that KEEPS EMULATING while waiting: a plain
    // sync() would park this process while its game is still linked, and
    // whichever side finished first in wall time would then CloseLink and
    // rip the session out from under the peer's still-running game (the
    // in-game "Communication error..." artifact at every run's tail).
    // run_frame is called until the peer's byte arrives.
    void sync_running(void (*run_frame)()) {
        int wfd = child_ ? c2p_[1] : p2c_[1];
        int rfd = child_ ? p2c_[0] : c2p_[0];
        uint8_t byte = 0;
        if (write(wfd, &byte, 1) != 1)
            die("barrier peer vanished");
        int flags = fcntl(rfd, F_GETFL, 0);
        fcntl(rfd, F_SETFL, flags | O_NONBLOCK);
        for (;;) {
            ssize_t n = read(rfd, &byte, 1);
            if (n == 1)
                break;
            if (n == 0)
                die("barrier peer vanished");
            run_frame();
        }
        fcntl(rfd, F_SETFL, flags);
    }

  private:
    int p2c_[2];
    int c2p_[2];
    bool child_ = false;
};
#endif

// ---- Main --------------------------------------------------------------------

struct Args {
    const char* mode = "ipc";
    const char* link = "cable"; // cable | rfu (wireless adapter)
    const char* rom = nullptr;
    const char* sav[2] = { nullptr, nullptr };
    const char* script[2] = { nullptr, nullptr };
    const char* dump = ".";
    const char* bios = nullptr;
    int savetype = 3; // 1 = EEPROM, 2 = SRAM, 3 = flash
    int timeout_ms = 1000;
    unsigned watchdog_s = 900;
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

static void run_script(const Args& a, Barrier& b) {
    const char* path = a.script[g_player];
    FILE* f = fopen(path, "r");
    if (!f)
        die("cannot open script %s", path);
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char* p = line;
        while (*p == ' ' || *p == '\t')
            p++;
        if (*p == '#' || *p == '\n' || *p == '\0')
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
                if (CPUWriteBatteryFile(out))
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
                sleep_us((unsigned)(n * 1000));
                g_next_frame_at = 0;
            }
        } else if (!strcmp(cmd, "pc")) {
            fprintf(stderr,
                "[P%d f%06ld] pc=%08x r0=%08x r1=%08x r2=%08x r3=%08x "
                "lr=%08x sp=%08x\n",
                g_player, g_frame, armNextPC, reg[0].I, reg[1].I, reg[2].I,
                reg[3].I, reg[14].I, reg[13].I);
        } else if (!strcmp(cmd, "msg")) {
            char* nl = strchr(p, '\n');
            if (nl)
                *nl = 0;
            char* text = p + strlen("msg");
            while (*text == ' ' || *text == '\t')
                text++;
            fprintf(stderr, "[P%d f%06ld] script: %s\n", g_player, g_frame,
                text);
        } else if (!strcmp(cmd, "waitpeer")) {
            b.sync();
        } else {
            die("unknown script command '%s'", cmd);
        }
    }
    fclose(f);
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

// Core bring-up, link bring-up, the script, and the session teardown --
// everything after the second process exists, identical for both roles
// (the role is g_player).
static void run_session(const Args& a, Barrier& b) {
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

    coreOptions.saveType = a.savetype;
    coreOptions.useBios = a.bios ? 1 : 0;
    coreOptions.skipBios = true;
    coreOptions.rtcEnabled = 1;

    if (!CPULoadRomData(rom_buf.data(), (int)rom_bytes))
        die("CPULoadRomData failed");
    if (a.savetype == 3)
        flashSetSize(0x20000);
    // eepromMask starts 0 (= matches every ROM address in IsEEPROM) until
    // eepromSetSize runs; the GUI calls this from LoadGame (e285d2eb) and
    // every embedder must do the same or all ROM data reads return 0.
    // The size self-corrects to 8K on the first oversized EEPROM DMA.
    if (a.savetype == 1)
        eepromSetSize(SIZE_EEPROM_512);
    rtcEnable(true);
    if (a.bios)
        CPUInit(a.bios, true);
    else
        CPUInit("", false);
    SetSaveType(a.savetype);
    soundInit();
    CPUReset();
    if (!CPUReadBatteryFile(a.sav[g_player]))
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

    // ---- Link bring-up ----
    const bool rfu = !strcmp(a.link, "rfu");
    const bool socket_mode = !strcmp(a.mode, "socket");
    SetLinkTimeout(a.timeout_ms);
    if (!strcmp(a.link, "none")) {
        // No link driver at all — for isolating link-vs-core behavior.
    } else if (socket_mode) {
        if (g_player == 0) {
            EnableLinkServer(true, 1);
            ConnectionState st = InitLink(rfu ? LINK_RFU_SOCKET : LINK_CABLE_SOCKET);
            if (st != LINK_NEEDS_UPDATE)
                die("server InitLink returned %d", (int)st);
            b.sync();
            pump_connect("server");
        } else {
            b.sync(); // wait for the server to be listening
            EnableLinkServer(false, 0);
            SetLinkServerHost("127.0.0.1");
            ConnectionState st = InitLink(rfu ? LINK_RFU_SOCKET : LINK_CABLE_SOCKET);
            if (st != LINK_NEEDS_UPDATE)
                die("client InitLink returned %d", (int)st);
            pump_connect("client");
        }
    } else {
        // Deterministic role assignment: parent inits first.
        if (g_player == 0) {
            ConnectionState st = InitLink(rfu ? LINK_RFU_IPC : LINK_CABLE_IPC);
            if (st != LINK_OK)
                die("InitLink returned %d", (int)st);
            b.sync();
        } else {
            b.sync();
            ConnectionState st = InitLink(rfu ? LINK_RFU_IPC : LINK_CABLE_IPC);
            if (st != LINK_OK)
                die("InitLink returned %d", (int)st);
        }
    }
    fprintf(stderr, "[P%d] link up (player id %d, mode %s, link %s)\n",
        g_player, GetLinkPlayerId(), a.mode, a.link);
    b.sync();

    run_script(a, b);

    // Final screen state for post-mortem.
    char out[512];
    snprintf(out, sizeof(out), "%s/p%d_%06ld_final.png", a.dump, g_player,
        g_frame);
    dump_png(out);

    // Keep the session alive until the peer's script is also done.
    b.sync_running([] { run_frames(1); });

    CloseLink();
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
    if (!CreateProcessA(NULL, &cmd[0], NULL, NULL, TRUE, 0, NULL, NULL,
            &si, &pi))
        die("CreateProcess failed: %lu", GetLastError());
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

    Args a;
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
        else if (!strcmp(argv[i], "--rom")) a.rom = next();
        else if (!strcmp(argv[i], "--sav0")) a.sav[0] = next();
        else if (!strcmp(argv[i], "--sav1")) a.sav[1] = next();
        else if (!strcmp(argv[i], "--script0")) a.script[0] = next();
        else if (!strcmp(argv[i], "--script1")) a.script[1] = next();
        else if (!strcmp(argv[i], "--dump")) a.dump = next();
        else if (!strcmp(argv[i], "--bios")) a.bios = next();
        else if (!strcmp(argv[i], "--speed")) g_speed = atof(next());
        else if (!strcmp(argv[i], "--timeout")) a.timeout_ms = atoi(next());
        else if (!strcmp(argv[i], "--watchdog")) a.watchdog_s = (unsigned)atoi(next());
        else if (!strcmp(argv[i], "--trace")) g_trace = true;
        else if (!strcmp(argv[i], "--verbose")) systemVerbose = atoi(next());
        else if (!strcmp(argv[i], "--watch")) parse_watch(next());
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
    if (!a.rom || !a.sav[0] || !a.sav[1] || !a.script[0] || !a.script[1]) {
        fprintf(stderr,
            "required: --rom --sav0 --sav1 --script0 --script1\n");
        return 1;
    }
    g_dump_dir = a.dump;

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
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        return 1;
    }
    bool child = (pid == 0);
    b.set_child(child);
    g_player = child ? 1 : 0;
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