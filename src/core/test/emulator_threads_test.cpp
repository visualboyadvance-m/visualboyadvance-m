// Several emulators running at once, each in a thread of its own, must
// play exactly as each does alone.
//
// Two Game Boy Advance emulators run the vendored suite.gba with different
// buttons held, and two Game Boy emulators run vendored mooneye ROMs. They
// are first run one after the other, then fresh ones are loaded and all
// four run at the same time, one per thread. Every frame's picture and the
// final save state of each must be the same both times: an emulator that
// still shared something with another (a buffer, a table, a cached value)
// would draw or end up differently when the other runs beside it.
//
// The games are loaded one at a time, since loading still writes settings
// shared by the process (coreOptions); only the running is concurrent.
//
// Usage: emulator_threads_test <suite.gba> <gb rom> <gb rom> [--frames N]
//                              [--serial]

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <zlib.h>

#include "core/base/system.h"
#include "core/gb/gb.h"
#include "core/gb/gbGlobals.h"
#include "core/gba/gba.h"

// What a frontend defines for the core.
struct CoreOptions coreOptions;
uint8_t systemColorMap8[0x10000];
uint16_t systemColorMap16[0x10000];
uint32_t systemColorMap32[0x10000];
int systemRedShift = 0;
int systemGreenShift = 0;
int systemBlueShift = 0;
int systemColorDepth = 32;
int systemVerbose = 0;
int systemFrameSkip = 0;
int systemSpeed = 0;
int emulating = 0;
uint16_t systemGbPalette[24];

namespace {

constexpr int kGbaTicksPerFrame = 280896;
constexpr int kGbTicksPerFrame = 70000;

// One emulator's host: its own buttons and frame count, nothing shared.
class TestHost : public EmulatorHost {
public:
    explicit TestHost(int seed) : seed_(seed) {}
    uint32_t ReadJoypad(int) override { return keys_; }
    void Frame() override { ++frames_; }

    // Buttons for a frame: a few frames of one key at a time, by a hash of
    // the frame number and the seed.
    void SetKeysFor(int frame)
    {
        uint32_t x = (uint32_t)(frame / 6) * 2654435761u + (uint32_t)seed_ * 40503u;
        x ^= x >> 15;
        x *= 2246822519u;
        x ^= x >> 13;
        static const uint32_t keys[] = { 1, 2, 16, 32, 64, 128, 0, 0, 1, 16, 128, 64 };
        keys_ = keys[x % 12];
    }

    int frames() const { return frames_; }

private:
    int seed_;
    uint32_t keys_ = 0;
    int frames_ = 0;
};

// Quiet stand-in for the process's host (the free system*() calls).
class QuietHost : public EmulatorHost {};
QuietHost g_quiet_host;

struct Run {
    std::string rom;
    bool gb = false;
    // The emulator the player plays (Emulator::emuIsMain); the others run
    // beside it, as a second console in a thread would.
    bool main = false;
    int seed = 0;
    std::unique_ptr<TestHost> host;
    Emulator* emu = nullptr;
    std::vector<uint32_t> frame_crcs;
    uint32_t state_crc = 0;
    std::vector<char> state;
    bool ok = true;
    std::string error;
};

std::vector<uint8_t> ReadFile(const std::string& path)
{
    std::vector<uint8_t> data;
    FILE* f = fopen(path.c_str(), "rb");
    if (!f)
        return data;
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size > 0) {
        data.resize((size_t)size);
        if (fread(data.data(), 1, data.size(), f) != data.size())
            data.clear();
    }
    fclose(f);
    return data;
}

bool Load(Run& run)
{
    run.host = std::make_unique<TestHost>(run.seed);
    if (run.gb) {
        GB* gb = new GB(run.host.get());
        run.emu = gb;
        if (!gb->gbLoadRom(run.rom.c_str()))
            return false;
        gb->gbGetHardwareType();
        gb->gbCPUInit(nullptr, false);
        gb->gbReset();
        return true;
    }
    const std::vector<uint8_t> rom = ReadFile(run.rom);
    if (rom.empty())
        return false;
    GBA* gba = new GBA(run.host.get());
    run.emu = gba;
    if (!gba->CPULoadRomData((const char*)rom.data(), (int)rom.size()))
        return false;
    gba->flashDetectSaveType((int)rom.size());
    gba->CPUInit("", false);
    gba->CPUReset();
    return true;
}

