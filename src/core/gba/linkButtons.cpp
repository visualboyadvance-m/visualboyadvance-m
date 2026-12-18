// Button press link mode: the client, and the server's helper process
// (linkButtons.h; the wire format is in doc/link-protocol.md).

#include "core/gba/linkButtons.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#include <zlib.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>
#elif !defined(macintosh)
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

#include "../../../third_party/sfml/include/SFML/Network.hpp"

#include "core/base/message.h"
#include "core/base/sound_driver.h"
#include "core/base/system.h"
#include "core/gb/gb.h"
#include "core/gb/gbGlobals.h"
#include "core/gba/gba.h"
#include "core/gba/gbaEeprom.h"
#include "core/gba/gbaFlash.h"
#include "core/gba/gbaGlobals.h"
#include "core/gba/gbaLink.h"
#include "core/gba/gbaSound.h"
#include "core/gba/internal/linkButtonsInternal.h"
#include "core/gba/linkUpnp.h"

#if defined(ENABLE_NLS)
#include <libintl.h>
#define _(String) gettext(String)
#else
#define _(String) (String)
#endif
#define N_(String) (String)

// gbaSound.cpp's: where the cores' sound goes.
extern std::unique_ptr<SoundDriver> soundDriver;

namespace link_buttons {

std::string GameId()
{
    // One game is loaded at a time, of either console.
    GB* gb = gbCurrent();
    if (gb && gb->gbRom)
        return "GB " + std::string((const char*)gb->gbRom + 0x134, 16);
    GBA* gba = gbaCurrent();
    if (gba && gba->g_rom)
        return "GBA " + std::string((const char*)gba->g_rom + 0xa0, 16);
    return std::string();
}

std::vector<uint8_t> GetBattery()
{
    GB* gb = gbCurrent();
    if (gb && gb->gbRom)
        return gb->gbGetBattery();
    GBA* gba = gbaCurrent();
    if (!gba || !gba->g_rom)
        return {};
    const int type = gba->saveType;
    if (gba->eepromInUse || type == GBA_SAVE_EEPROM || type == GBA_SAVE_EEPROM_SENSOR) {
        // Until the game has used it the EEPROM's size is a guess: send all
        // of it if there is anything past the smaller size.
        int size = gba->eepromSize;
        for (int i = SIZE_EEPROM_512; !gba->eepromInUse && i < SIZE_EEPROM_8K; i++) {
            if (gba->eepromData[i] != 0xff)
                size = SIZE_EEPROM_8K;
        }
        return std::vector<uint8_t>(gba->eepromData, gba->eepromData + size);
    }
    if (type == GBA_SAVE_FLASH)
        return std::vector<uint8_t>(gba->flashSaveMemory, gba->flashSaveMemory + gba->g_flashSize);
    if (type == GBA_SAVE_SRAM)
        return std::vector<uint8_t>(gba->flashSaveMemory, gba->flashSaveMemory + SIZE_SRAM);
    return {};
}

bool SetBattery(const std::vector<uint8_t>& battery, bool in_use)
{
    GB* gb = gbCurrent();
    if (gb && gb->gbRom)
        return gb->gbSetBattery(battery);
    GBA* gba = gbaCurrent();
    if (!gba || !gba->g_rom)
        return false;
    // The size says what kind of memory it is, as it does for a battery file.
    const int size = (int)battery.size();
    int type = gba->saveType;
    switch (size) {
    case SIZE_EEPROM_512:
    case SIZE_EEPROM_8K:
        if (type != GBA_SAVE_EEPROM_SENSOR)
            type = GBA_SAVE_EEPROM;
        gba->eepromSetSize(size);
        memset(gba->eepromData, 0xff, SIZE_EEPROM_8K);
        memcpy(gba->eepromData, battery.data(), battery.size());
        if (in_use)
            gba->eepromInUse = true;
        break;
    case SIZE_SRAM:
        type = GBA_SAVE_SRAM;
        memcpy(gba->flashSaveMemory, battery.data(), battery.size());
        break;
    case SIZE_FLASH512:
    case SIZE_FLASH1M:
        type = GBA_SAVE_FLASH;
        // Before the data: it copies one half over the other.
        gba->flashSetSize(size);
        memcpy(gba->flashSaveMemory, battery.data(), battery.size());
        break;
    default:
        return false;
    }
    gba->SetSaveType(type);
    return true;
}

void WriteSave(sf::Packet& packet, const std::vector<uint8_t>& battery)
{
    uLongf packed_size = compressBound((uLong)battery.size());
    std::vector<uint8_t> packed(packed_size);
    if (battery.empty() || battery.size() > kMaxSave
        || compress2(packed.data(), &packed_size, battery.data(), (uLong)battery.size(),
               Z_DEFAULT_COMPRESSION) != Z_OK) {
        packet << (uint32_t)0 << (uint32_t)0;
        return;
    }
    packet << (uint32_t)battery.size() << (uint32_t)packed_size;
    packet.append(packed.data(), packed_size);
}

bool ReadSave(sf::Packet& packet, std::vector<uint8_t>& battery)
{
    battery.clear();
    uint32_t size = 0, packed_size = 0;
    packet >> size >> packed_size;
    const size_t at = packet.getReadPosition();
    if (!packet || size > kMaxSave || packed_size > packet.getDataSize() - at)
        return false;
    if (size == 0)
        return true;
    battery.resize(size);
    uLongf got = size;
    if (uncompress(battery.data(), &got, (const uint8_t*)packet.getData() + at, (uLong)packed_size) != Z_OK
        || got != size) {
        battery.clear();
        return false;
    }
    return true;
}

}  // namespace link_buttons

