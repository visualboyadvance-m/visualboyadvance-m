// Headless frame dumper, for chasing rendering artifacts.
//
// Runs a ROM for N frames with no GUI and writes each visible frame (240x160
// for a GBA ROM, 160x144 for a Game Boy ROM) to a raw RGBA stream, and
// optionally to one PNG per frame, so the pixels a renderer would be handed
// can be inspected, diffed against a screen capture, or bisected by frame
// number.
//
// It drives the core's emuMain() directly and reads the framebuffer in the
// layout each core writes it; Game Boy ROMs run without a boot ROM and with
// the SGB border off.
//
// Usage: frame_dump <rom> [--frames N] [--skip N] [--out FILE]
//                   [--png DIR] [--lcd [--dccp N] [--darken F] [--variant N]]
//                   [--bios FILE [--no-skip-bios]] [--save-type N]
//                   [--state-check K [--input-seed N]]
//
// --state-check K checks that a save state holds the whole emulator: from
// the frame --skip leaves it at, over --frames frames, it saves a state to
// memory, runs K frames, loads the state back and runs the same K frames
// again, and the two runs must give the same picture and the same state
// after every frame; the second run is the one that goes on. That is what a
// link that rolls back to correct a guess does. Buttons are pressed in a
// fixed pseudo-random pattern keyed to the frame number (--input-seed), so
// both runs get the same input and the game does something. A difference
// fails with the frame and what differed: the first differing byte of the
// state, or the rows of the picture (with FRAME_DUMP_CHECK_RAW=FILE set,
// both pictures are written there, raw RGBA, the first run's first).

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <zlib.h>

#include "components/filters_agb/filters_agb.h"
#include "headless_emu.h"

using headless::g_is_gb;

// Screen size of the ROM being run; set in main() from its type.
static int kW = 240, kH = 160;
static size_t kFrameBytes = 4 * 240 * 160;

// g_pix is allocated one column and two rows larger than the screen (241x162
// for the GBA in gba.cpp, 161x146 for the Game Boy with no border): the
// renderer writes scanline N at `(uint32_t*)g_pix + kPixStride * (N + 1)`, so
// the visible image starts one whole row in and each row is followed by a
// spare pixel. Filters that read a neighbourhood rely on that padding, which
// is why this is not a plain width x height buffer.
static int kPixStride = 241;
static constexpr int kPixFirstRow = 1;

// The visible frame, top-left pixel first, 4 bytes per pixel. With the shifts
// set in main() each pixel is R, G, B, A in memory order.
static void copy_framebuffer(uint8_t* dst) {
    if (!(g_is_gb ? CurrentGB().g_pix : CurrentGBA().g_pix)) {
        std::memset(dst, 0, kFrameBytes);
        return;
    }
    const uint32_t* src = (const uint32_t*)(g_is_gb ? CurrentGB().g_pix : CurrentGBA().g_pix) + kPixStride * kPixFirstRow;
    uint8_t* out = dst;
    for (int y = 0; y < kH; ++y) {
        std::memcpy(out, src + kPixStride * y, 4 * kW);
        out += 4 * kW;
    }
}

static int g_input_seed = 0;
static int g_frame_no = 0;

static void emulate_frame() {
    headless::RunFrame(headless::PatternKeys(g_frame_no++, g_input_seed));
}

// ---- PNG output (1:1, so a dump can be compared pixel for pixel) -----------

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

static bool write_png(const char* path, const uint8_t* rgba) {
    // Raw image: per-row filter byte + RGB triples.
    std::vector<uint8_t> raw((size_t)kH * (1 + kW * 3));
    for (int y = 0; y < kH; ++y) {
        uint8_t* out = raw.data() + (size_t)y * (1 + kW * 3);
        *out++ = 0; // filter: none
        const uint8_t* row = rgba + (size_t)y * 4 * kW;
        for (int x = 0; x < kW; ++x) {
            *out++ = row[4 * x];
            *out++ = row[4 * x + 1];
            *out++ = row[4 * x + 2];
        }
    }
    uLongf zlen = compressBound((uLong)raw.size());
    std::vector<uint8_t> z(zlen);
    if (compress2(z.data(), &zlen, raw.data(), (uLong)raw.size(), 6) != Z_OK)
        return false;
    FILE* f = fopen(path, "wb");
    if (!f)
        return false;
    static const uint8_t sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    fwrite(sig, 1, 8, f);
    uint8_t ihdr[13] = {
        (uint8_t)(kW >> 24), (uint8_t)(kW >> 16), (uint8_t)(kW >> 8), (uint8_t)kW,
        (uint8_t)(kH >> 24), (uint8_t)(kH >> 16), (uint8_t)(kH >> 8), (uint8_t)kH,
        8, 2 /* truecolor */, 0, 0, 0
    };
    png_chunk(f, "IHDR", ihdr, 13);
    png_chunk(f, "IDAT", z.data(), (uint32_t)zlen);
    png_chunk(f, "IEND", nullptr, 0);
    fclose(f);
    return true;
}

