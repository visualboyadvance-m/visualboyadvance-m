// Headless audio dumper, frame_dump's counterpart for sound.
//
// Runs a ROM for N frames with no GUI and writes the sound the core makes,
// 16-bit stereo at the chosen sample rate, to a WAV file (or a raw stream),
// so what a sound driver would be handed can be listened to, compared with
// another build's, or bisected by frame. It prints how much sound there was
// (the peak and RMS level of each channel) and a hash of the samples, so two
// runs can be compared without keeping the files, and --compare compares
// with a WAV file written before, giving where the two first differ.
//
// Usage: audio_dump <rom> [--frames N] [--skip N] [--out FILE] [--raw]
//                   [--rate HZ] [--input-seed N] [--compare FILE]
//                   [--expect-samples] [--expect-sound]
//                   [--bios FILE [--no-skip-bios]] [--save-type N]
//
// It drives the core as frame_dump does (headless_emu.h); the samples are
// the ones the core gives its sound driver, after the core's own filtering,
// interpolation and volume, at their defaults.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "headless_emu.h"

namespace {

std::vector<int16_t> g_samples;

void OnSamples(const int16_t* samples, int count) {
    g_samples.insert(g_samples.end(), samples, samples + count);
}

void Put16(std::vector<uint8_t>& v, uint32_t x) {
    v.push_back((uint8_t)x);
    v.push_back((uint8_t)(x >> 8));
}

void Put32(std::vector<uint8_t>& v, uint32_t x) {
    Put16(v, x & 0xFFFF);
    Put16(v, x >> 16);
}

// A 16-bit stereo PCM WAV file's 44-byte header.
std::vector<uint8_t> WavHeader(uint32_t rate, uint32_t data_bytes) {
    std::vector<uint8_t> h;
    h.insert(h.end(), { 'R', 'I', 'F', 'F' });
    Put32(h, 36 + data_bytes);
    h.insert(h.end(), { 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ' });
    Put32(h, 16);         // fmt chunk size
    Put16(h, 1);          // PCM
    Put16(h, 2);          // channels
    Put32(h, rate);       // sample rate
    Put32(h, rate * 4);   // bytes a second
    Put16(h, 4);          // bytes a sample frame
    Put16(h, 16);         // bits a sample
    h.insert(h.end(), { 'd', 'a', 't', 'a' });
    Put32(h, data_bytes);
    return h;
}

// Samples to file bytes, little-endian whatever the host.
std::vector<uint8_t> ToBytes(const std::vector<int16_t>& s) {
    std::vector<uint8_t> b;
    b.reserve(s.size() * 2);
    for (int16_t x : s)
        Put16(b, (uint16_t)x);
    return b;
}

bool WriteFile(const char* path, const std::vector<uint8_t>& head,
               const std::vector<uint8_t>& data) {
    FILE* f = fopen(path, "wb");
    if (!f)
        return false;
    bool ok = fwrite(head.data(), 1, head.size(), f) == head.size()
        && fwrite(data.data(), 1, data.size(), f) == data.size();
    ok = fclose(f) == 0 && ok;
    return ok;
}

// The samples of a 16-bit stereo PCM WAV file, and its rate. False, with a
// message, for anything else.
bool ReadWav(const char* path, std::vector<int16_t>* out, uint32_t* rate) {
    FILE* f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "audio_dump: cannot open %s\n", path);
        return false;
    }
    std::vector<uint8_t> b;
    uint8_t buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        b.insert(b.end(), buf, buf + n);
    fclose(f);
    auto u16 = [&](size_t i) { return (uint32_t)(b[i] | b[i + 1] << 8); };
    auto u32 = [&](size_t i) { return u16(i) | u16(i + 2) << 16; };
    if (b.size() < 12 || memcmp(&b[0], "RIFF", 4) || memcmp(&b[8], "WAVE", 4)) {
        fprintf(stderr, "audio_dump: %s is not a WAV file\n", path);
        return false;
    }
    bool fmt_ok = false;
    for (size_t i = 12; i + 8 <= b.size();) {
        const uint32_t len = u32(i + 4);
        const size_t body = i + 8;
        if (body + len > b.size())
            break;
        if (!memcmp(&b[i], "fmt ", 4) && len >= 16) {
            fmt_ok = u16(body) == 1 && u16(body + 2) == 2 && u16(body + 14) == 16;
            *rate = u32(body + 4);
        } else if (!memcmp(&b[i], "data", 4)) {
            if (!fmt_ok)
                break;
            out->resize(len / 2);
            for (size_t j = 0; j < out->size(); ++j)
                (*out)[j] = (int16_t)u16(body + 2 * j);
            return true;
        }
        i = body + len + (len & 1);
    }
    fprintf(stderr, "audio_dump: %s is not 16-bit stereo PCM\n", path);
    return false;
}

// Where `a` and `b` first differ, how far apart they get, and how many
// sample frames differ; true if they are the same.
bool Compare(const std::vector<int16_t>& a, const std::vector<int16_t>& b,
             uint32_t rate, const char* what) {
    const size_t n = std::min(a.size(), b.size()) / 2;
    size_t first = (size_t)-1, frames_differ = 0;
    int max_diff = 0;
    for (size_t i = 0; i < n; ++i) {
        const int dl = std::abs(a[2 * i] - b[2 * i]);
        const int dr = std::abs(a[2 * i + 1] - b[2 * i + 1]);
        if (dl || dr) {
            if (first == (size_t)-1)
                first = i;
            ++frames_differ;
            max_diff = std::max(max_diff, std::max(dl, dr));
        }
    }
    if (first == (size_t)-1 && a.size() == b.size()) {
        fprintf(stderr, "audio_dump: the same as %s\n", what);
        return true;
    }
    if (a.size() != b.size())
        fprintf(stderr, "audio_dump: %zu sample frames, %s has %zu\n",
                a.size() / 2, what, b.size() / 2);
    if (first != (size_t)-1)
        fprintf(stderr,
                "audio_dump: differs from %s from sample frame %zu (%.3f s, "
                "video frame %.0f): %zu of %zu sample frames differ, by up "
                "to %d\n",
                what, first, (double)first / rate,
                std::floor((double)first * 60 / rate), frames_differ, n,
                max_diff);
    return false;
}

void Usage() {
    fprintf(stderr,
        "usage: audio_dump <rom> [--frames N] [--skip N] [--out FILE] [--raw]\n"
        "                  [--rate HZ] [--input-seed N] [--compare FILE]\n"
        "                  [--expect-samples] [--expect-sound]\n"
        "                  [--bios FILE] [--no-skip-bios] [--save-type N]\n"
        "\n"
        "  --frames N        number of frames to record (default 600)\n"
        "  --skip N          emulate and discard N frames first (default 0)\n"
        "  --out FILE        write the sound to FILE (default sound.wav;\n"
        "                    \"-\" writes nothing)\n"
        "  --raw             write raw samples (16-bit little-endian,\n"
        "                    left then right) instead of a WAV file\n"
        "  --rate HZ         the sample rate (default 44100)\n"
        "  --input-seed N    press buttons in a fixed pattern keyed to N\n"
        "                    (default: none pressed)\n"
        "  --compare FILE    compare with a WAV file written before; fails\n"
        "                    if they differ\n"
        "  --expect-samples  fail unless the core gave a frame's samples\n"
        "                    for every frame, give or take one\n"
        "  --expect-sound    fail if the sound is all silence\n"
        "  --bios FILE       use a real BIOS instead of the built-in HLE one\n"
        "  --no-skip-bios    run the BIOS intro; only has an effect with --bios\n"
        "  --save-type N     0 auto, 1 EEPROM, 2 SRAM, 3 flash (default 0)\n"
        "--bios, --no-skip-bios and --save-type are GBA only; a Game Boy ROM\n"
        "runs without a boot ROM.\n");
}

}  // namespace