namespace {

using namespace link_buttons;

// ---- The client ------------------------------------------------------------

// A frame from the server, decoded.
struct ClientFrame {
    std::vector<uint16_t> pixels;
    std::vector<uint8_t> sound;
};

struct Client {
    sf::TcpSocket* socket = nullptr;
    bool active = false;
    bool gone = false;
    bool lockstep_wanted = false;
    bool lockstep = false;
    bool leaving = false; // saying goodbye: what the server says is not news
    // The game loaded here, whose save the server's game runs on.
    std::string game;
    Platform platform = kGba;
    int width = 0;
    int height = 0;
    // The last frame received: the next one is XORed with it.
    std::vector<uint16_t> previous;
    // The picture on the screen.
    std::vector<uint16_t> shown;
    std::deque<ClientFrame> queue;
    // Sound not yet given to the driver: it takes whole frames of it.
    std::vector<uint8_t> sound;
    uint32_t buttons_sent = 0xffffffff;
    // A peek's answer.
    bool peek_answered = false;
    std::vector<uint8_t> peek;
};

Client client;

// The game whose save the session changed: to be restarted once the link is
// closed. Empty: none.
std::string restart_game;

void ClientLost(const char* why)
{
    if (client.gone)
        return;
    client.gone = true;
    if (!client.leaving)
        systemScreenMessage(why);
}

// The save as the server's game has just written it: into the game loaded
// here, for the frontend to write to its battery file.
void ClientTakeSave(sf::Packet& packet)
{
    std::vector<uint8_t> battery;
    if (!ReadSave(packet, battery) || battery.empty()) {
        ClientLost(_("Invalid link server response."));
        return;
    }
    if (GameId() != client.game || !SetBattery(battery, true))
        return;
    // At the frontend's next look, rather than the usual while after.
    if (GB* gb = gbCurrent(); gb && gb->gbRom)
        gb->systemSaveUpdateCounter = SYSTEM_SAVE_NOT_UPDATED + 1;
    else if (GBA* gba = gbaCurrent())
        gba->systemSaveUpdateCounter = SYSTEM_SAVE_NOT_UPDATED + 1;
    restart_game = client.game;
}

bool ClientSend(sf::Packet& packet)
{
    if (!client.socket || client.gone)
        return false;
    client.socket->setBlocking(true);
    const sf::Socket::Status st = client.socket->send(packet);
    client.socket->setBlocking(false);
    if (st != sf::Socket::Status::Done) {
        ClientLost(_("Server disconnected."));
        return false;
    }
    return true;
}

uint16_t ReadLe16(const uint8_t* p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

// One message from the server, taken in.
void ClientTake(sf::Packet& packet)
{
    uint8_t type = 0;
    packet >> type;
    if (type == kFrame) {
        uint32_t number = 0, picture = 0, sound = 0;
        uint8_t encoding = 0;
        packet >> number >> encoding >> picture >> sound;
        const size_t at = packet.getReadPosition();
        if (!packet || encoding != kDeltaDeflate || at + picture + sound > packet.getDataSize()) {
            ClientLost(_("Invalid link server response."));
            return;
        }
        const uint8_t* data = (const uint8_t*)packet.getData() + at;
        const size_t pixels = (size_t)client.width * client.height;
        std::vector<uint8_t> raw(pixels * 2);
        uLongf raw_size = (uLongf)raw.size();
        if (uncompress(raw.data(), &raw_size, data, (uLong)picture) != Z_OK
            || raw_size != raw.size()) {
            ClientLost(_("Invalid link server response."));
            return;
        }
        ClientFrame frame;
        frame.pixels.resize(pixels);
        for (size_t i = 0; i < pixels; i++) {
            client.previous[i] ^= ReadLe16(&raw[2 * i]);
            frame.pixels[i] = client.previous[i];
        }
        frame.sound.assign(data + picture, data + picture + sound);
        client.queue.push_back(std::move(frame));
    } else if (type == kPeekReply) {
        uint32_t address = 0;
        uint16_t length = 0;
        packet >> address >> length;
        const size_t at = packet.getReadPosition();
        client.peek.clear();
        if (packet && at + length <= packet.getDataSize()) {
            const uint8_t* data = (const uint8_t*)packet.getData() + at;
            client.peek.assign(data, data + length);
        }
        client.peek_answered = true;
    } else if (type == kSave) {
        ClientTakeSave(packet);
    } else if (type == kGoodbye) {
        std::string why;
        packet >> why;
        ClientLost(why.empty() ? _("Server disconnected.") : why.c_str());
    }
}

// Takes in what the server has sent; waits up to wait_ms for something when
// nothing has come.
void ClientPump(int wait_ms)
{
    if (!client.socket || client.gone)
        return;
    if (wait_ms > 0) {
        sf::SocketSelector selector;
        selector.add(*client.socket);
        if (!selector.wait(sf::milliseconds(wait_ms)))
            return;
    }
    client.socket->setBlocking(false);
    for (;;) {
        sf::Packet packet;
        const sf::Socket::Status st = client.socket->receive(packet);
        if (st == sf::Socket::Status::Done) {
            ClientTake(packet);
            if (client.gone)
                return;
            continue;
        }
        if (st == sf::Socket::Status::Disconnected || st == sf::Socket::Status::Error)
            ClientLost(_("Server disconnected."));
        return;
    }
}

// Waits for the next frame, or a peek's answer, for up to timeout_ms.
bool ClientWait(bool for_peek, int timeout_ms)
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
        ClientPump(0);
        if (client.gone)
            return false;
        if (for_peek ? client.peek_answered : !client.queue.empty())
            return true;
        const auto now = std::chrono::steady_clock::now();
        if (now >= until)
            return false;
        const int left = (int)std::chrono::duration_cast<std::chrono::milliseconds>(until - now).count();
        ClientPump(left < 50 ? (left > 0 ? left : 1) : 50);
        if (for_peek ? client.peek_answered : !client.queue.empty())
            return true;
    }
}

