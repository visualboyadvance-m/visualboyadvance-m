// vbam-link-host: the other player's game, for a link server in button
// press mode (src/core/gba/linkButtons.h, doc/link-protocol.md).
//
// The server's emulator starts it. It loads the other player's game, waits
// for that player to connect, joins the server's game on the IPC link (the
// server's emulator has started it, as player 1), and runs the game: its
// battery save and the buttons come from the network, and each frame's
// picture and sound, and the save when the game writes it, go back.
//
// Usage: vbam-link-host --link cable|rfu|gb --rom FILE [--patch FILE]
//                       [--bios FILE] [--port N] [--bind ADDRESS]
//                       [--namespace NAME] [--no-upnp]
//
// It reports to the server's emulator one line at a time on stdout:
//   listening PORT       waiting for the player
//   connected ADDRESS    the player is in, and the game runs
//   error MESSAGE        it could not start; it exits
//   closed MESSAGE       the session is over; it exits
// and finishes, sending the save back, when its stdin closes (the server's
// emulator ends the session, or is gone).

#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <zlib.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>
#include <io.h>
#include <fcntl.h>
#else
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "../../third_party/sfml/include/SFML/Network.hpp"

#include "core/base/file_util.h"
#include "core/base/patch.h"
#include "core/base/sizes.h"
#include "core/base/sound_driver.h"
#include "core/base/system.h"
#include "core/gb/gb.h"
#include "core/gb/gbGlobals.h"
#include "core/gb/gbSound.h"
#include "core/gba/gba.h"
#include "core/gba/gbaEeprom.h"
#include "core/gba/gbaFlash.h"
#include "core/gba/gbaGlobals.h"
#include "core/gba/gbaLink.h"
#include "core/gba/gbaSound.h"
#include "core/gba/internal/linkBanner.h"
#include "core/gba/internal/linkButtonsInternal.h"
#include "core/gba/linkUpnp.h"

GB& CurrentGB();
GBA& CurrentGBA();

using namespace link_buttons;

// ---- What the core asks of its frontend ------------------------------------

struct CoreOptions coreOptions;

uint8_t systemColorMap8[0x10000];
uint16_t systemColorMap16[0x10000];
uint32_t systemColorMap32[0x10000];
int systemRedShift = 0;
int systemGreenShift = 0;
int systemBlueShift = 0;
int systemColorDepth = 16;
int systemVerbose = 0;
int systemFrameSkip = 0;
int systemSpeed = 0;
int emulating = 0;
uint16_t systemGbPalette[24];

static uint32_t g_buttons = 0;
static int g_frames = 0;

namespace {
class HelperHost : public EmulatorHost {
public:
    void Message(int, const char* text) override {
        fprintf(stderr, "vbam-link-host: %s\n", text);
    }
    uint32_t ReadJoypad(int) override;
    uint32_t GetClock() override;
    void ScreenMessage(const char* msg) override;
    void Frame() override;
    std::unique_ptr<SoundDriver> SoundInit() override;
};
}  // namespace