int main(int argc, char** argv) {
    const char* rom_path = nullptr;
    const char* out_path = "sound.wav";
    const char* compare_path = nullptr;
    const char* bios_path = "";
    int frames = 600, skip = 0, input_seed = -1;
    long rate = 44100;
    bool raw = false, expect_samples = false, expect_sound = false;
    int skip_bios = 1, save_type = GBA_SAVE_AUTO;

    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        const bool has_value = i + 1 < argc;
        if (!strcmp(a, "--frames") && has_value) frames = atoi(argv[++i]);
        else if (!strcmp(a, "--skip") && has_value) skip = atoi(argv[++i]);
        else if (!strcmp(a, "--out") && has_value) out_path = argv[++i];
        else if (!strcmp(a, "--raw")) raw = true;
        else if (!strcmp(a, "--rate") && has_value) rate = atol(argv[++i]);
        else if (!strcmp(a, "--input-seed") && has_value) input_seed = atoi(argv[++i]);
        else if (!strcmp(a, "--compare") && has_value) compare_path = argv[++i];
        else if (!strcmp(a, "--expect-samples")) expect_samples = true;
        else if (!strcmp(a, "--expect-sound")) expect_sound = true;
        else if (!strcmp(a, "--bios") && has_value) bios_path = argv[++i];
        else if (!strcmp(a, "--no-skip-bios")) skip_bios = 0;
        else if (!strcmp(a, "--save-type") && has_value) save_type = atoi(argv[++i]);
        else if (!strcmp(a, "--help") || !strcmp(a, "-h")) { Usage(); return 0; }
        else if (a[0] == '-' && a[1]) {
            fprintf(stderr, "audio_dump: unknown option %s\n", a);
            Usage();
            return 2;
        } else if (!rom_path) rom_path = a;
        else {
            fprintf(stderr, "audio_dump: extra argument %s\n", a);
            Usage();
            return 2;
        }
    }
    if (!rom_path) {
        Usage();
        return 2;
    }
    if (frames <= 0 || skip < 0) {
        fprintf(stderr, "audio_dump: --frames must be positive, --skip non-negative\n");
        return 2;
    }
    if (rate < 8000 || rate > 192000) {
        fprintf(stderr, "audio_dump: --rate must be 8000 to 192000\n");
        return 2;
    }

    soundSetSampleRate(rate);
    headless::LoadOptions load;
    load.bios = bios_path;
    load.skip_bios = skip_bios != 0;
    load.save_type = save_type;
    load.program = "audio_dump";
    if (!headless::LoadRom(rom_path, load))
        return 2;

    int frame_no = 0;
    for (int i = 0; i < skip; ++i)
        headless::RunFrame(headless::PatternKeys(frame_no++, input_seed));
    // What the skipped frames made, and what the core still holds of them,
    // is not wanted: the core flushes whole driver buffers, so a little of
    // the last skipped frame may come with the first recorded one.
    g_samples.clear();
    headless::g_on_samples = OnSamples;
    for (int i = 0; i < frames; ++i)
        headless::RunFrame(headless::PatternKeys(frame_no++, input_seed));
    headless::g_on_samples = nullptr;

    const size_t sample_frames = g_samples.size() / 2;
    double sum[2] = { 0, 0 };
    int peak[2] = { 0, 0 };
    for (size_t i = 0; i < g_samples.size(); ++i) {
        const int x = g_samples[i];
        sum[i & 1] += (double)x * x;
        peak[i & 1] = std::max(peak[i & 1], std::abs(x));
    }
    const double rms_l = sample_frames ? std::sqrt(sum[0] / sample_frames) : 0;
    const double rms_r = sample_frames ? std::sqrt(sum[1] / sample_frames) : 0;
    const std::vector<uint8_t> data = ToBytes(g_samples);
    fprintf(stderr,
            "audio_dump: %d frames (skipped %d): %zu sample frames at %ld Hz "
            "(%.3f s); peak %d/%d, RMS %.1f/%.1f (left/right); hash "
            "%016llx\n",
            frames, skip, sample_frames, rate, (double)sample_frames / rate,
            peak[0], peak[1], rms_l, rms_r,
            (unsigned long long)headless::HashBytes(data.data(), data.size()));

    if (strcmp(out_path, "-") != 0) {
        const std::vector<uint8_t> head =
            raw ? std::vector<uint8_t>() : WavHeader((uint32_t)rate, (uint32_t)data.size());
        if (!WriteFile(out_path, head, data)) {
            fprintf(stderr, "audio_dump: cannot write %s\n", out_path);
            return 2;
        }
        fprintf(stderr, "audio_dump: wrote %s\n", out_path);
    }

    int rc = 0;
    if (expect_samples) {
        // The emulated frame is a little longer than a 60th of a second
        // (280896 cycles at 2^24 Hz: 59.73 frames a second).
        const double want = (double)frames * rate * 280896 / 16777216.0;
        const double per_frame = (double)rate / 59.73;
        if (std::fabs((double)sample_frames - want) > 2 * per_frame) {
            fprintf(stderr,
                    "audio_dump: expected about %.0f sample frames, got %zu\n",
                    want, sample_frames);
            rc = 1;
        }
    }
    if (expect_sound && peak[0] == 0 && peak[1] == 0) {
        fprintf(stderr, "audio_dump: the sound is all silence\n");
        rc = 1;
    }
    if (compare_path) {
        std::vector<int16_t> other;
        uint32_t other_rate = 0;
        if (!ReadWav(compare_path, &other, &other_rate))
            return 2;
        if (other_rate != (uint32_t)rate) {
            fprintf(stderr, "audio_dump: %s is at %u Hz, this at %ld Hz\n",
                    compare_path, other_rate, rate);
            return 1;
        }
        if (!Compare(g_samples, other, (uint32_t)rate, compare_path))
            rc = 1;
    }
    return rc;
}