// The visible picture's CRC, from the core's 32-bit layout (a spare row
// above, a spare pixel after each row).
uint32_t PictureCrc(const Run& run)
{
    const uint8_t* pix = run.emu->g_pix;
    if (!pix)
        return 0;
    const int w = run.gb ? 160 : 240;
    const int h = run.gb ? 144 : 160;
    const int stride = w + 1;
    uLong crc = crc32(0L, Z_NULL, 0);
    for (int y = 0; y < h; ++y)
        crc = crc32(crc, pix + 4 * (size_t)stride * (y + 1), 4 * w);
    return (uint32_t)crc;
}

// A state as the core wrote it, or, for the Game Boy core's compressed
// one ("VBA ", its length, then gzip), unpacked, to show where it differs.
std::vector<char> Unpacked(const char* data, size_t size)
{
    if (size > 8 && !memcmp(data, "VBA ", 4)) {
        data += 8;
        size -= 8;
    }
    if (size < 2 || (uint8_t)data[0] != 0x1f || (uint8_t)data[1] != 0x8b)
        return std::vector<char>(data, data + size);
    std::vector<char> out;
    z_stream z;
    memset(&z, 0, sizeof z);
    if (inflateInit2(&z, 16 + MAX_WBITS) != Z_OK)
        return out;
    z.next_in = (Bytef*)data;
    z.avail_in = (uInt)size;
    char chunk[65536];
    int ret = Z_OK;
    while (ret == Z_OK) {
        z.next_out = (Bytef*)chunk;
        z.avail_out = sizeof chunk;
        ret = inflate(&z, Z_NO_FLUSH);
        out.insert(out.end(), chunk, chunk + (sizeof chunk - z.avail_out));
    }
    inflateEnd(&z);
    return out;
}

void Play(Run& run, int frames)
{
    for (int i = 0; i < frames; ++i) {
        run.host->SetKeysFor(i);
        if (run.gb) {
            // The Game Boy core stops early at a frame boundary.
            const int before = run.host->frames();
            for (int n = 0; n < 4 && run.host->frames() == before; ++n)
                run.emu->emuMain(kGbTicksPerFrame);
        } else {
            run.emu->emuMain(kGbaTicksPerFrame);
        }
        run.frame_crcs.push_back(PictureCrc(run));
    }
    std::vector<char> state(2 * 1024 * 1024);
    long size = 0;
    if (!run.emu->emuWriteMemState(state.data(), (int)state.size(), size)) {
        run.ok = false;
        run.error = "could not save a state";
        return;
    }
    run.state = Unpacked(state.data(), (size_t)size);
    run.state_crc = (uint32_t)crc32(crc32(0L, Z_NULL, 0), (const Bytef*)run.state.data(), (uInt)run.state.size());
}

std::vector<Run> MakeRuns(const char* gba_rom, const char* gb1, const char* gb2)
{
    std::vector<Run> runs(4);
    runs[0].rom = gba_rom;
    runs[0].main = true;
    runs[0].seed = 3;
    runs[1].rom = gba_rom;
    runs[1].seed = 11;
    runs[2].rom = gb1;
    runs[2].gb = true;
    runs[2].seed = 5;
    runs[3].rom = gb2;
    runs[3].gb = true;
    runs[3].seed = 7;
    return runs;
}

bool LoadAll(std::vector<Run>& runs)
{
    for (Run& run : runs) {
        if (!Load(run)) {
            fprintf(stderr, "emulator_threads_test: could not load %s\n", run.rom.c_str());
            return false;
        }
        run.emu->emuIsMain = run.main;
    }
    return true;
}

void FreeAll(std::vector<Run>& runs)
{
    for (Run& run : runs) {
        if (run.emu)
            run.emu->emuCleanUp();
        delete run.emu;
        run.emu = nullptr;
    }
}

void SetUpColors()
{
    systemColorDepth = 32;
    systemRedShift = 3;
    systemGreenShift = 11;
    systemBlueShift = 19;
    for (int i = 0; i < 0x10000; ++i) {
        const uint32_t r5 = (uint32_t)(i & 0x1F);
        const uint32_t g5 = (uint32_t)((i >> 5) & 0x1F);
        const uint32_t b5 = (uint32_t)((i >> 10) & 0x1F);
        systemColorMap32[i] = (r5 << systemRedShift) | (g5 << systemGreenShift) | (b5 << systemBlueShift) | 0xFF000000u;
    }
    // The default DMG greyscale palette, white to black in BGR555.
    const uint16_t dmg[4] = { 0x7FFF, 0x56B5, 0x294A, 0x0000 };
    for (int i = 0; i < 24; ++i)
        systemGbPalette[i] = dmg[i & 3];
    gbBorderOn = false;
    coreOptions.skipBios = true;
}

}  // namespace

