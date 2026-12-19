// Button press link mode: the client, and the server's player 2, which runs
// in a thread (linkButtons.h; the wire format is in doc/link-protocol.md).

#include "core/gba/linkButtons.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <vector>
#if !defined(macintosh)
#include <thread>
#endif

#include <zlib.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>
#elif !defined(macintosh)
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "../../../third_party/sfml/include/SFML/Network.hpp"

#include "core/base/file_util.h"
#include "core/base/message.h"
#include "core/base/patch.h"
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
#include "core/gba/internal/linkBanner.h"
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
    // The frontend's: one game is loaded at a time, of either console.
    return GameId(gbCurrent(), gbaCurrent());
}

std::string GameId(GB* gb, GBA* gba)
{
    if (gb && gb->gbRom)
        return "GB " + std::string((const char*)gb->gbRom + 0x134, 16);
    if (gba && gba->g_rom)
        return "GBA " + std::string((const char*)gba->g_rom + 0xa0, 16);
    return std::string();
}

std::vector<uint8_t> GetBattery()
{
    return GetBattery(gbCurrent(), gbaCurrent());
}

std::vector<uint8_t> GetBattery(GB* gb, GBA* gba)
{
    if (gb && gb->gbRom)
        return gb->gbGetBattery();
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
    return SetBattery(gbCurrent(), gbaCurrent(), battery, in_use);
}