// The picture, into the emulator's frame buffer, which the frontend shows,
// in the layout that core writes it in (gb: the Game Boy's): the server's
// console's screen in the middle of this one's, and what does not fit left
// out.
void ClientDraw(Emulator& emu, bool gb)
{
    uint8_t* const g_pix = emu.g_pix;
    if (!g_pix || client.shown.empty())
        return;
    GB* gbo = gb ? static_cast<GB*>(&emu) : nullptr;
    const int screen_w = gb ? 160 : 240;
    const int screen_h = gb ? 144 : 160;
    const int w = client.width < screen_w ? client.width : screen_w;
    const int h = client.height < screen_h ? client.height : screen_h;
    const int dst_x = (screen_w - w) / 2;
    const int dst_y = (screen_h - h) / 2;
    const int src_x = (client.width - w) / 2;
    const int src_y = (client.height - h) / 2;
    for (int y = 0; y < h; y++) {
        const uint16_t* src = &client.shown[(size_t)(src_y + y) * client.width + src_x];
        const int line = dst_y + y;
        switch (systemColorDepth) {
        case 8: {
            uint8_t* dest = gb
                ? g_pix + (gbo->gbBorderLineSkip + 4) * (line + gbo->gbBorderRowSkip + 1) + gbo->gbBorderColumnSkip
                : g_pix + 244 * (line + 1);
            dest += dst_x;
            for (int x = 0; x < w; x++)
                dest[x] = systemColorMap8[src[x]];
        } break;
        case 16: {
            uint16_t* dest = gb
                ? (uint16_t*)g_pix + (gbo->gbBorderLineSkip + 2) * (line + gbo->gbBorderRowSkip + 1) + gbo->gbBorderColumnSkip
                : (uint16_t*)g_pix + 242 * (line + 1);
            dest += dst_x;
            for (int x = 0; x < w; x++)
                dest[x] = systemColorMap16[src[x]];
        } break;
        case 24: {
            uint8_t* dest = gb
                ? g_pix + (gbo->gbBorderLineSkip * 3) * (line + gbo->gbBorderRowSkip + 1) + gbo->gbBorderColumnSkip * 3
                : g_pix + (240 * 3) * (line + 1);
            dest += 3 * dst_x;
            for (int x = 0; x < w; x++) {
                const uint32_t color = systemColorMap32[src[x]];
                *dest++ = (uint8_t)(color & 0xff);
                *dest++ = (uint8_t)((color >> 8) & 0xff);
                *dest++ = (uint8_t)((color >> 16) & 0xff);
            }
        } break;
        case 32: {
            uint32_t* dest = gb
                ? (uint32_t*)g_pix + (gbo->gbBorderLineSkip + 1) * (line + gbo->gbBorderRowSkip + 1) + gbo->gbBorderColumnSkip
                : (uint32_t*)g_pix + 241 * (line + 1);
            dest += dst_x;
            for (int x = 0; x < w; x++)
                dest[x] = systemColorMap32[src[x]];
        } break;
        }
    }
}