static void usage() {
    fprintf(stderr,
        "usage: frame_dump <rom> [--frames N] [--skip N] [--out FILE]\n"
        "                  [--png DIR] [--lcd] [--dccp N] [--darken F]\n"
        "                  [--variant N] [--bios FILE] [--no-skip-bios]\n"
        "                  [--save-type N]\n"
        "\n"
        "  --frames N      number of frames to write (default 600)\n"
        "  --skip N        emulate and discard N frames first (default 0)\n"
        "  --out FILE      raw RGBA stream, width x height x 4 bytes per\n"
        "                  frame (240x160 for GBA, 160x144 for Game Boy)\n"
        "                  (default frames.raw; \"-\" writes no raw stream)\n"
        "  --png DIR       also write DIR/f<frame>.png, one per frame\n"
        "  --lcd           apply the AGB LCD colour filter, as the Display\n"
        "                  options do; --dccp, --darken and --variant are its\n"
        "                  colour correction profile, darkening and variant\n"
        "  --bios FILE     use a real BIOS instead of the built-in HLE one\n"
        "  --no-skip-bios  run the BIOS intro; only has an effect with --bios\n"
        "  --save-type N   0 auto, 1 EEPROM, 2 SRAM, 3 flash (default 0)\n"
        "  --state-check K check that a state loaded after K frames replays\n"
        "                  them the same (see the top of frame_dump.cpp);\n"
        "                  --input-seed N picks the buttons it presses\n"
        "--lcd, --bios, --no-skip-bios and --save-type are GBA only; a Game\n"
        "Boy ROM runs without a boot ROM.\n");
}

// One state the size of the emulator's, written by the core.
static std::vector<char> write_state() {
    std::vector<char> buf(4 * 1024 * 1024);
    long size = 0;
    Emulator& sys = headless::Current();
    if (!sys.emuWriteMemState(buf.data(), (int)buf.size(), size)) {
        fprintf(stderr, "frame_dump: cannot write a state\n");
        exit(2);
    }
    // The state is "VBA ", its length, then a gzip stream: compare what it
    // holds, not how zlib packed it.
    std::vector<char> raw(16 * 1024 * 1024);
    z_stream z;
    std::memset(&z, 0, sizeof(z));
    if (inflateInit2(&z, 16 + MAX_WBITS) != Z_OK)
        return buf;
    z.next_in = (Bytef*)buf.data() + 8;
    z.avail_in = (uInt)(size - 8);
    z.next_out = (Bytef*)raw.data();
    z.avail_out = (uInt)raw.size();
    const int rc = inflate(&z, Z_FINISH);
    raw.resize(z.total_out);
    inflateEnd(&z);
    if (rc != Z_STREAM_END && rc != Z_BUF_ERROR) {
        buf.resize((size_t)size);
        return buf;
    }
    return raw;
}

static void read_state(std::vector<char>& packed) {
    Emulator& sys = headless::Current();
    if (!sys.emuReadMemState(packed.data(), (int)packed.size())) {
        fprintf(stderr, "frame_dump: cannot read a state back\n");
        exit(2);
    }
}

static uint64_t hash_bytes(const void* p, size_t n) {
    return headless::HashBytes(p, n);
}

