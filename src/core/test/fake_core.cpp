#include "core/base/system.h"

namespace {
class TestHost : public EmulatorHost {
public:
    bool ReadJoypads() override;
    std::unique_ptr<SoundDriver> SoundInit() override;
};
}  // namespace

bool TestHost::ReadJoypads() {
    return false;
}

std::unique_ptr<SoundDriver> TestHost::SoundInit() {
    return NULL;
}

namespace {
TestHost g_host_instance;
const bool g_host_registered = (SetEmulatorHost(&g_host_instance), true);
}  // namespace


void (*dbgOutput)(const char* s, uint32_t addr);
void (*dbgSignal)(int sig, int number);

uint8_t  systemColorMap8[0x10000];
uint16_t systemColorMap16[0x10000];
uint32_t systemColorMap32[0x10000];
uint16_t systemGbPalette[24];
int systemRedShift;
int systemGreenShift;
int systemBlueShift;
int systemColorDepth;
int systemVerbose;
int systemFrameSkip;
int systemSaveUpdateCounter;
int systemSpeed;

int emulating = 0;