// The sound, to the driver: a frame of it at a time, as the cores give it
// (flush_samples in gbaSound.cpp), since some drivers ignore the length.
void ClientPlay(const std::vector<uint8_t>& sound)
{
    client.sound.insert(client.sound.end(), sound.begin(), sound.end());
    const size_t chunk = (size_t)(soundGetSampleRate() / 60) * 4;
    if (chunk == 0)
        return;
    // A long stall on the server's side must not turn into a long delay
    // here: keep at most a few frames of it.
    if (client.sound.size() > 8 * chunk)
        client.sound.erase(client.sound.begin(),
            client.sound.begin() + (client.sound.size() - 4 * chunk) / 4 * 4);
    std::vector<uint16_t> wave(chunk / 2);
    while (client.sound.size() >= chunk) {
        for (size_t i = 0; i < wave.size(); i++)
            wave[i] = ReadLe16(&client.sound[2 * i]);
        client.sound.erase(client.sound.begin(), client.sound.begin() + chunk);
        if (!soundDriver)
            continue;
        if (soundPaused)
            soundResume();
        soundDriver->write(wave.data(), (int)chunk);
        systemOnWriteDataToSoundBuffer(wave.data(), (int)chunk);
    }
}

// Shows the oldest frame waiting.
void ClientShowNext()
{
    if (client.queue.empty())
        return;
    ClientFrame frame = std::move(client.queue.front());
    client.queue.pop_front();
    client.shown = std::move(frame.pixels);
    ClientPlay(frame.sound);
}

void ClientPresent(Emulator& emu, bool gb)
{
    ClientDraw(emu, gb);
    emu.host()->Frame();
    emu.host()->DrawScreen();
}

// ---- The server's helper ---------------------------------------------------

struct Helper {
#if defined(_WIN32)
    HANDLE process = nullptr;
    HANDLE job = nullptr;
    HANDLE out = nullptr; // its stdout, which we read
    HANDLE in = nullptr;  // its stdin, which we write
#elif !defined(macintosh)
    pid_t pid = 0;
    int out = -1;
    int in = -1;
#endif
    std::string partial; // a status line not yet whole
    bool running = false;
};

LinkButtonsHostConfig server_config;
bool server_enabled = false;
bool server_pending = false;
bool server_namespace = false; // SetLinkNamespace is ours
Helper helper;