static int run_state_check(int frames, int k) {
    // A load keeps the battery save as it is by default (the user's game
    // must not lose progress to an old state). The replay has to start from
    // the battery as it was, as a link rollback will.
    coreOptions.skipSaveGameBattery = 0;
    std::vector<uint8_t> frame(kFrameBytes);
    int checked = 0;
    while (checked < frames) {
        std::vector<char> saved(4 * 1024 * 1024);
        long size = 0;
        Emulator& sys = headless::Current();
        if (!sys.emuWriteMemState(saved.data(), (int)saved.size(), size)) {
            fprintf(stderr, "frame_dump: cannot write a state\n");
            return 2;
        }
        saved.resize((size_t)size + 8);
        const int start = g_frame_no;
        std::vector<uint64_t> pix_a, st_a;
        std::vector<std::vector<char>> states_a;
        std::vector<std::vector<uint8_t>> frames_a;
        for (int i = 0; i < k; ++i) {
            emulate_frame();
            copy_framebuffer(frame.data());
            frames_a.push_back(frame);
            pix_a.push_back(hash_bytes(frame.data(), kFrameBytes));
            states_a.push_back(write_state());
        }
        read_state(saved);
        g_frame_no = start;
        for (int i = 0; i < k; ++i) {
            emulate_frame();
            copy_framebuffer(frame.data());
            const std::vector<char> st = write_state();
            const bool pix_same = hash_bytes(frame.data(), kFrameBytes) == pix_a[i];
            const std::vector<char>& a = states_a[i];
            size_t diff = 0;
            const bool st_same = a.size() == st.size()
                && (diff = std::mismatch(a.begin(), a.end(), st.begin()).first - a.begin()) == a.size();
            if (!pix_same || !st_same) {
                fprintf(stderr,
                    "frame_dump: state check failed at frame %d (%d after the state): %s%s",
                    start + i, i + 1, pix_same ? "" : "the picture differs; ",
                    st_same ? "" : "the state differs");
                if (!st_same) {
                    if (a.size() != st.size())
                        fprintf(stderr, " (size %zu, then %zu)", a.size(), st.size());
                    else
                        fprintf(stderr, " from byte %zu of %zu", diff, a.size());
                }
                fprintf(stderr, "\n");
                if (!pix_same) {
                    // The rows that differ.
                    const size_t row = kFrameBytes / kH;
                    int first = -1, last = -1, rows = 0;
                    for (int y = 0; y < kH; ++y) {
                        if (memcmp(&frame[y * row], &frames_a[i][y * row], row)) {
                            if (first < 0)
                                first = y;
                            last = y;
                            ++rows;
                        }
                    }
                    fprintf(stderr, "  %d rows differ, %d to %d\n", rows, first, last);
                    if (const char* raw = getenv("FRAME_DUMP_CHECK_RAW")) {
                        // Both pictures, raw RGBA, the first run's then the
                        // replay's.
                        if (FILE* out = fopen(raw, "wb")) {
                            fwrite(frames_a[i].data(), 1, kFrameBytes, out);
                            fwrite(frame.data(), 1, kFrameBytes, out);
                            fclose(out);
                        }
                    }
                }
                if (!st_same && a.size() == st.size()) {
                    // The bytes around it, the first run's and then the
                    // second's, and how many bytes differ in all.
                    size_t ndiff = 0;
                    for (size_t j = 0; j < a.size(); ++j)
                        ndiff += a[j] != st[j];
                    const size_t from = diff >= 16 ? diff - 16 : 0;
                    const size_t to = std::min(a.size(), diff + 48);
                    for (int run = 0; run < 2; ++run) {
                        const std::vector<char>& v = run ? st : a;
                        fprintf(stderr, "  %s at %zu:", run ? "second" : "first ", from);
                        for (size_t j = from; j < to; ++j)
                            fprintf(stderr, "%s%02x", j == diff ? " [" : " ", (uint8_t)v[j]);
                        fprintf(stderr, "\n");
                    }
                    fprintf(stderr, "  %zu bytes differ\n", ndiff);
                }
                return 1;
            }
        }
        checked += k;
    }
    fprintf(stderr, "frame_dump: state check passed: %d frames, a state every %d\n",
        checked, k);
    return 0;
}