uint32_t HelperHost::ReadJoypad(int) { return g_buttons; }
uint32_t HelperHost::GetClock()
{
    return (uint32_t)std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
void HelperHost::ScreenMessage(const char* msg) { fprintf(stderr, "vbam-link-host: %s\n", msg); }
void HelperHost::Frame() { ++g_frames; }

namespace {

// The sound of the frame being run, as the core writes it.
std::vector<uint8_t> g_sound;

class CaptureSoundDriver : public SoundDriver {
public:
    bool init(long) override { return true; }
    void pause() override {}
    void reset() override {}
    void resume() override {}
    void write(uint16_t* wave, int length) override
    {
        // length is in bytes, 16-bit samples, sent little-endian.
        const int samples = length / 2;
        for (int i = 0; i < samples; i++) {
            g_sound.push_back((uint8_t)(wave[i] & 0xff));
            g_sound.push_back((uint8_t)(wave[i] >> 8));
        }
    }
    void setThrottle(unsigned short) override {}
};

}  // namespace

std::unique_ptr<SoundDriver> HelperHost::SoundInit()
{
    soundShutdown();
    return std::make_unique<CaptureSoundDriver>();
}

namespace {
HelperHost g_host_instance;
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


namespace {

// ---- Reporting --------------------------------------------------------------

void Report(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stdout, fmt, ap);
    va_end(ap);
    fputc('\n', stdout);
    fflush(stdout);
}

// The server's emulator closes our stdin to end the session (or is gone).
bool InputClosed()
{
#if defined(_WIN32)
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    if (in == nullptr || in == INVALID_HANDLE_VALUE)
        return false;
    if (GetFileType(in) != FILE_TYPE_PIPE)
        return false;
    DWORD avail = 0;
    if (!PeekNamedPipe(in, nullptr, 0, nullptr, &avail, nullptr))
        return true;
    // Anything written is not ours to read: drain it.
    while (avail > 0) {
        char buf[256];
        DWORD got = 0;
        if (!ReadFile(in, buf, avail < sizeof(buf) ? avail : (DWORD)sizeof(buf), &got, nullptr))
            return true;
        avail -= got;
    }
    return false;
#else
    struct pollfd p;
    p.fd = 0;
    p.events = POLLIN;
    p.revents = 0;
    if (poll(&p, 1, 0) <= 0)
        return false;
    if (p.revents & (POLLHUP | POLLERR | POLLNVAL))
        return true;
    char buf[256];
    return read(0, buf, sizeof(buf)) <= 0;
#endif
}

// ---- The game ----------------------------------------------------------------

struct Args {
    const char* link = "cable";
    const char* rom = nullptr;
    const char* patch = nullptr;
    const char* bios = nullptr;
    unsigned port = 5738;
    const char* bind = "*";
    const char* ns = nullptr;
    bool upnp = true;
};

bool g_gb = false;

// The battery save's countdown of the game running.
static int& SaveUpdateCounter()
{
    return g_gb ? CurrentGB().systemSaveUpdateCounter : CurrentGBA().systemSaveUpdateCounter;
}
int g_width = 240, g_height = 160;

bool LoadGame(const Args& a, std::string& error)
{
    // Raw colours out: the 16-bit colour map is the identity, so each pixel
    // the core writes is the console's own BGR555 colour, which the player's
    // emulator maps through its own colour settings.
    systemColorDepth = 16;
    systemRedShift = 0;
    systemGreenShift = 5;
    systemBlueShift = 10;
    for (int i = 0; i < 0x10000; i++) {
        systemColorMap16[i] = (uint16_t)i;
        systemColorMap32[i] = (uint32_t)i;
        systemColorMap8[i] = (uint8_t)i;
    }

    const IMAGE_TYPE type = utilFindType(a.rom);
    if (type == IMAGE_GB) {
        g_gb = true;
        g_width = 160;
        g_height = 144;
        gbBorderOn = false;
        // The DMG's greyscale, white to black.
        systemGbPalette[0] = 0x7fff;
        systemGbPalette[1] = 0x56b5;
        systemGbPalette[2] = 0x294a;
        systemGbPalette[3] = 0x0000;
        for (int i = 4; i < 24; i++)
            systemGbPalette[i] = systemGbPalette[i & 3];
        if (!CurrentGB().gbLoadRom(a.rom)) {
            error = std::string("cannot load ") + a.rom;
            return false;
        }
        if (a.patch)
            CurrentGB().gbApplyPatch(a.patch);
        CurrentGB().gbGetHardwareType();
        CurrentGB().gbCPUInit(nullptr, false);
        soundInit();
        CurrentGB().gbReset();
    } else if (type == IMAGE_GBA) {
        coreOptions.skipBios = true;
        const int size = CurrentGBA().CPULoadRom(a.rom);
        if (size == 0) {
            error = std::string("cannot load ") + a.rom;
            return false;
        }
        if (a.patch) {
            // As the frontends do.
            int patched = size;
            applyPatch(a.patch, &CurrentGBA().g_rom, &patched);
            CurrentGBA().gbaUpdateRomSize(patched);
        }
        CurrentGBA().flashDetectSaveType(size);
        if (coreOptions.saveType == GBA_SAVE_EEPROM)
            CurrentGBA().eepromSetSize(SIZE_EEPROM_512);
        CurrentGBA().doMirroring(coreOptions.mirroringEnable);
        CurrentGBA().CPUInit(a.bios ? a.bios : "", a.bios != nullptr);
        soundInit();
        CurrentGBA().CPUReset();
    } else {
        error = std::string(a.rom) + " is not a Game Boy or Game Boy Advance game";
        return false;
    }
    emulating = 1;
    return true;
}

void RunFrame()
{
    const int before = g_frames;
    if (g_gb) {
        for (int i = 0; i < 4 && g_frames == before; i++)
            CurrentGB().emuMain(70224);
    } else {
        CurrentGBA().emuMain(280896);
    }
    CheckLinkConnection();
}

// The screen, row by row, from the core's 16-bit layout.
void CopyScreen(std::vector<uint16_t>& out)
{
    out.assign((size_t)g_width * g_height, 0);
    if (!(g_gb ? CurrentGB().g_pix : CurrentGBA().g_pix))
        return;
    for (int y = 0; y < g_height; y++) {
        const uint16_t* src = g_gb
            ? (const uint16_t*)(g_gb ? CurrentGB().g_pix : CurrentGBA().g_pix) + (CurrentGB().gbBorderLineSkip + 2) * (y + CurrentGB().gbBorderRowSkip + 1) + CurrentGB().gbBorderColumnSkip
            : (const uint16_t*)(g_gb ? CurrentGB().g_pix : CurrentGBA().g_pix) + 242 * (y + 1);
        memcpy(&out[(size_t)y * g_width], src, 2 * (size_t)g_width);
    }
}

const uint8_t* MemoryAt(uint32_t address, int length)
{
    if (g_gb) {
        const uint32_t bank = address >> 16, a = address & 0xffff;
        if (a >= 0xff80 && a + length <= 0xffff)
            return CurrentGB().gbMemory ? CurrentGB().gbMemory + a : nullptr;
        if (a >= 0xa000 && a + length <= 0xc000) {
            const size_t at = (size_t)bank * 0x2000 + (a - 0xa000);
            return CurrentGB().gbRam && at + length <= CurrentGB().g_gbCartData.ram_size() ? CurrentGB().gbRam + at : nullptr;
        }
        if (a >= 0xc000 && a + length <= 0xd000)
            return CurrentGB().gbMemory ? CurrentGB().gbMemory + a : nullptr;
        if (a >= 0xd000 && a + length <= 0xe000) {
            if (CurrentGB().gbWram)
                return CurrentGB().gbWram + bank * 0x1000 + (a - 0xd000);
            return (bank == 1 && CurrentGB().gbMemory) ? CurrentGB().gbMemory + a : nullptr;
        }
        return nullptr;
    }
    if (address >= 0x02000000 && address + length <= 0x02040000 && CurrentGBA().g_workRAM)
        return CurrentGBA().g_workRAM + (address - 0x02000000);
    if (address >= 0x03000000 && address + length <= 0x03008000 && CurrentGBA().g_internalRAM)
        return CurrentGBA().g_internalRAM + (address - 0x03000000);
    if (address >= 0x04000000 && address + length <= 0x04000400 && CurrentGBA().g_ioMem)
        return CurrentGBA().g_ioMem + (address - 0x04000000);
    if (address >= 0x0e000000 && address + length <= 0x0e000000 + (uint32_t)CurrentGBA().g_flashSize)
        return CurrentGBA().flashSaveMemory + (address - 0x0e000000);
    return nullptr;
}

// ---- The connection ------------------------------------------------------------

// What goes to the player, queued: frames that find too much still queued
// (the network is slower than the game) are dropped rather than delayed.
struct Outgoing {
    std::vector<uint8_t> bytes;
    size_t sent = 0;

    size_t pending() const { return bytes.size() - sent; }

    void Queue(const sf::Packet& packet)
    {
        if (sent > 0 && sent == bytes.size()) {
            bytes.clear();
            sent = 0;
        }
        const uint32_t size = (uint32_t)packet.getDataSize();
        const uint8_t be[4] = { (uint8_t)(size >> 24), (uint8_t)(size >> 16), (uint8_t)(size >> 8),
            (uint8_t)size };
        bytes.insert(bytes.end(), be, be + 4);
        const uint8_t* data = (const uint8_t*)packet.getData();
        bytes.insert(bytes.end(), data, data + size);
    }

    // false once the connection is gone.
    bool Flush(sf::TcpSocket& socket, bool wait)
    {
        while (pending() > 0) {
            size_t n = 0;
            socket.setBlocking(wait);
            const sf::Socket::Status st = socket.send(bytes.data() + sent, pending(), n);
            socket.setBlocking(false);
            sent += n;
            if (st == sf::Socket::Status::Done)
                continue;
            if (st == sf::Socket::Status::Partial || st == sf::Socket::Status::NotReady) {
                if (!wait)
                    return true;
                continue;
            }
            return false;
        }
        bytes.clear();
        sent = 0;
        return true;
    }
};

const size_t kMaxQueued = 512 * 1024;

// The battery save, to the player, whose own it is.
void QueueSave(Outgoing& out)
{
    const std::vector<uint8_t> battery = GetBattery();
    if (battery.empty())
        return;
    sf::Packet packet;
    packet << (uint8_t)kSave;
    WriteSave(packet, battery);
    out.Queue(packet);
}

// The handshake with a player who has connected: the banner, the player's
// hello, which brings the battery save, and the ready packet. false if it is
// not a player of this version.
bool Handshake(sf::TcpSocket& socket, uint8_t port, uint32_t& sample_rate, bool& lockstep,
    SaveUse& save)
{
    std::random_device rd;
    const uint64_t session = ((uint64_t)rd() << 32) ^ rd() ^ 1;
    sf::Packet banner;
    link_banner::Write(banner, link_banner::kModeButtons, port, 1, 1, session);
    socket.setBlocking(true);
    if (socket.send(banner) != sf::Socket::Status::Done)
        return false;

    // The hello starts at once, but the save in it may take a slow
    // connection a while.
    socket.setBlocking(false);
    sf::SocketSelector selector;
    selector.add(socket);
    sf::Packet hello;
    const auto started = std::chrono::steady_clock::now();
    for (bool first = true;; first = false) {
        const auto waited = std::chrono::steady_clock::now() - started;
        if (InputClosed() || waited > std::chrono::seconds(first ? 10 : 60))
            return false;
        if (!selector.wait(sf::milliseconds(100)))
            continue;
        const sf::Socket::Status st = socket.receive(hello);
        if (st == sf::Socket::Status::Done)
            break;
        if (st == sf::Socket::Status::Disconnected || st == sf::Socket::Status::Error)
            return false;
    }
    socket.setBlocking(true);
    uint32_t magic = 0, version = 0, rate = 0;
    uint64_t sid = 0, rx = 0;
    uint16_t id = 0;
    uint8_t step = 0;
    hello >> magic >> version >> sid >> id >> rx >> rate >> step;
    if (!hello || magic != link_banner::kHelloMagic || version != link_banner::kVersion)
        return false;
    std::string game;
    std::vector<uint8_t> battery;
    hello >> game;
    if (!hello || !ReadSave(hello, battery))
        return false;
    sample_rate = rate;
    lockstep = step != 0;
    if (battery.empty())
        save = game == GameId() ? kSaveNone : kSaveOtherGame;
    else
        save = game == GameId() && SetBattery(battery, false) ? kSaveUsed : kSaveOtherGame;

    sf::Packet ready;
    ready << true << false << (uint8_t)(g_gb ? kGb : kGba) << (uint16_t)g_width << (uint16_t)g_height
          << (uint8_t)save;
    return socket.send(ready) == sf::Socket::Status::Done;
}

}  // namespace

int main(int argc, char** argv)
{
#if defined(_WIN32)
    _setmode(_fileno(stdout), _O_BINARY);
#else
    signal(SIGPIPE, SIG_IGN);
#endif
    Args a;
    for (int i = 1; i < argc; i++) {
        auto next = [&]() -> const char* {
            if (i + 1 >= argc) {
                Report("error missing value for %s", argv[i]);
                exit(2);
            }
            return argv[++i];
        };
        if (!strcmp(argv[i], "--link")) a.link = next();
        else if (!strcmp(argv[i], "--rom")) a.rom = next();
        else if (!strcmp(argv[i], "--patch")) a.patch = next();
        else if (!strcmp(argv[i], "--bios")) a.bios = next();
        else if (!strcmp(argv[i], "--port")) a.port = (unsigned)atoi(next());
        else if (!strcmp(argv[i], "--bind")) a.bind = next();
        else if (!strcmp(argv[i], "--namespace")) a.ns = next();
        else if (!strcmp(argv[i], "--no-upnp")) a.upnp = false;
        else {
            Report("error unknown argument %s", argv[i]);
            return 2;
        }
    }
    if (!a.rom) {
        Report("error no game given (--rom)");
        return 2;
    }
    LinkMode ipc = LINK_CABLE_IPC;
    if (!strcmp(a.link, "rfu"))
        ipc = LINK_RFU_IPC;
    else if (!strcmp(a.link, "gb"))
        ipc = LINK_GAMEBOY_IPC;
    else if (strcmp(a.link, "cable") != 0) {
        Report("error unknown link %s", a.link);
        return 2;
    }
    if (a.ns)
        SetLinkNamespace(a.ns);

    std::string error;
    if (!LoadGame(a, error)) {
        Report("error %s", error.c_str());
        return 1;
    }
    if (g_gb != (ipc == LINK_GAMEBOY_IPC)) {
        Report("error %s", g_gb ? "a Game Boy game links over the Game Boy link cable"
                                : "a Game Boy Advance game does not link over the Game Boy link cable");
        return 1;
    }

    // ---- Wait for the player ----
    sf::TcpListener listener;
    sf::IpAddress bind_ip{ 0 };
    if (strcmp(a.bind, "*") != 0) {
        auto resolved = sf::IpAddress::resolve(a.bind);
        if (!resolved) {
            Report("error Could not resolve the bind address %s", a.bind);
            return 1;
        }
        bind_ip = *resolved;
    }
    if (listener.listen((unsigned short)a.port, bind_ip) != sf::Socket::Status::Done) {
        Report("error Failed to start the link server on port %u", a.port);
        return 1;
    }
    link_upnp::SetEnabled(a.upnp);
    link_upnp::OnServerListening((uint16_t)a.port, a.bind);
    Report("listening %u", a.port);

    sf::TcpSocket socket;
    uint32_t sample_rate = 44100;
    bool lockstep = false;
    SaveUse save = kSaveNone;
    for (;;) {
        if (InputClosed()) {
            link_upnp::OnServerClosed();
            return 0;
        }
        sf::SocketSelector selector;
        selector.add(listener);
        if (!selector.wait(sf::milliseconds(100)))
            continue;
        if (listener.accept(socket) != sf::Socket::Status::Done)
            continue;
        const int one = 1;
        setsockopt(socket.getNativeHandle(), IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));
        const uint8_t port = ipc == LINK_RFU_IPC ? link_banner::kWireless
            : ipc == LINK_GAMEBOY_IPC              ? link_banner::kGameBoy
                                                   : link_banner::kCable;
        if (Handshake(socket, port, sample_rate, lockstep, save))
            break;
        socket.disconnect();
    }
    listener.close();
    link_upnp::OnServerClosed();

    if (sample_rate >= 8000 && sample_rate <= 192000) {
        if (g_gb)
            CurrentGB().gbSoundSetSampleRate((long)sample_rate);
        else
            soundSetSampleRate((long)sample_rate);
    }

    // ---- Join the server's game ----
    if (InitLink(ipc) != LINK_OK) {
        Report("error Could not join the server's game on the IPC link");
        return 1;
    }
    if (g_gb) {
        gbInitLink();
        CurrentGB().gbSerialFunction = gbStartLink;
    }
    {
        const auto remote = socket.getRemoteAddress();
        Report("connected %s", remote ? remote->toString().c_str() : "the other player");
    }

    // ---- Play ----
    Outgoing out;
    std::vector<uint16_t> screen, previous((size_t)g_width * g_height, 0);
    std::vector<uint8_t> delta(screen.size() * 2);
    std::vector<uint8_t> packed;
    const double frame_seconds = g_gb ? 70224.0 / 4194304.0 : 280896.0 / 16777216.0;
    auto next_frame = std::chrono::steady_clock::now();
    uint32_t frame_number = 0;
    int steps = 0;
    std::string closed;
    socket.setBlocking(false);

    for (;;) {
        if (InputClosed()) {
            closed = "The server closed the link.";
            break;
        }

        // What the player sent.
        bool gone = false;
        for (;;) {
            sf::Packet packet;
            const sf::Socket::Status st = socket.receive(packet);
            if (st == sf::Socket::Status::Done) {
                uint8_t type = 0;
                packet >> type;
                if (type == kButtons) {
                    packet >> g_buttons;
                    g_buttons &= kButtonMask;
                } else if (type == kStep) {
                    packet >> g_buttons;
                    g_buttons &= kButtonMask;
                    steps++;
                    break; // one frame for each step, with its buttons
                } else if (type == kPeek) {
                    uint32_t address = 0;
                    uint16_t length = 0;
                    packet >> address >> length;
                    sf::Packet reply;
                    const uint8_t* m = length <= kMaxPeek ? MemoryAt(address, length) : nullptr;
                    reply << (uint8_t)kPeekReply << address << (uint16_t)(m ? length : 0);
                    if (m)
                        reply.append(m, length);
                    out.Queue(reply);
                } else if (type == kQuit) {
                    closed = "The other player left.";
                    gone = true;
                    break;
                }
                continue;
            }
            if (st == sf::Socket::Status::Disconnected || st == sf::Socket::Status::Error) {
                closed = "The other player disconnected.";
                gone = true;
            }
            break;
        }
        if (gone)
            break;
        if (!out.Flush(socket, lockstep)) {
            closed = "The other player disconnected.";
            break;
        }

        if (lockstep) {
            if (steps == 0) {
                sf::SocketSelector selector;
                selector.add(socket);
                (void)selector.wait(sf::milliseconds(20));
                continue;
            }
            steps--;
        } else {
            // In step with the clock, at the console's own rate.
            const auto now = std::chrono::steady_clock::now();
            if (now < next_frame) {
                const auto left = next_frame - now;
                if (left > std::chrono::milliseconds(2)) {
                    sf::SocketSelector selector;
                    selector.add(socket);
                    (void)selector.wait(sf::microseconds(
                        (int64_t)std::chrono::duration_cast<std::chrono::microseconds>(left).count() - 1000));
                    continue;
                }
                std::this_thread::sleep_for(left);
            }
            next_frame += std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                std::chrono::duration<double>(frame_seconds));
            if (next_frame < std::chrono::steady_clock::now() - std::chrono::milliseconds(250))
                next_frame = std::chrono::steady_clock::now();
        }

        g_sound.clear();
        const auto frame_start = std::chrono::steady_clock::now();
        RunFrame();
        frame_number++;
        const auto frame_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - frame_start).count();
        if (frame_ms > 1000)
            fprintf(stderr, "vbam-link-host: frame %u took %lld ms\n", (unsigned)frame_number,
                (long long)frame_ms);

        // The battery save, a while after the game last wrote it, so that
        // it is whole.
        if (SaveUpdateCounter() > SYSTEM_SAVE_NOT_UPDATED
            && --SaveUpdateCounter() <= SYSTEM_SAVE_NOT_UPDATED && save == kSaveUsed)
            QueueSave(out);

        // Too much still on its way: this frame's picture would only add to
        // the delay.
        if (!lockstep && out.pending() > kMaxQueued)
            continue;

        CopyScreen(screen);
        delta.resize(screen.size() * 2);
        for (size_t i = 0; i < screen.size(); i++) {
            const uint16_t d = screen[i] ^ previous[i];
            delta[2 * i] = (uint8_t)(d & 0xff);
            delta[2 * i + 1] = (uint8_t)(d >> 8);
        }
        previous = screen;
        uLongf packed_size = compressBound((uLong)delta.size());
        packed.resize(packed_size);
        if (compress2(packed.data(), &packed_size, delta.data(), (uLong)delta.size(), 1) != Z_OK) {
            closed = "Could not compress a frame.";
            break;
        }
        sf::Packet frame;
        frame << (uint8_t)kFrame << frame_number << (uint8_t)kDeltaDeflate << (uint32_t)packed_size
              << (uint32_t)g_sound.size();
        frame.append(packed.data(), packed_size);
        if (!g_sound.empty())
            frame.append(g_sound.data(), g_sound.size());
        out.Queue(frame);
        if (!out.Flush(socket, lockstep)) {
            closed = "The other player disconnected.";
            break;
        }
    }

    {
        if (SaveUpdateCounter() > SYSTEM_SAVE_NOT_UPDATED && save == kSaveUsed)
            QueueSave(out);
        sf::Packet bye;
        bye << (uint8_t)kGoodbye << closed;
        out.Queue(bye);
        if (out.Flush(socket, true)) {
            // Let the player take it all and close: closing with something
            // of the player's unread could discard it.
#if defined(_WIN32)
            shutdown(socket.getNativeHandle(), SD_SEND);
#else
            shutdown(socket.getNativeHandle(), SHUT_WR);
#endif
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            sf::SocketSelector selector;
            selector.add(socket);
            while (std::chrono::steady_clock::now() < until) {
                if (!selector.wait(sf::milliseconds(50)))
                    continue;
                sf::Packet rest;
                const sf::Socket::Status st = socket.receive(rest);
                if (st == sf::Socket::Status::Disconnected || st == sf::Socket::Status::Error)
                    break;
            }
        }
    }
    socket.disconnect();
    CloseLink();
    Report("closed %s", closed.c_str());
    return 0;
}