#if defined(_WIN32)
std::wstring Widen(const std::string& s)
{
    if (s.empty())
        return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

// One argument as CommandLineToArgvW reads it back.
void AppendQuoted(std::wstring& cmd, const std::wstring& arg)
{
    if (!cmd.empty())
        cmd += L' ';
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        cmd += arg;
        return;
    }
    cmd += L'"';
    for (size_t i = 0;; i++) {
        size_t backslashes = 0;
        while (i < arg.size() && arg[i] == L'\\') {
            i++;
            backslashes++;
        }
        if (i == arg.size()) {
            cmd.append(backslashes * 2, L'\\');
            break;
        }
        if (arg[i] == L'"') {
            cmd.append(backslashes * 2 + 1, L'\\');
            cmd += L'"';
        } else {
            cmd.append(backslashes, L'\\');
            cmd += arg[i];
        }
    }
    cmd += L'"';
}
#endif

bool HelperStart(const std::vector<std::string>& args, std::string& error)
{
#if defined(_WIN32)
    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE out_read = nullptr, out_write = nullptr, in_read = nullptr, in_write = nullptr;
    if (!CreatePipe(&out_read, &out_write, &sa, 0)) {
        error = "CreatePipe failed";
        return false;
    }
    if (!CreatePipe(&in_read, &in_write, &sa, 0)) {
        CloseHandle(out_read);
        CloseHandle(out_write);
        error = "CreatePipe failed";
        return false;
    }
    SetHandleInformation(out_read, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(in_write, HANDLE_FLAG_INHERIT, 0);

    std::wstring cmd;
    for (const std::string& a : args)
        AppendQuoted(cmd, Widen(a));

    STARTUPINFOW si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in_read;
    si.hStdOutput = out_write;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));
    const std::wstring exe = Widen(args[0]);
    const BOOL ok = CreateProcessW(exe.c_str(), &cmd[0], nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi);
    CloseHandle(out_write);
    CloseHandle(in_read);
    if (!ok) {
        char buf[64];
        snprintf(buf, sizeof(buf), "error %lu", (unsigned long)GetLastError());
        error = buf;
        CloseHandle(out_read);
        CloseHandle(in_write);
        return false;
    }
    // The helper goes when this process does, however it goes.
    helper.job = CreateJobObjectW(nullptr, nullptr);
    if (helper.job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim;
        memset(&lim, 0, sizeof(lim));
        lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(helper.job, JobObjectExtendedLimitInformation, &lim, sizeof(lim));
        AssignProcessToJobObject(helper.job, pi.hProcess);
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    helper.process = pi.hProcess;
    helper.out = out_read;
    helper.in = in_write;
    helper.running = true;
    return true;
#elif defined(macintosh)
    (void)args;
    error = "not available";
    return false;
#else
    int out[2], in[2];
    if (pipe(out) != 0) {
        error = strerror(errno);
        return false;
    }
    if (pipe(in) != 0) {
        error = strerror(errno);
        close(out[0]);
        close(out[1]);
        return false;
    }
    fcntl(out[0], F_SETFD, FD_CLOEXEC);
    fcntl(in[1], F_SETFD, FD_CLOEXEC);
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, in[0], 0);
    posix_spawn_file_actions_adddup2(&actions, out[1], 1);
    posix_spawn_file_actions_addclose(&actions, in[0]);
    posix_spawn_file_actions_addclose(&actions, out[1]);
    std::vector<char*> argv;
    for (const std::string& a : args)
        argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    pid_t pid = 0;
    const int rc = posix_spawn(&pid, args[0].c_str(), &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    close(in[0]);
    close(out[1]);
    if (rc != 0) {
        error = strerror(rc);
        close(out[0]);
        close(in[1]);
        return false;
    }
    fcntl(out[0], F_SETFL, fcntl(out[0], F_GETFL) | O_NONBLOCK);
    // A helper that has gone must not take this process with it.
    signal(SIGPIPE, SIG_IGN);
    helper.pid = pid;
    helper.out = out[0];
    helper.in = in[1];
    helper.running = true;
    return true;
#endif
}

