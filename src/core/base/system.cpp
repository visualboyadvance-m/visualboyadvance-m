#include "core/base/system.h"

#include <cstdarg>
#include <cstdlib>
#include <cstdio>
#include <string>

#include "core/base/message.h"

namespace {

// Plays nothing and returns at once: a host without sound runs as fast as
// it is driven.
class SilentSoundDriver : public SoundDriver {
public:
    bool init(long) override { return true; }
    void pause() override {}
    void reset() override {}
    void resume() override {}
    void write(uint16_t*, int) override {}
    void setThrottle(unsigned short) override {}
};

EmulatorHost g_default_host;
EmulatorHost* g_host = &g_default_host;

std::string FormatV(const char* fmt, va_list args) {
    va_list copy;
    va_copy(copy, args);
    char small[512];
    const int needed = vsnprintf(small, sizeof(small), fmt, copy);
    va_end(copy);
    if (needed < 0)
        return std::string();
    if (static_cast<size_t>(needed) < sizeof(small))
        return std::string(small, needed);
    std::string text(static_cast<size_t>(needed) + 1, '\0');
    vsnprintf(&text[0], text.size(), fmt, args);
    text.resize(static_cast<size_t>(needed));
    return text;
}

}  // namespace

std::unique_ptr<SoundDriver> EmulatorHost::SoundInit() {
    return std::unique_ptr<SoundDriver>(new SilentSoundDriver);
}

void SetEmulatorHost(EmulatorHost* host) {
    g_host = host ? host : &g_default_host;
}

EmulatorHost* GetEmulatorHost() {
    return g_host;
}

void log(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    const std::string text = FormatV(fmt, args);
    va_end(args);
    g_host->Log(text.c_str());
}

void systemMessage(int id, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    const std::string text = FormatV(fmt, args);
    va_end(args);
    g_host->Message(id, text.c_str());
}

bool systemPauseOnFrame() { return g_host->PauseOnFrame(); }
void systemGbPrint(uint8_t* data, int len, int pages, int feed, int pal, int cont) {
    g_host->GbPrint(data, len, pages, feed, pal, cont);
}
void systemScreenCapture(int number) { g_host->ScreenCapture(number); }
void systemDrawScreen() { g_host->DrawScreen(); }
void systemSendScreen() { g_host->SendScreen(); }
bool systemReadJoypads() { return g_host->ReadJoypads(); }
uint32_t systemReadJoypad(int which) { return g_host->ReadJoypad(which); }
uint32_t systemGetClock() { return g_host->GetClock(); }
void systemSetTitle(const char* title) { g_host->SetTitle(title); }
std::unique_ptr<SoundDriver> systemSoundInit() { return g_host->SoundInit(); }
void systemOnWriteDataToSoundBuffer(const uint16_t* finalWave, int length) {
    g_host->OnWriteDataToSoundBuffer(finalWave, length);
}
void systemOnSoundShutdown() { g_host->OnSoundShutdown(); }
void systemScreenMessage(const char* text) { g_host->ScreenMessage(text); }
void systemUpdateMotionSensor() { g_host->UpdateMotionSensor(); }
int systemGetSensorX() { return g_host->GetSensorX(); }
int systemGetSensorY() { return g_host->GetSensorY(); }
int systemGetSensorZ() { return g_host->GetSensorZ(); }
uint8_t systemGetSensorDarkness() { return g_host->GetSensorDarkness(); }
void systemCartridgeRumble(bool on) { g_host->CartridgeRumble(on); }
void systemPossibleCartridgeRumble(bool on) { g_host->PossibleCartridgeRumble(on); }
void updateRumbleFrame() { g_host->UpdateRumbleFrame(); }
bool systemCanChangeSoundQuality() { return g_host->CanChangeSoundQuality(); }
void systemShowSpeed(int percent) { g_host->ShowSpeed(percent); }
void system10Frames() { g_host->TenFrames(); }
void systemFrame() { g_host->Frame(); }
void systemGbBorderOn() { g_host->GbBorderOn(); }

Emulator::Emulator(EmulatorHost* host) : host_(host ? host : g_host) {}

Emulator::~Emulator()
{
    free(g_pix);
    free(g_bios);
}

void Emulator::log(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    const std::string text = FormatV(fmt, args);
    va_end(args);
    host_->Log(text.c_str());
}

void Emulator::systemMessage(int id, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    const std::string text = FormatV(fmt, args);
    va_end(args);
    host_->Message(id, text.c_str());
}

bool Emulator::systemPauseOnFrame() { return host_->PauseOnFrame(); }
void Emulator::systemGbPrint(uint8_t* data, int len, int pages, int feed, int pal, int cont) {
    host_->GbPrint(data, len, pages, feed, pal, cont);
}
void Emulator::systemScreenCapture(int number) { host_->ScreenCapture(number); }
void Emulator::systemDrawScreen() { host_->DrawScreen(); }
void Emulator::systemSendScreen() { host_->SendScreen(); }
bool Emulator::systemReadJoypads() { return host_->ReadJoypads(); }
uint32_t Emulator::systemReadJoypad(int which) { return host_->ReadJoypad(which); }
uint32_t Emulator::systemGetClock() { return host_->GetClock(); }
void Emulator::systemSetTitle(const char* title) { host_->SetTitle(title); }
std::unique_ptr<SoundDriver> Emulator::systemSoundInit() { return host_->SoundInit(); }
void Emulator::systemOnWriteDataToSoundBuffer(const uint16_t* finalWave, int length) {
    host_->OnWriteDataToSoundBuffer(finalWave, length);
}
void Emulator::systemOnSoundShutdown() { host_->OnSoundShutdown(); }
void Emulator::systemScreenMessage(const char* text) { host_->ScreenMessage(text); }
void Emulator::dbgOutput(const char* s, uint32_t addr) { host_->DebugOutput(s, addr); }
void Emulator::dbgSignal(int sig, int number) { host_->DebugSignal(sig, number); }
void Emulator::systemUpdateMotionSensor() { host_->UpdateMotionSensor(); }
int Emulator::systemGetSensorX() { return host_->GetSensorX(); }
int Emulator::systemGetSensorY() { return host_->GetSensorY(); }
int Emulator::systemGetSensorZ() { return host_->GetSensorZ(); }
uint8_t Emulator::systemGetSensorDarkness() { return host_->GetSensorDarkness(); }
void Emulator::systemCartridgeRumble(bool on) { host_->CartridgeRumble(on); }
void Emulator::systemPossibleCartridgeRumble(bool on) { host_->PossibleCartridgeRumble(on); }
void Emulator::updateRumbleFrame() { host_->UpdateRumbleFrame(); }
bool Emulator::systemCanChangeSoundQuality() { return host_->CanChangeSoundQuality(); }
void Emulator::systemShowSpeed(int percent) { host_->ShowSpeed(percent); }
void Emulator::system10Frames() { host_->TenFrames(); }
void Emulator::systemFrame() { host_->Frame(); }
void Emulator::systemGbBorderOn() { host_->GbBorderOn(); }