int main(int argc, char** argv) {
    const char* rom_path = nullptr;
    const char* out_path = "frames.raw";
    const char* png_dir = nullptr;
    const char* bios_path = "";
    int frames = 600, skip = 0;
    int lcd = 0, dccp = 2, variant = 0;
    float darken = 0.37f;
    int skip_bios = 1, save_type = GBA_SAVE_AUTO;
    int state_check = 0;

    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        if (!std::strcmp(a, "--frames") && i + 1 < argc) frames = std::atoi(argv[++i]);
        else if (!std::strcmp(a, "--skip") && i + 1 < argc) skip = std::atoi(argv[++i]);
        else if (!std::strcmp(a, "--out") && i + 1 < argc) out_path = argv[++i];
        else if (!std::strcmp(a, "--png") && i + 1 < argc) png_dir = argv[++i];
        else if (!std::strcmp(a, "--lcd")) lcd = 1;
        else if (!std::strcmp(a, "--bios") && i + 1 < argc) bios_path = argv[++i];
        else if (!std::strcmp(a, "--no-skip-bios")) skip_bios = 0;
        else if (!std::strcmp(a, "--save-type") && i + 1 < argc) save_type = std::atoi(argv[++i]);
        else if (!std::strcmp(a, "--dccp") && i + 1 < argc) dccp = std::atoi(argv[++i]);
        else if (!std::strcmp(a, "--darken") && i + 1 < argc) darken = (float)std::atof(argv[++i]);
        else if (!std::strcmp(a, "--variant") && i + 1 < argc) variant = std::atoi(argv[++i]);
        else if (!std::strcmp(a, "--state-check") && i + 1 < argc) state_check = std::atoi(argv[++i]);
        else if (!std::strcmp(a, "--input-seed") && i + 1 < argc) g_input_seed = std::atoi(argv[++i]);
        else if (!std::strcmp(a, "--help") || !std::strcmp(a, "-h")) { usage(); return 0; }
        else if (a[0] == '-') {
            fprintf(stderr, "frame_dump: unknown option %s\n", a);
            usage();
            return 2;
        }
        else if (!rom_path) rom_path = a;
        else {
            fprintf(stderr, "frame_dump: extra argument %s\n", a);
            usage();
            return 2;
        }
    }
    if (!rom_path) { usage(); return 2; }
    if (frames <= 0 || skip < 0) {
        fprintf(stderr, "frame_dump: --frames must be positive, --skip non-negative\n");
        return 2;
    }
    headless::LoadOptions load;
    load.bios = bios_path;
    load.skip_bios = skip_bios != 0;
    load.save_type = save_type;
    load.program = "frame_dump";
    if (!headless::LoadRom(rom_path, load))
        return 2;
    kW = headless::g_width;
    kH = headless::g_height;
    kFrameBytes = (size_t)4 * kW * kH;
    kPixStride = kW + 1;

    // The same 32-bit pixel layout the wxWidgets panel asks the core for, so a
    // dump holds the bytes a renderer would be handed.
    systemColorDepth = 32;
    systemRedShift = 3; systemGreenShift = 11; systemBlueShift = 19;
    for (int i = 0; i < 0x10000; ++i) {
        const uint32_t r5 = (uint32_t)(i & 0x1F);
        const uint32_t g5 = (uint32_t)((i >> 5) & 0x1F);
        const uint32_t b5 = (uint32_t)((i >> 10) & 0x1F);
        systemColorMap32[i] = (r5 << systemRedShift) | (g5 << systemGreenShift) |
                              (b5 << systemBlueShift) | 0xFF000000u;
    }

    if (lcd) {
        gbafilter_set_params(dccp, darken, variant);
        gbafilter_update_colors(true);
        fprintf(stderr, "frame_dump: LCD filter on (dccp=%d darken=%.2f variant=%d)\n",
                dccp, darken, variant);
    }

    if (state_check <= 0)
        g_input_seed = -1; // no buttons: the frames as the game runs alone
    for (int i = 0; i < skip; ++i)
        emulate_frame();

    if (state_check > 0)
        return run_state_check(frames, state_check);

    const bool want_raw = std::strcmp(out_path, "-") != 0;
    FILE* of = nullptr;
    if (want_raw) {
        of = fopen(out_path, "wb");
        if (!of) { fprintf(stderr, "frame_dump: cannot write %s\n", out_path); return 2; }
    }

    std::vector<uint8_t> frame(kFrameBytes);
    for (int i = 0; i < frames; ++i) {
        emulate_frame();
        copy_framebuffer(frame.data());
        if (of)
            fwrite(frame.data(), 1, kFrameBytes, of);
        if (png_dir) {
            char path[1024];
            snprintf(path, sizeof(path), "%s/f%06d.png", png_dir, skip + i);
            if (!write_png(path, frame.data())) {
                fprintf(stderr, "frame_dump: cannot write %s\n", path);
                if (of)
                    fclose(of);
                return 2;
            }
        }
    }
    if (of)
        fclose(of);

    fprintf(stderr, "frame_dump: wrote %d frames (skipped %d)", frames, skip);
    if (want_raw)
        fprintf(stderr, " to %s", out_path);
    if (png_dir)
        fprintf(stderr, "%s PNGs in %s", want_raw ? " and as" : " to", png_dir);
    fprintf(stderr, "\n");
    return 0;
}