// The helper's next whole status line, if one has come; false with none.
// exited says whether the helper is gone (and nothing more will come).
bool HelperLine(std::string& line, bool& exited)
{
    exited = false;
    for (;;) {
        const size_t nl = helper.partial.find('\n');
        if (nl != std::string::npos) {
            line = helper.partial.substr(0, nl);
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            helper.partial.erase(0, nl + 1);
            return true;
        }
        if (!helper.running) {
            exited = true;
            return false;
        }
        char buf[512];
#if defined(_WIN32)
        DWORD avail = 0;
        if (!PeekNamedPipe(helper.out, nullptr, 0, nullptr, &avail, nullptr)) {
            helper.running = false;
            continue;
        }
        if (avail == 0) {
            if (WaitForSingleObject(helper.process, 0) == WAIT_OBJECT_0) {
                // Gone: whatever it wrote last is in the pipe already.
                if (PeekNamedPipe(helper.out, nullptr, 0, nullptr, &avail, nullptr) && avail)
                    continue;
                helper.running = false;
                continue;
            }
            return false;
        }
        DWORD got = 0;
        if (!ReadFile(helper.out, buf, avail < sizeof(buf) ? avail : (DWORD)sizeof(buf), &got, nullptr)
            || got == 0) {
            helper.running = false;
            continue;
        }
        helper.partial.append(buf, got);
#elif defined(macintosh)
        helper.running = false;
#else
        const ssize_t got = read(helper.out, buf, sizeof(buf));
        if (got > 0) {
            helper.partial.append(buf, (size_t)got);
        } else if (got == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
            helper.running = false;
        } else {
            return false;
        }
#endif
    }
}

// Tells the helper to finish (it saves the game) by closing its input, waits
// for it a while, and ends it if it does not go.
void HelperStop()
{
#if defined(_WIN32)
    if (helper.in) {
        CloseHandle(helper.in);
        helper.in = nullptr;
    }
    if (helper.process) {
        if (WaitForSingleObject(helper.process, 5000) != WAIT_OBJECT_0)
            TerminateProcess(helper.process, 1);
        CloseHandle(helper.process);
        helper.process = nullptr;
    }
    if (helper.out) {
        CloseHandle(helper.out);
        helper.out = nullptr;
    }
    if (helper.job) {
        CloseHandle(helper.job);
        helper.job = nullptr;
    }
#elif !defined(macintosh)
    if (helper.in >= 0) {
        close(helper.in);
        helper.in = -1;
    }
    if (helper.pid > 0) {
        int status = 0;
        bool reaped = false;
        for (int i = 0; i < 500 && !reaped; i++) {
            if (waitpid(helper.pid, &status, WNOHANG) == helper.pid)
                reaped = true;
            else
                usleep(10000);
        }
        if (!reaped) {
            kill(helper.pid, SIGKILL);
            waitpid(helper.pid, &status, 0);
        }
        helper.pid = 0;
    }
    if (helper.out >= 0) {
        close(helper.out);
        helper.out = -1;
    }
#endif
    helper.running = false;
    helper.partial.clear();
}

const char* LinkArgFor(LinkMode mode)
{
    switch (mode) {
    case LINK_RFU_SOCKET:
        return "rfu";
    case LINK_GAMEBOY_SOCKET:
        return "gb";
    default:
        return "cable";
    }
}

int ProcessId()
{
#if defined(_WIN32)
    return (int)GetCurrentProcessId();
#elif defined(macintosh)
    return 1;
#else
    return (int)getpid();
#endif
}

}  // namespace

// ---- The client's interface ------------------------------------------------

void SetLinkButtonsClientLockstep(bool lockstep)
{
    client.lockstep_wanted = lockstep;
}

void LinkButtonsClientHello(sf::Packet& hello)
{
    client.game = GameId();
    restart_game.clear();
    hello << (uint32_t)soundGetSampleRate() << (uint8_t)(client.lockstep_wanted ? 1 : 0)
          << client.game;
    WriteSave(hello, GetBattery());
}

bool LinkButtonsClientBegin(sf::TcpSocket* socket, sf::Packet& ready, char* message, size_t size)
{
    uint8_t platform = 0, save = 0;
    uint16_t width = 0, height = 0;
    ready >> platform >> width >> height >> save;
    if (!ready || platform > kGb || width == 0 || height == 0 || width > 1024 || height > 1024) {
        snprintf(message, size, N_("Invalid link server response."));
        return false;
    }
    const bool lockstep = client.lockstep_wanted;
    const std::string game = client.game;
    client = Client();
    client.game = game;
    client.lockstep = lockstep;
    client.socket = socket;
    client.platform = (Platform)platform;
    client.width = width;
    client.height = height;
    client.previous.assign((size_t)width * height, 0);
    client.shown.assign((size_t)width * height, 0);
    client.active = true;
    socket->setBlocking(false);
    if (save == kSaveOtherGame)
        snprintf(message, size, N_("Connected in button press mode. The server runs another game than the one loaded here: it starts without your save."));
    else
        snprintf(message, size, N_("Connected in button press mode: the game runs on the server."));
    return true;
}