int main(int argc, char** argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: emulator_threads_test <suite.gba> <gb rom> <gb rom> [--frames N]\n");
        return 2;
    }
    int frames = 120;
    bool serial = false;
    for (int i = 4; i < argc; ++i) {
        if (!strcmp(argv[i], "--frames") && i + 1 < argc)
            frames = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--serial"))
            serial = true;  // the second batch one after the other too
    }
    SetEmulatorHost(&g_quiet_host);
    SetUpColors();
    emulating = 1;

    // One after the other.
    std::vector<Run> alone = MakeRuns(argv[1], argv[2], argv[3]);
    if (!LoadAll(alone))
        return 2;
    for (Run& run : alone)
        Play(run, frames);

    // All at once, a thread each.
    std::vector<Run> together = MakeRuns(argv[1], argv[2], argv[3]);
    if (!LoadAll(together))
        return 2;
    if (serial) {
        for (Run& run : together)
            Play(run, frames);
    } else {
        std::vector<std::thread> threads;
        for (Run& run : together)
            threads.emplace_back([&run, frames] { Play(run, frames); });
        for (std::thread& t : threads)
            t.join();
    }

    int failures = 0;
    for (size_t i = 0; i < alone.size(); ++i) {
        const Run& a = alone[i];
        const Run& b = together[i];
        const char* name = a.rom.c_str();
        if (!a.ok || !b.ok) {
            fprintf(stderr, "emulator_threads_test: %s: %s\n", name, (!a.ok ? a : b).error.c_str());
            ++failures;
            continue;
        }
        size_t frame = 0;
        while (frame < a.frame_crcs.size() && a.frame_crcs[frame] == b.frame_crcs[frame])
            ++frame;
        if (frame < a.frame_crcs.size()) {
            fprintf(stderr, "emulator_threads_test: emulator %zu (%s): the picture differs at frame %zu\n",
                i, name, frame);
            ++failures;
        } else if (a.state_crc != b.state_crc) {
            size_t at = 0;
            while (at < a.state.size() && at < b.state.size() && a.state[at] == b.state[at])
                ++at;
            fprintf(stderr, "emulator_threads_test: emulator %zu (%s): the final state differs from byte %zu of %zu\n",
                i, name, at, a.state.size());
            // For a GBA, which I/O registers differ.
            if (!a.gb) {
                const uint8_t* io_a = static_cast<GBA*>(a.emu)->g_ioMem;
                const uint8_t* io_b = static_cast<GBA*>(b.emu)->g_ioMem;
                for (int r = 0; io_a && io_b && r < 0x400; ++r) {
                    if (io_a[r] != io_b[r])
                        fprintf(stderr, "  I/O 0x%03x: %02x, %02x\n", r, io_a[r], io_b[r]);
                }
            }
            // EMU_THREADS_DUMP=PREFIX writes both states, unpacked, to
            // PREFIX<n>.a and PREFIX<n>.b.
            if (const char* dump = getenv("EMU_THREADS_DUMP")) {
                for (int k = 0; k < 2; ++k) {
                    const std::string path = std::string(dump) + std::to_string(i) + (k ? ".b" : ".a");
                    const std::vector<char>& st = k ? b.state : a.state;
                    if (FILE* f = fopen(path.c_str(), "wb")) {
                        fwrite(st.data(), 1, st.size(), f);
                        fclose(f);
                    }
                }
            }
            ++failures;
        } else {
            fprintf(stderr, "emulator_threads_test: emulator %zu (%s): %d frames the same\n",
                i, name, frames);
        }
    }
    // The pictures must also have changed, or nothing was compared.
    for (size_t i = 0; i < alone.size(); ++i) {
        bool varied = false;
        for (uint32_t crc : alone[i].frame_crcs)
            varied = varied || crc != alone[i].frame_crcs.front();
        if (!varied) {
            fprintf(stderr, "emulator_threads_test: emulator %zu showed one picture throughout\n", i);
            ++failures;
        }
    }
    FreeAll(alone);
    FreeAll(together);
    return failures ? 1 : 0;
}