bool SetBattery(GB* gb, GBA* gba, const std::vector<uint8_t>& battery, bool in_use)
{
    if (gb && gb->gbRom)
        return gb->gbSetBattery(battery);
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

// ---- The server's player 2 -------------------------------------------------

// What player 2's thread says of itself, for the server's emulator.
struct PlayerStatus {
    enum State {
        kStarting,
        kListening, // text: the port
        kConnected, // text: the player's address
        kFailed,    // text: why; the thread is done
        kClosed,    // text: why; the thread is done
    };
    State state = kStarting;
    std::string text;
};

#if !defined(macintosh)

// What player 2's emulator asks of its frontend: its buttons come from the
// network, its picture and sound go there, and its messages go to stderr,
// as no one plays it here.
class PlayerHost : public EmulatorHost {
public:
    uint32_t buttons = 0;
    int frames = 0;
    // The sound of the frame being run, 16-bit samples, little-endian.
    std::vector<uint8_t> sound;

    void Log(const char* text) override { fprintf(stderr, "%s", text); }
    void Message(int, const char* text) override { fprintf(stderr, "Player 2: %s\n", text); }
    void ScreenMessage(const char* text) override { fprintf(stderr, "Player 2: %s\n", text); }
    bool ReadJoypads() override { return true; }
    uint32_t ReadJoypad(int) override { return buttons; }
    uint32_t GetClock() override
    {
        return (uint32_t)std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    void Frame() override { ++frames; }
    void OnWriteDataToSoundBuffer(const uint16_t* wave, int length) override
    {
        // length is in bytes.
        for (int i = 0; i < length / 2; i++) {
            sound.push_back((uint8_t)(wave[i] & 0xff));
            sound.push_back((uint8_t)(wave[i] >> 8));
        }
    }
};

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

    // Sends what it can; with wait_ms, keeps at it that long for all of it
    // to go. false once the connection is gone, or the wait ran out.
    bool Flush(sf::TcpSocket& socket, int wait_ms, const std::atomic<bool>& stop)
    {
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
        socket.setBlocking(false);
        while (pending() > 0) {
            size_t n = 0;
            const sf::Socket::Status st = socket.send(bytes.data() + sent, pending(), n);
            sent += n;
            if (st == sf::Socket::Status::Done)
                continue;
            if (st != sf::Socket::Status::Partial && st != sf::Socket::Status::NotReady)
                return false;
            if (wait_ms <= 0)
                return true;
            if (n == 0) {
                // A send that would block: no wait to be had on the socket's
                // room, so in small steps, as long as there is time.
                if (stop || std::chrono::steady_clock::now() >= until)
                    return false;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        bytes.clear();
        sent = 0;
        return true;
    }
};

const size_t kMaxQueued = 512 * 1024;

struct PlayerArgs {
    LinkButtonsHostConfig config;
    LinkMode ipc = LINK_CABLE_IPC;
    std::string ns;
    uint16_t port = 0;
    std::string bind;
};

// Player 2: the other player's game, run in a thread of the server's
// emulator and linked to the server's game over the same-machine link, in
// the link namespace of the session. Its battery save and the buttons come
// from the network, and each frame's picture and sound, and the save when
// the game writes it, go back.
class Player {
public:
    explicit Player(PlayerArgs args)
        : args_(std::move(args))
    {
        thread_ = std::thread([this] { Run(); });
    }

    // Finishes the session (the save goes back to the player) and waits
    // for the thread.
    ~Player()
    {
        stop_ = true;
        if (thread_.joinable())
            thread_.join();
    }

    PlayerStatus Status()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return status_;
    }

private:
    void Report(PlayerStatus::State state, const std::string& text)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        status_.state = state;
        status_.text = text;
    }

    void Run();
    // The session; what ended it, or empty after it failed to start.
    std::string Play();
    bool LoadGame(std::string& error);
    void RunFrame();
    void CopyScreen(std::vector<uint16_t>& out);
    const uint8_t* MemoryAt(uint32_t address, int length);
    void QueueSave(Outgoing& out);
    bool Handshake(sf::TcpSocket& socket, uint8_t port, uint32_t& sample_rate, bool& lockstep,
        SaveUse& save);
    int& SaveUpdateCounter() { return gb_ ? gb_->systemSaveUpdateCounter : gba_->systemSaveUpdateCounter; }

    const PlayerArgs args_;
    std::thread thread_;
    std::atomic<bool> stop_{ false };
    std::mutex mutex_;
    PlayerStatus status_;

    PlayerHost host_;
    GB* gb_ = nullptr;
    GBA* gba_ = nullptr;
    int width_ = 240;
    int height_ = 160;
};

bool Player::LoadGame(std::string& error)
{
    const char* rom = args_.config.rom.c_str();
    const char* patch = args_.config.patch.empty() ? nullptr : args_.config.patch.c_str();
    const IMAGE_TYPE type = utilFindType(rom);
    if (type == IMAGE_GB) {
        gb_ = new GB(&host_);
        gb_->emuIsMain = false;
        gb_->emuRawPicture = true;
        width_ = 160;
        height_ = 144;
        if (!gb_->gbLoadRom(rom)) {
            error = std::string("Cannot load ") + rom;
            return false;
        }
        if (patch)
            gb_->gbApplyPatch(patch);
        gb_->gbGetHardwareType();
        gb_->gbCPUInit(nullptr, false);
        gb_->gbReset();
    } else if (type == IMAGE_GBA) {
        gba_ = new GBA(&host_);
        gba_->emuIsMain = false;
        gba_->emuRawPicture = true;
        const int size = gba_->CPULoadRom(rom);
        if (size == 0) {
            error = std::string("Cannot load ") + rom;
            return false;
        }
        if (patch) {
            // As the frontends do.
            int patched = size;
            applyPatch(patch, &gba_->g_rom, &patched);
            gba_->gbaUpdateRomSize(patched);
        }
        gba_->flashDetectSaveType(size);
        if (coreOptions.saveType == GBA_SAVE_EEPROM)
            gba_->eepromSetSize(SIZE_EEPROM_512);
        gba_->doMirroring(coreOptions.mirroringEnable);
        const std::string& bios = args_.config.bios;
        gba_->CPUInit(bios.c_str(), !bios.empty());
        gba_->CPUReset();
    } else {
        error = args_.config.rom + " is not a Game Boy or Game Boy Advance game";
        return false;
    }
    return true;
}

void Player::RunFrame()
{
    const int before = host_.frames;
    if (gb_) {
        for (int i = 0; i < 4 && host_.frames == before; i++)
            gb_->emuMain(70224);
    } else {
        gba_->emuMain(280896);
    }
    CheckLinkConnection();
}

// The screen, row by row, from the core's 16-bit layout.
void Player::CopyScreen(std::vector<uint16_t>& out)
{
    out.assign((size_t)width_ * height_, 0);
    const uint8_t* pix = gb_ ? gb_->g_pix : gba_->g_pix;
    if (!pix)
        return;
    for (int y = 0; y < height_; y++) {
        const uint16_t* src = gb_
            ? (const uint16_t*)pix + (gb_->gbBorderLineSkip + 2) * (y + gb_->gbBorderRowSkip + 1) + gb_->gbBorderColumnSkip
            : (const uint16_t*)pix + 242 * (y + 1);
        memcpy(&out[(size_t)y * width_], src, 2 * (size_t)width_);
    }
}

const uint8_t* Player::MemoryAt(uint32_t address, int length)
{
    if (gb_) {
        GB& gb = *gb_;
        const uint32_t bank = address >> 16, a = address & 0xffff;
        if (a >= 0xff80 && a + length <= 0xffff)
            return gb.gbMemory ? gb.gbMemory + a : nullptr;
        if (a >= 0xa000 && a + length <= 0xc000) {
            const size_t at = (size_t)bank * 0x2000 + (a - 0xa000);
            return gb.gbRam && at + length <= gb.g_gbCartData.ram_size() ? gb.gbRam + at : nullptr;
        }
        if (a >= 0xc000 && a + length <= 0xd000)
            return gb.gbMemory ? gb.gbMemory + a : nullptr;
        if (a >= 0xd000 && a + length <= 0xe000) {
            if (gb.gbWram)
                return gb.gbWram + bank * 0x1000 + (a - 0xd000);
            return (bank == 1 && gb.gbMemory) ? gb.gbMemory + a : nullptr;
        }
        return nullptr;
    }
    GBA& gba = *gba_;
    if (address >= 0x02000000 && address + length <= 0x02040000 && gba.g_workRAM)
        return gba.g_workRAM + (address - 0x02000000);
    if (address >= 0x03000000 && address + length <= 0x03008000 && gba.g_internalRAM)
        return gba.g_internalRAM + (address - 0x03000000);
    if (address >= 0x04000000 && address + length <= 0x04000400 && gba.g_ioMem)
        return gba.g_ioMem + (address - 0x04000000);
    if (address >= 0x0e000000 && address + length <= 0x0e000000 + (uint32_t)gba.g_flashSize)
        return gba.flashSaveMemory + (address - 0x0e000000);
    return nullptr;
}

// The battery save, to the player, whose own it is.
void Player::QueueSave(Outgoing& out)
{
    const std::vector<uint8_t> battery = GetBattery(gb_, gba_);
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
bool Player::Handshake(sf::TcpSocket& socket, uint8_t port, uint32_t& sample_rate, bool& lockstep,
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
        if (stop_ || waited > std::chrono::seconds(first ? 10 : 60))
            return false;
        if (!selector.wait(sf::milliseconds(100)))
            continue;
        const sf::Socket::Status st = socket.receive(hello);
        if (st == sf::Socket::Status::Done)
            break;
        if (st == sf::Socket::Status::Disconnected || st == sf::Socket::Status::Error)
            return false;
    }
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
    const std::string own = GameId(gb_, gba_);
    if (battery.empty())
        save = game == own ? kSaveNone : kSaveOtherGame;
    else
        save = game == own && SetBattery(gb_, gba_, battery, false) ? kSaveUsed : kSaveOtherGame;

    sf::Packet ready;
    ready << true << false << (uint8_t)(gb_ ? kGb : kGba) << (uint16_t)width_ << (uint16_t)height_
          << (uint8_t)save;
    Outgoing out;
    out.Queue(ready);
    return out.Flush(socket, 10000, stop_);
}

void Player::Run()
{
    // Its link, and its messages, are its own.
    Link* const link = NewButtonsPlayerLink();
    std::string closed;
    {
        LinkScope link_scope(link);
        EmulatorHostScope host_scope(&host_);
        SetLinkNamespace(args_.ns.c_str());

        std::string error;
        if (!LoadGame(error)) {
            Report(PlayerStatus::kFailed, error);
        } else if ((gb_ != nullptr) != (args_.ipc == LINK_GAMEBOY_IPC)) {
            Report(PlayerStatus::kFailed, gb_
                    ? "A Game Boy game links over the Game Boy link cable."
                    : "A Game Boy Advance game does not link over the Game Boy link cable.");
        } else {
            closed = Play();
        }
        CloseLink();
    }
    DeleteLink(link);
    delete gb_;
    delete gba_;
    gb_ = nullptr;
    gba_ = nullptr;
    if (Status().state != PlayerStatus::kFailed)
        Report(PlayerStatus::kClosed, closed);
}

std::string Player::Play()
{
    // ---- Wait for the player ----
    sf::TcpListener listener;
    sf::IpAddress bind_ip{ 0 };
    if (args_.bind != "*") {
        auto resolved = sf::IpAddress::resolve(args_.bind);
        if (!resolved) {
            Report(PlayerStatus::kFailed, "Could not resolve the bind address " + args_.bind);
            return std::string();
        }
        bind_ip = *resolved;
    }
    if (listener.listen(args_.port, bind_ip) != sf::Socket::Status::Done) {
        Report(PlayerStatus::kFailed,
            "Failed to start the link server on port " + std::to_string((unsigned)args_.port));
        return std::string();
    }
    link_upnp::OnServerListening(args_.port, args_.bind);
    Report(PlayerStatus::kListening, std::to_string((unsigned)args_.port));

    sf::TcpSocket socket;
    uint32_t sample_rate = 44100;
    bool lockstep = false;
    SaveUse save = kSaveNone;
    const uint8_t port = args_.ipc == LINK_RFU_IPC ? link_banner::kWireless
        : args_.ipc == LINK_GAMEBOY_IPC            ? link_banner::kGameBoy
                                                   : link_banner::kCable;
    for (;;) {
        if (stop_) {
            link_upnp::OnServerClosed();
            return "The server closed the link.";
        }
        sf::SocketSelector selector;
        selector.add(listener);
        if (!selector.wait(sf::milliseconds(100)))
            continue;
        if (listener.accept(socket) != sf::Socket::Status::Done)
            continue;
        const int one = 1;
        setsockopt(socket.getNativeHandle(), IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));
        if (Handshake(socket, port, sample_rate, lockstep, save))
            break;
        socket.disconnect();
    }
    listener.close();
    link_upnp::OnServerClosed();

    // The sound at the player's rate.
    if (sample_rate >= 8000 && sample_rate <= 192000)
        (gb_ ? (Emulator*)gb_ : (Emulator*)gba_)->emuSampleRate = (long)sample_rate;

    // ---- Join the server's game ----
    if (InitLink(args_.ipc) != LINK_OK) {
        Report(PlayerStatus::kFailed, "Could not join the server's game on the same-machine link.");
        return std::string();
    }
    if (gb_) {
        gbInitLink();
        gb_->gbSerialFunction = gbStartLink;
    }
    {
        const auto remote = socket.getRemoteAddress();
        Report(PlayerStatus::kConnected, remote ? remote->toString() : "The other player");
    }

    // ---- Play ----
    Outgoing out;
    std::vector<uint16_t> screen, previous((size_t)width_ * height_, 0);
    std::vector<uint8_t> delta;
    std::vector<uint8_t> packed;
    const double frame_seconds = gb_ ? 70224.0 / 4194304.0 : 280896.0 / 16777216.0;
    auto next_frame = std::chrono::steady_clock::now();
    uint32_t frame_number = 0;
    int steps = 0;
    // In lockstep (the tests) the player waits on every frame.
    const int flush_wait_ms = lockstep ? 30000 : 0;
    std::string closed;
    socket.setBlocking(false);

    for (;;) {
        if (stop_) {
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
                    packet >> host_.buttons;
                    host_.buttons &= kButtonMask;
                } else if (type == kStep) {
                    packet >> host_.buttons;
                    host_.buttons &= kButtonMask;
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
        if (!out.Flush(socket, flush_wait_ms, stop_)) {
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

        host_.sound.clear();
        RunFrame();
        frame_number++;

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
              << (uint32_t)host_.sound.size();
        frame.append(packed.data(), packed_size);
        if (!host_.sound.empty())
            frame.append(host_.sound.data(), host_.sound.size());
        out.Queue(frame);
        if (!out.Flush(socket, flush_wait_ms, stop_)) {
            closed = "The other player disconnected.";
            break;
        }
    }

    // ---- The end: the save, if the game wrote it since it last went, and
    // why ----
    if (SaveUpdateCounter() > SYSTEM_SAVE_NOT_UPDATED && save == kSaveUsed)
        QueueSave(out);
    sf::Packet bye;
    bye << (uint8_t)kGoodbye << closed;
    out.Queue(bye);
    const std::atomic<bool> no_stop{ false };
    if (out.Flush(socket, 5000, no_stop)) {
        // Let the player take it all and close: closing with something of
        // the player's unread could discard it.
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
    socket.disconnect();
    return closed;
}

#else

// No same-machine link, nor threads to run player 2 in (Retro68).
class Player {
public:
    PlayerStatus Status() { return PlayerStatus(); }
};

#endif  // !defined(macintosh)

LinkButtonsHostConfig server_config;
bool server_enabled = false;
bool server_pending = false;
bool server_namespace = false; // SetLinkNamespace is ours
std::unique_ptr<Player> player;
// What the frontend was last told of player 2's state.
PlayerStatus::State player_reported = PlayerStatus::kStarting;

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
    player.reset();
    server_pending = false;
#if defined(macintosh)
    // No same-machine link, nor threads to run player 2 in.
    (void)network_mode;
    systemMessage(0, N_("Button press mode is not available on this computer."));
    return LINK_ERROR;
#else
    if (server_config.rom.empty()) {
        systemMessage(0, N_("Button press mode needs the other player's game."));
        return LINK_ERROR;
    }

    // The two games' own link, in a namespace of this session's: no other
    // emulator on this computer joins it.
    char ns[16];
    snprintf(ns, sizeof(ns), "lb%d", ProcessId() % 100000);
    SetLinkNamespace(ns);
    server_namespace = true;
    const LinkMode ipc = LinkButtonsIpcMode(network_mode);
    if (InitLink(ipc) != LINK_OK)
        return LINK_ERROR; // InitLink's CloseLink gave the namespace back

    PlayerArgs args;
    args.config = server_config;
    args.ipc = ipc;
    args.ns = ns;
    args.port = IP_LINK_PORT;
    args.bind = IP_LINK_BIND_ADDRESS;
    player.reset(new Player(std::move(args)));
    player_reported = PlayerStatus::kStarting;
    server_pending = true;
    return LINK_NEEDS_UPDATE;
#endif
}

bool LinkButtonsServerPending()
{
    return server_pending;
}

ConnectionState LinkButtonsServerUpdate(char* message, size_t size)
{
    ConnectionState state = LINK_NEEDS_UPDATE;
    const PlayerStatus status = player ? player->Status() : PlayerStatus{ PlayerStatus::kClosed, "" };
    switch (status.state) {
    case PlayerStatus::kStarting:
        snprintf(message, size, N_("Starting the other player's game..."));
        break;
    case PlayerStatus::kListening:
        snprintf(message, size, N_("Waiting for the other player (button press mode, port %s)..."),
            status.text.c_str());
        break;
    case PlayerStatus::kConnected:
        snprintf(message, size, N_("%s connected (button press mode)"), status.text.c_str());
        state = LINK_OK;
        break;
    case PlayerStatus::kFailed:
    case PlayerStatus::kClosed:
        if (status.text.empty())
            snprintf(message, size, N_("The other player's game stopped."));
        else
            snprintf(message, size, "%s", status.text.c_str());
        state = LINK_ERROR;
        break;
    }
    player_reported = status.state;
    if (state != LINK_NEEDS_UPDATE)
        server_pending = false;
    return state;
}

bool LinkButtonsServerPoll()
{
    if (!player)
        return true;
    const PlayerStatus status = player->Status();
    if (status.state != PlayerStatus::kClosed && status.state != PlayerStatus::kFailed)
        return true;
    if (player_reported != status.state)
        systemScreenMessage(status.text.empty() ? _("The other player's game stopped.") : status.text.c_str());
    player_reported = status.state;
    return false;
}

void LinkButtonsServerStop()
{
    // The session ends, and the save goes back to the player.
    player.reset();
    server_pending = false;
    if (server_namespace) {
        server_namespace = false;
        SetLinkNamespace(nullptr);
    }
}