bool LinkButtonsClientActive()
{
    return client.active;
}

void LinkButtonsClientFrame(Emulator& emu, bool gb)
{
    if (!client.active)
        return;
    if (!client.gone && GameId() != client.game) {
        // The save the server sends back would have no game to go to.
        sf::Packet packet;
        packet << (uint8_t)kQuit;
        (void)ClientSend(packet);
        ClientLost(_("Another game was loaded: the link is closed."));
    }
    // The cores' own frames call this, for the frontend to write the save.
    if (emu.systemSaveUpdateCounter > SYSTEM_SAVE_NOT_UPDATED)
        emu.host()->TenFrames();
    uint32_t buttons = 0;
    if (emu.host()->ReadJoypads())
        buttons = emu.host()->ReadJoypad(-1) & kButtonMask;
    if (buttons != client.buttons_sent) {
        sf::Packet packet;
        packet << (uint8_t)kButtons << buttons;
        if (ClientSend(packet))
            client.buttons_sent = buttons;
    }
    ClientPump(0);
    // A frame is due about now: wait for it a little, rather than show the
    // last one again for every small delay.
    if (client.queue.empty() && !client.gone)
        ClientWait(false, 12);
    // Stay close behind the server: frames that piled up (the frontend was
    // held up) are not all shown, but their sound is played.
    while (client.queue.size() > 2) {
        ClientPlay(client.queue.front().sound);
        client.queue.pop_front();
    }
    ClientShowNext();
    ClientPresent(emu, gb);
}

bool LinkButtonsClientPoll()
{
    return !client.gone;
}

void LinkButtonsClientEnd()
{
    if (!client.active)
        return;
    if (!client.gone) {
        sf::Packet packet;
        packet << (uint8_t)kQuit;
        client.leaving = true;
        // The server answers with the save, if the game wrote it and it has
        // not been sent yet, and a goodbye.
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        if (ClientSend(packet)) {
            while (!client.gone && std::chrono::steady_clock::now() < until) {
                ClientPump(50);
                client.queue.clear();
            }
        }
    }
    client = Client();
}

void LinkButtonsClientRestartGame()
{
    const std::string game = std::move(restart_game);
    restart_game.clear();
    if (game.empty() || !emulating || GameId() != game)
        return;
    // A reset forgets that there is a save to write.
    GB* gb = gbCurrent();
    if (gb && gb->gbRom) {
        const int save_counter = gb->systemSaveUpdateCounter;
        gb->emuReset();
        gb->systemSaveUpdateCounter = save_counter;
    } else if (GBA* gba = gbaCurrent()) {
        const int save_counter = gba->systemSaveUpdateCounter;
        gba->CPUReset();
        gba->systemSaveUpdateCounter = save_counter;
    }
    systemScreenMessage(_("The game restarted with the save from the link."));
}

bool LinkButtonsClientStep(Emulator& emu, uint32_t keys)
{
    if (!client.active || client.gone)
        return false;
    sf::Packet packet;
    packet << (uint8_t)kStep << (uint32_t)(keys & kButtonMask);
    if (!ClientSend(packet))
        return false;
    if (!ClientWait(false, 30000))
        return false;
    ClientShowNext();
    ClientPresent(emu, client.platform == kGb);
    return true;
}

bool LinkButtonsClientPeek(uint32_t address, uint16_t length, uint8_t* out)
{
    if (!client.active || client.gone || length > kMaxPeek)
        return false;
    client.peek_answered = false;
    sf::Packet packet;
    packet << (uint8_t)kPeek << address << length;
    if (!ClientSend(packet) || !ClientWait(true, 30000))
        return false;
    if (client.peek.size() != length)
        return false;
    memcpy(out, client.peek.data(), length);
    return true;
}

// ---- The server's interface ------------------------------------------------

void SetLinkButtonsHost(const LinkButtonsHostConfig* config)
{
    server_enabled = config != nullptr;
    server_config = config ? *config : LinkButtonsHostConfig();
}

