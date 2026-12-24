#include "core/base/system.h"

#include <cstdarg>
#include <cstdlib>
#include <cstdio>
#include <string>

#include "core/base/message.h"
#include "core/base/rollback.h"
#include "core/base/thread_local.h"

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

// An EmulatorHostScope's host, on its thread.
EmulatorHost*& ThreadHost() {
    VBAM_THREAD_LOCAL EmulatorHost* host = nullptr;
    return host;
}

// Where the free functions go.
EmulatorHost* Host() {
    EmulatorHost* host = ThreadHost();
    return host ? host : g_host;
}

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

EmulatorHostScope::EmulatorHostScope(EmulatorHost* host) : previous_(ThreadHost()) {
    ThreadHost() = host;
}

EmulatorHostScope::~EmulatorHostScope() {
    ThreadHost() = previous_;
}

const uint16_t* systemIdentityColorMap16() {
    static const uint16_t* const map = [] {
        uint16_t* m = new uint16_t[0x10000];
        for (int i = 0; i < 0x10000; i++)
            m[i] = (uint16_t)i;
        return m;
    }();
    return map;
}

void log(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    const std::string text = FormatV(fmt, args);
    va_end(args);
    Host()->Log(text.c_str());
}

void systemMessage(int id, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    const std::string text = FormatV(fmt, args);
    va_end(args);
    Host()->Message(id, text.c_str());
}

bool systemPauseOnFrame() { return Host()->PauseOnFrame(); }
void systemGbPrint(uint8_t* data, int len, int pages, int feed, int pal, int cont) {
    Host()->GbPrint(data, len, pages, feed, pal, cont);
}
void systemScreenCapture(int number) { Host()->ScreenCapture(number); }
void systemDrawScreen() { Host()->DrawScreen(); }
void systemSendScreen() { Host()->SendScreen(); }
bool systemReadJoypads() { return Host()->ReadJoypads(); }
uint32_t systemReadJoypad(int which) { return Host()->ReadJoypad(which); }
uint32_t systemGetClock() { return Host()->GetClock(); }
void systemSetTitle(const char* title) { Host()->SetTitle(title); }
std::unique_ptr<SoundDriver> systemSoundInit() { return Host()->SoundInit(); }
void systemOnWriteDataToSoundBuffer(const uint16_t* finalWave, int length) {
    Host()->OnWriteDataToSoundBuffer(finalWave, length);
}
void systemOnSoundShutdown() { Host()->OnSoundShutdown(); }
void systemScreenMessage(const char* text) { Host()->ScreenMessage(text); }
void systemUpdateMotionSensor() { Host()->UpdateMotionSensor(); }
int systemGetSensorX() { return Host()->GetSensorX(); }
int systemGetSensorY() { return Host()->GetSensorY(); }
int systemGetSensorZ() { return Host()->GetSensorZ(); }
uint8_t systemGetSensorDarkness() { return Host()->GetSensorDarkness(); }
void systemCartridgeRumble(bool on) { Host()->CartridgeRumble(on); }
void systemPossibleCartridgeRumble(bool on) { Host()->PossibleCartridgeRumble(on); }
void updateRumbleFrame() { Host()->UpdateRumbleFrame(); }
bool systemCanChangeSoundQuality() { return Host()->CanChangeSoundQuality(); }
void systemShowSpeed(int percent) { Host()->ShowSpeed(percent); }
void system10Frames() { Host()->TenFrames(); }
void systemFrame() { Host()->Frame(); }
void systemGbBorderOn() { Host()->GbBorderOn(); }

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
bool Emulator::emuReplaying() const { return emuTape && emuTape->replaying(); }
void Emulator::emuChanged()
{
    if (emuTape)
        emuTape->MarkChanged();
}

// A frame run again (the rollback link) shows nothing, and reads what it
// read the first time; one run to catch up (emuSilent) shows nothing.
void Emulator::systemScreenCapture(int number) {
    if (!emuQuiet())
        host_->ScreenCapture(number);
}
void Emulator::systemDrawScreen() {
    if (!emuQuiet())
        host_->DrawScreen();
}
void Emulator::systemSendScreen() {
    if (!emuQuiet())
        host_->SendScreen();
}
bool Emulator::systemReadJoypads() {
    if (!emuTape)
        return host_->ReadJoypads();
    return emuTape->Take(FrameTape::kJoypads, emuReplaying() ? 1 : host_->ReadJoypads()) != 0;
}
uint32_t Emulator::systemReadJoypad(int which) {
    if (!emuTape)
        return host_->ReadJoypad(which);
    return (uint32_t)emuTape->Take(FrameTape::kJoypad, emuReplaying() ? 0 : host_->ReadJoypad(which));
}
uint32_t Emulator::systemGetClock() {
    if (!emuTape)
        return host_->GetClock();
    return (uint32_t)emuTape->Take(FrameTape::kClock, emuReplaying() ? 0 : host_->GetClock());
}
time_t Emulator::systemTime() {
    if (!emuTape)
        return time(nullptr);
    return (time_t)emuTape->Take(FrameTape::kTime, emuReplaying() ? 0 : (int64_t)time(nullptr));
}
void Emulator::systemSetTitle(const char* title) { host_->SetTitle(title); }
std::unique_ptr<SoundDriver> Emulator::systemSoundInit() { return host_->SoundInit(); }
void Emulator::systemOnWriteDataToSoundBuffer(const uint16_t* finalWave, int length) {
    if (!emuQuiet())
        host_->OnWriteDataToSoundBuffer(finalWave, length);
}
void Emulator::systemOnSoundShutdown() { host_->OnSoundShutdown(); }
void Emulator::systemScreenMessage(const char* text) {
    if (!emuReplaying())
        host_->ScreenMessage(text);
}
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
void Emulator::systemShowSpeed(int percent) {
    if (!emuQuiet())
        host_->ShowSpeed(percent);
}
void Emulator::system10Frames() {
    if (!emuQuiet())
        host_->TenFrames();
}
void Emulator::systemFrame() {
    ++emuFrames;
    if (!emuQuiet())
        host_->Frame();
}
void Emulator::systemGbBorderOn() { host_->GbBorderOn(); }