bool LinkButtonsServerEnabled()
{
    return server_enabled;
}

LinkMode LinkButtonsIpcMode(LinkMode network_mode)
{
    switch (network_mode) {
    case LINK_CABLE_SOCKET:
        return LINK_CABLE_IPC;
    case LINK_RFU_SOCKET:
        return LINK_RFU_IPC;
    case LINK_GAMEBOY_SOCKET:
        return LINK_GAMEBOY_IPC;
    default:
        return LINK_DISCONNECTED;
    }
}

ConnectionState LinkButtonsServerStart(LinkMode network_mode)
{
    HelperStop();
    server_pending = false;
    if (server_config.helper.empty() || server_config.rom.empty()) {
        systemMessage(0, N_("Button press mode needs the other player's game."));
        return LINK_ERROR;
    }

    // The two games' own link, in a namespace of this session's: no other
    // emulator on this computer joins it.
    char ns[16];
    snprintf(ns, sizeof(ns), "lb%d", ProcessId() % 100000);
    SetLinkNamespace(ns);
    server_namespace = true;
    if (InitLink(LinkButtonsIpcMode(network_mode)) != LINK_OK)
        return LINK_ERROR; // InitLink's CloseLink gave the namespace back

    std::vector<std::string> args;
    args.push_back(server_config.helper);
    args.push_back("--link");
    args.push_back(LinkArgFor(network_mode));
    args.push_back("--rom");
    args.push_back(server_config.rom);
    if (!server_config.patch.empty()) {
        args.push_back("--patch");
        args.push_back(server_config.patch);
    }
    if (!server_config.bios.empty()) {
        args.push_back("--bios");
        args.push_back(server_config.bios);
    }
    args.push_back("--port");
    args.push_back(std::to_string((unsigned)IP_LINK_PORT));
    args.push_back("--bind");
    args.push_back(IP_LINK_BIND_ADDRESS);
    args.push_back("--namespace");
    args.push_back(ns);
    if (!link_upnp::Enabled())
        args.push_back("--no-upnp");

    std::string error;
    if (!HelperStart(args, error)) {
        systemMessage(0, N_("Could not start %s: %s"), server_config.helper.c_str(), error.c_str());
        return LINK_ERROR;
    }
    server_pending = true;
    return LINK_NEEDS_UPDATE;
}

bool LinkButtonsServerPending()
{
    return server_pending;
}

ConnectionState LinkButtonsServerUpdate(char* message, size_t size)
{
    std::string line;
    bool exited = false;
    ConnectionState state = LINK_NEEDS_UPDATE;
    while (state == LINK_NEEDS_UPDATE && HelperLine(line, exited)) {
        if (line.compare(0, 10, "listening ") == 0) {
            snprintf(message, size, N_("Waiting for the other player (button press mode, port %s)..."),
                line.c_str() + 10);
        } else if (line.compare(0, 10, "connected ") == 0) {
            snprintf(message, size, N_("%s connected (button press mode)"), line.c_str() + 10);
            state = LINK_OK;
        } else if (line.compare(0, 6, "error ") == 0) {
            snprintf(message, size, "%s", line.c_str() + 6);
            state = LINK_ERROR;
        }
    }
    if (state == LINK_NEEDS_UPDATE && exited) {
        snprintf(message, size, N_("The button press helper stopped."));
        state = LINK_ERROR;
    }
    if (state == LINK_NEEDS_UPDATE && !message[0])
        snprintf(message, size, N_("Starting the other player's game..."));
    if (state != LINK_NEEDS_UPDATE)
        server_pending = false;
    return state;
}

bool LinkButtonsServerPoll()
{
    if (!helper.running && helper.partial.empty())
        return true;
    std::string line;
    bool exited = false;
    while (HelperLine(line, exited)) {
        if (line.compare(0, 7, "closed ") == 0) {
            systemScreenMessage(line.c_str() + 7);
            return false;
        }
    }
    if (exited) {
        systemScreenMessage(_("The button press helper stopped."));
        return false;
    }
    return true;
}

void LinkButtonsServerStop()
{
    HelperStop();
    server_pending = false;
    if (server_namespace) {
        server_namespace = false;
        SetLinkNamespace(nullptr);
    }
}
