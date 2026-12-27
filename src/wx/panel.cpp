#if defined(__APPLE__) && defined(__MACH__)
#define GL_SILENCE_DEPRECATION 1
#endif

#include "wx/wxvbam.h"
#include "core/base/maybe_unused.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#if defined(__ANDROID__)
#include <android/log.h>
#endif

#ifdef __WXGTK__
    #include <X11/Xlib.h>
    #include <X11/Xutil.h>
    #define Status int
    #include <gdk/gdkx.h>

#ifndef NO_WAYLAND
    #include <gdk/gdkwayland.h>
    #include <wayland-client.h>
#ifdef HAVE_WAYLAND_VIEWPORTER
    #include "viewporter-client-protocol.h"
#endif
    // For the software "Simple" Wayland HDR path's shm buffers.
    #include <sys/mman.h>
    #include <unistd.h>
    #include <fcntl.h>
    #include <cstdlib>
#endif

    #include <gtk/gtk.h>
    // For Wayland EGL.
    #ifdef HAVE_EGL
        #include <EGL/egl.h>
        #include <EGL/eglext.h>
    #endif
#ifdef HAVE_XSS
    #include <X11/extensions/scrnsaver.h>
#endif
#endif

#ifdef ENABLE_SDL3
#include <SDL3/SDL.h>
#else
#include <SDL.h>
#endif

#include <wx/dcbuffer.h>
#include <wx/image.h>
#include <wx/log.h>
#include <wx/menu.h>

#include "components/draw_text/draw_text.h"
#include "components/filters/filters.h"
#include "components/filters_agb/filters_agb.h"
#include "components/filters_cgb/filters_cgb.h"
#include "components/filters_dlssnr/dlssnr.h"
#include "components/filters_interframe/interframe.h"
#include "components/filters_scalefx/scalefx.h"
#include "core/base/check.h"
#include "core/base/file_util.h"
#include "core/base/image_util.h"
#include "core/base/patch.h"
#include "core/base/system.h"
#include "core/base/version.h"
#include "core/gb/gb.h"
#include "core/gb/gbCheats.h"
#include "core/gb/gbGlobals.h"
#include "core/gb/gbPrinter.h"
#include "core/gb/gbSound.h"
#include "core/gba/gbaCheats.h"
#include "core/gba/gbaEeprom.h"
#include "core/gba/gbaFlash.h"
#include "core/gba/gbaGlobals.h"
#include "core/gba/gbaPrint.h"
#include "core/gba/gbaRtc.h"
#include "core/gba/gbaSound.h"
#ifndef NO_LINK
#include "core/gba/linkButtons.h"
#endif
#include "wx/android-compat.h"
#include "wx/background-input.h"
#include "wx/config/cmdtab.h"
#include "wx/config/emulated-gamepad.h"
#include "wx/config/option-id.h"
#include "wx/config/option-proxy.h"
#include "wx/config/option.h"
#include "wx/drawing.h"

#if !defined(NO_VULKAN) && defined(VBAM_VULKAN_DYNAMIC_LOADER)
#include <wx/dynlib.h>  // wxDynamicLibrary, for run-time Vulkan loader resolution
#endif

#if !defined(NO_VULKAN) && defined(__WXQT__) && defined(__ANDROID__)
// CreateSurfaceAndroid() walks GetHandle() (QWidget) -> windowHandle() (QWindow)
// to find the Qt window the Vulkan surface must cover.
#include <QtGui/QWindow>
#include <QtWidgets/QWidget>
#endif

#ifndef NO_WAYLAND
#include "wx/macsandbox.h"
#include "wx/wayland.h"
#endif

#include "wx/widgets/render-plugin.h"
#include "wx/widgets/user-input-event.h"

#ifdef __WXMSW__
#include <windows.h>
#endif

#ifdef _MSC_VER
#define strdup _strdup
#endif

namespace {

double GetFilterScale() {
    switch (OPTION(kDispFilter)) {
        case config::Filter::kNone:
            return 1.0;
        case config::Filter::kSuper2xsai:
        case config::Filter::kSupereagle:
        case config::Filter::kPixelate:
        case config::Filter::kAdvmame:
        case config::Filter::kBilinearplus:
        case config::Filter::kScanlines:
        case config::Filter::kTvmode:
        case config::Filter::kLQ2x:
        case config::Filter::kXbrz2x:
            return 2.0;
        case config::Filter::kSimple4x:
        case config::Filter::kHQ4x:
            return 4.0;
        case config::Filter::kXbrz6x:
            return 6.0;
        case config::Filter::kXbrz9x:
        case config::Filter::kScaleFX9x:
            return 9.0;
        case config::Filter::kScaleFX3x:
            return 3.0;
        case config::Filter::kPlugin:
        case config::Filter::kLast:
            VBAM_NOTREACHED_RETURN(1.0);
    }
    VBAM_NOTREACHED_RETURN(1.0);
}

// Maximum number of filter threads, capped at 6 to avoid diminishing returns
// and potential issues with filter state sharing.
int GetMaxFilterThreads() {
#if !wxUSE_THREADS || defined(__WXRETRO68__)
    // No threads to filter bands on (wxRetro68 without pthreads-retro68), or
    // only cooperative ones on a single CPU (with it), where bands would add
    // thread switches and seams and save nothing; the filter runs inline.
    return 1;
#endif
    unsigned int hw_threads = std::thread::hardware_concurrency();
    if (hw_threads == 0)
        hw_threads = 1;  // Fallback if hardware_concurrency fails
    return static_cast<int>(std::min(hw_threads, 8u));
}

// Filter context radius - max rows above/below a source row that filters examine
// 2xSaI family needs 2, most others need 1, some need 0
constexpr int kFilterContextRadius = 2;

// Extra rows for seam processing margin
constexpr int kSeamMarginRows = 1;

// Total source rows to process for each seam band (above + below seam)
VBAM_MAYBE_UNUSED constexpr int kSeamBandSourceRows = (kFilterContextRadius + kSeamMarginRows) * 2;

// Serialize direct (non-proxy) RPI plugin calls. Most RPI plugins have
// non-thread-safe global state — the 64-bit proxy host already serializes calls
// via its own critical section, but the 32-bit in-process path calls the
// plugin directly from whichever filter thread, and concurrent calls corrupt
// the plugin's internals (see 2xBRZ, whose "MT" sibling is a separate build).
static std::mutex g_rpi_output_mutex;

// Apply the currently selected 32-bit filter to the image region.
// This is the core filter dispatch function used by both threaded rendering
// and seam smoothing. Plugin filters are not supported here.
void ApplyFilter32(uint8_t* src, int instride, uint8_t* delta, uint8_t* dst,
                   int outstride, int width, int height) {
    switch (OPTION(kDispFilter)) {
        case config::Filter::kSuper2xsai:
            Super2xSaI32(src, instride, delta, dst, outstride, width, height);
            break;
        case config::Filter::kSupereagle:
            SuperEagle32(src, instride, delta, dst, outstride, width, height);
            break;
        case config::Filter::kPixelate:
            Pixelate32(src, instride, delta, dst, outstride, width, height);
            break;
        case config::Filter::kAdvmame:
            AdMame2x32(src, instride, delta, dst, outstride, width, height);
            break;
        case config::Filter::kBilinearplus:
            BilinearPlus32(src, instride, delta, dst, outstride, width, height);
            break;
        case config::Filter::kScanlines:
            Scanlines32(src, instride, delta, dst, outstride, width, height);
            break;
        case config::Filter::kTvmode:
            ScanlinesTV32(src, instride, delta, dst, outstride, width, height);
            break;
        case config::Filter::kLQ2x:
            lq2x32(src, instride, delta, dst, outstride, width, height);
            break;
        case config::Filter::kSimple4x:
            Simple4x32(src, instride, delta, dst, outstride, width, height);
            break;
        case config::Filter::kHQ4x:
            hq4x32_32(src, instride, delta, dst, outstride, width, height);
            break;
        case config::Filter::kXbrz2x:
            xbrz2x32(src, instride, delta, dst, outstride, width, height);
            break;
        case config::Filter::kXbrz6x:
            xbrz6x32(src, instride, delta, dst, outstride, width, height);
            break;
        case config::Filter::kXbrz9x:
            xbrz9x32(src, instride, delta, dst, outstride, width, height);
            break;
        case config::Filter::kScaleFX3x:
            scalefx3x32(src, instride, delta, dst, outstride, width, height);
            break;
        case config::Filter::kScaleFX9x:
            scalefx9x32(src, instride, delta, dst, outstride, width, height);
            break;
        case config::Filter::kPlugin:
            // Plugin filters require RENDER_PLUGIN_INFO, not supported here
            break;
        case config::Filter::kNone:
        case config::Filter::kLast:
            break;
    }
}

// Re-process a band around a seam with full source context to eliminate artifacts.
// This is called after all filter threads complete to fix the visible seams at
// thread boundaries caused by filters not having access to neighboring filtered pixels.
//
// src: full source buffer (pointing to actual image data, after top border row)
// dst: full destination buffer (pointing to actual output, after top border rows)
// bandStart, bandEnd: source row range to process (pre-calculated, may be merged)
// All other params are for the full image, not a slice.
void ProcessSeamBand(uint8_t* src, int srcPitch, uint8_t* dst, int dstPitch,
                     int width, int fullHeight, int bandStart, int bandEnd, int scale) {
    (void)fullHeight;  // Reserved for future use
    const int bandHeight = bandEnd - bandStart;
    if (bandHeight <= 0) return;

    const bool is_8bit = (systemColorDepth == 8);
    const bool is_16bit = (systemColorDepth == 16);
    const bool is_24bit = (systemColorDepth == 24);
    const bool is_32bit = !is_8bit && !is_16bit && !is_24bit;

    const int outBandHeight = bandHeight * scale;
    const int outRowBytes = width * 4 * scale;

    // Allocate temp buffer for band output (always 32bpp internally)
    std::vector<uint8_t> tempBuf(outRowBytes * outBandHeight);

    if (is_32bit) {
        // Direct 32bpp path - no conversion needed
        uint8_t* bandSrc = src + srcPitch * bandStart;

        ApplyFilter32(bandSrc, srcPitch, nullptr, tempBuf.data(), outRowBytes,
                      width, bandHeight);

        // Copy result to destination (skip context rows at edges)
        const int skipRows = kFilterContextRadius * scale;
        const int copyRows = outBandHeight - 2 * skipRows;
        const int dstStartY = (bandStart + kFilterContextRadius) * scale;

        if (copyRows > 0) {
            uint8_t* dstRow = dst + dstPitch * dstStartY;
            const uint8_t* srcRow = tempBuf.data() + outRowBytes * skipRows;

            for (int y = 0; y < copyRows; y++) {
                memcpy(dstRow, srcRow, width * 4 * scale);
                dstRow += dstPitch;
                srcRow += outRowBytes;
            }
        }
    } else {
        // Non-32bpp: convert band to 32bpp, apply filter, convert back
        // Save current color shift values
        const int saved_red_shift = systemRedShift;
        const int saved_green_shift = systemGreenShift;
        const int saved_blue_shift = systemBlueShift;
        const int saved_rgb_low_bits_mask = RGB_LOW_BITS_MASK;

        // Set shift values for 32bpp format that filters expect
        systemRedShift = 19;
        systemGreenShift = 11;
        systemBlueShift = 3;
        RGB_LOW_BITS_MASK = 0x00010101;

        // For 32bpp conversion: filters need left+right borders of 1 each
        const int total_width32 = width + 2;
        const int instride32 = total_width32 * 4;

        // Allocate 32bpp conversion buffers
        std::vector<uint32_t> src32((total_width32) * (bandHeight + 3));

        // Convert source band to 32bpp
        int pos = total_width32;  // Start at row 1 (skip row 0 for top border)
        uint8_t* bandSrcRow = src + srcPitch * bandStart;

        if (is_8bit) {
            for (int y = 0; y < bandHeight; y++) {
                const int left_border_pos = pos++;
                for (int x = 0; x < width; x++) {
                    const uint8_t src_val = bandSrcRow[x];
                    const uint8_t r3 = (src_val >> 5) & 0x7;
                    const uint8_t g3 = (src_val >> 2) & 0x7;
                    const uint8_t b2 = src_val & 0x3;
                    const uint8_t r8 = (r3 << 5) | (r3 << 2) | (r3 >> 1);
                    const uint8_t g8 = (g3 << 5) | (g3 << 2) | (g3 >> 1);
                    const uint8_t b8 = (b2 << 6) | (b2 << 4) | (b2 << 2) | b2;
                    src32[pos++] = b8 | (g8 << 8) | (r8 << 16);
                }
                src32[left_border_pos] = src32[left_border_pos + 1];
                src32[pos] = src32[pos - 1];
                pos++;
                bandSrcRow += srcPitch;
            }
        } else if (is_16bit) {
            for (int y = 0; y < bandHeight; y++) {
                const uint16_t* src16 = reinterpret_cast<const uint16_t*>(bandSrcRow);
                const int left_border_pos = pos++;
                for (int x = 0; x < width; x++) {
                    const uint16_t src_val = src16[x];
                    const uint8_t r5 = (src_val >> 10) & 0x1f;
                    const uint8_t g5 = (src_val >> 5) & 0x1f;
                    const uint8_t b5 = src_val & 0x1f;
                    const uint8_t r8 = (r5 << 3) | (r5 >> 2);
                    const uint8_t g8 = (g5 << 3) | (g5 >> 2);
                    const uint8_t b8 = (b5 << 3) | (b5 >> 2);
                    src32[pos++] = b8 | (g8 << 8) | (r8 << 16);
                }
                src32[left_border_pos] = src32[left_border_pos + 1];
                src32[pos] = src32[pos - 1];
                pos++;
                bandSrcRow += srcPitch;
            }
        } else {  // is_24bit
            for (int y = 0; y < bandHeight; y++) {
                const int left_border_pos = pos++;
                for (int x = 0; x < width; x++) {
                    const int src_pos = x * 3;
                    src32[pos++] = bandSrcRow[src_pos] | (bandSrcRow[src_pos+1] << 8) | (bandSrcRow[src_pos+2] << 16);
                }
                src32[left_border_pos] = src32[left_border_pos + 1];
                src32[pos] = src32[pos - 1];
                pos++;
                bandSrcRow += srcPitch;
            }
        }

        // Fill top border row by duplicating row 1
        memcpy(src32.data(), src32.data() + total_width32, total_width32 * sizeof(uint32_t));

        // Fill bottom 2 extra rows by duplicating the last image row
        const int last_row_offset = total_width32 * bandHeight;
        memcpy(src32.data() + last_row_offset + total_width32, src32.data() + last_row_offset, total_width32 * sizeof(uint32_t));
        memcpy(src32.data() + last_row_offset + total_width32 * 2, src32.data() + last_row_offset, total_width32 * sizeof(uint32_t));

        // Point to first image pixel (skip top row + left border)
        uint8_t* filter_src = reinterpret_cast<uint8_t*>(src32.data() + total_width32 + 1);

        // Apply filter
        ApplyFilter32(filter_src, instride32, nullptr, tempBuf.data(), outRowBytes,
                      width, bandHeight);

        // Convert 32bpp output back to original depth and copy to destination
        const int skipRows = kFilterContextRadius * scale;
        const int copyRows = outBandHeight - 2 * skipRows;
        const int dstStartY = (bandStart + kFilterContextRadius) * scale;
        const int scaled_width = width * scale;

        if (copyRows > 0) {
            const uint32_t* src32_row = reinterpret_cast<const uint32_t*>(tempBuf.data() + outRowBytes * skipRows);

            if (is_8bit) {
                uint8_t* dstRow = dst + dstPitch * dstStartY;
                for (int y = 0; y < copyRows; y++) {
                    for (int x = 0; x < scaled_width; x++) {
                        const uint32_t color = src32_row[x];
                        const uint8_t r8 = (color >> 16) & 0xff;
                        const uint8_t g8 = (color >> 8) & 0xff;
                        const uint8_t b8 = color & 0xff;
                        dstRow[x] = ((r8 >> 5) << 5) | ((g8 >> 5) << 2) | (b8 >> 6);
                    }
                    dstRow += dstPitch;
                    src32_row += scaled_width;
                }
            } else if (is_16bit) {
                uint16_t* dstRow = reinterpret_cast<uint16_t*>(dst + dstPitch * dstStartY);
                const int dst16Pitch = dstPitch / 2;
                for (int y = 0; y < copyRows; y++) {
                    for (int x = 0; x < scaled_width; x++) {
                        const uint32_t color = src32_row[x];
                        const uint8_t r8 = (color >> 16) & 0xff;
                        const uint8_t g8 = (color >> 8) & 0xff;
                        const uint8_t b8 = color & 0xff;
                        dstRow[x] = ((r8 >> 3) << 10) | ((g8 >> 3) << 5) | (b8 >> 3);
                    }
                    dstRow += dst16Pitch;
                    src32_row += scaled_width;
                }
            } else {  // is_24bit
                uint8_t* dstRow = dst + dstPitch * dstStartY;
                for (int y = 0; y < copyRows; y++) {
                    for (int x = 0; x < scaled_width; x++) {
                        // The low three bytes of the value, lowest first, as
                        // the cores write 24-bit pixels (not the first three
                        // in memory, which are the high ones on big-endian).
                        const uint32_t v = src32_row[x];
                        dstRow[x * 3] = v & 0xff;
                        dstRow[x * 3 + 1] = (v >> 8) & 0xff;
                        dstRow[x * 3 + 2] = (v >> 16) & 0xff;
                    }
                    dstRow += dstPitch;
                    src32_row += scaled_width;
                }
            }
        }

        // Restore original shift values
        systemRedShift = saved_red_shift;
        systemGreenShift = saved_green_shift;
        systemBlueShift = saved_blue_shift;
        RGB_LOW_BITS_MASK = saved_rgb_low_bits_mask;
    }
}

long GetSampleRate() {
    switch (OPTION(kSoundAudioRate)) {
        case config::AudioRate::k48kHz:
            return 48000;
            break;
        case config::AudioRate::k44kHz:
            return 44100;
            break;
        case config::AudioRate::k22kHz:
            return 22050;
            break;
        case config::AudioRate::k11kHz:
            return 11025;
            break;
        case config::AudioRate::kLast:
            VBAM_NOTREACHED_RETURN(44100);
    }
    VBAM_NOTREACHED_RETURN(44100);
}

// Use panel_color_depth_ (per-panel member) instead of global systemColorDepth.
// systemColorDepth can be changed by panel recreation or other code, causing
// format mismatch crashes in DrawArea (e.g., reading 16-bit data as 32-bit).
#define out_8  (panel_color_depth_ ==  8)
#define out_16 (panel_color_depth_ == 16)
#define out_24 (panel_color_depth_ == 24)

// Draw Unicode text on raw pixel buffer using wxWidgets
void drawTextWx(uint8_t* buffer, int pitch, int x, int y, const wxString& text,
                int buffer_width, int buffer_height, double scale, int color_depth) {
    if (text.empty()) return;

    // Determine bytes per pixel based on color depth
    int bpp = color_depth >> 3;  // 16->2, 24->3, 32->4

    // Scale font size with filter scale
    // Use 11pt base size at native resolution - sweet spot for threshold-based anti-aliasing removal
    // Larger font makes character strokes more consistent, helping threshold preserve details like 'e' bar
    int fontSize = (int)std::ceil(11 * scale);

    // Use system default font with Unicode support
    wxFont font = wxSystemSettings::GetFont(wxSYS_DEFAULT_GUI_FONT);
    font.SetPointSize(fontSize);
    font.SetWeight(wxFONTWEIGHT_NORMAL);

    // Create memory DC to measure text and handle line wrapping
    wxBitmap tempBmp(1, 1);
    wxMemoryDC tempDc(tempBmp);
    tempDc.SetFont(font);

    // Calculate maximum width for text (leave small right margin)
    int maxWidth = buffer_width - x - (int)std::ceil(5 * scale);
    if (maxWidth <= 0) return;

    // Character-wrap the text into lines (breaks at any character)
    wxArrayString lines;
    wxString currentLine;

    for (size_t i = 0; i < text.length(); i++) {
        wxChar ch = text[i];

        // Handle newline characters
        if (ch == '\n') {
            lines.Add(currentLine);
            currentLine.clear();
            continue;
        }

        // Try adding this character to the current line
        wxString testLine = currentLine + ch;
        wxSize testSize = tempDc.GetTextExtent(testLine);

        if (testSize.GetWidth() > maxWidth && !currentLine.empty()) {
            // Current line is full, start a new line with this character
            lines.Add(currentLine);
            currentLine = ch;
        } else {
            // Add character to current line
            currentLine += ch;
        }
    }

    // Add the last line if not empty
    if (!currentLine.empty()) {
        lines.Add(currentLine);
    }

    // Measure total size needed
    int maxLineWidth = 0;
    int lineHeight = tempDc.GetCharHeight();
    // Tighter line spacing for compact display at native resolution
    int lineSpacing = lineHeight + 1;
    for (size_t i = 0; i < lines.GetCount(); i++) {
        wxSize lineSize = tempDc.GetTextExtent(lines[i]);
        if (lineSize.GetWidth() > maxLineWidth) {
            maxLineWidth = lineSize.GetWidth();
        }
    }

    int textWidth = maxLineWidth + 4;
    int textHeight = (int)(lines.GetCount() * lineSpacing) + 4;

    // Don't clamp bitmap size - let it be full size and clip during pixel copy
    if (textWidth <= 0 || textHeight <= 0) return;

    wxBitmap textBmp(textWidth, textHeight, 24);
    wxMemoryDC dc(textBmp);

    // Set up the DC for text rendering with bold red text
    dc.SetFont(font);
    dc.SetBackground(*wxBLACK_BRUSH);
    dc.Clear();
    dc.SetTextForeground(*wxRED);

    // Draw each line of text with compact spacing
    int currentY = 1;
    int drawLineSpacing = dc.GetCharHeight() + 1;
    for (size_t i = 0; i < lines.GetCount(); i++) {
        dc.DrawText(lines[i], 1, currentY);
        currentY += drawLineSpacing;
    }
    dc.SelectObject(wxNullBitmap);

    // Convert bitmap to image to access pixel data
    wxImage textImg = textBmp.ConvertToImage();
    const unsigned char* imgData = textImg.GetData();

    // Blend the text image into the buffer
    for (int ty = 0; ty < textHeight; ty++) {
        for (int tx = 0; tx < textWidth; tx++) {
            int bufX = x + tx;
            int bufY = y + ty;

            if (bufX >= buffer_width || bufY >= buffer_height) continue;

            // Get pixel from text image (always 24-bit RGB)
            int imgIdx = (ty * textWidth + tx) * 3;
            uint8_t r = imgData[imgIdx];
            (void)imgData[imgIdx + 1];  // g - unused
            (void)imgData[imgIdx + 2];  // b - unused

            // Calculate buffer position
            uint8_t* bufPtr = buffer + (bufY * pitch) + (bufX * bpp);

            // Threshold anti-aliased text to create crisp pixels
            // Use threshold of 100 (~39%) - balances crispness with capturing thin strokes (like 'e' bar)
            if (r > 100) {
                // Render as pure red for sharp, pixel-perfect text
                if (color_depth == 8) {
                    // 8-bit RGB332 format: bits 7-5=R, 4-2=G, 1-0=B
                    // Pure red = 0xE0 (all red bits set, green/blue zero)
                    *bufPtr = 0xE0;
                } else if (color_depth == 16) {
                    uint16_t* pixel = (uint16_t*)bufPtr;
                    // 16-bit RGB555 format: bits 14-10=R, 9-5=G, 4-0=B
                    // Pure red = 0x7C00 (all red bits set, green/blue zero)
                    *pixel = 0x7C00;
                } else if (color_depth == 24) {
                    // 24-bit RGB format (systemRedShift=3 means red at low byte)
                    bufPtr[0] = 255;  // Red
                    bufPtr[1] = 0;    // Green
                    bufPtr[2] = 0;    // Blue
                } else if (color_depth == 32) {
                    uint32_t* pixel = (uint32_t*)bufPtr;
                    *pixel = (0xff << systemRedShift);  // Pure red in 32-bit
                }
            }
        }
    }
}

#ifdef __WXGTK__
// Keeps a window that takes game keys out of the desktop's input method. wxGTK gives
// every custom-drawn window a GTK input method context, and on Wayland GTK's default
// one turns on text input for the focused surface, so the compositor hands its keys
// to the input method first. KDE Plasma 6's (plasma-keyboard) shows accented letters
// when a key is held, and to tell a hold from a tap it keeps back the press of every
// letter that has accents -- A, D, S, K, L, I, O -- until the key is released, then
// sends the press and the release together. The joypad saw each such key for no time
// at all: Down, Left, Right, A and B did nothing on the default bindings, while W and
// Enter worked. GTK's simple context composes dead keys itself and asks for no text
// input, so the keys arrive as they happen. Native controls (a dialog's text fields)
// have contexts of their own and keep the input method.
void KeepOutOfInputMethod(wxWindow* window) {
    if (!window)
        return;
    GtkIMContext* const context = window->m_imContext;
    if (context && GTK_IS_IM_MULTICONTEXT(context))
        gtk_im_multicontext_set_context_id(GTK_IM_MULTICONTEXT(context), "gtk-im-context-simple");
}
#endif

}  // namespace

int emulating;

IMPLEMENT_DYNAMIC_CLASS(GameArea, wxPanel)

GameArea::GameArea()
    : wxPanel(),
      panel(NULL),
      emusys(NULL),
      was_paused(false),
      rewind_time(0),
      do_rewind(false),
      rewind_mem(0),
      num_rewind_states(0),
      loaded(IMAGE_UNKNOWN),
      basic_width(GBAWidth),
      basic_height(GBAHeight),
      fullscreen(false),
      paused(false),
      pointer_blanked(false),
      mouse_active_time(0),
      render_observer_({config::OptionID::kDispBilinear,
                        config::OptionID::kDispFilterPlugin, config::OptionID::kDispRenderMethod,
                        config::OptionID::kDispIFB, config::OptionID::kDispStretch,
                        config::OptionID::kPrefVsync, config::OptionID::kSDLRenderer,
                        config::OptionID::kBitDepth, config::OptionID::kDispHDR,
                        config::OptionID::kDispDeepColor},
                       std::bind(&GameArea::ReinitPanel, this)),
      // kDispFilter is handled separately: a filter change can often be adopted
      // in place (no panel rebuild / no black flash), unlike the options above.
      // kDispDlssNr rides along: turning the post-pass on or off changes
      // whether the frame goes through the filter machinery at all, so it needs
      // the same rebuild, and SyncDlssNr() runs off the back of it. So does
      // kDispDlssNrStage, since the display-size stage changes the scale.
      disp_filter_observer_({config::OptionID::kDispFilter, config::OptionID::kDispDlssNr,
                             config::OptionID::kDispDlssNrStage},
                            std::bind(&GameArea::OnDispFilterChanged, this)),
      color_correction_auto_observer_(config::OptionID::kDispHDR,
                                      std::bind(&GameArea::ApplyAutoColorCorrection, this)),
      scale_observer_(config::OptionID::kDispScale, std::bind(&GameArea::AdjustSize, this, true)),
      gb_border_observer_(config::OptionID::kPrefBorderOn,
                          std::bind(&GameArea::OnGBBorderChanged, this, std::placeholders::_1)),
      gb_palette_observer_({config::OptionID::kGBPalette0, config::OptionID::kGBPalette1,
                            config::OptionID::kGBPalette2, config::OptionID::kPrefGBPaletteOption},
                           [](config::Option*) { CurrentGB().gbResetPalette(); }),
      gb_declick_observer_(
          config::OptionID::kSoundGBDeclicking,
          [&](config::Option* option) { CurrentGB().gbSoundSetDeclicking(option->GetBool()); }),
      lcd_filters_observer_({config::OptionID::kGBLCDFilter, config::OptionID::kGBADarken, config::OptionID::kGBLighten, config::OptionID::kDispColorCorrectionProfile, config::OptionID::kGBALCDFilter,
                             config::OptionID::kGBALCDFilterVariant, config::OptionID::kGBLCDFilterVariant,
                             config::OptionID::kDispColorCorrectionAuto,
                             config::OptionID::kDispHDRReferenceWhite, config::OptionID::kDispHDRPeakBrightness, config::OptionID::kDispHDRHighlightKnee, config::OptionID::kDispHDRShadowContrast},
                            std::bind(&GameArea::UpdateLcdFilter, this)),
      audio_rate_observer_(config::OptionID::kSoundAudioRate,
                           std::bind(&GameArea::OnAudioRateChanged, this)),
      audio_volume_observer_(config::OptionID::kSoundVolume,
                             std::bind(&GameArea::OnVolumeChanged, this, std::placeholders::_1)),
      audio_observer_({config::OptionID::kSoundAudioAPI, config::OptionID::kSoundAudioDevice,
                       config::OptionID::kSoundBuffers, config::OptionID::kSoundDSoundHWAccel,
                       config::OptionID::kSoundUpmix},
                      [&](config::Option*) { schedule_audio_restart_ = true; }) {
    SetSizer(new wxBoxSizer(wxVERTICAL));
    // all renderers prefer 32-bit
    // well, "simple" prefers 24-bit, but that's not available for filters
    systemColorDepth = (OPTION(kBitDepth) + 1) << 3;

    hq2x_init(32);
    Init_2xSaI(32);

    // Bind once here - panel creation happens repeatedly on filter changes,
    // and binding inside that block accumulates duplicate handlers, causing
    // OnSize to fire N times after N filter changes.
    this->Bind(wxEVT_SIZE, &GameArea::OnSize, this);

    window_displays_timer_.SetOwner(this);
    Bind(wxEVT_TIMER, [this](wxTimerEvent&) { RecheckWindowDisplays(); },
         window_displays_timer_.GetId());
    // A renderer's Wayland surface entering or leaving an output is the window
    // moving onto or off a monitor; the compositor never says where it is.
    WaylandSetOutputsChangedHandler([] {
        if (wxGetApp().frame && wxGetApp().frame->GetPanel())
            wxGetApp().frame->GetPanel()->ScheduleWindowDisplaysCheck();
    });

    // React to the on-screen controller option being toggled at runtime.
    osc_observer_ = std::make_unique<config::OptionsObserver>(
        config::OptionID::kUIShowOnScreenController,
        [this](config::Option*) { UpdateOnScreenController(); });

    // React to the hide-menu-bar option. On Android it is an immediate toggle:
    // hide the action bar (the top bar carrying the overflow menu) and the
    // system bars right away, and re-clamp the on-screen controller to the
    // grown content view. On desktop the option arms a mouse-idle auto-hide
    // (see HideMenuBar()), so only un-hiding needs to happen here.
    menu_bar_observer_ = std::make_unique<config::OptionsObserver>(
        config::OptionID::kUIHideMenuBar,
        [this](config::Option* option) {
#if defined(__WXQT__) && defined(__ANDROID__)
            VbamSetAndroidMenuBarHidden(option->GetBool());
            UpdateOnScreenController();
#else
            if (!option->GetBool())
                ShowMenuBar();
#endif
        });

#if defined(__WXQT__) && defined(__ANDROID__)
    // Apply the persisted state once at startup; later changes arrive through
    // the observer above.
    VbamSetAndroidMenuBarHidden(gopts.hide_menu_bar);
#endif
}

// Returns a valid override key for the loaded GBA ROM.
// Uses the 4-char game code if all bytes are printable ASCII,
// otherwise falls back to "CRC_XXXXXXXX" using zlib crc32.
static wxString gbaGetOverrideId() {
    bool valid = true;
    for (int i = 0; i < 4; i++) {
        uint8_t c = CurrentGBA().g_rom[0xac + i];
        if (c < 0x21 || c > 0x7e) { valid = false; break; }
    }
    if (valid)
        return wxString((const char*)&CurrentGBA().g_rom[0xac], wxConvLibc, 4);
    uint32_t romcrc = crc32(0L, CurrentGBA().g_rom, CurrentGBA().gbaGetRomSize());
    return wxString::Format(wxT("CRC_%08X"), romcrc);
}

void GameArea::LoadGame(const wxString& load_path)
{
    // The Android file picker hands back Storage-Access-Framework content://
    // URIs; resolve them to a real local file the stdio ROM loader can open.
    wxString name = VbamResolveAndroidContentUri(load_path);
    // macOS App Sandbox: a ROM named on the command line (or a Recent entry
    // whose bookmark is gone) is not readable until the user grants it.
    name = macsandbox::RequestAccess(
        name,
        wxString::Format(_("VisualBoyAdvance-M needs your permission to open \"%s\". "
                           "Allow this folder to open it and any other ROM in it "
                           "from now on, or choose the file alone."),
                         wxFileName(name).GetFullName()),
        _("Allow"));
    rom_scene_rls = "-";
    rom_scene_rls_name = "-";
    rom_name = "";
    // fex just crashes if file does not exist and it's compressed,
    // so check first
    wxFileName fnfn(name);
    bool badfile = !fnfn.IsFileReadable();

    // if path was relative, look for it before giving up
    if (badfile && !fnfn.IsAbsolute()) {
        wxString rp = fnfn.GetPath();

        // can't really decide which dir to use, so try GBA first, then GB
        const wxString gba_rom_dir = OPTION(kGBAROMDir);
        if (!wxGetApp().GetAbsolutePath(gba_rom_dir).empty()) {
            fnfn.SetPath(wxGetApp().GetAbsolutePath(gba_rom_dir) + wxFileName::GetPathSeparator() + rp);
            badfile = !fnfn.IsFileReadable();
        }

        const wxString gb_rom_dir = OPTION(kGBROMDir);
        if (badfile && !wxGetApp().GetAbsolutePath(gb_rom_dir).empty()) {
            fnfn.SetPath(wxGetApp().GetAbsolutePath(gb_rom_dir) + wxFileName::GetPathSeparator() + rp);
            badfile = !fnfn.IsFileReadable();
        }

        const wxString gbc_rom_dir = OPTION(kGBGBCROMDir);
        if (badfile && !wxGetApp().GetAbsolutePath(gbc_rom_dir).empty()) {
            fnfn.SetPath(wxGetApp().GetAbsolutePath(gbc_rom_dir) + wxFileName::GetPathSeparator() + rp);
            badfile = !fnfn.IsFileReadable();
        }
    }

    // auto-conversion of wxCharBuffer to const char * seems broken
    // so save underlying wxCharBuffer (or create one of none is used)
    wxCharBuffer fnb(UTF8(fnfn.GetFullPath()));
    const char* fn = fnb.data();
    IMAGE_TYPE t = badfile ? IMAGE_UNKNOWN : utilFindType(fn);

    if (t == IMAGE_UNKNOWN) {
        wxString s;
        s.Printf(_("%s is not a valid ROM file"), name.mb_str());
        wxMessageDialog dlg(GetParent(), s, _("Problem loading file"), wxOK | wxICON_ERROR);
        dlg.ShowModal();
        return;
    }

    {
        wxConfigBase* cfg = wxConfigBase::Get();

        if (!OPTION(kGenFreezeRecent)) {
            gopts.recent->AddFileToHistory(name);
            wxGetApp().frame->ResetRecentAccelerators();
            cfg->SetPath("/Recent");
            gopts.recent->Save(*cfg);
            cfg->SetPath("/");
            cfg->Flush();
        }
    }

    StartGame(name, fnfn, t, false);
}

void GameArea::LoadNoCartridge()
{
    rom_scene_rls = "-";
    rom_scene_rls_name = "-";
    rom_name = "";
    // Not a file: what the saved states and the window are named after.
    wxString sender = wxT("Single-Pak");
#ifndef NO_LINK
    if (wxGetApp().frame->GetConfiguredLinkMode() == LINK_GAMECUBE_DOLPHIN)
        sender = wxT("GameCube");
#endif
    StartGame(wxString(), wxFileName(wxGetApp().GetDataDir(), sender), IMAGE_GBA, true);
}

void GameArea::StartGame(const wxString& name, const wxFileName& fnfn, IMAGE_TYPE t,
                         bool no_cartridge)
{
    // auto-conversion of wxCharBuffer to const char * seems broken
    // so save underlying wxCharBuffer (or create one of none is used)
    const wxCharBuffer fnb(UTF8(fnfn.GetFullPath()));
    const char* fn = fnb.data();

    UnloadGame();
    // strip extension from actual game file name
    // FIXME: save actual file name of archive so patches & cheats can
    // be loaded from archive
    // FIXME: if archive name does not match game name, prepend archive
    // name to uniquify game name
    loaded_game = fnfn;
    loaded_game.ClearExt();
    loaded_game.MakeAbsolute();
    loaded_rom_path.clear();
    if (!no_cartridge) {
        wxFileName rom_file = fnfn;
        rom_file.MakeAbsolute();
        loaded_rom_path = rom_file.GetFullPath();
    }

    // macOS App Sandbox: the ROM reached us through a file dialog, drag and
    // drop or Launch Services, which grants access to that one file for this
    // process only. Bookmark it so the Recent menu can reopen it next launch.
    if (!no_cartridge)
        macsandbox::RememberPath(fnfn.GetFullPath());
    // load patch, if enabled
    // note that it is difficult to load from archive due to
    // ../common/Patch.cpp depending on opening the file itself and doing
    // lots of seeking & such.  The only way would be to copy the patch
    // out to a temporary file and load it (and can't just use
    // AssignTempFileName because it needs correct extension)
    // too much trouble for now, though
    bool loadpatch = !no_cartridge && OPTION(kPrefAutoPatch);
    wxFileName pfn = loaded_game;
    int ovSaveType = 0;

    if (loadpatch) {
        // SetExt may strip something off by accident, so append to text instead
        // pfn.SetExt(wxT("ips")
        pfn.SetFullName(pfn.GetFullName() + wxT(".ips"));

        if (!pfn.IsFileReadable()) {
            pfn.SetExt(wxT("ups"));

            if (!pfn.IsFileReadable()) {
                pfn.SetExt(wxT("bps"));

                if (!pfn.IsFileReadable()) {
                    pfn.SetExt(wxT("ppf"));
                    loadpatch = pfn.IsFileReadable();
                }
            }
        }
    }
    loaded_patch_path = loadpatch ? pfn.GetFullPath() : wxString();

    if (t == IMAGE_GB) {
        if (!CurrentGB().gbLoadRom(fn)) {
            wxString s;
            s.Printf(_("Unable to load Game Boy ROM %s"), name.mb_str());
            wxMessageDialog dlg(GetParent(), s, _("Problem loading file"), wxOK | wxICON_ERROR);
            dlg.ShowModal();
            return;
        }

        if (loadpatch) {
            CurrentGB().gbApplyPatch(UTF8(pfn.GetFullPath()));
        }

        // Apply overrides.
        wxFileConfig* cfg = wxGetApp().gb_overrides_.get();
        const std::string& title = CurrentGB().g_gbCartData.title();
        if (cfg->HasGroup(title)) {
            cfg->SetPath(title);
            coreOptions.gbPrinterEnabled = cfg->Read("gbPrinter", coreOptions.gbPrinterEnabled);
            cfg->SetPath("/");
        }

        // start sound; this must happen before CPU stuff
        gb_effects_config.enabled = OPTION(kSoundGBEnableEffects);
        gb_effects_config.surround = OPTION(kSoundGBSurround);
        gb_effects_config.echo = (float)OPTION(kSoundGBEcho) / 100.0;
        gb_effects_config.stereo = (float)OPTION(kSoundGBStereo) / 100.0;
        // soundInit() silently falls back to the null (timer-paced) driver when
        // the selected driver can't initialize, so a failed audio device is not
        // a fatal, user-facing error -- suppress the driver's error dialog while
        // it tries.
        {
            wxLogNull no_sound_error_dialog;
            soundInit();
        }
        soundSetEnable(gopts.sound_en);
        CurrentGB().gbSoundSetSampleRate(GetSampleRate());
        // this **MUST** be called **AFTER** setting sample rate because the core calls soundInit()
        soundSetThrottle(coreOptions.EffectiveThrottle());
        CurrentGB().gbGetHardwareType();


        // Disable bios loading when using colorizer hack.
        if (OPTION(kPrefUseBiosGB) && OPTION(kGBColorizerHack)) {
            wxLogError(_("Cannot use Game Boy BIOS file when Colorizer Hack is enabled, disabling Game Boy BIOS file."));
            OPTION(kPrefUseBiosGB) = false;
        }

        // Set up the core for the colorizer hack.
        CurrentGB().setColorizerHack(OPTION(kGBColorizerHack));

        // Load BIOS for the actual system being emulated
        // gbHardware: 1=GB, 2=GBC, 4=SGB/SGB2, 8=GBA
        // Only load BIOS for GB and GBC modes
        bool use_bios = false;
        wxString bios_file;

        if (CurrentGB().gbHardware == 2) {
            // Game Boy Color
            use_bios = OPTION(kPrefUseBiosGBC).Get();
            bios_file = OPTION(kGBGBCBiosFile).Get();
        } else if (CurrentGB().gbHardware == 1) {
            // Game Boy
            use_bios = OPTION(kPrefUseBiosGB).Get();
            bios_file = OPTION(kGBBiosFile).Get();
        }

        bios_file = VbamResolveAndroidContentUri(bios_file);

        // For SGB/SGB2 (4) and GBA (8), use_bios remains false (no BIOS loaded)

        CurrentGB().gbCPUInit(bios_file.To8BitData().data(), use_bios);

        if (use_bios && !coreOptions.useBios) {
            wxLogError(_("Could not load BIOS %s"), bios_file);
            // could clear use flag & file name now, but better to force
            // user to do it
        }

        CurrentGB().gbReset();

        if (OPTION(kPrefBorderOn)) {
            basic_width = CurrentGB().gbBorderLineSkip = SGBWidth;
            basic_height = SGBHeight;
            CurrentGB().gbBorderColumnSkip = (SGBWidth - GBWidth) / 2;
            CurrentGB().gbBorderRowSkip = (SGBHeight - GBHeight) / 2;
        } else {
            basic_width = CurrentGB().gbBorderLineSkip = GBWidth;
            basic_height = GBHeight;
            CurrentGB().gbBorderColumnSkip = CurrentGB().gbBorderRowSkip = 0;
        }

        emusys = &CurrentGB();
    } else /* if(t == IMAGE_GBA) */
    {
        rom_size = no_cartridge ? CurrentGBA().CPULoadNoCartridge() : CurrentGBA().CPULoadRom(fn);
        if (!rom_size) {
            wxString s;
            s.Printf(_("Unable to load Game Boy Advance ROM %s"), name.mb_str());
            wxMessageDialog dlg(GetParent(), s, _("Problem loading file"), wxOK | wxICON_ERROR);
            dlg.ShowModal();
            return;
        }

        rom_crc32 = crc32(0L, CurrentGBA().g_rom, rom_size);

        if (loadpatch) {
            // don't use real rom size or it might try to resize rom[]
            // instead, use known size of rom[]
            int size = 0x2000000 < rom_size ? 0x2000000 : rom_size;
            applyPatch(UTF8(pfn.GetFullPath()), &CurrentGBA().g_rom, &size);
            // that means we no longer really know rom_size either <sigh>

            CurrentGBA().gbaUpdateRomSize(size);
        }


        wxFileConfig* cfg = wxGetApp().overrides_.get();
        wxString id = gbaGetOverrideId();

        if (no_cartridge) {
            CurrentGBA().rtcEnable(false);
            coreOptions.mirroringEnable = false;
        // Check for game-specific overrides based on ROM ID
        } else if (cfg->HasGroup(id)) {
            cfg->SetPath(id);
            // Apply RTC override
            bool enable_rtc = cfg->Read(wxT("rtcEnabled"), coreOptions.rtcEnabled);
            CurrentGBA().rtcEnable(enable_rtc);

            // Set Flash size from config; fallback to global preference
            int fsz = cfg->Read(wxT("flashSize"), (long)0);

            if (fsz != 0x10000 && fsz != 0x20000)
                fsz = 0x10000 << OPTION(kPrefFlashSize);

            CurrentGBA().flashSetSize(fsz);
            // Set save type from override; fallback to detection if set to Auto (0)
            ovSaveType = cfg->Read(wxT("saveType"), coreOptions.cpuSaveType);

            if (ovSaveType < 0 || ovSaveType > 5)
                ovSaveType = 0;

            if (ovSaveType == 0) {
                CurrentGBA().flashDetectSaveType(rom_size);
            } else {
                coreOptions.saveType = ovSaveType;
            }

            // Initialize eepromMask to prevent DMA freeze on un-initialized battery
            if (coreOptions.saveType == GBA_SAVE_EEPROM) {
                CurrentGBA().eepromSetSize(SIZE_EEPROM_512);
            }

            // Apply ROM mirroring and reset path
            coreOptions.mirroringEnable = cfg->Read(wxT("mirroringEnabled"), (long)1);
            cfg->SetPath(wxT("/"));
        } else {
            // Apply global defaults for games without specific overrides
            CurrentGBA().rtcEnable(coreOptions.rtcEnabled);
            CurrentGBA().flashSetSize(0x10000 << OPTION(kPrefFlashSize));

            // Determine save type based on global preference or internal detection
            if (coreOptions.cpuSaveType < 0 || coreOptions.cpuSaveType > 5)
                coreOptions.cpuSaveType = 0;

            if (coreOptions.cpuSaveType == 0) {
                CurrentGBA().flashDetectSaveType(rom_size);
            } else {
                coreOptions.saveType = coreOptions.cpuSaveType;
            }

            // Initialize eepromMask to prevent DMA freeze on un-initialized battery
            if (coreOptions.saveType == GBA_SAVE_EEPROM) {
                CurrentGBA().eepromSetSize(SIZE_EEPROM_512);
            }

            // Disable mirroring by default
            coreOptions.mirroringEnable = false;
        }

        CurrentGBA().doMirroring(coreOptions.mirroringEnable);
        // start sound; this must happen before CPU stuff
        // soundInit() silently falls back to the null (timer-paced) driver when
        // the selected driver can't initialize, so a failed audio device is not
        // a fatal, user-facing error -- suppress the driver's error dialog while
        // it tries.
        {
            wxLogNull no_sound_error_dialog;
            soundInit();
        }
        soundSetEnable(gopts.sound_en);
        soundSetSampleRate(GetSampleRate());
        // this **MUST** be called **AFTER** setting sample rate because the core calls soundInit()
        soundSetThrottle(coreOptions.EffectiveThrottle());
        soundFiltering = (float)OPTION(kSoundGBAFiltering) / 100.0f;

        CurrentGBA().rtcEnableRumble(true);

        // The Android file picker hands back Storage-Access-Framework content://
        // URIs; resolve them to a real local file the stdio loader can open.
        const wxString bios_file = VbamResolveAndroidContentUri(gopts.gba_bios);

        CurrentGBA().CPUInit(UTF8(bios_file), OPTION(kPrefUseBiosGBA));

        if (OPTION(kPrefUseBiosGBA) && !coreOptions.useBios) {
            wxLogError(_("Could not load BIOS %s"), gopts.gba_bios.mb_str());
            // could clear use flag & file name now, but better to force
            // user to do it
        }

        CurrentGBA().CPUReset();
        basic_width = GBAWidth;
        basic_height = GBAHeight;
        emusys = &CurrentGBA();
    }

    // Set sound volume. The --mute command-line switch forces silence for the
    // session without altering the saved volume.
    soundSetVolume(wxGetApp().mute ? 0.0 : (float)OPTION(kSoundVolume) / 100.0);

    if (OPTION(kGeomFullScreen)) {
        GameArea::ShowFullScreen(true);
    }

    loaded = t;
    SetFrameTitle();
    SetFocus();
    // Use custom geometry
    AdjustSize(false);
    // The overlay controller lays itself out around the picture, whose shape
    // (basic_width/height) just changed; a maximized/fullscreen window gets no
    // resize event from AdjustSize() to trigger this for us.
    UpdateOnScreenController();
    emulating = true;
    was_paused = true;
    schedule_audio_restart_ = false;
    MainFrame* mf = wxGetApp().frame;
    mf->cmd_enable &= ~(CMDEN_GB | CMDEN_GBA);
    mf->cmd_enable |= ONLOAD_CMDEN;
    mf->cmd_enable |= loaded == IMAGE_GB ? CMDEN_GB : (CMDEN_GBA | CMDEN_NGDB_GBA);
    mf->enable_menus();
#ifndef NO_LINK
    CurrentGB().gbSerialFunction = gbStartLink;

    // The effective link protocol depends on the ROM class (GB serial vs
    // GBA cable). If a local (IPC) link is attached in the wrong mode,
    // re-attach in the right one; never tear down an established network
    // session behind the user's back.
    //
    // A network session that dropped and is reconnecting or being resumed
    // was for the game that was loaded before: stop it.
    if (IsLinkReconnecting() || IsLinkResuming()) {
        CloseLink();
        systemScreenMessage(_("Link stopped"));
        mf->EnableNetworkMenu();
    }
    {
        const LinkMode active = GetLinkMode();
        const LinkMode wanted = mf->GetConfiguredLinkMode(); // ROM-aware

        if (active != LINK_DISCONNECTED && active != wanted) {
            const bool ipc_swap =
                (active == LINK_CABLE_IPC || active == LINK_GAMEBOY_IPC) &&
                (wanted == LINK_CABLE_IPC || wanted == LINK_GAMEBOY_IPC);

            if (ipc_swap) {
                CloseLink();

                if (InitLink(wanted, &CurrentGB(), &CurrentGBA()) != LINK_OK)
                    CloseLink();
                else if (wanted == LINK_GAMEBOY_IPC)
                    gbInitLink(); // gbReset already ran above
            } else {
                systemScreenMessage(
                    _("Active link mode does not match this ROM; use Options > Link > Start Link to reconnect."));
            }
        }
    }
#else
    CurrentGB().gbSerialFunction = nullptr;
#endif

    SuspendScreenSaver();

    // probably only need to do this for GB carts
    if (coreOptions.gbPrinterEnabled)
        CurrentGB().gbSerialFunction = [](uint8_t b) { return CurrentGB().gbPrinterSend(b); };

    // probably only need to do this for GBA carts
    CurrentGBA().agbPrintEnable(OPTION(kPrefAgbPrint));

    // set frame skip based on ROM type
    const int frame_skip = OPTION(kPrefFrameSkip);
    if (frame_skip != -1) {
        systemFrameSkip = frame_skip;
    }

    // load battery and/or saved state
    recompute_dirs();
    mf->update_state_ts(true);
    bool did_autoload = !no_cartridge && OPTION(kGenAutoLoadLastState) ? LoadState() : false;

    if (!no_cartridge && (!did_autoload || coreOptions.skipSaveGameBattery)) {
        wxString bname = loaded_game.GetFullName();
#ifndef NO_LINK
        // MakeInstanceFilename doesn't do wxString, so just add slave ID here
        int playerId = GetLinkPlayerId();

        if (playerId >= 0) {
            bname.append(wxT('-'));
            bname.append(wxChar(wxT('1') + playerId));
        }

#endif
        bname.append(wxT(".sav"));
        wxFileName bat(batdir, bname);

        if (emusys->emuReadBattery(UTF8(bat.GetFullPath()))) {
            wxString msg;
            msg.Printf(_("Loaded battery %s"), bat.GetFullPath().wc_str());
            systemScreenMessage(msg);

            if (coreOptions.cpuSaveType == 0 && ovSaveType == 0 && t == IMAGE_GBA) {
                switch (bat.GetSize().GetValue()) {
                case 0x200:
                case 0x2000:
                    coreOptions.saveType = GBA_SAVE_EEPROM;
                    CurrentGBA().eepromSetSize(bat.GetSize().GetValue());
                    break;

                case 0x8000:
                    coreOptions.saveType = GBA_SAVE_SRAM;
                    break;

                case 0x10000:
                    if (coreOptions.saveType == GBA_SAVE_EEPROM || coreOptions.saveType == GBA_SAVE_SRAM)
                        break;
                    break;

                case 0x20000:
                    coreOptions.saveType = GBA_SAVE_FLASH;
                    CurrentGBA().flashSetSize(bat.GetSize().GetValue());
                    break;

                default:
                    break;
                }

                CurrentGBA().SetSaveType(coreOptions.saveType);
            }
        }

        // forget old save writes
        ActiveSaveUpdateCounter() = SYSTEM_SAVE_NOT_UPDATED;
    }

    // do an immediate rewind save
    // even if loaded from state file: not smart enough yet to just
    // do a reset or load from state file when # rewinds == 0
    do_rewind = gopts.rewind_interval > 0;
    // FIXME: backup battery file (useful if game name conflict)
    cheats_dirty = (did_autoload && !coreOptions.skipSaveGameCheats) || (loaded == IMAGE_GB ? CurrentGB().gbCheatNumber > 0 : CurrentGBA().cheatsNumber > 0);

    if (OPTION(kPrefAutoSaveLoadCheatList) && (!did_autoload || coreOptions.skipSaveGameCheats)) {
        wxFileName cfn = loaded_game;
        // SetExt may strip something off by accident, so append to text instead
        cfn.SetFullName(cfn.GetFullName() + wxT(".clt"));

        if (cfn.IsFileReadable()) {
            bool cld;

            if (loaded == IMAGE_GB)
                cld = CurrentGB().gbCheatsLoadCheatList(UTF8(cfn.GetFullPath()));
            else
                cld = CurrentGBA().cheatsLoadCheatList(UTF8(cfn.GetFullPath()));

            if (cld) {
                systemScreenMessage(_("Loaded cheats"));
                cheats_dirty = false;
            }
        }
    }

#ifndef NO_LINK
    if (OPTION(kGBALinkAuto)) {
        BootLink(mf->GetConfiguredLinkMode(), UTF8(gopts.link_host),
                 OPTION(kGBALinkFast), gopts.link_num_players);
    }

    // The title and the link menu were set earlier in the load, before either
    // the boot attach above or the IPC mode swap further up could assign a
    // player id, so both need a second pass here to pick the session up.
    SetFrameTitle();
    mf->EnableNetworkMenu();
#endif

#if defined(VBAM_ENABLE_DEBUGGER)
    if (OPTION(kPrefGDBBreakOnLoad)) {
        mf->GDBBreak();
    }
#endif  // defined(VBAM_ENABLE_DEBUGGER)
}

void GameArea::SetFrameTitle()
{
    wxString tit = wxT("");

    if (loaded != IMAGE_UNKNOWN) {
        tit.append(loaded_game.GetFullName());
        tit.append(wxT(" - "));
    }

    tit.append(wxT("VisualBoyAdvance-M "));
    tit.append(kVbamVersion);

#ifndef NO_LINK
    int playerId = GetLinkPlayerId();

    if (playerId >= 0) {
        tit.append(_(" player "));
        tit.append(wxChar(wxT('1') + playerId));
    }

#endif
    wxGetApp().frame->SetTitle(tit);
}

// Get system name string for the currently loaded ROM
// Returns expanded system name based on the ROM type
static wxString GetCurrentSystemName(IMAGE_TYPE game_type) {
    if (game_type == IMAGE_GBA)
        return wxT("GameBoy Advance");

    // For Game Boy ROMs, check for GBC and SGB modes
    if (game_type == IMAGE_GB) {
        if (CurrentGB().gbCgbMode)
            return wxT("GameBoy Color");
        if (CurrentGB().gbSgbMode)
            return wxT("Super GameBoy");
        return wxT("GameBoy");
    }

    return wxT("GameBoy Advance");
}

// Expand %s in path to system name
static wxString ExpandSystemPath(const wxString& path, IMAGE_TYPE game_type) {
    wxString result = path;
    if (result.Contains(wxT("%s"))) {
        wxString system_name = GetCurrentSystemName(game_type);
        result.Replace(wxT("%s"), system_name);
    }
    return result;
}

void GameArea::recompute_dirs()
{
    batdir = ExpandSystemPath(OPTION(kGenBatteryDir), loaded);

    // macOS App Sandbox: the ROM's folder is usually not accessible (a ROM
    // opened from a dialog grants access to that file only), so the default
    // and the fallback are <container home>/Saves instead (see macsandbox.h)
    // -- unless the user granted the folder itself, and then the .sav files
    // already sitting beside the ROMs are the ones to use.
    const wxString sandbox_saves = macsandbox::SavesDir();

    if (batdir.empty()) {
        batdir = sandbox_saves.empty() || wxIsWritable(loaded_game.GetPath())
                     ? loaded_game.GetPathWithSep()
                     : sandbox_saves;
    } else {
        batdir = wxGetApp().GetAbsolutePath(batdir);
        // Try to create the directory if it doesn't exist
        if (!wxFileName::DirExists(batdir)) {
            if (!wxFileName::Mkdir(batdir, 0777, wxPATH_MKDIR_FULL)) {
                wxMessageBox(
                    wxString::Format(_("Could not create Native Saves directory:\n%s\n\nPlease check your configured path in Options > Directories."), batdir),
                    _("Directory Error"),
                    wxOK | wxICON_ERROR);
            }
        }
    }

    if (!wxIsWritable(batdir)) {
        batdir = sandbox_saves.empty() ? wxGetApp().GetDataDir() : sandbox_saves;
    }

    statedir = ExpandSystemPath(OPTION(kGenStateDir), loaded);

    if (statedir.empty()) {
        statedir = loaded_game.GetPathWithSep();
    } else {
        statedir = wxGetApp().GetAbsolutePath(statedir);
        // Try to create the directory if it doesn't exist
        if (!wxFileName::DirExists(statedir)) {
            if (!wxFileName::Mkdir(statedir, 0777, wxPATH_MKDIR_FULL)) {
                wxMessageBox(
                    wxString::Format(_("Could not create Emulator Saves directory:\n%s\n\nPlease check your configured path in Options > Directories."), statedir),
                    _("Directory Error"),
                    wxOK | wxICON_ERROR);
            }
        }
    }

    if (!wxIsWritable(statedir)) {
        statedir = wxGetApp().GetDataDir();
    }
}

void GameArea::UnloadGame(bool destruct)
{
    if (!emulating)
        return;

    // last opportunity to autosave cheats
    if (OPTION(kPrefAutoSaveLoadCheatList) && cheats_dirty) {
        wxFileName cfn = loaded_game;
        // SetExt may strip something off by accident, so append to text instead
        cfn.SetFullName(cfn.GetFullName() + wxT(".clt"));

        if (loaded == IMAGE_GB) {
            if (!CurrentGB().gbCheatNumber)
                wxRemoveFile(cfn.GetFullPath());
            else
                CurrentGB().gbCheatsSaveCheatList(UTF8(cfn.GetFullPath()));
        } else {
            if (!CurrentGBA().cheatsNumber)
                wxRemoveFile(cfn.GetFullPath());
            else
                CurrentGBA().cheatsSaveCheatList(UTF8(cfn.GetFullPath()));
        }
    }

#ifndef NO_LINK
    // A button press client: the session ends with the game, and the
    // server's game sends its last battery save back first (CloseLink()
    // waits for it), for the battery file below.
    if (LinkButtonsClientActive())
        CloseLink();
#endif

    // if timer was counting down for save, go ahead and save
    // this might not be safe, though..
    if (ActiveSaveUpdateCounter() > SYSTEM_SAVE_NOT_UPDATED) {
        SaveBattery();
    }

    MainFrame* mf = wxGetApp().frame;
#ifndef NO_FFMPEG
    snd_rec.Stop();
    vid_rec.Stop();
    // Both recorders have closed their files, so any staged output can now be
    // handed over to the document the user picked.
    FinishSoundRecording();
    FinishVidRecording();
#endif
    systemStopGameRecording();
    systemStopGamePlayback();

#if defined(VBAM_ENABLE_DEBUGGER)
    CurrentGBA().debugger = false;
    remoteCleanUp();
    mf->cmd_enable |= CMDEN_NGDB_ANY;
#endif  // VBAM_ENABLE_DEBUGGER

    if (loaded == IMAGE_GB) {
        CurrentGB().gbCleanUp();
        CurrentGB().gbCheatRemoveAll();

        // Reset overrides.
        coreOptions.gbPrinterEnabled = OPTION(kPrefGBPrinter);
    } else if (loaded == IMAGE_GBA) {
        CurrentGBA().CPUCleanUp();
        CurrentGBA().cheatsDeleteAll(false);
    }

    UnsuspendScreenSaver();
    emulating = false;
    loaded = IMAGE_UNKNOWN;
    emusys = NULL;
    soundShutdown();

    disableKeyboardBackgroundInput();

    if (destruct)
        return;

    // in destructor, panel should be auto-deleted by wx since all panels
    // are derived from a window attached as child to GameArea
    ResetPanel();

    // close any game-related viewer windows
    // in destructor, viewer windows are in process of being deleted anyway
    while (!mf->popups.empty())
        mf->popups.front()->Close(true);

    // remaining items are GUI updates that should not be needed in destructor
    SetFrameTitle();
    mf->cmd_enable &= UNLOAD_CMDEN_KEEP;
    mf->update_state_ts(true);
    mf->enable_menus();
#ifndef NO_LINK
    mf->EnableNetworkMenu();
#endif
    mf->ResetCheatSearch();

    if (rewind_mem)
        num_rewind_states = 0;
}

bool GameArea::LoadState()
{
    int slot = wxGetApp().frame->newest_state_slot();

    if (slot < 1)
        return false;

    return LoadState(slot);
}

bool GameArea::LoadState(int slot)
{
    wxString fname;
    fname.Printf(SAVESLOT_FMT, game_name().wc_str(), slot);
    return LoadState(wxFileName(statedir, fname));
}

bool GameArea::LoadState(const wxFileName& fname)
{
    // FIXME: first save to backup state if not backup state
    bool ret = emusys->emuReadState(UTF8(fname.GetFullPath()));

    if (ret && num_rewind_states) {
        MainFrame* mf = wxGetApp().frame;
        mf->cmd_enable &= ~CMDEN_REWIND;
        mf->enable_menus();
        num_rewind_states = 0;
        // do an immediate rewind save
        // even if loaded from state file: not smart enough yet to just
        // do a reset or load from state file when # rewinds == 0
        do_rewind = true;
        rewind_time = gopts.rewind_interval * 6;
    }

    if (ret) {
        // forget old save writes
        ActiveSaveUpdateCounter() = SYSTEM_SAVE_NOT_UPDATED;
        // no point in blending after abrupt change
        InterframeClear();
        // frame rate calc should probably reset as well
        was_paused = true;
        // save state had a screen frame, so draw it
        systemDrawScreen();
    }

    wxString msg;
    msg.Printf(ret ? _("Loaded state %s") : _("Error loading state %s"),
        fname.GetFullPath().wc_str());
    systemScreenMessage(msg);
    return ret;
}

bool GameArea::SaveState()
{
    return SaveState(wxGetApp().frame->oldest_state_slot());
}

bool GameArea::SaveState(int slot)
{
    wxString fname;
    fname.Printf(SAVESLOT_FMT, game_name().wc_str(), slot);
    return SaveState(wxFileName(statedir, fname));
}

bool GameArea::SaveState(const wxFileName& fname)
{
    // FIXME: first copy to backup state if not backup state
    bool ret = emusys->emuWriteState(UTF8(fname.GetFullPath()));
    wxGetApp().frame->update_state_ts(true);
    wxString msg;
    msg.Printf(ret ? _("Saved state %s") : _("Error saving state %s"),
        fname.GetFullPath().wc_str());
    systemScreenMessage(msg);
    return ret;
}

void GameArea::SaveBattery()
{
    // MakeInstanceFilename doesn't do wxString, so just add slave ID here
    wxString bname = game_name();
#ifndef NO_LINK
    int playerId = GetLinkPlayerId();

    if (playerId >= 0) {
        bname.append(wxT('-'));
        bname.append(wxChar(wxT('1') + playerId));
    }

#endif
    bname.append(wxT(".sav"));
    wxFileName bat(batdir, bname);
    bat.Mkdir(0777, wxPATH_MKDIR_FULL);
    wxString fn = bat.GetFullPath();

    // FIXME: add option to support ring of backups
    // of course some games just write battery way too often for such
    // a thing to be useful
    if (!emusys->emuWriteBattery(UTF8(fn)))
        wxLogError(_("Error writing battery %s"), fn.mb_str());

    ActiveSaveUpdateCounter() = SYSTEM_SAVE_NOT_UPDATED;
}

void GameArea::AddBorder()
{
    if (basic_width != GBWidth)
        return;

    basic_width = SGBWidth;
    basic_height = SGBHeight;
    CurrentGB().gbBorderLineSkip = SGBWidth;
    CurrentGB().gbBorderColumnSkip = (SGBWidth - GBWidth) / 2;
    CurrentGB().gbBorderRowSkip = (SGBHeight - GBHeight) / 2;
    AdjustSize(false);
    wxGetApp().frame->Fit();
    GetSizer()->Detach(panel->GetWindow());
    ReinitPanel();
}

void GameArea::DelBorder()
{
    if (basic_width != SGBWidth)
        return;

    basic_width = GBWidth;
    basic_height = GBHeight;
    CurrentGB().gbBorderLineSkip = GBWidth;
    CurrentGB().gbBorderColumnSkip = CurrentGB().gbBorderRowSkip = 0;
    AdjustSize(false);
    wxGetApp().frame->Fit();
    GetSizer()->Detach(panel->GetWindow());
    ReinitPanel();
}

namespace {

// The display scale to size the window by. On classic Mac OS (wxRetro68) the
// screen is often 640x480 or smaller, where the default 3x does not fit and
// the window would hang off the screen with its title and menu bars out of
// reach; there the scale comes down until the window fits.
double FittingDisplayScale(int basic_width, int basic_height) {
    double scale = OPTION(kDispScale);
#if defined(__WXRETRO68__)
    wxWindow* frame = wxGetApp().frame;
    if (!frame)
        return scale;
    int display = wxDisplay::GetFromWindow(frame);
    if (display == wxNOT_FOUND)
        display = 0;
    const wxRect area = wxDisplay(static_cast<unsigned>(display)).GetClientArea();
    const wxSize chrome = frame->GetSize() - frame->GetClientSize();
    while (scale > 1 &&
           (std::ceil(basic_width * scale) + chrome.x > area.width ||
            std::ceil(basic_height * scale) + chrome.y > area.height)) {
        scale = std::max(1.0, scale - 1);
    }
#else
    (void)basic_width;
    (void)basic_height;
#endif
    return scale;
}

}  // namespace

void GameArea::AdjustMinSize()
{
    wxWindow* frame           = wxGetApp().frame;
#if defined(__ANDROID__)
    // The Android window is a fixed fullscreen surface. Inflating the min size
    // by the large hi-DPI factor makes it exceed the screen, clipping/zooming
    // the image. Use the unscaled native size and let the fullscreen window and
    // sizer size the panel; DrawImage() then aspect-fits the frame to it.
    const wxSize android_min(basic_width, basic_height);
    SetMinSize(android_min);
    frame->SetMinSize(frame->ClientToWindowSize(android_min));
    return;
#endif
    double dpi_scale_factor = widgets::DPIScaleFactorForWindow(this);
    const double display_scale = FittingDisplayScale(basic_width, basic_height);

    // note: could safely set min size to 1x or less regardless of video_scale
    // but setting it to scaled size makes resizing to default easier
    wxSize sz((std::ceil(basic_width * display_scale) * dpi_scale_factor),
              (std::ceil(basic_height * display_scale) * dpi_scale_factor));
    SetMinSize(sz);
#if wxCHECK_VERSION(2, 8, 8)
    sz = frame->ClientToWindowSize(sz);
#else
    sz += frame->GetSize() - frame->GetClientSize();
#endif
    frame->SetMinSize(sz);
}

void GameArea::LowerMinSize()
{
    wxWindow* frame           = wxGetApp().frame;
    double dpi_scale_factor = widgets::DPIScaleFactorForWindow(this);

    wxSize sz(std::ceil(basic_width * dpi_scale_factor),
              std::ceil(basic_height * dpi_scale_factor));

    SetMinSize(sz);
    // do not take decorations into account
    frame->SetMinSize(sz);
}

void GameArea::AdjustSize(bool force)
{
    AdjustMinSize();

    if (fullscreen)
        return;

#if defined(__ANDROID__)
    // Never resize the frame on Android: it is a fixed fullscreen surface and
    // the sizer fills it. Resizing here would fight the window manager.
    return;
#endif

    double dpi_scale_factor = widgets::DPIScaleFactorForWindow(this);
    const double display_scale = FittingDisplayScale(basic_width, basic_height);

    const wxSize newsz(
        (std::ceil(basic_width * display_scale) * dpi_scale_factor),
        (std::ceil(basic_height * display_scale) * dpi_scale_factor));

    if (!force) {
        wxSize sz = GetClientSize();

        if (sz.GetWidth() >= newsz.GetWidth() && sz.GetHeight() >= newsz.GetHeight())
            return;
    }

    SetSize(newsz);
    GetParent()->SetClientSize(newsz);
    wxGetApp().frame->Fit();
}

void GameArea::ResetPanel() {
    // If a panel re-init swap is still in flight, tear the outgoing panel down
    // now so it can't outlive this reset (e.g. ResetPanel from UnloadGame).
    if (old_panel_) {
        TeardownPanel(old_panel_);
        old_panel_ = nullptr;
    }

    // The new panel's renderer-init and HDR success must be re-evaluated.
    hdr_evaluated_ = false;
    renderer_evaluated_ = false;
    if (panel) {
        // Pause emulation while panel is being reset to prevent crashes
        // from accessing invalid panel state during the transition.
        // Note: We force paused=true directly because Pause() skips pausing
        // when link mode is enabled, but we MUST pause for panel reset.
        bool was_running = !paused;
        if (was_running) {
            paused = was_paused = true;
            UnsuspendScreenSaver();
            wxGetApp().emulated_gamepad()->Reset();
            if (loaded != IMAGE_UNKNOWN)
                soundPause();
        }

        // Stop filter threads SYNCHRONOUSLY before cleaning up InterframeManager.
        // This is critical because Destroy() defers destruction, and we need to
        // ensure threads aren't accessing InterframeManager when it's cleaned up.
        panel->StopFilterThreads();
        InterframeCleanup();

#if defined(__WXMSW__) && !defined(NO_D3D12)
        // D3D panels must be destroyed synchronously. Their destructors release
        // the D3D device/swap chain. If we use wx's deferred Destroy(), those
        // resources stay alive until the wx event loop processes the deferred
        // delete - and D3D/DXGI will block the new panel's device/swap chain
        // creation until the old ones are fully released, causing a noticeable
        // stall when reinitialising after a filter change.
        // We must delete via the correctly-typed pointer so the right destructor
        // chain runs - DrawingPanelBase's destructor is not virtual.
        if (auto* dx12 = dynamic_cast<DX12DrawingPanel*>(panel)) {
            delete dx12;
        } else
#endif
#if defined(__WXMSW__) && !defined(NO_D3D)
        if (auto* dx9 = dynamic_cast<DXDrawingPanel*>(panel)) {
            delete dx9;
        } else
#endif
        // SDL panels must also be destroyed synchronously. wx's deferred
        // Destroy() keeps the old SDL window -- and the swapchain/CAMetalLayer it
        // attached to the borrowed host view -- alive until the event loop runs
        // the deferred delete. The replacement panel creates a new SDL window on
        // the same host view first, so the stale layer from the old renderer
        // lingers behind it (seen as bars of the previous frame at the edges)
        // when switching SDL sub-renderers. Deleting now tears it down in time.
        // Use the concrete type so the (non-virtual) DrawingPanelBase destructor
        // chain runs correctly.
        if (auto* sdl = dynamic_cast<SDLDrawingPanel*>(panel)) {
            delete sdl;
        } else
        {
        panel->Destroy();
        }
        panel = NULL;

        // Mark that we need to resume after panel is recreated
        if (was_running)
            pending_resume_after_panel_ = true;
    }
}

void GameArea::TeardownPanel(DrawingPanelBase* p) {
    // Delete a panel through its concrete type so the (non-virtual)
    // DrawingPanelBase destructor chain runs correctly, matching the
    // synchronous-destruction requirements in ResetPanel(). Stop its filter
    // threads first, as ResetPanel() does.
    if (!p)
        return;
    p->StopFilterThreads();
#if defined(__WXMSW__) && !defined(NO_D3D12)
    if (auto* dx12 = dynamic_cast<DX12DrawingPanel*>(p)) {
        delete dx12;
        return;
    }
#endif
#if defined(__WXMSW__) && !defined(NO_D3D)
    if (auto* dx9 = dynamic_cast<DXDrawingPanel*>(p)) {
        delete dx9;
        return;
    }
#endif
    if (auto* sdl = dynamic_cast<SDLDrawingPanel*>(p)) {
        delete sdl;
        return;
    }
    p->Destroy();
}

void GameArea::RetireOldPanel() {
    // Tear down the outgoing panel now that its replacement has drawn a real
    // frame. Called from OnIdle right after the first post-swap emuMain().
    if (!old_panel_)
        return;
    DrawingPanelBase* p = old_panel_;
    old_panel_ = nullptr;

    // The replacement is now the only panel; make sure it's on top before the
    // old window is destroyed underneath it.
    if (panel && panel->GetWindow())
        panel->GetWindow()->Raise();

    // ~DrawingPanelBase calls InterframeCleanup(), which frees the *shared*
    // interframe/filter state the replacement panel may already be using. Tear
    // the old panel down, then force the replacement to rebuild its filter
    // threads (and re-init the interframe manager) on its next DrawArea.
    TeardownPanel(p);
    if (panel)
        panel->StopFilterThreads();
}

void GameArea::ReinitPanel() {
    // Re-initialising an existing panel (not first creation). Instead of
    // destroying the panel up front -- which flashes black through the rebuild,
    // and worse on GPU backends whose fresh swapchain presents black until the
    // first real frame -- keep the outgoing panel (and the frame it is showing)
    // alive and on screen. The replacement is created behind it (see OnIdle) and
    // the old one is retired only once the replacement has drawn (RetireOldPanel).
    if (!panel) {
        // Nothing on screen to preserve; a plain reset is equivalent.
        ResetPanel();
        return;
    }

    // We only ever hold one outgoing panel. If a previous swap hasn't completed
    // (rebuilt panel not yet drawn), finish it now before starting another.
    RetireOldPanel();

    // The replacement's renderer-init and HDR success must be re-evaluated.
    hdr_evaluated_ = false;
    renderer_evaluated_ = false;

    // Pause emulation across the swap to prevent crashes from accessing invalid
    // panel state during the transition (same rationale as ResetPanel; force
    // paused=true directly because Pause() no-ops in link mode).
    if (!paused) {
        paused = was_paused = true;
        UnsuspendScreenSaver();
        wxGetApp().emulated_gamepad()->Reset();
        if (loaded != IMAGE_UNKNOWN)
            soundPause();
        pending_resume_after_panel_ = true;
    }

    // Detach the outgoing window from the sizer so the replacement can take the
    // slot, but keep the window alive and visible; OnIdle recreates the panel
    // behind it and RetireOldPanel() destroys it once the new one has drawn.
    GetSizer()->Detach(panel->GetWindow());
    old_panel_ = panel;
    panel = nullptr;
}

void GameArea::OnDispFilterChanged() {
    // A filter change only alters the intermediate (filtered) image size, not the
    // window or its swapchain. Every renderer re-specifies its source texture
    // (or wxImage) from width * scale each frame, so it can adopt the new filter
    // in place -- no panel teardown, so no black flash and no device/swapchain
    // rebuild. This is what makes the first-run filter probe smooth on every
    // backend, including the wx software (Simple) panel used on GPU-less hosts.
    //
    // A plugin filter (on either side of the change) alters the color format and
    // pipeline, so it still needs a full rebuild, as does any renderer that
    // reports it cannot resize in place.
    if (panel && OPTION(kDispFilter) != config::Filter::kPlugin &&
        !panel->IsUsingFilterPlugin() && panel->SupportsInPlaceFilterChange()) {
        panel->ApplyInPlaceFilterChange();
        return;
    }
    ReinitPanel();
}

void GameArea::SchedulePanelReset() {
    // Set flag to defer panel reset until start of next OnIdle.
    // This avoids resetting the panel while CPULoop is in the middle of rendering,
    // which would cause crashes due to invalid g_pix or panel state.
    pending_panel_reset_ = true;
}

// ---------------------------------------------------------------------------
// Runtime display-filter auto-probe (first launch only).
//
// A static, config-load-time heuristic can't predict the sustainable filter
// scale: the bottleneck is presenting the scaled frame -- a GPU texture upload,
// or (on a software path) a StretchBlt whose cost grows with the filter's
// output size -- which nothing measurable before the renderer exists can see.
// So on the very first launch we run each candidate filter briefly on the real
// render path, measure the actual frame rate, and settle on the highest-quality
// one that holds ~60fps. The result is persisted, so this runs exactly once.
// ---------------------------------------------------------------------------
bool g_default_filter_probe_pending = false;

namespace {

// Candidates from highest to lowest cost/quality. The last entry is always
// accepted (the floor), so the probe always terminates.
constexpr config::Filter kFilterProbeCandidates[] = {
    config::Filter::kXbrz9x,
    config::Filter::kXbrz6x,
    config::Filter::kXbrz2x,
    config::Filter::kNone,
};
constexpr int kNbFilterProbeCandidates =
    static_cast<int>(sizeof(kFilterProbeCandidates) / sizeof(kFilterProbeCandidates[0]));

// Let the emulator settle at the initial filter for this long before probing,
// so ROM boot/intro frames and one-time warmup don't skew the first candidate.
constexpr double kFilterProbeStartupDelayMs = 50.0;
// After each candidate's in-place filter switch the first frames are cold
// (filter-buffer reallocation, filter-thread spin-up, the first upload at the
// new scale) and run slow. Wait for frame pacing to stabilize before measuring
// rather than using a fixed warm-up: a run of this many consecutive frames whose
// interval is within kFilterProbeStableTolMs of the fastest seen counts as steady.
constexpr int kFilterProbeStableFrames = 8;
constexpr double kFilterProbeStableTolMs = 2.0;
// Safety cap: measure anyway once stabilization has run this long, so a filter
// whose pacing never settles (e.g. genuinely too slow) still terminates. Its
// slow steady rate is then measured and correctly rejected.
constexpr double kFilterProbeStabilizeCapMs = 2000.0;
// Wall-clock window over which per-frame intervals are collected for the rate.
constexpr double kFilterProbeMeasureMs = 350.0;
// A candidate must reach this rate to be accepted (just under 60 to tolerate
// throttle/timer jitter).
constexpr double kFilterProbeTargetFps = 55.0;

const wxChar* FilterProbeName(config::Filter f) {
    switch (f) {
        case config::Filter::kXbrz9x:    return wxT("xBRZ 9x");
        case config::Filter::kXbrz6x:    return wxT("xBRZ 6x");
        case config::Filter::kScaleFX3x: return wxT("ScaleFX 3x");
        case config::Filter::kXbrz2x:    return wxT("xBRZ 2x");
        case config::Filter::kNone:      return wxT("None");
        default:                         return wxT("?");
    }
}

}  // namespace

void GameArea::BeginFilterProbeCandidate() {
    filter_probe_state_ = FilterProbeState::kStabilize;
    filter_probe_frames_ = 0;
    filter_probe_stable_count_ = 0;
    filter_probe_min_interval_ms_ = 0.0;
    filter_probe_intervals_.clear();
    filter_probe_phase_start_ = std::chrono::steady_clock::now();
    // Changing the filter fires the render observer, which adopts it in place on
    // the next frame (recompute scale, drop the filter buffer, reset the filter
    // threads) with no panel rebuild. StepFilterProbe() waits for frame pacing to
    // reach steady state (past those cold-start frames) before measuring.
    OPTION(kDispFilter) = kFilterProbeCandidates[filter_probe_index_];
}

void GameArea::FinishFilterProbe() {
    g_default_filter_probe_pending = false;
    filter_probe_state_ = FilterProbeState::kInactive;
    // OPTION(kDispFilter) already holds the settled filter; persist it so the
    // probe never runs again.
    update_opts();
    // Replace the "running" notice now that the probe has settled.
    systemScreenMessage(_("Done"));
    wxLogDebug(wxT("Filter probe settled on %s"),
               FilterProbeName(kFilterProbeCandidates[filter_probe_index_]));
}

void GameArea::AdvanceFilterProbe(double measured_fps) {
    const bool pass = measured_fps >= kFilterProbeTargetFps;
    wxLogDebug(wxT("Filter probe: %s -> %.1f fps (%s)"),
               FilterProbeName(kFilterProbeCandidates[filter_probe_index_]),
               measured_fps, pass ? wxT("accept") : wxT("step down"));
    if (pass || filter_probe_index_ + 1 >= kNbFilterProbeCandidates) {
        FinishFilterProbe();
        return;
    }
    ++filter_probe_index_;
    BeginFilterProbeCandidate();
}

void GameArea::StepFilterProbe() {
    if (!g_default_filter_probe_pending)
        return;

    const auto now = std::chrono::steady_clock::now();

    // Begin with a brief startup delay at the initial filter so the emulator
    // settles (ROM boot/intro, one-time warmup) before the first candidate is
    // switched in and measured.
    if (filter_probe_state_ == FilterProbeState::kInactive) {
        filter_probe_state_ = FilterProbeState::kStartupDelay;
        filter_probe_phase_start_ = now;
        return;
    }
    if (filter_probe_state_ == FilterProbeState::kStartupDelay) {
        const double settle_ms = std::chrono::duration<double, std::milli>(
            now - filter_probe_phase_start_).count();
        if (settle_ms >= kFilterProbeStartupDelayMs) {
            // Show the on-screen notice once, as the probe begins.
            systemScreenMessage(_("Running quick first-time performance test"));
            filter_probe_index_ = 0;
            BeginFilterProbeCandidate();
        }
        return;
    }

    ++filter_probe_frames_;
    const double elapsed_ms = std::chrono::duration<double, std::milli>(
        now - filter_probe_phase_start_).count();

    if (filter_probe_state_ == FilterProbeState::kStabilize) {
        // The in-place filter switch leaves the first frames cold (filter-buffer
        // reallocation, filter-thread spin-up) so they run slow; measuring them
        // would understate a capable filter. Wait for frame pacing to reach steady
        // state instead of using a fixed warm-up: track the interval between
        // consecutive rendered frames and require a run of frames whose interval
        // is close to the fastest seen. The initial stall is excluded by starting
        // the interval series on the first rendered frame.
        if (filter_probe_frames_ == 1) {
            filter_probe_last_frame_ = now;
            filter_probe_phase_start_ = now;
            return;
        }
        const double interval_ms = std::chrono::duration<double, std::milli>(
            now - filter_probe_last_frame_).count();
        filter_probe_last_frame_ = now;
        if (filter_probe_min_interval_ms_ <= 0.0 ||
            interval_ms < filter_probe_min_interval_ms_)
            filter_probe_min_interval_ms_ = interval_ms;

        if (interval_ms <= filter_probe_min_interval_ms_ + kFilterProbeStableTolMs)
            ++filter_probe_stable_count_;
        else
            filter_probe_stable_count_ = 0;

        // Steady once we've seen a run of on-pace frames; the cap guarantees
        // termination for a filter whose pacing never settles.
        if (filter_probe_stable_count_ >= kFilterProbeStableFrames ||
            elapsed_ms >= kFilterProbeStabilizeCapMs) {
            filter_probe_state_ = FilterProbeState::kMeasure;
            filter_probe_frames_ = 0;
            filter_probe_intervals_.clear();
            filter_probe_phase_start_ = std::chrono::steady_clock::now();
        }
        return;
    }

    // kMeasure: collect per-frame intervals over the window, then decide from
    // the candidate's highest *sustained* rate rather than its average. Under the
    // ~60fps throttle a capable filter's good frames sit right at the frame
    // period, while occasional slow frames (scheduler hitches, background work)
    // only add a tail of longer intervals; a filter that genuinely can't keep up
    // can't reach the period even at its best. So the fast end of the interval
    // distribution -- not the mean or median, both of which the slow tail drags
    // down -- is what tells the two apart.
    if (filter_probe_frames_ == 1) {
        // First measured frame: no interval yet, just anchor the series.
        filter_probe_last_frame_ = now;
        return;
    }
    filter_probe_intervals_.push_back(
        std::chrono::duration<double, std::milli>(now - filter_probe_last_frame_).count());
    filter_probe_last_frame_ = now;

    if (elapsed_ms >= kFilterProbeMeasureMs) {
        double fps = 0.0;
        if (!filter_probe_intervals_.empty()) {
            std::sort(filter_probe_intervals_.begin(), filter_probe_intervals_.end());
            // 25th-percentile interval: the frame time held across the fastest
            // quarter of the window -- the highest sustained rate. Taking a
            // percentile rather than the outright minimum skips a lone
            // spuriously-short interval (throttle catch-up right after a stall).
            const size_t idx = (filter_probe_intervals_.size() - 1) / 4;
            const double best_sustained_ms = filter_probe_intervals_[idx];
            if (best_sustained_ms > 0.0)
                fps = 1000.0 / best_sustained_ms;
        }
        AdvanceFilterProbe(fps);
    }
}

void GameArea::ShowFullScreen(bool full)
{
    if (full == fullscreen) {
        // in case the tlw somehow lost its mind, force it to proper mode
        if (wxGetApp().frame->IsFullScreen() != fullscreen)
            wxGetApp().frame->ShowFullScreen(full);

        return;
    }

// on Mac maximize is native fullscreen, so ignore fullscreen requests
#ifdef __WXMAC__
    if (full && main_frame->IsMaximized()) return;
#endif

    fullscreen = full;

    // just in case screen mode is going to change, go ahead and preemptively
    // delete panel to be recreated immediately after resize
    ReinitPanel();

    // Windows does not restore old window size/pos
    // at least under Wine
    // so store them before entering fullscreen
    static bool cursz_valid = false;
    static wxSize cursz;
    static wxPoint curpos;
    MainFrame* tlw = wxGetApp().frame;
    int dno = wxDisplay::GetFromWindow(tlw);

    if (!full) {
        if (gopts.fs_mode.w && gopts.fs_mode.h) {
            wxDisplay d(dno);
            d.ChangeMode(wxDefaultVideoMode);
        }

        tlw->ShowFullScreen(false);

        if (!cursz_valid) {
            curpos = wxDefaultPosition;
            cursz = tlw->GetMinSize();
        }

        tlw->SetSize(cursz);
        tlw->SetPosition(curpos);
        AdjustMinSize();
    } else {
        // close all non-modal dialogs
        while (!tlw->popups.empty())
            tlw->popups.front()->Close();

        // mouse stays blank whenever full-screen
        HidePointer();
        cursz_valid = true;
        cursz = tlw->GetSize();
        curpos = tlw->GetPosition();
        LowerMinSize();

        if (gopts.fs_mode.w && gopts.fs_mode.h) {
            // grglflargm
            // stupid wx does not do fullscreen properly when video mode is
            // changed under X11.   Since it does not use xrandr to switch, it
            // just changes the video mode without resizing the desktop.  It
            // still uses the original desktop size for fullscreen, though.
            // It also seems to stick the top-left corner wherever it pleases,
            // so I can't just resize the panel and expect it to show up.
            // ^(*&^^&!!!!  maybe just disable this code altogether on UNIX
            // most 3d cards are fine with full screen size, anyway.
            wxDisplay d(dno);

            if (!d.ChangeMode(gopts.fs_mode)) {
                wxLogInfo(_("Fullscreen mode %d x %d - %d @ %d not supported; looking for another"),
                    gopts.fs_mode.w, gopts.fs_mode.h, gopts.fs_mode.bpp, gopts.fs_mode.refresh);
                // specifying a mode may not work with bpp/rate of 0
                // in particular, unix does Matches() in wrong direction
                wxArrayVideoModes vm = d.GetModes();
                int best_mode = -1;
                size_t i;

                for (i = 0; i < vm.size(); i++) {
                    if (vm[i].w != gopts.fs_mode.w || vm[i].h != gopts.fs_mode.h)
                        continue;

                    int bpp = vm[i].bpp;

                    if (gopts.fs_mode.bpp && bpp == gopts.fs_mode.bpp)
                        break;

                    if (!gopts.fs_mode.bpp && bpp == 32) {
                        gopts.fs_mode.bpp = 32;
                        break;
                    }

                    int bm_bpp = best_mode < 0 ? 0 : vm[i].bpp;

                    if (bpp == 32 && bm_bpp != 32)
                        best_mode = i;
                    else if (bpp == 24 && bm_bpp < 24)
                        best_mode = i;
                    else if (bpp == 16 && bm_bpp < 24 && bm_bpp != 16)
                        best_mode = i;
                    else if (!best_mode)
                        best_mode = i;
                }

                if (i == vm.size() && best_mode >= 0)
                    i = best_mode;

                if (i == vm.size()) {
                    wxLogWarning(_("Fullscreen mode %d x %d - %d @ %d not supported"),
                        gopts.fs_mode.w, gopts.fs_mode.h, gopts.fs_mode.bpp, gopts.fs_mode.refresh);
                    gopts.fs_mode = wxVideoMode();

                    for (i = 0; i < vm.size(); i++)
                        wxLogInfo(_("Valid mode: %d x %d - %d @ %d"), vm[i].w,
                            vm[i].h, vm[i].bpp,
                            vm[i].refresh);
                } else {
                    gopts.fs_mode.bpp = vm[i].bpp;
                    gopts.fs_mode.refresh = vm[i].refresh;
                }

                wxLogInfo(_("Chose mode %d x %d - %d @ %d"),
                    gopts.fs_mode.w, gopts.fs_mode.h, gopts.fs_mode.bpp, gopts.fs_mode.refresh);

                if (!d.ChangeMode(gopts.fs_mode)) {
                    wxLogWarning(_("Failed to change mode to %d x %d - %d @ %d"),
                        gopts.fs_mode.w, gopts.fs_mode.h, gopts.fs_mode.bpp, gopts.fs_mode.refresh);
                    gopts.fs_mode.w = 0;
                }
            }
        }

        tlw->ShowFullScreen(true);
    }
}

GameArea::~GameArea()
{
    WaylandSetOutputsChangedHandler(nullptr);
    UnloadGame(true);

    if (rewind_mem)
        free(rewind_mem);

    if (gopts.fs_mode.w && gopts.fs_mode.h && fullscreen) {
        MainFrame* tlw = wxGetApp().frame;
        int dno = wxDisplay::GetFromWindow(tlw);
        wxDisplay d(dno);
        d.ChangeMode(wxDefaultVideoMode);
    }
}

void GameArea::OnKillFocus(wxFocusEvent& ev)
{
    wxGetApp().emulated_gamepad()->Reset();
    ev.Skip();
}

void GameArea::Pause()
{
    if (paused)
        return;

    // don't pause when linked
#ifndef NO_LINK
    if (GetOpenLinkMode() != LINK_DISCONNECTED)
        return;
#endif

    paused = was_paused = true;
    UnsuspendScreenSaver();

    // when the game is paused like this, we should not allow any
    // input to remain pressed, because they could be released
    // outside of the game zone and we would not know about it.
    wxGetApp().emulated_gamepad()->Reset();

    if (loaded != IMAGE_UNKNOWN)
        soundPause();
}

void GameArea::Resume()
{
    if (!paused)
        return;

    paused = false;
    SuspendScreenSaver();
    SetExtraStyle(GetExtraStyle() | wxWS_EX_PROCESS_IDLE);

    if (loaded != IMAGE_UNKNOWN)
        soundResume();

    SetFocus();
}

void GameArea::OnIdle(wxIdleEvent& event)
{
    wxString pl = wxGetApp().pending_load;
    MainFrame* mf = wxGetApp().frame;

    // The OSD text expires on its own in the draw path, but the status bar copy
    // does not, and wx restores the status bar's contents every time a menu
    // closes -- so an expired message keeps coming back on unrelated menu use.
    // Take it down here, on the main thread.
    if (systemGetClock() - osdtime >= OSD_TIME)
        systemClearStatusMessage();

    // Preload one config dialog per idle tick while no ROM is running, so
    // the user doesn't pay the XRC parse cost the first time they open
    // Options. Skipped once emulation is active. Only request another idle
    // round if no user input is queued, so we yield promptly on click/key.
    if (!emusys && mf && mf->PreloadOneDialog() &&
        !wxTheApp->HasPendingEvents()) {
        event.RequestMore();
    }

    if (pl.size()) {
        // sometimes this gets into a loop if LoadGame() called before
        // clearing pending_load.  weird.
        wxGetApp().pending_load = wxEmptyString;
        LoadGame(pl);

#if defined(VBAM_ENABLE_DEBUGGER)
        if (OPTION(kPrefGDBBreakOnLoad)) {
            mf->GDBBreak();
        }

        if (CurrentGBA().debugger && loaded != IMAGE_GBA) {
            wxLogError(_("Not a valid Game Boy Advance cartridge"));
            UnloadGame();
        }
#endif  // defined(VBAM_ENABLE_DEBUGGER)
    }

    // stupid wx doesn't resize to screen size
    // forcing it this way just puts it in an infinite loop, though
    // with wx trying to resize/reposition to what it thinks is full screen
    // every time it detects a manual resize like this
    if (gopts.fs_mode.w && gopts.fs_mode.h && fullscreen) {
        wxSize sz = GetSize();

        if (sz.GetWidth() != gopts.fs_mode.w || sz.GetHeight() != gopts.fs_mode.h) {
            wxGetApp().frame->Move(0, 84);
            SetSize(gopts.fs_mode.w, gopts.fs_mode.h);
        }
    }

    if (!emusys) {
        // No game loaded, can't create panel
        return;
    }

    // Handle deferred panel reset (set by option observer callbacks).
    // This must be done at the start of OnIdle, BEFORE running emulation,
    // to avoid resetting the panel while CPULoop is in progress.
    if (pending_panel_reset_) {
        pending_panel_reset_ = false;
        ReinitPanel();
        // After reset, panel is NULL and will be recreated below.
        // Request more idle events to trigger panel creation.
        event.RequestMore();
        return;
    }

    // Keep systemColorDepth in sync with the bit depth option, but only
    // when no plugin filter is managing color depth. Plugin filters set
    // systemColorDepth to match their supported format (e.g., 16-bit for
    // RGB555/565 plugins), and overriding it would cause the core to
    // produce pixels in the wrong format.
    if (OPTION(kDispFilter) != config::Filter::kPlugin) {
        int newColorDepth = (OPTION(kBitDepth) + 1) << 3;
        if (newColorDepth != systemColorDepth) {
            systemColorDepth = newColorDepth;
            // Update color shift values for new depth
            if (systemColorDepth == 24 || systemColorDepth == 32) {
                // The same pixel values on every host (see DrawingPanelInit()).
                systemRedShift = 3;
                systemGreenShift = 11;
                systemBlueShift = 19;
                RGB_LOW_BITS_MASK = 0x00010101;
            } else {
                // 8-bit or 16-bit
                systemRedShift = 10;
                systemGreenShift = 5;
                systemBlueShift = 0;
                RGB_LOW_BITS_MASK = 0x0421;
            }
            // Note: hq2x_init/Init_2xSaI/UpdateLcdFilter will be called when panel
            // is created/recreated via DrawingPanelInit()
        }
    }

    if (schedule_audio_restart_) {
        soundShutdown();
        // soundInit() silently falls back to the null (timer-paced) driver when
        // the selected driver can't initialize, so a failed audio device is not
        // a fatal, user-facing error -- suppress the driver's error dialog while
        // it tries.
        {
            wxLogNull no_sound_error_dialog;
            soundInit();
        }
        schedule_audio_restart_ = false;
    }

    if (!panel) {
        // DLSS NR on with a render method it rules out (SDL on Windows, from
        // an older configuration): switch the option instead, outside this
        // handler, since changing it reinitialises the panel, and build
        // nothing until then. The next idle event creates the replacement.
        if (OPTION(kDispDlssNr)) {
            const config::RenderMethod method = OPTION(kDispRenderMethod);
            const config::RenderMethod replacement = RenderMethodForDlssNr(method);
            if (replacement != method) {
                CallAfter([replacement]() { OPTION(kDispRenderMethod) = replacement; });
                return;
            }
        }

        panel = NewPanelForRenderMethod(OPTION(kDispRenderMethod));
        if (!panel)
            return;

        wxWindow* w = NULL;

        w = panel->GetWindow();

#ifdef __WXGTK__
        KeepOutOfInputMethod(w);
        KeepOutOfInputMethod(this);
#endif

        // set up event handlers
        w->Bind(VBAM_EVT_USER_INPUT, &GameArea::OnUserInput, this);
        w->Bind(wxEVT_PAINT, &GameArea::PaintEv, this);
        w->Bind(wxEVT_ERASE_BACKGROUND, &GameArea::EraseBackground, this);

        // We need to check if the buttons stayed pressed when focus the panel.
        w->Bind(wxEVT_KILL_FOCUS, &GameArea::OnKillFocus, this);

        // Update mouse last-used timers on mouse events etc..
        w->Bind(wxEVT_MOTION, &GameArea::MouseEvent, this);
        w->Bind(wxEVT_LEFT_DOWN, &GameArea::MouseEvent, this);
        w->Bind(wxEVT_RIGHT_DOWN, &GameArea::MouseEvent, this);
        w->Bind(wxEVT_MIDDLE_DOWN, &GameArea::MouseEvent, this);
        w->Bind(wxEVT_MOUSEWHEEL, &GameArea::MouseEvent, this);

        w->SetBackgroundStyle(wxBG_STYLE_CUSTOM);
        w->SetSize(wxSize(basic_width, basic_height));

        // Allow input while on background
        if (OPTION(kUIAllowKeyboardBackgroundInput)) {
            enableKeyboardBackgroundInput(w->GetEventHandler());
        }

#if !defined(__ANDROID__)
        if (gopts.max_scale)
            w->SetMaxSize(wxSize(basic_width * gopts.max_scale,
                                 basic_height * gopts.max_scale));
#endif

        // if user changed Display/Scale config, this needs to run
        AdjustMinSize();
        AdjustSize(false);

#if defined(__ANDROID__)
        // Fill the whole (fullscreen) game area; DrawImage() aspect-fits/letterboxes
        // the frame inside it. wxSHAPED made the panel taller than the screen on wxQt.
        const bool retain_aspect = false;
#else
        const bool retain_aspect = OPTION(kDispStretch);
#endif
        const unsigned frame_priority = retain_aspect ? 0 : 1;

        GetSizer()->Clear();

        // add spacers on top and bottom to center panel vertically
        // but not on 2.8 which does not handle this correctly
        if (retain_aspect) {
            GetSizer()->Add(0, 0, wxEXPAND);
        }

        // this triggers an assertion dialog in <= 3.1.2 in debug mode
        GetSizer()->Add(
            w, frame_priority,
            retain_aspect ? (wxSHAPED | wxALIGN_CENTER | wxEXPAND) : wxEXPAND);

        if (retain_aspect) {
            GetSizer()->Add(0, 0, wxEXPAND);
        }

        Layout();
        SendSizeEvent();

        if (pointer_blanked)
            w->SetCursor(wxCursor(wxCURSOR_BLANK));

        // When swapping panels (the outgoing one is kept alive to avoid a black
        // flash), put this fresh panel behind it. Its swapchain still presents
        // while occluded, so once it has drawn a real frame RetireOldPanel()
        // can destroy the old window and reveal this one without a black gap.
        if (old_panel_)
            w->Lower();

        // set focus to panel
        w->SetFocus();

        // generate system color maps (after output module init)
        UpdateLcdFilter();

        // Bring up / re-stack the on-screen touch controller over this panel.
        UpdateOnScreenController();

        // Return here to let the panel fully initialize before running emulation.
        // The next OnIdle will start emulation.
        event.RequestMore();
        return;
    }

    // Once the new panel is initialized, check whether it actually presents HDR
    // (when HDR is requested). A renderer that fails is recorded and another is
    // tried; if all fail, HDR reverts to SDR. This may change the render method
    // or HDR option, scheduling another panel reset.
    // If the active renderer failed to initialize (no device/context/renderer),
    // fall back to the next renderer in the platform priority list before
    // evaluating HDR/deep color. Gate on init having resolved -- either it
    // succeeded (DrawingInitialized) or it explicitly failed (DrawingInitFailed).
    if (panel && !renderer_evaluated_ &&
        (panel->DrawingInitialized() || panel->DrawingInitFailed())) {
        renderer_evaluated_ = true;
        if (panel->DrawingInitFailed()) {
            EvaluateRenderer();  // may switch the render method, resetting the panel
            if (!panel) {
                event.RequestMore();
                return;
            }
        }
    }

    if (panel && !hdr_evaluated_ && panel->DrawingInitialized()) {
        hdr_evaluated_ = true;
        EvaluateHdrRenderer();
        EvaluateDeepColorRenderer();
        // Switching the render method fires the render observer, which resets
        // the panel synchronously (panel == NULL). The recreation path below
        // requires another idle tick, and the RequestMore() at the bottom of
        // OnIdle only runs while a panel exists -- so request one here and let
        // the next tick recreate the panel with the new renderer.
        if (!panel) {
            event.RequestMore();
            return;
        }
    }

    // Resume emulation if we paused for a panel reset and the panel is now ready
    if (pending_resume_after_panel_ && panel) {
        pending_resume_after_panel_ = false;
        Resume();
    }

    if (!paused && panel) {
        // Defensive check: ensure g_pix is valid before running emulation
        if (!ActivePix()) {
            wxLogDebug(wxT("ActivePix() is NULL, skipping emulation frame"));
            return;
        }

        HidePointer();
        HideMenuBar();
        event.RequestMore();

#if defined(VBAM_ENABLE_DEBUGGER)
        if (CurrentGBA().debugger) {
            was_paused = true;
            dbgMain(CurrentGBA());

            if (!emulating) {
                emulating = true;
                SuspendScreenSaver();
                UnloadGame();
            }

            return;
        }
#endif  // defined(VBAM_ENABLE_DEBUGGER)

#ifndef NO_LINK
        // A network session's dropped connection is being resumed: the
        // games wait for it, as on a paused emulator, and nothing they sent
        // is lost (IsLinkResuming).
        if (IsLinkResuming()) {
            CheckLinkConnection();
            wxMilliSleep(5);
            return;
        }
#endif

        emusys->emuMain(emusys->emuCount);

        // The replacement panel has now presented a real frame, so retire the
        // outgoing one kept alive across the swap (no-op unless a panel
        // re-init is in flight).
        RetireOldPanel();

        // First-launch display-filter probe: measures this frame under the
        // current candidate filter and may switch to the next one (which resets
        // the panel). Safe here -- emuMain (CPULoop) has returned. No-op unless
        // armed on first launch.
        StepFilterProbe();
#ifndef NO_LINK

        // GB sessions need this too: it drains a deferred link close
        // (e.g. the peer vanished while the serial port was idle) that
        // the GB path would otherwise only notice on the next transfer.
        if ((loaded == IMAGE_GBA || loaded == IMAGE_GB) && GetOpenLinkMode() != LINK_DISCONNECTED)
            CheckLinkConnection();
        // The session may have begun or ended meanwhile, and another player
        // joined or left it: the menus and the speed follow it.
        if ((GetOpenLinkMode() == LINK_DISCONNECTED) != ((mf->cmd_enable & CMDEN_LINK_OFF) != 0)
            || LinkHasOtherPlayer() != coreOptions.linked)
            mf->EnableNetworkMenu();

#endif
    } else {
        was_paused = true;

        if (paused)
            SetExtraStyle(GetExtraStyle() & ~wxWS_EX_PROCESS_IDLE);

        ShowMenuBar();
    }

    if (do_rewind) {
        if (!rewind_mem) {
            rewind_mem = (char*)malloc(NUM_REWINDS * REWIND_SIZE);
            num_rewind_states = next_rewind_state = 0;
        }

        if (!rewind_mem) {
            wxLogError(_("No memory for rewinding"));
            wxGetApp().frame->Close(true);
            return;
        }

        long resize;

        if (!emusys->emuWriteMemState(&rewind_mem[REWIND_SIZE * next_rewind_state],
                REWIND_SIZE, resize /* actual size */))
            // if you see a lot of these, maybe increase REWIND_SIZE
            wxLogInfo(_("Error writing rewind state"));
        else {
            if (!num_rewind_states) {
                mf->cmd_enable |= CMDEN_REWIND;
                mf->enable_menus();
            }

            if (num_rewind_states < NUM_REWINDS)
                ++num_rewind_states;

            next_rewind_state = (next_rewind_state + 1) % NUM_REWINDS;
        }

        do_rewind = false;
    }
}

static void draw_black_background(wxWindow* win) {
    wxClientDC dc(win);
    wxCoord w, h;
    dc.GetSize(&w, &h);
    dc.SetPen(*wxBLACK_PEN);
    dc.SetBrush(*wxBLACK_BRUSH);
    dc.DrawRectangle(0, 0, w, h);
}

#ifdef __WXGTK__
static Display* GetX11Display() {
    return GDK_WINDOW_XDISPLAY(gtk_widget_get_window(wxGetApp().frame->GetHandle()));
}
#endif  // __WXGTK__

void GameArea::OnUserInput(widgets::UserInputEvent& event) {
    // Keyboard inputs are mutated synchronously via the sync_sink wired
    // in wxvbamApp's constructor before this queued event fires.
    // Re-running OnInputPressed/Released here for keyboard would race
    // with sync_sink: if focus changes between a press and its release,
    // the press queued to the panel re-runs OnInputPressed AFTER
    // sync_sink already released, but the release event went to a
    // different (now-focused) handler that doesn't bind
    // VBAM_EVT_USER_INPUT, so nothing clears the bit. Joystick inputs
    // do NOT go through sync_sink (only the SDL poller queue path), so
    // we still need to mutate state for those here.
    bool emulated_key_pressed = false;
    const config::Bindings* const bindings = wxGetApp().bindings();
    for (const auto& event_data : event.data()) {
        if (event_data.input.is_keyboard()) {
            // Already handled by sync_sink; just check if it's
            // game-bound for the wakeup/screensaver logic below.
            const auto command = bindings->CommandForInput(event_data.input);
            if (command && command->is_game()) {
                emulated_key_pressed = true;
            }
        } else if (event_data.pressed) {
            if (wxGetApp().emulated_gamepad()->OnInputPressed(event_data.input)) {
                emulated_key_pressed = true;
            }
        } else {
            if (wxGetApp().emulated_gamepad()->OnInputReleased(event_data.input)) {
                emulated_key_pressed = true;
            }
        }
    }

    if (emulated_key_pressed) {
        wxWakeUpIdle();

#if defined(__WXGTK__) && defined(HAVE_X11) && !defined(HAVE_XSS)
        // Tell X11 to turn off the screensaver/screen-blank if a button was
        // was pressed. This shouldn't be necessary.
#ifndef NO_WAYLAND
        if (!wxGetApp().UsingWayland()) {
#endif
            auto display = GetX11Display();
            XResetScreenSaver(display);
            XFlush(display);
#ifndef NO_WAYLAND
        }
#endif
#endif
    }
}

// these three are forwarded to the DrawingPanel instance.
//
// During a panel re-init swap two panel windows are alive at once (the outgoing
// old_panel_ kept on screen and the replacement built behind it), and this
// handler is bound to *both* windows. Route each event to the panel that owns
// the window it targets: forwarding an old-window paint to the new panel would
// build a wxPaintDC for the wrong window (wx asserts that a wxPaintDC matches
// the window being repainted).
DrawingPanelBase* GameArea::PanelForWindow(wxObject* obj) const
{
    if (old_panel_ && obj == old_panel_->GetWindow())
        return old_panel_;
    if (panel && obj == panel->GetWindow())
        return panel;
    // Fall back to the current panel (covers the common single-panel case where
    // the event object isn't one we recognise).
    return panel;
}

void GameArea::PaintEv(wxPaintEvent& ev)
{
    if (DrawingPanelBase* p = PanelForWindow(ev.GetEventObject()))
        p->PaintEv(ev);
}

void GameArea::EraseBackground(wxEraseEvent& ev)
{
    if (DrawingPanelBase* p = PanelForWindow(ev.GetEventObject()))
        p->EraseBackground(ev);
}

void GameArea::OnSize(wxSizeEvent& ev)
{
    draw_black_background(this);
    Layout();

    // panel may resize
    if (panel)
        panel->OnSize(ev);
    Layout();

    // Keep the on-screen controller overlaying the whole game area. This also
    // brings it up at startup (before any ROM is loaded) so its Menu button is
    // reachable to open a game.
    UpdateOnScreenController();

    ev.Skip();
}

void GameArea::UpdateOnScreenController()
{
#if defined(__ANDROID__)
    // On Android the on-screen controller is standard equipment: there is no
    // physical keyboard or gamepad, so it is always on and cannot be turned off.
    const bool want = true;
#else
    const bool want = OPTION(kUIShowOnScreenController);
#endif
    if (want) {
#if defined(__ANDROID__)
        // Parent the overlay to the render panel window, a sibling stacked above
        // the GLES2 QOpenGLWidget (also a panel child). Both share the panel's
        // composited backing store, so the controller's translucent regions show
        // the GL game frame through. Falls back to GameArea before a panel exists.
        wxWindow* osc_parent = panel ? panel->GetWindow() : static_cast<wxWindow*>(this);
#else
        wxWindow* osc_parent = this;
#endif
        // If the parent went away or changed (panel (re)created), drop the old
        // overlay so we re-create it under the current parent.
        if (osc_ && osc_->GetParent() != osc_parent) {
            osc_->Destroy();
            osc_ = nullptr;
        }
        if (!osc_) {
            osc_ = new widgets::OnScreenController(
                osc_parent, wxGetApp().emulated_gamepad(), [this]() { ShowOnScreenMenu(); });
            // The overlay may be destroyed with its parent panel; clear our
            // pointer when that happens so we never dereference a dangling window.
            osc_->Bind(wxEVT_DESTROY, [this](wxWindowDestroyEvent& e) {
                if (e.GetWindow() == osc_)
                    osc_ = nullptr;
                e.Skip();
            });
        }
        wxSize osc_size = osc_parent->GetClientSize();
#if defined(__WXQT__) && defined(__ANDROID__)
        // Clamp to what is on screen: Qt's window overhangs the Android content
        // view below the action bar, and controls anchored to the bottom of an
        // over-tall overlay would sit below the edge of the display.
        {
            extern bool VbamAndroidVisibleClientSize(void*, int*, int*);
            int visible_w = 0, visible_h = 0;
            if (VbamAndroidVisibleClientSize(osc_parent->GetHandle(),
                                             &visible_w, &visible_h)) {
                osc_size.SetWidth (std::min(osc_size.GetWidth(),  visible_w));
                osc_size.SetHeight(std::min(osc_size.GetHeight(), visible_h));
            }
        }
#endif
        osc_->SetSize(osc_size);

        // Tell the overlay the picture's shape so it can move the controls
        // into the pillarbox columns beside it (the render panels aspect-fit
        // the frame centered in the same rect the overlay covers).
        // basic_width/height default to the GBA's dimensions, so the layout is
        // sensible before a ROM is loaded too.
        if (basic_width > 0 && basic_height > 0) {
            osc_->SetGameAspect(static_cast<double>(basic_width) / basic_height);
        }

#if defined(__ANDROID__)
        // While the top bar is on screen its three-dot menu opens the whole
        // menu bar, so the on-screen MENU button is redundant; it comes back
        // when the bar is hidden (kUIHideMenuBar), as the only remaining way
        // to reach a menu.
        osc_->SetShowMenuButton(OPTION(kUIHideMenuBar));
#endif

        osc_->Raise();
        if (!osc_->IsShown())
            osc_->Show();
    } else if (osc_) {
        osc_->Hide();
    }
}

void GameArea::ShowOnScreenMenu()
{
    if (!main_frame)
        return;

    // A compact subset of the menu bar, dispatched through the existing command
    // handlers by XRC id. Useful on touch devices where the menu bar is hidden.
    wxMenu menu;
    menu.Append(XRCID("wxID_OPEN"), _("Open GBA..."));
    menu.Append(XRCID("OpenGB"), _("Open Game Boy..."));
    menu.Append(XRCID("OpenGBC"), _("Open Game Boy Color..."));
    menu.AppendSeparator();
    menu.Append(XRCID("Pause"), _("Pause"));
    menu.Append(XRCID("Reset"), _("Reset"));
    menu.Append(XRCID("SaveGameOldest"), _("Save state"));
    menu.Append(XRCID("LoadGameAutoLoad"), _("Load state"));
    menu.AppendSeparator();
    menu.Append(XRCID("Fullscreen"), _("Full screen"));
#ifndef __WXMAC__
    // The menu-bar toggle must stay reachable from here: once the bar is hidden
    // (on Android that is the action bar with the overflow menu), this popup is
    // the only menu left to un-hide it from.
    wxMenuItem* hide_bar = menu.AppendCheckItem(XRCID("HideMenuBar"), _("Hide menu bar"));
    hide_bar->Check(OPTION(kUIHideMenuBar));
    // The frame's HideMenuBar handler reads the check state of the menu *bar's*
    // item, which a tap on this copy does not flip. Handle it on the popup
    // itself: update the option (its observer applies the change) and keep the
    // menu-bar item in sync.
    menu.Bind(
        wxEVT_MENU,
        [this](wxCommandEvent& ev) {
            config::Option::ByID(config::OptionID::kUIHideMenuBar)->SetBool(ev.IsChecked());
            if (main_frame)
                main_frame->MenuOptionBool("HideMenuBar", ev.IsChecked());
        },
        XRCID("HideMenuBar"));
#endif
    menu.Append(XRCID("GeneralConfigure"), _("Settings..."));
    menu.AppendSeparator();
    menu.Append(XRCID("wxID_EXIT"), _("Quit"));

    // Pop up on the main frame so the resulting command events reach its
    // command handlers.
    main_frame->PopupMenu(&menu);
}

BEGIN_EVENT_TABLE(GameArea, wxPanel)
EVT_IDLE(GameArea::OnIdle)
// FIXME: wxGTK does not generate motion events in MainFrame (not sure
// what to do about it)
EVT_MOUSE_EVENTS(GameArea::MouseEvent)
END_EVENT_TABLE()

DrawingPanelBase::DrawingPanelBase(int _width, int _height)
    : width(_width),
      height(_height),
      scale(1),
      did_init(false),
      todraw(0),
      pixbuf1(0),
      pixbuf2(0),
      nthreads(0),
      rpi_(NULL) {
    memset(delta, 0xff, sizeof(delta));
    memset(&rpi_info_, 0, sizeof(rpi_info_));

    if (OPTION(kDispFilter) == config::Filter::kPlugin) {
        const wxString pluginPath = OPTION(kDispFilterPlugin);
        bool loaded = false;

#ifdef VBAM_RPI_PROXY_SUPPORT
        // Check if this is a 32-bit plugin that needs the proxy
        bool needsProxy = widgets::PluginNeedsProxy(pluginPath);
        if (needsProxy) {
            rpi_proxy_client_ = rpi_proxy::RpiProxyClient::GetSharedInstance();
            if (widgets::MaybeLoadFilterPluginViaProxy(pluginPath,
                    rpi_proxy_client_, &rpi_info_)) {
                rpi_ = &rpi_info_;
                using_rpi_proxy_ = true;
                // Record which load this panel owns, so the destructor can
                // confirm it's still the current owner before unloading.
                rpi_proxy_load_generation_ = rpi_proxy_client_->LoadGeneration();
                loaded = true;
            } else {
                rpi_proxy_client_ = nullptr;
            }
        }
#endif

        // Try direct loading if proxy wasn't used or failed
        if (!loaded) {
            RENDER_PLUGIN_INFO* plugin_info = widgets::MaybeLoadFilterPlugin(pluginPath, &filter_plugin_);
            if (plugin_info) {
                // Copy to local storage so the panel owns its own flags.
                // The DLL's static RENDER_PLUGIN_INFO can be reset by any
                // subsequent RenderPluginGetInfo() call (e.g., during plugin
                // enumeration), which would corrupt our modified Flags.
                rpi_info_ = *plugin_info;
                rpi_ = &rpi_info_;
                loaded = true;
            }
        }

        if (loaded && rpi_) {
            // Select the best color format the plugin supports.
            // Prefer 565 > 555 > 888. The RPI_888_SUPP flag is ambiguous — some
            // plugins (e.g. g2xscale) treat it as 24-bit packed BGR, others as
            // 32-bit BGRX, and there's no way to tell from flags alone. The
            // 16-bit formats are unambiguous and every 888 plugin we've seen in
            // the wild also advertises at least one 16-bit format, so we only
            // fall back to 888 when the plugin offers no 16-bit path.
            // 565 is chosen over 555 because at least one real-world plugin
            // (2xBR-v3.4) has a latent bug where its lookup-table init routine
            // is only invoked on the 565 code path — the 555 path falls through
            // with an uninitialized table and produces black pixels.
            bool using_rgb565 = false;
            if (rpi_->Flags & RPI_565_SUPP) {
                rpi_->Flags &= ~(RPI_555_SUPP | RPI_888_SUPP);
                panel_color_depth_ = 16;
                systemColorDepth = 16;  // Core needs this to output correct format
                rpi_bpp_ = 2;
                using_rgb565 = true;
            } else if (rpi_->Flags & RPI_555_SUPP) {
                rpi_->Flags &= ~(RPI_565_SUPP | RPI_888_SUPP);
                panel_color_depth_ = 16;
                systemColorDepth = 16;  // Core needs this to output correct format
                rpi_bpp_ = 2;
            } else if (rpi_->Flags & RPI_888_SUPP) {
                rpi_->Flags &= ~(RPI_555_SUPP | RPI_565_SUPP);
                panel_color_depth_ = 32;
                systemColorDepth = 32;  // Core needs this to output correct format
                rpi_bpp_ = 4;
            } else {
                // No supported color format - this shouldn't happen
                panel_color_depth_ = 32;
                systemColorDepth = 32;  // Core needs this to output correct format
                rpi_bpp_ = 4;
            }
            // Store for color shift configuration later
            rpi_using_rgb565_ = using_rgb565;
            // Detect plugins that need single-threaded full-frame processing:
            // - Multi-threaded plugins (e.g., "4xBRZ MT") - their internal
            //   threads conflict with VBA-M's multi-threaded band processing
            // - Version 1 plugins - designed for Kega Fusion's full-frame model
            //   and may not respect SrcH/DstH for partial images
            // - 3x+ scalers (e.g., hq4xS, lcd3x_vblend) - produce visible seams or
            //   ghost copies at thread-band boundaries. Vertical-blend filters read
            //   adjacent rows that cross the slice boundary into another thread's
            //   unwritten area, leaving ghost artifacts the seam-fix can't recover.
            // - MMX/SSE plugins (e.g., mdntsc_sse) - use internal buffers sized for
            //   the full image; partial-frame calls across threads leave visible
            //   band seams that seam-fix can't cover because they hardcode strides
            unsigned int pluginVersion = rpi_->Flags & 0xff;
            uint32_t scaleFlag = (rpi_->Flags & RPI_OUT_SCLMSK) >> RPI_OUT_SCLSH;
            rpi_is_mt_ = (strstr(rpi_->Name, " MT") != nullptr)
                || (pluginVersion == 1)
                || (scaleFlag >= 3)
                || (rpi_->Flags & RPI_MMX_USED) != 0;

            // Some plugins (e.g. Super2xSaI) advertise RPI_MMX_USED as an optional
            // fast path but ship a broken MMX routine whose call target lands in
            // the .data section. If MMX isn't required, clear the "use MMX" bit so
            // the plugin's internal dispatcher takes the portable non-MMX path.
            if ((rpi_->Flags & RPI_MMX_USED) && !(rpi_->Flags & RPI_MMX_REQD)) {
                rpi_->Flags &= ~RPI_MMX_USED;
            }

#ifdef VBAM_RPI_PROXY_SUPPORT
            // For proxy mode, Output is handled by the proxy client
            if (!using_rpi_proxy_)
#endif
            {
                if (!rpi_->Output) {
                    // note that in actual kega fusion plugins, rpi_->Output is
                    // unused (as is rpi_->Handle)
                    rpi_->Output =
                        (RENDPLUG_Output)filter_plugin_.GetSymbol("RenderPluginOutput");
                }
            }
            uint32_t pluginScale = (rpi_->Flags & RPI_OUT_SCLMSK) >> RPI_OUT_SCLSH;
            if (pluginScale == 0) {
                // Version 1 plugins (original Kega Fusion format) didn't have
                // scale flags - they were always 2x scalers.
                pluginScale = (pluginVersion == 1) ? 2 : 1;
            }
            // Ensure scale is at least 1 before multiplying
            if (scale < 1.0) {
                scale = 1.0;
            }
            scale *= pluginScale;
        } else {
            // Plugin failed to load - fall back to no filter.
            OPTION(kDispFilterPlugin) = wxEmptyString;
            OPTION(kDispFilter) = config::Filter::kNone;
            // Don't return early - fall through to initialize panel_color_depth_
            // and color tables for kNone mode.
        }
    }

    if (OPTION(kDispDlssNr) && !dlssnr::Available()) {
        // Not compiled in (no libnr_frame in this build), or a stale config
        // from a build that had it.
        wxLogWarning(_("DLSS NR is not available in this build; turning it off."));
        OPTION(kDispDlssNr) = false;
    }

    if (OPTION(kDispFilter) != config::Filter::kPlugin) {
        scale *= GetFilterScale();

        panel_color_depth_ = (OPTION(kBitDepth) + 1) << 3;
        systemColorDepth = panel_color_depth_;  // Core needs this to output correct format
    }

    // The DLSS NR initializer: create the processor (it opens the model on its
    // own thread) when the option is on. Used by the filter thread below.
    SyncDlssNr();

    // The window has no size yet, so the display-size factor starts at 1; the
    // first frame works out the real one and adopts it in place.
    filter_scale_ = scale;
    dlssnr_display_k_ = 1;

    // HDR output re-encodes the final RGBA8 image, so force a 32-bit source
    // when it is enabled (unless an RPI plugin has locked us to 16-bit).
    if (hdr::HdrForWindow() && OPTION(kDispHDR) && !(rpi_ && rpi_bpp_ == 2)) {
        panel_color_depth_ = 32;
        systemColorDepth = 32;
    }

    // DLSS NR runs over the whole frame from DrawArea(), so it sees the panel
    // buffers rather than the filter threads' per-band 32bpp staging copy, and
    // needs them already in RGBA8. Handing a neural denoiser 16-bit-quantized
    // colour would be a poor trade anyway.
    if (UsingDlssNr() && !(rpi_ && rpi_bpp_ == 2)) {
        panel_color_depth_ = 32;
        systemColorDepth = 32;
    }

    // Intialize color tables based on panel's color depth
    if (panel_color_depth_ == 24 || panel_color_depth_ == 32) {
        // Red in the low byte and the top byte unused, as pixel values, on
        // every host, big-endian ones included. The cores write a 24-bit pixel
        // as the low three bytes of the value, lowest first, and the 24-bit
        // readers (BuildImage(), the filter staging, screenshots) take them as
        // R G B; and the filters (xBRZ, hq, interframe blending...) take the
        // top byte of a 32-bit pixel for padding -- with red there, as an
        // earlier big-endian layout had it, they dropped red wherever they
        // blended. Code that reads a pixel's bytes in memory must go by value.
        systemRedShift = 3;
        systemGreenShift = 11;
        systemBlueShift = 19;
        RGB_LOW_BITS_MASK = 0x00010101;
    } else {
        // 16-bit mode: RGB555 or RGB565
        if (rpi_ && rpi_using_rgb565_) {
            // RGB565: 5 bits red, 6 bits green, 5 bits blue
            systemRedShift = 11;
            systemGreenShift = 5;
            systemBlueShift = 0;
            RGB_LOW_BITS_MASK = 0x0821;  // Low bit of each component (R:bit 11, G:bit 5, B:bit 0)
        } else {
            // RGB555: 5 bits each for red, green, blue
            systemRedShift = 10;
            systemGreenShift = 5;
            systemBlueShift = 0;
            RGB_LOW_BITS_MASK = 0x0421;
        }
    }
}

DrawingPanel::DrawingPanel(wxWindow* parent, int _width, int _height)
    : DrawingPanelBase(_width, _height)
    , wxPanel(parent, wxID_ANY, wxPoint(0, 0), parent->GetClientSize(),
          wxFULL_REPAINT_ON_RESIZE | wxWANTS_CHARS)
{
}

void DrawingPanelBase::DrawingPanelInit()
{
    did_init = true;
    UpdateHdrState();
}

void DrawingPanelBase::UpdateHdrState()
{
    hdr::Settings s;
    s.enabled = OPTION(kDispHDR) && SupportsHdr();
    s.sdr_reference_nits = static_cast<float>(OPTION(kDispHDRReferenceWhite));
    s.peak_nits = static_cast<float>(OPTION(kDispHDRPeakBrightness));
    // Never encode above what the display can present: on the scRGB/EDR path
    // anything brighter just clips, and on PQ the compositor tone-maps a phantom
    // range and dims real highlights. When the display's peak is known, cap to it
    // -- this is also what makes the "auto" default (peak set to the option max)
    // resolve to the display's peak. 0 = unknown, leave the setting as-is.
    if (const uint32_t dp = hdr::DisplayPeakNits())
        s.peak_nits = std::min(s.peak_nits, static_cast<float>(dp));
    // The display's black floor, which anchors the dark end of the transfer so
    // shadows land where the panel can still separate them. 0 = unknown, and
    // then the dark end runs down to zero as it did before.
    s.display_min_nits = hdr::DisplayMinNits();
    s.highlight_knee = static_cast<float>(OPTION(kDispHDRHighlightKnee)) / 100.0f;
    s.shadow_contrast = static_cast<float>(OPTION(kDispHDRShadowContrast)) / 100.0f;
    s.input_is_rec2020 =
        OPTION(kDispColorCorrectionProfile) == config::ColorCorrectionProfile::kRec2020;
    // scRGB consumers (macOS EDR, SDL3) use a relative model where SDR white is
    // 1.0; the PQ path doesn't use this. Map our reference white to 1.0.
    // scRGB white point: the nits that map to 1.0 in the float output.
    //  * macOS EDR (and any relative scRGB surface): SDR white is the system
    //    brightness, so map the reference white to 1.0.
    //  * Windows scRGB via SDL: SDL auto-multiplies its SDR white point (> 1)
    //    into the output, so map that absolute white (HdrScRgbWhiteNits) to 1.0
    //    to cancel the multiply and land content at its true nits.
    //  * PQ path doesn't use this.
    if (PreferredHdrEncoding() == hdr::Encoding::kScRGBFp16) {
        const float scrgb_white = HdrScRgbWhiteNits();
        s.scrgb_white_nits = scrgb_white > 0.0f ? scrgb_white : s.sdr_reference_nits;
    } else {
        s.scrgb_white_nits = 80.0f;
    }
    s.scrgb_target_p3 = HdrScRgbUsesP3();
    hdr::Configure(s);

    hdr_encoding_ = s.enabled ? PreferredHdrEncoding() : hdr::Encoding::kNone;
}

const uint8_t* DrawingPanelBase::EncodeHdr(const uint8_t* src, int src_stride,
                                           int row_pixels, int rows, int* out_bpp)
{
    const int bpp = hdr::BytesPerPixel(hdr_encoding_);
    if (out_bpp)
        *out_bpp = bpp;
    if (bpp == 0 || row_pixels <= 0 || rows <= 0)
        return src;

    const int dst_stride = row_pixels * bpp;
    hdr_buf_.resize(static_cast<size_t>(dst_stride) * rows);

    switch (hdr_encoding_) {
        case hdr::Encoding::kPQ10:
            hdr::EncodePQ10(src, src_stride, row_pixels, rows,
                            reinterpret_cast<uint32_t*>(hdr_buf_.data()), dst_stride);
            break;
        case hdr::Encoding::kScRGBFp16:
            hdr::EncodeScRGBFp16(src, src_stride, row_pixels, rows,
                                 reinterpret_cast<uint16_t*>(hdr_buf_.data()), dst_stride);
            break;
        case hdr::Encoding::kNone:
            return src;
    }
    return hdr_buf_.data();
}

void DrawingPanelBase::PresentFrame()
{
    // Default: invalidate so a paint event re-presents the retained `todraw`.
    GetWindow()->Refresh();
}

void DrawingPanelBase::PaintEv(wxPaintEvent& ev)
{
    (void)ev; // unused params
    wxPaintDC dc(GetWindow());

    if (!todraw) {
        // since this is set for custom background, not drawing anything
        // will cause garbage to be displayed, so draw a black area
        draw_black_background(GetWindow());
        return;
    }

    DrawArea(dc);

    // currently we draw the OSD directly on the framebuffer to reduce flickering
    //DrawOSD(dc);
}

void DrawingPanelBase::EraseBackground(wxEraseEvent& ev)
{
    (void)ev; // unused params
    // do nothing, do not allow propagation
}

// In order to run filters in parallel, they have to run from the method of
// a wxThread-derived class
//   threads are only created once, if possible, to avoid thread creation
//   overhead every frame; mutex+cond used to signal start and sem for end

//   when threading, there _will_ be bands for any nontrivial filter
//   usually the top and bottom line(s) of each region will look a little
//   different.  To ease this a tiny bit, 2 extra lines are generated at
//   the top of each region, so hopefully only the bottom of the previous
//   region will look screwed up.  The only correct way to handle this
//   is to draw an increasingly larger band around the seam until the
//   seam cover matches a line in both top & bottom regions, and then apply
//   cover to seam.   Way too much trouble for this, though.

//   another issue to consider is whether or not these filters are thread-
//   safe to begin with.  The built-in ones are verifyable (I didn't verify
//   them, though).  The plugins cannot be verified.  However, unlike the MFC
//   interface, I will allow them to be threaded at user's discretion.
class FilterThread : public wxThread {
public:
    // Three-phase execution: IFB first, then Filter, then optional SeamFix
    enum class Phase { IFB, Filter, SeamFix };

    FilterThread() : wxThread(wxTHREAD_JOINABLE), lock_(), sig_(lock_),
                     phase_(Phase::IFB), seamBandStart_(-1), seamBandEnd_(-1),
                     seamSrc_(nullptr), seamDst_(nullptr),
                     src2_(nullptr), dst2_(nullptr), src2_size_(0), dst2_size_(0) {}

    ~FilterThread() {
        // Free pre-allocated conversion buffers
        if (src2_) free(src2_);
        if (dst2_) free(dst2_);
    }

    wxMutex lock_;
    wxCondition sig_;
    wxSemaphore* done_;
    wxSemaphore* ready_;  // Posted when thread is ready to receive work signals

    // Set these params before running
    int nthreads_;
    int threadno_;
    int width_;
    int height_;
    double scale_;
    const RENDER_PLUGIN_INFO* rpi_;
    int rpi_bpp_ = 4;  // Bytes per pixel for RPI plugin (default 32-bit = 4)
    bool rpi_using_rgb565_ = false;  // Plugin uses RGB565 (needs 555↔565 conversion)
    int panel_color_depth_ = 32;  // Panel's color depth (independent from global systemColorDepth)
    uint8_t* dst_;
    uint8_t* delta_;
#ifdef VBAM_RPI_PROXY_SUPPORT
    rpi_proxy::RpiProxyClient* rpi_proxy_client_ = nullptr;
    bool proxy_thread_started_ = false;
#endif

    // set this param every round
    // if NULL, end thread
    uint8_t* src_;

    // Execution phase
    Phase phase_;

    // Seam fix parameters (set when phase_ == SeamFix)
    // -1 means no seam work assigned to this thread
    int seamBandStart_;
    int seamBandEnd_;
    uint8_t* seamSrc_;  // Source base for seam processing
    uint8_t* seamDst_;  // Dest base for seam processing

    // Pre-allocated conversion buffers (reused across frames)
    uint32_t* src2_;
    uint32_t* dst2_;
    size_t src2_size_;
    size_t dst2_size_;

    ExitCode Entry() override {
#ifdef VBAM_RPI_PROXY_SUPPORT
        // Start the proxy thread for this filter thread
        if (rpi_proxy_client_ && OPTION(kDispFilter) == config::Filter::kPlugin) {
            rpi_proxy_client_->StartThread(static_cast<uint32_t>(threadno_));
            proxy_thread_started_ = true;
        }
#endif

        // Pre-compute all constants once at thread start (not per-frame)
        const int height_real = height_;
        const int procy = height_ * threadno_ / nthreads_;
        height_ = height_ * (threadno_ + 1) / nthreads_ - procy;

        // Cache depth format flags for fast branching
        // Use panel_color_depth_ instead of systemColorDepth to avoid race conditions
        const bool is_8bit = (panel_color_depth_ == 8);
        const bool is_16bit = (panel_color_depth_ == 16);
        const bool is_24bit = (panel_color_depth_ == 24);
        const bool is_32bit = !is_8bit && !is_16bit && !is_24bit;

        // Pre-compute strides using integer math where possible
        // For plugin filters, use the cached rpi_bpp_ to avoid global state issues
        // For non-plugin filters, use panel_color_depth_ (not systemColorDepth) to avoid race conditions
        const bool using_plugin = (rpi_ != nullptr);
        const int inbpp = using_plugin ? rpi_bpp_ : (panel_color_depth_ >> 3);
        // Calculate inrb based on actual bpp for plugins to avoid global state issues
        const int inrb = using_plugin ? ((rpi_bpp_ == 1) ? 4 : (rpi_bpp_ == 2) ? 2 : (rpi_bpp_ == 3) ? 0 : 1)
                                      : (is_8bit ? 4 : is_16bit ? 2 : is_24bit ? 0 : 1);
        const int instride = (width_ + inrb) * inbpp;

        // For 32bpp conversion: filters need left+right borders of 1 each
        const int total_width32 = width_ + 2;  // left border + image + right border
        const int instride32 = total_width32 * 4;

        const int outbpp = using_plugin ? rpi_bpp_ : (panel_color_depth_ >> 3);
        // Use integer scale calculation (scale_ is typically 2, 3, 4, etc.)
        const int scale_int = static_cast<int>(scale_);
        const int outstride = (width_ + inrb) * outbpp * scale_int;
        const int outstride32 = width_ * 4 * scale_int;

        // Pre-compute source offset (procy + 1 rows)
        const int src_offset = instride * (procy + 1);

        // Adjust delta once for this thread's band
        delta_ += instride * procy;

        // Skip scale rows of top border in output buffer
        dst_ += outstride * (procy + 1) * scale_int;

        uint8_t* const dest = dst_;

        // Pre-allocate conversion buffers for non-32bpp modes (reused across frames)
        if (!is_32bit) {
            // Calculate required buffer sizes
            const size_t src2_required = static_cast<size_t>(total_width32) * (height_real + 3);
            const size_t dst2_required = static_cast<size_t>(width_ * scale_int) * (height_real * scale_int + scale_int);

            // Reallocate only if needed (buffers persist across frames)
            if (src2_size_ < src2_required) {
                if (src2_) free(src2_);
                src2_ = static_cast<uint32_t*>(calloc(4, src2_required));
                src2_size_ = src2_required;
            }
            if (dst2_size_ < dst2_required) {
                if (dst2_) free(dst2_);
                dst2_ = static_cast<uint32_t*>(calloc(4, dst2_required));
                dst2_size_ = dst2_required;
            }
        }

        // Pre-compute scaled dimensions for conversion loops
        // Use height_ (this thread's slice) for multi-threaded mode, not height_real
        const int scaled_height = height_ * scale_int;
        const int scaled_width = width_ * scale_int;
        const int scaled_border_dest = inrb * scale_int;

        // Lock mutex before waiting on condition (required for wxCondition::Wait)
        if (nthreads_ > 1) {
            lock_.Lock();
            // Signal that this thread is ready to receive work signals
            ready_->Post();
        }

        while (nthreads_ == 1 || sig_.Wait() == wxCOND_NO_ERROR) {
            if (!src_) {
#ifdef VBAM_RPI_PROXY_SUPPORT
                // Stop the proxy thread when this filter thread is terminating
                if (proxy_thread_started_) {
                    rpi_proxy_client_->StopThread(static_cast<uint32_t>(threadno_));
                    proxy_thread_started_ = false;
                }
#endif
                if (nthreads_ > 1)
                    lock_.Unlock();
                return 0;
            }

            // Handle two-phase execution
            if (phase_ == Phase::IFB) {
                // Phase 1: Apply IFB to source frame before filtering
                const config::Interframe ifb_option = OPTION(kDispIFB);
                if (ifb_option != config::Interframe::kNone) {
                    // src_ points to frame start (set by DrawArea before signaling)
                    // Skip the 1-row top border to point to actual image data
                    // IFB functions use starty to offset both source AND history buffers
                    uint8_t* ifb_src = src_ + instride;  // Skip top border row
                    if (ifb_option == config::Interframe::kSmart) {
                        InterframeManager::Instance().ApplySmartIBRegion(
                            ifb_src, instride, width_, procy, height_,
                            systemColorDepth, threadno_);
                    } else if (ifb_option == config::Interframe::kMotionBlur) {
                        InterframeManager::Instance().ApplyMotionBlurRegion(
                            ifb_src, instride, width_, procy, height_,
                            systemColorDepth, threadno_);
                    }
                }

                if (nthreads_ == 1)
                    return 0;

                done_->Post();
                continue;
            }

            // Phase 3: SeamFix - re-process seam bands with full context
            if (phase_ == Phase::SeamFix) {
                if (seamBandStart_ >= 0 && seamBandEnd_ > seamBandStart_) {
                    if (OPTION(kDispFilter) == config::Filter::kPlugin && rpi_) {
                        // Plugin seam fix: re-run the plugin filter on the seam band.
                        // Same layout rules as ApplyFilterOptimized — seamSrc_ points at the
                        // first data pixel, rows are padded on the right by plugin_inrb pixels.
                        const int bandHeight = seamBandEnd_ - seamBandStart_;
                        const int bpp = rpi_bpp_;
                        const int plugin_inrb = (bpp == 4) ? 1 : 2;
                        const int plugin_instride = (width_ + plugin_inrb) * bpp;
                        const int plugin_outstride = plugin_instride * scale_int;

                        RENDER_PLUGIN_OUTP outdesc;
                        outdesc.Size = sizeof(outdesc);
                        outdesc.Flags = rpi_->Flags;
                        outdesc.SrcPtr = seamSrc_ + plugin_instride * seamBandStart_;
                        outdesc.SrcPitch = plugin_instride;
                        outdesc.SrcW = width_;
                        outdesc.SrcH = bandHeight;
                        outdesc.DstW = static_cast<int>(width_ * scale_);
                        outdesc.DstH = static_cast<int>(bandHeight * scale_);
                        outdesc.DstPitch = plugin_outstride;
                        outdesc.OutW = outdesc.DstW;
                        outdesc.OutH = outdesc.DstH;

                        // Source format conversion for seam fix (same as main filter path)
                        std::vector<uint8_t> src_seam_converted;
                        if (bpp == 4) {
                            size_t srcBytes = static_cast<size_t>(outdesc.SrcPitch) * outdesc.SrcH;
                            src_seam_converted.resize(srcBytes);
                            const uint32_t* s = static_cast<const uint32_t*>(outdesc.SrcPtr);
                            uint32_t* d = reinterpret_cast<uint32_t*>(src_seam_converted.data());
                            for (size_t j = 0; j < srcBytes / 4; j++) {
                                uint32_t p = s[j];
                                d[j] = 0xFF000000u | (p & 0x0000FF00u) | ((p >> 16) & 0xFFu) | ((p & 0xFFu) << 16);
                            }
                            outdesc.SrcPtr = src_seam_converted.data();
                        } else if (rpi_using_rgb565_) {
                            outdesc.Flags = (outdesc.Flags & ~RPI_555_SUPP) | RPI_565_SUPP;
                            size_t srcBytes = static_cast<size_t>(outdesc.SrcPitch) * outdesc.SrcH;
                            src_seam_converted.resize(srcBytes);
                            const uint16_t* s = static_cast<const uint16_t*>(outdesc.SrcPtr);
                            uint16_t* d = reinterpret_cast<uint16_t*>(src_seam_converted.data());
                            for (size_t j = 0; j < srcBytes / 2; j++) {
                                uint16_t p = s[j];
                                uint8_t r = (p >> 10) & 0x1f;
                                uint8_t g = (p >> 5) & 0x1f;
                                uint8_t b = p & 0x1f;
                                d[j] = (r << 11) | (((g << 1) | (g >> 4)) << 5) | b;
                            }
                            outdesc.SrcPtr = src_seam_converted.data();
                        }

                        std::vector<uint8_t> tempBuf(static_cast<size_t>(plugin_outstride) * outdesc.DstH);
                        outdesc.DstPtr = tempBuf.data();

#ifdef VBAM_RPI_PROXY_SUPPORT
                        if (rpi_proxy_client_) {
                            rpi_proxy_client_->ApplyFilter(&outdesc, static_cast<uint32_t>(threadno_), 0);
                        } else
#endif
                        {
                            std::lock_guard<std::mutex> lock(g_rpi_output_mutex);
                            rpi_->Output(&outdesc);
                        }

                        // Convert seam fix output back to VBA-M format (strip alpha, swap R↔B).
                        if (bpp == 4) {
                            uint32_t* d = reinterpret_cast<uint32_t*>(tempBuf.data());
                            size_t dstPixels = static_cast<size_t>(plugin_outstride) * outdesc.DstH / 4;
                            for (size_t j = 0; j < dstPixels; j++) {
                                uint32_t p = d[j];
                                d[j] = (p & 0x0000FF00u) | ((p >> 16) & 0xFFu) | ((p & 0xFFu) << 16);
                            }
                        } else if (rpi_using_rgb565_) {
                            uint16_t* d = reinterpret_cast<uint16_t*>(tempBuf.data());
                            size_t dstBytes = static_cast<size_t>(plugin_outstride) * outdesc.DstH;
                            for (size_t j = 0; j < dstBytes / 2; j++) {
                                uint16_t p = d[j];
                                uint8_t r = (p >> 11) & 0x1f;
                                uint8_t g6 = (p >> 5) & 0x3f;
                                uint8_t b = p & 0x1f;
                                d[j] = (r << 10) | ((g6 >> 1) << 5) | b;
                            }
                        }

                        // Copy inner rows (skip context at edges) to destination.
                        // Copy only the data portion of each row; tempBuf rows have trailing padding.
                        const int skipRows = kFilterContextRadius * scale_int;
                        const int copyRows = outdesc.DstH - 2 * skipRows;
                        const int dstStartY = (seamBandStart_ + kFilterContextRadius) * scale_int;

                        if (copyRows > 0) {
                            const int data_bytes_per_row = width_ * bpp * scale_int;
                            uint8_t* dstRow = seamDst_ + outstride * dstStartY;
                            const uint8_t* srcRow = tempBuf.data() + plugin_outstride * skipRows;

                            for (int y = 0; y < copyRows; y++) {
                                memcpy(dstRow, srcRow, data_bytes_per_row);
                                dstRow += outstride;
                                srcRow += plugin_outstride;
                            }
                        }
                    } else {
                        // Built-in filter seam fix
                        ProcessSeamBand(seamSrc_, instride, seamDst_, outstride,
                                        width_, height_real, seamBandStart_, seamBandEnd_, scale_int);
                    }
                }

                done_->Post();
                continue;
            }

            // Phase 2: Apply filter to IFB-processed source
            // Advance source pointer to this thread's band
            src_ += src_offset;

            // For single-threaded mode, apply IFB before filter
            // (multi-threaded mode handles this in separate phase)
            if (nthreads_ == 1) {
                const config::Interframe ifb_option = OPTION(kDispIFB);
                if (ifb_option != config::Interframe::kNone) {
                    // src_ already points to this thread's band (after src_offset)
                    // IFB operates on source at native resolution before scaling
                    if (ifb_option == config::Interframe::kSmart) {
                        InterframeManager::Instance().ApplySmartIBRegion(
                            src_, instride, width_, procy, height_,
                            systemColorDepth, threadno_);
                    } else if (ifb_option == config::Interframe::kMotionBlur) {
                        InterframeManager::Instance().ApplyMotionBlurRegion(
                            src_, instride, width_, procy, height_,
                            systemColorDepth, threadno_);
                    }
                }
            }

            // Cache filter option for this frame
            const config::Filter filter_option = OPTION(kDispFilter);

            if (filter_option == config::Filter::kNone) {
                // No filter, but IFB might be enabled (already applied above).
                // We need to copy the (possibly IFB-modified) source to destination.
                // src_ points to this thread's band in the source buffer.
                // dest points to this thread's band in the destination buffer.
                for (int y = 0; y < height_; y++) {
                    memcpy(dest + y * outstride, src_ + y * instride, width_ * outbpp);
                }

                if (nthreads_ == 1)
                    return 0;

                done_->Post();
                continue;
            }

            // Apply filter - optimized path selection
            if (is_32bit) {
                // Direct 32bpp path - no conversion needed
                ApplyFilterOptimized(instride, outstride, filter_option);
            } else if (filter_option == config::Filter::kPlugin) {
                // Plugin filters handle their own format - pass data directly without conversion
                // Plugins with RPI_OUT_565 flag expect 16-bit data, not 32-bit converted data
                ApplyFilterOptimized(instride, outstride, filter_option);
            } else {
                // Non-32bpp with built-in filter: convert to 32bpp, apply filter, convert back
                // Save current shift values (set for original depth)
                const int saved_red_shift = systemRedShift;
                const int saved_green_shift = systemGreenShift;
                const int saved_blue_shift = systemBlueShift;
                const int saved_rgb_low_bits_mask = RGB_LOW_BITS_MASK;

                // Set shift values for 32bpp format that filters expect
                systemRedShift = 19;
                systemGreenShift = 11;
                systemBlueShift = 3;
                RGB_LOW_BITS_MASK = 0x00010101;

                // Convert input to 32bpp (buffers pre-allocated above)
                int pos = total_width32;  // Start at row 1 (skip row 0 for top border)

                if (is_8bit) {
                    // 8bpp format: RRRGGGBB (3 red, 3 green, 2 blue bits)
                    int src_pos = 0;
                    for (int y = 0; y < height_; y++) {
                        const int left_border_pos = pos++;
                        for (int x = 0; x < width_; x++) {
                            const uint8_t src_val = src_[src_pos++];
                            const uint8_t r3 = (src_val >> 5) & 0x7;
                            const uint8_t g3 = (src_val >> 2) & 0x7;
                            const uint8_t b2 = src_val & 0x3;
                            const uint8_t r8 = (r3 << 5) | (r3 << 2) | (r3 >> 1);
                            const uint8_t g8 = (g3 << 5) | (g3 << 2) | (g3 >> 1);
                            const uint8_t b8 = (b2 << 6) | (b2 << 4) | (b2 << 2) | b2;
                            src2_[pos++] = b8 | (g8 << 8) | (r8 << 16);
                        }
                        src2_[left_border_pos] = src2_[left_border_pos + 1];
                        src2_[pos] = src2_[pos - 1];
                        pos++;
                        src_pos += inrb;
                    }
                } else if (is_16bit) {
                    // 16bpp RGB555 format
                    const uint16_t* src16 = reinterpret_cast<const uint16_t*>(src_);
                    int src_pos = 0;
                    for (int y = 0; y < height_; y++) {
                        const int left_border_pos = pos++;
                        for (int x = 0; x < width_; x++) {
                            const uint16_t src_val = src16[src_pos++];
                            const uint8_t r5 = (src_val >> 10) & 0x1f;
                            const uint8_t g5 = (src_val >> 5) & 0x1f;
                            const uint8_t b5 = src_val & 0x1f;
                            const uint8_t r8 = (r5 << 3) | (r5 >> 2);
                            const uint8_t g8 = (g5 << 3) | (g5 >> 2);
                            const uint8_t b8 = (b5 << 3) | (b5 >> 2);
                            src2_[pos++] = b8 | (g8 << 8) | (r8 << 16);
                        }
                        src2_[left_border_pos] = src2_[left_border_pos + 1];
                        src2_[pos] = src2_[pos - 1];
                        pos++;
                        src_pos += inrb;
                    }
                } else {  // is_24bit
                    int src_pos = 0;
                    for (int y = 0; y < height_; y++) {
                        const int left_border_pos = pos++;
                        for (int x = 0; x < width_; x++) {
                            src2_[pos++] = src_[src_pos] | (src_[src_pos+1] << 8) | (src_[src_pos+2] << 16);
                            src_pos += 3;
                        }
                        src2_[left_border_pos] = src2_[left_border_pos + 1];
                        src2_[pos] = src2_[pos - 1];
                        pos++;
                    }
                }

                // Fill top border row by duplicating row 1
                memcpy(src2_, src2_ + total_width32, total_width32 * sizeof(uint32_t));

                // Fill bottom 2 extra rows by duplicating the last image row
                const int last_row_offset = total_width32 * height_;
                memcpy(src2_ + last_row_offset + total_width32, src2_ + last_row_offset, total_width32 * sizeof(uint32_t));
                memcpy(src2_ + last_row_offset + total_width32 * 2, src2_ + last_row_offset, total_width32 * sizeof(uint32_t));

                // Point to first image pixel (skip top row + left border)
                uint8_t* filter_src = reinterpret_cast<uint8_t*>(src2_ + total_width32 + 1);
                // Skip top border rows in output
                const int dst_offset = scaled_width * scale_int;
                uint8_t* filter_dst = reinterpret_cast<uint8_t*>(dst2_ + dst_offset);

                if (filter_option == config::Filter::kPlugin) {
                    // Plugin filter - use proxy or direct plugin call
                    // This path uses internal 32-bit buffers (src2_, dst2_) which have
                    // no side borders, only top border rows. The borders are handled
                    // during conversion back to original format.
                    RENDER_PLUGIN_OUTP outdesc;
                    outdesc.Size = sizeof(outdesc);
                    outdesc.Flags = rpi_->Flags;
                    outdesc.SrcPtr = filter_src;
                    outdesc.SrcPitch = instride32;
                    outdesc.SrcW = width_;
                    outdesc.SrcH = height_;
                    outdesc.DstPtr = filter_dst;
                    // dst2_ is tightly packed (no side borders), so DstPitch = data width
                    const int data_bytes_per_row32 = scaled_width * 4;
                    outdesc.DstPitch = data_bytes_per_row32;
                    outdesc.DstW = scaled_width;
                    outdesc.DstH = static_cast<int>(height_ * scale_);
                    outdesc.OutW = outdesc.DstW;
                    outdesc.OutH = outdesc.DstH;

#ifdef VBAM_RPI_PROXY_SUPPORT
                    if (rpi_proxy_client_) {
                        // Pass outstride32 as actualDstPitch for consistency
                        // (they're equal since dst2_ has no side borders)
                        rpi_proxy_client_->ApplyFilter(&outdesc, static_cast<uint32_t>(threadno_), outstride32);
                    } else
#endif
                    {
                        std::lock_guard<std::mutex> lock(g_rpi_output_mutex);
                        rpi_->Output(&outdesc);
                    }
                } else {
                    // Built-in filter
                    Filter32(filter_src, instride32, filter_dst, outstride32, filter_option);
                }

                // Convert 32bpp output back to original depth
                const uint32_t* dst32 = dst2_ + dst_offset;

                if (is_8bit) {
                    int dst_pos = 0;
                    pos = 0;
                    for (int y = 0; y < scaled_height; y++) {
                        for (int x = 0; x < scaled_width; x++) {
                            const uint32_t color = dst32[dst_pos++];
                            const uint8_t r8 = (color >> 16) & 0xff;
                            const uint8_t g8 = (color >> 8) & 0xff;
                            const uint8_t b8 = color & 0xff;
                            dest[pos++] = ((r8 >> 5) << 5) | ((g8 >> 5) << 2) | (b8 >> 6);
                        }
                        pos += scaled_border_dest;
                    }
                } else if (is_16bit) {
                    uint16_t* dest16 = reinterpret_cast<uint16_t*>(dest);
                    int dst_pos = 0;
                    pos = 0;
                    for (int y = 0; y < scaled_height; y++) {
                        for (int x = 0; x < scaled_width; x++) {
                            const uint32_t color = dst32[dst_pos++];
                            const uint8_t r8 = (color >> 16) & 0xff;
                            const uint8_t g8 = (color >> 8) & 0xff;
                            const uint8_t b8 = color & 0xff;
                            dest16[pos++] = ((r8 >> 3) << 10) | ((g8 >> 3) << 5) | (b8 >> 3);
                        }
                        pos += scaled_border_dest;
                    }
                } else {  // is_24bit
                    int dst_pos = 0;
                    pos = 0;
                    for (int y = 0; y < scaled_height; y++) {
                        for (int x = 0; x < scaled_width; x++) {
                            // The low three bytes of the value (see the filter
                            // threads' 24-bit copy-out).
                            const uint32_t v = dst32[dst_pos++];
                            dest[pos] = v & 0xff;
                            dest[pos+1] = (v >> 8) & 0xff;
                            dest[pos+2] = (v >> 16) & 0xff;
                            pos += 3;
                        }
                    }
                }

                // Restore original shift values
                systemRedShift = saved_red_shift;
                systemGreenShift = saved_green_shift;
                systemBlueShift = saved_blue_shift;
                RGB_LOW_BITS_MASK = saved_rgb_low_bits_mask;
            }

            if (nthreads_ == 1) {
                return 0;
            }

            done_->Post();
        }

#ifdef VBAM_RPI_PROXY_SUPPORT
        // Stop the proxy thread when this filter thread is done
        if (proxy_thread_started_) {
            rpi_proxy_client_->StopThread(static_cast<uint32_t>(threadno_));
            proxy_thread_started_ = false;
        }
#endif

        return 0;
    }

private:
    // Optimized filter application with cached option
    void ApplyFilterOptimized(int instride, int outstride, config::Filter filter_option) {
        if (filter_option == config::Filter::kPlugin) {
            // Stage source/destination into buffers suitable for RPI plugins.
            // Different plugin flavors assume different source strides:
            // - xBR-family (v2+, no MMX) access SrcPtr-4 and wider context — 2 pixels
            //   of padding per side (edge-replicated) keeps those reads on sane data.
            // - v1 plugins (e.g. BilinearPlus) hardcode `SrcPtr + SrcW*2 + 4` for the
            //   next row — that matches master's `(SrcW + 2) * bpp` with 1-pixel pads.
            // - MMX/SSE plugins (e.g. mdntsc_sse) advance the source by `SrcW * 2`
            //   per row (tight), so for those we must use zero padding.
            const unsigned int pluginVersion = rpi_->Flags & 0xff;
            const bool pluginIsMMX = (rpi_->Flags & RPI_MMX_USED) != 0;
            int kPluginCtx;
            if (pluginIsMMX) {
                kPluginCtx = 0;
            } else if (pluginVersion == 1) {
                kPluginCtx = 1;
            } else {
                kPluginCtx = 2;
            }
            const int bpp = rpi_bpp_;
            const int paddedWidth = width_ + 2 * kPluginCtx;
            const int paddedHeight = height_ + 2 * kPluginCtx;
            const int paddedSrcPitch = paddedWidth * bpp;
            const int scaled_width = static_cast<int>(width_ * scale_);
            const int scaled_height = static_cast<int>(height_ * scale_);

            RENDER_PLUGIN_OUTP outdesc;
            outdesc.Size = sizeof(outdesc);
            outdesc.Flags = rpi_->Flags;
            outdesc.SrcPitch = paddedSrcPitch;
            outdesc.SrcW = width_;
            outdesc.SrcH = height_;
            outdesc.DstPitch = outstride;
            outdesc.DstW = scaled_width;
            outdesc.DstH = scaled_height;
            outdesc.OutW = outdesc.DstW;
            outdesc.OutH = outdesc.DstH;

            // Zero-copy path for the proxy: write format-converted source
            // straight into the shared-memory src buffer and have the plugin
            // write output straight into the shared-memory dst buffer. Reading
            // back then folds the format conversion with the shared-mem read,
            // avoiding two full-frame memcpys per call.
            const size_t srcBytes = static_cast<size_t>(paddedSrcPitch) * paddedHeight;
#ifdef VBAM_RPI_PROXY_SUPPORT
            const size_t dstBytes = static_cast<size_t>(outstride) * scaled_height;
#endif
            uint8_t* src_buffer = nullptr;
            uint8_t* dst_buffer = dst_;
            std::vector<uint8_t> src_fallback;
#ifdef VBAM_RPI_PROXY_SUPPORT
            if (rpi_proxy_client_ &&
                srcBytes <= rpi_proxy::RpiProxyClient::kMaxBufferBytes &&
                dstBytes <= rpi_proxy::RpiProxyClient::kMaxBufferBytes) {
                src_buffer = static_cast<uint8_t*>(
                    rpi_proxy_client_->GetSrcBuffer(static_cast<uint32_t>(threadno_)));
                uint8_t* shared_dst = static_cast<uint8_t*>(
                    rpi_proxy_client_->GetDstBuffer(static_cast<uint32_t>(threadno_)));
                if (src_buffer && shared_dst) {
                    dst_buffer = shared_dst;
                } else {
                    src_buffer = nullptr;  // Proxy not ready — fall back to staging.
                }
            }
#endif
            if (!src_buffer) {
                src_fallback.resize(srcBytes);
                src_buffer = src_fallback.data();
            }

            auto convert_pixel_888 = [](uint32_t p) -> uint32_t {
                return 0xFF000000u | (p & 0x0000FF00u) | ((p >> 16) & 0xFFu) | ((p & 0xFFu) << 16);
            };
            auto convert_pixel_565 = [](uint16_t p) -> uint16_t {
                uint8_t r = (p >> 10) & 0x1f;
                uint8_t g = (p >> 5) & 0x1f;
                uint8_t b = p & 0x1f;
                return (r << 11) | (((g << 1) | (g >> 4)) << 5) | b;
            };

            if (bpp == 4) {
                for (int y = 0; y < height_; y++) {
                    const uint32_t* s = reinterpret_cast<const uint32_t*>(src_ + y * instride);
                    uint32_t* d = reinterpret_cast<uint32_t*>(
                        src_buffer + (y + kPluginCtx) * paddedSrcPitch) + kPluginCtx;
                    for (int x = 0; x < width_; x++) d[x] = convert_pixel_888(s[x]);
                    // Replicate edge pixels into horizontal padding.
                    for (int k = 1; k <= kPluginCtx; k++) { d[-k] = d[0]; d[width_ - 1 + k] = d[width_ - 1]; }
                }
            } else if (rpi_using_rgb565_) {
                outdesc.Flags = (outdesc.Flags & ~RPI_555_SUPP) | RPI_565_SUPP;
                for (int y = 0; y < height_; y++) {
                    const uint16_t* s = reinterpret_cast<const uint16_t*>(src_ + y * instride);
                    uint16_t* d = reinterpret_cast<uint16_t*>(
                        src_buffer + (y + kPluginCtx) * paddedSrcPitch) + kPluginCtx;
                    for (int x = 0; x < width_; x++) d[x] = convert_pixel_565(s[x]);
                    for (int k = 1; k <= kPluginCtx; k++) { d[-k] = d[0]; d[width_ - 1 + k] = d[width_ - 1]; }
                }
            } else if (bpp == 2) {
                for (int y = 0; y < height_; y++) {
                    const uint16_t* s = reinterpret_cast<const uint16_t*>(src_ + y * instride);
                    uint16_t* d = reinterpret_cast<uint16_t*>(
                        src_buffer + (y + kPluginCtx) * paddedSrcPitch) + kPluginCtx;
                    memcpy(d, s, width_ * 2);
                    for (int k = 1; k <= kPluginCtx; k++) { d[-k] = d[0]; d[width_ - 1 + k] = d[width_ - 1]; }
                }
            }

            // Replicate the first/last real rows into the vertical padding rows.
            for (int k = 1; k <= kPluginCtx; k++) {
                memcpy(src_buffer + (kPluginCtx - k) * paddedSrcPitch,
                       src_buffer + kPluginCtx * paddedSrcPitch,
                       paddedSrcPitch);
                memcpy(src_buffer + (kPluginCtx + height_ - 1 + k) * paddedSrcPitch,
                       src_buffer + (kPluginCtx + height_ - 1) * paddedSrcPitch,
                       paddedSrcPitch);
            }

            outdesc.SrcPtr = src_buffer + kPluginCtx * paddedSrcPitch + kPluginCtx * bpp;
            outdesc.DstPtr = dst_buffer;

            bool plugin_ok = true;
#ifdef VBAM_RPI_PROXY_SUPPORT
            if (rpi_proxy_client_) {
                plugin_ok = rpi_proxy_client_->ApplyFilter(
                    &outdesc, static_cast<uint32_t>(threadno_), 0);
            } else
#endif
            {
                std::lock_guard<std::mutex> lock(g_rpi_output_mutex);
                rpi_->Output(&outdesc);
            }

            if (!plugin_ok) {
                // Plugin call failed — dst_ and the shared dst buffer are in an
                // undefined state. Leaving dst_ unchanged keeps the last good
                // frame on screen rather than rendering garbage.
                return;
            }

            // Convert plugin output to VBA-M's native format, reading from
            // dst_buffer (shared or panel) and writing to dst_ (panel). When
            // dst_buffer == dst_ (no zero-copy), the loop effectively works
            // in place; when dst_buffer is the shared buffer this loop also
            // folds in the copy-back step, so no extra pass is needed.
            if (bpp == 4) {
                for (int y = 0; y < scaled_height; y++) {
                    const uint32_t* s = reinterpret_cast<const uint32_t*>(dst_buffer + y * outstride);
                    uint32_t* d = reinterpret_cast<uint32_t*>(dst_ + y * outstride);
                    for (int x = 0; x < scaled_width; x++) {
                        uint32_t p = s[x];
                        d[x] = (p & 0x0000FF00u) | ((p >> 16) & 0xFFu) | ((p & 0xFFu) << 16);
                    }
                }
            } else if (rpi_using_rgb565_) {
                for (int y = 0; y < scaled_height; y++) {
                    const uint16_t* s = reinterpret_cast<const uint16_t*>(dst_buffer + y * outstride);
                    uint16_t* d = reinterpret_cast<uint16_t*>(dst_ + y * outstride);
                    for (int x = 0; x < scaled_width; x++) {
                        uint16_t p = s[x];
                        uint8_t r = (p >> 11) & 0x1f;
                        uint8_t g6 = (p >> 5) & 0x3f;
                        uint8_t b = p & 0x1f;
                        d[x] = (r << 10) | ((g6 >> 1) << 5) | b;
                    }
                }
            } else if (dst_buffer != dst_) {
                // 555 plugin on the zero-copy path: no format conversion, but
                // we still need to move the scaled image out of shared memory
                // into the panel buffer.
                const int data_bytes = scaled_width * bpp;
                for (int y = 0; y < scaled_height; y++) {
                    memcpy(dst_ + y * outstride, dst_buffer + y * outstride, data_bytes);
                }
            }
        } else {
            Filter32(src_, instride, dst_, outstride, filter_option);
        }
    }

    // Run the selected built-in filter on a 32bpp band. The channel layout of
    // the band is whatever systemRedShift & co. describe at this point: the
    // panel's own for the direct path, the 32bpp staging layout for the
    // converted one (ScanlinesTV and friends read those shifts the same way).
    void Filter32(uint8_t* src, int instride, uint8_t* dst, int outstride,
                  config::Filter filter_option) {
        (void)filter_option;
        ApplyFilter32(src, instride, delta_, dst, outstride, width_, height_);
    }
};

void DrawingPanelBase::DrawArea(uint8_t** data)
{
    // Adopt a pending in-place filter change before anything reads `scale`,
    // which holds the filter's own scale until DlssNrDisplayStage() below.
    BeginDlssNrFrame();
    UpdateDlssNrState();

    // double-buffer buffer:
    //   if filtering, this is filter output, retained for redraws
    //   if not filtering, we still retain current image for redraws
    int outbpp = panel_color_depth_ >> 3;
    int inrb = (panel_color_depth_ == 8) ? 4 : (panel_color_depth_ == 16) ? 2 : (panel_color_depth_ == 24) ? 0 : 1;
    int outstride = std::ceil((width + inrb) * outbpp * scale);


    if (OPTION(kDispFilter) != config::Filter::kNone || UsingDlssNr() ||
        OPTION(kDispIFB) != config::Interframe::kNone) {
        if (!pixbuf2) {
            int allocstride = outstride, alloch = height;

            // gb may write borders, so allocate enough for them
            if (width == GameArea::GBWidth && height == GameArea::GBHeight) {
                allocstride = std::ceil((GameArea::SGBWidth + inrb) * outbpp * scale);
                alloch = GameArea::SGBHeight;
            }

            pixbuf2 = (uint8_t*)calloc(allocstride, (int)std::ceil((alloch + 2) * scale));
        }
        todraw = pixbuf2;
    } else {
        // No filter: use g_pix directly, don't allocate or swap buffers
        todraw = *data;
    }

    // Use multiple threads for filter processing (up to 8).
    // Force single-threaded for MT plugins - they handle parallelism internally
    // and their thread decomposition fails on small band sizes.
    const int max_threads = rpi_is_mt_ ? 1 : GetMaxFilterThreads();

    // Compute stride for InterframeManager initialization
    int instride = (width + inrb) * (panel_color_depth_ >> 3);

    const bool have_filter = OPTION(kDispFilter) != config::Filter::kNone;
    const bool have_ifb = OPTION(kDispIFB) != config::Interframe::kNone;
    const bool use_threads = have_filter || have_ifb;

    // Which side of the display filter the DLSS NR pass runs on. With no
    // filter there is nothing to be before or after, so that folds into the
    // pre case, where the network sees the frame at its native size.
    // At display size the pass runs after everything else, in
    // DlssNrDisplayStage().
    const bool dlss_display = DlssNrAtDisplay();
    const bool dlss_post = UsingDlssNr() && have_filter && !dlss_display &&
        OPTION(kDispDlssNrStage) == dlssnr::kAfterFilter;
    const bool dlss_pre = UsingDlssNr() && !dlss_post && !dlss_display;

    // The pre-pass hands the filter threads a denoised frame laid out exactly
    // like g_pix, which they read in place of it. The post-pass runs after
    // they join, below.
    uint8_t* const src_frame = (dlss_pre && use_threads)
        ? DlssNrPreFilter(*data, instride, width, height) : *data;

    // First, apply filters, if applicable, in parallel, if enabled
    // FIXME: && (gopts.ifb != FF_MOTION_BLUR || !renderer_can_motion_blur)
    if (use_threads) {
        if (nthreads != max_threads) {
            if (nthreads) {
                if (nthreads > 1)
                    for (int i = 0; i < nthreads; i++) {
                        threads[i].lock_.Lock();
                        threads[i].src_ = NULL;
                        threads[i].sig_.Signal();
                        threads[i].lock_.Unlock();
                        threads[i].Wait();
                    }

                delete[] threads;
            }

            nthreads = max_threads;
            threads = new FilterThread[nthreads];

            // Initialize InterframeManager for per-region IFB processing (only if IFB enabled)
            if (OPTION(kDispIFB) != config::Interframe::kNone) {
                InterframeManager::Instance().Init(width, height, instride, nthreads);
            }

            // first time around, no threading in order to avoid
            // static initializer conflicts
            threads[0].threadno_ = 0;
            threads[0].nthreads_ = 1;
            threads[0].width_ = width;
            threads[0].height_ = height;
            threads[0].scale_ = scale;
            threads[0].src_ = src_frame;
            threads[0].dst_ = todraw;
            threads[0].delta_ = delta;
            threads[0].rpi_ = rpi_;
            threads[0].phase_ = FilterThread::Phase::Filter;
            threads[0].rpi_bpp_ = rpi_bpp_;
            threads[0].rpi_using_rgb565_ = rpi_using_rgb565_;
            threads[0].panel_color_depth_ = panel_color_depth_;
#ifdef VBAM_RPI_PROXY_SUPPORT
            threads[0].rpi_proxy_client_ = rpi_proxy_client_;
#endif
            threads[0].Entry();
            // IFB is handled inside Entry() for single-threaded mode

            // go ahead and start the threads up, though
            if (nthreads > 1) {
                for (int i = 0; i < nthreads; i++) {
                    threads[i].threadno_ = i;
                    threads[i].nthreads_ = nthreads;
                    threads[i].width_ = width;
                    threads[i].height_ = height;
                    threads[i].scale_ = scale;
                    threads[i].dst_ = todraw;
                    threads[i].delta_ = delta;
                    threads[i].rpi_ = rpi_;
                    threads[i].rpi_bpp_ = rpi_bpp_;
                    threads[i].rpi_using_rgb565_ = rpi_using_rgb565_;
                    threads[i].panel_color_depth_ = panel_color_depth_;
#ifdef VBAM_RPI_PROXY_SUPPORT
                    threads[i].rpi_proxy_client_ = rpi_proxy_client_;
#endif
                    threads[i].done_ = &filt_done;
                    threads[i].phase_ = FilterThread::Phase::Filter;
                    threads[i].ready_ = &filt_ready;
                    threads[i].Create();
                    threads[i].Run();
                }
                // Wait for all threads to signal they're ready before returning
                // This prevents lost signals on the next frame
                for (int i = 0; i < nthreads; i++) {
                    filt_ready.Wait();
                }
            }
        } else if (nthreads == 1) {
            threads[0].threadno_ = 0;
            threads[0].nthreads_ = 1;
            threads[0].width_ = width;
            threads[0].height_ = height;
            threads[0].scale_ = scale;
            threads[0].src_ = src_frame;
            threads[0].dst_ = todraw;
            threads[0].delta_ = delta;
            threads[0].rpi_ = rpi_;
            threads[0].phase_ = FilterThread::Phase::Filter;
            threads[0].rpi_bpp_ = rpi_bpp_;
            threads[0].rpi_using_rgb565_ = rpi_using_rgb565_;
            threads[0].panel_color_depth_ = panel_color_depth_;
#ifdef VBAM_RPI_PROXY_SUPPORT
            threads[0].rpi_proxy_client_ = rpi_proxy_client_;
#endif
            threads[0].Entry();
            // IFB is handled inside Entry() for single-threaded mode
        } else {
            // Phase 1: Run IFB threads first (before filters)
            if (OPTION(kDispIFB) != config::Interframe::kNone) {
                for (int i = 0; i < nthreads; i++) {
                    threads[i].phase_ = FilterThread::Phase::IFB;
                    threads[i].lock_.Lock();
                    threads[i].src_ = src_frame;
                    threads[i].sig_.Signal();
                    threads[i].lock_.Unlock();
                }

                for (int i = 0; i < nthreads; i++)
                    filt_done.Wait();
            }

            // Phase 2: Run filter threads (on IFB-processed source)
            for (int i = 0; i < nthreads; i++) {
                threads[i].phase_ = FilterThread::Phase::Filter;
                threads[i].lock_.Lock();
                threads[i].src_ = src_frame;
                threads[i].sig_.Signal();
                threads[i].lock_.Unlock();
            }

            for (int i = 0; i < nthreads; i++)
                filt_done.Wait();

            // Fix seams between thread regions by re-processing bands around boundaries
            // This runs in parallel using the existing filter threads
            // Only runs here (not on first frame when threads are just starting)
            if (nthreads > 1 && OPTION(kDispFilter) != config::Filter::kNone) {
                // Collect seam positions and merge overlapping bands
                std::vector<std::pair<int, int>> seamBands;  // (startY, endY) in source coords

                for (int i = 1; i < nthreads; i++) {
                    int seamY = height * i / nthreads;
                    int bandStart = std::max(0, seamY - kFilterContextRadius - kSeamMarginRows);
                    int bandEnd = std::min(height, seamY + kFilterContextRadius + kSeamMarginRows);

                    // Merge with previous band if overlapping
                    if (!seamBands.empty() && bandStart <= seamBands.back().second) {
                        seamBands.back().second = std::max(seamBands.back().second, bandEnd);
                    } else {
                        seamBands.push_back({bandStart, bandEnd});
                    }
                }

                // Assign seam bands to threads and run in parallel
                const int scale_int = static_cast<int>(scale);
                // Source base: skip 1 border row
                uint8_t* src_base = src_frame + instride;
                // Dest base: skip 1*scale border rows
                uint8_t* dst_base = todraw + outstride * scale_int;

                const int numBands = static_cast<int>(seamBands.size());
                for (int i = 0; i < nthreads; i++) {
                    threads[i].phase_ = FilterThread::Phase::SeamFix;
                    // Assign band to thread (some threads may have no work)
                    if (i < numBands) {
                        threads[i].seamBandStart_ = seamBands[i].first;
                        threads[i].seamBandEnd_ = seamBands[i].second;
                    } else {
                        threads[i].seamBandStart_ = -1;  // No work for this thread
                        threads[i].seamBandEnd_ = -1;
                    }
                    threads[i].seamSrc_ = src_base;
                    threads[i].seamDst_ = dst_base;
                    threads[i].lock_.Lock();
                    threads[i].src_ = src_base;  // Keep src_ non-null to avoid thread exit
                    threads[i].sig_.Signal();
                    threads[i].lock_.Unlock();
                }

                for (int i = 0; i < nthreads; i++)
                    filt_done.Wait();
            }
        }
    }

    // The pass runs out here rather than inside the filter threads: a band is
    // only a slice of the image, so the network would hallucinate across every
    // seam, and pinning the filter to one thread to avoid that is what made a
    // 2x filter stutter. By now the threads have joined, so todraw holds one
    // whole image.
    if (dlss_post) {
        uint8_t* const img = todraw + (outstride * static_cast<int>(scale));
        DlssNrApply(img, outstride, img, outstride, static_cast<int>(width * scale),
            static_cast<int>(height * scale));
    } else if (dlss_pre && !use_threads) {
        // Nothing else ran, so this is all that stands between the emulated
        // frame and the screen.
        DlssNrApply(*data + instride, instride, todraw + outstride, outstride, width, height);
    }

    // Back to the full scale; at display size, the pass and the frame drawn.
    DlssNrDisplayStage(*data, instride, use_threads, &outstride);

    // Note: We do NOT modify *data (which is g_pix) here.
    // g_pix must always point to the emulator's allocated buffer.
    // Modifying it would cause the panel destructor to free the wrong buffer,
    // leaving g_pix as a dangling pointer after panel reset.

    // draw OSD text old-style (directly into output buffer), if needed
    // new style flickers too much, so we'll stick to this for now
    if (wxGetApp().frame->IsFullScreen() || !OPTION(kPrefDisableStatus)) {
        GameArea* panel = wxGetApp().frame->GetPanel();

        int scaled_width = (int)std::ceil(width * scale);
        int scaled_height = (int)std::ceil(height * scale);

        if (panel->osdstat.size()) {
            wxString statText = wxString::FromUTF8(panel->osdstat.c_str());
            // Position closer to top-left for better visibility at native resolution
            // At scale=1.0 (native GBA/GB res): (4, 4) instead of (10, 20)
            int x = (int)std::ceil(4 * scale);
            int y = (int)std::ceil(4 * scale);
            drawTextWx(todraw + outstride * (panel_color_depth_ != 24), outstride,
                x, y, statText, scaled_width, scaled_height, scale, panel_color_depth_);
        }

        if (!panel->osdtext.empty()) {
            if (systemGetClock() - panel->osdtime < OSD_TIME) {
                // Position near bottom of screen, scaled with filter
                // At scale=1.0 (native res): positioned to allow 3 lines of text
                int x = (int)std::ceil(4 * scale);
                int osd_offset = (panel->game_type() == IMAGE_GB) ? 106 : 64;
                int y = scaled_height - (int)std::ceil(osd_offset * scale);
                drawTextWx(todraw + outstride * (systemColorDepth != 24), outstride,
                    x, y, panel->osdtext, scaled_width, scaled_height, scale, panel_color_depth_);
            } else
                panel->osdtext.clear();
        }
    }

    // Guard against NULL todraw (can happen if calloc failed or scale is 0)
    if (!todraw) {
        return;
    }

    // next, draw the frame (queue a PaintEv) Refresh must be used under
    // Wayland or nothing is drawn -- for a panel GTK paints. One presenting to a
    // surface of its own presents now: GTK delivers a paint only every few of
    // its frame-clock ticks while the emulator holds the main loop, and on a
    // 90 Hz laptop panel that showed 28-37 of 60 frames a second whatever the
    // filter.
#if defined(__WXQT__)
    // Qt only paints inside paint events; drawing via wxClientDC outside a
    // paint handler is silently dropped (black screen). The default PresentFrame
    // Refresh()es to queue a PaintEv that re-presents `todraw`; the GLES panel
    // overrides it to upload directly and skip the extra paint pass.
    PresentFrame();
#else
#ifndef NO_WAYLAND
    if (wxGetApp().UsingWayland() && !PresentsDirectly())
        GetWindow()->Refresh();
    else {
#endif
        DrawingPanelBase* panel = wxGetApp().frame->GetPanel()->panel;
        if (panel) {
            wxWindow* win = panel->GetWindow();
#ifdef __WXMSW__
            // Verify window handle is valid before creating DC
            // This prevents crashes if the panel is being destroyed
            HWND hwnd = win ? win->GetHWND() : nullptr;
            if (!hwnd || !::IsWindow(hwnd)) {
                return;
            }
#endif
            if (win) {
                wxClientDC dc(win);
                panel->DrawArea(dc);
            }
        }
#ifndef NO_WAYLAND
    }
#endif
#endif  // defined(__WXQT__)

    // finally, draw on-screen text using wx method, if possible
    // this method flickers too much right now
    //DrawOSD(dc);
}

void DrawingPanelBase::DrawOSD(wxWindowDC& dc)
{
    // draw OSD message, if available
    // doing this here rather than using drawText() directly into the screen
    // image gives us 2 advantages:
    //   - non-ASCII text in messages
    //   - message is always default font size, regardless of screen stretch
    // and one known disadvantage:
    //   - 3d renderers may overwrite text asynchronously
    // Until I go through the trouble of making this render to a bitmap, and
    // then using the bitmap as a texture for the 3d renderers or rendering
    // directly into the output like DrawText, this is only enabled for
    // non-3d renderers.
    GameArea* panel = wxGetApp().frame->GetPanel();
    dc.SetTextForeground(wxColour(255, 0, 0, 255));
    dc.SetTextBackground(wxColour(0, 0, 0, 0));
    dc.SetUserScale(1.0, 1.0);

    if (panel->osdstat.size())
        dc.DrawText(panel->osdstat, 10, 20);

    if (!panel->osdtext.empty()) {
        if (systemGetClock() - panel->osdtime >= OSD_TIME) {
            panel->osdtext.clear();
            wxGetApp().frame->PopStatusText();
        }
    }

    if (!OPTION(kPrefDisableStatus) && !panel->osdtext.empty()) {
        wxSize asz = dc.GetSize();
        wxString msg = panel->osdtext;
        int lw, lh;
        int mlw = asz.GetWidth() - 20;
        dc.GetTextExtent(msg, &lw, &lh);

        if (lw <= mlw)
            dc.DrawText(msg, 10, asz.GetHeight() - 16 - lh);
        else {
            // Since font is likely proportional, the only way to
            // find amt of text that will fit on a line is to search
            wxArrayInt llen; // length of each line, in chars

            for (size_t off = 0; off < msg.size();) {
// One way would be to bsearch on GetTextExtent() looking for
// best fit.
// Another would be to use GetPartialTextExtents and search
// the resulting array.
// GetPartialTextExtents may be inaccurate, but calling it
// once per line may be more efficient than calling
// GetTextExtent log2(remaining_len) times per line.
#if 1
                wxArrayInt clen;
                dc.GetPartialTextExtents(msg.substr(off), clen);
#endif
                int lenl = 0, lenh = msg.size() - off - 1, len;

                do {
                    len = (lenl + lenh) / 2;
#if 1
                    lw = clen[len];
#else
                    dc.GetTextExtent(msg.substr(off, len), &lw, NULL);
#endif

                    if (lw > mlw)
                        lenh = len - 1;
                    else if (lw < mlw)
                        lenl = len + 1;
                    else
                        break;
                } while (lenh >= lenl);

                if (lw <= mlw)
                    len++;

                off += len;
                llen.push_back(len);
            }

            int nlines = llen.size();
            int cury = asz.GetHeight() - 14 - nlines * (lh + 2);

            for (int off = 0, line = 0; line < nlines; off += llen[line], line++, cury += lh + 2)
                dc.DrawText(msg.substr(off, llen[line]), 10, cury);
        }
    }
}

void DrawingPanelBase::OnSize(wxSizeEvent& ev)
{
    ev.Skip();
}

void DrawingPanelBase::StopFilterThreads()
{
    // Stop all filter threads and free thread array
    // This must be called before InterframeCleanup() to prevent threads
    // from accessing InterframeManager after it's been cleaned up
    if (nthreads) {
        if (nthreads > 1)
            for (int i = 0; i < nthreads; i++) {
                threads[i].lock_.Lock();
                threads[i].src_ = NULL;
                threads[i].sig_.Signal();
                threads[i].lock_.Unlock();
                threads[i].Wait();
            }

        delete[] threads;
        threads = nullptr;
        nthreads = 0;
    }
}

void DrawingPanelBase::ApplyInPlaceFilterChange()
{
    // Only arm the change here; DrawArea() applies it on the next frame. Doing
    // the work now (recompute scale, free pixbuf2, reset threads) would leave
    // scale ahead of the buffer, so a repaint before the next frame would either
    // upload a new-scale texture from the old-scale buffer or read a freed one --
    // exactly the black/garbage flash we are trying to avoid. Deferring keeps the
    // last good frame on screen until DrawArea rebuilds everything atomically.
    pending_filter_change_ = true;
}

void DrawingPanelBase::ApplyPendingFilterChange()
{
    if (!pending_filter_change_)
        return;
    pending_filter_change_ = false;
    // Recompute the scale for the newly selected filter, drop the old-scale
    // filter output buffer (reallocated below at the new size), and reset the
    // filter threads (they cache scale at creation) so they rebuild at the new
    // scale. `todraw` may still point at the old buffer here but is reassigned
    // before use further down in DrawArea.
    scale = GetFilterScale();
    StopFilterThreads();
    // The filter threads are gone, so the DLSS NR processor can come or go.
    SyncDlssNr();
    // Whether the pass runs at display size, and at what factor, depends on
    // the processor, the stage and the panel's size, all settled by now.
    filter_scale_ = scale;
    SetDlssNrDisplayScale(DlssNrDisplayFactor());
    if (pixbuf2 && pixbuf2 != ActivePix() && pixbuf1 != pixbuf2)
        free(pixbuf2);
    pixbuf2 = nullptr;
    // Interframe motion-blur delta history is keyed to the old geometry.
    memset(delta, 0xff, sizeof(delta));
}

#ifdef VBAM_ENABLE_DLSS_NR
namespace {

// The frames a second the emulator means to draw, for DLSS NR's adaptive frame rate: 60 at
// the throttle, less a fixed frame skip's share (an automatic one is what the filter makes
// room for). None while sped up or unthrottled, where there is no rate to hold.
double DlssNrTargetFps() {
    if (!OPTION(kDispDlssNrAdaptiveFrameRate) || coreOptions.speedup || coreOptions.EffectiveThrottle() == 0)
        return 0.0;
    double fps = 60.0 * coreOptions.EffectiveThrottle() / 100.0;
    if (OPTION(kPrefFrameSkip) >= 0)
        fps /= systemFrameSkip + 1;
    return fps;
}

// The DLSS NR settings, as the options have them (PCSX2's GSDLSSNR::Settings
// from its DLSSNR_* options).
dlssnr::Settings DlssNrSettings() {
    dlssnr::Settings s;
    s.intensity = static_cast<float>(OPTION(kDispDlssNrIntensity).Get()) / 100.0f;
    s.profile = OPTION(kDispDlssNrProfile).Get();
    s.style_index = OPTION(kDispDlssNrStyleIndex).Get();
    s.local_tone = static_cast<float>(OPTION(kDispDlssNrLocalTone).Get());
    s.local_structure = static_cast<float>(OPTION(kDispDlssNrLocalStructure).Get());
    s.skin_structure = static_cast<float>(OPTION(kDispDlssNrSkinStructure).Get());
    s.auto_mask = static_cast<float>(OPTION(kDispDlssNrAutoMask).Get());
    s.detail_strength = static_cast<float>(OPTION(kDispDlssNrDetailStrength).Get());
    s.colour_strength = static_cast<float>(OPTION(kDispDlssNrColourStrength).Get());
    s.detail_radius = static_cast<float>(OPTION(kDispDlssNrDetailRadius).Get());
    s.frame_index = static_cast<int>(OPTION(kDispDlssNrFrameIndex).Get());
    s.control_mask = std::string(OPTION(kDispDlssNrControlMask).Get().utf8_str());
    s.history = OPTION(kDispDlssNrHistory).Get();
    s.max_height = static_cast<int>(OPTION(kDispDlssNrMaxHeight).Get());
    s.compose_scaled = OPTION(kDispDlssNrComposeScaled).Get();
    s.target_fps = DlssNrTargetFps();
    return s;
}

// Reads the DLSS NR control mask for the features thread (dlssnr::SetImageLoader).
bool LoadDlssNrImage(const std::string& path, int* width, int* height, std::vector<uint8_t>* rgb) {
    wxLogNull no_log;  // a mask that does not load is simply not used
    wxImage image;
    if (!image.LoadFile(wxString::FromUTF8(path.c_str()), wxBITMAP_TYPE_PNG) || !image.IsOk())
        return false;
    *width = image.GetWidth();
    *height = image.GetHeight();
    const unsigned char* data = image.GetData();
    rgb->assign(data, data + static_cast<size_t>(*width) * *height * 3);
    return true;
}

}  // namespace
#endif

// Run the DLSS NR pass from `src` to `dst`, both pointing at the first image
// row, with the settings the options hold. Returns false when there is no
// processor, so callers can fall through to whatever they would do without
// one. dst may alias src.
bool DrawingPanelBase::DlssNrApply(uint8_t* src, int src_stride, uint8_t* dst,
    int dst_stride, int w, int h)
{
#ifdef VBAM_ENABLE_DLSS_NR
    if (!dlssnr_)
        return false;

    dlssnr_->Apply32(src, src_stride, dst, dst_stride, w, h, systemRedShift - 3,
        systemGreenShift - 3, systemBlueShift - 3, DlssNrSettings());
    return true;
#else
    (void)src; (void)src_stride; (void)dst; (void)dst_stride; (void)w; (void)h;
    return false;
#endif
}

// Denoise the emulated frame before the display filter scales it, which is far
// cheaper than denoising the output: a 9x filter would otherwise hand the
// network 81 times the pixels.
//
// `frame` points at the buffer's leading border row, the layout the filter
// threads expect, and so does the return value. Denoising in place is not an
// option -- that buffer is the core's own -- so this stages a copy, and
// duplicates the border rows the filter reads above and below the image.
uint8_t* DrawingPanelBase::DlssNrPreFilter(uint8_t* frame, int instride, int w, int h)
{
#ifdef VBAM_ENABLE_DLSS_NR
    const size_t stride = static_cast<size_t>(instride);
    const size_t need = (static_cast<size_t>(h) + 2) * stride;
    if (dlssnr_frame_.size() < need)
        dlssnr_frame_.resize(need);

    uint8_t* const base = dlssnr_frame_.data();
    uint8_t* const img = base + stride;
    if (!DlssNrApply(frame + stride, instride, img, instride, w, h))
        return frame;

    memcpy(base, img, stride);
    memcpy(img + static_cast<size_t>(h) * stride,
        img + static_cast<size_t>(h - 1) * stride, stride);
    return base;
#else
    (void)instride; (void)w; (void)h;
    return frame;
#endif
}

bool DrawingPanelBase::DlssNrAtDisplay() const
{
#ifdef VBAM_ENABLE_DLSS_NR
    // A plugin filter has its own formats and strides; the pass then runs
    // before it, as it always has.
    return UsingDlssNr() && !rpi_ && panel_color_depth_ == 32 &&
        OPTION(kDispDlssNrStage) == dlssnr::kAtDisplay;
#else
    return false;
#endif
}

int DrawingPanelBase::DlssNrDisplayFactor()
{
    if (!DlssNrAtDisplay())
        return 1;
    wxWindow* const win = GetWindow();
    const double fw = width * filter_scale_;
    const double fh = height * filter_scale_;
    if (!win || fw <= 0 || fh <= 0 || filter_scale_ != std::floor(filter_scale_))
        return 1;
    // The client size is in logical pixels; the network should see physical
    // ones, which is what a screenshot of the window holds.
    const wxSize size = win->GetClientSize();
    const double dpr = win->GetContentScaleFactor();
    const int kx = static_cast<int>(size.GetWidth() * dpr / fw + 1e-3);
    const int ky = static_cast<int>(size.GetHeight() * dpr / fh + 1e-3);
    return std::max(1, std::min(kx, ky));
}

void DrawingPanelBase::SetDlssNrDisplayScale(int factor)
{
    dlssnr_display_k_ = factor;
    scale = filter_scale_ * factor;
}

void DrawingPanelBase::BeginDlssNrFrame()
{
    // A resize, fullscreen or a move to a screen of another density changes
    // the factor, and with it every buffer size: the same in-place rebuild a
    // filter change goes through, so the renderer never sees a frame whose
    // size disagrees with `scale`.
    if (!pending_filter_change_ && DlssNrDisplayFactor() != dlssnr_display_k_)
        pending_filter_change_ = true;
    ApplyPendingFilterChange();
    scale = filter_scale_;
}

// The display-size stage. The frame is scaled up by repeating pixels, which is
// what the renderer would do with it (a whole factor, bilinear off), so the
// network sees the picture the window shows; the renderer then draws the result
// at 1:1, or stretches the remainder of a factor that did not divide the panel.
void DrawingPanelBase::DlssNrDisplayStage(uint8_t* data, int instride, bool filtered,
    int* outstride)
{
    scale = filter_scale_ * dlssnr_display_k_;
#ifdef VBAM_ENABLE_DLSS_NR
    if (!DlssNrAtDisplay())
        return;

    const int fs = static_cast<int>(filter_scale_);
    const int k = dlssnr_display_k_;
    // The filter threads start their output `fs` rows in; the core's frame
    // starts one row in.
    const uint8_t* const src = filtered
        ? todraw + static_cast<size_t>(*outstride) * fs
        : data + instride;
    const size_t src_stride = filtered ? static_cast<size_t>(*outstride)
                                       : static_cast<size_t>(instride);
    const int fw = width * fs;
    const int fh = height * fs;
    const int dw = fw * k;
    const int dh = fh * k;

    // The layout every renderer reads: 32bpp, rows (width + 1) * scale pixels
    // apart, the image one row in.
    const size_t stride = static_cast<size_t>(std::ceil((width + 1) * 4 * scale));
    if (dlssnr_display_.size() < stride * (dh + 2))
        dlssnr_display_.resize(stride * (dh + 2));
    uint8_t* const img = dlssnr_display_.data() + stride;

    for (int y = 0; y < fh; y++) {
        const uint32_t* s = reinterpret_cast<const uint32_t*>(src + src_stride * y);
        uint8_t* const first = img + stride * static_cast<size_t>(y) * k;
        uint32_t* d = reinterpret_cast<uint32_t*>(first);
        for (int x = 0; x < fw; x++) {
            const uint32_t v = s[x];
            for (int i = 0; i < k; i++)
                *d++ = v;
        }
        for (int i = 1; i < k; i++)
            memcpy(first + stride * i, first, static_cast<size_t>(dw) * 4);
    }

    DlssNrApply(img, static_cast<int>(stride), img, static_cast<int>(stride), dw, dh);
    todraw = dlssnr_display_.data();
    *outstride = static_cast<int>(stride);
#else
    (void)data; (void)instride; (void)filtered; (void)outstride;
#endif
}

void DrawingPanelBase::SyncDlssNr()
{
#ifdef VBAM_ENABLE_DLSS_NR
    const bool want = OPTION(kDispDlssNr) && dlssnr::Available();
    if (want && !dlssnr_) {
        dlssnr::SetImageLoader(&LoadDlssNrImage);
        dlssnr_ = std::make_unique<dlssnr::Filter>();
        dlssnr_ready_logged_ = false;
        systemScreenMessage(_("DLSS NR: loading model..."));
    } else if (!want && dlssnr_) {
        dlssnr_.reset();
    }
#endif
}

void DrawingPanelBase::ReleaseDlssNr()
{
    StopFilterThreads();
#ifdef VBAM_ENABLE_DLSS_NR
    dlssnr_.reset();
#endif
}

void DrawingPanelBase::UpdateDlssNrState()
{
#ifdef VBAM_ENABLE_DLSS_NR
    if (!dlssnr_)
        return;
    if (dlssnr_->Failed()) {
        const wxString err = wxString::FromUTF8(dlssnr_->Error().c_str());
        wxLogError(_("DLSS NR filter failed: %s"), err);
        systemScreenMessage(_("DLSS NR unavailable, filter disabled"));
        // The option observer adopts this in place; the next DrawArea drops the
        // processor in SyncDlssNr(). Until then Apply32() passes frames through.
        OPTION(kDispDlssNr) = false;
        return;
    }
    if (!dlssnr_ready_logged_ && dlssnr_->Ready()) {
        dlssnr_ready_logged_ = true;
        wxLogDebug(wxT("DLSS NR model ready on %s"),
                   wxString::FromUTF8(dlssnr_->Device().c_str()));
        systemScreenMessage(_("DLSS NR ready"));
    }
    // Throughput trace: every 256 emulated frames, how many passes the network
    // finished and how long the last one took (debug builds only).
    if (dlssnr_ready_logged_ && (++dlssnr_frame_counter_ & 0xff) == 0) {
        wxLogDebug(wxT("DLSS NR: %llu passes, last %.1f ms"),
                   static_cast<unsigned long long>(dlssnr_->FramesDone()),
                   dlssnr_->LastFrameMs());
    }
#endif
}

DrawingPanelBase::~DrawingPanelBase()
{
    // Stop filter threads if not already stopped
    StopFilterThreads();

    // Now safe to free buffers - threads are stopped
    // pixbuf1 is expected to be g_pix (emulator's buffer) or a previous
    // value of pixbuf2 - either way, we don't free it here.
    // pixbuf2 may be our allocated filter output buffer, OR it may point
    // to g_pix when no filters are used. Only free if it's our buffer.
    if (pixbuf2 && pixbuf2 != ActivePix() && pixbuf1 != pixbuf2)
    {
        free(pixbuf2);
        pixbuf2 = NULL;
    }

    InterframeCleanup();
#ifdef VBAM_RPI_PROXY_SUPPORT
    // rpi_proxy_client_ points at a shared singleton another panel may also
    // hold. Only unload if this panel's load is still the current one --
    // unloading a session another panel now owns would silently kill its
    // filtering (ApplyFilter() then always fails, with nothing to reload it).
    if (using_rpi_proxy_ && rpi_proxy_client_ &&
        rpi_proxy_client_->LoadGeneration() == rpi_proxy_load_generation_) {
        rpi_proxy_client_->UnloadPlugin();
    }
    using_rpi_proxy_ = false;
    rpi_proxy_client_ = nullptr;
#endif

    disableKeyboardBackgroundInput();
}


BEGIN_EVENT_TABLE(SDLDrawingPanel, wxPanel)
EVT_PAINT(SDLDrawingPanel::PaintEv)
END_EVENT_TABLE()

SDLDrawingPanel::SDLDrawingPanel(wxWindow* parent, int _width, int _height)
    : DrawingPanel(parent, _width, _height)
{
    memset(delta, 0xff, sizeof(delta));

    // wxImage is 24-bit RGB, so 24-bit is preferred.  Filters require
    // 16 or 32, though
    if (OPTION(kDispFilter) == config::Filter::kNone &&
        OPTION(kDispIFB) == config::Interframe::kNone) {
        // changing from 32 to 24 does not require regenerating color tables
        systemColorDepth = (OPTION(kBitDepth) + 1) << 3;
    }

    DrawingPanelInit();
}

SDLDrawingPanel::~SDLDrawingPanel()
{
    if (did_init)
    {
        // Tear down in reverse order of creation: texture and renderer (which
        // own the swapchain / CAMetalLayer attached to the borrowed host view)
        // before the window. Destroying the window first orphans the renderer
        // and can leave its layer behind on the host view as stale content.
        if (texture != NULL)
             SDL_DestroyTexture(texture);

        if (renderer != NULL)
             SDL_DestroyRenderer(renderer);

        if (sdlwindow != NULL)
             SDL_DestroyWindow(sdlwindow);
#if defined(__WXMAC__)
        // SDL leaves its SDL3_cocoametalview attached to the borrowed (persistent
        // GameArea) host view on teardown; detach it so its CAMetalLayer's last
        // frame doesn't show through as stale bars after a sub-renderer switch.
        VbamRemoveSdlMetalViews();
#endif

        SDL_QuitSubSystem(SDL_INIT_VIDEO);

#if defined(__ANDROID__)
        // Clear the external native window binding and tear down the overlay
        // SurfaceView we created for it.
        extern void VbamDestroyAndroidVideoSurface();
        SDL_SetPointerProperty(SDL_GetGlobalProperties(), "vbam.android.native_window", nullptr);
        VbamDestroyAndroidVideoSurface();
#endif

#if defined(HAVE_WAYLAND_SUPPORT)
        // Tear down the Wayland subsurface SDL was presenting into, now that SDL
        // has released it (destroy child objects before their globals).
        if (sdl_wl_subsurface_) {
            wl_subsurface_destroy(static_cast<wl_subsurface*>(sdl_wl_subsurface_));
            sdl_wl_subsurface_ = nullptr;
        }
        if (sdl_wl_child_surface_) {
            wl_surface_destroy(static_cast<wl_surface*>(sdl_wl_child_surface_));
            sdl_wl_child_surface_ = nullptr;
        }
        if (sdl_wl_subcompositor_) {
            wl_subcompositor_destroy(static_cast<wl_subcompositor*>(sdl_wl_subcompositor_));
            sdl_wl_subcompositor_ = nullptr;
        }
        if (sdl_wl_compositor_) {
            wl_compositor_destroy(static_cast<wl_compositor*>(sdl_wl_compositor_));
            sdl_wl_compositor_ = nullptr;
        }
        // Destroy the private bind queue last: the globals/subsurface above were
        // assigned to it.
        if (sdl_wl_queue_) {
            wl_event_queue_destroy(static_cast<wl_event_queue*>(sdl_wl_queue_));
            sdl_wl_queue_ = nullptr;
        }
#endif

        did_init = false;
    }
}

void SDLDrawingPanel::EraseBackground(wxEraseEvent& ev)
{
    (void)ev; // unused params
    // do nothing, do not allow propagation
}

void SDLDrawingPanel::PaintEv(wxPaintEvent& ev)
{
    if (!did_init) {
        DrawingPanelInit();
    }

    (void)ev; // unused params

    if (!todraw) {
        // No frame yet. Clear the placeholder through SDL, never with a wx DC:
        // on macOS the GL backends make this view an NSOpenGLView and any wx DC
        // drawing on it spins an endless repaint loop (see DrawingPanelInit), which
        // would also starve emulation so todraw never arrives. SDL_RenderClear is
        // the right way to blank an SDL surface on every platform anyway.
        if (renderer) {
#if defined(__WXRETRO68__)
            sdlmac::Sync(GetWindow(), sdlwindow, &sdl_mac_area_);
#endif
            SDL_SetRenderDrawColor(renderer, 0x00, 0x00, 0x00, 0xFF);
            SDL_RenderClear(renderer);
            SDL_RenderPresent(renderer);
#if defined(__WXRETRO68__)
            sdlmac::AfterPresent();
#endif
        }
        return;
    }

    DrawArea();
}

#ifdef ENABLE_SDL3
// Pick a 10-bit packed (2101010) texture format the SDL renderer advertises, or
// SDL_PIXELFORMAT_UNKNOWN when it offers none. Used for X11 "deep color" SDR:
// only backends that can render to a 10-bit target qualify.
static SDL_PixelFormat SdlPickDeepColorFormat(SDL_Renderer* r) {
    auto is_2101010 = [](SDL_PixelFormat f) {
        return f == SDL_PIXELFORMAT_XRGB2101010 || f == SDL_PIXELFORMAT_ARGB2101010 ||
               f == SDL_PIXELFORMAT_XBGR2101010 || f == SDL_PIXELFORMAT_ABGR2101010;
    };
    SDL_PropertiesID rp = SDL_GetRendererProperties(r);
    const SDL_PixelFormat* fmts = (const SDL_PixelFormat*)SDL_GetPointerProperty(
        rp, SDL_PROP_RENDERER_TEXTURE_FORMATS_POINTER, NULL);
    for (; fmts && *fmts != SDL_PIXELFORMAT_UNKNOWN; ++fmts)
        if (is_2101010(*fmts))
            return *fmts;
    return SDL_PIXELFORMAT_UNKNOWN;
}

// Pack a color-corrected RGBA8 image (memory order R,G,B,X) into a 2101010
// texture. The 8-bit source is expanded to 10 bits, so the win is a 10-bit
// output surface and 10-bit scaling/blending (less banding), not extra source
// precision -- the same trade-off the OpenGL deep-color path makes.
static void SdlPackDeepColor(const uint8_t* src, int src_stride, int w, int h,
                             SDL_PixelFormat fmt, uint32_t* dst, int dst_stride_px) {
    const bool bgr = (fmt == SDL_PIXELFORMAT_ABGR2101010 ||
                      fmt == SDL_PIXELFORMAT_XBGR2101010);
    for (int y = 0; y < h; ++y) {
        const uint8_t* sp = src + (size_t)y * src_stride;
        uint32_t* dp = dst + (size_t)y * dst_stride_px;
        for (int x = 0; x < w; ++x, sp += 4) {
            uint32_t r = sp[0], g = sp[1], b = sp[2];
            r = (r << 2) | (r >> 6);
            g = (g << 2) | (g >> 6);
            b = (b << 2) | (b >> 6);
            // ARGB2101010 layout: A[31:30] R[29:20] G[19:10] B[9:0]; the BGR
            // variants swap red and blue. Alpha is opaque (3).
            const uint32_t hi = bgr ? b : r;
            const uint32_t lo = bgr ? r : b;
            dp[x] = (3u << 30) | (hi << 20) | (g << 10) | lo;
        }
    }
}
#endif

#if defined(__WXGTK__) && !defined(NO_WAYLAND) && defined(ENABLE_SDL3)
namespace {
// SDL cannot present into GTK's own wl_surface on Wayland (GTK drives it), so we
// hand SDL a dedicated child wl_subsurface instead -- the same approach
// VKDrawingPanel uses for its swapchain. Bound per panel.
struct VbamSdlWlGlobals {
    struct wl_compositor*    comp    = nullptr;
    struct wl_subcompositor* subcomp = nullptr;
};
void vbam_sdl_wl_global(void* data, struct wl_registry* reg, uint32_t name,
                        const char* iface, uint32_t /*version*/) {
    auto* g = static_cast<VbamSdlWlGlobals*>(data);
    if (std::strcmp(iface, "wl_compositor") == 0)
        g->comp = static_cast<struct wl_compositor*>(
            wl_registry_bind(reg, name, &wl_compositor_interface, 1));
    else if (std::strcmp(iface, "wl_subcompositor") == 0)
        g->subcomp = static_cast<struct wl_subcompositor*>(
            wl_registry_bind(reg, name, &wl_subcompositor_interface, 1));
}
void vbam_sdl_wl_global_remove(void*, struct wl_registry*, uint32_t) {}
const struct wl_registry_listener kVbamSdlWlRegistryListener = {
    vbam_sdl_wl_global, vbam_sdl_wl_global_remove
};
}  // namespace
#endif

void SDLDrawingPanel::DrawingPanelInit()
{
    wxString renderer_name = OPTION(kSDLRenderer);

    // Two SDL backends don't work into our borrowed Wayland subsurface: "gpu"
    // presents a black frame (its SDL_GPU swapchain is gated on the window being
    // "shown", which never happens for our custom roleless surface), and
    // "opengles2" fails to create (eglMakeCurrent -> EGL_BAD_SURFACE on the EGL
    // surface SDL makes for our wl_egl_window). The dialog no longer offers
    // either on Wayland, but a saved config may still select one -- substitute
    // the working equivalent (vulkan for gpu, desktop opengl for opengles2) so we
    // never come up black or fail.
    if (IsWayland()) {
        if (renderer_name == wxString("gpu"))
            renderer_name = wxString("vulkan");
        else if (renderer_name == wxString("opengles2"))
            renderer_name = wxString("opengl");
    }

#if defined(__WXMAC__)
    // macOS has no native OpenGL ES, so SDL's "opengles2" renderer fails to
    // create; desktop "opengl" is the working equivalent (and the dialog no
    // longer offers opengles2 here). Substitute it so a saved choice still runs
    // instead of erroring on every launch.
    if (renderer_name == wxString("opengles2"))
        renderer_name = wxString("opengl");

    // The view we hand SDL as its render target: the GL backends need this
    // panel's own (frontmost) view -- SDL turns it into an NSOpenGLView and GL
    // into GameArea would sit under this view -- while metal/gpu/software use the
    // shared GameArea view. SDL then makes whichever we pass the window's
    // contentView; VbamSdlCaptureViewState/ReattachViewState undo that below.
    sdl_cocoa_view_ = (renderer_name == wxString("opengl"))
                          ? GetHandle()
                          : wxGetApp().frame->GetPanel()->GetHandle();
#endif

#ifdef ENABLE_SDL3
    SDL_PropertiesID props = SDL_CreateProperties();
#endif
#ifdef __WXGTK__
    GtkWidget *widget = wxGetApp().frame->GetPanel()->GetHandle();
    gtk_widget_realize(widget);
    XID xid = 0;
#ifndef NO_WAYLAND
#ifdef ENABLE_SDL3
    struct wl_surface *wayland_surface = NULL;
    struct wl_display *wayland_display = NULL;

    if (GDK_IS_WAYLAND_WINDOW(gtk_widget_get_window(widget))) {
        wayland_display = gdk_wayland_display_get_wl_display(gtk_widget_get_display(widget));
        struct wl_surface* gtk_surface =
            gdk_wayland_window_get_wl_surface(gtk_widget_get_window(widget));

        // SDL cannot present into GTK's own surface; create a dedicated child
        // subsurface and hand SDL that instead (mirrors VKDrawingPanel).
        //
        // Bind our globals on a PRIVATE event queue. wl_display_roundtrip()
        // dispatches the display's *default* queue -- the one GTK/GDK owns and
        // pumps from its own main loop. Driving it from here reenters GDK's
        // dispatch and corrupts libwayland's reader bookkeeping, which surfaces
        // as GDK's "Error 22 (Invalid argument) dispatching to Wayland display".
        // A dedicated queue keeps this one-shot registry roundtrip off GDK's
        // queue; objects bound from the registry inherit the queue, so it is
        // kept alive for the panel's lifetime (torn down in the destructor).
        VbamSdlWlGlobals g;
        struct wl_event_queue* wlq = wl_display_create_queue(wayland_display);
        struct wl_registry* reg = wl_display_get_registry(wayland_display);
        wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(reg), wlq);
        wl_registry_add_listener(reg, &kVbamSdlWlRegistryListener, &g);
        wl_display_roundtrip_queue(wayland_display, wlq);
        wl_registry_destroy(reg);
        sdl_wl_queue_ = wlq;
        if (g.comp && g.subcomp && gtk_surface) {
            struct wl_surface* child = wl_compositor_create_surface(g.comp);
            struct wl_subsurface* sub =
                wl_subcompositor_get_subsurface(g.subcomp, child, gtk_surface);
            // Desync so SDL's presents take effect without a parent commit; drop
            // the input region so GTK keeps handling pointer/keyboard.
            wl_subsurface_set_desync(sub);
            struct wl_region* empty = wl_compositor_create_region(g.comp);
            wl_surface_set_input_region(child, empty);
            wl_region_destroy(empty);
            // Position over the panel (toplevel-relative, like the Vulkan path).
            GtkWidget* toplevel = gtk_widget_get_toplevel(widget);
            int sx = 0, sy = 0;
            gtk_widget_translate_coordinates(widget, toplevel, 0, 0, &sx, &sy);
            wl_subsurface_set_position(sub, sx, sy);
            wl_surface_commit(child);

            sdl_wl_compositor_    = g.comp;
            sdl_wl_subcompositor_ = g.subcomp;
            sdl_wl_child_surface_ = child;
            sdl_wl_subsurface_    = sub;
            wayland_surface       = child;

            // A subsurface has no intrinsic size (unlike an X11 window), so tell
            // SDL how big to make its swapchain.
            int cw = 0, ch = 0;
            GetClientSize(&cw, &ch);
            if (cw < 1) cw = static_cast<int>(std::ceil(width * scale));
            if (ch < 1) ch = static_cast<int>(std::ceil(height * scale));
            SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, cw);
            SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, ch);
        } else {
            // Couldn't bind a (sub)compositor; fall back to GTK's surface (likely
            // still blank, but no worse than before).
            if (g.comp)    wl_compositor_destroy(g.comp);
            if (g.subcomp) wl_subcompositor_destroy(g.subcomp);
            wayland_surface = gtk_surface;
        }

        // Import GDK's wl_display so SDL shares our connection -- our subsurface
        // is a proxy on that display, and SDL must put it on a queue from the
        // same display or wl_proxy_set_queue aborts. This is the *global video*
        // import property ("SDL.video.wayland.wl_display"), read before video
        // init; the non-create SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER is only a
        // per-window getter, so SDL was opening its own connection instead.
        if (SDL_SetPointerProperty(SDL_GetGlobalProperties(), SDL_PROP_GLOBAL_VIDEO_WAYLAND_WL_DISPLAY_POINTER, wayland_display) == false) {
            wxLogError(_("Failed to set wayland display"));
            init_failed_ = true;
            return;
        }
    } else {
#endif
#endif
        xid = GDK_WINDOW_XID(gtk_widget_get_window(widget));
#ifndef NO_WAYLAND
#ifdef ENABLE_SDL3
    }
#endif

#ifdef ENABLE_SDL3
    if (GDK_IS_WAYLAND_WINDOW(gtk_widget_get_window(widget))) {
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "wayland");
    } else {
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "x11");
    }
#else
    SDL_SetHint(SDL_HINT_VIDEODRIVER, "x11");
#endif
#endif
#endif

    DrawingPanel::DrawingPanelInit();

#if defined(__ANDROID__)
    // SDL's Android video driver has no host SDLActivity here, so create a
    // dedicated SurfaceView over this panel and hand its native window to our
    // patched SDL via SDL_SetAndroidExternalWindow() before video init.
    {
        // Populate SDL's SDLActivity JNI cache (class + method IDs + mutexes)
        // that SDLActivity's lifecycle would normally set up, so SDL's Android
        // init doesn't abort on a NULL jclass under our QtActivity.
        extern void VbamSetupSdlActivityJni();
        VbamSetupSdlActivityJni();

        extern void* VbamCreateAndroidVideoSurface(void*);
        void* anw = VbamCreateAndroidVideoSurface(GetHandle());
        __android_log_print(ANDROID_LOG_INFO, "VBAM", "AndroidVideoSurface anw=%p", anw);
        if (!anw) {
            wxLogError(_("Failed to create Android video surface"));
            init_failed_ = true;
            return;
        }
        // Hand the native window to our patched SDL via a global property; SDL's
        // Android VideoInit picks it up (see SDL_androidvideo.c).
        SDL_SetPointerProperty(SDL_GetGlobalProperties(), "vbam.android.native_window", anw);
    }
#endif

#if defined(__WXRETRO68__)
    // wx runs the Toolbox event loop; SDL must not take its events.
    sdlmac::PrepareVideo();
    sdl_mac_area_ = sdlmac::AreaOf(GetWindow());
#endif

#ifdef ENABLE_SDL3
    if (SDL_InitSubSystem(SDL_INIT_VIDEO) == false) {
#else
    if (SDL_InitSubSystem(SDL_INIT_VIDEO) < 0) {
#endif
#if defined(__ANDROID__)
        __android_log_print(ANDROID_LOG_ERROR, "VBAM", "SDL_InitSubSystem(VIDEO) failed: %s",
                            SDL_GetError());
#endif
        wxLogError(_("Failed to initialize SDL video subsystem"));
        init_failed_ = true;
        return;
    }

#ifdef ENABLE_SDL3
    if (SDL_WasInit(SDL_INIT_VIDEO) == false) {
        if (SDL_Init(SDL_INIT_VIDEO) == false) {
#else
    if (SDL_WasInit(SDL_INIT_VIDEO) == 0) {
        if (SDL_Init(SDL_INIT_VIDEO) < 0) {
#endif
            wxLogError(_("Failed to initialize SDL video"));
            init_failed_ = true;
            return;
        }
    }

#ifdef ENABLE_SDL3
#ifdef __WXGTK__
#ifndef NO_WAYLAND
    if (GDK_IS_WAYLAND_WINDOW(gtk_widget_get_window(widget))) {
        // Wrap our existing wl_surface. This is the *create* property
        // ("...create.wayland.wl_surface"); the non-create
        // SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER is only a getter, so passing it
        // here was ignored and SDL spawned its own toplevel window instead.
        if (SDL_SetPointerProperty(props, SDL_PROP_WINDOW_CREATE_WAYLAND_WL_SURFACE_POINTER, wayland_surface) == false) {
            wxLogError(_("Failed to set wayland surface"));
            init_failed_ = true;
            return;
        }
        // The surface we pass is a wl_subsurface we gave its role; tell SDL not
        // to attach its own XDG toplevel (which is what created the separate
        // window).
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_WAYLAND_SURFACE_ROLE_CUSTOM_BOOLEAN, true);

        // Create the wl_egl_window only for the GL-based SDL renderers
        // (opengl/opengles2), which need it to present into our custom surface.
        // Vulkan and software don't use EGL, and forcing an unused GL buffer
        // source onto our wl_surface is just cruft (and a second "role"-like
        // attachment on a surface that already drives a Vulkan swapchain). The
        // "default" backend picks opengl on Wayland, so it needs the EGL window
        // too -- except when HDR makes us force the vulkan backend instead.
        const bool wl_force_vulkan = (renderer_name == wxString("default")) &&
                                     hdr::HdrForWindow() && OPTION(kDispHDR);
        const bool wl_gl_renderer =
            renderer_name == wxString("opengl") ||
            renderer_name == wxString("opengles2") ||
            (renderer_name == wxString("default") && !wl_force_vulkan);
        if (wl_gl_renderer)
            SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_WAYLAND_CREATE_EGL_WINDOW_BOOLEAN, true);
    } else {
#endif
        if (SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X11_WINDOW_NUMBER, xid) == false)
#elif defined(__WXMAC__)
        // sdl_cocoa_view_ (computed above): GL backends target this panel's own
        // frontmost view (an NSOpenGLView backing its own layer -- GameArea would
        // put GL under this view and show black); metal/gpu/software target the
        // shared GameArea view where SDL adds a CAMetalLayer subview.
        if (SDL_SetPointerProperty(props, SDL_PROP_WINDOW_CREATE_COCOA_VIEW_POINTER,
                sdl_cocoa_view_) == false)
#elif defined(__WXMSW__)
        if (SDL_SetPointerProperty(props, SDL_PROP_WINDOW_CREATE_WIN32_HWND_POINTER, GetHandle()) == false)
#elif defined(__WXRETRO68__)
        // The frame's Mac window, drawn into at this panel's client area.
        if (sdlmac::SetCreateProps(GetWindow(), sdl_mac_area_, props) == false)
#elif defined(__ANDROID__)
        // The external native window is bound globally via
        // SDL_SetAndroidExternalWindow(); no per-window handle property needed.
        if (false)
#else
        if (SDL_SetPointerProperty(props, "sdl2-compat.external_window",
                                   const_cast<void*>(static_cast<const void*>(GetWindow()->GetHandle()))) == false)
#endif
        {
            wxLogError(_("Failed to set parent window"));
            init_failed_ = true;
            return;
        }

#ifdef __WXGTK__
#ifndef NO_WAYLAND
    }
#endif
#endif

#if !defined(__WXRETRO68__)
    // (The Retro68 SDL has no OpenGL and would refuse to make the window.)
    if (SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_OPENGL_BOOLEAN, true) == false) {
        wxLogError(_("Failed to set OpenGL properties"));
    }
#endif

    // This is necessary for joysticks to work at all with SDL video.
    // We control this ourselves so it does not affect the GUI option.
#ifdef ENABLE_SDL3
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
#endif

#if defined(__WXMAC__)
    // SDL is about to make sdl_cocoa_view_ the window's contentView, detaching
    // the wx tree (status bar included). Capture the pre-takeover state so we can
    // undo it after SDL is set up (see the reattach at the end of init).
    VbamSdlCaptureViewState(sdl_cocoa_view_, &sdl_saved_window_,
                            &sdl_saved_content_view_, &sdl_saved_superview_);
#endif

    sdlwindow = SDL_CreateWindowWithProperties(props);
    SDL_DestroyProperties(props);

    if (sdlwindow == NULL) {
        wxLogError(_("Failed to create SDL window"));
        init_failed_ = true;
        return;
    }

#if defined(__WXMAC__)
    // The GL backends make our own view an NSOpenGLView (see the COCOA_VIEW pick
    // above). wx's MacDoRedraw erases a window's background through a wxWindowDC
    // unless its style is wxBG_STYLE_PAINT, and any wx DC drawing on an
    // NSOpenGLView triggers an endless repaint loop (EnsureIsValid ->
    // wxOSXLockFocus -> setNeedsDisplay:YES), pinning the main thread (spinning
    // cursor). GameArea sets this style on us, but only after construction --
    // i.e. after this init runs from our ctor -- so set it now, before SDL turns
    // the view into a GL surface. SDL clears the whole view itself, so suppressing
    // the wx erase loses nothing.
    GetWindow()->SetBackgroundStyle(wxBG_STYLE_PAINT);
#endif

    // The SDL_GPU-backed "gpu" renderer only acquires its swapchain for a window
    // SDL considers "shown". A window wrapping an already-visible host view
    // (Cocoa NSView / X11 / Win32 HWND) starts hidden in SDL's bookkeeping, so
    // the gpu renderer would present a black frame. Show it so the swapchain is
    // claimed. (Other backends present fine regardless; this is a no-op for an
    // already-mapped host surface.)
    if (renderer_name == wxString("gpu"))
        SDL_ShowWindow(sdlwindow);

    // When HDR is available and on, ask SDL for a linear scRGB output so it can
    // present HDR; we then upload a float (scRGB fp16) texture. Otherwise create
    // an ordinary SDR renderer.
    const bool sdl_want_hdr = hdr::HdrForWindow() && OPTION(kDispHDR);
    // On native Wayland, SDL's own HDR path does not work for our borrowed
    // child subsurface: SDL never sees the output's HDR headroom (it reports
    // SDR), so SDL_PROP_RENDERER_HDR_ENABLED stays false. Instead we drive HDR
    // through the compositor exactly like the OpenGL/Simple panels: present a
    // 10-bit PQ-encoded texture and tag the child surface BT.2020 PQ via
    // wp_color_manager_v1. So on Wayland the SDL HDR path wants a 10-bit
    // (2101010) surface, not SDL's scRGB-float one.
    const bool sdl_wl_hdr = sdl_want_hdr && IsWayland() && WaylandHdrPqSupported();
    // 10-bit "deep color" SDR (X11) wants a 2101010 texture; mutually exclusive
    // with HDR (which wants RGBA64_FLOAT). Decided here, before renderer
    // creation, because the high-bit-depth lanes need a particular SDL backend.
    const bool sdl_want_deep = !sdl_want_hdr && OPTION(kDispDeepColor) &&
                               hdr::DeepColor10Available() && panel_color_depth_ == 32;
    const bool sdl_default_backend = (OPTION(kSDLRenderer) == wxString("default"));

    // The SDL backend that can present our high-bit-depth surfaces. On macOS that
    // is "metal": it advertises RGBA64_FLOAT and drives EDR HDR (and is SDL's own
    // default). SDL's "vulkan" backend there is MoltenVK, which fails to even load
    // the Vulkan Portability library, so forcing it breaks HDR entirely.
    // Everywhere else "metal" does not exist and "vulkan" is the backend that
    // advertises both RGBA64_FLOAT (HDR) and 2101010 (deep color); SDL's usual
    // default pick ("opengl") exposes 8-bit formats only.
#if defined(__WXMAC__)
    const char* const kSdlHiDepthBackend = "metal";
#else
    const char* const kSdlHiDepthBackend = "vulkan";
#endif

    // When the user hasn't pinned a backend but we need a high-bit-depth surface,
    // ask for the high-bit-depth backend explicitly -- SDL's default pick would
    // otherwise be 8-bit-only and the panel would get bounced to another renderer.
    const char* sdl_hidepth_backend =
        (sdl_default_backend && (sdl_want_hdr || sdl_want_deep)) ? kSdlHiDepthBackend : nullptr;

    // Same problem for an *explicit* backend pick that isn't the high-bit-depth
    // one: "opengl"/"opengles2"/"software" expose 8-bit formats only and the "gpu"
    // backend can't create a suitable swapchain here, so such a pick would
    // silently drop to 8-bit and make GameArea abandon the SDL render method.
    // Substitute the high-bit-depth backend so SDL actually delivers 10-bit/HDR.
    // (Wayland HDR drives its own backend via sdl_wl_hdr and is handled
    // separately, so skip it there.)
    if (!IsWayland() && !sdl_default_backend && (sdl_want_hdr || sdl_want_deep) &&
        renderer_name != wxString(kSdlHiDepthBackend)) {
        renderer_name = wxString(kSdlHiDepthBackend);
    }

    if (sdl_want_hdr && !sdl_wl_hdr) {
        SDL_PropertiesID rprops = SDL_CreateProperties();
        SDL_SetPointerProperty(rprops, SDL_PROP_RENDERER_CREATE_WINDOW_POINTER, sdlwindow);
        if (!sdl_default_backend)
            SDL_SetStringProperty(rprops, SDL_PROP_RENDERER_CREATE_NAME_STRING,
                                  renderer_name.mb_str());
        else if (sdl_hidepth_backend)
            SDL_SetStringProperty(rprops, SDL_PROP_RENDERER_CREATE_NAME_STRING,
                                  sdl_hidepth_backend);
        SDL_SetNumberProperty(rprops, SDL_PROP_RENDERER_CREATE_OUTPUT_COLORSPACE_NUMBER,
                              SDL_COLORSPACE_SRGB_LINEAR);
        renderer = SDL_CreateRendererWithProperties(rprops);
        SDL_DestroyProperties(rprops);
    }
    // Wayland compositor-driven PQ HDR uses the 10-bit-capable backend (same as
    // deep color) with SDL's default (sRGB) output colorspace: we hand SDL
    // already-PQ-encoded 10-bit pixels and let the compositor interpret the
    // surface as BT.2020 PQ, so SDL must not colour-convert them.
    if (sdl_wl_hdr && renderer == NULL && !sdl_default_backend) {
        renderer = SDL_CreateRenderer(sdlwindow, renderer_name.mb_str());
    }

    // Deep color on the default backend: ask for the 10-bit-capable backend
    // before falling back to SDL's plain default.
    if (renderer == NULL && sdl_default_backend && sdl_hidepth_backend) {
        renderer = SDL_CreateRenderer(sdlwindow, sdl_hidepth_backend);
    }

    if (renderer == NULL && sdl_default_backend) {
        renderer = SDL_CreateRenderer(sdlwindow, NULL);
    } else if (renderer == NULL) {
        renderer = SDL_CreateRenderer(sdlwindow, renderer_name.mb_str());

        if (renderer == NULL) {
            wxLogError(_("Renderer creating failed, using default renderer"));
            wxLogDebug(_("SDL Error: %s"), SDL_GetError());

            renderer = SDL_CreateRenderer(sdlwindow, NULL);
        }
    }

    if (renderer == NULL) {
        wxLogError(_("Failed to create SDL renderer"));
        init_failed_ = true;
        return;
    }

    // Did we actually get an HDR-enabled renderer?
    if (sdl_want_hdr && !sdl_wl_hdr) {
        // scRGB HDR (macOS EDR, etc.): SDL drives HDR itself.
        SDL_PropertiesID rp = SDL_GetRendererProperties(renderer);
        sdl_hdr_ = SDL_GetBooleanProperty(rp, SDL_PROP_RENDERER_HDR_ENABLED_BOOLEAN, false);
        // SDL auto-multiplies this SDR white point into the color scale; the HDR
        // encoder cancels it (see HdrScRgbWhiteNits) so content lands at true nits.
        sdl_sdr_white_point_ =
            SDL_GetFloatProperty(rp, SDL_PROP_RENDERER_SDR_WHITE_POINT_FLOAT, 1.0f);
    } else if (sdl_wl_hdr) {
        // Wayland: drive HDR via the compositor. We need a 2101010 texture
        // whose memory order matches EncodePQ10's A2B10G10R10 output -- that is
        // an *BGR* 2101010 SDL format -- and the compositor must accept the
        // BT.2020 PQ tag on our child surface. Only then is HDR really live.
        //
        // Restrict this to the "vulkan" backend. SDL's "gpu" renderer advertises
        // the 2101010 format and accepts everything without error, but presents
        // a black frame into our custom-role subsurface (its swapchain/present
        // path doesn't drive a borrowed wl_surface the way the vulkan renderer
        // does). Other backends (opengl, software) don't offer a 2101010 format
        // at all. So vulkan is the only SDL backend that actually presents HDR
        // here; on anything else we leave sdl_hdr_ false and EvaluateHdrRenderer
        // falls back to the (working) native Vulkan renderer rather than showing
        // a black HDR screen. "gpu" stays fully usable for SDR.
        const bool vulkan_backend =
            wxString(SDL_GetRendererName(renderer)) == wxString("vulkan");
        sdl_deep_color_fmt_ = SdlPickDeepColorFormat(renderer);
        const bool bgr10 = (sdl_deep_color_fmt_ == SDL_PIXELFORMAT_ABGR2101010 ||
                            sdl_deep_color_fmt_ == SDL_PIXELFORMAT_XBGR2101010);
        if (vulkan_backend && bgr10 && sdl_wl_child_surface_ &&
            WaylandSetWlSurfaceHdrPq(
                static_cast<wl_surface*>(sdl_wl_child_surface_),
                static_cast<float>(OPTION(kDispHDRReferenceWhite)),
                static_cast<float>(OPTION(kDispHDRPeakBrightness)))) {
            sdl_wl_hdr_tagged_ = true;
            sdl_hdr_ = true;
        }
    }

    // 10-bit "deep color" SDR (X11): when the option is on, a 10-bit screen was
    // probed and the source is 32-bit, present into a 2101010 texture if the
    // chosen SDL backend offers one, so scaling/blending and the output surface
    // stay 10-bit (less banding). Still SDR -- no tone mapping. Mutually
    // exclusive with HDR; if the backend has no 10-bit format it stays off and
    // the panel falls back to the ordinary 8-bit path (the GameArea then records
    // the failure and tries another renderer).
    sdl_deep_color_ = false;
    if (!sdl_hdr_ && sdl_want_deep) {
        sdl_deep_color_fmt_ = SdlPickDeepColorFormat(renderer);
        sdl_deep_color_ = (sdl_deep_color_fmt_ != SDL_PIXELFORMAT_UNKNOWN);
    }

    // Set vsync
    if (SDL_SetRenderVSync(renderer, OPTION(kPrefVsync) ? 1 : 0) == false) {
        wxLogError(_("Failed to set vsync for SDL renderer"));
    }

    renderername = wxString(SDL_GetRendererName(renderer));
    wxLogDebug(_("SDL renderer: %s"), (const char*)renderername.mb_str());
#else
#ifdef __WXGTK__
    sdlwindow = SDL_CreateWindowFrom((void *)xid);
#elif defined(__WXMAC__)
    sdlwindow = SDL_CreateWindowFrom(wxGetApp().frame->GetPanel()->GetHandle());
#else
    sdlwindow = SDL_CreateWindowFrom(GetWindow()->GetHandle());
#endif

    if (sdlwindow == NULL) {
        wxLogError(_("Failed to create SDL window"));
        init_failed_ = true;
        return;
    }

    int vsync_flag = OPTION(kPrefVsync) ? SDL_RENDERER_PRESENTVSYNC : 0;

    if (OPTION(kSDLRenderer) == wxString("default")) {
        renderer = SDL_CreateRenderer(sdlwindow, -1, vsync_flag);
        wxLogDebug(_("SDL renderer: default"));
    } else {
        for (int i = 0; i < SDL_GetNumRenderDrivers(); i++) {
            wxString renderer_name = OPTION(kSDLRenderer);
            SDL_RendererInfo render_info;

            SDL_GetRenderDriverInfo(i, &render_info);

            if (!strcmp(renderer_name.mb_str(), render_info.name)) {
                if (!strcmp(render_info.name, "software")) {
                    renderer = SDL_CreateRenderer(sdlwindow, i, SDL_RENDERER_SOFTWARE | vsync_flag);
                } else {
                    renderer = SDL_CreateRenderer(sdlwindow, i, SDL_RENDERER_ACCELERATED | vsync_flag);
                }

                wxLogDebug(_("SDL renderer: %s"), render_info.name);
            }
        }

        if (renderer == NULL) {
            wxLogError(_("Renderer creating failed, using default renderer"));
            renderer = SDL_CreateRenderer(sdlwindow, -1, vsync_flag);
        }
    }

    if (renderer == NULL) {
        wxLogError(_("Failed to create SDL renderer"));
        init_failed_ = true;
        return;
    }

    renderername = OPTION(kSDLRenderer);
#endif

    // Decide the active HDR encoding now that the renderer exists.
    UpdateHdrState();

#ifdef ENABLE_SDL3
    if (sdl_hdr_ && !sdl_wl_hdr_tagged_) {
        // HDR: a linear scRGB float texture; we upload scRGB fp16 each frame.
        SDL_PropertiesID tp = SDL_CreateProperties();
        SDL_SetNumberProperty(tp, SDL_PROP_TEXTURE_CREATE_COLORSPACE_NUMBER,
                              SDL_COLORSPACE_SRGB_LINEAR);
        SDL_SetNumberProperty(tp, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER,
                              SDL_PIXELFORMAT_RGBA64_FLOAT);
        SDL_SetNumberProperty(tp, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER,
                              SDL_TEXTUREACCESS_STREAMING);
        SDL_SetNumberProperty(tp, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER,
                              (int)std::ceil(width * scale));
        SDL_SetNumberProperty(tp, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER,
                              (int)std::ceil(height * scale));
        texture = SDL_CreateTextureWithProperties(renderer, tp);
        SDL_DestroyProperties(tp);
    } else if (sdl_deep_color_ || sdl_wl_hdr_tagged_) {
        // 10-bit 2101010 texture, used two ways:
        //  * deep color (X11 SDR): pack the corrected RGBA8 frame, 10-bit output.
        //  * Wayland HDR: upload PQ10-encoded pixels; the child surface is tagged
        //    BT.2020 PQ so the compositor presents them as HDR.
        // Either way SDL must NOT transfer/gamut-convert: a 2101010 texture
        // otherwise defaults to HDR10 (BT.2020 PQ) and SDL would convert our
        // already-final data to the sRGB output (over-saturated, red cast). Tag
        // it sRGB so the bits are presented as-is.
        SDL_PropertiesID tp = SDL_CreateProperties();
        SDL_SetNumberProperty(tp, SDL_PROP_TEXTURE_CREATE_COLORSPACE_NUMBER,
                              SDL_COLORSPACE_SRGB);
        SDL_SetNumberProperty(tp, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER,
                              sdl_deep_color_fmt_);
        SDL_SetNumberProperty(tp, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER,
                              SDL_TEXTUREACCESS_STREAMING);
        SDL_SetNumberProperty(tp, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER,
                              (int)std::ceil(width * scale));
        SDL_SetNumberProperty(tp, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER,
                              (int)std::ceil(height * scale));
        texture = SDL_CreateTextureWithProperties(renderer, tp);
        SDL_DestroyProperties(tp);
    } else
#endif
    if (out_8) {
#ifdef ENABLE_SDL3
        if (renderername == wxString("direct3d")) {
            texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB332, SDL_TEXTUREACCESS_STREAMING, (width * scale), (height * scale));
        } else {
            texture = SDL_CreateTexture(renderer, SDL_GetPixelFormatForMasks(8, 0xE0, 0x1C, 0x03, 0x00),
SDL_TEXTUREACCESS_STREAMING, (width * scale), (height * scale));
        }
#else
        if (renderername == wxString("direct3d")) {
            texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB332, SDL_TEXTUREACCESS_STREAMING, (width * scale), (height * scale));
        } else {
            texture = SDL_CreateTexture(renderer, SDL_MasksToPixelFormatEnum(8, 0xE0, 0x1C, 0x03, 0x00), SDL_TEXTUREACCESS_STREAMING, (width * scale), (height * scale));
        }
#endif
    } else if (out_16) {
#ifdef ENABLE_SDL3
        if (renderername == wxString("direct3d")) {
            texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, (width * scale), (height * scale));
        } else {
            texture = SDL_CreateTexture(renderer, SDL_GetPixelFormatForMasks(16, 0x7C00, 0x03E0, 0x001F, 0x0000), SDL_TEXTUREACCESS_STREAMING, (width * scale), (height * scale));
        }
#else
        if (renderername == wxString("direct3d")) {
            texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, (width * scale), (height * scale));
        } else {
            texture = SDL_CreateTexture(renderer, SDL_MasksToPixelFormatEnum(16, 0x7C00, 0x03E0, 0x001F, 0x0000), SDL_TEXTUREACCESS_STREAMING, (width * scale), (height * scale));
        }
#endif
    } else if (out_24) {
#ifdef ENABLE_SDL3
        if (renderername == wxString("direct3d")) {
            texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING, (width * scale), (height * scale));
        } else {
            texture = SDL_CreateTexture(renderer, SDL_GetPixelFormatForMasks(24, 0x000000FF, 0x0000FF00, 0x00FF0000, 0x00000000), SDL_TEXTUREACCESS_STREAMING, (width * scale), (height * scale));
        }
#else
        if (renderername == wxString("direct3d")) {
            texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING, (width * scale), (height * scale));
        } else {
            texture = SDL_CreateTexture(renderer, SDL_MasksToPixelFormatEnum(24, 0x000000FF, 0x0000FF00, 0x00FF0000, 0x00000000), SDL_TEXTUREACCESS_STREAMING, (width * scale), (height * scale));
        }
#endif
    } else {
#ifdef ENABLE_SDL3
        if (renderername == wxString("direct3d")) {
            texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, (width * scale), (height * scale));
        } else {
            texture = SDL_CreateTexture(renderer, SDL_GetPixelFormatForMasks(32, 0x000000FF, 0x0000FF00, 0x00FF0000, 0x00000000), SDL_TEXTUREACCESS_STREAMING, (width * scale), (height * scale));
        }
#else
        if (renderername == wxString("direct3d")) {
            texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, (width * scale), (height * scale));
        } else {
            texture = SDL_CreateTexture(renderer, SDL_MasksToPixelFormatEnum(32, 0x000000FF, 0x0000FF00, 0x00FF0000, 0x00000000), SDL_TEXTUREACCESS_STREAMING, (width * scale), (height * scale));
        }
#endif
    }

// Set bilinear or nearest on the texture.
#ifdef ENABLE_SDL3
#ifdef HAVE_SDL3_PIXELART
    SDL_SetTextureScaleMode(texture, OPTION(kDispSDLPixelArt) ? SDL_SCALEMODE_PIXELART : OPTION(kDispBilinear) ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
#else
    SDL_SetTextureScaleMode(texture, OPTION(kDispBilinear) ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
#endif
#else
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, OPTION(kDispBilinear) ? "1" : "0");
#endif

#if defined(__WXMAC__)
    // SDL has finished taking over the window's contentView; undo it now that its
    // renderer is up. Re-nest SDL's view under its original superview and put wx's
    // contentView back, so the status bar (and the rest of the wx frame) stays
    // visible and laid out by wx while SDL keeps rendering into its nested view.
    VbamSdlReattachViewState(sdl_cocoa_view_, sdl_saved_window_,
                             sdl_saved_content_view_, sdl_saved_superview_);
    sdl_saved_content_view_ = nullptr;  // released by ReattachViewState
    sdl_saved_window_ = nullptr;
    sdl_saved_superview_ = nullptr;

    // SDL's takeover left our view (GameArea) filling the whole window, covering
    // the status bar. wx sizes the client area and reserves the status-bar strip
    // in the frame's layout, which the takeover bypassed -- re-run it so GameArea
    // shrinks to leave the bar visible.
    if (wxGetApp().frame)
        wxGetApp().frame->SendSizeEvent();
#endif

    did_init = true;
}
        
void SDLDrawingPanel::OnSize(wxSizeEvent& ev)
{
#if defined(HAVE_WAYLAND_SUPPORT)
    // Keep the SDL subsurface aligned with and sized to the panel.
    if (sdl_wl_subsurface_) {
        GtkWidget* widget   = wxGetApp().frame->GetPanel()->GetHandle();
        GtkWidget* toplevel = gtk_widget_get_toplevel(widget);
        int sx = 0, sy = 0;
        gtk_widget_translate_coordinates(widget, toplevel, 0, 0, &sx, &sy);
        wl_subsurface_set_position(static_cast<wl_subsurface*>(sdl_wl_subsurface_), sx, sy);
        if (sdlwindow) {
            int cw = 0, ch = 0;
            GetClientSize(&cw, &ch);
            if (cw > 0 && ch > 0)
                SDL_SetWindowSize(sdlwindow, cw, ch);
        }
    }
#endif
#if defined(__WXRETRO68__)
    // Follow the panel around the frame's port.
    sdlmac::Sync(GetWindow(), sdlwindow, &sdl_mac_area_);
#endif
    if (todraw) {
        DrawArea();
    }

    ev.Skip();
}
        
void SDLDrawingPanel::DrawArea(wxWindowDC& dc)
{
    (void)dc;
    DrawArea();
}

void SDLDrawingPanel::DrawArea()
{
    uint32_t srcPitch = 0;
    uint32_t *todraw_argb = NULL;
    uint16_t *todraw_rgb565 = NULL;

    if (!did_init)
        DrawingPanelInit();

    int inrb = out_8 ? 4 : out_16 ? 2 : out_24 ? 0 : 1;
    if (out_8) {
        srcPitch = std::ceil((width + inrb) * scale * 1);
    } else if (out_16) {
        srcPitch = std::ceil((width + inrb) * scale * 2);
    } else if (out_24) {
        srcPitch = std::ceil(width * scale * 3);
    } else {
        srcPitch = std::ceil((width + inrb) * scale * 4);
    }

#if defined(__WXRETRO68__)
    // The panel may have moved in the port (or been resized) since.
    sdlmac::Sync(GetWindow(), sdlwindow, &sdl_mac_area_);
#endif

    SDL_SetRenderDrawColor(renderer, 0x00, 0x00, 0x00, 0x00);
    SDL_RenderClear(renderer);

    if (HdrActive() && sdl_wl_hdr_tagged_ && panel_color_depth_ == 32 && texture != NULL) {
        // Wayland HDR: encode the corrected RGBA8 image to BT.2100 PQ packed as
        // A2B10G10R10 and upload it to the 2101010 texture. The child surface is
        // tagged BT.2020 PQ, so the compositor presents these bits as HDR.
        int tex_w = (int)std::ceil(width * scale);
        int tex_h = (int)std::ceil(height * scale);
        sdl_deep_color_buf_.resize((size_t)tex_w * tex_h * 4);
        hdr::EncodePQ10(todraw + srcPitch, srcPitch, tex_w, tex_h,
                        reinterpret_cast<uint32_t*>(sdl_deep_color_buf_.data()), tex_w * 4);
        SDL_UpdateTexture(texture, NULL, sdl_deep_color_buf_.data(), tex_w * 4);
    }
    else if (HdrActive() && sdl_hdr_ && panel_color_depth_ == 32 && texture != NULL) {
        // HDR: encode the corrected RGBA8 image to linear scRGB fp16 (8 bytes
        // per pixel) and upload it to the float texture.
        int tex_w = (int)std::ceil(width * scale);
        int tex_h = (int)std::ceil(height * scale);
        sdl_hdr_buf_.resize((size_t)tex_w * tex_h * 8);
        hdr::EncodeScRGBFp16(todraw + srcPitch, srcPitch, tex_w, tex_h,
                             reinterpret_cast<uint16_t*>(sdl_hdr_buf_.data()), tex_w * 8);
        SDL_UpdateTexture(texture, NULL, sdl_hdr_buf_.data(), tex_w * 8);
    }
#ifdef ENABLE_SDL3
    else if (sdl_deep_color_ && panel_color_depth_ == 32 && texture != NULL) {
        // 10-bit SDR: pack the corrected RGBA8 image into the 2101010 texture.
        int tex_w = (int)std::ceil(width * scale);
        int tex_h = (int)std::ceil(height * scale);
        sdl_deep_color_buf_.resize((size_t)tex_w * tex_h * 4);
        SdlPackDeepColor(todraw + srcPitch, srcPitch, tex_w, tex_h,
                         sdl_deep_color_fmt_,
                         reinterpret_cast<uint32_t*>(sdl_deep_color_buf_.data()),
                         tex_w);
        SDL_UpdateTexture(texture, NULL, sdl_deep_color_buf_.data(), tex_w * 4);
    }
#endif
    else if ((renderername == wxString("direct3d")) && (panel_color_depth_ == 32)) {
        todraw_argb = (uint32_t *)(todraw + srcPitch);

        for (int i = 0; i < (height * scale); i++) {
            for (int j = 0; j < (width * scale); j++) {
                todraw_argb[j + (i * (srcPitch / 4))] = 0xFF000000 | ((todraw_argb[j + (i * (srcPitch / 4))] & 0xFF) << 16) | (todraw_argb[j + (i * (srcPitch / 4))] & 0xFF00) | ((todraw_argb[j + (i * (srcPitch / 4))] & 0xFF0000) >> 16);
            }
        }

        if (texture != NULL)
            SDL_UpdateTexture(texture, NULL, todraw_argb, srcPitch);
    } else if ((renderername == wxString("direct3d")) && (panel_color_depth_ == 16)) {
        todraw_rgb565 = (uint16_t *)(todraw + srcPitch);

        for (int i = 0; i < (height * scale); i++) {
            for (int j = 0; j < (width * scale); j++) {
                todraw_rgb565[j + (i * (srcPitch / 2))] = ((todraw_rgb565[j + (i * (srcPitch / 2))] & 0x7FE0) << 1) | (todraw_rgb565[j + (i * (srcPitch / 2))] & 0x1F);
            }
        }

        if (texture != NULL)
            SDL_UpdateTexture(texture, NULL, todraw_rgb565, srcPitch);
    } else {
        if (texture != NULL)
            SDL_UpdateTexture(texture, NULL, todraw + srcPitch, srcPitch);
    }

    if (texture != NULL)
#ifdef ENABLE_SDL3
        SDL_RenderTexture(renderer, texture, NULL, NULL);
#else
        SDL_RenderCopy(renderer, texture, NULL, NULL);
#endif
    
    SDL_RenderPresent(renderer);
#if defined(__WXRETRO68__)
    sdlmac::AfterPresent();
#endif
}
        
void SDLDrawingPanel::DrawArea(uint8_t** data)
{
    // Adopt a pending in-place filter change before anything reads `scale`,
    // which holds the filter's own scale until DlssNrDisplayStage() below.
    BeginDlssNrFrame();
    UpdateDlssNrState();

    // double-buffer buffer:
    //   if filtering, this is filter output, retained for redraws
    //   if not filtering, we still retain current image for redraws
    int outbpp = panel_color_depth_ >> 3;
    int inrb = (panel_color_depth_ == 8) ? 4 : (panel_color_depth_ == 16) ? 2 : (panel_color_depth_ == 24) ? 0 : 1;
    int outstride = std::ceil((width + inrb) * outbpp * scale);

    // Use multiple threads for filter processing, but force single-threaded
    // for plugin filters (RPI plugins expect the full frame).
    const int max_threads = OPTION(kDispFilter) == config::Filter::kPlugin
        ? 1 : GetMaxFilterThreads();

    // Compute stride for InterframeManager initialization
    int instride = (width + inrb) * (panel_color_depth_ >> 3);

    const bool have_filter = OPTION(kDispFilter) != config::Filter::kNone;
    const bool have_ifb = OPTION(kDispIFB) != config::Interframe::kNone;
    const bool use_threads = have_filter || have_ifb;

    // Which side of the display filter the DLSS NR pass runs on. With no
    // filter there is nothing to be before or after, so that folds into the
    // pre case, where the network sees the frame at its native size.
    // At display size the pass runs after everything else, in
    // DlssNrDisplayStage().
    const bool dlss_display = DlssNrAtDisplay();
    const bool dlss_post = UsingDlssNr() && have_filter && !dlss_display &&
        OPTION(kDispDlssNrStage) == dlssnr::kAfterFilter;
    const bool dlss_pre = UsingDlssNr() && !dlss_post && !dlss_display;

    // The pre-pass hands the filter threads a denoised frame laid out exactly
    // like g_pix, which they read in place of it. The post-pass runs after
    // they join, below.
    uint8_t* const src_frame = (dlss_pre && use_threads)
        ? DlssNrPreFilter(*data, instride, width, height) : *data;

    // Only allocate pixbuf2 when filters are used
    if (OPTION(kDispFilter) != config::Filter::kNone || UsingDlssNr() ||
        OPTION(kDispIFB) != config::Interframe::kNone) {
        if (!pixbuf2) {
            int allocstride = outstride, alloch = height;

            // gb may write borders, so allocate enough for them
            if (width == GameArea::GBWidth && height == GameArea::GBHeight) {
                allocstride = std::ceil((GameArea::SGBWidth + inrb) * outbpp * scale);
                alloch = GameArea::SGBHeight;
            }

            pixbuf2 = (uint8_t*)calloc(allocstride, std::ceil((alloch + 2) * scale));
        }
        todraw = pixbuf2;
    } else {
        // No filter: use g_pix directly, don't allocate or swap buffers
        todraw = *data;
    }

    // First, apply filters, if applicable, in parallel, if enabled
    // FIXME: && (gopts.ifb != FF_MOTION_BLUR || !renderer_can_motion_blur)
    if (use_threads) {
        if (nthreads != max_threads) {
            if (nthreads) {
                if (nthreads > 1)
                    for (int i = 0; i < nthreads; i++) {
                        threads[i].lock_.Lock();
                        threads[i].src_ = NULL;
                        threads[i].sig_.Signal();
                        threads[i].lock_.Unlock();
                        threads[i].Wait();
                    }

                delete[] threads;
            }

            nthreads = max_threads;
            threads = new FilterThread[nthreads];

            // Initialize InterframeManager for per-region IFB processing (only if IFB enabled)
            if (OPTION(kDispIFB) != config::Interframe::kNone) {
                InterframeManager::Instance().Init(width, height, instride, nthreads);
            }

            // first time around, no threading in order to avoid
            // static initializer conflicts
            threads[0].threadno_ = 0;
            threads[0].nthreads_ = 1;
            threads[0].width_ = width;
            threads[0].height_ = height;
            threads[0].scale_ = scale;
            threads[0].src_ = src_frame;
            threads[0].dst_ = todraw;
            threads[0].delta_ = delta;
            threads[0].rpi_ = rpi_;
            threads[0].phase_ = FilterThread::Phase::Filter;
            threads[0].rpi_bpp_ = rpi_bpp_;
            threads[0].rpi_using_rgb565_ = rpi_using_rgb565_;
            threads[0].panel_color_depth_ = panel_color_depth_;
#ifdef VBAM_RPI_PROXY_SUPPORT
            threads[0].rpi_proxy_client_ = rpi_proxy_client_;
#endif
            threads[0].Entry();
            // IFB is handled inside Entry() for single-threaded mode

            // go ahead and start the threads up, though
            if (nthreads > 1) {
                for (int i = 0; i < nthreads; i++) {
                    threads[i].threadno_ = i;
                    threads[i].nthreads_ = nthreads;
                    threads[i].width_ = width;
                    threads[i].height_ = height;
                    threads[i].scale_ = scale;
                    threads[i].dst_ = todraw;
                    threads[i].delta_ = delta;
                    threads[i].rpi_ = rpi_;
                    threads[i].rpi_bpp_ = rpi_bpp_;
                    threads[i].rpi_using_rgb565_ = rpi_using_rgb565_;
                    threads[i].panel_color_depth_ = panel_color_depth_;
#ifdef VBAM_RPI_PROXY_SUPPORT
                    threads[i].rpi_proxy_client_ = rpi_proxy_client_;
#endif
                    threads[i].done_ = &filt_done;
                    threads[i].phase_ = FilterThread::Phase::Filter;
                    threads[i].ready_ = &filt_ready;
                    threads[i].Create();
                    threads[i].Run();
                }
                // Wait for all threads to signal they're ready before returning
                for (int i = 0; i < nthreads; i++) {
                    filt_ready.Wait();
                }
            }
        } else if (nthreads == 1) {
            threads[0].threadno_ = 0;
            threads[0].nthreads_ = 1;
            threads[0].width_ = width;
            threads[0].height_ = height;
            threads[0].scale_ = scale;
            threads[0].src_ = src_frame;
            threads[0].dst_ = todraw;
            threads[0].delta_ = delta;
            threads[0].rpi_ = rpi_;
            threads[0].phase_ = FilterThread::Phase::Filter;
            threads[0].rpi_bpp_ = rpi_bpp_;
            threads[0].rpi_using_rgb565_ = rpi_using_rgb565_;
            threads[0].panel_color_depth_ = panel_color_depth_;
#ifdef VBAM_RPI_PROXY_SUPPORT
            threads[0].rpi_proxy_client_ = rpi_proxy_client_;
#endif
            threads[0].Entry();
            // IFB is handled inside Entry() for single-threaded mode
        } else {
            // Phase 1: Run IFB threads first (before filters)
            if (OPTION(kDispIFB) != config::Interframe::kNone) {
                for (int i = 0; i < nthreads; i++) {
                    threads[i].phase_ = FilterThread::Phase::IFB;
                    threads[i].lock_.Lock();
                    threads[i].src_ = src_frame;
                    threads[i].sig_.Signal();
                    threads[i].lock_.Unlock();
                }

                for (int i = 0; i < nthreads; i++)
                    filt_done.Wait();
            }

            // Phase 2: Run filter threads (on IFB-processed source)
            for (int i = 0; i < nthreads; i++) {
                threads[i].phase_ = FilterThread::Phase::Filter;
                threads[i].lock_.Lock();
                threads[i].src_ = src_frame;
                threads[i].sig_.Signal();
                threads[i].lock_.Unlock();
            }

            for (int i = 0; i < nthreads; i++)
                filt_done.Wait();

            // Fix seams between thread regions by re-processing bands around boundaries
            // This runs in parallel using the existing filter threads
            // Only runs here (not on first frame when threads are just starting)
            if (nthreads > 1 && OPTION(kDispFilter) != config::Filter::kNone) {
                // Collect seam positions and merge overlapping bands
                std::vector<std::pair<int, int>> seamBands;  // (startY, endY) in source coords

                for (int i = 1; i < nthreads; i++) {
                    int seamY = height * i / nthreads;
                    int bandStart = std::max(0, seamY - kFilterContextRadius - kSeamMarginRows);
                    int bandEnd = std::min(height, seamY + kFilterContextRadius + kSeamMarginRows);

                    // Merge with previous band if overlapping
                    if (!seamBands.empty() && bandStart <= seamBands.back().second) {
                        seamBands.back().second = std::max(seamBands.back().second, bandEnd);
                    } else {
                        seamBands.push_back({bandStart, bandEnd});
                    }
                }

                // Assign seam bands to threads and run in parallel
                const int scale_int = static_cast<int>(scale);
                // Source base: skip 1 border row
                uint8_t* src_base = src_frame + instride;
                // Dest base: skip 1*scale border rows
                uint8_t* dst_base = todraw + outstride * scale_int;

                const int numBands = static_cast<int>(seamBands.size());
                for (int i = 0; i < nthreads; i++) {
                    threads[i].phase_ = FilterThread::Phase::SeamFix;
                    // Assign band to thread (some threads may have no work)
                    if (i < numBands) {
                        threads[i].seamBandStart_ = seamBands[i].first;
                        threads[i].seamBandEnd_ = seamBands[i].second;
                    } else {
                        threads[i].seamBandStart_ = -1;  // No work for this thread
                        threads[i].seamBandEnd_ = -1;
                    }
                    threads[i].seamSrc_ = src_base;
                    threads[i].seamDst_ = dst_base;
                    threads[i].lock_.Lock();
                    threads[i].src_ = src_base;  // Keep src_ non-null to avoid thread exit
                    threads[i].sig_.Signal();
                    threads[i].lock_.Unlock();
                }

                for (int i = 0; i < nthreads; i++)
                    filt_done.Wait();
            }
        }
    }

    // The pass runs out here rather than inside the filter threads: a band is
    // only a slice of the image, so the network would hallucinate across every
    // seam, and pinning the filter to one thread to avoid that is what made a
    // 2x filter stutter. By now the threads have joined, so todraw holds one
    // whole image.
    if (dlss_post) {
        uint8_t* const img = todraw + (outstride * static_cast<int>(scale));
        DlssNrApply(img, outstride, img, outstride, static_cast<int>(width * scale),
            static_cast<int>(height * scale));
    } else if (dlss_pre && !use_threads) {
        // Nothing else ran, so this is all that stands between the emulated
        // frame and the screen.
        DlssNrApply(*data + instride, instride, todraw + outstride, outstride, width, height);
    }

    // Back to the full scale; at display size, the pass and the frame drawn.
    DlssNrDisplayStage(*data, instride, use_threads, &outstride);

    // Note: We do NOT modify *data (which is g_pix) here.
    // g_pix must always point to the emulator's allocated buffer.
    // Modifying it would cause the panel destructor to free the wrong buffer,
    // leaving g_pix as a dangling pointer after panel reset.

    // draw OSD text old-style (directly into output buffer), if needed
    // new style flickers too much, so we'll stick to this for now
    if (wxGetApp().frame->IsFullScreen() || !OPTION(kPrefDisableStatus)) {
        GameArea* panel = wxGetApp().frame->GetPanel();

        int scaled_width = (int)std::ceil(width * scale);
        int scaled_height = (int)std::ceil(height * scale);

        if (panel->osdstat.size()) {
            wxString statText = wxString::FromUTF8(panel->osdstat.c_str());
            // Position closer to top-left for better visibility at native resolution
            // At scale=1.0 (native GBA/GB res): (4, 4) instead of (10, 20)
            int x = (int)std::ceil(4 * scale);
            int y = (int)std::ceil(4 * scale);
            drawTextWx(todraw + outstride * (panel_color_depth_ != 24), outstride,
                x, y, statText, scaled_width, scaled_height, scale, panel_color_depth_);
        }

        if (!panel->osdtext.empty()) {
            if (systemGetClock() - panel->osdtime < OSD_TIME) {
                // Position near bottom of screen, scaled with filter
                // At scale=1.0 (native res): positioned to allow 3 lines of text
                int x = (int)std::ceil(4 * scale);
                int osd_offset = (panel->game_type() == IMAGE_GB) ? 106 : 64;
                int y = scaled_height - (int)std::ceil(osd_offset * scale);
                drawTextWx(todraw + outstride * (systemColorDepth != 24), outstride,
                    x, y, panel->osdtext, scaled_width, scaled_height, scale, panel_color_depth_);
            } else
                panel->osdtext.clear();
        }
    }

    // Draw the current frame
    DrawArea();
}

BasicDrawingPanel::BasicDrawingPanel(wxWindow* parent, int _width, int _height)
        : DrawingPanel(parent, _width, _height)
{
    // wxImage is 24-bit RGB, so 24-bit is preferred.  Filters require
    // 16 or 32, though
    if (OPTION(kDispFilter) == config::Filter::kNone &&
        OPTION(kDispIFB) == config::Interframe::kNone) {
        // changing from 32 to 24 does not require regenerating color tables
        systemColorDepth = (OPTION(kBitDepth) + 1) << 3;
    }
            
    DrawingPanelInit();
}
        
wxImage* DrawingPanelBase::BuildImage()
{
    wxImage* im;

    if (out_24 && OPTION(kDispFilter) == config::Filter::kNone) {
        // never scaled, no borders, no transformations needed
        im = new wxImage(width, height, todraw, true);
    } else if (out_24) {
        // 24-bit with filter: scaled by filters, no color transform needed
        int scaled_width = (int)std::ceil(width * scale);
        int scaled_height = (int)std::ceil(height * scale);
        im = new wxImage(scaled_width, scaled_height, false);
        // Skip 1 row of top border
        uint8_t* src = todraw + scaled_width * 3;
        uint8_t* dst = im->GetData();

        for (int y = 0; y < scaled_height; y++) {
            std::memcpy(dst, src, scaled_width * 3);
            dst += scaled_width * 3;
            src += scaled_width * 3;
        }
    } else if (out_8) {
        // scaled by filters, top/right borders, transform to 24-bit
        im = new wxImage(std::ceil(width * scale), std::ceil(height * scale), false);
        int inrb = 4; // 8-bit has 4-pixel filter border
        int scaled_stride = (int)std::ceil((width + inrb) * scale);
        // Skip 1 row of top border
        uint8_t* src = (uint8_t*)todraw + scaled_stride;
        uint8_t* dst = im->GetData();

        for (int y = 0; y < std::ceil(height * scale); y++) {
            for (int x = 0; x < std::ceil(width * scale); x++, src++) {
                // White color fix
                if (*src == 0xff) {
                    *dst++ = 0xff;
                    *dst++ = 0xff;
                    *dst++ = 0xff;
                } else {
                    *dst++ = (((*src >> 5) & 0x7) << 5);
                    *dst++ = (((*src >> 2) & 0x7) << 5);
                    *dst++ = ((*src & 0x3) << 6);
                }
            }

            src += (int)std::ceil(inrb * scale); // skip rhs border (scaled)
        }
    } else if (out_16) {
        // scaled by filters, top/right borders, transform to 24-bit
        im = new wxImage(std::ceil(width * scale), std::ceil(height * scale), false);
        int inrb = 2; // 16-bit has 2-pixel filter border
        int scaled_stride = (int)std::ceil((width + inrb) * scale);
        // Skip 1 row of top border
        uint16_t* src = (uint16_t*)todraw + scaled_stride;
        uint8_t* dst = im->GetData();

        for (int y = 0; y < std::ceil(height * scale); y++) {
            for (int x = 0; x < std::ceil(width * scale); x++, src++) {
                *dst++ = ((*src >> 10) & 0x1f) << 3;
                *dst++ = ((*src >> 5) & 0x1f) << 3;
                *dst++ = (*src & 0x1f) << 3;
            }

            src += (int)std::ceil(inrb * scale); // skip rhs border (scaled)
        }
    } else if (OPTION(kDispFilter) != config::Filter::kNone) {
        // scaled by filters, top/right borders, transform to 24-bit
        im = new wxImage(std::ceil(width * scale), std::ceil(height * scale), false);
        int inrb = 1; // 32-bit has 1-pixel filter border
        int scaled_stride = (int)std::ceil((width + inrb) * scale);
        // Skip 1 row of top border
        uint32_t* src = (uint32_t*)todraw + scaled_stride;
        uint8_t* dst = im->GetData();

        for (int y = 0; y < std::ceil(height * scale); y++) {
            for (int x = 0; x < std::ceil(width * scale); x++, src++) {
                *dst++ = *src >> (systemRedShift - 3);
                *dst++ = *src >> (systemGreenShift - 3);
                *dst++ = *src >> (systemBlueShift - 3);
            }

            src += (int)std::ceil(inrb * scale); // skip rhs border (scaled)
        }
    } else {  // 32 bit
        // not scaled by filters, top/right borders, transform to 24-bit
        im = new wxImage(std::ceil(width * scale), std::ceil(height * scale), false);
        uint32_t* src = (uint32_t*)todraw + (int)std::ceil((width + 1) * scale); // skip top border
        uint8_t* dst = im->GetData();

        for (int y = 0; y < std::ceil(height * scale); y++) {
            for (int x = 0; x < std::ceil(width * scale); x++, src++) {
                *dst++ = *src >> (systemRedShift - 3);
                *dst++ = *src >> (systemGreenShift - 3);
                *dst++ = *src >> (systemBlueShift - 3);
            }
                    
            ++src; // skip rhs border
        }
    }

    return im;
}

void BasicDrawingPanel::DrawArea(wxWindowDC& dc)
{
    wxImage* im = BuildImage();
    DrawImage(dc, im);
    delete im;
}

void BasicDrawingPanel::DrawImage(wxWindowDC& dc, wxImage* im)
{
    double sx, sy;
    int w, h;
    GetClientSize(&w, &h);
    sx = w / (width * scale);
    sy = h / (height * scale);
#if defined(__ANDROID__)
    // Aspect-preserving fit (letterbox), centered: use a single uniform scale
    // and offset so the GBA image fills the fullscreen window without distortion
    // instead of stretching independently on each axis.
    {
        const double s = std::min(sx, sy);
        const double drawn_w = width * scale * s;
        const double drawn_h = height * scale * s;
        const double off_x = (w - drawn_w) / 2.0;
        const double off_y = (h - drawn_h) / 2.0;
        dc.SetUserScale(s, s);
        wxBitmap bm(*im);
        dc.DrawBitmap(bm, static_cast<int>(off_x / s), static_cast<int>(off_y / s));
        return;
    }
#endif
    dc.SetUserScale(sx, sy);
    wxBitmap bm(*im);
    dc.DrawBitmap(bm, 0, 0);
}

#if defined(VBAM_ENABLE_GLES) && defined(__ANDROID__)
// ─── GLES2 in-tree renderer (Android/wxQt) ──────────────────────────────────
// (The OpenGL ES 2 renderer elsewhere, on a wxGLCanvas, is in gles-panel.cpp.)

extern "C" void* VbamAndroidGLCreate(void* parent_qwidget);
extern "C" void VbamAndroidGLResize(void* widget, int w, int h);
extern "C" void VbamAndroidGLPresent(void* widget, const void* rgb, int w, int h);
extern "C" void VbamAndroidGLDestroy(void* widget);

#if defined(__WXQT__) && defined(__ANDROID__)
// Keep the on-screen controller inside the visible area, the same way the GL
// widget keeps itself there. GameArea already clamps the overlay when it
// (re)creates it, but the Android content size is only known once the activity
// has laid itself out, which is usually later than that; re-check per frame so
// the controls settle at the bottom of the display instead of below it.
static void ClampOnScreenControllerToVisible(wxWindow* panel_window)
{
    if (!panel_window)
        return;

    MainFrame* frame = wxGetApp().frame;
    GameArea* game_area = frame ? frame->GetPanel() : nullptr;
    widgets::OnScreenController* osc =
        game_area ? game_area->on_screen_controller() : nullptr;
    if (!osc || !osc->IsShown())
        return;

    extern bool VbamAndroidVisibleClientSize(void*, int*, int*);
    int visible_w = 0, visible_h = 0;
    if (!VbamAndroidVisibleClientSize(panel_window->GetHandle(), &visible_w, &visible_h))
        return;

    const wxSize panel_size = panel_window->GetClientSize();
    const wxSize want(std::min(panel_size.GetWidth(),  visible_w),
                      std::min(panel_size.GetHeight(), visible_h));
    if (osc->GetClientSize() != want)
        osc->SetSize(want);
}
#endif  // defined(__WXQT__) && defined(__ANDROID__)

GLESDrawingPanel::GLESDrawingPanel(wxWindow* parent, int _width, int _height)
    : BasicDrawingPanel(parent, _width, _height)
{
    // Host the GLES2 QOpenGLWidget inside this panel's own QWidget, so it
    // composites in-tree with the rest of the Qt scene.
    gl_widget_ = VbamAndroidGLCreate(GetWindow()->GetHandle());
    SyncGeometry();
    GetWindow()->Bind(wxEVT_SIZE, &GLESDrawingPanel::OnSize, this);
}

GLESDrawingPanel::~GLESDrawingPanel()
{
    if (gl_widget_) {
        VbamAndroidGLDestroy(gl_widget_);
        gl_widget_ = nullptr;
    }
}

void GLESDrawingPanel::SyncGeometry()
{
    if (!gl_widget_) {
        return;
    }
    int w = 0, h = 0;
    GetWindow()->GetClientSize(&w, &h);
    VbamAndroidGLResize(gl_widget_, w, h);
#if defined(__WXQT__) && defined(__ANDROID__)
    ClampOnScreenControllerToVisible(GetWindow());
#endif
}

void GLESDrawingPanel::OnSize(wxSizeEvent& ev)
{
    SyncGeometry();
    ev.Skip();
}

void GLESDrawingPanel::DrawImage(wxWindowDC& dc, wxImage* im)
{
    (void)dc;  // Present through Qt's GL context, not the (dropped) wxDC.
    if (!gl_widget_ || !im || !im->IsOk()) {
        return;
    }
    // VbamAndroidGLPresent syncs the widget geometry to its parent internally.
    // wxImage data is tightly packed 24-bit RGB (stride = width*3).
    VbamAndroidGLPresent(gl_widget_, im->GetData(), im->GetWidth(), im->GetHeight());
#if defined(__WXQT__) && defined(__ANDROID__)
    ClampOnScreenControllerToVisible(GetWindow());
#endif
}

void GLESDrawingPanel::PresentFrame()
{
    // Build the RGB frame and upload straight to the GL widget -- no
    // GetWindow()->Refresh() / PaintEv / wxPaintDC round-trip. That extra wx
    // paint pass roughly doubled the per-frame composite on Android and pushed
    // the frame past the vsync budget; presenting directly here restores 60fps.
    if (!gl_widget_) {
        return;
    }
    wxImage* im = BuildImage();
    if (im && im->IsOk()) {
        VbamAndroidGLPresent(gl_widget_, im->GetData(), im->GetWidth(), im->GetHeight());
    }
    delete im;
#if defined(__WXQT__) && defined(__ANDROID__)
    ClampOnScreenControllerToVisible(GetWindow());
#endif
}
#endif  // defined(VBAM_ENABLE_GLES) && defined(__ANDROID__)

#if defined(__WXGTK__)
// ─── XOrg native software driver (backs Simple on X11) ──────────────────────

XOrgDrawingPanel::XOrgDrawingPanel(wxWindow* parent, int _width, int _height)
    : BasicDrawingPanel(parent, _width, _height)
{
    // Set up the 10-bit child window now so DeepColorActive() is valid before
    // the first paint. BasicDrawingPanel never runs DrawingPanelInit().
    EnsureSetup();
    // Mark initialized so GameArea runs the 10-bit "working" check
    // (EvaluateDeepColorRenderer): if we couldn't get a 10-bit visual despite
    // deep color being available, it records the failure and falls back to
    // another capable renderer.
    did_init = true;
}

XOrgDrawingPanel::~XOrgDrawingPanel()
{
    Teardown();
}

void XOrgDrawingPanel::EnsureSetup()
{
    if (xorg_setup_done_)
        return;
    xorg_setup_done_ = true;

    // Only stand up the 10-bit child window when deep color is actually wanted
    // and the display supports it; otherwise behave exactly like the plain wx
    // software panel. The panel is recreated when kDispDeepColor changes
    // (render_observer_ -> ReinitPanel), so this is re-evaluated on toggle.
    if (!OPTION(kDispDeepColor) || !hdr::DeepColor10Available())
        return;

    GtkWidget* widget = GetWindow()->GetHandle();
    if (!widget)
        return;
    gtk_widget_realize(widget);
    GdkWindow* gwin = gtk_widget_get_window(widget);
    // X11 only: on Wayland (or any non-X11 GdkWindow) stay on the 8-bit wx path.
    // GDK_IS_X11_WINDOW comes from gdkx.h and needs no Wayland headers.
    if (!gwin || !GDK_IS_X11_WINDOW(gwin))
        return;

    Display* dpy = GDK_WINDOW_XDISPLAY(gwin);
    Window parent_win = GDK_WINDOW_XID(gwin);
    if (!dpy || !parent_win)
        return;

    // Find a 30-bit TrueColor visual (10 bits per channel).
    XVisualInfo tmpl{};
    tmpl.screen  = DefaultScreen(dpy);
    tmpl.depth   = 30;
    tmpl.c_class = TrueColor;
    int nvis = 0;
    XVisualInfo* vis = XGetVisualInfo(
        dpy, VisualScreenMask | VisualDepthMask | VisualClassMask, &tmpl, &nvis);
    if (!vis || nvis == 0) {
        if (vis) XFree(vis);
        return;  // no 10-bit visual -> stay on the 8-bit wx path
    }

    Visual* visual = vis[0].visual;
    // Derive channel shifts from the visual's masks (normally X2R10G10B10).
    auto mask_shift = [](unsigned long mask) {
        int s = 0;
        if (!mask) return 0;
        while (!(mask & 1)) { mask >>= 1; ++s; }
        return s;
    };
    xorg_r_shift_ = mask_shift(vis[0].red_mask);
    xorg_g_shift_ = mask_shift(vis[0].green_mask);
    xorg_b_shift_ = mask_shift(vis[0].blue_mask);

    Colormap cmap = XCreateColormap(dpy, parent_win, visual, AllocNone);

    int pw = 1, ph = 1;
    GetClientSize(&pw, &ph);
    if (pw < 1) pw = 1;
    if (ph < 1) ph = 1;

    XSetWindowAttributes swa{};
    swa.colormap         = cmap;
    swa.background_pixel  = 0;
    swa.border_pixel      = 0;
    swa.event_mask        = ExposureMask;  // pointer/key events propagate to parent
    Window child = XCreateWindow(
        dpy, parent_win, 0, 0, pw, ph, 0, 30, InputOutput, visual,
        CWColormap | CWBackPixel | CWBorderPixel | CWEventMask, &swa);
    XFree(vis);
    if (!child) {
        XFreeColormap(dpy, cmap);
        return;
    }
    // Mapped lazily in DrawImage so it never obscures the wx software path when
    // deep color is on but inactive (e.g. a 16-bit source).

    xorg_display_    = dpy;
    xorg_window_     = child;
    xorg_visual_     = visual;
    xorg_gc_         = XCreateGC(dpy, child, 0, nullptr);
    xorg_deep_color_ = true;
}

void XOrgDrawingPanel::Teardown()
{
    if (!xorg_display_)
        return;
    Display* dpy = static_cast<Display*>(xorg_display_);
    if (xorg_image_) {
        XImage* img = static_cast<XImage*>(xorg_image_);
        img->data = nullptr;  // we own the buffer (xorg_buf_); don't let X free it
        XDestroyImage(img);
        xorg_image_ = nullptr;
    }
    if (xorg_gc_) { XFreeGC(dpy, static_cast<GC>(xorg_gc_)); xorg_gc_ = nullptr; }
    if (xorg_window_) { XDestroyWindow(dpy, xorg_window_); xorg_window_ = 0; }
    xorg_display_    = nullptr;
    xorg_deep_color_ = false;
}

void XOrgDrawingPanel::DrawImage(wxWindowDC& dc, wxImage* im)
{
    const bool active = xorg_deep_color_ && OPTION(kDispDeepColor) &&
                        hdr::DeepColor10Available() && panel_color_depth_ == 32;
    if (!active || !im) {
        // Hide the 10-bit child (if any) so the wx software path shows through.
        if (xorg_mapped_) {
            XUnmapWindow(static_cast<Display*>(xorg_display_), xorg_window_);
            xorg_mapped_ = false;
        }
        BasicDrawingPanel::DrawImage(dc, im);  // ordinary 8-bit wx path
        return;
    }

    Display* dpy = static_cast<Display*>(xorg_display_);
    Visual*  vis = static_cast<Visual*>(xorg_visual_);

    if (!xorg_mapped_) {
        XMapWindow(dpy, xorg_window_);
        xorg_mapped_ = true;
    }

    int W = 1, H = 1;
    GetClientSize(&W, &H);
    if (W < 1) W = 1;
    if (H < 1) H = 1;

    // Keep the child window covering the panel.
    XMoveResizeWindow(dpy, xorg_window_, 0, 0, W, H);

    // (Re)allocate the 10-bit image when the window size changes.
    if (!xorg_image_ || xorg_img_w_ != W || xorg_img_h_ != H) {
        if (xorg_image_) {
            XImage* old = static_cast<XImage*>(xorg_image_);
            old->data = nullptr;
            XDestroyImage(old);
            xorg_image_ = nullptr;
        }
        xorg_buf_.assign((size_t)W * H, 0);
        XImage* img = XCreateImage(dpy, vis, 30, ZPixmap, 0,
                                   reinterpret_cast<char*>(xorg_buf_.data()),
                                   W, H, 32, 0);
        if (!img) {
            BasicDrawingPanel::DrawImage(dc, im);
            return;
        }
        xorg_image_ = img;
        xorg_img_w_ = W;
        xorg_img_h_ = H;
    }

    // Nearest-neighbor scale the corrected 8-bit image to the window size and
    // expand each channel to 10 bits. The source is 8-bit, so (like the GL and
    // Vulkan deep-color paths) the win is a 10-bit output surface and 10-bit
    // scaling -- less banding -- not extra source precision.
    const unsigned char* sd = im->GetData();
    const int sw = im->GetWidth();
    const int sh = im->GetHeight();
    const int rs = xorg_r_shift_, gs = xorg_g_shift_, bs = xorg_b_shift_;
    uint32_t* dst = xorg_buf_.data();
    for (int y = 0; y < H; ++y) {
        const int sy = (sh == H) ? y : (y * sh / H);
        const unsigned char* srow = sd + (size_t)sy * sw * 3;
        uint32_t* drow = dst + (size_t)y * W;
        for (int x = 0; x < W; ++x) {
            const int sx = (sw == W) ? x : (x * sw / W);
            const unsigned char* p = srow + (size_t)sx * 3;
            uint32_t r = p[0], g = p[1], b = p[2];
            r = (r << 2) | (r >> 6);
            g = (g << 2) | (g >> 6);
            b = (b << 2) | (b >> 6);
            drow[x] = (r << rs) | (g << gs) | (b << bs);
        }
    }

    XPutImage(dpy, xorg_window_, static_cast<GC>(xorg_gc_),
              static_cast<XImage*>(xorg_image_), 0, 0, 0, 0, W, H);
    XFlush(dpy);
}
#endif  // __WXGTK__

#if defined(HAVE_WAYLAND_SUPPORT)
// ============================================================================
// WaylandDrawingPanel -- software HDR sub-driver backing Simple on Wayland.
// Mirrors XOrgDrawingPanel: a child native surface (here a wl_subsurface) carries
// a deep/HDR image while the wx software path handles the non-HDR case.
// ============================================================================
namespace {

// Anonymous shm file for a wl_shm pool. Canonical Wayland pattern: a temp file
// in XDG_RUNTIME_DIR, immediately unlinked, then sized via ftruncate.
int VbamCreateShmFile(size_t size) {
    const char* runtime = getenv("XDG_RUNTIME_DIR");
    if (!runtime || !*runtime)
        runtime = "/tmp";
    char tmpl[256];
    std::snprintf(tmpl, sizeof(tmpl), "%s/vbam-wl-shm-XXXXXX", runtime);
    int fd = mkstemp(tmpl);
    if (fd < 0)
        return -1;
    unlink(tmpl);
    int flags = fcntl(fd, F_GETFD);
    if (flags != -1)
        fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
    if (ftruncate(fd, static_cast<off_t>(size)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

// Bind only the globals the software HDR path needs: compositor (child surface),
// subcompositor (subsurface to overlay the panel), shm (CPU buffers).
struct VbamWlSimpleGlobals {
    struct wl_compositor*    comp    = nullptr;
    struct wl_subcompositor* subcomp = nullptr;
    struct wl_shm*           shm     = nullptr;
#ifdef HAVE_WAYLAND_VIEWPORTER
    struct wp_viewporter*    vp      = nullptr;
#endif
};
void vbam_wl_simple_global(void* data, struct wl_registry* reg, uint32_t name,
                           const char* iface, uint32_t /*version*/) {
    auto* g = static_cast<VbamWlSimpleGlobals*>(data);
    if (std::strcmp(iface, "wl_compositor") == 0)
        g->comp = static_cast<struct wl_compositor*>(
            wl_registry_bind(reg, name, &wl_compositor_interface, 1));
    else if (std::strcmp(iface, "wl_subcompositor") == 0)
        g->subcomp = static_cast<struct wl_subcompositor*>(
            wl_registry_bind(reg, name, &wl_subcompositor_interface, 1));
    else if (std::strcmp(iface, "wl_shm") == 0)
        g->shm = static_cast<struct wl_shm*>(
            wl_registry_bind(reg, name, &wl_shm_interface, 1));
#ifdef HAVE_WAYLAND_VIEWPORTER
    else if (std::strcmp(iface, "wp_viewporter") == 0)
        g->vp = static_cast<struct wp_viewporter*>(
            wl_registry_bind(reg, name, &wp_viewporter_interface, 1));
#endif
}
void vbam_wl_simple_global_remove(void*, struct wl_registry*, uint32_t) {}
const struct wl_registry_listener kVbamWlSimpleRegistryListener = {
    vbam_wl_simple_global, vbam_wl_simple_global_remove
};

}  // namespace

void WaylandDrawingPanel::BufferReleaseCb(void* data, struct wl_buffer* buf) {
    auto* self = static_cast<WaylandDrawingPanel*>(data);
    for (int i = 0; i < 2; ++i)
        if (self->wl_buffer_[i] == buf)
            self->wl_buffer_busy_[i] = false;
}
static const struct wl_buffer_listener kVbamWlBufferListener = {
    WaylandDrawingPanel::BufferReleaseCb
};

WaylandDrawingPanel::WaylandDrawingPanel(wxWindow* parent, int _width, int _height)
    : BasicDrawingPanel(parent, _width, _height)
{
    // Stand up the HDR subsurface now so SupportsHdr() is valid before the first
    // paint (BasicDrawingPanel never runs DrawingPanelInit()).
    EnsureSetup();
    // Configure the HDR encoder and latch hdr_encoding_ from SupportsHdr().
    UpdateHdrState();
    // Mark initialized so GameArea's EvaluateHdrRenderer runs its "working"
    // check: if HDR is wanted but we couldn't present it, it falls back to
    // another HDR-capable renderer.
    did_init = true;
}

WaylandDrawingPanel::~WaylandDrawingPanel()
{
    Teardown();
}

void WaylandDrawingPanel::EnsureSetup()
{
    if (wl_setup_done_)
        return;
    wl_setup_done_ = true;

    // Only stand up the HDR subsurface when HDR is actually wanted and the
    // compositor can present BT.2020 PQ; otherwise behave exactly like the plain
    // wx software panel. The panel is recreated when kDispHDR changes (render
    // observer -> ReinitPanel), so this is re-evaluated on toggle.
    if (!OPTION(kDispHDR) || !hdr::HdrForWindow() || !WaylandHdrPqSupported())
        return;
    if (!IsWayland())
        return;

    GtkWidget* widget = GetWindow()->GetHandle();
    if (!widget)
        return;
    gtk_widget_realize(widget);
    GdkWindow* gwin = gtk_widget_get_window(widget);
    if (!gwin || !GDK_IS_WAYLAND_WINDOW(gwin))
        return;

    GdkDisplay* gdpy = gtk_widget_get_display(widget);
    struct wl_display* dpy = gdk_wayland_display_get_wl_display(gdpy);
    struct wl_surface* parent = gdk_wayland_window_get_wl_surface(gwin);
    if (!dpy || !parent)
        return;

    // Bind our globals on a private event queue, so dispatching buffer-release
    // events (PresentHdr) never reenters GTK's default-queue handlers. Objects
    // created from these globals inherit the queue.
    struct wl_event_queue* queue = wl_display_create_queue(dpy);
    VbamWlSimpleGlobals g;
    struct wl_registry* reg = wl_display_get_registry(dpy);
    wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(reg), queue);
    wl_registry_add_listener(reg, &kVbamWlSimpleRegistryListener, &g);
    wl_display_roundtrip_queue(dpy, queue);
    wl_registry_destroy(reg);
    if (!g.comp || !g.subcomp || !g.shm) {
        if (g.comp)    wl_compositor_destroy(g.comp);
        if (g.subcomp) wl_subcompositor_destroy(g.subcomp);
        if (g.shm)     wl_shm_destroy(g.shm);
#ifdef HAVE_WAYLAND_VIEWPORTER
        if (g.vp)      wp_viewporter_destroy(g.vp);
#endif
        wl_event_queue_destroy(queue);
        return;
    }

    // Child surface + subsurface under GTK's surface.
    struct wl_surface* child = wl_compositor_create_surface(g.comp);
    struct wl_subsurface* sub =
        wl_subcompositor_get_subsurface(g.subcomp, child, parent);
    if (!child || !sub) {
        if (sub)   wl_subsurface_destroy(sub);
        if (child) wl_surface_destroy(child);
        wl_compositor_destroy(g.comp);
        wl_subcompositor_destroy(g.subcomp);
        wl_shm_destroy(g.shm);
#ifdef HAVE_WAYLAND_VIEWPORTER
        if (g.vp) wp_viewporter_destroy(g.vp);
#endif
        wl_event_queue_destroy(queue);
        return;
    }
    // Desync so our commits take effect without a parent commit; drop the input
    // region so GTK keeps handling pointer/keyboard.
    wl_subsurface_set_desync(sub);
    struct wl_region* empty = wl_compositor_create_region(g.comp);
    wl_surface_set_input_region(child, empty);
    wl_region_destroy(empty);
    wl_surface_commit(child);

    // Tag the child surface BT.2020 PQ. If the compositor refuses, abandon the
    // HDR path (fall back to the wx 8-bit software path).
    if (!WaylandSetWlSurfaceHdrPq(child,
            static_cast<float>(OPTION(kDispHDRReferenceWhite)),
            static_cast<float>(OPTION(kDispHDRPeakBrightness)))) {
        wl_subsurface_destroy(sub);
        wl_surface_destroy(child);
        wl_compositor_destroy(g.comp);
        wl_subcompositor_destroy(g.subcomp);
        wl_shm_destroy(g.shm);
#ifdef HAVE_WAYLAND_VIEWPORTER
        if (g.vp) wp_viewporter_destroy(g.vp);
#endif
        wl_event_queue_destroy(queue);
        return;
    }

    wl_display_        = dpy;
    wl_queue_          = queue;
    wl_parent_surface_ = parent;
    wl_compositor_     = g.comp;
    wl_subcompositor_  = g.subcomp;
    wl_shm_            = g.shm;
    wl_child_surface_  = child;
    wl_subsurface_     = sub;
    // The outputs it is shown on are where the window is (GameArea::
    // RecheckWindowDisplays()); its enter/leave events come with the private
    // queue's dispatch at each present.
    WaylandTrackSurfaceOutputs(child);
#ifdef HAVE_WAYLAND_VIEWPORTER
    // Optional: when the compositor offers viewporter, scale a source-resolution
    // buffer to the window on its side so we PQ-encode only source pixels per
    // frame instead of the whole window.
    if (g.vp) {
        wl_viewporter_ = g.vp;
        wl_viewport_   = wp_viewporter_get_viewport(g.vp, child);
    }
#endif
    wl_hdr_ready_      = true;
}

bool WaylandDrawingPanel::EnsureBuffers(int W, int H)
{
    if (wl_pool_ && W == wl_buf_w_ && H == wl_buf_h_)
        return true;

    // Tear down any previous pool/buffers.
    for (int i = 0; i < 2; ++i) {
        if (wl_buffer_[i]) {
            wl_buffer_destroy(static_cast<wl_buffer*>(wl_buffer_[i]));
            wl_buffer_[i] = nullptr;
        }
        wl_buffer_busy_[i] = false;
    }
    if (wl_pool_) {
        wl_shm_pool_destroy(static_cast<wl_shm_pool*>(wl_pool_));
        wl_pool_ = nullptr;
    }
    if (wl_buffer_data_[0] && wl_pool_size_)
        munmap(wl_buffer_data_[0], wl_pool_size_);
    wl_buffer_data_[0] = wl_buffer_data_[1] = nullptr;
    if (wl_pool_fd_ >= 0) { close(wl_pool_fd_); wl_pool_fd_ = -1; }
    wl_pool_size_ = 0;
    wl_buf_w_ = wl_buf_h_ = 0;

    if (W < 1 || H < 1)
        return false;

    const size_t stride = static_cast<size_t>(W) * 4;       // ABGR2101010: 4 B/px
    const size_t one    = stride * static_cast<size_t>(H);
    const size_t total  = one * 2;                          // double-buffered

    int fd = VbamCreateShmFile(total);
    if (fd < 0)
        return false;
    void* base = mmap(nullptr, total, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (base == MAP_FAILED) {
        close(fd);
        return false;
    }
    struct wl_shm_pool* pool = wl_shm_create_pool(
        static_cast<wl_shm*>(wl_shm_), fd, static_cast<int32_t>(total));
    if (!pool) {
        munmap(base, total);
        close(fd);
        return false;
    }
    for (int i = 0; i < 2; ++i) {
        struct wl_buffer* b = wl_shm_pool_create_buffer(
            pool, static_cast<int32_t>(i * one), W, H,
            static_cast<int32_t>(stride), WL_SHM_FORMAT_ABGR2101010);
        if (!b) {
            if (i == 1 && wl_buffer_[0]) {
                wl_buffer_destroy(static_cast<wl_buffer*>(wl_buffer_[0]));
                wl_buffer_[0] = nullptr;
            }
            wl_shm_pool_destroy(pool);
            munmap(base, total);
            close(fd);
            return false;
        }
        wl_buffer_add_listener(b, &kVbamWlBufferListener, this);
        wl_buffer_[i]      = b;
        wl_buffer_data_[i] = static_cast<uint8_t*>(base) + i * one;
        wl_buffer_busy_[i] = false;
    }
    wl_pool_      = pool;
    wl_pool_fd_   = fd;
    wl_pool_size_ = total;
    wl_buf_w_     = W;
    wl_buf_h_     = H;
    return true;
}

int WaylandDrawingPanel::AcquireBuffer()
{
    for (int i = 0; i < 2; ++i)
        if (!wl_buffer_busy_[i])
            return i;
    return -1;
}

bool WaylandDrawingPanel::PresentHdr()
{
    struct wl_display* dpy = static_cast<wl_display*>(wl_display_);

    int W = 1, H = 1;
    GetClientSize(&W, &H);
    if (W < 1) W = 1;
    if (H < 1) H = 1;

    // Source: 32-bit RGBA8 todraw (R in the low byte) with a 1px filter border;
    // skip the top border row, like the GL/Vulkan/Quartz HDR paths.
    const int sw     = static_cast<int>(std::ceil(width * scale));
    const int sh     = static_cast<int>(std::ceil(height * scale));
    const int rowlen = static_cast<int>(std::ceil((width + 1) * scale));
    const uint8_t* srcb = todraw + static_cast<size_t>(rowlen) * 4;

#ifdef HAVE_WAYLAND_VIEWPORTER
    // Fast path: encode the source-resolution frame and let the compositor scale
    // it to the window via the viewport, so the per-frame PQ encode is only
    // sw*sh pixels (and the buffer is reallocated only when the source size
    // changes, not on every window resize).
    const bool use_vp = (wl_viewport_ != nullptr) && sw > 0 && sh > 0;
#else
    const bool use_vp = false;
#endif

    const int bufW = use_vp ? sw : W;
    const int bufH = use_vp ? sh : H;
    if (!EnsureBuffers(bufW, bufH))
        return false;

    // Harvest any pending buffer-release events on our private queue so the busy
    // flags are current (GTK's main loop reads the socket; we only dispatch our
    // queue, never GTK's).
    wl_display_dispatch_queue_pending(dpy, static_cast<wl_event_queue*>(wl_queue_));

    int idx = AcquireBuffer();
    if (idx < 0)
        return true;  // both buffers still held; keep showing the last frame

    if (use_vp) {
        // No CPU scaling: PQ10-encode source pixels straight into the
        // source-sized buffer (ABGR2101010 == EncodePQ10's A2B10G10R10 output).
        hdr::EncodePQ10(srcb, rowlen * 4, sw, sh,
                        reinterpret_cast<uint32_t*>(wl_buffer_data_[idx]), sw * 4);
    } else {
        // Fallback (no viewporter): nearest-scale to the client size, then
        // encode the window-sized result.
        const uint32_t* src = reinterpret_cast<const uint32_t*>(srcb);
        wl_scaled_.resize(static_cast<size_t>(W) * H * 4);
        uint32_t* scaled = reinterpret_cast<uint32_t*>(wl_scaled_.data());
        for (int y = 0; y < H; ++y) {
            const int sy = (sh == H) ? y : (sh > 0 ? y * sh / H : 0);
            const uint32_t* srow = src + static_cast<size_t>(sy) * rowlen;
            uint32_t* drow = scaled + static_cast<size_t>(y) * W;
            for (int x = 0; x < W; ++x) {
                const int sx = (sw == W) ? x : (sw > 0 ? x * sw / W : 0);
                drow[x] = srow[sx];
            }
        }
        hdr::EncodePQ10(wl_scaled_.data(), W * 4, W, H,
                        reinterpret_cast<uint32_t*>(wl_buffer_data_[idx]), W * 4);
    }

    // Keep the subsurface positioned over the panel (toplevel-relative, like the
    // Vulkan path), then attach + present.
    GtkWidget* widget   = GetWindow()->GetHandle();
    GtkWidget* toplevel = gtk_widget_get_toplevel(widget);
    int px = 0, py = 0;
    gtk_widget_translate_coordinates(widget, toplevel, 0, 0, &px, &py);
    wl_subsurface_set_position(static_cast<wl_subsurface*>(wl_subsurface_), px, py);

#ifdef HAVE_WAYLAND_VIEWPORTER
    // Scale the source-sized buffer to the current window size (re-issued only
    // when it changes).
    if (use_vp && (W != wl_vp_dst_w_ || H != wl_vp_dst_h_)) {
        wp_viewport_set_destination(static_cast<wp_viewport*>(wl_viewport_), W, H);
        wl_vp_dst_w_ = W;
        wl_vp_dst_h_ = H;
    }
#endif

    wl_surface* child = static_cast<wl_surface*>(wl_child_surface_);
    wl_surface_attach(child, static_cast<wl_buffer*>(wl_buffer_[idx]), 0, 0);
    // Our wl_surface comes from a v1 wl_compositor, which predates
    // wl_surface_damage_buffer (v4); use the v1 wl_surface_damage with the
    // "whole surface" sentinel, which damages everything in any coordinate space
    // (with or without a viewport). (Calling the v4 request on a v1 surface is a
    // protocol error that drops the whole Wayland connection.)
    wl_surface_damage(child, 0, 0, INT32_MAX, INT32_MAX);
    wl_surface_commit(child);
    wl_buffer_busy_[idx] = true;
    wl_mapped_ = true;
    wl_display_flush(dpy);
    return true;
}

void WaylandDrawingPanel::DrawImage(wxWindowDC& dc, wxImage* im)
{
    const bool active =
        wl_hdr_ready_ && HdrActive() && panel_color_depth_ == 32 && todraw;
    if (active && PresentHdr())
        return;

    // Not HDR (or present failed): hide our subsurface so the wx path shows
    // through, then draw the ordinary 8-bit image.
    if (wl_mapped_ && wl_child_surface_) {
        wl_surface* child = static_cast<wl_surface*>(wl_child_surface_);
        wl_surface_attach(child, nullptr, 0, 0);
        wl_surface_commit(child);
        wl_mapped_ = false;
        if (wl_display_)
            wl_display_flush(static_cast<wl_display*>(wl_display_));
    }
    BasicDrawingPanel::DrawImage(dc, im);
}

void WaylandDrawingPanel::Teardown()
{
    if (wl_child_surface_)
        WaylandClearWlSurfaceColor(static_cast<wl_surface*>(wl_child_surface_));
    for (int i = 0; i < 2; ++i)
        if (wl_buffer_[i]) {
            wl_buffer_destroy(static_cast<wl_buffer*>(wl_buffer_[i]));
            wl_buffer_[i] = nullptr;
        }
    if (wl_pool_) {
        wl_shm_pool_destroy(static_cast<wl_shm_pool*>(wl_pool_));
        wl_pool_ = nullptr;
    }
    if (wl_buffer_data_[0] && wl_pool_size_)
        munmap(wl_buffer_data_[0], wl_pool_size_);
    wl_buffer_data_[0] = wl_buffer_data_[1] = nullptr;
    if (wl_pool_fd_ >= 0) { close(wl_pool_fd_); wl_pool_fd_ = -1; }
#ifdef HAVE_WAYLAND_VIEWPORTER
    if (wl_viewport_) {
        wp_viewport_destroy(static_cast<wp_viewport*>(wl_viewport_));
        wl_viewport_ = nullptr;
    }
    if (wl_viewporter_) {
        wp_viewporter_destroy(static_cast<wp_viewporter*>(wl_viewporter_));
        wl_viewporter_ = nullptr;
    }
#endif
    if (wl_subsurface_) {
        wl_subsurface_destroy(static_cast<wl_subsurface*>(wl_subsurface_));
        wl_subsurface_ = nullptr;
    }
    if (wl_child_surface_) {
        WaylandUntrackSurfaceOutputs(static_cast<wl_surface*>(wl_child_surface_));
        wl_surface_destroy(static_cast<wl_surface*>(wl_child_surface_));
        wl_child_surface_ = nullptr;
    }
    if (wl_shm_) {
        wl_shm_destroy(static_cast<wl_shm*>(wl_shm_));
        wl_shm_ = nullptr;
    }
    if (wl_subcompositor_) {
        wl_subcompositor_destroy(static_cast<wl_subcompositor*>(wl_subcompositor_));
        wl_subcompositor_ = nullptr;
    }
    if (wl_compositor_) {
        wl_compositor_destroy(static_cast<wl_compositor*>(wl_compositor_));
        wl_compositor_ = nullptr;
    }
    if (wl_queue_) {
        wl_event_queue_destroy(static_cast<wl_event_queue*>(wl_queue_));
        wl_queue_ = nullptr;
    }
    wl_hdr_ready_ = false;
    wl_mapped_    = false;
}
#endif  // HAVE_WAYLAND_SUPPORT

#if defined(HAVE_EGL) && defined(HAVE_WAYLAND_SUPPORT)
// Declare the content luminance envelope on a BT.2020 PQ EGL surface; shared
// by the OpenGL panel and the OpenGL ES one (gles-panel.cpp), so outside the
// desktop OpenGL section.
void VbamSetEglHdrMetadata(void* egl_display, void* egl_surface)
{
    // A bare PQ surface is assumed to carry PQ's full 0..10000-nit range, so
    // the compositor tone-maps that phantom range down to the display and
    // squashes our real highlights -- which only reach peak_nits -- back near
    // reference white, making the luminance settings invisible. The NVIDIA driver carries
    // this via the SMPTE 2086 / CTA-861.3 EGL metadata extensions; mirrors the
    // Wayland wp_color_manager_v1, Vulkan vkSetHdrMetadataEXT and D3D12 paths.
#if defined(EGL_EXT_surface_SMPTE2086_metadata) && \
    defined(EGL_EXT_surface_CTA861_3_metadata)
    EGLDisplay dpy = static_cast<EGLDisplay>(egl_display);
    EGLSurface surf = static_cast<EGLSurface>(egl_surface);
    {
        const char* surf_exts = eglQueryString(dpy, EGL_EXTENSIONS);
        const bool have_smpte2086 = surf_exts &&
            strstr(surf_exts, "EGL_EXT_surface_SMPTE2086_metadata");
        const bool have_cta861_3 = surf_exts &&
            strstr(surf_exts, "EGL_EXT_surface_CTA861_3_metadata");

        const int peak_nits = static_cast<int>(OPTION(kDispHDRPeakBrightness));
        const int ref_nits  = static_cast<int>(OPTION(kDispHDRReferenceWhite));
        // All metadata values are passed as integers scaled by
        // EGL_METADATA_SCALING_EXT (chromaticities in [0,1], luminance in cd/m²).
        const int S = EGL_METADATA_SCALING_EXT;
        auto attr = [&](EGLint a, EGLint v) {
            eglSurfaceAttrib(dpy, surf, a, v);
        };

        if (have_smpte2086) {
            // BT.2020 primaries + D65 white, matching the PQ color space.
            attr(EGL_SMPTE2086_DISPLAY_PRIMARY_RX_EXT, (EGLint)(0.708f * S));
            attr(EGL_SMPTE2086_DISPLAY_PRIMARY_RY_EXT, (EGLint)(0.292f * S));
            attr(EGL_SMPTE2086_DISPLAY_PRIMARY_GX_EXT, (EGLint)(0.170f * S));
            attr(EGL_SMPTE2086_DISPLAY_PRIMARY_GY_EXT, (EGLint)(0.797f * S));
            attr(EGL_SMPTE2086_DISPLAY_PRIMARY_BX_EXT, (EGLint)(0.131f * S));
            attr(EGL_SMPTE2086_DISPLAY_PRIMARY_BY_EXT, (EGLint)(0.046f * S));
            attr(EGL_SMPTE2086_WHITE_POINT_X_EXT,      (EGLint)(0.3127f * S));
            attr(EGL_SMPTE2086_WHITE_POINT_Y_EXT,      (EGLint)(0.3290f * S));
            attr(EGL_SMPTE2086_MAX_LUMINANCE_EXT,      peak_nits * S);
            attr(EGL_SMPTE2086_MIN_LUMINANCE_EXT,      0);
        }
        if (have_cta861_3) {
            attr(EGL_CTA861_3_MAX_CONTENT_LIGHT_LEVEL_EXT, peak_nits * S);
            // Frame-average light level must not exceed peak.
            attr(EGL_CTA861_3_MAX_FRAME_AVERAGE_LEVEL_EXT,
                 std::min(ref_nits, peak_nits) * S);
        }
        if (!have_smpte2086 && !have_cta861_3)
            wxLogDebug(wxT("HDR: no EGL HDR metadata extension; luminance hints "
                           "not signaled to compositor."));
    }
#else
    (void)egl_display;
    (void)egl_surface;
#endif
}
#endif  // HAVE_EGL && HAVE_WAYLAND_SUPPORT

#ifdef VBAM_WX_EGL_CANVAS
// wxGLCanvasEGL::InitConfig() returns a new EGLConfig* (or null) on wx 3.2 and
// an EGLConfig on 3.3: whether it found one, freeing what it returned.
static inline bool VbamEglConfigFound(EGLConfig* c) {
    const bool found = c != nullptr;
    delete c;
    return found;
}
static inline bool VbamEglConfigFound(EGLConfig c) { return c != nullptr; }

wxGLAttributes VbamEglCanvasAttributes(int renderable, bool deep)
{
    // min_bits 8 asks for a colour buffer of 24 bits or more rather than 8
    // bits per colour: eglChooseConfig() sorts the configs with the most colour
    // bits first when colour sizes are given, which picked a 10-bit one, and
    // the smallest colour buffer first otherwise. 0: wx's default.
    auto make = [renderable](int min_bits) {
        wxGLAttributes attrs;
        attrs.PlatformDefaults().RGBA().DoubleBuffer();
        attrs.AddAttribBits(EGL_RENDERABLE_TYPE, renderable);
        if (min_bits == 10)
            attrs.MinRGBA(10, 10, 10, 2);
        else if (min_bits == 8)
            attrs.BufferSize(24);
        attrs.EndList();
        return attrs;
    };

    // InitConfig() matches as the canvas will, without its assertion when
    // nothing does, so ask for each only where the display has one.
    for (const int min_bits : { 10, 8 }) {
        if (min_bits == 10 && !deep)
            continue;
        wxGLAttributes attrs = make(min_bits);
        if (VbamEglConfigFound(wxGLCanvasEGL::InitConfig(attrs)))
            return attrs;
    }
    return make(0);
}
#endif  // VBAM_WX_EGL_CANVAS

#ifndef NO_OGL
// following 3 for vsync
#ifdef __WXMAC__
#include <OpenGL/OpenGL.h>
#endif
#ifdef __WXGTK__ // should actually check for X11, but GTK implies X11
#ifndef Status
#define Status int
#endif
#include <GL/glx.h>
#endif
#ifdef __WXMSW__
#include <GL/gl.h>
#include <GL/glext.h>

// Cached GL context to avoid AMD driver crash on context deletion
// We cache one context and try to reuse it with new canvases
static wxGLContext* g_cachedGLContext = nullptr;

// Try to reuse cached context with a new canvas
// Returns the reused context if successful, nullptr otherwise
static wxGLContext* TryReuseCachedGLContext(wxGLCanvas* canvas)
{
    if (!g_cachedGLContext)
        return nullptr;

    // Try to make the cached context current on the new canvas
    // This will succeed if the pixel formats are compatible
    if (canvas->SetCurrent(*g_cachedGLContext)) {
        wxGLContext* reused = g_cachedGLContext;
        g_cachedGLContext = nullptr;
        return reused;
    }

    // Pixel format incompatible - can't reuse
    // Leave cached context for potential future reuse or leak it
    return nullptr;
}

// Cache context for reuse instead of deleting it
// This avoids AMD driver crashes during context deletion
static void CacheGLContext(wxGLContext* ctx)
{
    if (!ctx)
        return;

    // Release context from current thread
    wglMakeCurrent(NULL, NULL);

    // If we already have a cached context, we have to leak the old one
    // (deleting it could crash on AMD drivers)
    // This should be rare - typically only one context at a time
    g_cachedGLContext = ctx;
}
#endif

// This is supposed to be the default, but DOUBLEBUFFER doesn't seem to be
// turned on by default for wxGTK.
static int glopts[] = {
    WX_GL_RGBA, WX_GL_DOUBLEBUFFER, 0
};

// 10-bit (deep color) visual, required for an HDR / BT.2020 PQ surface.
static int glopts_hdr[] = {
    WX_GL_RGBA, WX_GL_DOUBLEBUFFER,
    WX_GL_MIN_RED, 10, WX_GL_MIN_GREEN, 10, WX_GL_MIN_BLUE, 10, WX_GL_MIN_ALPHA, 2,
    0
};

// Depth of the X11 screen the app is running on, or 0 when not on X11 (e.g.
// Wayland). A depth >= 30 means the root is a 10-bit "deep color" screen.
static int X11RootDepth() {
#if defined(__WXGTK__)
    GdkDisplay* gdk_dpy = gdk_display_get_default();
    if (!gdk_dpy || !GDK_IS_X11_DISPLAY(gdk_dpy))
        return 0;
    Display* dpy = GDK_DISPLAY_XDISPLAY(gdk_dpy);
    if (!dpy)
        return 0;
    return DefaultDepth(dpy, DefaultScreen(dpy));
#else
    return 0;
#endif
}

// Choose the GL pixel-format attributes for a new canvas. A 10-bit visual is
// only useful where we can actually present HDR (Wayland EGL today), so request
// it solely in that case to avoid disturbing the ordinary 8-bit path.
static int* SelectGlOpts() {
#ifdef HAVE_WAYLAND_EGL
    if (hdr::HdrAvailable() && OPTION(kDispHDR) && IsWayland())
        return glopts_hdr;
#endif
    // 10-bit "deep color" SDR visual (X11). The option is a preference that may
    // be on without 10-bit support, so gate on actual availability here.
    if (hdr::DeepColor10Available() && OPTION(kDispDeepColor))
        return glopts_hdr;
    // On a 10-bit (depth-30) X screen the GL canvas visual must match the
    // screen depth: wx's default FBConfig pick is an 8-bit (depth-24) visual,
    // and a depth-24 GL window composited onto a depth-30 root renders with a
    // heavy red/magenta cast. Request the native 10-bit visual regardless of
    // the deep-color option (which only controls the GL_RGB10_A2 upload
    // precision); without a matching 10-bit FBConfig there is nothing better
    // to pick, so fall through to the ordinary 8-bit attributes.
    if (X11RootDepth() >= 30 && hdr::DeepColor10Available())
        return glopts_hdr;
    return glopts;
}

bool GLDrawingPanel::SetContext()
{
#ifdef __WXMSW__
    // On Windows, verify the window handle is still valid before GL operations.
    // This prevents crashes in GL drivers when the window is being destroyed.
    HWND hwnd = GetHWND();
    if (!hwnd || !::IsWindow(hwnd)) {
        return false;
    }
#endif

#ifndef wxGL_IMPLICIT_CONTEXT
    // Check if the current context is valid
    if (!ctx
#if wxCHECK_VERSION(3, 1, 0)
        || !ctx->IsOK()
#endif
        )
    {
        // Cache the old context on Windows (deleting can crash AMD drivers)
#ifdef __WXMSW__
        CacheGLContext(ctx);
#else
        delete ctx;
#endif
        ctx = NULL;

        // Try to reuse cached context first (Windows only)
#ifdef __WXMSW__
        ctx = TryReuseCachedGLContext(this);
#endif
        // Create a new context if we couldn't reuse one
        if (!ctx) {
            ctx = new wxGLContext(this);
        }
        DrawingPanelInit();
    }
    return wxGLCanvas::SetCurrent(*ctx);
#else
    return wxGLContext::SetCurrent(*this);
#endif
}
        
GLDrawingPanel::GLDrawingPanel(wxWindow* parent, int _width, int _height)
        : DrawingPanelBase(_width, _height)
#ifdef VBAM_WX_EGL_CANVAS
        // The same choice as SelectGlOpts(), in EGL terms (see
        // VbamEglCanvasAttributes()): the legacy list gets an RGB565 surface
        // there, and a 10-bit request that matches nothing asserts.
        , wxGLCanvas(parent,
                     VbamEglCanvasAttributes(EGL_OPENGL_BIT, SelectGlOpts() == glopts_hdr),
                     wxID_ANY, wxPoint(0, 0), parent->GetClientSize(),
                     wxFULL_REPAINT_ON_RESIZE | wxWANTS_CHARS)
#else
        , wxglc(parent, wxID_ANY, SelectGlOpts(), wxPoint(0, 0), parent->GetClientSize(),
                wxFULL_REPAINT_ON_RESIZE | wxWANTS_CHARS)
#endif
{
    widgets::RequestHighResolutionOpenGlSurfaceForWindow(this);
    SetContext();
}
        
GLDrawingPanel::~GLDrawingPanel()
{
    DestroyHdrSurface();

    // Skip GL cleanup entirely on Windows when caching context
    // The resources will be reused or cleaned up when the context is eventually deleted
#ifdef __WXMSW__
    #ifndef wxGL_IMPLICIT_CONTEXT
    // Cache context on Windows for reuse (deleting can crash AMD drivers)
    // Skip glDeleteLists/glDeleteTextures as they may cause heap corruption
    // when the window is being destroyed
    CacheGLContext(ctx);
    ctx = nullptr;  // Prevent base class from trying to use it
    #endif
#else
    // Clean up GL resources if we have a valid context
    // Don't call SetContext() here as it might try to recreate the context
    // on a half-destroyed window, causing driver crashes
#ifndef wxGL_IMPLICIT_CONTEXT
    if (did_init && ctx) {
        // Try to make the context current for cleanup, but don't recreate it
#if wxCHECK_VERSION(3, 1, 0)
        if (ctx->IsOK()) {
#endif
            if (wxGLCanvas::SetCurrent(*ctx)) {
                glDeleteLists(vlist, 1);
                glDeleteTextures(1, &texid);
            }
#if wxCHECK_VERSION(3, 1, 0)
        }
#endif
    }
    delete ctx;
#else
    // With implicit context, just try to clean up if initialized
    if (did_init) {
        glDeleteLists(vlist, 1);
        glDeleteTextures(1, &texid);
    }
#endif
#endif
}
        
void GLDrawingPanel::DrawingPanelInit()
{
    // No usable GL context (creation or MakeCurrent failed) -> flag so GameArea
    // falls back to the next renderer in the priority list. We return before the
    // base init, so did_init stays false and the destructor's GL cleanup (guarded
    // by did_init) is correctly skipped -- texid/vlist were never generated.
    if (!SetContext()) {
        init_failed_ = true;
        return;
    }

    DrawingPanelBase::DrawingPanelInit();

    AdjustViewport();
            
    const bool bilinear = OPTION(kDispBilinear);
            
    // taken from GTK front end almost verbatim
    glDisable(GL_CULL_FACE);
    glEnable(GL_TEXTURE_2D);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, 1.0, 1.0, 0.0, 0.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    vlist = glGenLists(1);
    glNewList(vlist, GL_COMPILE);
    glBegin(GL_TRIANGLE_STRIP);
    glTexCoord2f(0.0, 0.0);
    glVertex3i(0, 0, 0);
    glTexCoord2f(1.0, 0.0);
    glVertex3i(1, 0, 0);
    glTexCoord2f(0.0, 1.0);
    glVertex3i(0, 1, 0);
    glTexCoord2f(1.0, 1.0);
    glVertex3i(1, 1, 0);
    glEnd();
    glEndList();
    glGenTextures(1, &texid);
    glBindTexture(GL_TEXTURE_2D, texid);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER,
                    bilinear ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                    bilinear ? GL_LINEAR : GL_NEAREST);
            
#define int_fmt out_16 ? GL_RGB5 : GL_RGB
#define tex_fmt out_8  ? GL_RGB : \
    out_16 ? GL_BGRA : \
    out_24 ? GL_RGB : GL_RGBA, \
    out_8 ? GL_UNSIGNED_BYTE_3_3_2 : \
    out_16 ? GL_UNSIGNED_SHORT_1_5_5_5_REV : GL_UNSIGNED_BYTE
#if 0
    texsize = width > height ? width : height;
    texsize = std::ceil(texsize * scale);
    // texsize = 1 << ffs(texsize);
    texsize = texsize | (texsize >> 1);
    texsize = texsize | (texsize >> 2);
    texsize = texsize | (texsize >> 4);
    texsize = texsize | (texsize >> 8);
    texsize = (texsize >> 1) + 1;
    glTexImage2D(GL_TEXTURE_2D, 0, int_fmt, texsize, texsize, 0, tex_fmt, NULL);
#else
    // but really, most cards support non-p2 and rect
    // if not, use cairo or wx renderer
    glTexImage2D(GL_TEXTURE_2D, 0, int_fmt, std::ceil(width * scale), std::ceil(height * scale), 0, tex_fmt, NULL);
#endif
    glClearColor(0.0, 0.0, 0.0, 1.0);

    // Record whether we actually got a >=10-bit visual, so the deep-color
    // option can tell if it took effect (legacy GL: GL_RED_BITS is valid).
    {
        GLint red_bits = 8;
        glGetIntegerv(GL_RED_BITS, &red_bits);
        gl_deep_color_ = OPTION(kDispDeepColor) && red_bits >= 10;
    }

    // non-portable vsync code
#if defined(__WXGTK__)
#ifndef NO_WAYLAND
    if (IsWayland()) {
#ifdef HAVE_EGL
        if (OPTION(kPrefVsync))
            wxLogDebug(_("Enabling EGL VSync."));
        else
            wxLogDebug(_("Disabling EGL VSync."));
                
        eglSwapInterval(0, OPTION(kPrefVsync));
#endif
    }
    else {
#endif
        if (OPTION(kPrefVsync))
            wxLogDebug(_("Enabling GLX VSync."));
        else
            wxLogDebug(_("Disabling GLX VSync."));
                
        static PFNGLXSWAPINTERVALEXTPROC glXSwapIntervalEXT = NULL;
        static PFNGLXSWAPINTERVALSGIPROC glXSwapIntervalSGI = NULL;
        static PFNGLXSWAPINTERVALMESAPROC glXSwapIntervalMESA = NULL;

        auto display        = GetX11Display();
        auto default_screen = DefaultScreen(display);
                
        char* glxQuery = (char*)glXQueryExtensionsString(display, default_screen);
                
        if (strstr(glxQuery, "GLX_EXT_swap_control") != NULL)
        {
            glXSwapIntervalEXT = reinterpret_cast<PFNGLXSWAPINTERVALEXTPROC>(glXGetProcAddress((const GLubyte*)"glXSwapIntervalEXT"));
            if (glXSwapIntervalEXT)
                glXSwapIntervalEXT(glXGetCurrentDisplay(),
                                    glXGetCurrentDrawable(), OPTION(kPrefVsync));
            else
                wxLogError(_("Failed to set glXSwapIntervalEXT"));
        }
        if (strstr(glxQuery, "GLX_SGI_swap_control") != NULL)
        {
            glXSwapIntervalSGI = reinterpret_cast<PFNGLXSWAPINTERVALSGIPROC>(glXGetProcAddress((const GLubyte*)("glXSwapIntervalSGI")));
                    
            if (glXSwapIntervalSGI)
                glXSwapIntervalSGI(OPTION(kPrefVsync));
            else
                wxLogError(_("Failed to set glXSwapIntervalSGI"));
        }
        if (strstr(glxQuery, "GLX_MESA_swap_control") != NULL)
        {
            glXSwapIntervalMESA = reinterpret_cast<PFNGLXSWAPINTERVALMESAPROC>(glXGetProcAddress((const GLubyte*)("glXSwapIntervalMESA")));
                    
            if (glXSwapIntervalMESA)
                glXSwapIntervalMESA(OPTION(kPrefVsync));
            else
                wxLogError(_("Failed to set glXSwapIntervalMESA"));
        }
#ifndef NO_WAYLAND
    }
#endif
#elif defined(__WXMSW__)
    typedef const char* (*wglext)();
    wglext wglGetExtensionsStringEXT = reinterpret_cast<wglext>(reinterpret_cast<void*>(wglGetProcAddress("wglGetExtensionsStringEXT")));
    if (wglGetExtensionsStringEXT == NULL) {
        wxLogError(_("No support for wglGetExtensionsStringEXT"));
    }
    else if (strstr(wglGetExtensionsStringEXT(), "WGL_EXT_swap_control") == 0) {
        wxLogError(_("No support for WGL_EXT_swap_control"));
    }
            
    typedef BOOL (__stdcall *PFNWGLSWAPINTERVALEXTPROC)(BOOL);
    static PFNWGLSWAPINTERVALEXTPROC wglSwapIntervalEXT = NULL;
    wglSwapIntervalEXT = reinterpret_cast<PFNWGLSWAPINTERVALEXTPROC>(reinterpret_cast<void*>(wglGetProcAddress("wglSwapIntervalEXT")));
    if (wglSwapIntervalEXT)
        wglSwapIntervalEXT(OPTION(kPrefVsync));
    else
        wxLogError(_("Failed to set wglSwapIntervalEXT"));
#elif defined(__WXMAC__)
    int swap_interval = OPTION(kPrefVsync) ? 1 : 0;
    CGLContextObj cgl_context = CGLGetCurrentContext();
    CGLSetParameter(cgl_context, kCGLCPSwapInterval, &swap_interval);
#else
    systemScreenMessage(_("No VSYNC available on this platform"));
#endif

    SetupHdrSurface();
}

bool GLDrawingPanel::SupportsHdr() const
{
    // True HDR presentation requires a compositor color-management path, which
    // on Linux means Wayland. X11/GLX has no way to signal an HDR surface.
    //
    // Two routes signal BT.2020 PQ to the compositor:
    //  - the wp_color_manager_v1 protocol (KWin etc.), which tags our existing
    //    EGL surface -- the general, driver-independent path (works on Mesa); or
    //  - EGL_EXT_gl_colorspace_bt2020_pq, exposed only by the NVIDIA driver.
    // Probe both here so HDR is advertised only when one can actually present
    // it, rather than enabling HDR and failing later at draw time.
#ifdef HAVE_WAYLAND_EGL
    return IsWayland() && (WaylandHdrPqSupported() || HdrEglColorspaceAvailable());
#else
    return false;
#endif
}

bool GLDrawingPanel::HdrEglColorspaceAvailable() const
{
#ifdef HAVE_WAYLAND_EGL
    EGLDisplay dpy = GetEGLDisplay();
    if (dpy == EGL_NO_DISPLAY)
        return false;
    const char* exts = eglQueryString(dpy, EGL_EXTENSIONS);
    return exts && strstr(exts, "EGL_EXT_gl_colorspace_bt2020_pq");
#else
    return false;
#endif
}

#ifdef HAVE_WAYLAND_EGL
// wxGLCanvasEGL::GetEGLConfig() returns EGLConfig* on wx 3.2 but EGLConfig on
// wx 3.3; normalize both to a single EGLConfig value.
static inline EGLConfig VbamEglConfig(EGLConfig* c) { return c ? *c : nullptr; }
static inline EGLConfig VbamEglConfig(EGLConfig c) { return c; }
#endif

void GLDrawingPanel::SetupHdrSurface()
{
    DestroyHdrSurface();

#ifdef HAVE_WAYLAND_EGL
    if (!HdrActive() || !IsWayland())
        return;

    // Preferred, driver-independent path: keep rendering PQ-encoded 10-bit
    // content into the ordinary EGL surface and tag that surface as BT.2020 PQ
    // via wp_color_manager_v1. No dedicated PQ EGL surface is involved, so
    // hdr_egl_surface_ stays null and DrawArea() presents through SwapBuffers().
    if (WaylandHdrPqSupported()) {
        if (WaylandSetSurfaceHdrPq(this,
                static_cast<float>(OPTION(kDispHDRReferenceWhite)),
                static_cast<float>(OPTION(kDispHDRPeakBrightness)))) {
            wxLogDebug(wxT("HDR: tagged surface BT.2020 PQ via wp_color_manager_v1."));
            return;
        }
        // Tagging failed unexpectedly; fall through to the EGL extension path.
    }

    EGLDisplay dpy = GetEGLDisplay();
    EGLConfig  cfg = VbamEglConfig(GetEGLConfig());
    if (dpy == EGL_NO_DISPLAY || !cfg || !m_wlEGLWindow) {
        wxLogDebug(wxT("HDR: no EGL display/config/window; falling back to SDR."));
        hdr_encoding_ = hdr::Encoding::kNone;
        return;
    }

    // Already vetted by SupportsHdr() before HDR was enabled; this is a
    // defensive guard, so log at debug level rather than popping a dialog.
    if (!HdrEglColorspaceAvailable()) {
        wxLogDebug(wxT("HDR: EGL_EXT_gl_colorspace_bt2020_pq unavailable; "
                       "falling back to SDR."));
        hdr_encoding_ = hdr::Encoding::kNone;
        return;
    }

    const EGLint attribs[] = {
        EGL_GL_COLORSPACE, EGL_GL_COLORSPACE_BT2020_PQ_EXT, EGL_NONE
    };
    EGLSurface surf = eglCreateWindowSurface(
        dpy, cfg, reinterpret_cast<EGLNativeWindowType>(m_wlEGLWindow), attribs);
    if (surf == EGL_NO_SURFACE) {
        wxLogError(_("HDR: failed to create BT.2020 PQ surface; "
                     "falling back to SDR."));
        hdr_encoding_ = hdr::Encoding::kNone;
        return;
    }
    hdr_egl_surface_ = surf;
    wxLogDebug(wxT("HDR: created BT.2020 PQ EGL surface."));

    VbamSetEglHdrMetadata(dpy, surf);
#endif
}

void GLDrawingPanel::DestroyHdrSurface()
{
#ifdef HAVE_WAYLAND_EGL
    // Drop any wp_color_manager_v1 tag on our wl_surface (no-op if untagged).
    WaylandClearSurfaceColor(this);

    if (hdr_egl_surface_) {
        EGLDisplay dpy = GetEGLDisplay();
        if (dpy != EGL_NO_DISPLAY)
            eglDestroySurface(dpy, static_cast<EGLSurface>(hdr_egl_surface_));
    }
#endif
    hdr_egl_surface_ = nullptr;
}

void GLDrawingPanel::OnSize(wxSizeEvent& ev)
{
    AdjustViewport();

#ifndef NO_WAYLAND
    // Temporary hack to backport 800d6ed69b from wxWidgets until 3.2.2 is released.
    if (IsWayland())
        MoveWaylandSubsurface(this);
#endif

    ev.Skip();
}
        
void GLDrawingPanel::AdjustViewport()
{
    SetContext();
            
    int x, y;
    widgets::GetRealPixelClientSize(this, &x, &y);
    glViewport(0, 0, x, y);
}
        
void GLDrawingPanel::RefreshGL()
{
    SetContext();
            
    // Rebind any textures or other OpenGL resources here
            
    glBindTexture(GL_TEXTURE_2D, texid);
}
        
void GLDrawingPanel::PaintEv(wxPaintEvent& ev)
{
    (void)ev;
    // Never use wx DC drawing on the NSOpenGLView during paint events.
    // On macOS, any wx DC drawing call (DrawRectangle etc.) on an NSOpenGLView
    // triggers EnsureIsValid() -> wxOSXLockFocus() -> lockFocusIfCanDraw()
    // -> [NSView setNeedsDisplay:YES], causing an infinite repaint loop.
    // DrawArea already handles the !todraw case with glClear, so always
    // go through OpenGL here instead of the base class draw_black_background path.
    // The wxPaintDC is created to acknowledge the paint event but never drawn with.
    wxPaintDC dc(GetWindow());
    DrawArea(dc);
}

void GLDrawingPanel::DrawArea(wxWindowDC& dc)
{
    (void)dc; // unused params
    SetContext();
    RefreshGL();

    if (!did_init)
        DrawingPanelInit();

    // HDR presentation encodes the frame to 10-bit BT.2020 PQ. Two delivery
    // paths share that encoding:
    //  - color-management protocol: render into wx's ordinary surface (already
    //    tagged BT.2020 PQ) and present via SwapBuffers() -- hdr_egl_surface_ is
    //    null;
    //  - NVIDIA EGL_EXT_gl_colorspace_bt2020_pq: present into a dedicated PQ
    //    surface (hdr_egl_surface_). Bind it now, after RefreshGL()/SetContext()
    //    bound wx's surface; texture/viewport bindings are context state and
    //    survive the surface switch since the EGLContext is unchanged.
    const bool hdr     = HdrActive() && panel_color_depth_ == 32;
    VBAM_MAYBE_UNUSED const bool hdr_egl = hdr && hdr_egl_surface_;
#ifdef HAVE_WAYLAND_EGL
    if (hdr_egl)
        eglMakeCurrent(GetEGLDisplay(), static_cast<EGLSurface>(hdr_egl_surface_),
                       static_cast<EGLSurface>(hdr_egl_surface_), eglGetCurrentContext());
#endif

    if (todraw) {
        // Calculate inrb based on panel's color depth, not global systemColorDepth
        int inrb = (panel_color_depth_ == 8) ? 4 : (panel_color_depth_ == 16) ? 2 : (panel_color_depth_ == 24) ? 0 : 1;
        int rowlen = std::ceil((width + inrb) * scale);
        int tex_width = (int)std::ceil(width * scale);
        int tex_height = (int)std::ceil(height * scale);
        int offset = (int)std::ceil(rowlen * (panel_color_depth_ >> 3));
        uint8_t* tex_ptr = todraw + offset;

        if (hdr) {
            // Re-encode the corrected RGBA8 image to 10-bit BT.2020 PQ. The
            // encoder output is tightly packed, so reset the row length.
            int bpp = 0;
            const uint8_t* enc =
                EncodeHdr(tex_ptr, rowlen * 4, tex_width, tex_height, &bpp);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, tex_width);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB10_A2, tex_width, tex_height, 0,
                         GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, enc);
        } else {
            glPixelStorei(GL_UNPACK_ROW_LENGTH, rowlen);
#if wxBYTE_ORDER == wxBIG_ENDIAN
            // FIXME: is this necessary?
            if (panel_color_depth_ == 16)
                glPixelStorei(GL_UNPACK_SWAP_BYTES, GL_TRUE);
#endif
            // 10-bit "deep color" SDR: keep the normal 8-bit upload but ask GL
            // for a 10-bit internal format, so filtering and the framebuffer
            // stay 10-bit and the compositor gets a 10-bit surface (less
            // banding). No tone mapping -- this is still SDR.
            GLint ifmt = int_fmt;
            if (hdr::DeepColor10Available() && OPTION(kDispDeepColor) && panel_color_depth_ == 32)
                ifmt = GL_RGB10_A2;
            glTexImage2D(GL_TEXTURE_2D, 0, ifmt, tex_width, tex_height,
                         0, tex_fmt, tex_ptr);
        }

        glCallList(vlist);
    } else
        glClear(GL_COLOR_BUFFER_BIT);

#ifdef HAVE_WAYLAND_EGL
    if (hdr_egl) {
        eglSwapBuffers(GetEGLDisplay(), static_cast<EGLSurface>(hdr_egl_surface_));
        return;
    }
#endif
    SwapBuffers();
}

// These GL-only helper macros must not leak into the D3D12 code below, which
// uses a local `tex_fmt` variable of its own.
#undef int_fmt
#undef tex_fmt

#endif // GL support

#if defined(__WXMSW__) && !defined(NO_D3D12)
#define DIRECT3D_VERSION 0x0c00
// Simple HLSL shaders embedded as strings
static const char* g_VertexShaderSrc = R"(
    struct VSIn  { float4 pos : POSITION; float2 uv : TEXCOORD0; };
    struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
    VSOut main(VSIn input) { VSOut o; o.pos = input.pos; o.uv = input.uv; return o; }
)";

static const char* g_PixelShaderSrc = R"(
    Texture2D    tex : register(t0);
    SamplerState smp : register(s0);
    struct PSIn { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
    float4 main(PSIn input) : SV_TARGET { return tex.Sample(smp, input.uv); }
)";

// hdr::EncodePQ10() a pixel a thread (DX12DrawingPanel::PrepareHdrEncode): the
// corrected RGBA8 frame to BT.2020 PQ. See hdr.cpp for the transfer and its
// reasoning. `transfer` is hdr::GpuTransfer, byte for byte, then the PQ LUT as
// uints.
static const char* g_HdrEncodeShaderSrc = R"(
    Texture2D<float4>         src      : register(t0);
    ByteAddressBuffer         transfer : register(t1);
    RWTexture2D<unorm float4> dst      : register(u0);
    cbuffer Size : register(b0) { uint width; uint height; };

    static const uint kBayer8[64] = {
         0, 32,  8, 40,  2, 34, 10, 42,
        48, 16, 56, 24, 50, 18, 58, 26,
        12, 44,  4, 36, 14, 46,  6, 38,
        60, 28, 52, 20, 62, 30, 54, 22,
         3, 35, 11, 43,  1, 33,  9, 41,
        51, 19, 59, 27, 49, 17, 57, 25,
        15, 47,  7, 39, 13, 45,  5, 37,
        63, 31, 55, 23, 61, 29, 53, 21,
    };

    // hdr::GpuTransfer's fields, by offset.
    float Lin(uint v)          { return asfloat(transfer.Load(v * 4)); }
    float3 MatrixRow(uint r)   { return asfloat(transfer.Load3(1024 + r * 16)); }
    float3 Luma()              { return asfloat(transfer.Load3(1072)); }
    float Ref()                { return asfloat(transfer.Load(1088)); }
    float Peak()               { return asfloat(transfer.Load(1092)); }
    float Knee()               { return asfloat(transfer.Load(1096)); }
    float ShadowContrast()     { return asfloat(transfer.Load(1100)); }
    float FloorNits()          { return asfloat(transfer.Load(1104)); }
    float RampTop()            { return asfloat(transfer.Load(1108)); }
    uint PqLut(uint i)         { return transfer.Load(1120 + i * 4); }

    float DitherLin(uint v, float d) {
        if (v == 0)
            return 0.0;
        float lo = Lin(v);
        float hi = Lin(min(v + 1, 255));
        return max(0.0, lo + (d - 0.5) * (hi - lo));
    }

    float LumScale(float L, float top_channel) {
        float ref = Ref();
        float knee = Knee();
        float sc = ShadowContrast();

        if (knee >= 1.0 || L <= knee) {
            if (L <= 0.0)
                return ref;
            float pivot = knee > 0.0 ? knee : 1.0;
            float top = ref * pivot;
            float floor_nits = FloorNits();
            if (floor_nits <= 0.0) {
                if (sc != 1.0)
                    return ref * pivot * pow(L / pivot, sc) / L;
                return ref;
            }
            float t = sc != 1.0 ? pow(L / pivot, sc) : L / pivot;
            float ramp = min(1.0, top_channel / RampTop());
            return (floor_nits * ramp + (top - floor_nits) * t) / L;
        }

        float dx = 1.0 - knee;
        float t = (L - knee) / dx;
        float t2 = t * t;
        float t3 = t2 * t;
        float p0 = ref * knee;
        float m0 = ref * dx;
        float h00 = 2.0 * t3 - 3.0 * t2 + 1.0;
        float h10 = t3 - 2.0 * t2 + t;
        float h01 = -2.0 * t3 + 3.0 * t2;
        return (h00 * p0 + h10 * m0 + h01 * Peak()) / L;
    }

    float3 Primaries(float3 v) {
        return float3(dot(MatrixRow(0), v), dot(MatrixRow(1), v), dot(MatrixRow(2), v));
    }

    uint PqCode(float nits) {
        float f = clamp(nits * (4096.0 / 10000.0) + 0.5, 0.0, 4096.0);
        return PqLut((uint)f);
    }

    [numthreads(16, 16, 1)]
    void main(uint3 id : SV_DispatchThreadID) {
        if (id.x >= width || id.y >= height)
            return;
        uint3 c = (uint3)round(src.Load(int3(id.xy, 0)).rgb * 255.0);

        // Dithered linearize, then BT.2020.
        float d = (kBayer8[(id.y & 7) * 8 + (id.x & 7)] + 0.5) * (1.0 / 64.0);
        float3 lin = Primaries(float3(DitherLin(c.r, d), DitherLin(c.g, d), DitherLin(c.b, d)));

        // The scale from the undithered pixel, as PixelScale().
        float3 un = Primaries(float3(Lin(c.r), Lin(c.g), Lin(c.b)));
        float s = LumScale(dot(Luma(), un), max(un.r, max(un.g, un.b)));

        // The codes exactly: a UNORM store of code / 1023 rounds back to the code.
        uint3 code = uint3(PqCode(lin.r * s), PqCode(lin.g * s), PqCode(lin.b * s));
        dst[id.xy] = float4(float3(code) / 1023.0, 1.0);
    }
)";
static_assert(offsetof(hdr::GpuTransfer, m) == 1024 && offsetof(hdr::GpuTransfer, luma) == 1072 &&
              offsetof(hdr::GpuTransfer, ref) == 1088 && offsetof(hdr::GpuTransfer, floor_nits) == 1104 &&
              sizeof(hdr::GpuTransfer) == 1120,
              "g_HdrEncodeShaderSrc reads hdr::GpuTransfer by these offsets");

typedef HRESULT(WINAPI* LPFND3DCompile)(LPCVOID pSrcData, SIZE_T SrcDataSize, LPCSTR pSourceName, const D3D_SHADER_MACRO* pDefines, ID3DInclude* pInclude, LPCSTR pEntrypoint, LPCSTR pTarget, UINT Flags1, UINT Flags2, ID3DBlob** ppCode, ID3DBlob** ppErrorMsgs);
typedef HRESULT(WINAPI* LPFND3D12SerializeRootSignature)(const D3D12_ROOT_SIGNATURE_DESC* pRootSignature, D3D_ROOT_SIGNATURE_VERSION Version, ID3DBlob** ppBlob, ID3DBlob** ppErrorBlob);
typedef HRESULT(WINAPI* LPFNCreateDXGIFactory1)(REFIID riid, void** ppFactory);
typedef HRESULT(WINAPI* LPFND3D12CreateDevice)(IUnknown* pAdapter, D3D_FEATURE_LEVEL MinimumFeatureLevel, REFIID riid, void** ppDevice);
typedef HRESULT(WINAPI* LPFND3D12GetDebugInterface)(REFIID riid, void** ppvDebug);

DX12DrawingPanel::DX12DrawingPanel(wxWindow* parent, int _width, int _height)
    : DrawingPanel(parent, _width, _height)
    , fence_value(0)
    , fence_event(NULL)
    , frame_index(0)
    , rtv_descriptor_size(0)
    , texture_width(0)
    , texture_height(0)
{
    HRESULT hr;
    BOOL using_warp = false;

    memset(delta, 0xff, sizeof(delta));

    // Match what SDL/GL/Metal constructors do:
    if (OPTION(kDispFilter) == config::Filter::kNone &&
        OPTION(kDispIFB) == config::Interframe::kNone) {
        systemColorDepth = (OPTION(kBitDepth) + 1) << 3;
    }

    hD3DCompiler = LoadLibrary(TEXT("d3dcompiler_47.dll"));
    hD3D12 = LoadLibrary(TEXT("d3d12.dll"));
	hDXGI = LoadLibrary(TEXT("dxgi.dll"));

	if (hD3DCompiler == NULL || hD3D12 == NULL || hDXGI == NULL) {
        wxLogError(_("Failed to load D3D12 or D3DCompiler DLLs"));
        return;
    }

    // --- 1. DXGI Factory & Adapter ---
    ComPtr<IDXGIFactory4> factory;
	LPFND3D12CreateDevice CREATEDEVICE = reinterpret_cast<LPFND3D12CreateDevice>(reinterpret_cast<void*>(GetProcAddress(hD3D12, "D3D12CreateDevice")));
    LPFND3D12SerializeRootSignature D3D12SERIALIZEROOTSIGNATURE = reinterpret_cast<LPFND3D12SerializeRootSignature>(reinterpret_cast<void*>(GetProcAddress(hD3D12, "D3D12SerializeRootSignature")));
    LPFND3DCompile D3DCOMPILE = reinterpret_cast<LPFND3DCompile>(reinterpret_cast<void*>(GetProcAddress(hD3DCompiler, "D3DCompile")));
    LPFNCreateDXGIFactory1 CREATEFACTORY = reinterpret_cast<LPFNCreateDXGIFactory1>(reinterpret_cast<void*>(GetProcAddress(hDXGI, "CreateDXGIFactory1")));

#if defined(_DEBUG)
    // Enable the D3D12 debug layer in debug builds
    {
        ComPtr<ID3D12Debug> debug_controller;
        LPFND3D12GetDebugInterface GETDEBUGINTERFACE = reinterpret_cast<LPFND3D12GetDebugInterface>(GetProcAddress(hD3D12, "D3D12GetDebugInterface"));

        if (GETDEBUGINTERFACE) {
            if (SUCCEEDED(GETDEBUGINTERFACE(IID_PPV_ARGS(&debug_controller)))) {
                debug_controller->EnableDebugLayer();
            }
        }
    }
#endif

	if (CREATEFACTORY == nullptr || CREATEDEVICE == nullptr || D3DCOMPILE == nullptr || D3D12SERIALIZEROOTSIGNATURE == nullptr) {
        wxLogError(_("Failed to get D3D12 function pointers"));
        return;
    }

    hr = CREATEFACTORY(IID_PPV_ARGS(&factory));
    if (FAILED(hr)) { wxLogError(_("Failed to create DXGI factory: 0x%08X"), hr); return; }

    // Try hardware adapter first; fall back to WARP software renderer
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 desc;
        adapter->GetDesc1(&desc);
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;

        hr = CREATEDEVICE(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_ID3D12Device, nullptr);
        if (SUCCEEDED(hr)) break;
        adapter = nullptr;
    }
    if (!adapter) {
        wxLogDebug(_("No hardware adapter found, falling back to WARP"));
        factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter));
        using_warp = true;
    }

    // --- 2. D3D12 Device ---
    hr = CREATEDEVICE(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device));
    if (FAILED(hr)) { wxLogError(_("Failed to create D3D12 device: 0x%08X"), hr); return; }
    wxLogDebug(_("D3D12 device created (%s)"), using_warp ? wxT("WARP") : wxT("hardware"));

    // --- 3. Command Queue ---
    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    queue_desc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    hr = device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&command_queue));
    if (FAILED(hr)) { wxLogError(_("Failed to create command queue: 0x%08X"), hr); return; }

    // --- 4. Swap Chain ---
    // For HDR use a 10-bit back buffer; the BT.2020 PQ color space is set on
    // the swapchain below once we have an IDXGISwapChain3.
    rt_format_ = (hdr::HdrForWindow() && OPTION(kDispHDR)) ? DXGI_FORMAT_R10G10B10A2_UNORM
                                                          : DXGI_FORMAT_B8G8R8A8_UNORM;

    wxSize win_size = GetClientSize();
    DXGI_SWAP_CHAIN_DESC1 sc_desc = {};
    sc_desc.BufferCount = FRAME_COUNT;
    sc_desc.Width = (UINT)win_size.GetWidth();
    sc_desc.Height = (UINT)win_size.GetHeight();
    sc_desc.Format = rt_format_;
    sc_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sc_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD; // D3D12 requires FLIP_*
    sc_desc.SampleDesc.Count = 1;
    sc_desc.Flags = OPTION(kPrefVsync) ? 0 : DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;

    ComPtr<IDXGISwapChain1> sc1;
    hr = factory->CreateSwapChainForHwnd(
        command_queue.Get(),
        (HWND)GetHandle(),
        &sc_desc,
        nullptr, nullptr,
        &sc1);
    if (FAILED(hr)) { wxLogError(_("Failed to create swap chain: 0x%08X"), hr); return; }

    // Disable Alt+Enter fullscreen toggle (handled by the emulator itself)
    factory->MakeWindowAssociation((HWND)GetHandle(), DXGI_MWA_NO_ALT_ENTER);

    hr = sc1.As(&swap_chain);
    if (FAILED(hr)) { wxLogError(_("Failed to get IDXGISwapChain3: 0x%08X"), hr); return; }
    frame_index = swap_chain->GetCurrentBackBufferIndex();

    // --- 4b. HDR10 BT.2020 PQ color space (if requested and supported) ---
    if (hdr::HdrForWindow() && OPTION(kDispHDR)) {
        const DXGI_COLOR_SPACE_TYPE pq_cs =
            DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
        UINT cs_support = 0;
        if (SUCCEEDED(swap_chain->CheckColorSpaceSupport(pq_cs, &cs_support)) &&
            (cs_support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT)) {
            if (SUCCEEDED(swap_chain->SetColorSpace1(pq_cs))) {
                hdr_swapchain_ = true;

                // Provide HDR10 mastering metadata derived from the user's
                // brightness settings (luminance is in 0.0001-nit units).
                ComPtr<IDXGISwapChain4> sc4;
                if (SUCCEEDED(swap_chain.As(&sc4))) {
                    DXGI_HDR_METADATA_HDR10 md = {};
                    md.MaxMasteringLuminance =
                        (UINT)(OPTION(kDispHDRPeakBrightness) * 10000u);
                    md.MinMasteringLuminance = 0;
                    md.MaxContentLightLevel =
                        (UINT16)OPTION(kDispHDRPeakBrightness);
                    md.MaxFrameAverageLightLevel =
                        (UINT16)OPTION(kDispHDRReferenceWhite);
                    sc4->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10,
                                        sizeof(md), &md);
                }
            }
        }
        if (!hdr_swapchain_)
            wxLogError(_("HDR: display/swapchain does not support BT.2020 PQ; "
                         "output will be SDR."));
    }

    // --- 5. RTV Descriptor Heap ---
    D3D12_DESCRIPTOR_HEAP_DESC rtv_heap_desc = {};
    rtv_heap_desc.NumDescriptors = FRAME_COUNT;
    rtv_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtv_heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    hr = device->CreateDescriptorHeap(&rtv_heap_desc, IID_PPV_ARGS(&rtv_heap));
    if (FAILED(hr)) { wxLogError(_("Failed to create RTV heap: 0x%08X"), hr); return; }
    rtv_descriptor_size = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    // --- 6. SRV Descriptor Heap (for texture) ---
    D3D12_DESCRIPTOR_HEAP_DESC srv_heap_desc = {};
    srv_heap_desc.NumDescriptors = FRAME_COUNT * 4;
    srv_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srv_heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    hr = device->CreateDescriptorHeap(&srv_heap_desc, IID_PPV_ARGS(&srv_heap));
    if (FAILED(hr)) { wxLogError(_("Failed to create SRV heap: 0x%08X"), hr); return; }
    srv_descriptor_size = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    // --- 7. Create RTVs for each back buffer ---
    {
        D3D12_CPU_DESCRIPTOR_HANDLE rtv_handle = rtv_heap->GetCPUDescriptorHandleForHeapStart();
        for (UINT i = 0; i < FRAME_COUNT; i++) {
            hr = swap_chain->GetBuffer(i, IID_PPV_ARGS(&render_targets[i]));
            if (FAILED(hr)) { wxLogError(_("Failed to get back buffer %u: 0x%08X"), i, hr); return; }
            device->CreateRenderTargetView(render_targets[i].Get(), nullptr, rtv_handle);
            rtv_handle.ptr += rtv_descriptor_size;
        }
    }

    // --- 8. Command Allocators (one per frame slot) & Command List ---
    for (UINT i = 0; i < FRAME_COUNT; i++) {
        hr = device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&command_allocators[i]));
        if (FAILED(hr)) { wxLogError(_("Failed to create command allocator: 0x%08X"), hr); return; }
    }

    hr = device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
        command_allocators[0].Get(), nullptr,
        IID_PPV_ARGS(&command_list));
    if (FAILED(hr)) { wxLogError(_("Failed to create command list: 0x%08X"), hr); return; }
    command_list->Close(); // Close immediately; re-opened each frame

    // --- 9. Root Signature (1 descriptor table: SRV + Sampler inline) ---
    {
        D3D12_DESCRIPTOR_RANGE srv_range = {};
        srv_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        srv_range.NumDescriptors = 1;
        srv_range.BaseShaderRegister = 0;
        srv_range.RegisterSpace = 0;
        srv_range.OffsetInDescriptorsFromTableStart = 0;

        D3D12_ROOT_PARAMETER root_param = {};
        root_param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        root_param.DescriptorTable.NumDescriptorRanges = 1;
        root_param.DescriptorTable.pDescriptorRanges = &srv_range;
        root_param.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_STATIC_SAMPLER_DESC sampler = {};
        sampler.Filter = OPTION(kDispBilinear) ? D3D12_FILTER_MIN_MAG_MIP_LINEAR
            : D3D12_FILTER_MIN_MAG_MIP_POINT;
        sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.ShaderRegister = 0;
        sampler.RegisterSpace = 0;
        sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_ROOT_SIGNATURE_DESC rs_desc = {};
        rs_desc.NumParameters = 1;
        rs_desc.pParameters = &root_param;
        rs_desc.NumStaticSamplers = 1;
        rs_desc.pStaticSamplers = &sampler;
        rs_desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

        ComPtr<ID3DBlob> signature_blob, error_blob;
        hr = D3D12SERIALIZEROOTSIGNATURE(&rs_desc, D3D_ROOT_SIGNATURE_VERSION_1,
            &signature_blob, &error_blob);
        if (FAILED(hr)) {
            wxLogError(_("Failed to serialize root signature: %s"),
                error_blob ? wxString(static_cast<char*>(error_blob->GetBufferPointer())) : wxT("unknown"));
            return;
        }
        hr = device->CreateRootSignature(0,
            signature_blob->GetBufferPointer(), signature_blob->GetBufferSize(),
            IID_PPV_ARGS(&root_signature));
        if (FAILED(hr)) { wxLogError(_("Failed to create root signature: 0x%08X"), hr); return; }
    }

    // --- 10. Compile Shaders & Build PSO ---
    {
        ComPtr<ID3DBlob> vs_blob, ps_blob, error_blob;
        UINT compile_flags = 0;
#if defined(_DEBUG)
        compile_flags = D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#endif
        hr = D3DCOMPILE(g_VertexShaderSrc, strlen(g_VertexShaderSrc),
            nullptr, nullptr, nullptr, "main", "vs_5_0",
            compile_flags, 0, &vs_blob, &error_blob);
        if (FAILED(hr)) {
            wxLogError(_("VS compile failed: %s"),
                error_blob ? wxString(static_cast<char*>(error_blob->GetBufferPointer())) : wxT("unknown"));
            return;
        }
        hr = D3DCOMPILE(g_PixelShaderSrc, strlen(g_PixelShaderSrc),
            nullptr, nullptr, nullptr, "main", "ps_5_0",
            compile_flags, 0, &ps_blob, &error_blob);
        if (FAILED(hr)) {
            wxLogError(_("PS compile failed: %s"),
                error_blob ? wxString(static_cast<char*>(error_blob->GetBufferPointer())) : wxT("unknown"));
            return;
        }

        D3D12_INPUT_ELEMENT_DESC input_layout[] = {
            { "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0,  0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 16, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        };

        D3D12_GRAPHICS_PIPELINE_STATE_DESC pso_desc = {};
        pso_desc.pRootSignature = root_signature.Get();
        pso_desc.VS = { vs_blob->GetBufferPointer(), vs_blob->GetBufferSize() };
        pso_desc.PS = { ps_blob->GetBufferPointer(), ps_blob->GetBufferSize() };
        pso_desc.InputLayout = { input_layout, _countof(input_layout) };
        pso_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pso_desc.NumRenderTargets = 1;
        pso_desc.RTVFormats[0] = rt_format_;
        pso_desc.SampleDesc.Count = 1;
        // Default blend / rasterizer / depth-stencil are fine for a simple 2D blit
        pso_desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        pso_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pso_desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pso_desc.RasterizerState.DepthClipEnable = TRUE;
        pso_desc.DepthStencilState.DepthEnable = FALSE;
        pso_desc.DepthStencilState.StencilEnable = FALSE;
        pso_desc.SampleMask = UINT_MAX;

        hr = device->CreateGraphicsPipelineState(&pso_desc, IID_PPV_ARGS(&pipeline_state));
        if (FAILED(hr)) { wxLogError(_("Failed to create PSO: 0x%08X"), hr); return; }
    }

    // --- 10b. HDR encode pipeline (optional: without it the CPU encodes) ---
    {
        D3D12_FEATURE_DATA_FORMAT_SUPPORT fmt_support = { DXGI_FORMAT_R10G10B10A2_UNORM };
        bool ok = SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT,
                                                        &fmt_support, sizeof(fmt_support))) &&
                  (fmt_support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE);

        ComPtr<ID3DBlob> cs_blob, signature_blob, error_blob;
        if (ok) {
            D3D12_DESCRIPTOR_RANGE ranges[2] = {};
            ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;  // the frame, the transfer
            ranges[0].NumDescriptors = 2;
            ranges[0].OffsetInDescriptorsFromTableStart = 0;
            ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;  // the encoded frame
            ranges[1].NumDescriptors = 1;
            ranges[1].OffsetInDescriptorsFromTableStart = 2;

            D3D12_ROOT_PARAMETER params[2] = {};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[0].DescriptorTable.NumDescriptorRanges = 2;
            params[0].DescriptorTable.pDescriptorRanges = ranges;
            params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
            params[1].Constants.ShaderRegister = 0;
            params[1].Constants.Num32BitValues = 2;  // width, height
            params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

            D3D12_ROOT_SIGNATURE_DESC rs_desc = {};
            rs_desc.NumParameters = 2;
            rs_desc.pParameters = params;
            ok = SUCCEEDED(D3D12SERIALIZEROOTSIGNATURE(&rs_desc, D3D_ROOT_SIGNATURE_VERSION_1,
                                                       &signature_blob, &error_blob)) &&
                 SUCCEEDED(device->CreateRootSignature(0, signature_blob->GetBufferPointer(),
                                                       signature_blob->GetBufferSize(),
                                                       IID_PPV_ARGS(&hdr_root_signature)));
        }
        if (ok) {
            ok = SUCCEEDED(D3DCOMPILE(g_HdrEncodeShaderSrc, strlen(g_HdrEncodeShaderSrc),
                                      nullptr, nullptr, nullptr, "main", "cs_5_0",
                                      0, 0, &cs_blob, &error_blob));
            if (!ok && error_blob)
                wxLogDebug(wxT("HDR encode shader: %s"),
                           wxString(static_cast<char*>(error_blob->GetBufferPointer())));
        }
        if (ok) {
            D3D12_COMPUTE_PIPELINE_STATE_DESC cs_desc = {};
            cs_desc.pRootSignature = hdr_root_signature.Get();
            cs_desc.CS = { cs_blob->GetBufferPointer(), cs_blob->GetBufferSize() };
            ok = SUCCEEDED(device->CreateComputePipelineState(&cs_desc,
                                                              IID_PPV_ARGS(&hdr_pipeline_state)));
        }
        if (ok) {
            D3D12_HEAP_PROPERTIES upload_props = {};
            upload_props.Type = D3D12_HEAP_TYPE_UPLOAD;
            D3D12_RESOURCE_DESC buf_desc = {};
            buf_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            buf_desc.Width = sizeof(hdr::GpuTransfer) + hdr::kPqLutEntries * sizeof(uint32_t);
            buf_desc.Height = 1;
            buf_desc.DepthOrArraySize = 1;
            buf_desc.MipLevels = 1;
            buf_desc.SampleDesc.Count = 1;
            buf_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            ok = SUCCEEDED(device->CreateCommittedResource(&upload_props, D3D12_HEAP_FLAG_NONE,
                                                           &buf_desc, D3D12_RESOURCE_STATE_GENERIC_READ,
                                                           nullptr, IID_PPV_ARGS(&hdr_transfer)));
        }
        if (!ok) {
            wxLogDebug(wxT("D3D12 HDR encoder unavailable; HDR is encoded on the CPU"));
            hdr_pipeline_state.Reset();
            hdr_root_signature.Reset();
            hdr_transfer.Reset();
        }
    }

    // --- 11. Vertex Buffers (screen-space quad, updated each frame; one per slot) ---
    {
        // 4 vertices x (float4 pos + float2 uv) = 4 x 24 bytes
        const UINT vb_size = 4 * sizeof(float) * 6;
        D3D12_HEAP_PROPERTIES heap_props = {};
        heap_props.Type = D3D12_HEAP_TYPE_UPLOAD;
        D3D12_RESOURCE_DESC res_desc = {};
        res_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        res_desc.Width = vb_size;
        res_desc.Height = 1;
        res_desc.DepthOrArraySize = 1;
        res_desc.MipLevels = 1;
        res_desc.SampleDesc.Count = 1;
        res_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        for (UINT i = 0; i < FRAME_COUNT; i++) {
            hr = device->CreateCommittedResource(&heap_props, D3D12_HEAP_FLAG_NONE,
                &res_desc, D3D12_RESOURCE_STATE_GENERIC_READ,
                nullptr, IID_PPV_ARGS(&vertex_buffers[i]));
            if (FAILED(hr)) { wxLogError(_("Failed to create vertex buffer: 0x%08X"), hr); return; }

            vertex_buffer_views[i].BufferLocation = vertex_buffers[i]->GetGPUVirtualAddress();
            vertex_buffer_views[i].StrideInBytes = sizeof(float) * 6; // xyzw + uv
            vertex_buffer_views[i].SizeInBytes = vb_size;
        }
    }

    // --- 12. Fence for CPU/GPU synchronization ---
    hr = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    if (FAILED(hr)) { wxLogError(_("Failed to create fence: 0x%08X"), hr); return; }
    fence_value = 1;
    fence_event = CreateEvent(nullptr, FALSE, FALSE, nullptr);
    if (!fence_event) { wxLogError(_("Failed to create fence event")); return; }

    wxLogDebug(_("D3D12 pipeline fully initialized"));
}

DX12DrawingPanel::~DX12DrawingPanel()
{
    WaitForGPU(); // Drain the GPU before releasing any resources

    if (fence_event) { CloseHandle(fence_event); fence_event = NULL; }
    // All ComPtr members release automatically
}

// Helper: signal fence and wait for the GPU to reach it
void DX12DrawingPanel::WaitForGPU()
{
    if (!command_queue || !fence || !fence_event) return;
    command_queue->Signal(fence.Get(), fence_value);
    fence->SetEventOnCompletion(fence_value, fence_event);
    WaitForSingleObject(fence_event, INFINITE);
    ++fence_value;
}

// Helper: wait until the GPU is done with the last frame that used `slot`
void DX12DrawingPanel::WaitForFrame(UINT slot)
{
    if (!fence || !fence_event) return;
    const UINT64 value = frame_fence_values[slot];
    if (value && fence->GetCompletedValue() < value) {
        fence->SetEventOnCompletion(value, fence_event);
        WaitForSingleObject(fence_event, INFINITE);
    }
}

void DX12DrawingPanel::DrawingPanelInit()
{
    DrawingPanelBase::DrawingPanelInit();

    // No D3D12 device -> setup (done in the constructor) failed; flag it so
    // GameArea falls back to the next renderer in the priority list.
    if (!device) { init_failed_ = true; return; }

    texture_width = (int)std::ceil(width * scale);
    texture_height = (int)std::ceil(height * scale);

    wxLogDebug(_("DX12DrawingPanel initialized: %dx%d (scale: %f)"),
        texture_width, texture_height, scale);
}

bool DX12DrawingPanel::ResizeSwapChain()
{
    if (!swap_chain || !device) return false;

    WaitForGPU();

    // Release back-buffer references before resize
    for (UINT i = 0; i < FRAME_COUNT; i++)
        render_targets[i].Reset();

    wxSize client_size = GetClientSize();
    UINT flags = OPTION(kPrefVsync) ? 0 : DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;

    HRESULT hr = swap_chain->ResizeBuffers(FRAME_COUNT,
        (UINT)client_size.GetWidth(),
        (UINT)client_size.GetHeight(),
        rt_format_,
        flags);
    if (FAILED(hr)) { wxLogError(_("ResizeBuffers failed: 0x%08X"), hr); return false; }

    // Rebuild RTVs
    D3D12_CPU_DESCRIPTOR_HANDLE rtv_handle = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    for (UINT i = 0; i < FRAME_COUNT; i++) {
        swap_chain->GetBuffer(i, IID_PPV_ARGS(&render_targets[i]));
        device->CreateRenderTargetView(render_targets[i].Get(), nullptr, rtv_handle);
        rtv_handle.ptr += rtv_descriptor_size;
    }

    frame_index = swap_chain->GetCurrentBackBufferIndex();
    wxLogDebug(_("Swap chain resized to %dx%d"), client_size.GetWidth(), client_size.GetHeight());
    return true;
}

void DX12DrawingPanel::OnSize(wxSizeEvent& ev)
{
    if (device) ResizeSwapChain();
    ev.Skip();
}

// Helper: upload pixel data to a D3D12 texture via an upload heap. `fill`
// writes the pixels straight into the mapped upload heap, rows `pitch` bytes
// apart. `tex` and `upload_heap` are reused when `tex` already has this size
// and format (the caller makes sure the GPU is done with them); otherwise
// both are replaced.
template <typename Fill>
static bool UploadTexture(
    ID3D12Device* device,
    ID3D12GraphicsCommandList* cmd_list,
    ComPtr<ID3D12Resource>& tex,
    ComPtr<ID3D12Resource>& upload_heap, // kept alive until GPU finishes
    DXGI_FORMAT                format,
    UINT                       tex_w,
    UINT                       tex_h,
    const Fill&                fill)
{
    // --- Destination texture (DEFAULT heap) ---
    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;

    D3D12_RESOURCE_DESC tex_desc = {};
    tex_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    tex_desc.Width = tex_w;
    tex_desc.Height = tex_h;
    tex_desc.DepthOrArraySize = 1;
    tex_desc.MipLevels = 1;
    tex_desc.Format = format;
    tex_desc.SampleDesc.Count = 1;
    tex_desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

    bool reuse = false;
    if (tex && upload_heap) {
        const D3D12_RESOURCE_DESC have = tex->GetDesc();
        reuse = have.Width == tex_w && have.Height == tex_h && have.Format == format;
    }

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint;
    UINT num_rows;
    UINT64 row_size_bytes, total_bytes;
    device->GetCopyableFootprints(&tex_desc, 0, 1, 0,
        &footprint, &num_rows, &row_size_bytes, &total_bytes);

    if (!reuse) {
        tex.Reset();
        upload_heap.Reset();

        HRESULT hr = device->CreateCommittedResource(
            &default_heap, D3D12_HEAP_FLAG_NONE,
            &tex_desc, D3D12_RESOURCE_STATE_COPY_DEST,
            nullptr, IID_PPV_ARGS(&tex));
        if (FAILED(hr)) return false;

        // --- Upload heap sized for this subresource ---
        D3D12_HEAP_PROPERTIES upload_heap_props = {};
        upload_heap_props.Type = D3D12_HEAP_TYPE_UPLOAD;

        D3D12_RESOURCE_DESC upload_desc = {};
        upload_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        upload_desc.Width = total_bytes;
        upload_desc.Height = 1;
        upload_desc.DepthOrArraySize = 1;
        upload_desc.MipLevels = 1;
        upload_desc.SampleDesc.Count = 1;
        upload_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

        hr = device->CreateCommittedResource(
            &upload_heap_props, D3D12_HEAP_FLAG_NONE,
            &upload_desc, D3D12_RESOURCE_STATE_GENERIC_READ,
            nullptr, IID_PPV_ARGS(&upload_heap));
        if (FAILED(hr)) { tex.Reset(); return false; }
    }

    // --- Map upload heap and fill it ---
    // Before anything is recorded: if Map() fails (device removal) a reused
    // texture is still shader-readable as the next frame expects, and a new
    // one, never recorded, is dropped so the next frame starts afresh.
    uint8_t* mapped = nullptr;
    const D3D12_RANGE no_read = { 0, 0 };
    if (FAILED(upload_heap->Map(0, &no_read, reinterpret_cast<void**>(&mapped)))) {
        if (!reuse) {
            tex.Reset();
            upload_heap.Reset();
        }
        return false;
    }
    fill(mapped + footprint.Offset, footprint.Footprint.RowPitch);
    upload_heap->Unmap(0, nullptr);

    if (reuse) {
        // Last frame left it shader-readable.
        D3D12_RESOURCE_BARRIER to_copy = {};
        to_copy.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        to_copy.Transition.pResource = tex.Get();
        to_copy.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        to_copy.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
        to_copy.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        cmd_list->ResourceBarrier(1, &to_copy);
    }

    // --- Copy command ---
    D3D12_TEXTURE_COPY_LOCATION src_loc = {};
    src_loc.pResource = upload_heap.Get();
    src_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src_loc.PlacedFootprint = footprint;

    D3D12_TEXTURE_COPY_LOCATION dst_loc = {};
    dst_loc.pResource = tex.Get();
    dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst_loc.SubresourceIndex = 0;

    cmd_list->CopyTextureRegion(&dst_loc, 0, 0, 0, &src_loc, nullptr);

    // Transition to shader-readable state
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = tex.Get();
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    cmd_list->ResourceBarrier(1, &barrier);

    return true;
}

// The CPU encode took 6-10 ms a 2160x1440 frame (xBRZ 9x); here the GPU encodes it
// in a fraction of a millisecond. The output is the CPU encoder's but where the
// float arithmetic rounds otherwise: a PQ code the next entry of the LUT, for a
// pixel in a hundred thousand that sits on the boundary between two.
bool DX12DrawingPanel::PrepareHdrEncode(UINT slot, UINT tex_w, UINT tex_h)
{
    if (!hdr_pipeline_state)
        return false;

    // The slot's last frame is done (WaitForFrame), so its texture can go.
    ComPtr<ID3D12Resource>& out = hdr_out_textures[slot];
    if (!out || out->GetDesc().Width != tex_w || out->GetDesc().Height != tex_h) {
        out.Reset();
        D3D12_HEAP_PROPERTIES default_heap = {};
        default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC tex_desc = {};
        tex_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        tex_desc.Width = tex_w;
        tex_desc.Height = tex_h;
        tex_desc.DepthOrArraySize = 1;
        tex_desc.MipLevels = 1;
        tex_desc.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
        tex_desc.SampleDesc.Count = 1;
        tex_desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        tex_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        // Shader-readable between frames, as the frame leaves it.
        if (FAILED(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE,
                                                   &tex_desc,
                                                   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                                   nullptr, IID_PPV_ARGS(&out))))
            return false;
    }

    // Rewritten when the settings change, after the frames in flight that read it.
    std::vector<uint8_t> transfer(sizeof(hdr::GpuTransfer) +
                                  hdr::kPqLutEntries * sizeof(uint32_t));
    const hdr::GpuTransfer params = hdr::GpuTransferParams(hdr::Encoding::kPQ10);
    std::memcpy(transfer.data(), &params, sizeof(params));
    uint32_t* lut = reinterpret_cast<uint32_t*>(transfer.data() + sizeof(params));
    for (int i = 0; i < hdr::kPqLutEntries; ++i)
        lut[i] = hdr::PqLut()[i];
    if (transfer != hdr_transfer_last) {
        if (!hdr_transfer_last.empty())
            WaitForGPU();
        void* mapped = nullptr;
        const D3D12_RANGE no_read = { 0, 0 };
        if (FAILED(hdr_transfer->Map(0, &no_read, &mapped)))
            return false;
        std::memcpy(mapped, transfer.data(), transfer.size());
        hdr_transfer->Unmap(0, nullptr);
        hdr_transfer_last.swap(transfer);
    }
    return true;
}

void DX12DrawingPanel::DrawArea(wxWindowDC& dc)
{
    (void)dc;

    if (!device || !command_queue || !swap_chain) return;
    if (!did_init) DrawingPanelInit();

    // --- This frame's slot: wait only for the frame that last used it ---
    const UINT slot = frame_index;
    WaitForFrame(slot);

    // --- Reset command allocator / list for this frame ---
    command_allocators[slot]->Reset();
    command_list->Reset(command_allocators[slot].Get(), pipeline_state.Get());

    // --- Transition back buffer: PRESENT -> RENDER TARGET ---
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = render_targets[frame_index].Get();
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    command_list->ResourceBarrier(1, &barrier);

    // --- RTV handle for current back buffer ---
    D3D12_CPU_DESCRIPTOR_HANDLE rtv_handle = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    rtv_handle.ptr += (SIZE_T)frame_index * rtv_descriptor_size;

    const float clear_color[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    command_list->ClearRenderTargetView(rtv_handle, clear_color, 0, nullptr);
    command_list->OMSetRenderTargets(1, &rtv_handle, FALSE, nullptr);

    if (!todraw) {
        // No frame data - just clear and present
        goto present;
    }

    // =====================================================================
    //  Pixel conversion to a 32-bit RGBA staging buffer
    //  (mirrors the D3D9 per-format pixel copy, but always targets RGBA8)
    // =====================================================================
    {
        int scaled_width = (int)std::ceil(width * scale);
        int scaled_height = (int)std::ceil(height * scale);

        // Border sizes (same logic as original)
        int inrb = out_8 ? 4 : out_16 ? 2 : out_24 ? 0 : 1;
        int scaled_border = (int)std::ceil(inrb * scale);

        int src_pitch;
        if (out_8)  src_pitch = (scaled_width + scaled_border);
        else if (out_16) src_pitch = (scaled_width + scaled_border) * 2;
        else if (out_24) src_pitch = scaled_width * 3;
        else             src_pitch = (scaled_width + scaled_border) * 4;

        // HDR: encode the corrected RGBA8 image to 10-bit BT.2020 PQ matching
        // the HDR10 swapchain. Only the 32-bit source path feeds the encoder.
        const bool hdr = HdrActive() && hdr_swapchain_ &&
                         !out_8 && !out_16 && !out_24;

        // Texture format for this frame; HDR overrides it to a 10-bit PQ format.
        const DXGI_FORMAT tex_fmt =
            hdr ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM;

        // Converts the frame straight into the mapped upload heap, rows
        // `dst_pitch` bytes apart.
        auto fill = [&](uint8_t* dst_pixels, UINT dst_pitch) {
            uint8_t* src = todraw;

            if (hdr) {
                const uint8_t* tex_ptr = src + src_pitch;  // skip top border row
                hdr::EncodePQ10(tex_ptr, src_pitch, scaled_width, scaled_height,
                                reinterpret_cast<uint32_t*>(dst_pixels),
                                (int)dst_pitch);
            }
            else if (out_8) {
                src += src_pitch; // skip top border row
                for (int y = 0; y < scaled_height; y++) {
                    uint8_t* sr = src;
                    uint8_t* dr = dst_pixels + (size_t)y * dst_pitch;
                    for (int x = 0; x < scaled_width; x++, sr++) {
                        uint8_t p = *sr;
                        if (p == 0xff) {
                            dr[0] = dr[1] = dr[2] = 0xff;
                        } else {
                            dr[0] = (p & 0x3) << 6;        // R <- B
                            dr[1] = ((p >> 2) & 0x7) << 5; // G
                            dr[2] = ((p >> 5) & 0x7) << 5; // B <- R
                        }
                        dr[3] = 0xff;
                        dr += 4;
                    }
                    src += src_pitch;
                }
            }
            else if (out_16) {
                // Skip top border and cast to 16-bit source data (typically RGB555)
                uint16_t* src16 = (uint16_t*)src + src_pitch / 2;

                for (int y = 0; y < scaled_height; y++) {
                    uint16_t* sr = src16;
                    uint8_t* dr = dst_pixels + (size_t)y * dst_pitch;

                    for (int x = 0; x < scaled_width; x++, sr++) {
                        uint16_t p = *sr;

                        // Handle transparency/white key: map 0x7FFF (High-bit 0, RGB 31,31,31) to solid white
                        if ((p & 0x7fff) == 0x7fff) {
                            dr[0] = dr[1] = dr[2] = 0xff;
                        }
                        else {
                            // Hardcoded 5-5-5 shifts (10/5/0) to avoid race conditions with 
                            // global 'systemRedShift' overrides during filter transitions.
                            uint8_t r5 = (p >> 10) & 0x1f;
                            uint8_t g5 = (p >> 5) & 0x1f;
                            uint8_t b5 = p & 0x1f;

                            // Expand 5-bit to 8-bit (XRGB/BGRA layout) via bit-duplication
                            // (e.g., 11111 -> 11111111) for full color range intensity.
                            // dr[0]=Blue, dr[1]=Green, dr[2]=Red
                            dr[0] = (b5 << 3) | (b5 >> 2);
                            dr[1] = (g5 << 3) | (g5 >> 2);
                            dr[2] = (r5 << 3) | (r5 >> 2);
                        }
                        dr[3] = 0xff; // Set Alpha channel to fully opaque
                        dr += 4;
                    }
                    src16 += src_pitch / 2; // Advance source pointer by pitch (adjusted for uint16_t)
                }
            }
            else if (out_24) {
                src += scaled_width * 3; // skip top border row
                for (int y = 0; y < scaled_height; y++) {
                    uint8_t* sr = src;
                    uint8_t* dr = dst_pixels + (size_t)y * dst_pitch;
                    for (int x = 0; x < scaled_width; x++) {
                        dr[0] = sr[2]; // R <- B
                        dr[1] = sr[1]; // G
                        dr[2] = sr[0]; // B <- R
                        dr[3] = 0xff;
                        sr += 3; dr += 4;
                    }
                    src += src_pitch;
                }
            }
            else {
                // 32-bit BGRA -> RGBA
                src += src_pitch; // skip top border row
                for (int y = 0; y < scaled_height; y++) {
                    uint8_t* sr = src;
                    uint8_t* dr = dst_pixels + (size_t)y * dst_pitch;
                    for (int x = 0; x < scaled_width; x++) {
                        dr[0] = sr[2]; // R <- B
                        dr[1] = sr[1]; // G
                        dr[2] = sr[0]; // B <- R
                        dr[3] = sr[3]; // A
                        sr += 4; dr += 4;
                    }
                    src += src_pitch;
                }
            }
        };

        const bool gpu_hdr = hdr &&
            PrepareHdrEncode(slot, (UINT)scaled_width, (UINT)scaled_height);
        ID3D12Resource* draw_tex = nullptr;

        if (gpu_hdr) {
            // The frame as it is, without the border, for the encoder's shader.
            auto copy_rows = [&](uint8_t* dst_pixels, UINT dst_pitch) {
                const uint8_t* sr = todraw + src_pitch;
                for (int y = 0; y < scaled_height; ++y, sr += src_pitch)
                    std::memcpy(dst_pixels + (size_t)y * dst_pitch, sr,
                                (size_t)scaled_width * 4);
            };
            if (!UploadTexture(device.Get(), command_list.Get(),
                    hdr_src_textures[slot], hdr_src_uploads[slot],
                    DXGI_FORMAT_R8G8B8A8_UNORM,
                    (UINT)scaled_width, (UINT)scaled_height,
                    copy_rows)) {
                wxLogError(_("Texture upload failed"));
                goto present;
            }
            ID3D12Resource* src_tex = hdr_src_textures[slot].Get();
            ID3D12Resource* out_tex = hdr_out_textures[slot].Get();

            // The slot's three descriptors after the quads' SRVs: the frame, the
            // transfer, the encoded frame.
            const UINT table = FRAME_COUNT + slot * 3;
            D3D12_CPU_DESCRIPTOR_HANDLE cpu = srv_heap->GetCPUDescriptorHandleForHeapStart();
            cpu.ptr += (SIZE_T)table * srv_descriptor_size;

            D3D12_SHADER_RESOURCE_VIEW_DESC src_srv = {};
            src_srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            src_srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            src_srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            src_srv.Texture2D.MipLevels = 1;
            device->CreateShaderResourceView(src_tex, &src_srv, cpu);
            cpu.ptr += srv_descriptor_size;

            D3D12_SHADER_RESOURCE_VIEW_DESC transfer_srv = {};
            transfer_srv.Format = DXGI_FORMAT_R32_TYPELESS;
            transfer_srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            transfer_srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            transfer_srv.Buffer.NumElements = (UINT)(hdr_transfer->GetDesc().Width / 4);
            transfer_srv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
            device->CreateShaderResourceView(hdr_transfer.Get(), &transfer_srv, cpu);
            cpu.ptr += srv_descriptor_size;

            D3D12_UNORDERED_ACCESS_VIEW_DESC out_uav = {};
            out_uav.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
            out_uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            device->CreateUnorderedAccessView(out_tex, nullptr, &out_uav, cpu);

            auto transition = [](ID3D12Resource* res, D3D12_RESOURCE_STATES before,
                                 D3D12_RESOURCE_STATES after) {
                D3D12_RESOURCE_BARRIER b = {};
                b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                b.Transition.pResource = res;
                b.Transition.StateBefore = before;
                b.Transition.StateAfter = after;
                b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                return b;
            };
            const D3D12_RESOURCE_BARRIER to_encode[2] = {
                transition(src_tex, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                           D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                transition(out_tex, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                           D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            };
            command_list->ResourceBarrier(2, to_encode);

            ID3D12DescriptorHeap* heaps[] = { srv_heap.Get() };
            command_list->SetDescriptorHeaps(1, heaps);
            command_list->SetComputeRootSignature(hdr_root_signature.Get());
            command_list->SetPipelineState(hdr_pipeline_state.Get());
            D3D12_GPU_DESCRIPTOR_HANDLE gpu = srv_heap->GetGPUDescriptorHandleForHeapStart();
            gpu.ptr += (UINT64)table * srv_descriptor_size;
            command_list->SetComputeRootDescriptorTable(0, gpu);
            const UINT size[2] = { (UINT)scaled_width, (UINT)scaled_height };
            command_list->SetComputeRoot32BitConstants(1, 2, size, 0);
            command_list->Dispatch(((UINT)scaled_width + 15) / 16,
                                   ((UINT)scaled_height + 15) / 16, 1);

            // Both shader-readable again, as the next upload and the quad expect.
            const D3D12_RESOURCE_BARRIER to_draw[2] = {
                transition(src_tex, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                           D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
                transition(out_tex, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                           D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
            };
            command_list->ResourceBarrier(2, to_draw);
            draw_tex = out_tex;
        } else {
            // Upload texture (the slot's upload heap and texture stay alive until
            // the slot's fence passes)
            if (!UploadTexture(device.Get(), command_list.Get(),
                    textures[slot], upload_heaps[slot],
                    tex_fmt,
                    (UINT)scaled_width, (UINT)scaled_height,
                    fill)) {
                wxLogError(_("Texture upload failed"));
                goto present;
            }
            draw_tex = textures[slot].Get();
        }

        // Create / refresh the slot's SRV
        D3D12_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
        srv_desc.Format = tex_fmt;
        srv_desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv_desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv_desc.Texture2D.MipLevels = 1;
        D3D12_CPU_DESCRIPTOR_HANDLE srv_cpu = srv_heap->GetCPUDescriptorHandleForHeapStart();
        srv_cpu.ptr += (SIZE_T)slot * srv_descriptor_size;
        device->CreateShaderResourceView(draw_tex, &srv_desc, srv_cpu);

        // ---- Set pipeline state & root signature ----
        command_list->SetGraphicsRootSignature(root_signature.Get());
        command_list->SetPipelineState(pipeline_state.Get());

        ID3D12DescriptorHeap* heaps[] = { srv_heap.Get() };
        command_list->SetDescriptorHeaps(1, heaps);
        D3D12_GPU_DESCRIPTOR_HANDLE srv_gpu = srv_heap->GetGPUDescriptorHandleForHeapStart();
        srv_gpu.ptr += (UINT64)slot * srv_descriptor_size;
        command_list->SetGraphicsRootDescriptorTable(0, srv_gpu);

        // ---- Viewport & scissor ----
        wxSize client_size = GetClientSize();
        float win_w = (float)client_size.GetWidth();
        float win_h = (float)client_size.GetHeight();

        D3D12_VIEWPORT vp = { 0.0f, 0.0f, win_w, win_h, 0.0f, 1.0f };
        D3D12_RECT     scissor = { 0, 0, (LONG)win_w, (LONG)win_h };
        command_list->RSSetViewports(1, &vp);
        command_list->RSSetScissorRects(1, &scissor);

        // ---- Calculate letterbox / stretch geometry ----
        float render_w = win_w, render_h = win_h;
        float off_x = 0.0f, off_y = 0.0f;

        if (OPTION(kDispStretch)) {
            float tex_aspect = (float)scaled_width / (float)scaled_height;
            float win_aspect = win_w / win_h;
            if (win_aspect > tex_aspect) {
                render_h = win_h;
                render_w = win_h * tex_aspect;
                off_x = (win_w - render_w) / 2.0f;
            }
            else {
                render_w = win_w;
                render_h = win_w / tex_aspect;
                off_y = (win_h - render_h) / 2.0f;
            }
        }

        // Convert pixel coords to NDC [-1, +1]
        auto toNDC_X = [&](float px) { return  (px / win_w) * 2.0f - 1.0f; };
        auto toNDC_Y = [&](float py) { return -((py / win_h) * 2.0f - 1.0f); };

        float x0 = toNDC_X(off_x), y0 = toNDC_Y(off_y);
        float x1 = toNDC_X(off_x + render_w), y1 = toNDC_Y(off_y + render_h);

        // xyzw (w=1), uv  - two triangles as a strip
        struct Vertex { float x, y, z, w, u, v; };
        Vertex verts[4] = {
            { x0, y0, 0.0f, 1.0f,  0.0f, 0.0f },  // TL
            { x1, y0, 0.0f, 1.0f,  1.0f, 0.0f },  // TR
            { x0, y1, 0.0f, 1.0f,  0.0f, 1.0f },  // BL
            { x1, y1, 0.0f, 1.0f,  1.0f, 1.0f },  // BR
        };

        // Copy vertices to upload VB
        void* vb_mapped = nullptr;
        vertex_buffers[slot]->Map(0, nullptr, &vb_mapped);
        memcpy(vb_mapped, verts, sizeof(verts));
        vertex_buffers[slot]->Unmap(0, nullptr);

        command_list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        command_list->IASetVertexBuffers(0, 1, &vertex_buffer_views[slot]);
        command_list->DrawInstanced(4, 1, 0, 0);
    }

present:
    // Transition back buffer: RENDER TARGET -> PRESENT
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    command_list->ResourceBarrier(1, &barrier);

    command_list->Close();

    ID3D12CommandList* lists[] = { command_list.Get() };
    command_queue->ExecuteCommandLists(1, lists);

    UINT present_flags = (!OPTION(kPrefVsync)) ? DXGI_PRESENT_ALLOW_TEARING : 0;
    swap_chain->Present(OPTION(kPrefVsync) ? 1 : 0, present_flags);

    // Mark the slot; the next frame to use it waits for this, not the GPU.
    command_queue->Signal(fence.Get(), fence_value);
    frame_fence_values[slot] = fence_value;
    ++fence_value;
    frame_index = swap_chain->GetCurrentBackBufferIndex();
}
#endif

#if defined(__WXMSW__) && !defined(NO_D3D11)
// ============================================================================
// DX11DrawingPanel -- software-style HDR sub-driver backing Simple on Windows.
// A minimal flip-model DXGI swapchain fed by a CPU-filled STAGING texture
// (CopyResource'd into the back buffer) -- no 3D pipeline. HDR uses a 10-bit
// R10G10B10A2 back buffer tagged BT.2020 PQ (mirroring D3D12); SDR uses 8-bit
// B8G8R8A8. Device: hardware, then WARP; else the base wx software path.
// ============================================================================

DX11DrawingPanel::DX11DrawingPanel(wxWindow* parent, int _width, int _height)
    : BasicDrawingPanel(parent, _width, _height)
{
    if (CreateDeviceAndSwapchain())
        InitPipeline();  // shaders/quad/sampler; on failure -> wx software path
    // Configure the HDR encoder and latch hdr_encoding_ from SupportsHdr().
    UpdateHdrState();
    // Mark initialized so GameArea's EvaluateHdrRenderer runs its "working"
    // check (and falls back to another HDR renderer if HDR didn't come up).
    did_init = true;
}

DX11DrawingPanel::~DX11DrawingPanel()
{
    Teardown();
}

bool DX11DrawingPanel::CreateDeviceAndSwapchain()
{
    // Load d3d11.dll dynamically (matching the D3D12 path) so there is no static
    // import dependency.
    HMODULE d3d11 = LoadLibrary(TEXT("d3d11.dll"));
    if (!d3d11)
        return false;
    auto create = reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(
        reinterpret_cast<void*>(GetProcAddress(d3d11, "D3D11CreateDevice")));
    if (!create) {
        FreeLibrary(d3d11);
        return false;
    }

    const D3D_FEATURE_LEVEL want[] = {
        D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0,
    };
    const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;

    // Hardware first, then WARP (the CPU rasterizer -- the "software" tier).
    HRESULT hr = E_FAIL;
    for (D3D_DRIVER_TYPE dt : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
        hr = create(nullptr, dt, nullptr, flags, want,
                    (UINT)(sizeof(want) / sizeof(want[0])), D3D11_SDK_VERSION,
                    device_.GetAddressOf(), nullptr, context_.GetAddressOf());
        if (SUCCEEDED(hr))
            break;
        device_.Reset();
        context_.Reset();
    }
    if (FAILED(hr) || !device_) {
        FreeLibrary(d3d11);
        wxLogError(_("D3D11: failed to create device; Simple renderer will use "
                     "the software (wx) path."));
        return false;
    }
    // d3d11.dll intentionally left loaded for the device's lifetime (process
    // lifetime), like the wx app itself; do not FreeLibrary while device_ lives.
    wxLogDebug(wxT("D3D11 device created."));

    // Get the DXGI factory from the device (no separate dxgi load needed).
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_dev;
    if (FAILED(device_.As(&dxgi_dev))) return false;
    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    if (FAILED(dxgi_dev->GetAdapter(&adapter))) return false;
    Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
    if (FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) return false;

    // Tearing (uncapped present) only when vsync is off and the OS supports it.
    allow_tearing_ = false;
    if (!OPTION(kPrefVsync)) {
        Microsoft::WRL::ComPtr<IDXGIFactory5> f5;
        if (SUCCEEDED(factory.As(&f5))) {
            BOOL at = FALSE;
            if (SUCCEEDED(f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING,
                                                  &at, sizeof(at))))
                allow_tearing_ = (at == TRUE);
        }
    }

    // 10-bit back buffer for HDR (tagged PQ below), 8-bit for SDR.
    rt_format_ = (hdr::HdrForWindow() && OPTION(kDispHDR))
                     ? DXGI_FORMAT_R10G10B10A2_UNORM
                     : DXGI_FORMAT_B8G8R8A8_UNORM;

    wxSize sz = GetClientSize();
    int W = std::max(1, sz.GetWidth());
    int H = std::max(1, sz.GetHeight());

    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Width       = (UINT)W;
    desc.Height      = (UINT)H;
    desc.Format      = rt_format_;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect  = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.SampleDesc.Count = 1;
    desc.AlphaMode   = DXGI_ALPHA_MODE_IGNORE;
    desc.Flags       = allow_tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;

    Microsoft::WRL::ComPtr<IDXGISwapChain1> sc1;
    hr = factory->CreateSwapChainForHwnd(device_.Get(), (HWND)GetHandle(),
                                         &desc, nullptr, nullptr, &sc1);
    if (FAILED(hr)) {
        wxLogError(_("D3D11: failed to create swap chain: 0x%08X"), hr);
        device_.Reset(); context_.Reset();
        return false;
    }
    factory->MakeWindowAssociation((HWND)GetHandle(), DXGI_MWA_NO_ALT_ENTER);
    if (FAILED(sc1.As(&swap_chain_))) {
        device_.Reset(); context_.Reset();
        return false;
    }
    sc_w_ = W; sc_h_ = H;

    // HDR10 BT.2020 PQ: the display is in HDR10 mode (hdr::HdrAvailable() already
    // confirmed it via a real renderer at startup) and rt_format_ is the 10-bit
    // PQ-capable back buffer, so treat this panel as HDR. Do NOT make that
    // conditional on SetColorSpace1()/CheckColorSpaceSupport() succeeding right
    // now: at the very first panel creation -- before the window is composited on
    // the HDR output -- those can fail transiently even though HDR presents fine
    // once the window is up, and gating on them made GameArea see this HDR-capable
    // renderer as SDR and bounce the user off Simple to Direct3D 12 on every
    // launch. Apply the color space best-effort here and, if it has not taken yet,
    // keep retrying it per-frame in PresentFrame (ApplyHdrColorSpace).
    if (hdr::HdrForWindow() && OPTION(kDispHDR)) {
        hdr_swapchain_ = true;
        ApplyHdrColorSpace();
    }

    // The render-target view is created lazily by ResizeSwapchain() on the first
    // PresentFrame, once the window is realized at its real client size. It is NOT
    // built here: at startup this constructor runs before the panel is sized, and
    // a transient RTV-creation failure here used to clear hdr_swapchain_ and fail
    // the panel -- making GameArea see Simple as non-HDR and bounce it to Direct3D
    // 12. The device and swapchain are what matter for "did the renderer come up".
    return true;
}

// Set the swapchain's BT.2020 PQ color space (+ HDR10 metadata). This can fail
// at first call before the window is composited on the HDR output, so it is
// retried per-frame from PresentFrame until it takes; once applied it is a no-op.
void DX11DrawingPanel::ApplyHdrColorSpace()
{
    if (colorspace_applied_ || !hdr_swapchain_ || !swap_chain_)
        return;
    if (FAILED(swap_chain_->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)))
        return;  // not ready yet -- try again next frame
    colorspace_applied_ = true;
    Microsoft::WRL::ComPtr<IDXGISwapChain4> sc4;
    if (SUCCEEDED(swap_chain_.As(&sc4))) {
        DXGI_HDR_METADATA_HDR10 md = {};
        md.MaxMasteringLuminance     = (UINT)(OPTION(kDispHDRPeakBrightness) * 10000u);
        md.MinMasteringLuminance     = 0;
        md.MaxContentLightLevel      = (UINT16)OPTION(kDispHDRPeakBrightness);
        md.MaxFrameAverageLightLevel = (UINT16)OPTION(kDispHDRReferenceWhite);
        sc4->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(md), &md);
    }
}

// Compile the passthrough blit shaders, build the full-screen quad and the
// sampler. Returns false (leaving pipeline_ready_ false) if anything fails, in
// which case PresentFrame bails and DrawImage uses the wx software path.
bool DX11DrawingPanel::InitPipeline()
{
    if (!device_)
        return false;

    HMODULE hCompiler = LoadLibrary(TEXT("d3dcompiler_47.dll"));
    if (!hCompiler) {
        wxLogError(_("D3D11: d3dcompiler_47.dll not found; Simple renderer will "
                     "use the software (wx) path."));
        return false;
    }
    auto D3DCompileFn = reinterpret_cast<LPFND3DCompile>(
        reinterpret_cast<void*>(GetProcAddress(hCompiler, "D3DCompile")));
    if (!D3DCompileFn) {
        FreeLibrary(hCompiler);
        return false;
    }

    bool shaders_ok = false;
    {
        // Shader-compiler COM objects (ID3DBlob) live in d3dcompiler_47.dll, so
        // they must be released before FreeLibrary -- keep them in this scope.
        Microsoft::WRL::ComPtr<ID3DBlob> vsb, psb, err;
        UINT cflags = 0;
#if defined(_DEBUG)
        cflags = D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#endif
        // vs_4_0/ps_4_0: trivial passthrough, valid on feature level 10.0+ (so it
        // also works on the WARP/old-hardware fallback tiers).
        HRESULT hr = D3DCompileFn(g_VertexShaderSrc, strlen(g_VertexShaderSrc),
                                  nullptr, nullptr, nullptr, "main", "vs_4_0",
                                  cflags, 0, &vsb, &err);
        if (SUCCEEDED(hr))
            hr = device_->CreateVertexShader(vsb->GetBufferPointer(),
                                             vsb->GetBufferSize(), nullptr,
                                             vs_.GetAddressOf());
        if (SUCCEEDED(hr)) {
            const D3D11_INPUT_ELEMENT_DESC il[] = {
                { "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0,  0,
                  D3D11_INPUT_PER_VERTEX_DATA, 0 },
                { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 16,
                  D3D11_INPUT_PER_VERTEX_DATA, 0 },
            };
            hr = device_->CreateInputLayout(il, 2, vsb->GetBufferPointer(),
                                            vsb->GetBufferSize(),
                                            input_layout_.GetAddressOf());
        }
        if (SUCCEEDED(hr)) {
            err.Reset();
            hr = D3DCompileFn(g_PixelShaderSrc, strlen(g_PixelShaderSrc),
                              nullptr, nullptr, nullptr, "main", "ps_4_0",
                              cflags, 0, &psb, &err);
        }
        if (SUCCEEDED(hr))
            hr = device_->CreatePixelShader(psb->GetBufferPointer(),
                                            psb->GetBufferSize(), nullptr,
                                            ps_.GetAddressOf());
        shaders_ok = SUCCEEDED(hr);
        if (!shaders_ok)
            wxLogError(_("D3D11: blit shader setup failed; Simple renderer will "
                         "use the software (wx) path."));
    }
    FreeLibrary(hCompiler);
    if (!shaders_ok)
        return false;

    // Full-screen quad as a triangle strip: float4 position (clip space) + float2
    // texcoord. Texture v grows downward, clip-space y grows upward, so the top
    // edge (y=+1) maps to v=0.
    const float verts[] = {
        -1.f,  1.f, 0.f, 1.f,   0.f, 0.f,
        -1.f, -1.f, 0.f, 1.f,   0.f, 1.f,
         1.f,  1.f, 0.f, 1.f,   1.f, 0.f,
         1.f, -1.f, 0.f, 1.f,   1.f, 1.f,
    };
    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = sizeof(verts);
    bd.Usage     = D3D11_USAGE_IMMUTABLE;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA srd = {};
    srd.pSysMem = verts;
    if (FAILED(device_->CreateBuffer(&bd, &srd, vertex_buffer_.GetAddressOf())))
        return false;

    // Point sampling by default (pixel-exact, matching the old nearest blit);
    // linear when the user enables bilinear, like the D3D12 path.
    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = OPTION(kDispBilinear) ? D3D11_FILTER_MIN_MAG_MIP_LINEAR
                                      : D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(device_->CreateSamplerState(&sd, sampler_.GetAddressOf())))
        return false;

    // Solid fill, no culling -- the full-screen quad must draw regardless of its
    // winding (the D3D12 path likewise uses CULL_NONE). Without this the default
    // back-face cull can drop the quad and present a black frame.
    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    if (FAILED(device_->CreateRasterizerState(&rd, rasterizer_.GetAddressOf())))
        return false;

    pipeline_ready_ = true;
    return true;
}

bool DX11DrawingPanel::ResizeSwapchain(int W, int H)
{
    if (!swap_chain_) return false;
    if (W < 1) W = 1;
    if (H < 1) H = 1;
    if (W == sc_w_ && H == sc_h_ && rtv_) return true;
    // The RTV holds a reference to the back buffer; it must be released before
    // ResizeBuffers and rebuilt afterward.
    rtv_.Reset();
    const UINT flags = allow_tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    HRESULT hr = swap_chain_->ResizeBuffers(0, (UINT)W, (UINT)H,
                                            DXGI_FORMAT_UNKNOWN, flags);
    if (FAILED(hr)) {
        wxLogDebug(wxT("D3D11: ResizeBuffers failed: 0x%08X"), hr);
        return false;
    }
    Microsoft::WRL::ComPtr<ID3D11Texture2D> back;
    if (FAILED(swap_chain_->GetBuffer(0, IID_PPV_ARGS(&back))) || !back)
        return false;
    if (FAILED(device_->CreateRenderTargetView(back.Get(), nullptr,
                                               rtv_.GetAddressOf())))
        return false;
    sc_w_ = W; sc_h_ = H;
    // ResizeBuffers can drop the swapchain color space; re-apply it next frame.
    colorspace_applied_ = false;
    return true;
}

// (Re)create the DYNAMIC source texture (and its SRV) the corrected frame is
// uploaded into at its own resolution; the GPU then scales it to the window.
bool DX11DrawingPanel::EnsureSourceTexture(int W, int H, DXGI_FORMAT fmt)
{
    if (src_tex_ && W == src_w_ && H == src_h_ && fmt == src_fmt_)
        return true;
    src_srv_.Reset();
    src_tex_.Reset();
    if (W < 1 || H < 1) return false;

    D3D11_TEXTURE2D_DESC td = {};
    td.Width            = (UINT)W;
    td.Height           = (UINT)H;
    td.MipLevels        = 1;
    td.ArraySize        = 1;
    td.Format           = fmt;
    td.SampleDesc.Count = 1;
    td.Usage            = D3D11_USAGE_DYNAMIC;
    td.BindFlags        = D3D11_BIND_SHADER_RESOURCE;
    td.CPUAccessFlags   = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, src_tex_.GetAddressOf()))) {
        src_tex_.Reset();
        return false;
    }
    if (FAILED(device_->CreateShaderResourceView(src_tex_.Get(), nullptr,
                                                 src_srv_.GetAddressOf()))) {
        src_srv_.Reset();
        src_tex_.Reset();
        return false;
    }
    src_w_ = W; src_h_ = H; src_fmt_ = fmt;
    return true;
}

bool DX11DrawingPanel::PresentFrame(wxImage* im)
{
    if (!swap_chain_ || !device_ || !context_ || !pipeline_ready_)
        return false;

    int W = 1, H = 1;
    GetClientSize(&W, &H);
    if (W < 1) W = 1;
    if (H < 1) H = 1;

    if (!ResizeSwapchain(W, H)) return false;

    const bool hdr =
        hdr_swapchain_ && HdrActive() && panel_color_depth_ == 32 && todraw;

    // Ensure the BT.2020 PQ color space is set now that the window is up (no-op
    // once it has taken); it can fail at construction before the window is shown.
    if (hdr) ApplyHdrColorSpace();

    // Upload the corrected frame at its own (source) resolution -- not the window
    // size -- into the DYNAMIC texture; the GPU upscales it when sampling. So the
    // CPU only ever touches source-sized pixels and there is no back-buffer copy.
    if (hdr) {
        // 32-bit RGBA8 todraw has a 1px filter border; skip the first row and use
        // the bordered row length as the source stride. Encode straight to PQ10
        // (A2B10G10R10 == DXGI_FORMAT_R10G10B10A2_UNORM).
        const int sw     = (int)std::ceil(width * scale);
        const int sh     = (int)std::ceil(height * scale);
        const int rowlen = (int)std::ceil((width + 1) * scale);
        if (sw < 1 || sh < 1) return false;
        if (!EnsureSourceTexture(sw, sh, DXGI_FORMAT_R10G10B10A2_UNORM))
            return false;
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (FAILED(context_->Map(src_tex_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0,
                                 &mapped)))
            return false;
        hdr::EncodePQ10(todraw + (size_t)rowlen * 4, rowlen * 4, sw, sh,
                        reinterpret_cast<uint32_t*>(mapped.pData),
                        (int)mapped.RowPitch);
        context_->Unmap(src_tex_.Get(), 0);
    } else if (panel_color_depth_ == 32 && todraw) {
        // SDR from the 32-bit todraw (1px filter border, as for HDR above):
        // straight to BGRA8, with no wxImage in between.
        const int sw     = (int)std::ceil(width * scale);
        const int sh     = (int)std::ceil(height * scale);
        const int rowlen = (int)std::ceil((width + 1) * scale);
        if (sw < 1 || sh < 1) return false;
        if (!EnsureSourceTexture(sw, sh, DXGI_FORMAT_B8G8R8A8_UNORM))
            return false;
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (FAILED(context_->Map(src_tex_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0,
                                 &mapped)))
            return false;
        const int rs = systemRedShift - 3, gs = systemGreenShift - 3,
                  bs = systemBlueShift - 3;
        const uint32_t* src = reinterpret_cast<const uint32_t*>(todraw) + rowlen;
        uint8_t* base = static_cast<uint8_t*>(mapped.pData);
        for (int y = 0; y < sh; ++y, src += rowlen) {
            uint32_t* drow = reinterpret_cast<uint32_t*>(base + (size_t)y * mapped.RowPitch);
            for (int x = 0; x < sw; ++x) {
                const uint32_t p = src[x];
                drow[x] = 0xff000000u | ((uint32_t)(uint8_t)(p >> rs) << 16) |
                          ((uint32_t)(uint8_t)(p >> gs) << 8) | (uint8_t)(p >> bs);
            }
        }
        context_->Unmap(src_tex_.Get(), 0);
    } else if (im) {
        // SDR: convert the 24-bit RGB image to BGRA8 (B8G8R8A8_UNORM) at its own
        // size, honoring the mapped row pitch.
        const int sw = im->GetWidth();
        const int sh = im->GetHeight();
        if (sw < 1 || sh < 1) return false;
        if (!EnsureSourceTexture(sw, sh, DXGI_FORMAT_B8G8R8A8_UNORM))
            return false;
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (FAILED(context_->Map(src_tex_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0,
                                 &mapped)))
            return false;
        const unsigned char* sd = im->GetData();
        uint8_t* base = static_cast<uint8_t*>(mapped.pData);
        for (int y = 0; y < sh; ++y) {
            const unsigned char* srow = sd + (size_t)y * sw * 3;
            uint8_t* drow = base + (size_t)y * mapped.RowPitch;
            for (int x = 0; x < sw; ++x) {
                const unsigned char* p = srow + (size_t)x * 3;
                drow[x * 4 + 0] = p[2];  // B
                drow[x * 4 + 1] = p[1];  // G
                drow[x * 4 + 2] = p[0];  // R
                drow[x * 4 + 3] = 0xff;  // A
            }
        }
        context_->Unmap(src_tex_.Get(), 0);
    } else {
        return false;
    }

    // Draw the full-screen quad: the GPU samples the source texture across the
    // whole client area, doing the upscale.
    ID3D11RenderTargetView* rtv = rtv_.Get();
    context_->OMSetRenderTargets(1, &rtv, nullptr);
    D3D11_VIEWPORT vp = {};
    vp.Width = (float)W; vp.Height = (float)H; vp.MaxDepth = 1.0f;
    context_->RSSetViewports(1, &vp);
    context_->RSSetState(rasterizer_.Get());

    const UINT stride = 6 * sizeof(float), offset = 0;
    ID3D11Buffer* vb = vertex_buffer_.Get();
    context_->IASetInputLayout(input_layout_.Get());
    context_->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    context_->VSSetShader(vs_.Get(), nullptr, 0);
    context_->PSSetShader(ps_.Get(), nullptr, 0);
    ID3D11ShaderResourceView* srv = src_srv_.Get();
    context_->PSSetShaderResources(0, 1, &srv);
    ID3D11SamplerState* smp = sampler_.Get();
    context_->PSSetSamplers(0, 1, &smp);
    context_->Draw(4, 0);

    const UINT sync = OPTION(kPrefVsync) ? 1u : 0u;
    const UINT pf =
        (allow_tearing_ && !OPTION(kPrefVsync)) ? DXGI_PRESENT_ALLOW_TEARING : 0u;
    swap_chain_->Present(sync, pf);
    return true;
}

void DX11DrawingPanel::DrawArea(wxWindowDC& dc)
{
    if (swap_chain_ && panel_color_depth_ == 32 && todraw) {
        if (PresentFrame(nullptr))
            return;
        // PresentFrame() takes 32-bit frames from todraw whatever image it is
        // given, so it would only fail again: go straight to the wx path.
        wxImage* im = BuildImage();
        BasicDrawingPanel::DrawImage(dc, im);
        delete im;
        return;
    }
    BasicDrawingPanel::DrawArea(dc);
}

void DX11DrawingPanel::DrawImage(wxWindowDC& dc, wxImage* im)
{
    if (swap_chain_ && PresentFrame(im))
        return;
    // Device unavailable (or present failed): plain wx software path.
    BasicDrawingPanel::DrawImage(dc, im);
}

void DX11DrawingPanel::Teardown()
{
    if (context_) context_->ClearState();
    src_srv_.Reset();
    src_tex_.Reset();
    rasterizer_.Reset();
    sampler_.Reset();
    vertex_buffer_.Reset();
    input_layout_.Reset();
    ps_.Reset();
    vs_.Reset();
    rtv_.Reset();
    swap_chain_.Reset();
    context_.Reset();
    device_.Reset();
}
#endif  // __WXMSW__ && !NO_D3D11

#if defined(__WXMSW__) && !defined(NO_D3D)
#undef  DIRECT3D_VERSION
#define DIRECT3D_VERSION 0x0900
#include <d3d9.h> // main include file

typedef HRESULT (WINAPI *LPDIRECT3DCREATE9EX)(UINT, IDirect3D9Ex**);

DXDrawingPanel::DXDrawingPanel(wxWindow* parent, int _width, int _height)
        : DrawingPanel(parent, _width, _height)
        , d3d(NULL)
        , device(NULL)
        , texture(NULL)
        , texture_width(0)
        , texture_height(0)
        , using_d3d9ex(false)
{
    memset(delta, 0xff, sizeof(delta));

    if (OPTION(kDispFilter) == config::Filter::kNone &&
        OPTION(kDispIFB) == config::Interframe::kNone) {
        systemColorDepth = (OPTION(kBitDepth) + 1) << 3;
    }

    HRESULT hr = E_FAIL; // Initialize hr to a failure value

    // Try to create Direct3D 9Ex interface (Vista+) via dynamic loading
    // This is required to support Windows XP, which doesn't export Direct3DCreate9Ex
    HMODULE hD3D9 = LoadLibrary(TEXT("d3d9.dll"));

    memset(delta, 0xff, sizeof(delta));

    // Match what SDL/GL/Metal constructors do:
    if (OPTION(kDispFilter) == config::Filter::kNone &&
        OPTION(kDispIFB) == config::Interframe::kNone) {
        systemColorDepth = (OPTION(kBitDepth) + 1) << 3;
    }

    if (hD3D9) {
        // Attempt to get the function address
        LPDIRECT3DCREATE9EX Direct3DCreate9ExPtr =
             reinterpret_cast<LPDIRECT3DCREATE9EX>(reinterpret_cast<void*>(GetProcAddress(hD3D9, "Direct3DCreate9Ex")));

        if (Direct3DCreate9ExPtr) {
            // Function found: try to create D3D9Ex
            hr = Direct3DCreate9ExPtr(D3D_SDK_VERSION, (IDirect3D9Ex**)&d3d);

            if (SUCCEEDED(hr)) {
                using_d3d9ex = true;
                wxLogDebug(_("Using Direct3D 9Ex (dynamically loaded)"));
            }
        }
    } else {
        wxLogError(_("Failed to load d3d9.dll"));
        return;
    }

    // If XP, or Direct3DCreate9Ex failed
    if (!d3d) {
        // Fall back to regular Direct3D 9
        d3d = Direct3DCreate9(D3D_SDK_VERSION);
        if (!d3d) {
            wxLogError(_("Failed to create Direct3D 9 interface"));
            return;
        }
        wxLogDebug(_("Using Direct3D 9"));
    }

    // Get display mode
    D3DDISPLAYMODE d3ddm;
    hr = d3d->GetAdapterDisplayMode(D3DADAPTER_DEFAULT, &d3ddm);
    if (FAILED(hr)) {
        wxLogError(_("Failed to get adapter display mode: 0x%08X"), hr);
        return;
    }

    // Set up present parameters
    D3DPRESENT_PARAMETERS d3dpp;
    ZeroMemory(&d3dpp, sizeof(d3dpp));
    d3dpp.Windowed = TRUE;
    d3dpp.BackBufferFormat = d3ddm.Format;
    d3dpp.BackBufferWidth = 0;  // Use window size
    d3dpp.BackBufferHeight = 0; // Use window size
    d3dpp.PresentationInterval = OPTION(kPrefVsync) ?
                                  D3DPRESENT_INTERVAL_ONE :
                                  D3DPRESENT_INTERVAL_IMMEDIATE;

    const wxChar* final_swap_effect = wxT("UNKNOWN"); // Variable to log the successful swap effect

    // Try up to 2 times: FlipEx first (if D3D9Ex), then Discard
    for (int swap_attempt = 0; swap_attempt < 2; swap_attempt++) {
        // First attempt with D3D9Ex: try FlipEx, otherwise use Discard
        if (swap_attempt == 0 && using_d3d9ex) {
            d3dpp.SwapEffect = D3DSWAPEFFECT_FLIPEX;
            d3dpp.BackBufferCount = 2;
        } else {
            if (swap_attempt == 1) wxLogDebug(_("FlipEx not supported, falling back to Discard swap effect"));
            d3dpp.SwapEffect = D3DSWAPEFFECT_DISCARD;
            d3dpp.BackBufferCount = 0;
        }

        // Create Direct3D device - try hardware vertex processing first
        hr = d3d->CreateDevice(
                D3DADAPTER_DEFAULT,
                D3DDEVTYPE_HAL,
                (HWND)GetHandle(),
                D3DCREATE_HARDWARE_VERTEXPROCESSING,
                &d3dpp,
                &device
            );

        if (FAILED(hr)) {
            wxLogDebug(_("Hardware vertex processing not available, falling back to software"));

            // Fallback to software vertex processing
            hr = d3d->CreateDevice(
                    D3DADAPTER_DEFAULT,
                    D3DDEVTYPE_HAL,
                    (HWND)GetHandle(),
                    D3DCREATE_SOFTWARE_VERTEXPROCESSING,
                    &d3dpp,
                    &device
                );
        }

        // If succeeded or not using D3D9Ex, break out
        if (SUCCEEDED(hr) || !using_d3d9ex) {
            if (SUCCEEDED(hr)) {
                // Record the successful swap effect for logging
                final_swap_effect = (d3dpp.SwapEffect == D3DSWAPEFFECT_FLIPEX) ? wxT("FLIPEX") : wxT("DISCARD");
            }
            break;
        }
    }

    if (FAILED(hr)) {
        wxLogError(_("Failed to create Direct3D device: 0x%08X"), hr);
        return;
    }

    // Log the successful device creation along with the final swap effect
    wxLogDebug(_("Direct3D 9%s device created successfully (SwapEffect: %s)"),
               using_d3d9ex ? wxT("Ex") : wxT(""),
               final_swap_effect);
}

DXDrawingPanel::~DXDrawingPanel()
{
    if (texture) {
        texture->Release();
        texture = NULL;
    }
    if (device) {
        device->Release();
        device = NULL;
    }
    if (d3d) {
        d3d->Release();
        d3d = NULL;
    }
}

void DXDrawingPanel::DrawingPanelInit()
{
    DrawingPanelBase::DrawingPanelInit();

    // No Direct3D 9 device -> setup (done in the constructor) failed; flag it so
    // GameArea falls back to the next renderer in the priority list.
    if (!device) {
        init_failed_ = true;
        return;
    }

    // Calculate texture size (use actual scaled size)
    texture_width = (int)std::ceil(width * scale);
    texture_height = (int)std::ceil(height * scale);

    wxLogDebug(_("DXDrawingPanel initialized: %dx%d (scale: %f)"),
               texture_width, texture_height, scale);
}

bool DXDrawingPanel::ResetDevice()
{
    if (!device || !d3d) {
        return false;
    }

    // Release texture before reset (required for D3DPOOL_DEFAULT resources)
    if (texture) {
        texture->Release();
        texture = NULL;
        texture_width = 0;
        texture_height = 0;
    }

    // Get current display mode
    D3DDISPLAYMODE d3ddm;
    HRESULT hr = d3d->GetAdapterDisplayMode(D3DADAPTER_DEFAULT, &d3ddm);
    if (FAILED(hr)) {
        wxLogError(_("Failed to get adapter display mode for reset: 0x%08X"), hr);
        return false;
    }

    // Get current client size
    wxSize client_size = GetClientSize();

    // Set up present parameters
    D3DPRESENT_PARAMETERS d3dpp;
    ZeroMemory(&d3dpp, sizeof(d3dpp));
    d3dpp.Windowed = TRUE;
    d3dpp.BackBufferFormat = d3ddm.Format;
    d3dpp.BackBufferWidth = client_size.GetWidth();
    d3dpp.BackBufferHeight = client_size.GetHeight();
    d3dpp.PresentationInterval = OPTION(kPrefVsync) ?
                                  D3DPRESENT_INTERVAL_ONE :
                                  D3DPRESENT_INTERVAL_IMMEDIATE;

    const wxChar* attempted_swap_effect = wxT("DISCARD"); // Variable to track the attempted/final swap effect

    // Apply SwapEffect logic based on D3D9Ex usage (which was determined in the constructor)
    if (using_d3d9ex) {
        // Try FlipEx first, as it's the preferred mode for D3D9Ex
        d3dpp.SwapEffect = D3DSWAPEFFECT_FLIPEX;
        d3dpp.BackBufferCount = 2;
        attempted_swap_effect = wxT("FLIPEX");
    } else {
        // Fall back to standard Discard for regular D3D9
        d3dpp.SwapEffect = D3DSWAPEFFECT_DISCARD;
        d3dpp.BackBufferCount = 0;
    }

    wxLogDebug(_("Attempting Direct3D device reset (SwapEffect: %s)"), attempted_swap_effect);

    // Reset the device with current window size
    hr = device->Reset(&d3dpp);

    // If Reset with FlipEx fails on D3D9Ex, try Discard as a fallback for the reset
    if (FAILED(hr) && using_d3d9ex && d3dpp.SwapEffect == D3DSWAPEFFECT_FLIPEX) {
        wxLogDebug(_("Reset with FlipEx failed, retrying with Discard swap effect"));
        d3dpp.SwapEffect = D3DSWAPEFFECT_DISCARD;
        d3dpp.BackBufferCount = 0;
        hr = device->Reset(&d3dpp);

        if (SUCCEEDED(hr)) {
            // Update logging variable to reflect the successful fallback
            attempted_swap_effect = wxT("DISCARD (Fallback)");
        }
    }

    if (FAILED(hr)) {
        wxLogError(_("Failed to reset Direct3D device: 0x%08X"), hr);
        return false;
    }

    // Log the successful reset along with the final swap effect used
    wxLogDebug(_("Direct3D device reset successfully (Final SwapEffect: %s)"), attempted_swap_effect);
    return true;
}

void DXDrawingPanel::OnSize(wxSizeEvent& ev)
{
    if (device) {
        // Reset device to apply new back buffer size
        ResetDevice();
    }

    ev.Skip();
}

void DXDrawingPanel::DrawArea(wxWindowDC& dc)
{
    (void)dc; // unused params

    if (!device) {
        return;
    }

    if (!did_init) {
        DrawingPanelInit();
    }

    if (!todraw) {
        // Clear screen if no data to draw
        device->Clear(0, NULL, D3DCLEAR_TARGET, D3DCOLOR_XRGB(0, 0, 0), 1.0f, 0);
        if (using_d3d9ex)
            ((IDirect3DDevice9Ex*)device)->PresentEx(NULL, NULL, NULL, NULL, 0);
        else
            device->Present(NULL, NULL, NULL, NULL);
        return;
    }

    // Determine texture format based on output format
    D3DFORMAT tex_format;

    if (out_16) {
        tex_format = D3DFMT_R5G6B5;
    } else {
        // out_24 or 32-bit - convert to 32-bit XRGB for D3D
        tex_format = D3DFMT_X8R8G8B8;
    }

    int scaled_width = (int)std::ceil(width * scale);
    int scaled_height = (int)std::ceil(height * scale);

    // Create or recreate texture if size changed
    if (!texture || texture_width != scaled_width || texture_height != scaled_height) {
        if (texture) {
            texture->Release();
            texture = NULL;
        }

        HRESULT hr = device->CreateTexture(
            scaled_width,
            scaled_height,
            1,
            D3DUSAGE_DYNAMIC,
            tex_format,
            D3DPOOL_DEFAULT,
            &texture,
            NULL
        );

        if (FAILED(hr)) {
            wxLogError(_("Failed to create texture: 0x%08X"), hr);
            return;
        }

        texture_width = scaled_width;
        texture_height = scaled_height;
    }

    // Lock texture and copy pixel data
    D3DLOCKED_RECT locked_rect;
    HRESULT hr = texture->LockRect(0, &locked_rect, NULL, D3DLOCK_DISCARD);
    if (FAILED(hr)) {
        wxLogError(_("Failed to lock texture: 0x%08X"), hr);
        return;
    }

    // Calculate source pitch (bytes per row)
    // Border is scaled by the filter
    int inrb = out_8 ? 4 : out_16 ? 2 : out_24 ? 0 : 1; // border in pixels
    int scaled_border = (int)std::ceil(inrb * scale);
    int src_pitch = scaled_width;
    if (out_8) {
        src_pitch = (scaled_width + scaled_border) * 1;
    } else if (out_16) {
        src_pitch = (scaled_width + scaled_border) * 2;
    } else if (out_24) {
        src_pitch = scaled_width * 3;
    } else {
        // 32-bit
        src_pitch = (scaled_width + scaled_border) * 4;
    }

    // Copy pixel data
    uint8_t* src = todraw;
    uint8_t* dst = (uint8_t*)locked_rect.pBits;

    if (out_8) {
        // 8-bit palette mode - convert to 32-bit
        // Skip 1 row of top border
        src += src_pitch;
        for (int y = 0; y < scaled_height; y++) {
            uint8_t* src_row = src;
            uint8_t* dst_row = dst;
            for (int x = 0; x < scaled_width; x++) {
                uint8_t palIndex = *src_row++;
                // Simple palette expansion (this may need adjustment)
                if (palIndex == 0xff) {
                    dst_row[0] = dst_row[1] = dst_row[2] = 0xff;
                } else {
                    dst_row[0] = (palIndex & 0x3) << 6;       // B
                    dst_row[1] = ((palIndex >> 2) & 0x7) << 5; // G
                    dst_row[2] = ((palIndex >> 5) & 0x7) << 5; // R
                }
                dst_row[3] = 0;
                dst_row += 4;
            }
            src += src_pitch;
            dst += locked_rect.Pitch;
        }
    }
    else if (out_16) {
        // Convert 16-bit to D3D R5G6B5 format.
        uint16_t* src16 = (uint16_t*)src + src_pitch / 2;
        for (int y = 0; y < scaled_height; y++) {
            uint16_t* src_row = src16;
            uint16_t* dst_row = (uint16_t*)dst;
            // Convert RGB555 (R=14:10, G=9:5, B=4:0) to R5G6B5
            for (int x = 0; x < scaled_width; x++, src_row++) {
                uint16_t pixel = *src_row;
                uint8_t r5 = (pixel >> 10) & 0x1f;
                uint8_t g5 = (pixel >> 5) & 0x1f;
                uint8_t b5 = (pixel >> 0) & 0x1f;
                uint8_t g6 = (g5 << 1) | (g5 >> 4);
                *dst_row++ = (r5 << 11) | (g6 << 5) | b5;
            }
            src16 += src_pitch / 2;
            dst += locked_rect.Pitch;
        }
    } else if (out_24) {
        // Convert 24-bit RGB to 32-bit XRGB
        // Skip 1 row of top border
        src += scaled_width * 3;
        for (int y = 0; y < scaled_height; y++) {
            uint8_t* src_row = src;
            uint8_t* dst_row = dst;
            for (int x = 0; x < scaled_width; x++) {
                dst_row[0] = src_row[2]; // B
                dst_row[1] = src_row[1]; // G
                dst_row[2] = src_row[0]; // R
                dst_row[3] = 0;          // X
                src_row += 3;
                dst_row += 4;
            }
            src += src_pitch;
            dst += locked_rect.Pitch;
        }
    } else {
        // 32-bit - convert RGBA to BGRX (swap R and B)
        // Skip 1 row of top border
        src += src_pitch;
        for (int y = 0; y < scaled_height; y++) {
            uint8_t* src_row = src;
            uint8_t* dst_row = dst;
            for (int x = 0; x < scaled_width; x++) {
                dst_row[0] = src_row[2]; // B
                dst_row[1] = src_row[1]; // G
                dst_row[2] = src_row[0]; // R
                dst_row[3] = src_row[3]; // A/X
                src_row += 4;
                dst_row += 4;
            }
            src += src_pitch;
            dst += locked_rect.Pitch;
        }
    }

    texture->UnlockRect(0);

    // Begin rendering
    device->BeginScene();

    // Clear background
    device->Clear(0, NULL, D3DCLEAR_TARGET, D3DCOLOR_XRGB(0, 0, 0), 1.0f, 0);

    // Set texture
    device->SetTexture(0, texture);

    // Set texture filtering
    D3DTEXTUREFILTERTYPE filter = OPTION(kDispBilinear) ?
                                   D3DTEXF_LINEAR : D3DTEXF_POINT;
    device->SetSamplerState(0, D3DSAMP_MAGFILTER, filter);
    device->SetSamplerState(0, D3DSAMP_MINFILTER, filter);

    // Disable lighting
    device->SetRenderState(D3DRS_LIGHTING, FALSE);

    // Set up orthographic projection for 2D rendering
    device->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1);

    // Get window client size
    wxSize client_size = GetClientSize();
    float win_width = (float)client_size.GetWidth();
    float win_height = (float)client_size.GetHeight();

    // Calculate dimensions based on aspect ratio setting
    float render_width, render_height;
    float offset_x = 0.0f, offset_y = 0.0f;

    if (OPTION(kDispStretch)) {
        // Retain aspect ratio - add letterboxing
        float tex_aspect = (float)scaled_width / (float)scaled_height;
        float win_aspect = win_width / win_height;

        if (win_aspect > tex_aspect) {
            // Window is wider than texture
            render_height = win_height;
            render_width = win_height * tex_aspect;
            offset_x = (win_width - render_width) / 2.0f;
        } else {
            // Window is taller than texture
            render_width = win_width;
            render_height = win_width / tex_aspect;
            offset_y = (win_height - render_height) / 2.0f;
        }
    } else {
        // Stretch to fill - ignore aspect ratio
        render_width = win_width;
        render_height = win_height;
    }

    // Define vertices for textured quad
    struct Vertex {
        float x, y, z, rhw;
        float u, v;
    };

    Vertex vertices[4] = {
        { offset_x,              offset_y,               0.0f, 1.0f, 0.0f, 0.0f },
        { offset_x + render_width, offset_y,               0.0f, 1.0f, 1.0f, 0.0f },
        { offset_x + render_width, offset_y + render_height, 0.0f, 1.0f, 1.0f, 1.0f },
        { offset_x,              offset_y + render_height, 0.0f, 1.0f, 0.0f, 1.0f }
    };

    // Draw the quad
    device->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, vertices, sizeof(Vertex));

    device->EndScene();

    // Present the frame
    if (using_d3d9ex)
        ((IDirect3DDevice9Ex*)device)->PresentEx(NULL, NULL, NULL, NULL, 0);
    else
        device->Present(NULL, NULL, NULL, NULL);
}
#endif
        
#ifndef NO_FFMPEG
static const wxString media_err(recording::MediaRet ret)
{
    switch (ret) {
        case recording::MRET_OK:
            return wxT("");

        case recording::MRET_ERR_NOMEM:
            return _("Memory allocation error");
                    
        case recording::MRET_ERR_NOCODEC:
            return _("Error initializing codec");
                    
        case recording::MRET_ERR_FERR:
            return _("Error writing to output file");
                    
        case recording::MRET_ERR_FMTGUESS:
            return _("Can't guess output format from file name");

        default:
            //    case MRET_ERR_RECORDING:
            //    case MRET_ERR_BUFSIZE:
            return _("Programming error; aborting!");
    }
}
        
void GameArea::StartVidRecording(const wxString& fname)
{
    recording::MediaRet ret;

    // ffmpeg writes through stdio and guesses the container from the file name,
    // neither of which works for an Android content:// URI, so record to a local
    // staging file and hand it over to the picked document when we stop.
    const wxString out_name = VbamStageAndroidOutputFile(fname, wxEmptyString);

    vid_rec.SetSampleRate(soundGetSampleRate());
    if ((ret = vid_rec.Record(UTF8(out_name), basic_width, basic_height,
                                systemColorDepth))
        != recording::MRET_OK) {
        VbamDiscardAndroidOutputFile(out_name);
        wxLogError(_("Unable to begin recording to %s (%s)"), fname.mb_str(),
                    media_err(ret));
    }
    else {
        vid_rec_file = out_name;
        MainFrame* mf = wxGetApp().frame;
        mf->cmd_enable &= ~(CMDEN_NVREC | CMDEN_NREC_ANY);
        mf->cmd_enable |= CMDEN_VREC;
        mf->enable_menus();
    }
}

void GameArea::StopVidRecording()
{
    vid_rec.Stop();
    FinishVidRecording();
    MainFrame* mf = wxGetApp().frame;
    mf->cmd_enable &= ~CMDEN_VREC;
    mf->cmd_enable |= CMDEN_NVREC;

    if (!(mf->cmd_enable & (CMDEN_VREC | CMDEN_SREC)))
        mf->cmd_enable |= CMDEN_NREC_ANY;

    mf->enable_menus();
}

// Transfers a finished video recording to the document the user picked, for the
// cases where recording is torn down without going through StopVidRecording():
// unloading the game, and an encoder error mid-recording. A no-op unless the
// output was staged, which only ever happens on Android.
void GameArea::FinishVidRecording()
{
    if (vid_rec_file.empty())
        return;

    const wxString staged = vid_rec_file;
    vid_rec_file.clear();

    if (!VbamCommitAndroidOutputFile(staged))
        wxLogError(_("Error writing to output file"));
}

void GameArea::StartSoundRecording(const wxString& fname)
{
    recording::MediaRet ret;

    const wxString out_name = VbamStageAndroidOutputFile(fname, wxEmptyString);

    snd_rec.SetSampleRate(soundGetSampleRate());
    if ((ret = snd_rec.Record(UTF8(out_name))) != recording::MRET_OK) {
        VbamDiscardAndroidOutputFile(out_name);
        wxLogError(_("Unable to begin recording to %s (%s)"), fname.mb_str(),
                    media_err(ret));
    }
    else {
        snd_rec_file = out_name;
        MainFrame* mf = wxGetApp().frame;
        mf->cmd_enable &= ~(CMDEN_NSREC | CMDEN_NREC_ANY);
        mf->cmd_enable |= CMDEN_SREC;
        mf->enable_menus();
    }
}

void GameArea::StopSoundRecording()
{
    snd_rec.Stop();
    FinishSoundRecording();
    MainFrame* mf = wxGetApp().frame;
    mf->cmd_enable &= ~CMDEN_SREC;
    mf->cmd_enable |= CMDEN_NSREC;

    if (!(mf->cmd_enable & (CMDEN_VREC | CMDEN_SREC)))
        mf->cmd_enable |= CMDEN_NREC_ANY;

    mf->enable_menus();
}

// See FinishVidRecording().
void GameArea::FinishSoundRecording()
{
    if (snd_rec_file.empty())
        return;

    const wxString staged = snd_rec_file;
    snd_rec_file.clear();

    if (!VbamCommitAndroidOutputFile(staged))
        wxLogError(_("Error writing to output file"));
}

void GameArea::AddFrame(const uint16_t* data, int length)
{
    recording::MediaRet ret;

    if ((ret = vid_rec.AddFrame(data, length)) != recording::MRET_OK) {
        wxLogError(_("Error in audio / video recording (%s); aborting"),
                    media_err(ret));
        StopVidRecording();
    }

    if ((ret = snd_rec.AddFrame(data, length)) != recording::MRET_OK) {
        wxLogError(_("Error in audio recording (%s); aborting"), media_err(ret));
        StopSoundRecording();
    }
}

void GameArea::AddFrame(const uint8_t* data)
{
    recording::MediaRet ret;

    if ((ret = vid_rec.AddFrame(data)) != recording::MRET_OK) {
        wxLogError(_("Error in video recording (%s); aborting"), media_err(ret));
        StopVidRecording();
    }
}
#endif
        
void GameArea::MouseEvent(wxMouseEvent& ev)
{
    mouse_active_time = systemGetClock();
            
    wxPoint cur_pos = wxGetMousePosition();
            
    // Ignore small movements.
    if (!ev.Moving() || (std::abs(cur_pos.x - mouse_last_pos.x) >= 11 && std::abs(cur_pos.y - mouse_last_pos.y) >= 11)) {
        ShowPointer();
        ShowMenuBar();
    }
            
    mouse_last_pos = cur_pos;
            
    ev.Skip();
}
        
void GameArea::ShowPointer()
{
    if (!pointer_blanked || fullscreen) return;
            
    pointer_blanked = false;
            
    SetCursor(wxNullCursor);
            
    if (panel)
        panel->GetWindow()->SetCursor(wxNullCursor);
}
        
void GameArea::HidePointer()
{
    if (pointer_blanked || !main_frame) return;
            
    // FIXME: make time configurable
    if ((fullscreen || (systemGetClock() - mouse_active_time) > 3000) &&
        !(main_frame->MenusOpened() || main_frame->DialogOpened())) {
        pointer_blanked = true;
        SetCursor(wxCursor(wxCURSOR_BLANK));
                
        // wxGTK requires that subwindows get the cursor as well
        if (panel)
            panel->GetWindow()->SetCursor(wxCursor(wxCURSOR_BLANK));
    }
}
        
        // We do not hide the menubar on mac, on mac it is not part of the main frame
        // and the user can adjust hiding behavior herself.
void GameArea::HideMenuBar()
{
#if defined(__WXQT__) && defined(__ANDROID__)
    // On Android the menu bar is the activity's action bar, and hiding it is a
    // clickable toggle (kUIHideMenuBar), not a mouse-idle timeout: there is no
    // mouse, and touches synthesize the mouse events that would keep un-hiding
    // it. Re-assert the chosen state instead (a cached no-op when unchanged);
    // the on-screen popup menu carries a check item to bring the bar back.
    VbamSetAndroidMenuBarHidden(gopts.hide_menu_bar);
    menu_bar_hidden = gopts.hide_menu_bar;
#elif !defined(__WXMAC__)
    if (!main_frame || menu_bar_hidden || !gopts.hide_menu_bar) return;

    if (((systemGetClock() - mouse_active_time) > 3000) && !main_frame->MenusOpened()) {
#ifdef __WXMSW__
        current_hmenu = static_cast<HMENU>(main_frame->GetMenuBar()->GetHMenu());
        ::SetMenu(main_frame->GetHandle(), NULL);
#else
        main_frame->GetMenuBar()->Hide();
#endif
        SendSizeEvent();
        menu_bar_hidden = true;
    }
#endif
}

void GameArea::ShowMenuBar()
{
#if defined(__WXQT__) && defined(__ANDROID__)
    // Driven by the toggle, not by mouse activity; see HideMenuBar().
    VbamSetAndroidMenuBarHidden(gopts.hide_menu_bar);
    menu_bar_hidden = gopts.hide_menu_bar;
#elif !defined(__WXMAC__)
    if (!main_frame || !menu_bar_hidden) return;

#ifdef __WXMSW__
    if (current_hmenu != NULL) {
        ::SetMenu(main_frame->GetHandle(), current_hmenu);
        current_hmenu = NULL;
    }
#else
    main_frame->GetMenuBar()->Show();
#endif
    SendSizeEvent();
    menu_bar_hidden = false;
#endif
}
        
void GameArea::OnGBBorderChanged(config::Option* option) {
    if (game_type() == IMAGE_GB && CurrentGB().gbSgbMode) {
        if (option->GetBool()) {
            AddBorder();
            CurrentGB().gbSgbRenderBorder();
        } else {
            DelBorder();
        }
    }
}
        
bool GameArea::HdrEffective() const {
    return panel && panel->HdrActive();
}

void GameArea::ApplyAutoColorCorrection() {
    if (!OPTION(kDispColorCorrectionAuto))
        return;
    // Follow the effective output, not the raw preference: HDR may be enabled in
    // the options but unavailable on this display, in which case we output SDR.
    const bool hdr_effective =
        hdr::HdrForWindow() && !hdr_reverted_to_sdr_ && OPTION(kDispHDR);
    const auto wanted = hdr_effective
                            ? config::ColorCorrectionProfile::kRec2020
                            : config::ColorCorrectionProfile::kSRGB;
    if (OPTION(kDispColorCorrectionProfile) != wanted)
        OPTION(kDispColorCorrectionProfile) = wanted;
}

bool GameArea::IsHdrCapableRenderer(config::RenderMethod m) const {
    using RM = config::RenderMethod;
#ifndef NO_VULKAN
    if (m == RM::kVulkan) return VbamVulkanRuntimeAvailable();
#endif
#if defined(__WXMSW__) && !defined(NO_D3D12)
    if (m == RM::kDirect3d12) return true;
#endif
#if defined(__WXMAC__)
#ifndef NO_METAL
    if (m == RM::kMetal) return true;
#endif
    if (m == RM::kQuartz2d) return true;  // CoreGraphics EDR
    if (m == RM::kSimple) return true;    // Simple is the Quartz2D driver on macOS
#endif
#if defined(__WXGTK__) && defined(HAVE_WAYLAND_CM)
    // On Wayland, Simple is the software shm BT.2020 PQ driver (HDR-capable);
    // on X11 it is the XOrg deep-color driver (not HDR), so gate on Wayland.
    if (m == RM::kSimple && IsWayland()) return true;
#endif
#if defined(__WXMSW__) && !defined(NO_D3D11)
    if (m == RM::kSimple) return true;    // D3D11 software HDR path
#endif
#if !defined(NO_OGL) && defined(HAVE_WAYLAND_EGL)
    if (m == RM::kOpenGL) return true;    // Wayland EGL only
#endif
#ifdef VBAM_GLES_WAYLAND_PANEL
    // Its own Wayland subsurface, tagged BT.2020 PQ; X11 cannot signal HDR.
    if (m == RM::kGLES) return IsWayland();
#endif
#ifdef ENABLE_SDL3
    if (m == RM::kSDL) return true;
#endif
    return false;
}

bool GameArea::HdrEffectivelyAvailable() const {
    return hdr::HdrAvailable() && !hdr_reverted_to_sdr_;
}

// static
config::RenderMethod GameArea::RenderMethodForDlssNr(config::RenderMethod method) {
#if defined(__WXMSW__) && defined(VBAM_ENABLE_DLSS_NR) && !defined(NO_D3D12)
    if (method == config::RenderMethod::kSDL && VbamWindowsIsWin10OrGreater())
        return config::RenderMethod::kDirect3d12;
#endif
    return method;
}

bool GameArea::RenderMethodHiddenForHdr(config::RenderMethod m) const {
    if (!OPTION(kDispHDR) || !HdrEffectivelyAvailable())
        return false;
    // Hidden if it can't do HDR, or it tried and failed this session.
    return !IsHdrCapableRenderer(m) || hdr_failed_renderers_.count(m) != 0;
}

void GameArea::ScheduleWindowDisplaysCheck() {
    window_displays_timer_.StartOnce(250);
}

void GameArea::RecheckWindowDisplays() {
    const hdr::WindowDisplays displays = hdr::QueryWindowDisplays();
    if (!displays.known)
        return;  // X11, or no window yet: nothing to go on, keep what we have

    const bool was_hdr = hdr::WindowOnHdrDisplays();
    hdr::SetWindowOnHdrDisplays(displays.all_hdr);
    const uint32_t peak = hdr::DisplayPeakNits();
    const float min_nits = hdr::DisplayMinNits();
    const bool range_changed = peak != window_peak_nits_ || min_nits != window_min_nits_;
    window_peak_nits_ = peak;
    window_min_nits_ = min_nits;

    // The color-correction profile follows the effective output (Rec.2020 into
    // HDR, sRGB into SDR).
    ApplyAutoColorCorrection();

    if (!panel || !OPTION(kDispHDR) || !hdr::HdrAvailable())
        return;
    if (was_hdr != displays.all_hdr) {
        // The renderers choose an HDR or SDR surface when the panel is made.
        wxLogDebug(wxT("Window moved %s HDR display(s); recreating the panel."),
                   displays.all_hdr ? wxT("onto") : wxT("off"));
        ReinitPanel();
    } else if (range_changed && panel->HdrActive()) {
        panel->UpdateHdrState();
    }
}

void GameArea::EvaluateHdrRenderer() {
    if (!OPTION(kDispHDR) || !hdr::HdrForWindow() || !panel)
        return;
    if (panel->HdrActive()) {
        hdr_reverted_to_sdr_ = false;  // working -- clear any stale session revert
        return;
    }
    if (hdr_reverted_to_sdr_)
        return;  // already gave up this session; don't keep retrying/looping

    const config::RenderMethod current = OPTION(kDispRenderMethod);

    // An HDR swapchain's BT.2020 PQ color-space support can't be confirmed until
    // the window is composited on the HDR output, which may not have happened
    // when this panel latched its HDR state at construction -- a freshly shown
    // window, and especially the very first panel at startup. So an HDR-capable
    // renderer can come up reporting SDR purely because it was checked too early.
    // Before abandoning the user's choice for a different renderer, give it one
    // second chance: recreate its panel now that the window is up (this is the
    // same moment a fallback renderer would have been created, by which point the
    // output is ready). If it still can't present HDR after that, fall through to
    // the normal fallback below.
    if (IsHdrCapableRenderer(current) &&
        hdr_retried_renderers_.count(current) == 0) {
        hdr_retried_renderers_.insert(current);
        wxLogDebug(wxT("HDR-capable renderer reported SDR on first init; "
                       "recreating it once before falling back."));
        ReinitPanel();  // recreate the same renderer; HDR re-evaluated next idle
        return;
    }

    // This renderer failed to present HDR; record it and try another. Iterate in
    // order of preference (most robust native HDR backend first) rather than
    // RenderMethod enum order: e.g. on Linux that means Vulkan before SDL, since
    // SDL's HDR path is the least reliable and shouldn't be picked over Vulkan
    // just because it has a lower enum value.
    hdr_failed_renderers_.insert(current);

    using RM = config::RenderMethod;
    static const RM kHdrPreference[] = {
#if defined(__WXMSW__) && !defined(NO_D3D12)
        RM::kDirect3d12,
#endif
#if defined(__WXMAC__) && !defined(NO_METAL)
        RM::kMetal,
#endif
#ifndef NO_VULKAN
        RM::kVulkan,
#endif
#ifdef VBAM_GLES_WAYLAND_PANEL
        RM::kGLES,
#endif
#if !defined(NO_OGL) && defined(HAVE_WAYLAND_EGL)
        RM::kOpenGL,
#endif
#ifdef ENABLE_SDL3
        RM::kSDL,
#endif
#if defined(__WXMAC__) || (defined(__WXGTK__) && defined(HAVE_WAYLAND_CM)) || \
    (defined(__WXMSW__) && !defined(NO_D3D11))
        // Software HDR last resort: Quartz2D EDR (macOS), shm BT.2020 PQ
        // (Wayland) or D3D11 (Windows). IsHdrCapableRenderer() filters it out
        // where Simple isn't HDR-capable (e.g. X11).
        RM::kSimple,
#endif
    };

    for (const RM m : kHdrPreference) {
        if (m != OPTION(kDispRenderMethod) && IsHdrCapableRenderer(m) &&
            hdr_failed_renderers_.count(m) == 0 &&
            render_init_failed_.count(m) == 0) {
            // Expected, silent fallback (e.g. OpenGL HDR is NVIDIA-only, so on
            // Mesa we transparently move to Vulkan). Debug-level, not a dialog.
            // Skip renderers that failed to initialize at all (render_init_failed_)
            // so an HDR-capable-but-broken renderer isn't picked in a loop with
            // EvaluateRenderer.
            wxLogDebug(wxT("HDR renderer failed; trying another HDR renderer."));
            OPTION(kDispRenderMethod) = m;  // observer schedules a panel reset
            return;
        }
    }

    // Every HDR-capable renderer failed: fall back to SDR for this session.
    // Leave the HDR option in "auto" (true) -- only the user turns it off. The
    // checkbox stays checked and the dialog shows a warning; output is SDR. But
    // reflect SDR in the auto color-correction profile (HDR would have used
    // Rec2020) so colors aren't corrected for a wide gamut we aren't presenting.
    wxLogDebug(wxT("No renderer could present HDR; reverting to SDR for this session."));
    hdr_reverted_to_sdr_ = true;
    if (OPTION(kDispColorCorrectionAuto))
        OPTION(kDispColorCorrectionProfile) = config::ColorCorrectionProfile::kSRGB;
}

void GameArea::EvaluateRenderer() {
    if (!panel || !panel->DrawingInitFailed())
        return;

    // The SDL render method is a meta-renderer that selects and falls back among
    // its own backends internally (and the dialog steers its backend picker).
    // Don't pull the user off an explicitly chosen SDL onto a different native
    // render method on an init hiccup -- a transient failure during a panel
    // reset (e.g. toggling deep color) would otherwise bounce SDL to the first
    // working method in the priority list (Vulkan), abandoning the SDL choice.
    if (OPTION(kDispRenderMethod) == config::RenderMethod::kSDL)
        return;

    using RM = config::RenderMethod;
    // Per-platform renderer priority. Only methods compiled in on this platform
    // appear (the #if guards mirror the RenderMethod enum and NewPanelForRender-
    // Method cases), so the list is exactly:
    //   Windows: DX12, Vulkan, SDL, OpenGL, Direct3D 9, Simple
    //   macOS:   Metal, Vulkan, SDL, OpenGL, Simple
    //   Linux:   Vulkan, SDL, OpenGL ES (ENABLE_GLES), OpenGL, Simple
    //   Android: OpenGL ES (ENABLE_GLES), Simple
    static const RM kRendererPriority[] = {
#if defined(VBAM_ENABLE_GLES) && defined(__ANDROID__)
        // Android: GLES is the only accelerated renderer, Simple the only other
        // entry (SDL video and desktop OpenGL don't work under wxQt/Android).
        RM::kGLES,
#endif
#if defined(__WXMSW__) && !defined(NO_D3D12)
        RM::kDirect3d12,
#endif
#if defined(__WXMAC__) && !defined(NO_METAL)
        RM::kMetal,
#endif
#ifndef NO_VULKAN
        RM::kVulkan,
#endif
        RM::kSDL,
#if defined(VBAM_ENABLE_GLES) && !defined(__ANDROID__)
        // Before desktop OpenGL: the GLES panel draws through a shader, where
        // the OpenGL one is fixed-function GL, and it is the one that works on
        // the systems (ARM boards) with OpenGL ES and no desktop GL.
        RM::kGLES,
#endif
#ifndef NO_OGL
        RM::kOpenGL,
#endif
#if defined(__WXMSW__) && !defined(NO_D3D)
        RM::kDirect3d,  // legacy D3D9, after OpenGL
#endif
        RM::kSimple,
    };

    // Record the failed renderer and switch to the next one not yet tried. The
    // option write fires the render observer, which resets the panel; the next
    // OnIdle recreates it with the new renderer and re-evaluates.
    render_init_failed_.insert(OPTION(kDispRenderMethod));
    for (const RM m : kRendererPriority) {
#ifndef NO_VULKAN
        // Skip Vulkan when its loader is absent at run time (delay-loaded, not
        // present) -- selecting it would fault on the first delay-loaded call.
        if (m == RM::kVulkan && !VbamVulkanRuntimeAvailable())
            continue;
#endif
        if (m != OPTION(kDispRenderMethod) && render_init_failed_.count(m) == 0) {
            wxLogInfo(_("Renderer failed to initialize; trying the next available renderer."));
            OPTION(kDispRenderMethod) = m;  // observer schedules a panel reset
            return;
        }
    }

    // Nothing left to try: keep the (non-working) panel rather than loop. The
    // user will see a blank/error frame, but every fallback was exhausted.
    wxLogError(_("No renderer could be initialized."));
}

bool GameArea::DeepColorEffectivelyAvailable() const {
    return hdr::DeepColor10Available() && !deep_color_reverted_;
}

bool GameArea::IsDeepColorCapableRenderer(config::RenderMethod m) const {
    using RM = config::RenderMethod;
#if !defined(NO_OGL)
    if (m == RM::kOpenGL) return true;
#endif
#if defined(VBAM_ENABLE_GLES) && defined(__WXGTK__)
    // A 10-bit EGL config on a depth-30 visual, on its own X11 child window.
    if (m == RM::kGLES) return !IsWayland();
#endif
#ifndef NO_VULKAN
    if (m == RM::kVulkan) return VbamVulkanRuntimeAvailable();
#endif
#ifdef ENABLE_SDL3
    // The SDL3 renderer can present a 10-bit SDR surface on X11 when the chosen
    // backend advertises a 2101010 texture format (verified at panel init). If
    // the selected SDL backend turns out not to, EvaluateDeepColorRenderer
    // records the failure and moves on, like any other capable renderer.
    if (m == RM::kSDL) return true;
#endif
#ifdef __WXGTK__
    // On X11 the Simple renderer is backed by the native XOrg driver, which
    // presents a 10-bit deep-color surface on a depth-30 screen. (On Wayland
    // deep color is never available, so this is moot there.)
    if (m == RM::kSimple) return true;
#endif
    return false;
}

bool GameArea::RenderMethodHiddenForDeepColor(config::RenderMethod m) const {
    if (!OPTION(kDispDeepColor) || !DeepColorEffectivelyAvailable())
        return false;
    // Hidden if it can't present 10-bit, or it tried and failed this session.
    return !IsDeepColorCapableRenderer(m) || deep_color_failed_renderers_.count(m) != 0;
}

void GameArea::EvaluateDeepColorRenderer() {
    if (!OPTION(kDispDeepColor) || !hdr::DeepColor10Available() || !panel)
        return;
    if (panel->DeepColorActive()) {
        deep_color_reverted_ = false;  // working -- clear any stale session revert
        return;
    }
    if (deep_color_reverted_)
        return;  // already gave up this session; don't keep retrying/looping

    // The SDL renderer manages its own 10-bit-capable backend: the panel
    // substitutes a 2101010-capable backend (vulkan) internally and the dialog
    // steers the backend picker to "default". So never switch the render method
    // away from a deep-color-capable SDL build -- it presents 10-bit through its
    // own backend once the source is 32-bit, and a transient inactive state
    // (e.g. a 16-bit source) must not bounce the user onto the native Vulkan
    // renderer. An SDL2 build (where kSDL is not deep-color-capable) still falls
    // through and switches, as it genuinely cannot present 10-bit.
    if (OPTION(kDispRenderMethod) == config::RenderMethod::kSDL &&
        IsDeepColorCapableRenderer(config::RenderMethod::kSDL))
        return;

    // The active renderer did not present 10-bit -- either it isn't capable
    // (simple/wx, SDL) or it is capable but failed to obtain a 10-bit surface.
    // Record it and move to another capable renderer, preferring the most
    // robust native backend, so enabling deep color while on a non-capable
    // renderer transparently switches to one that works.
    deep_color_failed_renderers_.insert(OPTION(kDispRenderMethod));

    using RM = config::RenderMethod;
    static const RM kDeepColorPreference[] = {
#ifndef NO_VULKAN
        RM::kVulkan,
#endif
#if defined(VBAM_ENABLE_GLES) && defined(__WXGTK__)
        RM::kGLES,
#endif
#if !defined(NO_OGL)
        RM::kOpenGL,
#endif
#if defined(__WXGTK__)
        RM::kSimple,  // software (XOrg 10-bit) -- last resort
#endif
    };

    for (const RM m : kDeepColorPreference) {
        if (m != OPTION(kDispRenderMethod) && IsDeepColorCapableRenderer(m) &&
            deep_color_failed_renderers_.count(m) == 0 &&
            render_init_failed_.count(m) == 0) {  // skip init-failed renderers
            wxLogDebug(wxT("Deep-color renderer failed; trying another renderer."));
            OPTION(kDispRenderMethod) = m;  // observer schedules a panel reset
            return;
        }
    }

    // Every capable renderer failed to present 10-bit: fall back to ordinary
    // 8-bit SDR for this session. Leave the option in "auto" (true) -- only the
    // user turns it off; the checkbox stays checked and the dialog shows a
    // warning.
    wxLogInfo(_("No renderer could present 10-bit deep color; using 8-bit for this session."));
    deep_color_reverted_ = true;
}

DrawingPanelBase* GameArea::NewPanelForRenderMethod(config::RenderMethod method) {
#if defined(__ANDROID__)
    // wxQt/Android renders in-tree via a GLES2 QOpenGLWidget (GLESDrawingPanel).
    // A separate SDL SurfaceView is composited behind Qt's own rendering surface
    // and never shows, and the legacy desktop-GL panel can't run on GLES2, so
    // kGLES is the only accelerated method here; the software Simple renderer
    // uses the plain wx (BasicDrawingPanel) path. Any other saved method
    // (OpenGL/SDL/Vulkan/... from a config written on another platform, or by an
    // Android build made before kGLES existed) maps to the GLES panel.
    // Every branch returns: none of the desktop panels below can be constructed
    // on Android, so control must never reach them.
#if defined(VBAM_ENABLE_GLES)
    if (method != config::RenderMethod::kSimple) {
        return new GLESDrawingPanel(this, basic_width, basic_height);
    }
#endif
    // Simple, or GLES compiled out (ENABLE_GLES=OFF), which leaves the software
    // renderer as the only output module.
    return new BasicDrawingPanel(this, basic_width, basic_height);
#endif  // defined(__ANDROID__)
#if defined(__WXRETRO68__)
    // Classic Mac OS: no GL, Vulkan or Metal. Simple and SDL when asked for
    // (the Retro68 SDL draws into the frame's Mac window, at this panel; see
    // retro68/sdl-panel.h); QuickDraw for anything else (a method saved on
    // another platform included). The QuickDraw panel falls back to the
    // Simple path itself when it cannot get a GWorld.
    if (method == config::RenderMethod::kSimple)
        return new BasicDrawingPanel(this, basic_width, basic_height);
    if (method == config::RenderMethod::kSDL)
        return new SDLDrawingPanel(this, basic_width, basic_height);
    return new QuickDrawDrawingPanel(this, basic_width, basic_height);
#endif
#if defined(__WXMSW__)
    // Last-line defense against render methods that cannot work on this machine,
    // regardless of how `method` was chosen (saved option, dialog pick, or a
    // fallback). The authoritative migration happens once at startup (see
    // wxvbam.cpp); this guarantees a doomed panel is never created.
    //   * No hardware GPU -> only the Simple (software) renderer works.
    //   * Direct3D 12 on pre-Windows 10 -> fall back to Direct3D 9.
    if (!VbamWindowsHasHardwareGpu()) {
        method = config::RenderMethod::kSimple;
    }
#if !defined(NO_D3D12)
    else if (method == config::RenderMethod::kDirect3d12 &&
             !VbamWindowsIsWin10OrGreater()) {
#if !defined(NO_D3D)
        method = config::RenderMethod::kDirect3d;
#else
        method = config::RenderMethod::kSimple;
#endif
    }
#endif
#endif  // defined(__WXMSW__)
    switch (method) {
        case config::RenderMethod::kSimple:
#if defined(__WXMAC__)
            // Simple is backed by the Quartz2D (CoreGraphics) driver, which
            // can also present EDR HDR.
            return new Quartz2DDrawingPanel(this, basic_width, basic_height);
#elif defined(__WXGTK__)
            // On X11, Simple is backed by the native XOrg driver (10-bit deep
            // color capable). On Wayland it is backed by the software HDR driver
            // (shm BT.2020 PQ subsurface), which falls back to the plain wx path
            // when HDR is off/unavailable.
            if (!IsWayland())
                return new XOrgDrawingPanel(this, basic_width, basic_height);
#if defined(HAVE_WAYLAND_SUPPORT)
            return new WaylandDrawingPanel(this, basic_width, basic_height);
#else
            return new BasicDrawingPanel(this, basic_width, basic_height);
#endif
#elif defined(__WXMSW__) && !defined(NO_D3D11)
            // On Windows, Simple is normally backed by the D3D11 software-style
            // driver (HDR-capable via a flip swapchain). But on a machine with no
            // hardware GPU the only D3D11 device available is WARP, and its
            // flip-model present white-screens and hangs on the Microsoft Basic
            // Display Adapter -- so drop straight to the plain wx GDI path there.
            // HDR is unavailable without a GPU anyway, so nothing is lost.
            if (VbamWindowsHasHardwareGpu())
                return new DX11DrawingPanel(this, basic_width, basic_height);
            return new BasicDrawingPanel(this, basic_width, basic_height);
#else
            return new BasicDrawingPanel(this, basic_width, basic_height);
#endif
        case config::RenderMethod::kSDL:
            return new SDLDrawingPanel(this, basic_width, basic_height);
#if defined(VBAM_ENABLE_GLES)
        case config::RenderMethod::kGLES:
            // The wxGLCanvas panel (gles-panel.cpp); Android returns above.
            return new GLESDrawingPanel(this, basic_width, basic_height);
#endif
#ifdef __WXMAC__
#ifndef NO_METAL
        case config::RenderMethod::kMetal:
            if (is_macosx_1012_or_newer())
                return NewMetalDrawingPanel(this, basic_width, basic_height);
            wxLogInfo(_("Metal is unavailable, defaulting to OpenGL"));
            return new GLDrawingPanel(this, basic_width, basic_height);
#endif
        case config::RenderMethod::kQuartz2d:
            return new Quartz2DDrawingPanel(this, basic_width, basic_height);
#endif
        case config::RenderMethod::kOpenGL:
#ifndef NO_OGL
#if !defined(HAVE_WAYLAND_EGL)
            // OpenGL needs EGL/GLX, which a native Wayland client without
            // the wx EGL canvas cannot provide. Fall back to the OpenGL ES
            // panel, which makes its own EGL surface, or to Vulkan; both
            // present natively (and can do HDR).
            if (IsWayland()) {
#if defined(VBAM_GLES_WAYLAND_PANEL)
                wxLogDebug(wxT("OpenGL is unavailable on Wayland without EGL, using OpenGL ES"));
                return new GLESDrawingPanel(this, basic_width, basic_height);
#elif !defined(NO_VULKAN)
                wxLogInfo(_("OpenGL is unavailable on Wayland without EGL, using Vulkan"));
                return new VKDrawingPanel(this, basic_width, basic_height);
#endif
            }
#endif
            return new GLDrawingPanel(this, basic_width, basic_height);
#elif defined(VBAM_ENABLE_GLES)
            // OpenGL compiled out (NO_OGL): the OpenGL ES panel is the GL here.
            return new GLESDrawingPanel(this, basic_width, basic_height);
#else
            // OpenGL compiled out (NO_OGL). The enumerator is still declared,
            // so the label stays for the switch to cover RenderMethod; the
            // software renderer is the fallback.
            return new BasicDrawingPanel(this, basic_width, basic_height);
#endif
#if defined(__WXMSW__) && !defined(NO_D3D)
        case config::RenderMethod::kDirect3d:
            return new DXDrawingPanel(this, basic_width, basic_height);
#endif
#if defined(__WXMSW__) && !defined(NO_D3D12)
        case config::RenderMethod::kDirect3d12:
            return new DX12DrawingPanel(this, basic_width, basic_height);
#endif
#ifndef NO_VULKAN
        case config::RenderMethod::kVulkan:
#ifdef __WXMAC__
            if (is_macosx_11_or_newer())
                return new VKDrawingPanel(this, basic_width, basic_height);
            wxLogInfo(_("Vulkan is unavailable, defaulting to OpenGL"));
            return new GLDrawingPanel(this, basic_width, basic_height);
#else
            return new VKDrawingPanel(this, basic_width, basic_height);
#endif
#endif
        case config::RenderMethod::kLast:
            VBAM_NOTREACHED_RETURN(nullptr);
    }
    return nullptr;
}

void GameArea::ProbeOutputCapabilities() {
    using RM = config::RenderMethod;

    // Startup-only: never disturb a live panel / running game.
    if (panel || emusys)
        return;

    // The cheap startup probe (hdr::DetectAvailability) gates which lane is even
    // worth bringing a GPU up for: HDR on the HDR-capable platforms, 10-bit SDR
    // on X11. If it found nothing plausible there is nothing to confirm.
    const bool try_hdr  = hdr::HdrAvailable();
    const bool try_deep = hdr::DeepColor10Available();
    if (!try_hdr && !try_deep)
        return;

    // Save everything the probe mutates. The feature flags must be on for the
    // renderers to request an HDR / 10-bit surface; filtering is forced off so a
    // single plain black frame drives the simplest (no thread / no upscale) path.
    // NB: snapshot the *values*, not the OptionProxy. `const auto x = OPTION(...)`
    // deduces the proxy type (a live view of the option), so it would track the
    // probe's own mutations below, and the restore would be a no-op proxy-to-proxy
    // copy -- leaving filter/IFB/profile stuck at the forced kNone (and saved that
    // way on exit). Naming the value type forces the proxy's conversion operator,
    // taking a real snapshot.
    const RM saved_method = OPTION(kDispRenderMethod);
    const bool saved_hdr  = OPTION(kDispHDR);
    const bool saved_deep = OPTION(kDispDeepColor);
    const config::Filter saved_filter = OPTION(kDispFilter);
    const config::Interframe saved_ifb = OPTION(kDispIFB);
    const bool saved_dlss_nr = OPTION(kDispDlssNr);
    const config::ColorCorrectionProfile saved_profile =
        OPTION(kDispColorCorrectionProfile);

    OPTION(kDispFilter) = config::Filter::kNone;
    OPTION(kDispIFB)    = config::Interframe::kNone;
    // DLSS NR too, and for a stronger reason than the simple draw path. Every
    // panel built here creates a dlssnr::Filter, whose worker opens the model
    // on the first frame -- and opening it compiles every compute pipeline,
    // which on some drivers takes many seconds. tear_down() then destroys the
    // panel, and ~Filter() joins that worker; the join cannot interrupt a
    // model open, so the probe would sit on the UI thread until the driver
    // finished, once per renderer tried. Windows reports that as a hang.
    OPTION(kDispDlssNr) = false;

    // Bring `method` up on this panel, render one black frame so DrawingPanelInit()
    // creates the real swapchain/visual and latches its capability flags, and
    // return the panel for inspection. Sets this->panel so the draw path's
    // GetPanel()->panel lookup resolves to it; the caller tears it back down.
    auto bring_up = [this](RM method) -> DrawingPanelBase* {
        DrawingPanelBase* p = NewPanelForRenderMethod(method);
        if (!p)
            return nullptr;
        panel = p;
        wxWindow* w = p->GetWindow();
        w->SetSize(wxSize(basic_width, basic_height));
        // scale is 1 and filtering is off, so a (basic_width+2)x(basic_height+4)
        // 32-bpp zero buffer is a safe upper bound for any panel_color_depth_.
        const int stride = (basic_width + 2) * 4;
        std::vector<uint8_t> black(
            static_cast<size_t>(stride) * (basic_height + 4), 0);
        uint8_t* data = black.data();
        p->DrawArea(&data);
        // On Wayland the draw path only queues a paint; force it now so init runs
        // synchronously before we read the flags.
        w->Update();
#ifndef NO_VULKAN
        // The Vulkan panel presents to a surface of its own (a Wayland subsurface)
        // and gets no paint from Update(), so it never initialized here and never
        // reported HDR: the probe only found HDR because the software renderer was
        // tried after it, and where that renderer cannot present HDR the option was
        // hidden although Vulkan could. Its init needs no paint -- the swapchain,
        // and with it the HDR answer, comes from the constructor.
        if (dynamic_cast<VKDrawingPanel*>(p))
            p->EnsureInitialized();
#endif
#if defined(VBAM_ENABLE_GLES) && !defined(__ANDROID__)
        // Neither does the GLES panel on wx's EGL canvas, a Wayland subsurface
        // drawn on frame callbacks, so it was never credited with HDR either.
        // Its init needs only the canvas's EGL surface, there once it is shown.
        if (!p->DrawingInitialized() && dynamic_cast<GLESDrawingPanel*>(p))
            p->EnsureInitialized();
#endif
        return p;
    };

    auto tear_down = [this](DrawingPanelBase* p) {
        if (!p)
            return;
        p->StopFilterThreads();
#if defined(__WXMSW__) && !defined(NO_D3D12)
        if (auto* dx12 = dynamic_cast<DX12DrawingPanel*>(p)) {
            delete dx12;
        } else
#endif
#if defined(__WXMSW__) && !defined(NO_D3D)
        if (auto* dx9 = dynamic_cast<DXDrawingPanel*>(p)) {
            delete dx9;
        } else
#endif
        {
            p->Destroy();
        }
        panel = nullptr;
    };

    bool hdr_ok = false, deep_ok = false;

    if (try_hdr) {
        OPTION(kDispHDR)       = true;
        OPTION(kDispDeepColor) = false;
        // Same preference order EvaluateHdrRenderer() uses at runtime.
        static const RM kHdrPreference[] = {
#if defined(__WXMSW__) && !defined(NO_D3D12)
            RM::kDirect3d12,
#endif
#if defined(__WXMAC__) && !defined(NO_METAL)
            RM::kMetal,
#endif
#ifndef NO_VULKAN
            RM::kVulkan,
#endif
#ifdef VBAM_GLES_WAYLAND_PANEL
            RM::kGLES,
#endif
#if !defined(NO_OGL) && defined(HAVE_WAYLAND_EGL)
            RM::kOpenGL,
#endif
#ifdef ENABLE_SDL3
            RM::kSDL,
#endif
#if defined(__WXMAC__) || (defined(__WXGTK__) && defined(HAVE_WAYLAND_CM)) || \
    (defined(__WXMSW__) && !defined(NO_D3D11))
            // Software HDR last resort: Quartz2D EDR (macOS), shm BT.2020 PQ
            // (Wayland) or D3D11 (Windows). IsHdrCapableRenderer() filters it
            // out where Simple isn't HDR-capable (e.g. X11).
            RM::kSimple,
#endif
        };
        for (const RM m : kHdrPreference) {
            if (!IsHdrCapableRenderer(m))
                continue;
            DrawingPanelBase* p = bring_up(m);
            hdr_ok = p && p->HdrActive();
            tear_down(p);
            if (hdr_ok)
                break;
        }
    } else if (try_deep) {
        OPTION(kDispDeepColor) = true;
        OPTION(kDispHDR)       = false;
        // Same preference order EvaluateDeepColorRenderer() uses at runtime.
        static const RM kDeepColorPreference[] = {
#ifndef NO_VULKAN
            RM::kVulkan,
#endif
#if defined(VBAM_ENABLE_GLES) && defined(__WXGTK__)
            RM::kGLES,
#endif
#if !defined(NO_OGL)
            RM::kOpenGL,
#endif
#if defined(__WXGTK__)
            RM::kSimple,  // software (XOrg 10-bit) -- last resort
#endif
        };
        for (const RM m : kDeepColorPreference) {
            if (!IsDeepColorCapableRenderer(m))
                continue;
            DrawingPanelBase* p = bring_up(m);
            deep_ok = p && p->DeepColorActive();
            tear_down(p);
            if (deep_ok)
                break;
        }
    }

    // Restore the user's settings. (Toggling options above may have scheduled a
    // panel reset via the render observer; clear it -- there is no panel yet.)
    OPTION(kDispRenderMethod)          = saved_method;
    OPTION(kDispHDR)                   = saved_hdr;
    OPTION(kDispDeepColor)             = saved_deep;
    OPTION(kDispFilter)                = saved_filter;
    OPTION(kDispIFB)                   = saved_ifb;
    OPTION(kDispDlssNr)                = saved_dlss_nr;
    OPTION(kDispColorCorrectionProfile) = saved_profile;
    pending_panel_reset_ = false;

    // Publish the definite result: the checkbox now appears only when a renderer
    // actually presented the feature.
    hdr::SetAvailability(hdr_ok, deep_ok);
}

void GameArea::UpdateLcdFilter() {
    int DCCP = 0;

    switch (OPTION(kDispColorCorrectionProfile)) {
        case config::ColorCorrectionProfile::kSRGB:
            DCCP = 0;
            break;

        case config::ColorCorrectionProfile::kDCI:
            DCCP = 1;
            break;

        case config::ColorCorrectionProfile::kRec2020:
            DCCP = 2;
            break;

        case config::ColorCorrectionProfile::kLast:
            DCCP = 0;
            break;
    }

    const int gba_variant = static_cast<int>(OPTION(kGBALCDFilterVariant));
    const int gb_variant = static_cast<int>(OPTION(kGBLCDFilterVariant));
    const float gba_darken = ((float)OPTION(kGBADarken)) / 100;
    const float gb_lighten = ((float)OPTION(kGBLighten)) / 100;

    // NSO GBC shares one matrix across all three profiles, so Rec2020 gains no
    // gamut over sRGB and only clips (white lands at 1.28). In auto mode the
    // profile is not the user's pick, so use sRGB; an explicit pick clears
    // kDispColorCorrectionAuto and is honored.
    int gb_DCCP = DCCP;
    if (gb_variant == kGbcFilterNso && OPTION(kDispColorCorrectionAuto))
        gb_DCCP = 0;

    if (loaded == IMAGE_GBA) {
        gbafilter_set_params(DCCP, gba_darken, gba_variant);
        gbafilter_update_colors(OPTION(kGBALCDFilter));
    } else if (loaded == IMAGE_GB) {
        if (CurrentGB().gbHardware & 4) { // Emulated Hardware is SGB
            // Prevent CGB LCD filter from applying
            gbcfilter_update_colors(false);
        } else if (CurrentGB().gbHardware & 8) { // Emulated Hardware is GBA
            // Apply GBA LCD filter instead of the GBC LCD Filter
            gbafilter_set_params(DCCP, gba_darken, gba_variant);
            gbafilter_update_colors(OPTION(kGBLCDFilter));
        } else {
            // Apply GBC LCD filter for GB/GBC modes
            gbcfilter_set_params(gb_DCCP, gb_lighten, gb_variant);
            gbcfilter_update_colors(OPTION(kGBLCDFilter));
        }
    } else {
        gbafilter_set_params(DCCP, gba_darken, gba_variant);
        gbcfilter_set_params(gb_DCCP, gb_lighten, gb_variant);
        gbafilter_update_colors(false);
        gbcfilter_update_colors(false);
    }

    // Brightness/knee sliders and the color-correction profile feed the HDR
    // encoder; refresh its tables live without recreating the panel.
    if (panel)
        panel->UpdateHdrState();
}
        
void GameArea::SuspendScreenSaver() {
#if defined(__WXQT__) && defined(__ANDROID__)
    // Android has no screensaver to suspend; the equivalent is holding a wake
    // lock so the display does not dim and lock while the game is running.
    if (gopts.suspend_screensaver && emulating)
        VbamSetAndroidWakeLock(true);
#endif
#ifdef HAVE_XSS
    if (xscreensaver_suspended || !gopts.suspend_screensaver)
        return;
    // suspend screensaver
#ifndef NO_WAYLAND
    if (emulating && !wxGetApp().UsingWayland()) {
#else
    if (emulating) {
#endif
        auto display = GetX11Display();
        XScreenSaverSuspend(display, true);
        xscreensaver_suspended = true;
    }
#endif // HAVE_XSS
}
        
void GameArea::UnsuspendScreenSaver() {
#if defined(__WXQT__) && defined(__ANDROID__)
    VbamSetAndroidWakeLock(false);
#endif
#ifdef HAVE_XSS
            // unsuspend screensaver
    if (xscreensaver_suspended) {
        auto display = GetX11Display();
        XScreenSaverSuspend(display, false);
        xscreensaver_suspended = false;
    }
#endif // HAVE_XSS
}
        
void GameArea::OnAudioRateChanged() {
    if (loaded == IMAGE_UNKNOWN) {
        return;
    }
            
    switch (game_type()) {
        case IMAGE_UNKNOWN:
            break;
                    
        case IMAGE_GB:
            CurrentGB().gbSoundSetSampleRate(GetSampleRate());
            break;
                    
        case IMAGE_GBA:
            soundSetSampleRate(GetSampleRate());
            break;
    }
}
        
void GameArea::OnVolumeChanged(config::Option* option) {
    const int volume = option->GetInt();
    soundSetVolume(wxGetApp().mute ? 0.0 : (float)volume / 100.0);
    systemScreenMessage(wxString::Format(_("Volume: %d %%"), volume));
}
        
#ifdef __WXMAC__
#ifndef NO_METAL
// The constructor and destructor are in macsupport.mm: only there does the class have
// its Objective-C members, and a constructor compiled here would not construct them.

void MetalDrawingPanel::DrawArea(uint8_t** data)
{
    // Adopt a pending in-place filter change before anything reads `scale`,
    // which holds the filter's own scale until DlssNrDisplayStage() below.
    BeginDlssNrFrame();
    UpdateDlssNrState();

    // double-buffer buffer:
    //   if filtering, this is filter output, retained for redraws
    //   if not filtering, we still retain current image for redraws
    int outbpp = panel_color_depth_ >> 3;
    int inrb = (panel_color_depth_ == 8) ? 4 : (panel_color_depth_ == 16) ? 2 : (panel_color_depth_ == 24) ? 0 : 1;
    int outstride = std::ceil((width + inrb) * outbpp * scale);

    // Use multiple threads for filter processing, but force single-threaded
    // for plugin filters (RPI plugins expect the full frame).
    const int max_threads = OPTION(kDispFilter) == config::Filter::kPlugin
        ? 1 : GetMaxFilterThreads();

    // Compute stride for InterframeManager initialization
    int instride = (width + inrb) * (panel_color_depth_ >> 3);

    const bool have_filter = OPTION(kDispFilter) != config::Filter::kNone;
    const bool have_ifb = OPTION(kDispIFB) != config::Interframe::kNone;
    const bool use_threads = have_filter || have_ifb;

    // Which side of the display filter the DLSS NR pass runs on. With no
    // filter there is nothing to be before or after, so that folds into the
    // pre case, where the network sees the frame at its native size.
    // At display size the pass runs after everything else, in
    // DlssNrDisplayStage().
    const bool dlss_display = DlssNrAtDisplay();
    const bool dlss_post = UsingDlssNr() && have_filter && !dlss_display &&
        OPTION(kDispDlssNrStage) == dlssnr::kAfterFilter;
    const bool dlss_pre = UsingDlssNr() && !dlss_post && !dlss_display;

    // The pre-pass hands the filter threads a denoised frame laid out exactly
    // like g_pix, which they read in place of it. The post-pass runs after
    // they join, below.
    uint8_t* const src_frame = (dlss_pre && use_threads)
        ? DlssNrPreFilter(*data, instride, width, height) : *data;

    // Only allocate pixbuf2 when filters are used
    if (OPTION(kDispFilter) != config::Filter::kNone || UsingDlssNr() ||
        OPTION(kDispIFB) != config::Interframe::kNone) {
        if (!pixbuf2) {
            int allocstride = outstride, alloch = height;

            // gb may write borders, so allocate enough for them
            if (width == GameArea::GBWidth && height == GameArea::GBHeight) {
                allocstride = std::ceil((GameArea::SGBWidth + inrb) * outbpp * scale);
                alloch = GameArea::SGBHeight;
            }

            pixbuf2 = (uint8_t*)calloc(allocstride, std::ceil((alloch + 2) * scale));
        }
        todraw = pixbuf2;
    } else {
        // No filter: use g_pix directly, don't allocate or swap buffers
        todraw = *data;
    }

    // First, apply filters, if applicable, in parallel, if enabled
    // FIXME: && (gopts.ifb != FF_MOTION_BLUR || !renderer_can_motion_blur)
    if (use_threads) {
        if (nthreads != max_threads) {
            if (nthreads) {
                if (nthreads > 1)
                    for (int i = 0; i < nthreads; i++) {
                        threads[i].lock_.Lock();
                        threads[i].src_ = NULL;
                        threads[i].sig_.Signal();
                        threads[i].lock_.Unlock();
                        threads[i].Wait();
                    }

                delete[] threads;
            }

            nthreads = max_threads;
            threads = new FilterThread[nthreads];

            // Initialize InterframeManager for per-region IFB processing (only if IFB enabled)
            if (OPTION(kDispIFB) != config::Interframe::kNone) {
                InterframeManager::Instance().Init(width, height, instride, nthreads);
            }

            // first time around, no threading in order to avoid
            // static initializer conflicts
            threads[0].threadno_ = 0;
            threads[0].nthreads_ = 1;
            threads[0].width_ = width;
            threads[0].height_ = height;
            threads[0].scale_ = scale;
            threads[0].src_ = src_frame;
            threads[0].dst_ = todraw;
            threads[0].delta_ = delta;
            threads[0].rpi_ = rpi_;
            threads[0].phase_ = FilterThread::Phase::Filter;
            threads[0].rpi_bpp_ = rpi_bpp_;
            threads[0].rpi_using_rgb565_ = rpi_using_rgb565_;
            threads[0].panel_color_depth_ = panel_color_depth_;
#ifdef VBAM_RPI_PROXY_SUPPORT
            threads[0].rpi_proxy_client_ = rpi_proxy_client_;
#endif
            threads[0].Entry();
            // IFB is handled inside Entry() for single-threaded mode

            // go ahead and start the threads up, though
            if (nthreads > 1) {
                for (int i = 0; i < nthreads; i++) {
                    threads[i].threadno_ = i;
                    threads[i].nthreads_ = nthreads;
                    threads[i].width_ = width;
                    threads[i].height_ = height;
                    threads[i].scale_ = scale;
                    threads[i].dst_ = todraw;
                    threads[i].delta_ = delta;
                    threads[i].rpi_ = rpi_;
                    threads[i].rpi_bpp_ = rpi_bpp_;
                    threads[i].rpi_using_rgb565_ = rpi_using_rgb565_;
                    threads[i].panel_color_depth_ = panel_color_depth_;
#ifdef VBAM_RPI_PROXY_SUPPORT
                    threads[i].rpi_proxy_client_ = rpi_proxy_client_;
#endif
                    threads[i].done_ = &filt_done;
                    threads[i].phase_ = FilterThread::Phase::Filter;
                    threads[i].ready_ = &filt_ready;
                    threads[i].Create();
                    threads[i].Run();
                }
                // Wait for all threads to signal they're ready before returning
                for (int i = 0; i < nthreads; i++) {
                    filt_ready.Wait();
                }
            }
        } else if (nthreads == 1) {
            threads[0].threadno_ = 0;
            threads[0].nthreads_ = 1;
            threads[0].width_ = width;
            threads[0].height_ = height;
            threads[0].scale_ = scale;
            threads[0].src_ = src_frame;
            threads[0].dst_ = todraw;
            threads[0].delta_ = delta;
            threads[0].rpi_ = rpi_;
            threads[0].phase_ = FilterThread::Phase::Filter;
            threads[0].rpi_bpp_ = rpi_bpp_;
            threads[0].rpi_using_rgb565_ = rpi_using_rgb565_;
            threads[0].panel_color_depth_ = panel_color_depth_;
#ifdef VBAM_RPI_PROXY_SUPPORT
            threads[0].rpi_proxy_client_ = rpi_proxy_client_;
#endif
            threads[0].Entry();
            // IFB is handled inside Entry() for single-threaded mode
        } else {
            // Phase 1: Run IFB threads first (before filters)
            if (OPTION(kDispIFB) != config::Interframe::kNone) {
                for (int i = 0; i < nthreads; i++) {
                    threads[i].phase_ = FilterThread::Phase::IFB;
                    threads[i].lock_.Lock();
                    threads[i].src_ = src_frame;
                    threads[i].sig_.Signal();
                    threads[i].lock_.Unlock();
                }

                for (int i = 0; i < nthreads; i++)
                    filt_done.Wait();
            }

            // Phase 2: Run filter threads (on IFB-processed source)
            for (int i = 0; i < nthreads; i++) {
                threads[i].phase_ = FilterThread::Phase::Filter;
                threads[i].lock_.Lock();
                threads[i].src_ = src_frame;
                threads[i].sig_.Signal();
                threads[i].lock_.Unlock();
            }

            for (int i = 0; i < nthreads; i++)
                filt_done.Wait();

            // Fix seams between thread regions by re-processing bands around boundaries
            // This runs in parallel using the existing filter threads
            // Only runs here (not on first frame when threads are just starting)
            if (nthreads > 1 && OPTION(kDispFilter) != config::Filter::kNone) {
                // Collect seam positions and merge overlapping bands
                std::vector<std::pair<int, int>> seamBands;  // (startY, endY) in source coords

                for (int i = 1; i < nthreads; i++) {
                    int seamY = height * i / nthreads;
                    int bandStart = std::max(0, seamY - kFilterContextRadius - kSeamMarginRows);
                    int bandEnd = std::min(height, seamY + kFilterContextRadius + kSeamMarginRows);

                    // Merge with previous band if overlapping
                    if (!seamBands.empty() && bandStart <= seamBands.back().second) {
                        seamBands.back().second = std::max(seamBands.back().second, bandEnd);
                    } else {
                        seamBands.push_back({bandStart, bandEnd});
                    }
                }

                // Assign seam bands to threads and run in parallel
                const int scale_int = static_cast<int>(scale);
                // Source base: skip 1 border row
                uint8_t* src_base = src_frame + instride;
                // Dest base: skip 1*scale border rows
                uint8_t* dst_base = todraw + outstride * scale_int;

                const int numBands = static_cast<int>(seamBands.size());
                for (int i = 0; i < nthreads; i++) {
                    threads[i].phase_ = FilterThread::Phase::SeamFix;
                    // Assign band to thread (some threads may have no work)
                    if (i < numBands) {
                        threads[i].seamBandStart_ = seamBands[i].first;
                        threads[i].seamBandEnd_ = seamBands[i].second;
                    } else {
                        threads[i].seamBandStart_ = -1;  // No work for this thread
                        threads[i].seamBandEnd_ = -1;
                    }
                    threads[i].seamSrc_ = src_base;
                    threads[i].seamDst_ = dst_base;
                    threads[i].lock_.Lock();
                    threads[i].src_ = src_base;  // Keep src_ non-null to avoid thread exit
                    threads[i].sig_.Signal();
                    threads[i].lock_.Unlock();
                }

                for (int i = 0; i < nthreads; i++)
                    filt_done.Wait();
            }
        }
    }

    // The pass runs out here rather than inside the filter threads: a band is
    // only a slice of the image, so the network would hallucinate across every
    // seam, and pinning the filter to one thread to avoid that is what made a
    // 2x filter stutter. By now the threads have joined, so todraw holds one
    // whole image.
    if (dlss_post) {
        uint8_t* const img = todraw + (outstride * static_cast<int>(scale));
        DlssNrApply(img, outstride, img, outstride, static_cast<int>(width * scale),
            static_cast<int>(height * scale));
    } else if (dlss_pre && !use_threads) {
        // Nothing else ran, so this is all that stands between the emulated
        // frame and the screen.
        DlssNrApply(*data + instride, instride, todraw + outstride, outstride, width, height);
    }

    // Back to the full scale; at display size, the pass and the frame drawn.
    DlssNrDisplayStage(*data, instride, use_threads, &outstride);

    // Note: We do NOT modify *data (which is g_pix) here.
    // g_pix must always point to the emulator's allocated buffer.
    // Modifying it would cause the panel destructor to free the wrong buffer,
    // leaving g_pix as a dangling pointer after panel reset.

    // draw OSD text old-style (directly into output buffer), if needed
    // new style flickers too much, so we'll stick to this for now
    if (wxGetApp().frame->IsFullScreen() || !OPTION(kPrefDisableStatus)) {
        GameArea* panel = wxGetApp().frame->GetPanel();

        int scaled_width = (int)std::ceil(width * scale);
        int scaled_height = (int)std::ceil(height * scale);

        if (panel->osdstat.size()) {
            wxString statText = wxString::FromUTF8(panel->osdstat.c_str());
            // Position closer to top-left for better visibility at native resolution
            // At scale=1.0 (native GBA/GB res): (4, 4) instead of (10, 20)
            int x = (int)std::ceil(4 * scale);
            int y = (int)std::ceil(4 * scale);
            drawTextWx(todraw + outstride * (panel_color_depth_ != 24), outstride,
                x, y, statText, scaled_width, scaled_height, scale, panel_color_depth_);
        }

        if (!panel->osdtext.empty()) {
            if (systemGetClock() - panel->osdtime < OSD_TIME) {
                // Position near bottom of screen, scaled with filter
                // At scale=1.0 (native res): positioned to allow 3 lines of text
                int x = (int)std::ceil(4 * scale);
                int osd_offset = (panel->game_type() == IMAGE_GB) ? 106 : 64;
                int y = scaled_height - (int)std::ceil(osd_offset * scale);
                drawTextWx(todraw + outstride * (systemColorDepth != 24), outstride,
                    x, y, panel->osdtext, scaled_width, scaled_height, scale, panel_color_depth_);
            } else
                panel->osdtext.clear();
        }
    }

    // Draw the current frame
    DrawArea();
}

void MetalDrawingPanel::PaintEv(wxPaintEvent& ev)
{
    // FIXME: implement
    if (!did_init) {
        DrawingPanelInit();
    }

    (void)ev; // unused params
            
    if (!todraw) {
        // since this is set for custom background, not drawing anything
        // will cause garbage to be displayed, so draw a black area
        draw_black_background(GetWindow());
        return;
    }

    if (todraw) {
        DrawArea();
    }
}
#endif
#endif

#ifndef NO_VULKAN
 
#include <algorithm>
#include <cstring>
#include <cmath>
#include <cassert>
 
// ─── SPIR-V shaders ─────────────────────────────────────────────────────────
// Vertex stage GLSL source (compiled with `glslangValidator -V`); the fragment
// stage is a plain textured-quad sample of set 0 binding 0.
//
//   #version 450
//
//   // Full-screen textured quad, drawn as a 4-vertex triangle strip with no vertex
//   // buffer: the corner is derived from gl_VertexIndex (bit 1 -> x, bit 0 -> y).
//   layout(push_constant) uniform PC {
//       vec4 src_rect;   // u0, v0, u1, v1
//       vec4 dst_rect;   // x0, y0, x1, y1, in display-oriented NDC
//       vec4 rot;        // row-major 2x2 pre-rotation matrix (a, b, c, d)
//   } pc;
//
//   layout(location = 0) out vec2 o_uv;
//
//   void main() {
//       vec2 pos = vec2((gl_VertexIndex & 2) == 0 ? pc.dst_rect.x : pc.dst_rect.z,
//                       (gl_VertexIndex & 1) == 0 ? pc.dst_rect.y : pc.dst_rect.w);
//       vec2 uv  = vec2((gl_VertexIndex & 2) == 0 ? pc.src_rect.x : pc.src_rect.z,
//                       (gl_VertexIndex & 1) == 0 ? pc.src_rect.y : pc.src_rect.w);
//
//       // Rotate display-oriented NDC into the swapchain's pre-transformed space, so
//       // a surface whose currentTransform is a rotation (Android portrait panel in
//       // landscape, etc.) still presents the picture upright.
//       vec2 xf = vec2(pc.rot.x * pos.x + pc.rot.y * pos.y,
//                      pc.rot.z * pos.x + pc.rot.w * pos.y);
//
//       gl_Position = vec4(xf, 0.0, 1.0);
//       o_uv = uv;
//   }
 
const uint32_t VKDrawingPanel::kVertSpv[] = {
    0x07230203, 0x00010000, 0x0008000b, 0x00000076,
    0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e,
    0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0008000f, 0x00000000, 0x00000004, 0x6e69616d,
    0x00000000, 0x0000000c, 0x0000006a, 0x00000074,
    0x00030003, 0x00000002, 0x000001c2, 0x00040005,
    0x00000004, 0x6e69616d, 0x00000000, 0x00030005,
    0x00000009, 0x00736f70, 0x00060005, 0x0000000c,
    0x565f6c67, 0x65747265, 0x646e4978, 0x00007865,
    0x00030005, 0x00000018, 0x00004350, 0x00060006,
    0x00000018, 0x00000000, 0x5f637273, 0x74636572,
    0x00000000, 0x00060006, 0x00000018, 0x00000001,
    0x5f747364, 0x74636572, 0x00000000, 0x00040006,
    0x00000018, 0x00000002, 0x00746f72, 0x00030005,
    0x0000001a, 0x00006370, 0x00030005, 0x00000035,
    0x00007675, 0x00030005, 0x0000004f, 0x00006678,
    0x00060005, 0x00000068, 0x505f6c67, 0x65567265,
    0x78657472, 0x00000000, 0x00060006, 0x00000068,
    0x00000000, 0x505f6c67, 0x7469736f, 0x006e6f69,
    0x00070006, 0x00000068, 0x00000001, 0x505f6c67,
    0x746e696f, 0x657a6953, 0x00000000, 0x00070006,
    0x00000068, 0x00000002, 0x435f6c67, 0x4470696c,
    0x61747369, 0x0065636e, 0x00070006, 0x00000068,
    0x00000003, 0x435f6c67, 0x446c6c75, 0x61747369,
    0x0065636e, 0x00030005, 0x0000006a, 0x00000000,
    0x00040005, 0x00000074, 0x76755f6f, 0x00000000,
    0x00040047, 0x0000000c, 0x0000000b, 0x0000002a,
    0x00030047, 0x00000018, 0x00000002, 0x00050048,
    0x00000018, 0x00000000, 0x00000023, 0x00000000,
    0x00050048, 0x00000018, 0x00000001, 0x00000023,
    0x00000010, 0x00050048, 0x00000018, 0x00000002,
    0x00000023, 0x00000020, 0x00030047, 0x00000068,
    0x00000002, 0x00050048, 0x00000068, 0x00000000,
    0x0000000b, 0x00000000, 0x00050048, 0x00000068,
    0x00000001, 0x0000000b, 0x00000001, 0x00050048,
    0x00000068, 0x00000002, 0x0000000b, 0x00000003,
    0x00050048, 0x00000068, 0x00000003, 0x0000000b,
    0x00000004, 0x00040047, 0x00000074, 0x0000001e,
    0x00000000, 0x00020013, 0x00000002, 0x00030021,
    0x00000003, 0x00000002, 0x00030016, 0x00000006,
    0x00000020, 0x00040017, 0x00000007, 0x00000006,
    0x00000002, 0x00040020, 0x00000008, 0x00000007,
    0x00000007, 0x00040015, 0x0000000a, 0x00000020,
    0x00000001, 0x00040020, 0x0000000b, 0x00000001,
    0x0000000a, 0x0004003b, 0x0000000b, 0x0000000c,
    0x00000001, 0x0004002b, 0x0000000a, 0x0000000e,
    0x00000002, 0x0004002b, 0x0000000a, 0x00000010,
    0x00000000, 0x00020014, 0x00000011, 0x00040020,
    0x00000013, 0x00000007, 0x00000006, 0x00040017,
    0x00000017, 0x00000006, 0x00000004, 0x0005001e,
    0x00000018, 0x00000017, 0x00000017, 0x00000017,
    0x00040020, 0x00000019, 0x00000009, 0x00000018,
    0x0004003b, 0x00000019, 0x0000001a, 0x00000009,
    0x0004002b, 0x0000000a, 0x0000001b, 0x00000001,
    0x00040015, 0x0000001c, 0x00000020, 0x00000000,
    0x0004002b, 0x0000001c, 0x0000001d, 0x00000000,
    0x00040020, 0x0000001e, 0x00000009, 0x00000006,
    0x0004002b, 0x0000001c, 0x00000022, 0x00000002,
    0x0004002b, 0x0000001c, 0x0000002c, 0x00000001,
    0x0004002b, 0x0000001c, 0x00000030, 0x00000003,
    0x0004001c, 0x00000067, 0x00000006, 0x0000002c,
    0x0006001e, 0x00000068, 0x00000017, 0x00000006,
    0x00000067, 0x00000067, 0x00040020, 0x00000069,
    0x00000003, 0x00000068, 0x0004003b, 0x00000069,
    0x0000006a, 0x00000003, 0x0004002b, 0x00000006,
    0x0000006c, 0x00000000, 0x0004002b, 0x00000006,
    0x0000006d, 0x3f800000, 0x00040020, 0x00000071,
    0x00000003, 0x00000017, 0x00040020, 0x00000073,
    0x00000003, 0x00000007, 0x0004003b, 0x00000073,
    0x00000074, 0x00000003, 0x00050036, 0x00000002,
    0x00000004, 0x00000000, 0x00000003, 0x000200f8,
    0x00000005, 0x0004003b, 0x00000008, 0x00000009,
    0x00000007, 0x0004003b, 0x00000013, 0x00000014,
    0x00000007, 0x0004003b, 0x00000013, 0x00000029,
    0x00000007, 0x0004003b, 0x00000008, 0x00000035,
    0x00000007, 0x0004003b, 0x00000013, 0x00000039,
    0x00000007, 0x0004003b, 0x00000013, 0x00000045,
    0x00000007, 0x0004003b, 0x00000008, 0x0000004f,
    0x00000007, 0x0004003d, 0x0000000a, 0x0000000d,
    0x0000000c, 0x000500c7, 0x0000000a, 0x0000000f,
    0x0000000d, 0x0000000e, 0x000500aa, 0x00000011,
    0x00000012, 0x0000000f, 0x00000010, 0x000300f7,
    0x00000016, 0x00000000, 0x000400fa, 0x00000012,
    0x00000015, 0x00000021, 0x000200f8, 0x00000015,
    0x00060041, 0x0000001e, 0x0000001f, 0x0000001a,
    0x0000001b, 0x0000001d, 0x0004003d, 0x00000006,
    0x00000020, 0x0000001f, 0x0003003e, 0x00000014,
    0x00000020, 0x000200f9, 0x00000016, 0x000200f8,
    0x00000021, 0x00060041, 0x0000001e, 0x00000023,
    0x0000001a, 0x0000001b, 0x00000022, 0x0004003d,
    0x00000006, 0x00000024, 0x00000023, 0x0003003e,
    0x00000014, 0x00000024, 0x000200f9, 0x00000016,
    0x000200f8, 0x00000016, 0x0004003d, 0x00000006,
    0x00000025, 0x00000014, 0x0004003d, 0x0000000a,
    0x00000026, 0x0000000c, 0x000500c7, 0x0000000a,
    0x00000027, 0x00000026, 0x0000001b, 0x000500aa,
    0x00000011, 0x00000028, 0x00000027, 0x00000010,
    0x000300f7, 0x0000002b, 0x00000000, 0x000400fa,
    0x00000028, 0x0000002a, 0x0000002f, 0x000200f8,
    0x0000002a, 0x00060041, 0x0000001e, 0x0000002d,
    0x0000001a, 0x0000001b, 0x0000002c, 0x0004003d,
    0x00000006, 0x0000002e, 0x0000002d, 0x0003003e,
    0x00000029, 0x0000002e, 0x000200f9, 0x0000002b,
    0x000200f8, 0x0000002f, 0x00060041, 0x0000001e,
    0x00000031, 0x0000001a, 0x0000001b, 0x00000030,
    0x0004003d, 0x00000006, 0x00000032, 0x00000031,
    0x0003003e, 0x00000029, 0x00000032, 0x000200f9,
    0x0000002b, 0x000200f8, 0x0000002b, 0x0004003d,
    0x00000006, 0x00000033, 0x00000029, 0x00050050,
    0x00000007, 0x00000034, 0x00000025, 0x00000033,
    0x0003003e, 0x00000009, 0x00000034, 0x0004003d,
    0x0000000a, 0x00000036, 0x0000000c, 0x000500c7,
    0x0000000a, 0x00000037, 0x00000036, 0x0000000e,
    0x000500aa, 0x00000011, 0x00000038, 0x00000037,
    0x00000010, 0x000300f7, 0x0000003b, 0x00000000,
    0x000400fa, 0x00000038, 0x0000003a, 0x0000003e,
    0x000200f8, 0x0000003a, 0x00060041, 0x0000001e,
    0x0000003c, 0x0000001a, 0x00000010, 0x0000001d,
    0x0004003d, 0x00000006, 0x0000003d, 0x0000003c,
    0x0003003e, 0x00000039, 0x0000003d, 0x000200f9,
    0x0000003b, 0x000200f8, 0x0000003e, 0x00060041,
    0x0000001e, 0x0000003f, 0x0000001a, 0x00000010,
    0x00000022, 0x0004003d, 0x00000006, 0x00000040,
    0x0000003f, 0x0003003e, 0x00000039, 0x00000040,
    0x000200f9, 0x0000003b, 0x000200f8, 0x0000003b,
    0x0004003d, 0x00000006, 0x00000041, 0x00000039,
    0x0004003d, 0x0000000a, 0x00000042, 0x0000000c,
    0x000500c7, 0x0000000a, 0x00000043, 0x00000042,
    0x0000001b, 0x000500aa, 0x00000011, 0x00000044,
    0x00000043, 0x00000010, 0x000300f7, 0x00000047,
    0x00000000, 0x000400fa, 0x00000044, 0x00000046,
    0x0000004a, 0x000200f8, 0x00000046, 0x00060041,
    0x0000001e, 0x00000048, 0x0000001a, 0x00000010,
    0x0000002c, 0x0004003d, 0x00000006, 0x00000049,
    0x00000048, 0x0003003e, 0x00000045, 0x00000049,
    0x000200f9, 0x00000047, 0x000200f8, 0x0000004a,
    0x00060041, 0x0000001e, 0x0000004b, 0x0000001a,
    0x00000010, 0x00000030, 0x0004003d, 0x00000006,
    0x0000004c, 0x0000004b, 0x0003003e, 0x00000045,
    0x0000004c, 0x000200f9, 0x00000047, 0x000200f8,
    0x00000047, 0x0004003d, 0x00000006, 0x0000004d,
    0x00000045, 0x00050050, 0x00000007, 0x0000004e,
    0x00000041, 0x0000004d, 0x0003003e, 0x00000035,
    0x0000004e, 0x00060041, 0x0000001e, 0x00000050,
    0x0000001a, 0x0000000e, 0x0000001d, 0x0004003d,
    0x00000006, 0x00000051, 0x00000050, 0x00050041,
    0x00000013, 0x00000052, 0x00000009, 0x0000001d,
    0x0004003d, 0x00000006, 0x00000053, 0x00000052,
    0x00050085, 0x00000006, 0x00000054, 0x00000051,
    0x00000053, 0x00060041, 0x0000001e, 0x00000055,
    0x0000001a, 0x0000000e, 0x0000002c, 0x0004003d,
    0x00000006, 0x00000056, 0x00000055, 0x00050041,
    0x00000013, 0x00000057, 0x00000009, 0x0000002c,
    0x0004003d, 0x00000006, 0x00000058, 0x00000057,
    0x00050085, 0x00000006, 0x00000059, 0x00000056,
    0x00000058, 0x00050081, 0x00000006, 0x0000005a,
    0x00000054, 0x00000059, 0x00060041, 0x0000001e,
    0x0000005b, 0x0000001a, 0x0000000e, 0x00000022,
    0x0004003d, 0x00000006, 0x0000005c, 0x0000005b,
    0x00050041, 0x00000013, 0x0000005d, 0x00000009,
    0x0000001d, 0x0004003d, 0x00000006, 0x0000005e,
    0x0000005d, 0x00050085, 0x00000006, 0x0000005f,
    0x0000005c, 0x0000005e, 0x00060041, 0x0000001e,
    0x00000060, 0x0000001a, 0x0000000e, 0x00000030,
    0x0004003d, 0x00000006, 0x00000061, 0x00000060,
    0x00050041, 0x00000013, 0x00000062, 0x00000009,
    0x0000002c, 0x0004003d, 0x00000006, 0x00000063,
    0x00000062, 0x00050085, 0x00000006, 0x00000064,
    0x00000061, 0x00000063, 0x00050081, 0x00000006,
    0x00000065, 0x0000005f, 0x00000064, 0x00050050,
    0x00000007, 0x00000066, 0x0000005a, 0x00000065,
    0x0003003e, 0x0000004f, 0x00000066, 0x0004003d,
    0x00000007, 0x0000006b, 0x0000004f, 0x00050051,
    0x00000006, 0x0000006e, 0x0000006b, 0x00000000,
    0x00050051, 0x00000006, 0x0000006f, 0x0000006b,
    0x00000001, 0x00070050, 0x00000017, 0x00000070,
    0x0000006e, 0x0000006f, 0x0000006c, 0x0000006d,
    0x00050041, 0x00000071, 0x00000072, 0x0000006a,
    0x00000010, 0x0003003e, 0x00000072, 0x00000070,
    0x0004003d, 0x00000007, 0x00000075, 0x00000035,
    0x0003003e, 0x00000074, 0x00000075, 0x000100fd,
    0x00010038
};
const size_t VKDrawingPanel::kVertSpvSize = sizeof(kVertSpv);
         
// Frag: 464 bytes
const uint32_t VKDrawingPanel::kFragSpv[] = {
    0x07230203u, 0x00010300u, 0x000D000Au, 0x0000001Eu, 0x00000000u, 0x00020011u,
    0x00000001u, 0x0003000Eu, 0x00000000u, 0x00000001u, 0x0007000Fu, 0x00000004u,
    0x0000000Eu, 0x6E69616Du, 0x00000000u, 0x0000000Cu, 0x0000000Du, 0x00030010u,
    0x0000000Eu, 0x00000007u, 0x00030003u, 0x00000002u, 0x000001C2u, 0x00040047u,
    0x0000000Bu, 0x00000022u, 0x00000000u, 0x00040047u, 0x0000000Bu, 0x00000021u,
    0x00000000u, 0x00040047u, 0x0000000Cu, 0x0000001Eu, 0x00000000u, 0x00040047u,
    0x0000000Du, 0x0000001Eu, 0x00000000u, 0x00020013u, 0x00000001u, 0x00030021u,
    0x00000002u, 0x00000001u, 0x00030016u, 0x00000003u, 0x00000020u, 0x00040017u,
    0x00000004u, 0x00000003u, 0x00000002u, 0x00040017u, 0x00000005u, 0x00000003u,
    0x00000004u, 0x00090019u, 0x00000006u, 0x00000003u, 0x00000001u, 0x00000000u,
    0x00000000u, 0x00000000u, 0x00000001u, 0x00000000u, 0x0003001Bu, 0x00000007u,
    0x00000006u, 0x00040020u, 0x00000008u, 0x00000000u, 0x00000007u, 0x00040020u,
    0x00000009u, 0x00000001u, 0x00000004u, 0x00040020u, 0x0000000Au, 0x00000003u,
    0x00000005u, 0x0004003Bu, 0x00000008u, 0x0000000Bu, 0x00000000u, 0x0004003Bu,
    0x00000009u, 0x0000000Cu, 0x00000001u, 0x0004003Bu, 0x0000000Au, 0x0000000Du,
    0x00000003u, 0x00050036u, 0x00000001u, 0x0000000Eu, 0x00000000u, 0x00000002u,
    0x000200F8u, 0x00000014u, 0x0004003Du, 0x00000007u, 0x00000015u, 0x0000000Bu,
    0x0004003Du, 0x00000004u, 0x00000016u, 0x0000000Cu, 0x00050057u, 0x00000005u,
    0x00000017u, 0x00000015u, 0x00000016u, 0x0003003Eu, 0x0000000Du, 0x00000017u,
    0x000100FDu, 0x00010038u,
};
const size_t VKDrawingPanel::kFragSpvSize = sizeof(kFragSpv);

// HDR encode, compute stage (VKDrawingPanel::CreateHdrEncoder). GLSL source,
// compiled with `glslangValidator -V --target-env vulkan1.0` and
// `spirv-opt -O --strip-debug`:
//
//   #version 450
//
//   // hdr::EncodePQ10() / EncodeScRGBFp16() a pixel an invocation: the corrected
//   // RGBA8 frame (R in the low byte) to A2B10G10R10 BT.2020 PQ, or to linear scRGB
//   // halves. See hdr.cpp for the transfer and its reasoning.
//   layout(local_size_x = 16, local_size_y = 16) in;
//
//   layout(push_constant) uniform PC {
//       uint width;
//       uint height;
//       uint pq;          // 1: PQ10, one uint a pixel; 0: scRGB, two
//   } pc;
//
//   layout(std430, set = 0, binding = 0) readonly buffer Src { uint src[]; };
//   layout(std430, set = 0, binding = 1) writeonly buffer Dst { uint dst[]; };
//
//   // hdr::GpuTransfer, then the PQ LUT widened to uints.
//   layout(std430, set = 0, binding = 2) readonly buffer Transfer {
//       float lin[256];
//       vec4 m[3];
//       vec4 luma;
//       float ref, peak, knee, shadow_contrast;
//       float floor_nits, ramp_top, white, pad;
//       uint pq_lut[];
//   } p;
//
//   const uint kBayer8[64] = uint[](
//        0u, 32u,  8u, 40u,  2u, 34u, 10u, 42u,
//       48u, 16u, 56u, 24u, 50u, 18u, 58u, 26u,
//       12u, 44u,  4u, 36u, 14u, 46u,  6u, 38u,
//       60u, 28u, 52u, 20u, 62u, 30u, 54u, 22u,
//        3u, 35u, 11u, 43u,  1u, 33u,  9u, 41u,
//       51u, 19u, 59u, 27u, 49u, 17u, 57u, 25u,
//       15u, 47u,  7u, 39u, 13u, 45u,  5u, 37u,
//       63u, 31u, 55u, 23u, 61u, 29u, 53u, 21u);
//
//   float DitherLin(uint v, float d) {
//       if (v == 0u)
//           return 0.0;
//       float lo = p.lin[v];
//       float hi = p.lin[min(v + 1u, 255u)];
//       return max(0.0, lo + (d - 0.5) * (hi - lo));
//   }
//
//   float LumScale(float L, float top_channel) {
//       float ref = p.ref;
//       float knee = p.knee;
//       float sc = p.shadow_contrast;
//
//       if (knee >= 1.0 || L <= knee) {
//           if (L <= 0.0)
//               return ref;
//           float pivot = knee > 0.0 ? knee : 1.0;
//           float top = ref * pivot;
//           float floor_nits = p.floor_nits;
//           if (floor_nits <= 0.0) {
//               if (sc != 1.0)
//                   return ref * pivot * pow(L / pivot, sc) / L;
//               return ref;
//           }
//           float t = sc != 1.0 ? pow(L / pivot, sc) : L / pivot;
//           float ramp = min(1.0, top_channel / p.ramp_top);
//           return (floor_nits * ramp + (top - floor_nits) * t) / L;
//       }
//
//       float dx = 1.0 - knee;
//       float t = (L - knee) / dx;
//       float t2 = t * t;
//       float t3 = t2 * t;
//       float p0 = ref * knee;
//       float m0 = ref * dx;
//       float h00 = 2.0 * t3 - 3.0 * t2 + 1.0;
//       float h10 = t3 - 2.0 * t2 + t;
//       float h01 = -2.0 * t3 + 3.0 * t2;
//       return (h00 * p0 + h10 * m0 + h01 * p.peak) / L;
//   }
//
//   vec3 Primaries(vec3 v) {
//       return vec3(dot(p.m[0].xyz, v), dot(p.m[1].xyz, v), dot(p.m[2].xyz, v));
//   }
//
//   uint PqCode(float nits) {
//       float f = clamp(nits * (4096.0 / 10000.0) + 0.5, 0.0, 4096.0);
//       return p.pq_lut[uint(f)];
//   }
//
//   // hdr.cpp's FloatToHalf(): truncating, where packHalf2x16() may round, so the
//   // halves are the CPU encoder's.
//   uint FloatToHalf(float f) {
//       uint x = floatBitsToUint(f);
//       uint sign = (x >> 16) & 0x8000u;
//       uint ax = x & 0x7fffffffu;
//       uint e8 = ax >> 23;
//       uint normal = (ax >> 13) - (112u << 10);
//       uint sub = uint(min(uintBitsToFloat(ax), 1.0) * 16777216.0);
//       uint h = e8 <= 112u ? sub : normal;
//       h = e8 >= 143u ? 0x7c00u : h;
//       h = e8 == 255u && (ax & 0x7fffffu) != 0u ? 0x7e00u : h;
//       return sign | h;
//   }
//
//   void main() {
//       uvec2 gid = gl_GlobalInvocationID.xy;
//       if (gid.x >= pc.width || gid.y >= pc.height)
//           return;
//       uint i = gid.y * pc.width + gid.x;
//
//       uint v = src[i];
//       uvec3 c = uvec3(v & 255u, (v >> 8) & 255u, (v >> 16) & 255u);
//
//       // Dithered linearize, then the target primaries.
//       float d = (float(kBayer8[(gid.y & 7u) * 8u + (gid.x & 7u)]) + 0.5) * (1.0 / 64.0);
//       vec3 lin = Primaries(vec3(DitherLin(c.r, d), DitherLin(c.g, d), DitherLin(c.b, d)));
//
//       // The scale from the undithered pixel, as PixelScale().
//       vec3 un = Primaries(vec3(p.lin[c.r], p.lin[c.g], p.lin[c.b]));
//       float s = LumScale(dot(p.luma.xyz, un), max(un.r, max(un.g, un.b)));
//
//       if (pc.pq != 0u) {
//           dst[i] = (3u << 30) | (PqCode(lin.b * s) << 20) | (PqCode(lin.g * s) << 10) |
//                    PqCode(lin.r * s);
//       } else {
//           vec3 o = lin * s / p.white;
//           dst[i * 2u] = FloatToHalf(o.r) | (FloatToHalf(o.g) << 16);
//           dst[i * 2u + 1u] = FloatToHalf(o.b) | (0x3c00u << 16);
//       }
//   }
const uint32_t VKDrawingPanel::kHdrEncodeSpv[] = {
    0x07230203u, 0x00010000u, 0x0008000Bu, 0x00000449u, 0x00000000u, 0x00020011u,
    0x00000001u, 0x0006000Bu, 0x00000001u, 0x4C534C47u, 0x6474732Eu, 0x3035342Eu,
    0x00000000u, 0x0003000Eu, 0x00000000u, 0x00000001u, 0x0006000Fu, 0x00000005u,
    0x00000004u, 0x6E69616Du, 0x00000000u, 0x00000154u, 0x00060010u, 0x00000004u,
    0x00000011u, 0x00000010u, 0x00000010u, 0x00000001u, 0x00040047u, 0x0000002Bu,
    0x00000006u, 0x00000004u, 0x00040047u, 0x0000002Eu, 0x00000006u, 0x00000010u,
    0x00040047u, 0x0000002Fu, 0x00000006u, 0x00000004u, 0x00030047u, 0x00000030u,
    0x00000003u, 0x00040048u, 0x00000030u, 0x00000000u, 0x00000018u, 0x00050048u,
    0x00000030u, 0x00000000u, 0x00000023u, 0x00000000u, 0x00040048u, 0x00000030u,
    0x00000001u, 0x00000018u, 0x00050048u, 0x00000030u, 0x00000001u, 0x00000023u,
    0x00000400u, 0x00040048u, 0x00000030u, 0x00000002u, 0x00000018u, 0x00050048u,
    0x00000030u, 0x00000002u, 0x00000023u, 0x00000430u, 0x00040048u, 0x00000030u,
    0x00000003u, 0x00000018u, 0x00050048u, 0x00000030u, 0x00000003u, 0x00000023u,
    0x00000440u, 0x00040048u, 0x00000030u, 0x00000004u, 0x00000018u, 0x00050048u,
    0x00000030u, 0x00000004u, 0x00000023u, 0x00000444u, 0x00040048u, 0x00000030u,
    0x00000005u, 0x00000018u, 0x00050048u, 0x00000030u, 0x00000005u, 0x00000023u,
    0x00000448u, 0x00040048u, 0x00000030u, 0x00000006u, 0x00000018u, 0x00050048u,
    0x00000030u, 0x00000006u, 0x00000023u, 0x0000044Cu, 0x00040048u, 0x00000030u,
    0x00000007u, 0x00000018u, 0x00050048u, 0x00000030u, 0x00000007u, 0x00000023u,
    0x00000450u, 0x00040048u, 0x00000030u, 0x00000008u, 0x00000018u, 0x00050048u,
    0x00000030u, 0x00000008u, 0x00000023u, 0x00000454u, 0x00040048u, 0x00000030u,
    0x00000009u, 0x00000018u, 0x00050048u, 0x00000030u, 0x00000009u, 0x00000023u,
    0x00000458u, 0x00040048u, 0x00000030u, 0x0000000Au, 0x00000018u, 0x00050048u,
    0x00000030u, 0x0000000Au, 0x00000023u, 0x0000045Cu, 0x00040048u, 0x00000030u,
    0x0000000Bu, 0x00000018u, 0x00050048u, 0x00000030u, 0x0000000Bu, 0x00000023u,
    0x00000460u, 0x00030047u, 0x00000032u, 0x00000018u, 0x00040047u, 0x00000032u,
    0x00000021u, 0x00000002u, 0x00040047u, 0x00000032u, 0x00000022u, 0x00000000u,
    0x00040047u, 0x00000154u, 0x0000000Bu, 0x0000001Cu, 0x00030047u, 0x00000159u,
    0x00000002u, 0x00050048u, 0x00000159u, 0x00000000u, 0x00000023u, 0x00000000u,
    0x00050048u, 0x00000159u, 0x00000001u, 0x00000023u, 0x00000004u, 0x00050048u,
    0x00000159u, 0x00000002u, 0x00000023u, 0x00000008u, 0x00040047u, 0x00000176u,
    0x00000006u, 0x00000004u, 0x00030047u, 0x00000177u, 0x00000003u, 0x00040048u,
    0x00000177u, 0x00000000u, 0x00000018u, 0x00050048u, 0x00000177u, 0x00000000u,
    0x00000023u, 0x00000000u, 0x00030047u, 0x00000179u, 0x00000018u, 0x00040047u,
    0x00000179u, 0x00000021u, 0x00000000u, 0x00040047u, 0x00000179u, 0x00000022u,
    0x00000000u, 0x00040047u, 0x00000215u, 0x00000006u, 0x00000004u, 0x00030047u,
    0x00000216u, 0x00000003u, 0x00040048u, 0x00000216u, 0x00000000u, 0x00000019u,
    0x00050048u, 0x00000216u, 0x00000000u, 0x00000023u, 0x00000000u, 0x00030047u,
    0x00000218u, 0x00000019u, 0x00040047u, 0x00000218u, 0x00000021u, 0x00000001u,
    0x00040047u, 0x00000218u, 0x00000022u, 0x00000000u, 0x00040047u, 0x00000256u,
    0x0000000Bu, 0x00000019u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u,
    0x00000002u, 0x00040015u, 0x00000006u, 0x00000020u, 0x00000000u, 0x00040020u,
    0x00000007u, 0x00000007u, 0x00000006u, 0x00030016u, 0x00000008u, 0x00000020u,
    0x00040017u, 0x00000014u, 0x00000008u, 0x00000003u, 0x0004002Bu, 0x00000006u,
    0x00000022u, 0x00000000u, 0x00020014u, 0x00000023u, 0x0004002Bu, 0x00000008u,
    0x00000027u, 0x00000000u, 0x0004002Bu, 0x00000006u, 0x0000002Au, 0x00000100u,
    0x0004001Cu, 0x0000002Bu, 0x00000008u, 0x0000002Au, 0x00040017u, 0x0000002Cu,
    0x00000008u, 0x00000004u, 0x0004002Bu, 0x00000006u, 0x0000002Du, 0x00000003u,
    0x0004001Cu, 0x0000002Eu, 0x0000002Cu, 0x0000002Du, 0x0003001Du, 0x0000002Fu,
    0x00000006u, 0x000E001Eu, 0x00000030u, 0x0000002Bu, 0x0000002Eu, 0x0000002Cu,
    0x00000008u, 0x00000008u, 0x00000008u, 0x00000008u, 0x00000008u, 0x00000008u,
    0x00000008u, 0x00000008u, 0x0000002Fu, 0x00040020u, 0x00000031u, 0x00000002u,
    0x00000030u, 0x0004003Bu, 0x00000031u, 0x00000032u, 0x00000002u, 0x00040015u,
    0x00000033u, 0x00000020u, 0x00000001u, 0x0004002Bu, 0x00000033u, 0x00000034u,
    0x00000000u, 0x00040020u, 0x00000036u, 0x00000002u, 0x00000008u, 0x0004002Bu,
    0x00000006u, 0x0000003Bu, 0x00000001u, 0x0004002Bu, 0x00000006u, 0x0000003Du,
    0x000000FFu, 0x0004002Bu, 0x00000008u, 0x00000043u, 0x3F000000u, 0x0004002Bu,
    0x00000033u, 0x0000004Eu, 0x00000003u, 0x0004002Bu, 0x00000033u, 0x00000052u,
    0x00000005u, 0x0004002Bu, 0x00000033u, 0x00000056u, 0x00000006u, 0x0004002Bu,
    0x00000008u, 0x0000005Au, 0x3F800000u, 0x0004002Bu, 0x00000033u, 0x00000072u,
    0x00000007u, 0x0004002Bu, 0x00000033u, 0x0000009Du, 0x00000008u, 0x0004002Bu,
    0x00000008u, 0x000000C8u, 0x40000000u, 0x0004002Bu, 0x00000008u, 0x000000CBu,
    0x40400000u, 0x0004002Bu, 0x00000008u, 0x000000D8u, 0xC0000000u, 0x0004002Bu,
    0x00000033u, 0x000000E6u, 0x00000004u, 0x0004002Bu, 0x00000033u, 0x000000EFu,
    0x00000001u, 0x00040020u, 0x000000F0u, 0x00000002u, 0x0000002Cu, 0x0004002Bu,
    0x00000033u, 0x000000FBu, 0x00000002u, 0x0004002Bu, 0x00000008u, 0x00000106u,
    0x3ED1B717u, 0x0004002Bu, 0x00000008u, 0x00000109u, 0x45800000u, 0x0004002Bu,
    0x00000033u, 0x0000010Bu, 0x0000000Bu, 0x00040020u, 0x0000010Eu, 0x00000002u,
    0x00000006u, 0x0004002Bu, 0x00000033u, 0x00000118u, 0x00000010u, 0x0004002Bu,
    0x00000006u, 0x0000011Au, 0x00008000u, 0x0004002Bu, 0x00000006u, 0x0000011Eu,
    0x7FFFFFFFu, 0x0004002Bu, 0x00000033u, 0x00000122u, 0x00000017u, 0x0004002Bu,
    0x00000033u, 0x00000126u, 0x0000000Du, 0x0004002Bu, 0x00000006u, 0x00000128u,
    0x0001C000u, 0x0004002Bu, 0x00000008u, 0x0000012Eu, 0x4B800000u, 0x0004002Bu,
    0x00000006u, 0x00000133u, 0x00000070u, 0x0004002Bu, 0x00000006u, 0x00000139u,
    0x0000008Fu, 0x0004002Bu, 0x00000006u, 0x0000013Bu, 0x00007C00u, 0x0004002Bu,
    0x00000006u, 0x00000143u, 0x007FFFFFu, 0x0004002Bu, 0x00000006u, 0x00000147u,
    0x00007E00u, 0x00040017u, 0x00000152u, 0x00000006u, 0x00000003u, 0x00040020u,
    0x00000153u, 0x00000001u, 0x00000152u, 0x0004003Bu, 0x00000153u, 0x00000154u,
    0x00000001u, 0x0005001Eu, 0x00000159u, 0x00000006u, 0x00000006u, 0x00000006u,
    0x00040020u, 0x0000015Au, 0x00000009u, 0x00000159u, 0x0004003Bu, 0x0000015Au,
    0x0000015Bu, 0x00000009u, 0x00040020u, 0x0000015Cu, 0x00000009u, 0x00000006u,
    0x0003001Du, 0x00000176u, 0x00000006u, 0x0003001Eu, 0x00000177u, 0x00000176u,
    0x00040020u, 0x00000178u, 0x00000002u, 0x00000177u, 0x0004003Bu, 0x00000178u,
    0x00000179u, 0x00000002u, 0x0004002Bu, 0x00000006u, 0x00000189u, 0x00000040u,
    0x0004001Cu, 0x0000018Au, 0x00000006u, 0x00000189u, 0x0004002Bu, 0x00000006u,
    0x0000018Bu, 0x00000020u, 0x0004002Bu, 0x00000006u, 0x0000018Cu, 0x00000008u,
    0x0004002Bu, 0x00000006u, 0x0000018Du, 0x00000028u, 0x0004002Bu, 0x00000006u,
    0x0000018Eu, 0x00000002u, 0x0004002Bu, 0x00000006u, 0x0000018Fu, 0x00000022u,
    0x0004002Bu, 0x00000006u, 0x00000190u, 0x0000000Au, 0x0004002Bu, 0x00000006u,
    0x00000191u, 0x0000002Au, 0x0004002Bu, 0x00000006u, 0x00000192u, 0x00000030u,
    0x0004002Bu, 0x00000006u, 0x00000193u, 0x00000010u, 0x0004002Bu, 0x00000006u,
    0x00000194u, 0x00000038u, 0x0004002Bu, 0x00000006u, 0x00000195u, 0x00000018u,
    0x0004002Bu, 0x00000006u, 0x00000196u, 0x00000032u, 0x0004002Bu, 0x00000006u,
    0x00000197u, 0x00000012u, 0x0004002Bu, 0x00000006u, 0x00000198u, 0x0000003Au,
    0x0004002Bu, 0x00000006u, 0x00000199u, 0x0000001Au, 0x0004002Bu, 0x00000006u,
    0x0000019Au, 0x0000000Cu, 0x0004002Bu, 0x00000006u, 0x0000019Bu, 0x0000002Cu,
    0x0004002Bu, 0x00000006u, 0x0000019Cu, 0x00000004u, 0x0004002Bu, 0x00000006u,
    0x0000019Du, 0x00000024u, 0x0004002Bu, 0x00000006u, 0x0000019Eu, 0x0000000Eu,
    0x0004002Bu, 0x00000006u, 0x0000019Fu, 0x0000002Eu, 0x0004002Bu, 0x00000006u,
    0x000001A0u, 0x00000006u, 0x0004002Bu, 0x00000006u, 0x000001A1u, 0x00000026u,
    0x0004002Bu, 0x00000006u, 0x000001A2u, 0x0000003Cu, 0x0004002Bu, 0x00000006u,
    0x000001A3u, 0x0000001Cu, 0x0004002Bu, 0x00000006u, 0x000001A4u, 0x00000034u,
    0x0004002Bu, 0x00000006u, 0x000001A5u, 0x00000014u, 0x0004002Bu, 0x00000006u,
    0x000001A6u, 0x0000003Eu, 0x0004002Bu, 0x00000006u, 0x000001A7u, 0x0000001Eu,
    0x0004002Bu, 0x00000006u, 0x000001A8u, 0x00000036u, 0x0004002Bu, 0x00000006u,
    0x000001A9u, 0x00000016u, 0x0004002Bu, 0x00000006u, 0x000001AAu, 0x00000023u,
    0x0004002Bu, 0x00000006u, 0x000001ABu, 0x0000000Bu, 0x0004002Bu, 0x00000006u,
    0x000001ACu, 0x0000002Bu, 0x0004002Bu, 0x00000006u, 0x000001ADu, 0x00000021u,
    0x0004002Bu, 0x00000006u, 0x000001AEu, 0x00000009u, 0x0004002Bu, 0x00000006u,
    0x000001AFu, 0x00000029u, 0x0004002Bu, 0x00000006u, 0x000001B0u, 0x00000033u,
    0x0004002Bu, 0x00000006u, 0x000001B1u, 0x00000013u, 0x0004002Bu, 0x00000006u,
    0x000001B2u, 0x0000003Bu, 0x0004002Bu, 0x00000006u, 0x000001B3u, 0x0000001Bu,
    0x0004002Bu, 0x00000006u, 0x000001B4u, 0x00000031u, 0x0004002Bu, 0x00000006u,
    0x000001B5u, 0x00000011u, 0x0004002Bu, 0x00000006u, 0x000001B6u, 0x00000039u,
    0x0004002Bu, 0x00000006u, 0x000001B7u, 0x00000019u, 0x0004002Bu, 0x00000006u,
    0x000001B8u, 0x0000000Fu, 0x0004002Bu, 0x00000006u, 0x000001B9u, 0x0000002Fu,
    0x0004002Bu, 0x00000006u, 0x000001BAu, 0x00000007u, 0x0004002Bu, 0x00000006u,
    0x000001BBu, 0x00000027u, 0x0004002Bu, 0x00000006u, 0x000001BCu, 0x0000000Du,
    0x0004002Bu, 0x00000006u, 0x000001BDu, 0x0000002Du, 0x0004002Bu, 0x00000006u,
    0x000001BEu, 0x00000005u, 0x0004002Bu, 0x00000006u, 0x000001BFu, 0x00000025u,
    0x0004002Bu, 0x00000006u, 0x000001C0u, 0x0000003Fu, 0x0004002Bu, 0x00000006u,
    0x000001C1u, 0x0000001Fu, 0x0004002Bu, 0x00000006u, 0x000001C2u, 0x00000037u,
    0x0004002Bu, 0x00000006u, 0x000001C3u, 0x00000017u, 0x0004002Bu, 0x00000006u,
    0x000001C4u, 0x0000003Du, 0x0004002Bu, 0x00000006u, 0x000001C5u, 0x0000001Du,
    0x0004002Bu, 0x00000006u, 0x000001C6u, 0x00000035u, 0x0004002Bu, 0x00000006u,
    0x000001C7u, 0x00000015u, 0x0043002Cu, 0x0000018Au, 0x000001C8u, 0x00000022u,
    0x0000018Bu, 0x0000018Cu, 0x0000018Du, 0x0000018Eu, 0x0000018Fu, 0x00000190u,
    0x00000191u, 0x00000192u, 0x00000193u, 0x00000194u, 0x00000195u, 0x00000196u,
    0x00000197u, 0x00000198u, 0x00000199u, 0x0000019Au, 0x0000019Bu, 0x0000019Cu,
    0x0000019Du, 0x0000019Eu, 0x0000019Fu, 0x000001A0u, 0x000001A1u, 0x000001A2u,
    0x000001A3u, 0x000001A4u, 0x000001A5u, 0x000001A6u, 0x000001A7u, 0x000001A8u,
    0x000001A9u, 0x0000002Du, 0x000001AAu, 0x000001ABu, 0x000001ACu, 0x0000003Bu,
    0x000001ADu, 0x000001AEu, 0x000001AFu, 0x000001B0u, 0x000001B1u, 0x000001B2u,
    0x000001B3u, 0x000001B4u, 0x000001B5u, 0x000001B6u, 0x000001B7u, 0x000001B8u,
    0x000001B9u, 0x000001BAu, 0x000001BBu, 0x000001BCu, 0x000001BDu, 0x000001BEu,
    0x000001BFu, 0x000001C0u, 0x000001C1u, 0x000001C2u, 0x000001C3u, 0x000001C4u,
    0x000001C5u, 0x000001C6u, 0x000001C7u, 0x00040020u, 0x000001D1u, 0x00000007u,
    0x0000018Au, 0x0004002Bu, 0x00000008u, 0x000001D7u, 0x3C800000u, 0x0003001Du,
    0x00000215u, 0x00000006u, 0x0003001Eu, 0x00000216u, 0x00000215u, 0x00040020u,
    0x00000217u, 0x00000002u, 0x00000216u, 0x0004003Bu, 0x00000217u, 0x00000218u,
    0x00000002u, 0x0004002Bu, 0x00000006u, 0x0000021Au, 0xC0000000u, 0x0004002Bu,
    0x00000033u, 0x00000221u, 0x00000014u, 0x0004002Bu, 0x00000033u, 0x0000022Au,
    0x0000000Au, 0x0004002Bu, 0x00000033u, 0x0000023Au, 0x00000009u, 0x0004002Bu,
    0x00000006u, 0x00000253u, 0x3C000000u, 0x0006002Cu, 0x00000152u, 0x00000256u,
    0x00000193u, 0x00000193u, 0x0000003Bu, 0x00050036u, 0x00000002u, 0x00000004u,
    0x00000000u, 0x00000003u, 0x000200F8u, 0x00000005u, 0x0004003Bu, 0x000001D1u,
    0x000001D2u, 0x00000007u, 0x000300F7u, 0x00000257u, 0x00000000u, 0x000300FBu,
    0x00000022u, 0x00000258u, 0x000200F8u, 0x00000258u, 0x0004003Du, 0x00000152u,
    0x00000155u, 0x00000154u, 0x00050051u, 0x00000006u, 0x00000158u, 0x00000155u,
    0x00000000u, 0x00050041u, 0x0000015Cu, 0x0000015Du, 0x0000015Bu, 0x00000034u,
    0x0004003Du, 0x00000006u, 0x0000015Eu, 0x0000015Du, 0x000500AEu, 0x00000023u,
    0x0000015Fu, 0x00000158u, 0x0000015Eu, 0x000400A8u, 0x00000023u, 0x00000160u,
    0x0000015Fu, 0x000300F7u, 0x00000162u, 0x00000000u, 0x000400FAu, 0x00000160u,
    0x00000161u, 0x00000162u, 0x000200F8u, 0x00000161u, 0x00050051u, 0x00000006u,
    0x00000164u, 0x00000155u, 0x00000001u, 0x00050041u, 0x0000015Cu, 0x00000165u,
    0x0000015Bu, 0x000000EFu, 0x0004003Du, 0x00000006u, 0x00000166u, 0x00000165u,
    0x000500AEu, 0x00000023u, 0x00000167u, 0x00000164u, 0x00000166u, 0x000200F9u,
    0x00000162u, 0x000200F8u, 0x00000162u, 0x000700F5u, 0x00000023u, 0x00000168u,
    0x0000015Fu, 0x00000258u, 0x00000167u, 0x00000161u, 0x000300F7u, 0x0000016Au,
    0x00000000u, 0x000400FAu, 0x00000168u, 0x00000169u, 0x0000016Au, 0x000200F8u,
    0x00000169u, 0x000200F9u, 0x00000257u, 0x000200F8u, 0x0000016Au, 0x00050051u,
    0x00000006u, 0x0000016Eu, 0x00000155u, 0x00000001u, 0x00050084u, 0x00000006u,
    0x00000171u, 0x0000016Eu, 0x0000015Eu, 0x00050080u, 0x00000006u, 0x00000174u,
    0x00000171u, 0x00000158u, 0x00060041u, 0x0000010Eu, 0x0000017Bu, 0x00000179u,
    0x00000034u, 0x00000174u, 0x0004003Du, 0x00000006u, 0x0000017Cu, 0x0000017Bu,
    0x000500C7u, 0x00000006u, 0x00000180u, 0x0000017Cu, 0x0000003Du, 0x000500C2u,
    0x00000006u, 0x00000182u, 0x0000017Cu, 0x0000009Du, 0x000500C7u, 0x00000006u,
    0x00000183u, 0x00000182u, 0x0000003Du, 0x000500C2u, 0x00000006u, 0x00000185u,
    0x0000017Cu, 0x00000118u, 0x000500C7u, 0x00000006u, 0x00000186u, 0x00000185u,
    0x0000003Du, 0x000500C7u, 0x00000006u, 0x000001CBu, 0x0000016Eu, 0x000001BAu,
    0x00050084u, 0x00000006u, 0x000001CCu, 0x000001CBu, 0x0000018Cu, 0x000500C7u,
    0x00000006u, 0x000001CFu, 0x00000158u, 0x000001BAu, 0x00050080u, 0x00000006u,
    0x000001D0u, 0x000001CCu, 0x000001CFu, 0x0003003Eu, 0x000001D2u, 0x000001C8u,
    0x00050041u, 0x00000007u, 0x000001D3u, 0x000001D2u, 0x000001D0u, 0x0004003Du,
    0x00000006u, 0x000001D4u, 0x000001D3u, 0x00040070u, 0x00000008u, 0x000001D5u,
    0x000001D4u, 0x00050081u, 0x00000008u, 0x000001D6u, 0x000001D5u, 0x00000043u,
    0x00050085u, 0x00000008u, 0x000001D8u, 0x000001D6u, 0x000001D7u, 0x000300F7u,
    0x00000283u, 0x00000000u, 0x000300FBu, 0x00000022u, 0x0000026Du, 0x000200F8u,
    0x0000026Du, 0x000500AAu, 0x00000023u, 0x0000026Fu, 0x00000180u, 0x00000022u,
    0x000300F7u, 0x00000271u, 0x00000000u, 0x000400FAu, 0x0000026Fu, 0x00000270u,
    0x00000271u, 0x000200F8u, 0x00000270u, 0x000200F9u, 0x00000283u, 0x000200F8u,
    0x00000271u, 0x00060041u, 0x00000036u, 0x00000273u, 0x00000032u, 0x00000034u,
    0x00000180u, 0x0004003Du, 0x00000008u, 0x00000274u, 0x00000273u, 0x00050080u,
    0x00000006u, 0x00000276u, 0x00000180u, 0x0000003Bu, 0x0007000Cu, 0x00000006u,
    0x00000277u, 0x00000001u, 0x00000026u, 0x00000276u, 0x0000003Du, 0x00060041u,
    0x00000036u, 0x00000278u, 0x00000032u, 0x00000034u, 0x00000277u, 0x0004003Du,
    0x00000008u, 0x00000279u, 0x00000278u, 0x00050083u, 0x00000008u, 0x0000027Cu,
    0x000001D8u, 0x00000043u, 0x00050083u, 0x00000008u, 0x0000027Fu, 0x00000279u,
    0x00000274u, 0x00050085u, 0x00000008u, 0x00000280u, 0x0000027Cu, 0x0000027Fu,
    0x00050081u, 0x00000008u, 0x00000281u, 0x00000274u, 0x00000280u, 0x0007000Cu,
    0x00000008u, 0x00000282u, 0x00000001u, 0x00000028u, 0x00000027u, 0x00000281u,
    0x000200F9u, 0x00000283u, 0x000200F8u, 0x00000283u, 0x000700F5u, 0x00000008u,
    0x00000444u, 0x00000027u, 0x00000270u, 0x00000282u, 0x00000271u, 0x000300F7u,
    0x000002A1u, 0x00000000u, 0x000300FBu, 0x00000022u, 0x0000028Bu, 0x000200F8u,
    0x0000028Bu, 0x000500AAu, 0x00000023u, 0x0000028Du, 0x00000183u, 0x00000022u,
    0x000300F7u, 0x0000028Fu, 0x00000000u, 0x000400FAu, 0x0000028Du, 0x0000028Eu,
    0x0000028Fu, 0x000200F8u, 0x0000028Eu, 0x000200F9u, 0x000002A1u, 0x000200F8u,
    0x0000028Fu, 0x00060041u, 0x00000036u, 0x00000291u, 0x00000032u, 0x00000034u,
    0x00000183u, 0x0004003Du, 0x00000008u, 0x00000292u, 0x00000291u, 0x00050080u,
    0x00000006u, 0x00000294u, 0x00000183u, 0x0000003Bu, 0x0007000Cu, 0x00000006u,
    0x00000295u, 0x00000001u, 0x00000026u, 0x00000294u, 0x0000003Du, 0x00060041u,
    0x00000036u, 0x00000296u, 0x00000032u, 0x00000034u, 0x00000295u, 0x0004003Du,
    0x00000008u, 0x00000297u, 0x00000296u, 0x00050083u, 0x00000008u, 0x0000029Au,
    0x000001D8u, 0x00000043u, 0x00050083u, 0x00000008u, 0x0000029Du, 0x00000297u,
    0x00000292u, 0x00050085u, 0x00000008u, 0x0000029Eu, 0x0000029Au, 0x0000029Du,
    0x00050081u, 0x00000008u, 0x0000029Fu, 0x00000292u, 0x0000029Eu, 0x0007000Cu,
    0x00000008u, 0x000002A0u, 0x00000001u, 0x00000028u, 0x00000027u, 0x0000029Fu,
    0x000200F9u, 0x000002A1u, 0x000200F8u, 0x000002A1u, 0x000700F5u, 0x00000008u,
    0x00000445u, 0x00000027u, 0x0000028Eu, 0x000002A0u, 0x0000028Fu, 0x000300F7u,
    0x000002BFu, 0x00000000u, 0x000300FBu, 0x00000022u, 0x000002A9u, 0x000200F8u,
    0x000002A9u, 0x000500AAu, 0x00000023u, 0x000002ABu, 0x00000186u, 0x00000022u,
    0x000300F7u, 0x000002ADu, 0x00000000u, 0x000400FAu, 0x000002ABu, 0x000002ACu,
    0x000002ADu, 0x000200F8u, 0x000002ACu, 0x000200F9u, 0x000002BFu, 0x000200F8u,
    0x000002ADu, 0x00060041u, 0x00000036u, 0x000002AFu, 0x00000032u, 0x00000034u,
    0x00000186u, 0x0004003Du, 0x00000008u, 0x000002B0u, 0x000002AFu, 0x00050080u,
    0x00000006u, 0x000002B2u, 0x00000186u, 0x0000003Bu, 0x0007000Cu, 0x00000006u,
    0x000002B3u, 0x00000001u, 0x00000026u, 0x000002B2u, 0x0000003Du, 0x00060041u,
    0x00000036u, 0x000002B4u, 0x00000032u, 0x00000034u, 0x000002B3u, 0x0004003Du,
    0x00000008u, 0x000002B5u, 0x000002B4u, 0x00050083u, 0x00000008u, 0x000002B8u,
    0x000001D8u, 0x00000043u, 0x00050083u, 0x00000008u, 0x000002BBu, 0x000002B5u,
    0x000002B0u, 0x00050085u, 0x00000008u, 0x000002BCu, 0x000002B8u, 0x000002BBu,
    0x00050081u, 0x00000008u, 0x000002BDu, 0x000002B0u, 0x000002BCu, 0x0007000Cu,
    0x00000008u, 0x000002BEu, 0x00000001u, 0x00000028u, 0x00000027u, 0x000002BDu,
    0x000200F9u, 0x000002BFu, 0x000200F8u, 0x000002BFu, 0x000700F5u, 0x00000008u,
    0x00000446u, 0x00000027u, 0x000002ACu, 0x000002BEu, 0x000002ADu, 0x00060050u,
    0x00000014u, 0x000001ECu, 0x00000444u, 0x00000445u, 0x00000446u, 0x00060041u,
    0x000000F0u, 0x000002C3u, 0x00000032u, 0x000000EFu, 0x00000034u, 0x0004003Du,
    0x0000002Cu, 0x000002C4u, 0x000002C3u, 0x0008004Fu, 0x00000014u, 0x000002C5u,
    0x000002C4u, 0x000002C4u, 0x00000000u, 0x00000001u, 0x00000002u, 0x00050094u,
    0x00000008u, 0x000002C7u, 0x000002C5u, 0x000001ECu, 0x00060041u, 0x000000F0u,
    0x000002C8u, 0x00000032u, 0x000000EFu, 0x000000EFu, 0x0004003Du, 0x0000002Cu,
    0x000002C9u, 0x000002C8u, 0x0008004Fu, 0x00000014u, 0x000002CAu, 0x000002C9u,
    0x000002C9u, 0x00000000u, 0x00000001u, 0x00000002u, 0x00050094u, 0x00000008u,
    0x000002CCu, 0x000002CAu, 0x000001ECu, 0x00060041u, 0x000000F0u, 0x000002CDu,
    0x00000032u, 0x000000EFu, 0x000000FBu, 0x0004003Du, 0x0000002Cu, 0x000002CEu,
    0x000002CDu, 0x0008004Fu, 0x00000014u, 0x000002CFu, 0x000002CEu, 0x000002CEu,
    0x00000000u, 0x00000001u, 0x00000002u, 0x00050094u, 0x00000008u, 0x000002D1u,
    0x000002CFu, 0x000001ECu, 0x00060050u, 0x00000014u, 0x000002D2u, 0x000002C7u,
    0x000002CCu, 0x000002D1u, 0x00060041u, 0x00000036u, 0x000001F2u, 0x00000032u,
    0x00000034u, 0x00000180u, 0x0004003Du, 0x00000008u, 0x000001F3u, 0x000001F2u,
    0x00060041u, 0x00000036u, 0x000001F6u, 0x00000032u, 0x00000034u, 0x00000183u,
    0x0004003Du, 0x00000008u, 0x000001F7u, 0x000001F6u, 0x00060041u, 0x00000036u,
    0x000001FAu, 0x00000032u, 0x00000034u, 0x00000186u, 0x0004003Du, 0x00000008u,
    0x000001FBu, 0x000001FAu, 0x00060050u, 0x00000014u, 0x000001FCu, 0x000001F3u,
    0x000001F7u, 0x000001FBu, 0x00050094u, 0x00000008u, 0x000002D9u, 0x000002C5u,
    0x000001FCu, 0x00050094u, 0x00000008u, 0x000002DEu, 0x000002CAu, 0x000001FCu,
    0x00050094u, 0x00000008u, 0x000002E3u, 0x000002CFu, 0x000001FCu, 0x00060050u,
    0x00000014u, 0x000002E4u, 0x000002D9u, 0x000002DEu, 0x000002E3u, 0x00050041u,
    0x000000F0u, 0x00000200u, 0x00000032u, 0x000000FBu, 0x0004003Du, 0x0000002Cu,
    0x00000201u, 0x00000200u, 0x0008004Fu, 0x00000014u, 0x00000202u, 0x00000201u,
    0x00000201u, 0x00000000u, 0x00000001u, 0x00000002u, 0x00050094u, 0x00000008u,
    0x00000204u, 0x00000202u, 0x000002E4u, 0x0007000Cu, 0x00000008u, 0x0000020Bu,
    0x00000001u, 0x00000028u, 0x000002DEu, 0x000002E3u, 0x0007000Cu, 0x00000008u,
    0x0000020Cu, 0x00000001u, 0x00000028u, 0x000002D9u, 0x0000020Bu, 0x000300F7u,
    0x0000037Cu, 0x00000000u, 0x000300FBu, 0x00000022u, 0x000002FBu, 0x000200F8u,
    0x000002FBu, 0x00050041u, 0x00000036u, 0x000002FCu, 0x00000032u, 0x0000004Eu,
    0x0004003Du, 0x00000008u, 0x000002FDu, 0x000002FCu, 0x00050041u, 0x00000036u,
    0x000002FEu, 0x00000032u, 0x00000052u, 0x0004003Du, 0x00000008u, 0x000002FFu,
    0x000002FEu, 0x00050041u, 0x00000036u, 0x00000300u, 0x00000032u, 0x00000056u,
    0x0004003Du, 0x00000008u, 0x00000301u, 0x00000300u, 0x000500BEu, 0x00000023u,
    0x00000303u, 0x000002FFu, 0x0000005Au, 0x000500BCu, 0x00000023u, 0x00000306u,
    0x00000204u, 0x000002FFu, 0x000500A6u, 0x00000023u, 0x00000307u, 0x00000303u,
    0x00000306u, 0x000300F7u, 0x00000349u, 0x00000000u, 0x000400FAu, 0x00000307u,
    0x00000308u, 0x00000349u, 0x000200F8u, 0x00000308u, 0x000500BCu, 0x00000023u,
    0x0000030Au, 0x00000204u, 0x00000027u, 0x000300F7u, 0x0000030Du, 0x00000000u,
    0x000400FAu, 0x0000030Au, 0x0000030Bu, 0x0000030Du, 0x000200F8u, 0x0000030Bu,
    0x000200F9u, 0x0000037Cu, 0x000200F8u, 0x0000030Du, 0x000500BAu, 0x00000023u,
    0x0000030Fu, 0x000002FFu, 0x00000027u, 0x000600A9u, 0x00000008u, 0x00000311u,
    0x0000030Fu, 0x000002FFu, 0x0000005Au, 0x00050085u, 0x00000008u, 0x00000314u,
    0x000002FDu, 0x00000311u, 0x00050041u, 0x00000036u, 0x00000315u, 0x00000032u,
    0x00000072u, 0x0004003Du, 0x00000008u, 0x00000316u, 0x00000315u, 0x000500BCu,
    0x00000023u, 0x00000318u, 0x00000316u, 0x00000027u, 0x000300F7u, 0x0000032Au,
    0x00000000u, 0x000400FAu, 0x00000318u, 0x00000319u, 0x0000032Au, 0x000200F8u,
    0x00000319u, 0x000500B7u, 0x00000023u, 0x0000031Bu, 0x00000301u, 0x0000005Au,
    0x000300F7u, 0x00000328u, 0x00000000u, 0x000400FAu, 0x0000031Bu, 0x0000031Cu,
    0x00000328u, 0x000200F8u, 0x0000031Cu, 0x00050088u, 0x00000008u, 0x00000322u,
    0x00000204u, 0x00000311u, 0x0007000Cu, 0x00000008u, 0x00000324u, 0x00000001u,
    0x0000001Au, 0x00000322u, 0x00000301u, 0x00050085u, 0x00000008u, 0x00000325u,
    0x00000314u, 0x00000324u, 0x00050088u, 0x00000008u, 0x00000327u, 0x00000325u,
    0x00000204u, 0x000200F9u, 0x0000037Cu, 0x000200F8u, 0x00000328u, 0x000200F9u,
    0x0000037Cu, 0x000200F8u, 0x0000032Au, 0x000500B7u, 0x00000023u, 0x0000032Cu,
    0x00000301u, 0x0000005Au, 0x000300F7u, 0x00000337u, 0x00000000u, 0x000400FAu,
    0x0000032Cu, 0x0000032Du, 0x00000333u, 0x000200F8u, 0x0000032Du, 0x00050088u,
    0x00000008u, 0x00000330u, 0x00000204u, 0x00000311u, 0x0007000Cu, 0x00000008u,
    0x00000332u, 0x00000001u, 0x0000001Au, 0x00000330u, 0x00000301u, 0x000200F9u,
    0x00000337u, 0x000200F8u, 0x00000333u, 0x00050088u, 0x00000008u, 0x00000336u,
    0x00000204u, 0x00000311u, 0x000200F9u, 0x00000337u, 0x000200F8u, 0x00000337u,
    0x000700F5u, 0x00000008u, 0x00000447u, 0x00000332u, 0x0000032Du, 0x00000336u,
    0x00000333u, 0x00050041u, 0x00000036u, 0x0000033Au, 0x00000032u, 0x0000009Du,
    0x0004003Du, 0x00000008u, 0x0000033Bu, 0x0000033Au, 0x00050088u, 0x00000008u,
    0x0000033Cu, 0x0000020Cu, 0x0000033Bu, 0x0007000Cu, 0x00000008u, 0x0000033Du,
    0x00000001u, 0x00000025u, 0x0000005Au, 0x0000033Cu, 0x00050085u, 0x00000008u,
    0x00000340u, 0x00000316u, 0x0000033Du, 0x00050083u, 0x00000008u, 0x00000343u,
    0x00000314u, 0x00000316u, 0x00050085u, 0x00000008u, 0x00000345u, 0x00000343u,
    0x00000447u, 0x00050081u, 0x00000008u, 0x00000346u, 0x00000340u, 0x00000345u,
    0x00050088u, 0x00000008u, 0x00000348u, 0x00000346u, 0x00000204u, 0x000200F9u,
    0x0000037Cu, 0x000200F8u, 0x00000349u, 0x00050083u, 0x00000008u, 0x0000034Bu,
    0x0000005Au, 0x000002FFu, 0x00050083u, 0x00000008u, 0x0000034Eu, 0x00000204u,
    0x000002FFu, 0x00050088u, 0x00000008u, 0x00000350u, 0x0000034Eu, 0x0000034Bu,
    0x00050085u, 0x00000008u, 0x00000353u, 0x00000350u, 0x00000350u, 0x00050085u,
    0x00000008u, 0x00000356u, 0x00000353u, 0x00000350u, 0x00050085u, 0x00000008u,
    0x00000359u, 0x000002FDu, 0x000002FFu, 0x00050085u, 0x00000008u, 0x0000035Cu,
    0x000002FDu, 0x0000034Bu, 0x00050085u, 0x00000008u, 0x0000035Eu, 0x000000C8u,
    0x00000356u, 0x00050085u, 0x00000008u, 0x00000360u, 0x000000CBu, 0x00000353u,
    0x00050083u, 0x00000008u, 0x00000361u, 0x0000035Eu, 0x00000360u, 0x00050081u,
    0x00000008u, 0x00000362u, 0x00000361u, 0x0000005Au, 0x00050085u, 0x00000008u,
    0x00000365u, 0x000000C8u, 0x00000353u, 0x00050083u, 0x00000008u, 0x00000366u,
    0x00000356u, 0x00000365u, 0x00050081u, 0x00000008u, 0x00000368u, 0x00000366u,
    0x00000350u, 0x00050085u, 0x00000008u, 0x0000036Au, 0x000000D8u, 0x00000356u,
    0x00050081u, 0x00000008u, 0x0000036Du, 0x0000036Au, 0x00000360u, 0x00050085u,
    0x00000008u, 0x00000370u, 0x00000362u, 0x00000359u, 0x00050085u, 0x00000008u,
    0x00000373u, 0x00000368u, 0x0000035Cu, 0x00050081u, 0x00000008u, 0x00000374u,
    0x00000370u, 0x00000373u, 0x00050041u, 0x00000036u, 0x00000376u, 0x00000032u,
    0x000000E6u, 0x0004003Du, 0x00000008u, 0x00000377u, 0x00000376u, 0x00050085u,
    0x00000008u, 0x00000378u, 0x0000036Du, 0x00000377u, 0x00050081u, 0x00000008u,
    0x00000379u, 0x00000374u, 0x00000378u, 0x00050088u, 0x00000008u, 0x0000037Bu,
    0x00000379u, 0x00000204u, 0x000200F9u, 0x0000037Cu, 0x000200F8u, 0x0000037Cu,
    0x000D00F5u, 0x00000008u, 0x00000448u, 0x000002FDu, 0x0000030Bu, 0x00000327u,
    0x0000031Cu, 0x000002FDu, 0x00000328u, 0x00000348u, 0x00000337u, 0x0000037Bu,
    0x00000349u, 0x00050041u, 0x0000015Cu, 0x00000210u, 0x0000015Bu, 0x000000FBu,
    0x0004003Du, 0x00000006u, 0x00000211u, 0x00000210u, 0x000500ABu, 0x00000023u,
    0x00000212u, 0x00000211u, 0x00000022u, 0x000300F7u, 0x00000214u, 0x00000000u,
    0x000400FAu, 0x00000212u, 0x00000213u, 0x00000235u, 0x000200F8u, 0x00000213u,
    0x00050085u, 0x00000008u, 0x0000021Eu, 0x000002D1u, 0x00000448u, 0x00050085u,
    0x00000008u, 0x00000382u, 0x0000021Eu, 0x00000106u, 0x00050081u, 0x00000008u,
    0x00000383u, 0x00000382u, 0x00000043u, 0x0008000Cu, 0x00000008u, 0x00000384u,
    0x00000001u, 0x0000002Bu, 0x00000383u, 0x00000027u, 0x00000109u, 0x0004006Du,
    0x00000006u, 0x00000386u, 0x00000384u, 0x00060041u, 0x0000010Eu, 0x00000387u,
    0x00000032u, 0x0000010Bu, 0x00000386u, 0x0004003Du, 0x00000006u, 0x00000388u,
    0x00000387u, 0x000500C4u, 0x00000006u, 0x00000222u, 0x00000388u, 0x00000221u,
    0x000500C5u, 0x00000006u, 0x00000223u, 0x0000021Au, 0x00000222u, 0x00050085u,
    0x00000008u, 0x00000227u, 0x000002CCu, 0x00000448u, 0x00050085u, 0x00000008u,
    0x0000038Du, 0x00000227u, 0x00000106u, 0x00050081u, 0x00000008u, 0x0000038Eu,
    0x0000038Du, 0x00000043u, 0x0008000Cu, 0x00000008u, 0x0000038Fu, 0x00000001u,
    0x0000002Bu, 0x0000038Eu, 0x00000027u, 0x00000109u, 0x0004006Du, 0x00000006u,
    0x00000391u, 0x0000038Fu, 0x00060041u, 0x0000010Eu, 0x00000392u, 0x00000032u,
    0x0000010Bu, 0x00000391u, 0x0004003Du, 0x00000006u, 0x00000393u, 0x00000392u,
    0x000500C4u, 0x00000006u, 0x0000022Bu, 0x00000393u, 0x0000022Au, 0x000500C5u,
    0x00000006u, 0x0000022Cu, 0x00000223u, 0x0000022Bu, 0x00050085u, 0x00000008u,
    0x00000230u, 0x000002C7u, 0x00000448u, 0x00050085u, 0x00000008u, 0x00000398u,
    0x00000230u, 0x00000106u, 0x00050081u, 0x00000008u, 0x00000399u, 0x00000398u,
    0x00000043u, 0x0008000Cu, 0x00000008u, 0x0000039Au, 0x00000001u, 0x0000002Bu,
    0x00000399u, 0x00000027u, 0x00000109u, 0x0004006Du, 0x00000006u, 0x0000039Cu,
    0x0000039Au, 0x00060041u, 0x0000010Eu, 0x0000039Du, 0x00000032u, 0x0000010Bu,
    0x0000039Cu, 0x0004003Du, 0x00000006u, 0x0000039Eu, 0x0000039Du, 0x000500C5u,
    0x00000006u, 0x00000233u, 0x0000022Cu, 0x0000039Eu, 0x00060041u, 0x0000010Eu,
    0x00000234u, 0x00000218u, 0x00000034u, 0x00000174u, 0x0003003Eu, 0x00000234u,
    0x00000233u, 0x000200F9u, 0x00000214u, 0x000200F8u, 0x00000235u, 0x0005008Eu,
    0x00000014u, 0x00000239u, 0x000002D2u, 0x00000448u, 0x00050041u, 0x00000036u,
    0x0000023Bu, 0x00000032u, 0x0000023Au, 0x0004003Du, 0x00000008u, 0x0000023Cu,
    0x0000023Bu, 0x00060050u, 0x00000014u, 0x0000023Du, 0x0000023Cu, 0x0000023Cu,
    0x0000023Cu, 0x00050088u, 0x00000014u, 0x0000023Eu, 0x00000239u, 0x0000023Du,
    0x00050084u, 0x00000006u, 0x00000240u, 0x00000174u, 0x0000018Eu, 0x00050051u,
    0x00000008u, 0x00000243u, 0x0000023Eu, 0x00000000u, 0x0004007Cu, 0x00000006u,
    0x000003A9u, 0x00000243u, 0x000500C2u, 0x00000006u, 0x000003ABu, 0x000003A9u,
    0x00000118u, 0x000500C7u, 0x00000006u, 0x000003ACu, 0x000003ABu, 0x0000011Au,
    0x000500C7u, 0x00000006u, 0x000003AEu, 0x000003A9u, 0x0000011Eu, 0x000500C2u,
    0x00000006u, 0x000003B0u, 0x000003AEu, 0x00000122u, 0x000500C2u, 0x00000006u,
    0x000003B2u, 0x000003AEu, 0x00000126u, 0x00050082u, 0x00000006u, 0x000003B3u,
    0x000003B2u, 0x00000128u, 0x0004007Cu, 0x00000008u, 0x000003B5u, 0x000003AEu,
    0x0007000Cu, 0x00000008u, 0x000003B6u, 0x00000001u, 0x00000025u, 0x000003B5u,
    0x0000005Au, 0x00050085u, 0x00000008u, 0x000003B7u, 0x000003B6u, 0x0000012Eu,
    0x0004006Du, 0x00000006u, 0x000003B8u, 0x000003B7u, 0x000500B2u, 0x00000023u,
    0x000003BAu, 0x000003B0u, 0x00000133u, 0x000600A9u, 0x00000006u, 0x000003BDu,
    0x000003BAu, 0x000003B8u, 0x000003B3u, 0x000500AEu, 0x00000023u, 0x000003BFu,
    0x000003B0u, 0x00000139u, 0x000600A9u, 0x00000006u, 0x000003C1u, 0x000003BFu,
    0x0000013Bu, 0x000003BDu, 0x000500AAu, 0x00000023u, 0x000003C3u, 0x000003B0u,
    0x0000003Du, 0x000300F7u, 0x000003C8u, 0x00000000u, 0x000400FAu, 0x000003C3u,
    0x000003C4u, 0x000003C8u, 0x000200F8u, 0x000003C4u, 0x000500C7u, 0x00000006u,
    0x000003C6u, 0x000003A9u, 0x00000143u, 0x000500ABu, 0x00000023u, 0x000003C7u,
    0x000003C6u, 0x00000022u, 0x000200F9u, 0x000003C8u, 0x000200F8u, 0x000003C8u,
    0x000700F5u, 0x00000023u, 0x000003C9u, 0x000003C3u, 0x00000235u, 0x000003C7u,
    0x000003C4u, 0x000600A9u, 0x00000006u, 0x000003CBu, 0x000003C9u, 0x00000147u,
    0x000003C1u, 0x000500C5u, 0x00000006u, 0x000003CEu, 0x000003ACu, 0x000003CBu,
    0x00050051u, 0x00000008u, 0x00000247u, 0x0000023Eu, 0x00000001u, 0x0004007Cu,
    0x00000006u, 0x000003D9u, 0x00000247u, 0x000500C2u, 0x00000006u, 0x000003DBu,
    0x000003D9u, 0x00000118u, 0x000500C7u, 0x00000006u, 0x000003DCu, 0x000003DBu,
    0x0000011Au, 0x000500C7u, 0x00000006u, 0x000003DEu, 0x000003D9u, 0x0000011Eu,
    0x000500C2u, 0x00000006u, 0x000003E0u, 0x000003DEu, 0x00000122u, 0x000500C2u,
    0x00000006u, 0x000003E2u, 0x000003DEu, 0x00000126u, 0x00050082u, 0x00000006u,
    0x000003E3u, 0x000003E2u, 0x00000128u, 0x0004007Cu, 0x00000008u, 0x000003E5u,
    0x000003DEu, 0x0007000Cu, 0x00000008u, 0x000003E6u, 0x00000001u, 0x00000025u,
    0x000003E5u, 0x0000005Au, 0x00050085u, 0x00000008u, 0x000003E7u, 0x000003E6u,
    0x0000012Eu, 0x0004006Du, 0x00000006u, 0x000003E8u, 0x000003E7u, 0x000500B2u,
    0x00000023u, 0x000003EAu, 0x000003E0u, 0x00000133u, 0x000600A9u, 0x00000006u,
    0x000003EDu, 0x000003EAu, 0x000003E8u, 0x000003E3u, 0x000500AEu, 0x00000023u,
    0x000003EFu, 0x000003E0u, 0x00000139u, 0x000600A9u, 0x00000006u, 0x000003F1u,
    0x000003EFu, 0x0000013Bu, 0x000003EDu, 0x000500AAu, 0x00000023u, 0x000003F3u,
    0x000003E0u, 0x0000003Du, 0x000300F7u, 0x000003F8u, 0x00000000u, 0x000400FAu,
    0x000003F3u, 0x000003F4u, 0x000003F8u, 0x000200F8u, 0x000003F4u, 0x000500C7u,
    0x00000006u, 0x000003F6u, 0x000003D9u, 0x00000143u, 0x000500ABu, 0x00000023u,
    0x000003F7u, 0x000003F6u, 0x00000022u, 0x000200F9u, 0x000003F8u, 0x000200F8u,
    0x000003F8u, 0x000700F5u, 0x00000023u, 0x000003F9u, 0x000003F3u, 0x000003C8u,
    0x000003F7u, 0x000003F4u, 0x000600A9u, 0x00000006u, 0x000003FBu, 0x000003F9u,
    0x00000147u, 0x000003F1u, 0x000500C5u, 0x00000006u, 0x000003FEu, 0x000003DCu,
    0x000003FBu, 0x000500C4u, 0x00000006u, 0x00000249u, 0x000003FEu, 0x00000118u,
    0x000500C5u, 0x00000006u, 0x0000024Au, 0x000003CEu, 0x00000249u, 0x00060041u,
    0x0000010Eu, 0x0000024Bu, 0x00000218u, 0x00000034u, 0x00000240u, 0x0003003Eu,
    0x0000024Bu, 0x0000024Au, 0x00050080u, 0x00000006u, 0x0000024Eu, 0x00000240u,
    0x0000003Bu, 0x00050051u, 0x00000008u, 0x00000251u, 0x0000023Eu, 0x00000002u,
    0x0004007Cu, 0x00000006u, 0x00000409u, 0x00000251u, 0x000500C2u, 0x00000006u,
    0x0000040Bu, 0x00000409u, 0x00000118u, 0x000500C7u, 0x00000006u, 0x0000040Cu,
    0x0000040Bu, 0x0000011Au, 0x000500C7u, 0x00000006u, 0x0000040Eu, 0x00000409u,
    0x0000011Eu, 0x000500C2u, 0x00000006u, 0x00000410u, 0x0000040Eu, 0x00000122u,
    0x000500C2u, 0x00000006u, 0x00000412u, 0x0000040Eu, 0x00000126u, 0x00050082u,
    0x00000006u, 0x00000413u, 0x00000412u, 0x00000128u, 0x0004007Cu, 0x00000008u,
    0x00000415u, 0x0000040Eu, 0x0007000Cu, 0x00000008u, 0x00000416u, 0x00000001u,
    0x00000025u, 0x00000415u, 0x0000005Au, 0x00050085u, 0x00000008u, 0x00000417u,
    0x00000416u, 0x0000012Eu, 0x0004006Du, 0x00000006u, 0x00000418u, 0x00000417u,
    0x000500B2u, 0x00000023u, 0x0000041Au, 0x00000410u, 0x00000133u, 0x000600A9u,
    0x00000006u, 0x0000041Du, 0x0000041Au, 0x00000418u, 0x00000413u, 0x000500AEu,
    0x00000023u, 0x0000041Fu, 0x00000410u, 0x00000139u, 0x000600A9u, 0x00000006u,
    0x00000421u, 0x0000041Fu, 0x0000013Bu, 0x0000041Du, 0x000500AAu, 0x00000023u,
    0x00000423u, 0x00000410u, 0x0000003Du, 0x000300F7u, 0x00000428u, 0x00000000u,
    0x000400FAu, 0x00000423u, 0x00000424u, 0x00000428u, 0x000200F8u, 0x00000424u,
    0x000500C7u, 0x00000006u, 0x00000426u, 0x00000409u, 0x00000143u, 0x000500ABu,
    0x00000023u, 0x00000427u, 0x00000426u, 0x00000022u, 0x000200F9u, 0x00000428u,
    0x000200F8u, 0x00000428u, 0x000700F5u, 0x00000023u, 0x00000429u, 0x00000423u,
    0x000003F8u, 0x00000427u, 0x00000424u, 0x000600A9u, 0x00000006u, 0x0000042Bu,
    0x00000429u, 0x00000147u, 0x00000421u, 0x000500C5u, 0x00000006u, 0x0000042Eu,
    0x0000040Cu, 0x0000042Bu, 0x000500C5u, 0x00000006u, 0x00000254u, 0x0000042Eu,
    0x00000253u, 0x00060041u, 0x0000010Eu, 0x00000255u, 0x00000218u, 0x00000034u,
    0x0000024Eu, 0x0003003Eu, 0x00000255u, 0x00000254u, 0x000200F9u, 0x00000214u,
    0x000200F8u, 0x00000214u, 0x000200F9u, 0x00000257u, 0x000200F8u, 0x00000257u,
    0x000100FDu, 0x00010038u,
};
const size_t VKDrawingPanel::kHdrEncodeSpvSize = sizeof(kHdrEncodeSpv);
         
// ─── Constructor ──────────────────────────────────────────────────────────────
#if !defined(NO_VULKAN) && defined(VBAM_VULKAN_DYNAMIC_LOADER)
// ── Run-time Vulkan loader (volk-style) ──────────────────────────────────────
// On Windows, Linux and Android we do not link the Vulkan library; vulkan.h is
// included with VK_NO_PROTOTYPES (drawing.h) and the functions we use are
// resolved at run time from the system loader via wxDynamicLibrary +
// vkGetInstanceProcAddr. This keeps the loader out of the import table (never a
// load-time dependency, never bundled / app-local-copied) and lets the app run
// on machines without Vulkan, with the renderer simply reported unavailable.

// Bootstrap entry point, fetched from the loader library by symbol.
static PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;

// Global-level functions, resolvable before any instance exists.
#define VBAM_VK_GLOBAL_FUNCS(F) \
    F(vkCreateInstance) \
    F(vkEnumerateInstanceExtensionProperties)

// Instance- and device-level functions, resolved once an instance exists
// (vkGetInstanceProcAddr returns working dispatch for device-level entries too).
#define VBAM_VK_INSTANCE_FUNCS(F) \
    F(vkAcquireNextImageKHR) \
    F(vkAllocateCommandBuffers) \
    F(vkAllocateDescriptorSets) \
    F(vkAllocateMemory) \
    F(vkBeginCommandBuffer) \
    F(vkBindBufferMemory) \
    F(vkBindImageMemory) \
    F(vkCmdBeginRenderPass) \
    F(vkCmdBindDescriptorSets) \
    F(vkCmdBindPipeline) \
    F(vkCmdClearColorImage) \
    F(vkCmdCopyBufferToImage) \
    F(vkCmdDispatch) \
    F(vkCmdDraw) \
    F(vkCmdEndRenderPass) \
    F(vkCmdPipelineBarrier) \
    F(vkCmdPushConstants) \
    F(vkCmdSetScissor) \
    F(vkCmdSetViewport) \
    F(vkCreateBuffer) \
    F(vkCreateCommandPool) \
    F(vkCreateComputePipelines) \
    F(vkCreateDescriptorPool) \
    F(vkCreateDescriptorSetLayout) \
    F(vkCreateDevice) \
    F(vkCreateFence) \
    F(vkCreateFramebuffer) \
    F(vkCreateGraphicsPipelines) \
    F(vkCreateImage) \
    F(vkCreateImageView) \
    F(vkCreatePipelineLayout) \
    F(vkCreateRenderPass) \
    F(vkCreateSampler) \
    F(vkCreateSemaphore) \
    F(vkCreateShaderModule) \
    F(vkCreateSwapchainKHR) \
    F(vkDestroyBuffer) \
    F(vkDestroyCommandPool) \
    F(vkDestroyDescriptorPool) \
    F(vkDestroyDescriptorSetLayout) \
    F(vkDestroyDevice) \
    F(vkDestroyFence) \
    F(vkDestroyFramebuffer) \
    F(vkDestroyImage) \
    F(vkDestroyImageView) \
    F(vkDestroyInstance) \
    F(vkDestroyPipeline) \
    F(vkDestroyPipelineLayout) \
    F(vkDestroyRenderPass) \
    F(vkDestroySampler) \
    F(vkDestroySemaphore) \
    F(vkDestroyShaderModule) \
    F(vkDestroySurfaceKHR) \
    F(vkDestroySwapchainKHR) \
    F(vkDeviceWaitIdle) \
    F(vkEndCommandBuffer) \
    F(vkEnumerateDeviceExtensionProperties) \
    F(vkEnumeratePhysicalDevices) \
    F(vkFreeMemory) \
    F(vkGetBufferMemoryRequirements) \
    F(vkGetDeviceProcAddr) \
    F(vkGetDeviceQueue) \
    F(vkGetImageMemoryRequirements) \
    F(vkGetPhysicalDeviceFeatures2) \
    F(vkGetPhysicalDeviceMemoryProperties) \
    F(vkGetPhysicalDeviceProperties) \
    F(vkGetPhysicalDeviceQueueFamilyProperties) \
    F(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) \
    F(vkGetPhysicalDeviceSurfaceFormatsKHR) \
    F(vkGetPhysicalDeviceSurfacePresentModesKHR) \
    F(vkGetPhysicalDeviceSurfaceSupportKHR) \
    F(vkGetSwapchainImagesKHR) \
    F(vkMapMemory) \
    F(vkQueuePresentKHR) \
    F(vkQueueSubmit) \
    F(vkQueueWaitIdle) \
    F(vkResetCommandBuffer) \
    F(vkResetFences) \
    F(vkUnmapMemory) \
    F(vkUpdateDescriptorSets) \
    F(vkWaitForFences)

// Platform surface-creation functions (instance-level).
#if defined(__WXMSW__)
#define VBAM_VK_SURFACE_FUNCS(F) F(vkCreateWin32SurfaceKHR)
#elif defined(__WXGTK__)
#define VBAM_VK_SURFACE_FUNCS(F) \
    F(vkCreateWaylandSurfaceKHR) \
    F(vkCreateXlibSurfaceKHR)
#elif defined(__WXQT__) && defined(__ANDROID__)
#define VBAM_VK_SURFACE_FUNCS(F) F(vkCreateAndroidSurfaceKHR)
#else
#define VBAM_VK_SURFACE_FUNCS(F)
#endif

#define VBAM_VK_DECLARE(name) static PFN_##name name = nullptr;
VBAM_VK_GLOBAL_FUNCS(VBAM_VK_DECLARE)
VBAM_VK_INSTANCE_FUNCS(VBAM_VK_DECLARE)
VBAM_VK_SURFACE_FUNCS(VBAM_VK_DECLARE)
#undef VBAM_VK_DECLARE

// Load the loader library and the global-level functions. Cached; returns false
// (Vulkan unavailable) if the loader or any required global symbol is missing.
static bool VbamVulkanBootstrap() {
    static int state = 0;  // 0 = untried, 1 = ok, -1 = failed
    if (state != 0) return state == 1;

    static wxDynamicLibrary vklib;
    static const wxChar* const kNames[] = {
#if defined(__WXMSW__)
        wxT("vulkan-1.dll"),
#else
        wxT("libvulkan.so.1"), wxT("libvulkan.so"),
#endif
    };
    for (const wxChar* n : kNames) {
        if (vklib.Load(n, wxDL_VERBATIM | wxDL_QUIET))
            break;
    }
    if (!vklib.IsLoaded()) { state = -1; return false; }

    vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        vklib.GetSymbol(wxT("vkGetInstanceProcAddr")));
    if (!vkGetInstanceProcAddr) { state = -1; return false; }

#define VBAM_VK_LOAD_GLOBAL(name) \
    name = reinterpret_cast<PFN_##name>(vkGetInstanceProcAddr(nullptr, #name)); \
    if (!name) { state = -1; return false; }
    VBAM_VK_GLOBAL_FUNCS(VBAM_VK_LOAD_GLOBAL)
#undef VBAM_VK_LOAD_GLOBAL

    state = 1;
    return true;
}

// Resolve the instance-/device-level functions once an instance exists. Must be
// called immediately after each successful vkCreateInstance.
static void VbamVulkanLoadInstanceFns(VkInstance instance) {
#define VBAM_VK_LOAD_INSTANCE(name) \
    name = reinterpret_cast<PFN_##name>(vkGetInstanceProcAddr(instance, #name));
    VBAM_VK_INSTANCE_FUNCS(VBAM_VK_LOAD_INSTANCE)
    VBAM_VK_SURFACE_FUNCS(VBAM_VK_LOAD_INSTANCE)
#undef VBAM_VK_LOAD_INSTANCE
}
#endif  // dynamic Vulkan (Windows / Linux)

VKDrawingPanel::VKDrawingPanel(wxWindow* parent, int _width, int _height)
    : DrawingPanel(parent, _width, _height)
{
    memset(delta, 0xff, sizeof(delta));
 
    if (OPTION(kDispFilter) == config::Filter::kNone &&
        OPTION(kDispIFB)    == config::Interframe::kNone) {
        systemColorDepth = (OPTION(kBitDepth) + 1) << 3;
    }
 
    vsync_ = OPTION(kPrefVsync);
 
    if (!CreateInstance())    { return; }

#ifdef __WXMSW__
    if (!CreateSurfaceWIN32()){ return; }
#elif defined(__WXQT__) && defined(__ANDROID__)
    if (!CreateSurfaceAndroid()){ return; }
#elif defined(__WXMAC__)
    if (!CreateSurfaceMACOS()){ return; }
#elif defined(__WXGTK__)
    if (!CreateSurfaceUNIX()) { return; }
#else
#error "Must be GTK, Android, macOS or Windows"
#endif

    if (!PickPhysicalDevice())          { return; }
    if (!CreateLogicalDevice())         { return; }
    if (!CreateSwapchain())             { return; }
    if (!CreateImageViews())            { return; }
    if (!CreateRenderPass())            { return; }
    if (!CreateDescriptorSetLayout())   { return; }
    if (!CreateGraphicsPipeline())      { return; }
    if (!CreateFramebuffers())          { return; }
    if (!CreateCommandPool())           { return; }
    if (!CreateCommandBuffers())        { return; }
    if (!CreateSyncObjects())           { return; }
    if (!CreateDescriptorPoolAndSet())  { return; }
    CreateHdrEncoder();                 // without it the CPU encodes HDR

    wxLogDebug(_("Vulkan device created successfully"));

    // The renderer is up: lend its instance and device to the DLSS NR model.
    ShareVulkanWithDlssNr();
}
 
// ─── Destructor ───────────────────────────────────────────────────────────────
VKDrawingPanel::~VKDrawingPanel()
{
    // The model may be running on our device: stop our filter threads and the
    // processor, then take the device back (this closes the model) before
    // anything below is destroyed.
    ReleaseDlssNr();
    // True when the model is still on our device and could not be waited for.
    // Everything below still runs: Vulkan asks for external synchronisation
    // per object, so our own pipelines, pools and swapchain can go while the
    // model builds pipelines of its own. Only the device and the instance stay
    // behind, for DeferredVulkanTeardown::Finish() to destroy.
    const bool device_handed_over = WithdrawVulkanFromDlssNr();

    if (device_ != VK_NULL_HANDLE) {
        std::lock_guard<std::mutex> queue_lock(*queue_mutex_);
        if (device_handed_over) {
            // vkDeviceWaitIdle synchronises every queue on the device, the
            // model's included, and the model is using it. Wait on ours alone;
            // the lock is what keeps that honest where the two share a queue.
            if (graphics_queue_ != VK_NULL_HANDLE) vkQueueWaitIdle(graphics_queue_);
            if (present_queue_ != VK_NULL_HANDLE && present_queue_ != graphics_queue_)
                vkQueueWaitIdle(present_queue_);
        } else {
            vkDeviceWaitIdle(device_);
        }
    }

    DestroyHdrEncoder();
    DestroyTexture();
#if defined(__WXQT__) && defined(__ANDROID__)
    DestroyOverlayTexture();
#endif

    for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i) {
        if (image_available_sem_[i]) vkDestroySemaphore(device_, image_available_sem_[i], nullptr);
        if (render_finished_sem_[i]) vkDestroySemaphore(device_, render_finished_sem_[i], nullptr);
        if (in_flight_fence_[i])     vkDestroyFence    (device_, in_flight_fence_[i],     nullptr);
    }
 
    if (cmd_pool_) vkDestroyCommandPool(device_, cmd_pool_, nullptr);
 
    DestroySwapchain();
 
    if (desc_pool_)       vkDestroyDescriptorPool     (device_, desc_pool_,       nullptr);
    if (pipeline_)        vkDestroyPipeline            (device_, pipeline_,        nullptr);
#if defined(__WXQT__) && defined(__ANDROID__)
    if (osc_pipeline_)    vkDestroyPipeline            (device_, osc_pipeline_,    nullptr);
#endif
    if (pipeline_layout_) vkDestroyPipelineLayout      (device_, pipeline_layout_, nullptr);
    if (desc_set_layout_) vkDestroyDescriptorSetLayout (device_, desc_set_layout_, nullptr);
    if (render_pass_)     vkDestroyRenderPass          (device_, render_pass_,     nullptr);
 
    // The surface goes either way -- it is the window's, not the model's, and
    // it must go before the instance that made it.
    if (surface_)  vkDestroySurfaceKHR  (instance_, surface_, nullptr);
    if (!device_handed_over) {
        if (device_)   vkDestroyDevice   (device_,   nullptr);
        if (instance_) vkDestroyInstance (instance_, nullptr);
    }
    device_ = VK_NULL_HANDLE;
    instance_ = VK_NULL_HANDLE;

#if defined(__WXGTK__) && !defined(NO_WAYLAND)
    // Tear down the Wayland subsurface after the Vulkan surface that used it.
    DestroyWaylandSubsurface();
#endif

#if defined(__WXQT__) && defined(__ANDROID__)
    // Release our ANativeWindow reference and drop the overlay SurfaceView it
    // came from, after the Vulkan surface built on it is gone.
    if (android_window_) {
        extern void VbamDestroyAndroidVideoSurface();
        ANativeWindow_release(android_window_);
        android_window_ = nullptr;
        VbamDestroyAndroidVideoSurface();
    }
#endif
}
 
// ─── CreateInstance ───────────────────────────────────────────────────────────
bool VKDrawingPanel::CreateInstance()
{
#if !defined(NO_VULKAN) && defined(VBAM_VULKAN_DYNAMIC_LOADER)
    // Resolve the Vulkan loader before any vk* call; bail if it is absent.
    if (!VbamVulkanBootstrap())
        return false;
#endif
    VkApplicationInfo app_info{};
    app_info.sType              = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app_info.pApplicationName   = "VBAm";
    app_info.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
    app_info.pEngineName        = "VBAm";
    app_info.engineVersion      = VK_MAKE_VERSION(1, 0, 0);
    // Vulkan 1.3 when the loader has it: the DLSS NR model's graph (libxmx) needs
    // 1.3 to run on this instance. 1.0 otherwise, as before; the model then opens
    // its own instance.
    instance_api_version_ = VK_API_VERSION_1_0;
    {
        auto enumerate_version = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
            vkGetInstanceProcAddr(nullptr, "vkEnumerateInstanceVersion"));
        uint32_t supported = 0;
        if (enumerate_version && enumerate_version(&supported) == VK_SUCCESS &&
            supported >= VK_API_VERSION_1_3) {
            instance_api_version_ = VK_API_VERSION_1_3;
        }
    }
    app_info.apiVersion         = instance_api_version_;
 
    std::vector<const char*> extensions = { VK_KHR_SURFACE_EXTENSION_NAME };
 
#ifdef __WXMSW__
    extensions.push_back(VK_KHR_WIN32_SURFACE_EXTENSION_NAME);
#elif defined(__WXMAC__)
    uint32_t ext_count = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &ext_count, nullptr);
    std::vector<VkExtensionProperties> inst_exts(ext_count);
    vkEnumerateInstanceExtensionProperties(nullptr, &ext_count, inst_exts.data());

    // Modern MoltenVK exposes VK_EXT_metal_surface (via the portability
    // enumeration layer).  The old VK_MVK_macos_surface is deprecated and
    // absent on Apple Silicon / MoltenVK > 1.2.
    extensions.push_back(VK_EXT_METAL_SURFACE_EXTENSION_NAME);

    auto has_ext = [&](const char* name) {
        for (auto& e : inst_exts)
            if (strcmp(e.extensionName, name) == 0) return true;
        return false;
    };

    if (has_ext(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME))
        extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);

    // Required companion for MoltenVK portability
    if (has_ext(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME))
        extensions.push_back(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
#elif defined(__WXQT__) && defined(__ANDROID__)
    // Required by CreateSurfaceAndroid()'s vkCreateAndroidSurfaceKHR.
    extensions.push_back(VK_KHR_ANDROID_SURFACE_EXTENSION_NAME);
#elif defined(__WXGTK__)
    // ── Probe which surface extensions the instance actually supports ─────────
    // Requesting an extension that isn't present causes vkCreateInstance to
    // fail with VK_ERROR_EXTENSION_NOT_PRESENT.  We must not blindly add both
    // Wayland and Xlib — only the ones the loader exposes.
    {
        uint32_t ext_count = 0;
        vkEnumerateInstanceExtensionProperties(nullptr, &ext_count, nullptr);
        std::vector<VkExtensionProperties> inst_exts(ext_count);
        vkEnumerateInstanceExtensionProperties(nullptr, &ext_count, inst_exts.data());
 
        auto has_ext = [&](const char* name) {
            for (auto& e : inst_exts)
                if (strcmp(e.extensionName, name) == 0) return true;
            return false;
        };
 
#ifndef NO_WAYLAND
        bool have_wayland = has_ext(VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME);
#else
        bool have_wayland = false;
#endif

        bool have_xlib    = has_ext(VK_KHR_XLIB_SURFACE_EXTENSION_NAME);
 
        if (!have_wayland && !have_xlib) {
            wxLogError(_("Neither VK_KHR_wayland_surface nor VK_KHR_xlib_surface "
                         "is available — cannot create Vulkan surface on this system"));
            return false;
        }
 
        // Store which backends we can use; CreateSurfaceUNIX() reads these.
        have_wayland_surface_ = have_wayland;
        have_xlib_surface_    = have_xlib;
 
#ifndef NO_WAYLAND
        if (have_wayland) extensions.push_back(VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME);
#endif

        if (have_xlib)    extensions.push_back(VK_KHR_XLIB_SURFACE_EXTENSION_NAME);
    }
#endif
 
    // Enable extra swapchain color spaces (HDR10 PQ, scRGB, ...) when the
    // loader exposes them. Required to enumerate HDR surface formats below.
    {
        uint32_t n = 0;
        vkEnumerateInstanceExtensionProperties(nullptr, &n, nullptr);
        std::vector<VkExtensionProperties> all(n);
        vkEnumerateInstanceExtensionProperties(nullptr, &n, all.data());
        for (auto& e : all) {
            if (strcmp(e.extensionName,
                       VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME) == 0) {
                extensions.push_back(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
                break;
            }
        }
    }

    VkInstanceCreateInfo ci{};
    ci.sType                   = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ci.pApplicationInfo        = &app_info;
    ci.enabledExtensionCount   = static_cast<uint32_t>(extensions.size());
    ci.ppEnabledExtensionNames = extensions.data();
 
#ifdef __WXMAC__
    ci.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
#endif
 
    VkResult res = vkCreateInstance(&ci, nullptr, &instance_);
    if (res != VK_SUCCESS) {
        wxLogError(_("Failed to create Vulkan instance: %d"), (int)res);
        return false;
    }
    wxLogDebug(_("Vulkan instance created"));
#if !defined(NO_VULKAN) && defined(VBAM_VULKAN_DYNAMIC_LOADER)
    // Resolve instance-/device-level entry points now that the instance exists.
    VbamVulkanLoadInstanceFns(instance_);
#endif
    return true;
}
 
#ifdef __WXMSW__
// ─── CreateSurface (Win32) ────────────────────────────────────────────────────
bool VKDrawingPanel::CreateSurfaceWIN32()
{
    VkWin32SurfaceCreateInfoKHR ci{};
    ci.sType     = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
    ci.hwnd      = (HWND)GetHandle();
    ci.hinstance = GetModuleHandle(nullptr);
 
    VkResult res = vkCreateWin32SurfaceKHR(instance_, &ci, nullptr, &surface_);
    if (res != VK_SUCCESS) {
        wxLogError(_("Failed to create Vulkan Win32 surface: %d"), (int)res);
        return false;
    }
    return true;
}
 
#elif defined(__WXMAC__)
extern "C" void* VKBEnsureMetalLayer(void* ns_view_ptr);

// ─── CreateSurface (macOS / MoltenVK) ────────────────────────────────────────
//
// FIX 1: Was incorrectly using wxGetApp().frame->GetPanel() — i.e. a sibling
//         widget — instead of 'this' (the VKDrawingPanel itself).
// FIX 2: Switched from the deprecated VK_MVK_macos_surface path to the modern
//         VK_EXT_metal_surface path, which works on both Intel and Apple Silicon
//         with MoltenVK ≥ 1.2 and requires only the CAMetalLayer pointer.
// FIX 3: Error message previously said "Win32 surface" (copy-paste).
bool VKDrawingPanel::CreateSurfaceMACOS()
{
    // wxWidgets on macOS: GetHandle() returns the NSView*.
    // MoltenVK will create (or reuse) a CAMetalLayer backing it automatically.
    void* ns_view = VKBEnsureMetalLayer(GetHandle());   // 'this' is the VKDrawingPanel
    if (!ns_view) {
        wxLogError(_("Failed to obtain NSView handle for Vulkan surface"));
        return false;
    }
 
    VkMetalSurfaceCreateInfoEXT ci{};
    ci.sType  = VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT;
    // pLayer accepts an NSView* directly; MoltenVK extracts the CAMetalLayer.
    ci.pLayer = ns_view;
 
    VkResult res = vkCreateMetalSurfaceEXT(instance_, &ci, nullptr, &surface_);
    if (res != VK_SUCCESS) {
        wxLogError(_("Failed to create Vulkan Metal surface: %d"), (int)res);
        return false;
    }
    return true;
}
#elif defined(__WXQT__) && defined(__ANDROID__)
// ─── CreateSurface (Android / wxQt) ──────────────────────────────────────────
//
// VK_KHR_android_surface takes an ANativeWindow*, which is not what wxQt hands
// out: GetHandle() returns this panel's QWidget, and the Qt window behind it is
// QWidget::windowHandle() -- a QWindow. Qt's Android QPA renders every widget
// into the activity's single QtSurface and exposes no public ANativeWindow for a
// QWindow, so take the same route Qt's own QAndroidPlatformVulkanWindow does:
// attach a SurfaceView to the activity over this panel's on-screen rect and use
// its Surface's ANativeWindow. VbamVideoSurface (android-compat.cpp) is the same
// overlay helper the SDL renderer already uses.
//
// The rect comes from the panel widget, not from its toplevel QWindow: the
// overlay has to cover exactly the area the panel occupies, or the picture ends
// up centred in the wrong box (a window-sized overlay also runs under the menu
// bar and past the bottom of the screen).
bool VKDrawingPanel::CreateSurfaceAndroid()
{
    QWidget* qwidget = static_cast<QWidget*>(GetHandle());
    if (!qwidget) {
        wxLogError(_("Failed to obtain QWidget handle for Vulkan surface"));
        return false;
    }

    if (!android_window_) {
        extern void* VbamCreateAndroidVideoSurface(void*);
        android_window_ = static_cast<ANativeWindow*>(
            VbamCreateAndroidVideoSurface(qwidget));
    }
    if (!android_window_) {
        wxLogError(_("Failed to obtain ANativeWindow for the panel"));
        return false;
    }

    VkAndroidSurfaceCreateInfoKHR ci{};
    ci.sType  = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR;
    ci.window = android_window_;

    VkResult res = vkCreateAndroidSurfaceKHR(instance_, &ci, nullptr, &surface_);
    if (res != VK_SUCCESS) {
        wxLogError(_("Failed to create Vulkan Android surface: %d"), (int)res);
        return false;
    }
    return true;
}
#elif defined(__WXGTK__)
// ─── CreateSurface (Xlib) ────────────────────────────────────────────────────
// FIX: Error message previously said "Win32 surface" (copy-paste).
bool VKDrawingPanel::CreateSurfaceXLIB(Window win)
{
    VkXlibSurfaceCreateInfoKHR ci{};
    ci.sType  = VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR;
    ci.dpy    = GetX11Display();
    ci.window = win;
 
    VkResult res = vkCreateXlibSurfaceKHR(instance_, &ci, nullptr, &surface_);
    if (res != VK_SUCCESS) {
        wxLogError(_("Failed to create Vulkan Xlib surface: %d"), (int)res);
        return false;
    }
    return true;
}
 
#ifndef NO_WAYLAND
// ─── Wayland subsurface for Vulkan ────────────────────────────────────────────
// GTK owns and renders to the toplevel wl_surface, so Vulkan must present to a
// dedicated child surface. Bind wl_compositor/wl_subcompositor from the display
// registry, then create a desync subsurface parented under GTK's surface.
namespace {
struct VbamWlGlobals {
    struct wl_compositor*    comp    = nullptr;
    struct wl_subcompositor* subcomp = nullptr;
};
void vbam_wl_global(void* data, struct wl_registry* reg, uint32_t name,
                    const char* iface, uint32_t /*version*/) {
    auto* g = static_cast<VbamWlGlobals*>(data);
    if (strcmp(iface, "wl_compositor") == 0)
        g->comp = static_cast<struct wl_compositor*>(
            wl_registry_bind(reg, name, &wl_compositor_interface, 1));
    else if (strcmp(iface, "wl_subcompositor") == 0)
        g->subcomp = static_cast<struct wl_subcompositor*>(
            wl_registry_bind(reg, name, &wl_subcompositor_interface, 1));
}
void vbam_wl_global_remove(void*, struct wl_registry*, uint32_t) {}
const struct wl_registry_listener kVbamWlRegistryListener = {
    vbam_wl_global, vbam_wl_global_remove
};
}  // namespace

void VKDrawingPanel::PositionWaylandSubsurface()
{
    if (!wl_subsurface_)
        return;
    GtkWidget* widget   = static_cast<GtkWidget*>(GetHandle());
    GtkWidget* toplevel = gtk_widget_get_toplevel(widget);
    int x = 0, y = 0;
    gtk_widget_translate_coordinates(widget, toplevel, 0, 0, &x, &y);
    wl_subsurface_set_position(wl_subsurface_, x, y);
}

struct wl_surface* VKDrawingPanel::CreateWaylandSubsurface(struct wl_display* dpy,
                                                           struct wl_surface* parent)
{
    if (!wl_compositor_ || !wl_subcompositor_) {
        VbamWlGlobals g;
        struct wl_registry* reg = wl_display_get_registry(dpy);
        wl_registry_add_listener(reg, &kVbamWlRegistryListener, &g);
        wl_display_roundtrip(dpy);
        wl_registry_destroy(reg);
        wl_compositor_    = g.comp;
        wl_subcompositor_ = g.subcomp;
    }
    if (!wl_compositor_ || !wl_subcompositor_) {
        wxLogError(_("Wayland: wl_compositor/wl_subcompositor unavailable; "
                     "cannot create Vulkan subsurface"));
        return nullptr;
    }

    wl_child_surface_ = wl_compositor_create_surface(wl_compositor_);
    wl_subsurface_    = wl_subcompositor_get_subsurface(
        wl_subcompositor_, wl_child_surface_, parent);
    if (!wl_child_surface_ || !wl_subsurface_) {
        wxLogError(_("Wayland: failed to create Vulkan subsurface"));
        DestroyWaylandSubsurface();
        return nullptr;
    }

    // Desync so Vulkan present commits take effect without a parent commit.
    wl_subsurface_set_desync(wl_subsurface_);
    PositionWaylandSubsurface();

    // Don't intercept input -- let GTK keep handling pointer/keyboard.
    struct wl_region* empty = wl_compositor_create_region(wl_compositor_);
    wl_surface_set_input_region(wl_child_surface_, empty);
    wl_region_destroy(empty);
    wl_surface_commit(wl_child_surface_);

    // The outputs it is shown on are where the window is (GameArea::
    // RecheckWindowDisplays()); it is on GTK's queue, so the events arrive.
    WaylandTrackSurfaceOutputs(wl_child_surface_);

    return wl_child_surface_;
}

void VKDrawingPanel::DestroyWaylandSubsurface()
{
    if (wl_subsurface_)    { wl_subsurface_destroy(wl_subsurface_);    wl_subsurface_ = nullptr; }
    if (wl_child_surface_) {
        WaylandUntrackSurfaceOutputs(wl_child_surface_);
        wl_surface_destroy(wl_child_surface_);
        wl_child_surface_ = nullptr;
    }
    if (wl_subcompositor_) { wl_subcompositor_destroy(wl_subcompositor_); wl_subcompositor_ = nullptr; }
    if (wl_compositor_)    { wl_compositor_destroy(wl_compositor_);    wl_compositor_ = nullptr; }
}

// ─── CreateSurface (Wayland) ──────────────────────────────────────────────────
// FIX: Error message previously said "Win32 surface" (copy-paste).
bool VKDrawingPanel::CreateSurfaceWAYLAND(struct wl_surface* wayland_surface,
                                           struct wl_display* wayland_display)
{
    VkWaylandSurfaceCreateInfoKHR ci{};
    ci.sType   = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR;
    ci.display = wayland_display;
    ci.surface = wayland_surface;
 
    VkResult res = vkCreateWaylandSurfaceKHR(instance_, &ci, nullptr, &surface_);
    if (res != VK_SUCCESS) {
        wxLogError(_("Failed to create Vulkan Wayland surface: %d"), (int)res);
        return false;
    }
    return true;
}
#endif
 
// ─── CreateSurfaceUNIX ────────────────────────────────────────────────────────
// FIX 1: Was calling wxGetApp().frame->GetPanel() (a sibling widget) instead
//         of 'this'.  The GDK window for 'this' is the one we need to present
//         into — using any other widget's window produces a surface/swapchain
//         mismatch at present time.
// FIX 2: Wayland surface creation is now guarded by have_wayland_surface_,
//         which was set during CreateInstance() by probing the instance
//         extensions.  If the loader doesn't expose VK_KHR_wayland_surface we
//         must not call vkCreateWaylandSurfaceKHR even if GDK says we're on
//         Wayland — the function pointer will be null.
// FIX 3: Added gdk_display_flush() so that the native Wayland wl_surface is
//         fully committed before we hand it to Vulkan.
bool VKDrawingPanel::CreateSurfaceUNIX()
{
    // 'this' is a wxWindow subclass; GetHandle() returns the GtkWidget*.
    GtkWidget* widget = static_cast<GtkWidget*>(GetHandle());
    gtk_widget_realize(widget);
 
    GdkWindow*  gdk_win = gtk_widget_get_window(widget);
    GdkDisplay* gdk_dpy = gtk_widget_get_display(widget);
 
    // Flush so the compositor has processed all pending wl_surface commits.
    gdk_display_flush(gdk_dpy);
 
#ifndef NO_WAYLAND
    if (have_wayland_surface_ && GDK_IS_WAYLAND_WINDOW(gdk_win)) {
        struct wl_display* wl_dpy =
            gdk_wayland_display_get_wl_display(gdk_dpy);
        struct wl_surface* parent =
            gdk_wayland_window_get_wl_surface(gdk_win);

        if (!wl_dpy || !parent) {
            wxLogError(_("Failed to obtain Wayland display/surface handles"));
            return false;
        }
        // Present to a dedicated child subsurface, not GTK's own surface.
        struct wl_surface* child = CreateWaylandSubsurface(wl_dpy, parent);
        if (!child)
            return false;
        return CreateSurfaceWAYLAND(child, wl_dpy);
    } else if (have_xlib_surface_) {
#endif
        XID xid = GDK_WINDOW_XID(gdk_win);
        return CreateSurfaceXLIB(xid);
#ifndef NO_WAYLAND
    }
#endif
 
    // have_wayland_surface_ and have_xlib_surface_ were both false — already
    // caught in CreateInstance(), but be defensive.
    wxLogError(_("No supported Vulkan surface extension available"));
    return false;
}
#endif // platform surface creation
 
// ─── PickPhysicalDevice ───────────────────────────────────────────────────────
bool VKDrawingPanel::PickPhysicalDevice()
{
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(instance_, &count, nullptr);
    if (count == 0) {
        wxLogError(_("No Vulkan physical devices found"));
        return false;
    }
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(instance_, &count, devices.data());
 
    const char* req_ext = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
 
    for (auto& pd : devices) {
        uint32_t qcount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qcount, nullptr);
        std::vector<VkQueueFamilyProperties> qprops(qcount);
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qcount, qprops.data());
 
        uint32_t gfx = UINT32_MAX, prs = UINT32_MAX;
        for (uint32_t i = 0; i < qcount; ++i) {
            if (qprops[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)
                gfx = i;
            VkBool32 present_sup = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(pd, i, surface_, &present_sup);
            if (present_sup)
                prs = i;
            if (gfx != UINT32_MAX && prs != UINT32_MAX)
                break;
        }
        if (gfx == UINT32_MAX || prs == UINT32_MAX)
            continue;
 
        uint32_t ext_count = 0;
        vkEnumerateDeviceExtensionProperties(pd, nullptr, &ext_count, nullptr);
        std::vector<VkExtensionProperties> exts(ext_count);
        vkEnumerateDeviceExtensionProperties(pd, nullptr, &ext_count, exts.data());
        bool has_swapchain = false;
        bool has_hdr_metadata = false;
        for (auto& e : exts) {
            if (strcmp(e.extensionName, req_ext) == 0) has_swapchain = true;
            else if (strcmp(e.extensionName,
                            VK_EXT_HDR_METADATA_EXTENSION_NAME) == 0)
                has_hdr_metadata = true;
        }
        if (!has_swapchain)
            continue;
 
        uint32_t fmt_count = 0, mode_count = 0;
        vkGetPhysicalDeviceSurfaceFormatsKHR(pd, surface_, &fmt_count, nullptr);
        vkGetPhysicalDeviceSurfacePresentModesKHR(pd, surface_, &mode_count, nullptr);
        if (fmt_count == 0 || mode_count == 0)
            continue;
 
        physical_device_ = pd;
        graphics_family_ = gfx;
        present_family_  = prs;
        // VK_EXT_hdr_metadata lets us hand the compositor the content's
        // luminance envelope (vkSetHdrMetadataEXT) so it tone-maps our peak to
        // the display peak instead of assuming PQ's 10000-nit default range.
        hdr_metadata_ext_ = has_hdr_metadata;

        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(pd, &props);
        wxLogDebug(_("Selected Vulkan device: %s"), props.deviceName);
        return true;
    }
 
    wxLogError(_("No suitable Vulkan physical device found"));
    return false;
}
 
// ─── CreateLogicalDevice ──────────────────────────────────────────────────────
bool VKDrawingPanel::CreateLogicalDevice()
{
    static const float priorities[2] = { 1.0f, 1.0f };
    std::vector<VkDeviceQueueCreateInfo> queue_cis;
 
    auto add_queue = [&](uint32_t family) {
        VkDeviceQueueCreateInfo ci{};
        ci.sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        ci.queueFamilyIndex = family;
        ci.queueCount       = 1;
        ci.pQueuePriorities = priorities;
        queue_cis.push_back(ci);
    };
 
    add_queue(graphics_family_);
    if (present_family_ != graphics_family_)
        add_queue(present_family_);
 
    std::vector<const char*> dev_exts = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };

    // Enable HDR luminance metadata when the device supports it (detected in
    // PickPhysicalDevice). CreateSwapchain uses it to declare our content
    // luminance envelope on an HDR10 swapchain.
    if (hdr_metadata_ext_)
        dev_exts.push_back(VK_EXT_HDR_METADATA_EXTENSION_NAME);

#ifdef __WXMAC__
    // Required by MoltenVK when the portability enumeration layer is active.
    dev_exts.push_back("VK_KHR_portability_subset");
#endif

    // ── What the DLSS NR model (libxmx) needs to run on this device ───────────
    // Vulkan 1.3 and these features (see nr_frame_adopt_vulkan). Enabled only
    // when the device has them all, and only those; otherwise the model opens
    // its own instance and nothing here changes.
    dlssnr_share_ok_ = false;
    dlssnr_coopmat_  = false;
    dlssnr_explicit_layout_ = false;
    dlssnr_subgroup_size_ = false;
    dlssnr_full_subgroups_ = false;
    compute_family_  = UINT32_MAX;
    compute_queue_index_ = 0;
    compute_is_graphics_queue_ = false;
    VkPhysicalDeviceVulkan12Features enable12{};
    VkPhysicalDeviceVulkan11Features enable11{};
    VkPhysicalDeviceFeatures2        enable2{};
    // Subgroup size control, so the model can pin its kernels to 32 lanes.
    VkPhysicalDeviceVulkan13Features enable13{};
#ifdef VK_KHR_cooperative_matrix
    VkPhysicalDeviceCooperativeMatrixFeaturesKHR enable_cm{};
#endif
#ifdef VK_KHR_workgroup_memory_explicit_layout
    // The model's staged GEMM aliases its operand tiles and output stage in one
    // shared-memory block, which needs this extension; without it libxmx runs
    // those shapes on its smaller kernels.
    VkPhysicalDeviceWorkgroupMemoryExplicitLayoutFeaturesKHR enable_wm{};
#endif
    // With the run-time loader vkGetPhysicalDeviceFeatures2 is a pointer that
    // stays null if the loader lacks it; linked, it is a function and always
    // there.
#if defined(VBAM_VULKAN_DYNAMIC_LOADER)
    const bool have_features2 = vkGetPhysicalDeviceFeatures2 != nullptr;
#else
    const bool have_features2 = true;
#endif
    if (instance_api_version_ >= VK_API_VERSION_1_3 && have_features2) {
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(physical_device_, &props);
        if (props.apiVersion >= VK_API_VERSION_1_3) {
            uint32_t ext_count = 0;
            vkEnumerateDeviceExtensionProperties(physical_device_, nullptr, &ext_count, nullptr);
            std::vector<VkExtensionProperties> exts(ext_count);
            vkEnumerateDeviceExtensionProperties(physical_device_, nullptr, &ext_count, exts.data());
            bool has_coopmat = false;
#ifdef VK_KHR_cooperative_matrix
            for (auto& e : exts)
                if (strcmp(e.extensionName, VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME) == 0)
                    has_coopmat = true;
#endif
            bool has_wm = false;
#ifdef VK_KHR_workgroup_memory_explicit_layout
            for (auto& e : exts)
                if (strcmp(e.extensionName, VK_KHR_WORKGROUP_MEMORY_EXPLICIT_LAYOUT_EXTENSION_NAME) == 0)
                    has_wm = true;
#endif
            VkPhysicalDeviceVulkan12Features have12{};
            have12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
            VkPhysicalDeviceVulkan11Features have11{};
            have11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
            have11.pNext = &have12;
#ifdef VK_KHR_cooperative_matrix
            VkPhysicalDeviceCooperativeMatrixFeaturesKHR have_cm{};
            have_cm.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR;
            if (has_coopmat)
                have12.pNext = &have_cm;
#ifdef VK_KHR_workgroup_memory_explicit_layout
            VkPhysicalDeviceWorkgroupMemoryExplicitLayoutFeaturesKHR have_wm{};
            have_wm.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_WORKGROUP_MEMORY_EXPLICIT_LAYOUT_FEATURES_KHR;
            if (has_coopmat && has_wm)
                have_cm.pNext = &have_wm;
#endif
#endif
            VkPhysicalDeviceVulkan13Features have13{};
            have13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
            have13.pNext = &have11;
            VkPhysicalDeviceFeatures2 have2{};
            have2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
            have2.pNext = &have13;
            vkGetPhysicalDeviceFeatures2(physical_device_, &have2);
            if (have11.storageBuffer16BitAccess && have12.vulkanMemoryModel &&
                have12.vulkanMemoryModelDeviceScope && have12.shaderFloat16 &&
                have12.bufferDeviceAddress && have12.scalarBlockLayout) {
                enable12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
                enable12.vulkanMemoryModel            = VK_TRUE;
                enable12.vulkanMemoryModelDeviceScope = VK_TRUE;
                enable12.shaderFloat16                = VK_TRUE;
                enable12.bufferDeviceAddress          = VK_TRUE;
                enable12.scalarBlockLayout            = VK_TRUE;
                enable11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
                enable11.storageBuffer16BitAccess = VK_TRUE;
                enable11.pNext = &enable12;
#ifdef VK_KHR_cooperative_matrix
                if (has_coopmat && have_cm.cooperativeMatrix) {
                    enable_cm.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR;
                    enable_cm.cooperativeMatrix = VK_TRUE;
                    enable12.pNext = &enable_cm;
                    dev_exts.push_back(VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME);
                    dlssnr_coopmat_ = true;
#ifdef VK_KHR_workgroup_memory_explicit_layout
                    if (has_wm && have_wm.workgroupMemoryExplicitLayout &&
                        have_wm.workgroupMemoryExplicitLayoutScalarBlockLayout &&
                        have_wm.workgroupMemoryExplicitLayout16BitAccess) {
                        enable_wm.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_WORKGROUP_MEMORY_EXPLICIT_LAYOUT_FEATURES_KHR;
                        enable_wm.workgroupMemoryExplicitLayout = VK_TRUE;
                        enable_wm.workgroupMemoryExplicitLayoutScalarBlockLayout = VK_TRUE;
                        enable_wm.workgroupMemoryExplicitLayout16BitAccess = VK_TRUE;
                        enable_cm.pNext = &enable_wm;
                        dev_exts.push_back(VK_KHR_WORKGROUP_MEMORY_EXPLICIT_LAYOUT_EXTENSION_NAME);
                        dlssnr_explicit_layout_ = true;
                    }
#endif
                }
#endif
                enable2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
                // The model's kernels are written for 32-lane subgroups and pin that
                // width where it can vary: RADV computes in 64 lanes by default, and
                // unpinned every frame came out inf and NaN. Without these the model
                // refuses a device whose width varies and makes its own.
                if (have13.subgroupSizeControl) {
                    enable13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
                    enable13.subgroupSizeControl = VK_TRUE;
                    enable13.computeFullSubgroups = have13.computeFullSubgroups;
                    enable13.pNext = &enable11;
                    enable2.pNext = &enable13;
                    dlssnr_subgroup_size_ = true;
                    dlssnr_full_subgroups_ = have13.computeFullSubgroups == VK_TRUE;
                } else {
                    enable2.pNext = &enable11;
                }
                dlssnr_share_ok_ = true;
            }
        }
    }

    // A compute queue for the model: another compute-capable family when the
    // device has one (the GPU can then schedule its passes beside our frames),
    // else a second queue of our family, else our own graphics queue, which is
    // what queue_mutex_ is for.
    if (dlssnr_share_ok_) {
        uint32_t qcount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(physical_device_, &qcount, nullptr);
        std::vector<VkQueueFamilyProperties> qprops(qcount);
        vkGetPhysicalDeviceQueueFamilyProperties(physical_device_, &qcount, qprops.data());
        for (uint32_t i = 0; i < qcount; ++i) {
            if ((qprops[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && i != graphics_family_ &&
                i != present_family_) {
                compute_family_ = i;
                add_queue(i);
                break;
            }
        }
        if (compute_family_ == UINT32_MAX) {
            compute_family_ = graphics_family_;  // graphics families always have compute
            if (qprops[graphics_family_].queueCount >= 2) {
                queue_cis[0].queueCount = 2;
                compute_queue_index_ = 1;
            } else {
                compute_is_graphics_queue_ = true;
            }
        }
    }
 
    VkDeviceCreateInfo ci{};
    ci.sType                   = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    if (dlssnr_share_ok_)
        ci.pNext               = &enable2;
    ci.queueCreateInfoCount    = (uint32_t)queue_cis.size();
    ci.pQueueCreateInfos       = queue_cis.data();
    ci.enabledExtensionCount   = (uint32_t)dev_exts.size();
    ci.ppEnabledExtensionNames = dev_exts.data();
 
    VkResult res = vkCreateDevice(physical_device_, &ci, nullptr, &device_);
    if (res != VK_SUCCESS) {
        wxLogError(_("Failed to create Vulkan logical device: %d"), (int)res);
        return false;
    }
 
    vkGetDeviceQueue(device_, graphics_family_, 0, &graphics_queue_);
    vkGetDeviceQueue(device_, present_family_,  0, &present_queue_);
    if (dlssnr_share_ok_) {
        if (compute_is_graphics_queue_)
            compute_queue_ = graphics_queue_;
        else
            vkGetDeviceQueue(device_, compute_family_, compute_queue_index_, &compute_queue_);
        wxLogDebug(wxT("Vulkan: compute queue for DLSS NR: family %u index %u%s"),
                   compute_family_, compute_queue_index_,
                   compute_is_graphics_queue_ ? wxT(" (shared with graphics)") : wxT(""));
    }
    return true;
}

// ─── DLSS NR sharing ─────────────────────────────────────────────────────────
void VKDrawingPanel::LockQueueThunk(void* self)
{
    static_cast<std::mutex*>(self)->lock();
}

void VKDrawingPanel::UnlockQueueThunk(void* self)
{
    static_cast<std::mutex*>(self)->unlock();
}

void VKDrawingPanel::ShareVulkanWithDlssNr()
{
#ifdef VBAM_ENABLE_DLSS_NR
    if (!dlssnr_share_ok_ || device_ == VK_NULL_HANDLE || compute_queue_ == VK_NULL_HANDLE)
        return;
    dlssnr::VulkanShare share;
    share.instance               = instance_;
    share.physical_device        = physical_device_;
    share.device                 = device_;
    share.queue                  = compute_queue_;
    share.queue_family           = compute_family_;
    share.cooperative_matrix     = dlssnr_coopmat_;
    share.workgroup_memory_explicit_layout = dlssnr_explicit_layout_;
    share.subgroup_size_control = dlssnr_subgroup_size_;
    share.compute_full_subgroups = dlssnr_full_subgroups_;
    // The linked symbol on macOS, the loader's pointer elsewhere; `+` yields a
    // plain function pointer in both cases.
    share.get_instance_proc_addr = reinterpret_cast<void*>(+vkGetInstanceProcAddr);
    share.lock                   = &VKDrawingPanel::LockQueueThunk;
    share.unlock                 = &VKDrawingPanel::UnlockQueueThunk;
    share.lock_context           = queue_mutex_.get();
    share.owner                  = this;
    dlssnr::ShareVulkan(share);
    dlssnr_shared_ = true;
    wxLogDebug(wxT("Vulkan instance and device lent to the DLSS NR model"));
#endif
}

namespace {

#ifdef VBAM_ENABLE_DLSS_NR
// What is left of a lent device once the panel that lent it has gone: the two
// handles nobody else can destroy, and a reference to the lock the model is
// still taking. dlssnr calls Finish() from a thread of its own once the model
// has stopped and been closed.
struct DeferredVulkanTeardown {
    VkDevice device = VK_NULL_HANDLE;
    VkInstance instance = VK_NULL_HANDLE;
    std::shared_ptr<std::mutex> queue_mutex;

    static void Finish(void* context) {
        std::unique_ptr<DeferredVulkanTeardown> self(
            static_cast<DeferredVulkanTeardown*>(context));
        if (self->device)   vkDestroyDevice  (self->device,   nullptr);
        if (self->instance) vkDestroyInstance(self->instance, nullptr);
        // `queue_mutex` goes with it: the model has stopped taking it.
    }
};
#endif

}  // namespace

bool VKDrawingPanel::WithdrawVulkanFromDlssNr()
{
#ifdef VBAM_ENABLE_DLSS_NR
    if (!dlssnr_shared_)
        return false;
    // Hand the device over rather than stand still for a cold model open: on
    // this hardware two of the attention pipelines take about a minute each to
    // compile, nothing can interrupt the one the driver is inside, and the
    // window being closed would stay on screen for all of it.
    auto pending = std::make_unique<DeferredVulkanTeardown>();
    pending->device = device_;
    pending->instance = instance_;
    pending->queue_mutex = queue_mutex_;
    const bool deferred = dlssnr::WithdrawVulkanShareDeferred(
        this, &DeferredVulkanTeardown::Finish, pending.get());
    dlssnr_shared_ = false;
    if (deferred) {
        pending.release();   // Finish() owns it now
        wxLogDebug(wxT("DLSS NR still on the device; its teardown follows the model"));
    }
    return deferred;
#else
    return false;
#endif
}
 
// ─── CreateSwapchain ──────────────────────────────────────────────────────────
bool VKDrawingPanel::CreateSwapchain()
{
    VkSurfaceCapabilitiesKHR caps;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_device_, surface_, &caps);
 
    uint32_t fmt_count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical_device_, surface_, &fmt_count, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(fmt_count);
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical_device_, surface_, &fmt_count, formats.data());
 
    VkSurfaceFormatKHR chosen_fmt = formats[0];
    swapchain_is_hdr_ = false;
    swapchain_hdr_scrgb_ = false;

#ifdef __WXMAC__
    // On macOS, the float EDR layer the Metal renderer draws into: MoltenVK
    // makes this pair a CAMetalLayer in extended-linear Display P3. EDR is a
    // relative model -- 1.0 is the system's SDR white -- and the scRGB encoder
    // puts the reference white there, so the picture matches Metal's. Through
    // PQ, macOS places absolute nits against a reference of its own, and white
    // came out brighter than Metal's.
    if (hdr::HdrForWindow() && OPTION(kDispHDR)) {
        for (auto& f : formats) {
            if (f.format     == VK_FORMAT_R16G16B16A16_SFLOAT &&
                f.colorSpace == VK_COLOR_SPACE_DISPLAY_P3_LINEAR_EXT) {
                chosen_fmt = f;
                swapchain_is_hdr_ = true;
                swapchain_hdr_scrgb_ = true;
                break;
            }
        }
    }
#endif

    // Prefer a 10-bit BT.2020 PQ (HDR10) swapchain when HDR is requested and the
    // surface advertises it; the encoder produces matching A2B10G10R10 PQ data.
    if (!swapchain_is_hdr_ && hdr::HdrForWindow() && OPTION(kDispHDR)) {
        for (auto& f : formats) {
            if (f.format     == VK_FORMAT_A2B10G10R10_UNORM_PACK32 &&
                f.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT) {
                chosen_fmt = f;
                swapchain_is_hdr_ = true;
                break;
            }
        }
    }

    // 10-bit SDR "deep color" (X11): when the option is on and the surface
    // advertises a 10-bit UNORM format in the ordinary sRGB color space, present
    // into it so the compositor receives a 10-bit image (less banding). On a
    // depth-30 X screen the surface typically offers ONLY a 10-bit format, so
    // this is the natural pick anyway; selecting it explicitly lets us report
    // DeepColorActive() and keep the choice deliberate.
    vk_deep_color_ = false;
    if (!swapchain_is_hdr_ && OPTION(kDispDeepColor) && hdr::DeepColor10Available()) {
        for (auto& f : formats) {
            if ((f.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 ||
                 f.format == VK_FORMAT_A2R10G10B10_UNORM_PACK32) &&
                f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
                chosen_fmt = f;
                vk_deep_color_ = true;
                break;
            }
        }
    }

    if (!swapchain_is_hdr_ && !vk_deep_color_) {
        for (auto& f : formats) {
            if (f.format     == VK_FORMAT_B8G8R8A8_UNORM &&
                f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
                chosen_fmt = f;
                break;
            }
        }
    }

    uint32_t mode_count = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(physical_device_, surface_, &mode_count, nullptr);
    std::vector<VkPresentModeKHR> modes(mode_count);
    vkGetPhysicalDeviceSurfacePresentModesKHR(physical_device_, surface_, &mode_count, modes.data());
 
    VkPresentModeKHR chosen_mode = VK_PRESENT_MODE_FIFO_KHR;
    if (!vsync_) {
        for (auto& m : modes)
            if (m == VK_PRESENT_MODE_IMMEDIATE_KHR) { chosen_mode = m; break; }
        if (chosen_mode == VK_PRESENT_MODE_FIFO_KHR)
            for (auto& m : modes)
                if (m == VK_PRESENT_MODE_MAILBOX_KHR) { chosen_mode = m; break; }
    }
 
    VkExtent2D extent;
    if (caps.currentExtent.width != UINT32_MAX) {
        extent = caps.currentExtent;
    } else {
        wxSize sz = GetClientSize();
        extent.width  = std::max(caps.minImageExtent.width,
                                 std::min((uint32_t)sz.GetWidth(), caps.maxImageExtent.width));
        extent.height = std::max(caps.minImageExtent.height,
                                 std::min((uint32_t)sz.GetHeight(), caps.maxImageExtent.height));
    }
 
    uint32_t img_count = caps.minImageCount + 1;
    if (caps.maxImageCount > 0 && img_count > caps.maxImageCount)
        img_count = caps.maxImageCount;
 
    VkSwapchainCreateInfoKHR ci{};
    ci.sType            = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    ci.surface          = surface_;
    ci.minImageCount    = img_count;
    ci.imageFormat      = chosen_fmt.format;
    ci.imageColorSpace  = chosen_fmt.colorSpace;
    ci.imageExtent      = extent;
    ci.imageArrayLayers = 1;
    ci.imageUsage       = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                          VK_IMAGE_USAGE_TRANSFER_DST_BIT; // needed for vkCmdClearColorImage
 
    uint32_t qfamilies[] = { graphics_family_, present_family_ };
    if (graphics_family_ != present_family_) {
        ci.imageSharingMode      = VK_SHARING_MODE_CONCURRENT;
        ci.queueFamilyIndexCount = 2;
        ci.pQueueFamilyIndices   = qfamilies;
    } else {
        ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    }
 
    // Present without any transform of the presentation engine's own: ask for the
    // surface's currentTransform, then rotate our quad to match (the shader gets
    // the matrix through push constants). On Android currentTransform is
    // ROTATE_90/180/270 whenever the window orientation differs from the panel's
    // natural one, and currentExtent is reported in that pre-transformed (panel)
    // space -- drawing an unrotated quad into it is what tips the picture over.
    // A driver that cannot take currentTransform back gets identity, and then
    // does the rotation itself, so the picture stays upright either way.
    if (caps.supportedTransforms & caps.currentTransform)
        swapchain_pre_transform_ = caps.currentTransform;
    else
        swapchain_pre_transform_ = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;

    ci.preTransform   = swapchain_pre_transform_;
    ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    ci.presentMode    = chosen_mode;
    ci.clipped        = VK_TRUE;
 
    VkResult res = vkCreateSwapchainKHR(device_, &ci, nullptr, &swapchain_);
    if (res != VK_SUCCESS) {
        wxLogError(_("Failed to create Vulkan swapchain: %d"), (int)res);
        return false;
    }
 
    swapchain_format_ = chosen_fmt.format;
    swapchain_extent_ = extent;
 
    uint32_t sc_count = 0;
    vkGetSwapchainImagesKHR(device_, swapchain_, &sc_count, nullptr);
    swapchain_images_.resize(sc_count);
    vkGetSwapchainImagesKHR(device_, swapchain_, &sc_count, swapchain_images_.data());

    // Declare the content luminance envelope to the compositor. Without it an
    // HDR10 PQ surface is assumed to carry PQ's full 0..10000-nit range, so the
    // compositor tone-maps that phantom range down to the display and squashes
    // our real highlights -- which only reach peak_nits -- back near reference
    // white, making the luminance settings invisible. Matches the Wayland
    // wp_color_manager_v1 and D3D12 SetHDRMetaData paths.
    if (swapchain_is_hdr_ && !swapchain_hdr_scrgb_ && hdr_metadata_ext_) {
        auto set_md = reinterpret_cast<PFN_vkSetHdrMetadataEXT>(
            vkGetDeviceProcAddr(device_, "vkSetHdrMetadataEXT"));
        if (set_md) {
            const float peak_nits = (float)(int)OPTION(kDispHDRPeakBrightness);
            const float ref_nits  = (float)(int)OPTION(kDispHDRReferenceWhite);
            VkHdrMetadataEXT md{};
            md.sType = VK_STRUCTURE_TYPE_HDR_METADATA_EXT;
            // BT.2020 primaries + D65 white, matching the swapchain color space.
            md.displayPrimaryRed   = { 0.708f, 0.292f };
            md.displayPrimaryGreen = { 0.170f, 0.797f };
            md.displayPrimaryBlue  = { 0.131f, 0.046f };
            md.whitePoint          = { 0.3127f, 0.3290f };
            md.maxLuminance        = peak_nits;
            md.minLuminance        = 0.0f;
            md.maxContentLightLevel = peak_nits;
            // Frame-average light level must not exceed peak.
            md.maxFrameAverageLightLevel = std::min(ref_nits, peak_nits);
            set_md(device_, 1, &swapchain_, &md);
        }
    }

    // The panel latches HDR from the swapchain at init (UpdateHdrState()); a
    // swapchain made since -- a resize, the window moving to another output, the
    // compositor offering HDR10 again -- would otherwise be drawn as before for
    // the rest of the session, SDR into an HDR swapchain or the other way round.
    if (did_init && HdrActive() != (OPTION(kDispHDR) && swapchain_is_hdr_))
        UpdateHdrState();

    wxLogDebug(_("Swapchain created: %ux%u, %u images, vsync=%s, pre-transform=0x%x"),
               extent.width, extent.height, sc_count,
               vsync_ ? wxT("on") : wxT("off"),
               (unsigned)swapchain_pre_transform_);
#if defined(__WXQT__) && defined(__ANDROID__)
    // wxLogDebug is compiled out of release builds, and this is the one thing
    // worth having in logcat when the panel misbehaves on a device.
    {
        const wxSize client = GetClientSize();
        __android_log_print(ANDROID_LOG_INFO, "VBAM",
                            "VK swapchain %ux%u images=%u pre-transform=0x%x panel=%dx%d",
                            extent.width, extent.height, sc_count,
                            (unsigned)swapchain_pre_transform_,
                            client.GetWidth(), client.GetHeight());
    }
#endif
    return true;
}

// ─── PreTransformMatrix ───────────────────────────────────────────────────────
//
// The swapchain images live in the surface's pre-transformed space, which for a
// rotated surface is the display's space turned by -preTransform. Geometry is
// therefore built in display-oriented NDC and mapped over with this matrix; a
// VK_SURFACE_TRANSFORM_ROTATE_90 surface wants its content rotated 90 degrees
// clockwise, which in Vulkan's y-down clip space is (x, y) -> (-y, x).
//
// out_mat is row-major: pos' = (m[0]*x + m[1]*y, m[2]*x + m[3]*y).
void VKDrawingPanel::PreTransformMatrix(float out_mat[4]) const
{
    // Rotation, then the mirror (x negation) that the MIRROR variants prepend.
    float c = 1.f, s = 0.f;
    switch (swapchain_pre_transform_) {
        case VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR:
        case VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_90_BIT_KHR:
            c =  0.f; s =  1.f; break;
        case VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR:
        case VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_180_BIT_KHR:
            c = -1.f; s =  0.f; break;
        case VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR:
        case VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_270_BIT_KHR:
            c =  0.f; s = -1.f; break;
        default:  // IDENTITY, HORIZONTAL_MIRROR, INHERIT
            break;
    }

    float mirror = 1.f;
    switch (swapchain_pre_transform_) {
        case VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_BIT_KHR:
        case VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_90_BIT_KHR:
        case VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_180_BIT_KHR:
        case VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_270_BIT_KHR:
            mirror = -1.f; break;
        default:
            break;
    }

    // rotate(c, s) * mirror(x)
    out_mat[0] =  c * mirror;
    out_mat[1] = -s;
    out_mat[2] =  s * mirror;
    out_mat[3] =  c;
}

// ─── DestroySwapchain ─────────────────────────────────────────────────────────
void VKDrawingPanel::DestroySwapchain()
{
    for (auto fb : framebuffers_)    vkDestroyFramebuffer(device_, fb, nullptr);
    framebuffers_.clear();
    for (auto iv : swapchain_views_) vkDestroyImageView(device_, iv, nullptr);
    swapchain_views_.clear();
    if (swapchain_) {
        vkDestroySwapchainKHR(device_, swapchain_, nullptr);
        swapchain_ = VK_NULL_HANDLE;
    }
}
 
// ─── RecreateSwapchain ────────────────────────────────────────────────────────
bool VKDrawingPanel::RecreateSwapchain()
{
    {
        std::lock_guard<std::mutex> queue_lock(*queue_mutex_);
        vkDeviceWaitIdle(device_);
    }
    DestroySwapchain();
    vsync_ = OPTION(kPrefVsync);
    return CreateSwapchain() && CreateImageViews() && CreateFramebuffers();
}
 
// ─── CreateImageViews ─────────────────────────────────────────────────────────
bool VKDrawingPanel::CreateImageViews()
{
    swapchain_views_.resize(swapchain_images_.size());
    for (size_t i = 0; i < swapchain_images_.size(); ++i) {
        VkImageViewCreateInfo ci{};
        ci.sType                           = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ci.image                           = swapchain_images_[i];
        ci.viewType                        = VK_IMAGE_VIEW_TYPE_2D;
        ci.format                          = swapchain_format_;
        ci.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
        ci.subresourceRange.levelCount     = 1;
        ci.subresourceRange.layerCount     = 1;
 
        VkResult res = vkCreateImageView(device_, &ci, nullptr, &swapchain_views_[i]);
        if (res != VK_SUCCESS) {
            wxLogError(_("Failed to create swapchain image view %zu: %d"), i, (int)res);
            return false;
        }
    }
    return true;
}
 
// ─── CreateRenderPass ─────────────────────────────────────────────────────────
bool VKDrawingPanel::CreateRenderPass()
{
    VkAttachmentDescription color_att{};
    color_att.format        = swapchain_format_;
    color_att.samples       = VK_SAMPLE_COUNT_1_BIT;
    color_att.loadOp        = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color_att.storeOp       = VK_ATTACHMENT_STORE_OP_STORE;
    color_att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    color_att.finalLayout   = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
 
    VkAttachmentReference ref{};
    ref.attachment = 0;
    ref.layout     = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
 
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint    = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments    = &ref;
 
    VkSubpassDependency dep{};
    dep.srcSubpass    = VK_SUBPASS_EXTERNAL;
    dep.dstSubpass    = 0;
    dep.srcStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.srcAccessMask = 0;
    dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
 
    VkRenderPassCreateInfo ci{};
    ci.sType           = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    ci.attachmentCount = 1;
    ci.pAttachments    = &color_att;
    ci.subpassCount    = 1;
    ci.pSubpasses      = &subpass;
    ci.dependencyCount = 1;
    ci.pDependencies   = &dep;
 
    VkResult res = vkCreateRenderPass(device_, &ci, nullptr, &render_pass_);
    if (res != VK_SUCCESS) {
        wxLogError(_("Failed to create render pass: %d"), (int)res);
        return false;
    }
    return true;
}
 
// ─── CreateFramebuffers ───────────────────────────────────────────────────────
bool VKDrawingPanel::CreateFramebuffers()
{
    framebuffers_.resize(swapchain_views_.size());
    for (size_t i = 0; i < swapchain_views_.size(); ++i) {
        VkFramebufferCreateInfo ci{};
        ci.sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        ci.renderPass      = render_pass_;
        ci.attachmentCount = 1;
        ci.pAttachments    = &swapchain_views_[i];
        ci.width           = swapchain_extent_.width;
        ci.height          = swapchain_extent_.height;
        ci.layers          = 1;
 
        VkResult res = vkCreateFramebuffer(device_, &ci, nullptr, &framebuffers_[i]);
        if (res != VK_SUCCESS) {
            wxLogError(_("Failed to create framebuffer %zu: %d"), i, (int)res);
            return false;
        }
    }
    return true;
}
 
// ─── CreateDescriptorSetLayout ────────────────────────────────────────────────
bool VKDrawingPanel::CreateDescriptorSetLayout()
{
    VkDescriptorSetLayoutBinding binding{};
    binding.binding        = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    binding.descriptorCount = 1;
    binding.stageFlags     = VK_SHADER_STAGE_FRAGMENT_BIT;
 
    VkDescriptorSetLayoutCreateInfo ci{};
    ci.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    ci.bindingCount = 1;
    ci.pBindings    = &binding;
 
    VkResult res = vkCreateDescriptorSetLayout(device_, &ci, nullptr, &desc_set_layout_);
    if (res != VK_SUCCESS) {
        wxLogError(_("Failed to create descriptor set layout: %d"), (int)res);
        return false;
    }
    return true;
}
 
// ─── CreateGraphicsPipeline ───────────────────────────────────────────────────
bool VKDrawingPanel::CreateGraphicsPipeline()
{
    auto make_module = [&](const uint32_t* spv, size_t bytes) -> VkShaderModule {
        VkShaderModuleCreateInfo ci{};
        ci.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        ci.codeSize = bytes;
        ci.pCode    = spv;
        VkShaderModule m = VK_NULL_HANDLE;
        vkCreateShaderModule(device_, &ci, nullptr, &m);
        return m;
    };
 
    VkShaderModule vert_mod = make_module(kVertSpv, kVertSpvSize);
    VkShaderModule frag_mod = make_module(kFragSpv, kFragSpvSize);
 
    if (!vert_mod || !frag_mod) {
        wxLogError(_("Failed to create shader modules"));
        if (vert_mod) vkDestroyShaderModule(device_, vert_mod, nullptr);
        if (frag_mod) vkDestroyShaderModule(device_, frag_mod, nullptr);
        return false;
    }
 
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage  = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert_mod;
    stages[0].pName  = "main";
    stages[1].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage  = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag_mod;
    stages[1].pName  = "main";
 
    VkPipelineVertexInputStateCreateInfo vert_input{};
    vert_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
 
    VkPipelineInputAssemblyStateCreateInfo ia{};
    ia.sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    // Metal cannot disable primitive restart on strips, and MoltenVK reports that
    // (VK_ERROR_FEATURE_NOT_PRESENT) on a Vulkan 1.3 instance when it is left off.
    // The quad's four vertices never use the restart index, so enable it.
    ia.primitiveRestartEnable = VK_TRUE;
 
    VkPipelineViewportStateCreateInfo vp_state{};
    vp_state.sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp_state.viewportCount = 1;
    vp_state.scissorCount  = 1;
 
    VkPipelineRasterizationStateCreateInfo rast{};
    rast.sType       = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rast.polygonMode = VK_POLYGON_MODE_FILL;
    rast.cullMode    = VK_CULL_MODE_NONE;
    rast.frontFace   = VK_FRONT_FACE_CLOCKWISE;
    rast.lineWidth   = 1.0f;
 
    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
 
    // The frame is drawn without blending: the emulator's 32-bit pixel format
    // leaves the alpha byte at 0, which the upload copies verbatim, so blending
    // the frame would erase the picture entirely. The overlay gets its own
    // blend-enabled pipeline below.
    VkPipelineColorBlendAttachmentState blend_att{};
    blend_att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                               VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
 
    VkPipelineColorBlendStateCreateInfo blend{};
    blend.sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blend.attachmentCount = 1;
    blend.pAttachments    = &blend_att;
 
    VkDynamicState dyn_states[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dyn{};
    dyn.sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn.dynamicStateCount = 2;
    dyn.pDynamicStates    = dyn_states;
 
    VkPushConstantRange pc_range{};
    pc_range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    pc_range.offset     = 0;
    // src_rect + dst_rect + pre-rotation matrix, see the shader source above.
    pc_range.size       = sizeof(float) * 12;
 
    VkPipelineLayoutCreateInfo layout_ci{};
    layout_ci.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layout_ci.setLayoutCount         = 1;
    layout_ci.pSetLayouts            = &desc_set_layout_;
    layout_ci.pushConstantRangeCount = 1;
    layout_ci.pPushConstantRanges    = &pc_range;
 
    VkResult res = vkCreatePipelineLayout(device_, &layout_ci, nullptr, &pipeline_layout_);
    if (res != VK_SUCCESS) {
        wxLogError(_("Failed to create pipeline layout: %d"), (int)res);
        vkDestroyShaderModule(device_, vert_mod, nullptr);
        vkDestroyShaderModule(device_, frag_mod, nullptr);
        return false;
    }
 
    VkGraphicsPipelineCreateInfo pipe_ci{};
    pipe_ci.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipe_ci.stageCount          = 2;
    pipe_ci.pStages             = stages;
    pipe_ci.pVertexInputState   = &vert_input;
    pipe_ci.pInputAssemblyState = &ia;
    pipe_ci.pViewportState      = &vp_state;
    pipe_ci.pRasterizationState = &rast;
    pipe_ci.pMultisampleState   = &ms;
    pipe_ci.pColorBlendState    = &blend;
    pipe_ci.pDynamicState       = &dyn;
    pipe_ci.layout              = pipeline_layout_;
    pipe_ci.renderPass          = render_pass_;
    pipe_ci.subpass             = 0;
 
    res = vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &pipe_ci, nullptr, &pipeline_);

#if defined(__WXQT__) && defined(__ANDROID__)
    // Same pipeline with straight-alpha blending, for the on-screen controller
    // overlay composited over the frame (see UpdateOverlayTexture).
    if (res == VK_SUCCESS) {
        blend_att.blendEnable         = VK_TRUE;
        blend_att.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        blend_att.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blend_att.colorBlendOp        = VK_BLEND_OP_ADD;
        blend_att.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blend_att.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blend_att.alphaBlendOp        = VK_BLEND_OP_ADD;
        if (vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &pipe_ci, nullptr,
                                      &osc_pipeline_) != VK_SUCCESS) {
            // Not fatal: the frame still presents, only the overlay is missing.
            wxLogError(_("Failed to create overlay pipeline"));
            osc_pipeline_ = VK_NULL_HANDLE;
        }
    }
#endif

    vkDestroyShaderModule(device_, vert_mod, nullptr);
    vkDestroyShaderModule(device_, frag_mod, nullptr);

    if (res != VK_SUCCESS) {
        wxLogError(_("Failed to create graphics pipeline: %d"), (int)res);
        return false;
    }
    return true;
}
 
// ─── CreateCommandPool ────────────────────────────────────────────────────────
bool VKDrawingPanel::CreateCommandPool()
{
    VkCommandPoolCreateInfo ci{};
    ci.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    ci.queueFamilyIndex = graphics_family_;
    ci.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
 
    VkResult res = vkCreateCommandPool(device_, &ci, nullptr, &cmd_pool_);
    if (res != VK_SUCCESS) {
        wxLogError(_("Failed to create command pool: %d"), (int)res);
        return false;
    }
    return true;
}
 
// ─── CreateCommandBuffers ─────────────────────────────────────────────────────
bool VKDrawingPanel::CreateCommandBuffers()
{
    cmd_buffers_.resize(MAX_FRAMES_IN_FLIGHT);
    VkCommandBufferAllocateInfo ai{};
    ai.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    ai.commandPool        = cmd_pool_;
    ai.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = MAX_FRAMES_IN_FLIGHT;
 
    VkResult res = vkAllocateCommandBuffers(device_, &ai, cmd_buffers_.data());
    if (res != VK_SUCCESS) {
        wxLogError(_("Failed to allocate command buffers: %d"), (int)res);
        return false;
    }
    return true;
}
 
// ─── CreateSyncObjects ────────────────────────────────────────────────────────
bool VKDrawingPanel::CreateSyncObjects()
{
    VkSemaphoreCreateInfo sem_ci{};
    sem_ci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
 
    VkFenceCreateInfo fen_ci{};
    fen_ci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fen_ci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
 
    for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i) {
        if (vkCreateSemaphore(device_, &sem_ci, nullptr, &image_available_sem_[i]) != VK_SUCCESS ||
            vkCreateSemaphore(device_, &sem_ci, nullptr, &render_finished_sem_[i]) != VK_SUCCESS ||
            vkCreateFence    (device_, &fen_ci, nullptr, &in_flight_fence_[i])     != VK_SUCCESS) {
            wxLogError(_("Failed to create sync objects for frame %d"), i);
            return false;
        }
    }
    return true;
}
 
// ─── CreateDescriptorPoolAndSet ───────────────────────────────────────────────
bool VKDrawingPanel::CreateDescriptorPoolAndSet()
{
    // Two sets: the emulator frame, plus the on-screen controller overlay the
    // Android path composites on top of it (see UpdateOverlayTexture).
    VkDescriptorPoolSize pool_size{};
    pool_size.type            = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    pool_size.descriptorCount = 2;

    VkDescriptorPoolCreateInfo ci{};
    ci.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    ci.maxSets       = 2;
    ci.poolSizeCount = 1;
    ci.pPoolSizes    = &pool_size;
 
    VkResult res = vkCreateDescriptorPool(device_, &ci, nullptr, &desc_pool_);
    if (res != VK_SUCCESS) {
        wxLogError(_("Failed to create descriptor pool: %d"), (int)res);
        return false;
    }
 
    VkDescriptorSetAllocateInfo ai{};
    ai.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ai.descriptorPool     = desc_pool_;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts        = &desc_set_layout_;
 
    res = vkAllocateDescriptorSets(device_, &ai, &desc_set_);
    if (res != VK_SUCCESS) {
        wxLogError(_("Failed to allocate descriptor set: %d"), (int)res);
        return false;
    }

#if defined(__WXQT__) && defined(__ANDROID__)
    res = vkAllocateDescriptorSets(device_, &ai, &osc_desc_set_);
    if (res != VK_SUCCESS) {
        // Not fatal: the frame still presents, only the overlay is missing.
        wxLogError(_("Failed to allocate overlay descriptor set: %d"), (int)res);
        osc_desc_set_ = VK_NULL_HANDLE;
    }
#endif
    return true;
}
 
// ─── FindMemoryType ───────────────────────────────────────────────────────────
uint32_t VKDrawingPanel::FindMemoryType(uint32_t type_filter,
                                        VkMemoryPropertyFlags props) const
{
    VkPhysicalDeviceMemoryProperties mem_props;
    vkGetPhysicalDeviceMemoryProperties(physical_device_, &mem_props);
    for (uint32_t i = 0; i < mem_props.memoryTypeCount; ++i)
        if ((type_filter & (1u << i)) &&
            (mem_props.memoryTypes[i].propertyFlags & props) == props)
            return i;
    return UINT32_MAX;
}
 
// ─── CreateTexture ────────────────────────────────────────────────────────────
bool VKDrawingPanel::CreateTexture(uint32_t tex_w, uint32_t tex_h, VkFormat fmt)
{
    // The frames in flight still sample the texture and copy out of the staging
    // buffers this replaces.
    WaitQueuesIdle();
    DestroyTexture();
 
    VkImageCreateInfo img_ci{};
    img_ci.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    img_ci.imageType     = VK_IMAGE_TYPE_2D;
    img_ci.format        = fmt;
    img_ci.extent        = { tex_w, tex_h, 1 };
    img_ci.mipLevels     = 1;
    img_ci.arrayLayers   = 1;
    img_ci.samples       = VK_SAMPLE_COUNT_1_BIT;
    img_ci.tiling        = VK_IMAGE_TILING_OPTIMAL;
    img_ci.usage         = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    img_ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
 
    VkResult res = vkCreateImage(device_, &img_ci, nullptr, &tex_image_);
    if (res != VK_SUCCESS) {
        wxLogError(_("Failed to create texture image: %d"), (int)res);
        return false;
    }
 
    VkMemoryRequirements mem_req;
    vkGetImageMemoryRequirements(device_, tex_image_, &mem_req);
 
    VkMemoryAllocateInfo alloc_ci{};
    alloc_ci.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc_ci.allocationSize  = mem_req.size;
    alloc_ci.memoryTypeIndex = FindMemoryType(mem_req.memoryTypeBits,
                                              VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (alloc_ci.memoryTypeIndex == UINT32_MAX ||
        vkAllocateMemory(device_, &alloc_ci, nullptr, &tex_memory_) != VK_SUCCESS) {
        wxLogError(_("Failed to allocate texture memory"));
        return false;
    }
    vkBindImageMemory(device_, tex_image_, tex_memory_, 0);
 
    VkImageViewCreateInfo view_ci{};
    view_ci.sType                           = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view_ci.image                           = tex_image_;
    view_ci.viewType                        = VK_IMAGE_VIEW_TYPE_2D;
    view_ci.format                          = fmt;
    view_ci.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
    view_ci.subresourceRange.levelCount     = 1;
    view_ci.subresourceRange.layerCount     = 1;
 
    res = vkCreateImageView(device_, &view_ci, nullptr, &tex_view_);
    if (res != VK_SUCCESS) {
        wxLogError(_("Failed to create texture image view: %d"), (int)res);
        return false;
    }
 
    VkFilter vk_filter = OPTION(kDispBilinear) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
 
    VkSamplerCreateInfo samp_ci{};
    samp_ci.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samp_ci.magFilter    = vk_filter;
    samp_ci.minFilter    = vk_filter;
    samp_ci.mipmapMode   = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samp_ci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samp_ci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samp_ci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samp_ci.maxLod       = 0.0f;
 
    res = vkCreateSampler(device_, &samp_ci, nullptr, &tex_sampler_);
    if (res != VK_SUCCESS) {
        wxLogError(_("Failed to create texture sampler: %d"), (int)res);
        return false;
    }
 
    VkDescriptorImageInfo img_info{};
    img_info.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    img_info.imageView   = tex_view_;
    img_info.sampler     = tex_sampler_;
 
    VkWriteDescriptorSet write{};
    write.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet          = desc_set_;
    write.dstBinding      = 0;
    write.descriptorCount = 1;
    write.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo      = &img_info;
 
    vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
 
    const VkDeviceSize bpp = fmt == VK_FORMAT_R16G16B16A16_SFLOAT ? 8 : 4;
    VkDeviceSize needed = (VkDeviceSize)tex_w * tex_h * bpp;
    if (needed > staging_size_) {
        for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i) {
            if (staging_buffer_[i]) {
                vkDestroyBuffer(device_, staging_buffer_[i], nullptr);
                vkFreeMemory   (device_, staging_memory_[i], nullptr);
                staging_buffer_[i] = VK_NULL_HANDLE;
                staging_memory_[i] = VK_NULL_HANDLE;
            }
        }
        staging_size_ = 0;

        VkBufferCreateInfo buf_ci{};
        buf_ci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        buf_ci.size  = needed;
        // A storage buffer too: the HDR encoder's shader reads the frame from it.
        buf_ci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;

        for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i) {
            if (vkCreateBuffer(device_, &buf_ci, nullptr, &staging_buffer_[i]) != VK_SUCCESS) {
                wxLogError(_("Failed to create staging buffer"));
                return false;
            }

            VkMemoryRequirements stg_req;
            vkGetBufferMemoryRequirements(device_, staging_buffer_[i], &stg_req);

            VkMemoryAllocateInfo stg_alloc{};
            stg_alloc.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            stg_alloc.allocationSize  = stg_req.size;
            stg_alloc.memoryTypeIndex = FindMemoryType(stg_req.memoryTypeBits,
                                                       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                       VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            if (stg_alloc.memoryTypeIndex == UINT32_MAX ||
                vkAllocateMemory(device_, &stg_alloc, nullptr, &staging_memory_[i]) != VK_SUCCESS) {
                wxLogError(_("Failed to allocate staging memory"));
                return false;
            }
            vkBindBufferMemory(device_, staging_buffer_[i], staging_memory_[i], 0);
        }
        staging_size_ = needed;
    }
 
    tex_format_      = fmt;
    texture_width_   = tex_w;
    texture_height_  = tex_h;
    return true;
}
 
// ─── HDR encoder ──────────────────────────────────────────────────────────────
// The CPU encode took 8-16 ms a 2160x1440 frame (xBRZ 9x), and its output is
// twice the size of the frame for scRGB, all of which crossed to the GPU. Here
// the RGBA8 frame crosses and the GPU encodes it in a fraction of a millisecond.
// The output is the CPU encoder's but where the float arithmetic rounds otherwise:
// a half one unit in the last place off, for a hundredth of a percent of them, and
// a PQ code the next entry of the LUT, for a pixel in a hundred thousand that sits
// on the boundary between two.
bool VKDrawingPanel::CreateHdrEncoder()
{
    uint32_t qcount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical_device_, &qcount, nullptr);
    std::vector<VkQueueFamilyProperties> qprops(qcount);
    vkGetPhysicalDeviceQueueFamilyProperties(physical_device_, &qcount, qprops.data());
    if (graphics_family_ >= qcount ||
        !(qprops[graphics_family_].queueFlags & VK_QUEUE_COMPUTE_BIT))
        return false;

    VkDescriptorSetLayoutBinding bindings[3]{};
    for (uint32_t i = 0; i < 3; ++i) {
        bindings[i].binding         = i;  // the frame, the encoded pixels, the transfer
        bindings[i].descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags      = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo set_ci{};
    set_ci.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    set_ci.bindingCount = 3;
    set_ci.pBindings    = bindings;

    VkPushConstantRange push{};
    push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    push.size       = 3 * sizeof(uint32_t);  // width, height, PQ (else scRGB)

    VkShaderModuleCreateInfo mod_ci{};
    mod_ci.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    mod_ci.codeSize = kHdrEncodeSpvSize;
    mod_ci.pCode    = kHdrEncodeSpv;
    VkShaderModule module = VK_NULL_HANDLE;

    VkDescriptorPoolSize pool_size{};
    pool_size.type            = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    pool_size.descriptorCount = 3 * MAX_FRAMES_IN_FLIGHT;
    VkDescriptorPoolCreateInfo pool_ci{};
    pool_ci.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pool_ci.maxSets       = MAX_FRAMES_IN_FLIGHT;
    pool_ci.poolSizeCount = 1;
    pool_ci.pPoolSizes    = &pool_size;

    VkBufferCreateInfo buf_ci{};
    buf_ci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buf_ci.size  = sizeof(hdr::GpuTransfer) + hdr::kPqLutEntries * sizeof(uint32_t);
    buf_ci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;

    bool ok =
        vkCreateDescriptorSetLayout(device_, &set_ci, nullptr, &hdr_set_layout_) == VK_SUCCESS &&
        vkCreateShaderModule(device_, &mod_ci, nullptr, &module) == VK_SUCCESS &&
        vkCreateDescriptorPool(device_, &pool_ci, nullptr, &hdr_pool_) == VK_SUCCESS &&
        vkCreateBuffer(device_, &buf_ci, nullptr, &hdr_transfer_buffer_) == VK_SUCCESS;

    if (ok) {
        VkPipelineLayoutCreateInfo layout_ci{};
        layout_ci.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        layout_ci.setLayoutCount         = 1;
        layout_ci.pSetLayouts            = &hdr_set_layout_;
        layout_ci.pushConstantRangeCount = 1;
        layout_ci.pPushConstantRanges    = &push;
        ok = vkCreatePipelineLayout(device_, &layout_ci, nullptr, &hdr_pipeline_layout_) == VK_SUCCESS;
    }
    if (ok) {
        VkComputePipelineCreateInfo pipe_ci{};
        pipe_ci.sType        = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        pipe_ci.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        pipe_ci.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
        pipe_ci.stage.module = module;
        pipe_ci.stage.pName  = "main";
        pipe_ci.layout       = hdr_pipeline_layout_;
        ok = vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &pipe_ci, nullptr,
                                      &hdr_pipeline_) == VK_SUCCESS;
    }
    if (ok) {
        VkDescriptorSetLayout layouts[MAX_FRAMES_IN_FLIGHT];
        for (VkDescriptorSetLayout& l : layouts)
            l = hdr_set_layout_;
        VkDescriptorSetAllocateInfo set_ai{};
        set_ai.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        set_ai.descriptorPool     = hdr_pool_;
        set_ai.descriptorSetCount = MAX_FRAMES_IN_FLIGHT;
        set_ai.pSetLayouts        = layouts;
        ok = vkAllocateDescriptorSets(device_, &set_ai, hdr_set_) == VK_SUCCESS;
    }
    if (ok) {
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(device_, hdr_transfer_buffer_, &req);
        VkMemoryAllocateInfo alloc{};
        alloc.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        alloc.allocationSize  = req.size;
        alloc.memoryTypeIndex = FindMemoryType(req.memoryTypeBits,
                                               VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                               VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        ok = alloc.memoryTypeIndex != UINT32_MAX &&
             vkAllocateMemory(device_, &alloc, nullptr, &hdr_transfer_memory_) == VK_SUCCESS &&
             vkBindBufferMemory(device_, hdr_transfer_buffer_, hdr_transfer_memory_, 0) == VK_SUCCESS &&
             vkMapMemory(device_, hdr_transfer_memory_, 0, VK_WHOLE_SIZE, 0,
                         &hdr_transfer_mapped_) == VK_SUCCESS;
    }

    if (module != VK_NULL_HANDLE)
        vkDestroyShaderModule(device_, module, nullptr);
    if (!ok) {
        wxLogDebug(wxT("Vulkan HDR encoder unavailable; HDR is encoded on the CPU"));
        DestroyHdrEncoder();
    }
    return ok;
}

void VKDrawingPanel::DestroyHdrEncoder()
{
    if (hdr_transfer_mapped_)  { vkUnmapMemory(device_, hdr_transfer_memory_); hdr_transfer_mapped_ = nullptr; }
    if (hdr_transfer_buffer_)  { vkDestroyBuffer(device_, hdr_transfer_buffer_, nullptr); hdr_transfer_buffer_ = VK_NULL_HANDLE; }
    if (hdr_transfer_memory_)  { vkFreeMemory(device_, hdr_transfer_memory_, nullptr); hdr_transfer_memory_ = VK_NULL_HANDLE; }
    if (hdr_out_buffer_)       { vkDestroyBuffer(device_, hdr_out_buffer_, nullptr); hdr_out_buffer_ = VK_NULL_HANDLE; }
    if (hdr_out_memory_)       { vkFreeMemory(device_, hdr_out_memory_, nullptr); hdr_out_memory_ = VK_NULL_HANDLE; }
    if (hdr_pool_)             { vkDestroyDescriptorPool(device_, hdr_pool_, nullptr); hdr_pool_ = VK_NULL_HANDLE; }
    if (hdr_pipeline_)         { vkDestroyPipeline(device_, hdr_pipeline_, nullptr); hdr_pipeline_ = VK_NULL_HANDLE; }
    if (hdr_pipeline_layout_)  { vkDestroyPipelineLayout(device_, hdr_pipeline_layout_, nullptr); hdr_pipeline_layout_ = VK_NULL_HANDLE; }
    if (hdr_set_layout_)       { vkDestroyDescriptorSetLayout(device_, hdr_set_layout_, nullptr); hdr_set_layout_ = VK_NULL_HANDLE; }
    for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i) {
        hdr_set_[i]           = VK_NULL_HANDLE;
        hdr_bound_staging_[i] = VK_NULL_HANDLE;
        hdr_bound_out_[i]     = VK_NULL_HANDLE;
    }
    hdr_out_size_ = 0;
    hdr_transfer_last_.clear();
}

void VKDrawingPanel::WaitQueuesIdle()
{
    std::lock_guard<std::mutex> queue_lock(*queue_mutex_);
    vkQueueWaitIdle(graphics_queue_);
    if (present_queue_ != graphics_queue_)
        vkQueueWaitIdle(present_queue_);
}

bool VKDrawingPanel::PrepareHdrEncode(hdr::Encoding encoding, VkDeviceSize out_size, int slot)
{
    if (hdr_pipeline_ == VK_NULL_HANDLE || staging_buffer_[slot] == VK_NULL_HANDLE)
        return false;

    // The output buffer and the transfer are shared by the frames in flight. A
    // change to either is rare -- a new frame size, a settings change -- and waits
    // for them first.
    if (out_size > hdr_out_size_) {
        WaitQueuesIdle();
        if (hdr_out_buffer_) { vkDestroyBuffer(device_, hdr_out_buffer_, nullptr); hdr_out_buffer_ = VK_NULL_HANDLE; }
        if (hdr_out_memory_) { vkFreeMemory(device_, hdr_out_memory_, nullptr); hdr_out_memory_ = VK_NULL_HANDLE; }
        hdr_out_size_ = 0;

        VkBufferCreateInfo buf_ci{};
        buf_ci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        buf_ci.size  = out_size;
        buf_ci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        if (vkCreateBuffer(device_, &buf_ci, nullptr, &hdr_out_buffer_) != VK_SUCCESS)
            return false;
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(device_, hdr_out_buffer_, &req);
        VkMemoryAllocateInfo alloc{};
        alloc.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        alloc.allocationSize  = req.size;
        alloc.memoryTypeIndex = FindMemoryType(req.memoryTypeBits,
                                               VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (alloc.memoryTypeIndex == UINT32_MAX ||
            vkAllocateMemory(device_, &alloc, nullptr, &hdr_out_memory_) != VK_SUCCESS) {
            vkDestroyBuffer(device_, hdr_out_buffer_, nullptr);
            hdr_out_buffer_ = VK_NULL_HANDLE;
            return false;
        }
        vkBindBufferMemory(device_, hdr_out_buffer_, hdr_out_memory_, 0);
        hdr_out_size_ = out_size;
    }

    std::vector<uint8_t> transfer(sizeof(hdr::GpuTransfer) +
                                  hdr::kPqLutEntries * sizeof(uint32_t));
    const hdr::GpuTransfer params = hdr::GpuTransferParams(encoding);
    std::memcpy(transfer.data(), &params, sizeof(params));
    uint32_t* lut = reinterpret_cast<uint32_t*>(transfer.data() + sizeof(params));
    for (int i = 0; i < hdr::kPqLutEntries; ++i)
        lut[i] = hdr::PqLut()[i];
    if (transfer != hdr_transfer_last_) {
        if (!hdr_transfer_last_.empty())
            WaitQueuesIdle();
        std::memcpy(hdr_transfer_mapped_, transfer.data(), transfer.size());
        hdr_transfer_last_.swap(transfer);
    }

    // The slot's set was last used by the slot's last frame, which DrawArea() has
    // waited for.
    if (hdr_bound_staging_[slot] != staging_buffer_[slot] ||
        hdr_bound_out_[slot] != hdr_out_buffer_) {
        VkDescriptorBufferInfo infos[3] = {
            { staging_buffer_[slot], 0, VK_WHOLE_SIZE },
            { hdr_out_buffer_,       0, VK_WHOLE_SIZE },
            { hdr_transfer_buffer_,  0, VK_WHOLE_SIZE },
        };
        VkWriteDescriptorSet writes[3]{};
        for (uint32_t i = 0; i < 3; ++i) {
            writes[i].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet          = hdr_set_[slot];
            writes[i].dstBinding      = i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[i].pBufferInfo     = &infos[i];
        }
        vkUpdateDescriptorSets(device_, 3, writes, 0, nullptr);
        hdr_bound_staging_[slot] = staging_buffer_[slot];
        hdr_bound_out_[slot]     = hdr_out_buffer_;
    }
    return true;
}

// ─── DestroyTexture ───────────────────────────────────────────────────────────
void VKDrawingPanel::DestroyTexture()
{
    if (tex_sampler_) { vkDestroySampler  (device_, tex_sampler_, nullptr); tex_sampler_ = VK_NULL_HANDLE; }
    if (tex_view_)    { vkDestroyImageView(device_, tex_view_,    nullptr); tex_view_    = VK_NULL_HANDLE; }
    if (tex_image_)   { vkDestroyImage    (device_, tex_image_,   nullptr); tex_image_   = VK_NULL_HANDLE; }
    if (tex_memory_)  { vkFreeMemory      (device_, tex_memory_,  nullptr); tex_memory_  = VK_NULL_HANDLE; }
 
    for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i) {
        if (staging_buffer_[i]) { vkDestroyBuffer(device_, staging_buffer_[i], nullptr); staging_buffer_[i] = VK_NULL_HANDLE; }
        if (staging_memory_[i]) { vkFreeMemory   (device_, staging_memory_[i], nullptr); staging_memory_[i] = VK_NULL_HANDLE; }
    }
    staging_size_   = 0;
    texture_width_  = 0;
    texture_height_ = 0;
}

#if defined(__WXQT__) && defined(__ANDROID__)
// ─── UpdateOverlayTexture ─────────────────────────────────────────────────────
//
// The Android swapchain presents into a SurfaceView stacked over the Qt content,
// which hides the on-screen controller widget living under it. Render that widget
// to RGBA and keep it in a texture here so DrawArea can composite it over the
// emulator frame; the widget stays where it is and keeps receiving touches.
bool VKDrawingPanel::UpdateOverlayTexture(VkCommandBuffer cmd)
{
    if (!osc_desc_set_ || !osc_pipeline_)
        return false;

    MainFrame* frame = wxGetApp().frame;
    GameArea* game_area = frame ? frame->GetPanel() : nullptr;
    widgets::OnScreenController* osc =
        game_area ? game_area->on_screen_controller() : nullptr;
    if (!osc || !osc->IsShown())
        return false;

    // Keep the controller inside the visible area. GameArea does this too when it
    // (re)creates the overlay, but the content size only becomes known once the
    // activity has laid the video surface out, which can be later than that.
    {
        extern bool VbamAndroidVisibleClientSize(void*, int*, int*);
        int visible_w = 0, visible_h = 0;
        if (VbamAndroidVisibleClientSize(GetHandle(), &visible_w, &visible_h)) {
            const wxSize want(std::min(GetClientSize().GetWidth(),  visible_w),
                              std::min(GetClientSize().GetHeight(), visible_h));
            if (osc->GetClientSize() != want)
                osc->SetSize(want);
        }
    }

    const wxSize osc_size = osc->GetClientSize();
    if (osc_size.GetWidth() < 1 || osc_size.GetHeight() < 1)
        return false;

    const bool resized = (uint32_t)osc_size.GetWidth()  != osc_width_ ||
                         (uint32_t)osc_size.GetHeight() != osc_height_;
    if (!resized && osc_revision_ == osc->revision())
        return osc_image_ != VK_NULL_HANDLE;  // unchanged, reuse the texture

    // Render at device resolution: the texture is presented 1:1 into a native
    // surface, so the widget's logical size would come out soft.
    QWidget* osc_qwidget = static_cast<QWidget*>(osc->GetHandle());
    const double osc_scale =
        (osc_qwidget && osc_qwidget->devicePixelRatio() > 0)
            ? (double)osc_qwidget->devicePixelRatio() : 1.0;

    std::vector<uint8_t> pixels;
    int w = 0, h = 0;
    if (!osc->RenderRgba(&pixels, &w, &h, osc_scale) || w < 1 || h < 1) {
        // Log once per size, not per frame: this would otherwise fire at 60Hz.
        static bool warned = false;
        if (!warned) {
            warned = true;
            __android_log_print(ANDROID_LOG_WARN, "VBAM",
                                "on-screen controller render failed (%dx%d)",
                                osc_size.GetWidth(), osc_size.GetHeight());
        }
        return false;
    }

    if (osc_image_ == VK_NULL_HANDLE ||
        (uint32_t)w != osc_width_ || (uint32_t)h != osc_height_) {
        // A frame still in flight may be sampling the old image through the
        // overlay descriptor set, and both are about to be replaced. Resizes are
        // rare (panel geometry changes), so idling here costs nothing.
        if (osc_image_ != VK_NULL_HANDLE) {
            std::lock_guard<std::mutex> queue_lock(*queue_mutex_);
            vkDeviceWaitIdle(device_);
        }
        DestroyOverlayTexture();

        VkImageCreateInfo img_ci{};
        img_ci.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        img_ci.imageType     = VK_IMAGE_TYPE_2D;
        img_ci.format        = VK_FORMAT_R8G8B8A8_UNORM;
        img_ci.extent        = { (uint32_t)w, (uint32_t)h, 1 };
        img_ci.mipLevels     = 1;
        img_ci.arrayLayers   = 1;
        img_ci.samples       = VK_SAMPLE_COUNT_1_BIT;
        img_ci.tiling        = VK_IMAGE_TILING_OPTIMAL;
        img_ci.usage         = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        img_ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vkCreateImage(device_, &img_ci, nullptr, &osc_image_) != VK_SUCCESS) {
            wxLogError(_("Failed to create overlay image"));
            DestroyOverlayTexture();
            return false;
        }

        VkMemoryRequirements mem_req;
        vkGetImageMemoryRequirements(device_, osc_image_, &mem_req);
        VkMemoryAllocateInfo alloc{};
        alloc.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        alloc.allocationSize  = mem_req.size;
        alloc.memoryTypeIndex = FindMemoryType(mem_req.memoryTypeBits,
                                               VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (alloc.memoryTypeIndex == UINT32_MAX ||
            vkAllocateMemory(device_, &alloc, nullptr, &osc_memory_) != VK_SUCCESS) {
            wxLogError(_("Failed to allocate overlay image memory"));
            DestroyOverlayTexture();
            return false;
        }
        vkBindImageMemory(device_, osc_image_, osc_memory_, 0);

        VkImageViewCreateInfo view_ci{};
        view_ci.sType                       = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view_ci.image                       = osc_image_;
        view_ci.viewType                    = VK_IMAGE_VIEW_TYPE_2D;
        view_ci.format                      = VK_FORMAT_R8G8B8A8_UNORM;
        view_ci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        view_ci.subresourceRange.levelCount = 1;
        view_ci.subresourceRange.layerCount = 1;
        if (vkCreateImageView(device_, &view_ci, nullptr, &osc_view_) != VK_SUCCESS) {
            wxLogError(_("Failed to create overlay image view"));
            DestroyOverlayTexture();
            return false;
        }

        // The overlay is drawn at panel resolution, so it is sampled 1:1; linear
        // filtering only softens its edges when the surface is being resized.
        VkSamplerCreateInfo samp_ci{};
        samp_ci.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        samp_ci.magFilter    = VK_FILTER_LINEAR;
        samp_ci.minFilter    = VK_FILTER_LINEAR;
        samp_ci.mipmapMode   = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        samp_ci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samp_ci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samp_ci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samp_ci.maxLod       = 0.0f;
        if (vkCreateSampler(device_, &samp_ci, nullptr, &osc_sampler_) != VK_SUCCESS) {
            wxLogError(_("Failed to create overlay sampler"));
            DestroyOverlayTexture();
            return false;
        }

        VkDescriptorImageInfo img_info{};
        img_info.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        img_info.imageView   = osc_view_;
        img_info.sampler     = osc_sampler_;

        VkWriteDescriptorSet write{};
        write.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet          = osc_desc_set_;
        write.dstBinding      = 0;
        write.descriptorCount = 1;
        write.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo      = &img_info;
        vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);

        osc_width_  = (uint32_t)w;
        osc_height_ = (uint32_t)h;
    }

    // The other frame in flight may still be copying out of the staging buffer
    // this overwrites. The overlay changes only on a press or a resize; this
    // frame's own fence was waited for, and reset, in DrawArea().
    for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i)
        if (i != current_frame_)
            vkWaitForFences(device_, 1, &in_flight_fence_[i], VK_TRUE, UINT64_MAX);

    const VkDeviceSize needed = (VkDeviceSize)w * h * 4;
    if (needed > osc_staging_size_) {
        if (osc_staging_buffer_) {
            vkDestroyBuffer(device_, osc_staging_buffer_, nullptr);
            vkFreeMemory   (device_, osc_staging_memory_, nullptr);
            osc_staging_buffer_ = VK_NULL_HANDLE;
            osc_staging_memory_ = VK_NULL_HANDLE;
        }

        VkBufferCreateInfo buf_ci{};
        buf_ci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        buf_ci.size  = needed;
        buf_ci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        if (vkCreateBuffer(device_, &buf_ci, nullptr, &osc_staging_buffer_) != VK_SUCCESS) {
            wxLogError(_("Failed to create overlay staging buffer"));
            return false;
        }

        VkMemoryRequirements stg_req;
        vkGetBufferMemoryRequirements(device_, osc_staging_buffer_, &stg_req);
        VkMemoryAllocateInfo stg_alloc{};
        stg_alloc.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        stg_alloc.allocationSize  = stg_req.size;
        stg_alloc.memoryTypeIndex = FindMemoryType(stg_req.memoryTypeBits,
                                                   VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                   VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (stg_alloc.memoryTypeIndex == UINT32_MAX ||
            vkAllocateMemory(device_, &stg_alloc, nullptr, &osc_staging_memory_) != VK_SUCCESS) {
            wxLogError(_("Failed to allocate overlay staging memory"));
            return false;
        }
        vkBindBufferMemory(device_, osc_staging_buffer_, osc_staging_memory_, 0);
        osc_staging_size_ = needed;
    }

    void* mapped = nullptr;
    if (vkMapMemory(device_, osc_staging_memory_, 0, needed, 0, &mapped) != VK_SUCCESS)
        return false;
    memcpy(mapped, pixels.data(), (size_t)needed);
    vkUnmapMemory(device_, osc_staging_memory_);

    VkImageMemoryBarrier to_dst{};
    to_dst.sType            = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    to_dst.oldLayout        = VK_IMAGE_LAYOUT_UNDEFINED;
    to_dst.newLayout        = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_dst.image            = osc_image_;
    to_dst.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    to_dst.dstAccessMask    = VK_ACCESS_TRANSFER_WRITE_BIT;
    // From the fragment shader: the frame before may still be sampling the
    // overlay this copy overwrites.
    vkCmdPipelineBarrier(cmd,
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, nullptr, 0, nullptr, 1, &to_dst);

    VkBufferImageCopy copy{};
    copy.bufferRowLength  = (uint32_t)w;
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent      = {(uint32_t)w, (uint32_t)h, 1};
    vkCmdCopyBufferToImage(cmd, osc_staging_buffer_, osc_image_,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);

    VkImageMemoryBarrier to_read = to_dst;
    to_read.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_read.newLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    to_read.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    to_read.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
        0, 0, nullptr, 0, nullptr, 1, &to_read);

    if (osc_revision_ == 0) {
        __android_log_print(ANDROID_LOG_INFO, "VBAM",
                            "on-screen controller overlay uploaded %dx%d", w, h);
    }
    osc_revision_ = osc->revision();
    return true;
}

// ─── DestroyOverlayTexture ────────────────────────────────────────────────────
void VKDrawingPanel::DestroyOverlayTexture()
{
    if (osc_sampler_) { vkDestroySampler  (device_, osc_sampler_, nullptr); osc_sampler_ = VK_NULL_HANDLE; }
    if (osc_view_)    { vkDestroyImageView(device_, osc_view_,    nullptr); osc_view_    = VK_NULL_HANDLE; }
    if (osc_image_)   { vkDestroyImage    (device_, osc_image_,   nullptr); osc_image_   = VK_NULL_HANDLE; }
    if (osc_memory_)  { vkFreeMemory      (device_, osc_memory_,  nullptr); osc_memory_  = VK_NULL_HANDLE; }

    if (osc_staging_buffer_) { vkDestroyBuffer(device_, osc_staging_buffer_, nullptr); osc_staging_buffer_ = VK_NULL_HANDLE; }
    if (osc_staging_memory_) { vkFreeMemory   (device_, osc_staging_memory_, nullptr); osc_staging_memory_ = VK_NULL_HANDLE; }
    osc_staging_size_ = 0;
    osc_width_        = 0;
    osc_height_       = 0;
    osc_revision_     = 0;
}
#endif  // __WXQT__ && __ANDROID__
 
// ─── DrawingPanelInit ─────────────────────────────────────────────────────────
void VKDrawingPanel::DrawingPanelInit()
{
    DrawingPanelBase::DrawingPanelInit();

    // No logical device -> Vulkan setup (instance/device/surface/swapchain, done
    // in the constructor) failed. Flag it so GameArea falls back to the next
    // renderer in the priority list.
    if (!device_) { init_failed_ = true; return; }

    texture_width_  = (uint32_t)std::ceil(width  * scale);
    texture_height_ = (uint32_t)std::ceil(height * scale);
 
    wxLogDebug(_("VKDrawingPanel initialized: %ux%u (scale: %f)"),
               texture_width_, texture_height_, scale);
}
 
// ─── OnSize ───────────────────────────────────────────────────────────────────
void VKDrawingPanel::OnSize(wxSizeEvent& ev)
{
#if defined(__WXGTK__) && !defined(NO_WAYLAND)
    // Keep the Vulkan subsurface aligned with the (possibly moved) panel.
    PositionWaylandSubsurface();
#endif
#if defined(__WXQT__) && defined(__ANDROID__)
    // Keep the overlay SurfaceView aligned with the (possibly moved) panel. Same
    // widget rect the surface was created from, so create and resize can't drift
    // apart.
    SyncAndroidOverlayGeometry();
#endif
    if (device_)
        RecreateSwapchain();
    ev.Skip();
}

#if defined(__WXQT__) && defined(__ANDROID__)
// ─── SyncAndroidOverlayGeometry ───────────────────────────────────────────────
// Moves/resizes the overlay SurfaceView onto this panel's current on-screen rect.
// Needed from OnSize and once after the first layout: the surface is created in
// the constructor, before GameArea has put the panel in its sizer, so the initial
// rect is the unlaid-out default.
void VKDrawingPanel::SyncAndroidOverlayGeometry()
{
    if (!android_window_)
        return;
    QWidget* qwidget = static_cast<QWidget*>(GetHandle());
    if (!qwidget)
        return;
    extern void VbamSetAndroidVideoSurfaceGeometry(void*);
    VbamSetAndroidVideoSurfaceGeometry(qwidget);
}
#endif
 
// ─── DrawArea ─────────────────────────────────────────────────────────────────
//
// FIX: The original used a 'goto' that jumped across the declaration of
// 'wait_stage' (a non-trivially-scoped VkPipelineStageFlags local) into the
// submit/present block.  Jumping over a variable initialisation is undefined
// behaviour in C++ (and an error in C).  Restructured to use a bool flag so
// all locals are declared before any branch.
void VKDrawingPanel::DrawArea(wxWindowDC& dc)
{
    (void)dc;
 
    if (!device_) return;
    if (!did_init) DrawingPanelInit();

#if defined(__WXQT__) && defined(__ANDROID__)
    // The overlay SurfaceView is created before GameArea lays the panel out, so
    // glue it to the panel rect as soon as that rect is real (and whenever it
    // changes without an OnSize reaching us).
    const wxSize panel_size = GetClientSize();
    if (panel_size != android_overlay_size_ &&
        panel_size.GetWidth() > 1 && panel_size.GetHeight() > 1) {
        android_overlay_size_ = panel_size;
        SyncAndroidOverlayGeometry();
    }

    // That resize lands on the Android UI thread, so the surface follows a few
    // frames later; rebuild the swapchain whenever the surface no longer matches
    // it instead of waiting for a VK_ERROR_OUT_OF_DATE_KHR that a driver may not
    // report. Also covers the tiny surface the constructor starts out with.
    {
        VkSurfaceCapabilitiesKHR caps{};
        if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_device_, surface_,
                                                      &caps) == VK_SUCCESS &&
            caps.currentExtent.width != UINT32_MAX &&
            (caps.currentExtent.width  != swapchain_extent_.width ||
             caps.currentExtent.height != swapchain_extent_.height)) {
            if (caps.currentExtent.width == 0 || caps.currentExtent.height == 0)
                return;  // surface not presentable yet
            if (!RecreateSwapchain())
                return;
        }
    }
#endif

    vkWaitForFences(device_, 1, &in_flight_fence_[current_frame_], VK_TRUE, UINT64_MAX);
 
    uint32_t image_index = 0;
    VkResult res = vkAcquireNextImageKHR(device_, swapchain_, UINT64_MAX,
                                          image_available_sem_[current_frame_],
                                          VK_NULL_HANDLE, &image_index);
 
    if (res == VK_ERROR_OUT_OF_DATE_KHR) {
        RecreateSwapchain();
        return;
    }
    if (res != VK_SUCCESS && res != VK_SUBOPTIMAL_KHR) {
        wxLogError(_("Failed to acquire swapchain image: %d"), (int)res);
        return;
    }
 
    vkResetFences(device_, 1, &in_flight_fence_[current_frame_]);
 
    VkCommandBuffer cmd = cmd_buffers_[current_frame_];
    vkResetCommandBuffer(cmd, 0);
 
    VkCommandBufferBeginInfo begin_ci{};
    begin_ci.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin_ci.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &begin_ci);
 
    // ── No data: clear to black and fall through to submit ────────────────────
    if (!todraw) {
        VkClearColorValue clear_val = { {0.f, 0.f, 0.f, 1.f} };
 
        VkImageMemoryBarrier to_clear{};
        to_clear.sType            = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        to_clear.oldLayout        = VK_IMAGE_LAYOUT_UNDEFINED;
        to_clear.newLayout        = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        to_clear.image            = swapchain_images_[image_index];
        to_clear.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        to_clear.dstAccessMask    = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &to_clear);
 
        VkImageSubresourceRange sub_range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd, swapchain_images_[image_index],
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             &clear_val, 1, &sub_range);
 
        VkImageMemoryBarrier to_present = to_clear;
        to_present.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        to_present.newLayout     = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        to_present.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        to_present.dstAccessMask = 0;
        vkCmdPipelineBarrier(cmd,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
            0, 0, nullptr, 0, nullptr, 1, &to_present);
 
    } else {
        // ── Pixel data present: upload and draw ───────────────────────────────
        // HDR uploads 10-bit BT.2020 PQ to match the HDR10 swapchain, or scRGB
        // half floats to match the macOS float one. Only the 32-bit source path
        // feeds the encoder.
        const bool hdr = HdrActive() && swapchain_is_hdr_ &&
                         !out_8 && !out_16 && !out_24;
        VkFormat vk_fmt = hdr && swapchain_hdr_scrgb_ ? VK_FORMAT_R16G16B16A16_SFLOAT
                        : hdr     ? VK_FORMAT_A2B10G10R10_UNORM_PACK32
                        : out_16  ? VK_FORMAT_R5G6B5_UNORM_PACK16
                                  : VK_FORMAT_B8G8R8A8_UNORM;
 
        int scaled_width  = (int)std::ceil(width  * scale);
        int scaled_height = (int)std::ceil(height * scale);
 
        if (!tex_image_ ||
            (int)texture_width_  != scaled_width  ||
            (int)texture_height_ != scaled_height ||
            tex_format_          != vk_fmt) {
            if (!CreateTexture((uint32_t)scaled_width, (uint32_t)scaled_height, vk_fmt)) {
                vkEndCommandBuffer(cmd);
                return;
            }
        }
 
        int inrb         = out_8 ? 4 : out_16 ? 2 : out_24 ? 0 : 1;
        int scaled_border = (int)std::ceil(inrb * scale);
 
        int src_pitch = 0;
        if      (out_8)  src_pitch = (scaled_width + scaled_border) * 1;
        else if (out_16) src_pitch = (scaled_width + scaled_border) * 2;
        else if (out_24) src_pitch = scaled_width * 3;
        else             src_pitch = (scaled_width + scaled_border) * 4;
 
        const uint8_t* src = todraw;

        const hdr::Encoding hdr_encoding =
            swapchain_hdr_scrgb_ ? hdr::Encoding::kScRGBFp16 : hdr::Encoding::kPQ10;
        const bool gpu_hdr = hdr && PrepareHdrEncode(hdr_encoding,
            (VkDeviceSize)scaled_width * scaled_height * hdr::BytesPerPixel(hdr_encoding),
            current_frame_);

        // This frame's own staging buffer: the fence waited for above was the
        // last frame to use it.
        void* mapped = nullptr;
        vkMapMemory(device_, staging_memory_[current_frame_], 0, staging_size_, 0, &mapped);
        uint8_t* stg = static_cast<uint8_t*>(mapped);

        if (gpu_hdr) {
            // The frame as it is, without the border, for the encoder's shader.
            const uint8_t* sr = src + src_pitch;
            for (int y = 0; y < scaled_height; ++y, sr += src_pitch)
                std::memcpy(stg + (size_t)y * scaled_width * 4, sr, (size_t)scaled_width * 4);
        } else if (hdr) {
            // Skip the top border row, then encode the scaled region directly
            // into the staging buffer: A2B10G10R10 PQ (4 bytes/pixel) or scRGB
            // RGBA half floats (8).
            const uint8_t* tex_ptr = src + src_pitch;
            if (swapchain_hdr_scrgb_)
                hdr::EncodeScRGBFp16(tex_ptr, src_pitch, scaled_width, scaled_height,
                                     reinterpret_cast<uint16_t*>(stg), scaled_width * 8);
            else
                hdr::EncodePQ10(tex_ptr, src_pitch, scaled_width, scaled_height,
                                reinterpret_cast<uint32_t*>(stg), scaled_width * 4);
        } else if (out_8) {
            src += src_pitch;
            for (int y = 0; y < scaled_height; ++y) {
                const uint8_t* sr = src;
                uint8_t*       dr = stg + y * scaled_width * 4;
                for (int x = 0; x < scaled_width; ++x, ++sr, dr += 4) {
                    uint8_t p = *sr;
                    if (p == 0xff) {
                        dr[0] = dr[1] = dr[2] = 0xff;
                    } else {
                        dr[0] = (p & 0x3)        << 6;
                        dr[1] = ((p >> 2) & 0x7) << 5;
                        dr[2] = ((p >> 5) & 0x7) << 5;
                    }
                    dr[3] = 0xFF;
                }
                src += src_pitch;
            }
        } else if (out_16) {
            const uint16_t* src16 = (const uint16_t*)src + src_pitch / 2;
            for (int y = 0; y < scaled_height; ++y) {
                const uint16_t* sr = src16;
                uint16_t*       dr = (uint16_t*)(stg + y * scaled_width * 2);
                for (int x = 0; x < scaled_width; ++x, ++sr, ++dr) {
                    uint16_t px = *sr;
                    uint8_t r5 = (px >> 10) & 0x1f;
                    uint8_t g5 = (px >>  5) & 0x1f;
                    uint8_t b5 = (px >>  0) & 0x1f;
                    uint8_t g6 = (g5 << 1) | (g5 >> 4);
                    *dr = (uint16_t)((r5 << 11) | (g6 << 5) | b5);
                }
                src16 += src_pitch / 2;
            }
        } else if (out_24) {
            src += scaled_width * 3;
            for (int y = 0; y < scaled_height; ++y) {
                const uint8_t* sr = src;
                uint8_t*       dr = stg + y * scaled_width * 4;
                for (int x = 0; x < scaled_width; ++x, sr += 3, dr += 4) {
                    dr[0] = sr[2];
                    dr[1] = sr[1];
                    dr[2] = sr[0];
                    dr[3] = 0xFF;
                }
                src += src_pitch;
            }
        } else {
            src += src_pitch;
            for (int y = 0; y < scaled_height; ++y) {
                const uint8_t* sr = src;
                uint8_t*       dr = stg + y * scaled_width * 4;
                for (int x = 0; x < scaled_width; ++x, sr += 4, dr += 4) {
                    dr[0] = sr[2];
                    dr[1] = sr[1];
                    dr[2] = sr[0];
                    dr[3] = sr[3];
                }
                src += src_pitch;
            }
        }
 
        vkUnmapMemory(device_, staging_memory_[current_frame_]);

        VkBuffer copy_src = staging_buffer_[current_frame_];
        if (gpu_hdr) {
            // The last frame's copy out of the encoder's buffer finishes before the
            // shader writes this one, and the shader before the copy reads it.
            VkBufferMemoryBarrier out_barrier{};
            out_barrier.sType               = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
            out_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            out_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            out_barrier.buffer              = hdr_out_buffer_;
            out_barrier.size                = VK_WHOLE_SIZE;
            out_barrier.srcAccessMask       = VK_ACCESS_TRANSFER_READ_BIT;
            out_barrier.dstAccessMask       = VK_ACCESS_SHADER_WRITE_BIT;
            vkCmdPipelineBarrier(cmd,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                0, 0, nullptr, 1, &out_barrier, 0, nullptr);

            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, hdr_pipeline_);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
                                    hdr_pipeline_layout_, 0, 1, &hdr_set_[current_frame_],
                                    0, nullptr);
            const uint32_t push[3] = {
                (uint32_t)scaled_width, (uint32_t)scaled_height,
                hdr_encoding == hdr::Encoding::kPQ10 ? 1u : 0u,
            };
            vkCmdPushConstants(cmd, hdr_pipeline_layout_, VK_SHADER_STAGE_COMPUTE_BIT,
                               0, sizeof(push), push);
            vkCmdDispatch(cmd, ((uint32_t)scaled_width + 15) / 16,
                          ((uint32_t)scaled_height + 15) / 16, 1);

            out_barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            out_barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            vkCmdPipelineBarrier(cmd,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                0, 0, nullptr, 1, &out_barrier, 0, nullptr);
            copy_src = hdr_out_buffer_;
        }
 
        VkImageMemoryBarrier to_dst{};
        to_dst.sType            = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        to_dst.oldLayout        = VK_IMAGE_LAYOUT_UNDEFINED;
        to_dst.newLayout        = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        to_dst.image            = tex_image_;
        to_dst.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        to_dst.dstAccessMask    = VK_ACCESS_TRANSFER_WRITE_BIT;
        // From the fragment shader: the frame before may still be sampling the
        // texture this copy overwrites.
        vkCmdPipelineBarrier(cmd,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &to_dst);
 
        VkBufferImageCopy copy{};
        copy.bufferRowLength  = texture_width_;
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent      = {texture_width_, texture_height_, 1};
        vkCmdCopyBufferToImage(cmd, copy_src, tex_image_,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
 
        VkImageMemoryBarrier to_read{};
        to_read.sType            = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        to_read.oldLayout        = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        to_read.newLayout        = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        to_read.image            = tex_image_;
        to_read.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        to_read.srcAccessMask    = VK_ACCESS_TRANSFER_WRITE_BIT;
        to_read.dstAccessMask    = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &to_read);

        // Overlay upload has to happen outside the render pass too.
        bool draw_overlay = false;
#if defined(__WXQT__) && defined(__ANDROID__)
        draw_overlay = UpdateOverlayTexture(cmd);
#endif

        VkClearValue clear_val{};
        clear_val.color = {{0.f, 0.f, 0.f, 1.f}};
 
        VkRenderPassBeginInfo rp_begin{};
        rp_begin.sType           = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        rp_begin.renderPass      = render_pass_;
        rp_begin.framebuffer     = framebuffers_[image_index];
        rp_begin.renderArea      = {{0, 0}, swapchain_extent_};
        rp_begin.clearValueCount = 1;
        rp_begin.pClearValues    = &clear_val;
 
        vkCmdBeginRenderPass(cmd, &rp_begin, VK_SUBPASS_CONTENTS_INLINE);
 
        VkViewport viewport{};
        viewport.width    = (float)swapchain_extent_.width;
        viewport.height   = (float)swapchain_extent_.height;
        viewport.minDepth = 0.f;
        viewport.maxDepth = 1.f;
        vkCmdSetViewport(cmd, 0, 1, &viewport);
 
        VkRect2D scissor{};
        scissor.extent = swapchain_extent_;
        vkCmdSetScissor(cmd, 0, 1, &scissor);
 
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                pipeline_layout_, 0, 1, &desc_set_, 0, nullptr);
 
        // Letterboxing is computed in on-screen space, like the GLES renderer
        // (widgets/android-gl.cpp).
        int client_w = 0, client_h = 0;
        GetClientSize(&client_w, &client_h);
        float win_w = (float)client_w;
        float win_h = (float)client_h;

#if defined(__WXQT__) && defined(__ANDROID__)
        // Overlay crop: how much of the panel the surface actually covers, in
        // 0..1 of the on-screen controller texture. 1,1 unless the surface was
        // clipped (see below).
        float osc_u1 = 1.f, osc_v1 = 1.f;

        // The panel widget can be larger than the visible drawing area -- Qt's
        // window overhangs the Android content view below the action bar -- and
        // the SurfaceView is clamped to that area, so the surface, not the panel,
        // is what the picture has to fit. Take the extent as display-oriented,
        // flipping it when the driver reports pre-rotated extents (they differ).
        {
            float surf_w = (float)swapchain_extent_.width;
            float surf_h = (float)swapchain_extent_.height;
            if ((win_w >= win_h) != (surf_w >= surf_h))
                std::swap(surf_w, surf_h);

            // The overlay texture is rendered at device resolution from the
            // controller widget, which is itself clamped to the visible area, so
            // this normally resolves to the whole texture. It only crops if the
            // widget still ends up larger than the surface.
            if (osc_width_ >= 1 && osc_height_ >= 1) {
                osc_u1 = std::min(1.f, surf_w / (float)osc_width_);
                osc_v1 = std::min(1.f, surf_h / (float)osc_height_);
            }

            win_w = surf_w;
            win_h = surf_h;
        }
#endif
        if (win_w < 1.f || win_h < 1.f) {  // not laid out yet
            win_w = (float)swapchain_extent_.width;
            win_h = (float)swapchain_extent_.height;
        }

        float dst_x0 = -1.f, dst_y0 = -1.f, dst_x1 = 1.f, dst_y1 = 1.f;

        // Android always letterboxes here: GameArea hands the panel the whole
        // game area (the retain_aspect override in GameArea::OnIdle) and the GLES
        // panel keeps the aspect internally too, so kDispStretch has no say on
        // that platform.
#if defined(__ANDROID__)
        const bool keep_aspect = true;
#else
        const bool keep_aspect = OPTION(kDispStretch);
#endif
        if (keep_aspect) {
            float tex_aspect = (float)scaled_width  / (float)scaled_height;
            float win_aspect = win_w / win_h;
            if (win_aspect > tex_aspect) {
                float ndc_w = tex_aspect / win_aspect;
                dst_x0 = -ndc_w;
                dst_x1 =  ndc_w;
            } else {
                float ndc_h = win_aspect / tex_aspect;
                dst_y0 = -ndc_h;
                dst_y1 =  ndc_h;
            }
        }
 
        float rot[4];
        PreTransformMatrix(rot);

        float pc[12] = { 0.f, 0.f, 1.f, 1.f,
                         dst_x0, dst_y0, dst_x1, dst_y1,
                         rot[0], rot[1], rot[2], rot[3] };
        vkCmdPushConstants(cmd, pipeline_layout_,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(pc), pc);

        vkCmdDraw(cmd, 4, 1, 0, 0);

        // The on-screen controller covers the whole panel and is blended over the
        // frame, letterbox bars included -- same as the widget would look if it
        // were visible above this surface.
        if (draw_overlay) {
#if defined(__WXQT__) && defined(__ANDROID__)
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, osc_pipeline_);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    pipeline_layout_, 0, 1, &osc_desc_set_, 0, nullptr);
            // Sampling only the covered part of the overlay keeps the controls
            // where the widget itself puts them, so touches still line up.
            float osc_pc[12] = { 0.f, 0.f, osc_u1, osc_v1,
                                 -1.f, -1.f, 1.f, 1.f,
                                 rot[0], rot[1], rot[2], rot[3] };
            vkCmdPushConstants(cmd, pipeline_layout_,
                               VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                               0, sizeof(osc_pc), osc_pc);
            vkCmdDraw(cmd, 4, 1, 0, 0);
#endif
        }

        vkCmdEndRenderPass(cmd);
    }
 
    vkEndCommandBuffer(cmd);
 
    // ── Submit ─────────────────────────────────────────────────────────────────
    // Declared here (after all branches) so no goto/jump crosses the initialiser.
    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
 
    VkSubmitInfo submit{};
    submit.sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.waitSemaphoreCount   = 1;
    submit.pWaitSemaphores      = &image_available_sem_[current_frame_];
    submit.pWaitDstStageMask    = &wait_stage;
    submit.commandBufferCount   = 1;
    submit.pCommandBuffers      = &cmd;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores    = &render_finished_sem_[current_frame_];
 
    {
        std::lock_guard<std::mutex> queue_lock(*queue_mutex_);
        vkQueueSubmit(graphics_queue_, 1, &submit, in_flight_fence_[current_frame_]);
    }
 
    // ── Present ────────────────────────────────────────────────────────────────
    VkPresentInfoKHR present_info{};
    present_info.sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    present_info.waitSemaphoreCount = 1;
    present_info.pWaitSemaphores    = &render_finished_sem_[current_frame_];
    present_info.swapchainCount     = 1;
    present_info.pSwapchains        = &swapchain_;
    present_info.pImageIndices      = &image_index;
 
    {
        std::lock_guard<std::mutex> queue_lock(*queue_mutex_);
        res = vkQueuePresentKHR(present_queue_, &present_info);
    }
    if (res == VK_ERROR_OUT_OF_DATE_KHR || res == VK_SUBOPTIMAL_KHR)
        RecreateSwapchain();
    else if (res != VK_SUCCESS)
        wxLogError(_("Failed to present swapchain image: %d"), (int)res);
 
    current_frame_ = (current_frame_ + 1) % MAX_FRAMES_IN_FLIGHT;
}

#endif // !defined(NO_VULKAN)

// ============================================================================
// HDR / deep-color availability detection (startup probe).
// ============================================================================

// The DXGI 1.6 output-desc / DisplayConfig advanced-color APIs used below only
// exist on modern Windows SDKs and are not present in the WINXP (WINVER 0x0501)
// mingw32 toolchain, so the whole probe is compiled out there -- the callers
// fall back to "no HDR" stubs. Include the headers directly (rather than relying
// on the D3D11/D3D12 panels having pulled them in) so the probe works even when
// both D3D backends are disabled.
#if defined(__WXMSW__) && !defined(WINXP)
#include <dxgi1_6.h>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;

// True if any DXGI output is currently in HDR10 (ST.2084 BT.2020) mode.
static bool VbamProbeWindowsHdr() {
    bool hdr = false;

    // Resolve CreateDXGIFactory1 dynamically so we don't add a static
    // dxgi.lib link dependency (matching the D3D12 init path).
    typedef HRESULT(WINAPI* LPFNCreateDXGIFactory1)(REFIID, void**);
    HMODULE hDXGI = LoadLibrary(TEXT("dxgi.dll"));
    if (!hDXGI)
        return false;
    auto CreateFactory1 = reinterpret_cast<LPFNCreateDXGIFactory1>(
        reinterpret_cast<void*>(GetProcAddress(hDXGI, "CreateDXGIFactory1")));
    if (!CreateFactory1) {
        FreeLibrary(hDXGI);
        return false;
    }

    // All DXGI COM objects must be released before FreeLibrary, since their
    // vtables live inside dxgi.dll. Keep them in an inner scope.
    {
        ComPtr<IDXGIFactory1> factory;
        if (SUCCEEDED(CreateFactory1(IID_PPV_ARGS(&factory)))) {
            ComPtr<IDXGIAdapter1> adapter;
            for (UINT a = 0; !hdr && factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a) {
                ComPtr<IDXGIOutput> output;
                for (UINT o = 0; !hdr && adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; ++o) {
                    ComPtr<IDXGIOutput6> output6;
                    if (SUCCEEDED(output.As(&output6))) {
                        DXGI_OUTPUT_DESC1 desc{};
                        if (SUCCEEDED(output6->GetDesc1(&desc)) &&
                            desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)
                            hdr = true;
                    }
                    output.Reset();
                }
                adapter.Reset();
            }
        }
    }

    FreeLibrary(hDXGI);
    return hdr;
}

// The peak luminance (nits) of an HDR-enabled output, from DXGI. Windows PQ is
// absolute-nits, so this is the display peak directly (no reference-white
// scaling, unlike macOS EDR).
//
// Mirrors the macOS EDR probe (VbamMacosMaxEdrHeadroom): the outputs the
// emulator window is currently on, so a multi-monitor setup reports the panels
// actually showing the game rather than whichever attached panel is brightest.
// Falls back to the max over all outputs in HDR mode when the window is not up
// yet or is not on an HDR output. 0 when no output is in HDR mode (G2084
// colorspace) -- callers then keep the fixed default.
//
// The HDR luminance range DXGI reports for the monitors the window is on: the
// peak in whole nits, which caps what we encode, and MinLuminance -- the display's
// black floor, fractional, which anchors the dark end of the transfer.
struct VbamWindowsHdrLuminance {
    uint32_t peak_nits = 0;
    float    min_nits  = 0.0f;
    bool     found     = false;
    bool     all_hdr   = false;  // every monitor the window is on is in HDR mode
    int      monitors  = 0;      // how many it is on; 0 before the window exists
};

static BOOL CALLBACK VbamCollectMonitor(HMONITOR monitor, HDC, LPRECT, LPARAM data) {
    reinterpret_cast<std::vector<HMONITOR>*>(data)->push_back(monitor);
    return TRUE;
}

// The monitors the emulator's window shows on: every one its client area
// overlaps, so a window spanning two gets both. The client area rather than the
// window rect, whose invisible resize borders reach a few pixels onto the next
// monitor. The nearest monitor when minimized; empty before the frame exists.
static std::vector<HMONITOR> VbamWindowMonitors() {
    std::vector<HMONITOR> monitors;
    if (!wxGetApp().frame)
        return monitors;
    HWND hwnd = reinterpret_cast<HWND>(wxGetApp().frame->GetHWND());
    if (!hwnd)
        return monitors;
    RECT client;
    if (!IsIconic(hwnd) && GetClientRect(hwnd, &client)) {
        MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&client), 2);
        EnumDisplayMonitors(nullptr, &client, VbamCollectMonitor,
                            reinterpret_cast<LPARAM>(&monitors));
    }
    if (monitors.empty())
        monitors.push_back(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST));
    return monitors;
}

// The range of the monitors the emulator's window is on -- the lowest peak and
// the highest floor where it spans several, so nothing is encoded that one of
// them cannot show -- falling back to the brightest HDR output when the window
// is on none or does not exist yet. Both ends come from the same outputs, so a
// multi-monitor setup never pairs one display's peak with an unrelated floor.
static VbamWindowsHdrLuminance VbamWindowsDisplayLuminance() {
    const std::vector<HMONITOR> monitors = VbamWindowMonitors();
    std::vector<bool> monitor_hdr(monitors.size(), false);

    VbamWindowsHdrLuminance any;     // brightest HDR output (fallback)
    VbamWindowsHdrLuminance window;  // the HDR outputs the window is on
    window.monitors = static_cast<int>(monitors.size());

    typedef HRESULT(WINAPI* LPFNCreateDXGIFactory1)(REFIID, void**);
    HMODULE hDXGI = LoadLibrary(TEXT("dxgi.dll"));
    if (!hDXGI)
        return any;
    auto CreateFactory1 = reinterpret_cast<LPFNCreateDXGIFactory1>(
        reinterpret_cast<void*>(GetProcAddress(hDXGI, "CreateDXGIFactory1")));
    if (!CreateFactory1) {
        FreeLibrary(hDXGI);
        return any;
    }

    {
        ComPtr<IDXGIFactory1> factory;
        if (SUCCEEDED(CreateFactory1(IID_PPV_ARGS(&factory)))) {
            ComPtr<IDXGIAdapter1> adapter;
            for (UINT a = 0; factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a) {
                ComPtr<IDXGIOutput> output;
                for (UINT o = 0; adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; ++o) {
                    ComPtr<IDXGIOutput6> output6;
                    DXGI_OUTPUT_DESC1 desc{};
                    if (SUCCEEDED(output.As(&output6)) && SUCCEEDED(output6->GetDesc1(&desc)) &&
                        desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) {
                        VbamWindowsHdrLuminance lum;
                        lum.peak_nits = static_cast<uint32_t>(desc.MaxLuminance + 0.5f);
                        lum.min_nits  = desc.MinLuminance > 0.0f ? desc.MinLuminance : 0.0f;
                        lum.found     = true;
                        if (lum.peak_nits > any.peak_nits)
                            any = lum;
                        for (size_t i = 0; i < monitors.size(); ++i) {
                            if (desc.Monitor != monitors[i])
                                continue;
                            monitor_hdr[i] = true;
                            window.peak_nits = window.found
                                                   ? std::min(window.peak_nits, lum.peak_nits)
                                                   : lum.peak_nits;
                            window.min_nits = std::max(window.min_nits, lum.min_nits);
                            window.found = true;
                        }
                    }
                    output.Reset();
                }
                adapter.Reset();
            }
        }
    }

    FreeLibrary(hDXGI);
    window.all_hdr = !monitors.empty() &&
                     std::find(monitor_hdr.begin(), monitor_hdr.end(), false) == monitor_hdr.end();
    VbamWindowsHdrLuminance result = window.found ? window : any;
    result.all_hdr = window.all_hdr;
    result.monitors = window.monitors;
    return result;
}

static uint32_t VbamWindowsDisplayPeakNits() {
    return VbamWindowsDisplayLuminance().peak_nits;
}

static float VbamWindowsDisplayMinNits() {
    return VbamWindowsDisplayLuminance().min_nits;
}

// True if the current display *supports* HDR but the user has it turned off in
// Windows display settings, as opposed to a display with no HDR support at all.
// VbamProbeWindowsHdr() (the DXGI G2084 colorspace check) returns false for both
// cases, so it cannot tell them apart; this uses the DisplayConfig advanced-
// color API, which reports "supported" and "enabled" separately. Queried live
// (not cached at startup) so toggling Windows HDR while the app runs is seen
// when the dialog reopens.
static bool VbamWindowsHdrSupportedButOff() {
    UINT32 num_paths = 0, num_modes = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &num_paths,
                                    &num_modes) != ERROR_SUCCESS)
        return false;

    std::vector<DISPLAYCONFIG_PATH_INFO> paths(num_paths);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(num_modes);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &num_paths, paths.data(),
                           &num_modes, modes.data(), nullptr) != ERROR_SUCCESS)
        return false;

    for (UINT32 i = 0; i < num_paths; ++i) {
        DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO aci = {};
        aci.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO;
        aci.header.size = sizeof(aci);
        aci.header.adapterId = paths[i].targetInfo.adapterId;
        aci.header.id = paths[i].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&aci.header) != ERROR_SUCCESS)
            continue;
        // advancedColorSupported: the panel/link can do HDR (BT.2020 PQ).
        // advancedColorEnabled:   it is currently in HDR mode.
        // Supported but not enabled => HDR is present but switched off.
        if (aci.advancedColorSupported && !aci.advancedColorEnabled)
            return true;
    }
    return false;
}

// True if the machine has a real hardware GPU capable of accelerated rendering.
// Detected by DXGI adapter enumeration: a box whose only adapters are
// Microsoft's software ones -- the "Basic Render Driver" / WARP and the "Basic
// Display Adapter" -- has no usable GPU. Those all report Microsoft's vendor id
// 0x1414, and/or the SOFTWARE flag, and/or a "Basic" description; a real GPU
// reports its own vendor (0x10DE/0x1002/0x8086/...).
//
// We must NOT probe by creating a D3D11 device: on such a box
// D3D11CreateDevice(D3D_DRIVER_TYPE_HARDWARE) *succeeds* at feature level 11_1
// via a WARP-backed device, so it cannot tell a real GPU from the software
// fallback. (Verified on the Microsoft Basic Display Adapter, which enumerates
// two 0x1414 "Basic Render Driver" adapters -- one without the SOFTWARE flag.)
// A GPU render method's flip-model present then white-screens and hangs there,
// so callers route to the plain-wx Simple path instead. Fails open (returns
// true) if DXGI can't be queried. Cached -- GPU presence does not change during
// a run and this is consulted on every panel (re)creation.
bool VbamWindowsHasHardwareGpu() {
    static const bool has_hw = [] () -> bool {
        typedef HRESULT(WINAPI* LPFNCreateDXGIFactory1)(REFIID, void**);
        HMODULE hDXGI = LoadLibrary(TEXT("dxgi.dll"));
        if (!hDXGI)
            return true;
        auto CreateFactory1 = reinterpret_cast<LPFNCreateDXGIFactory1>(
            reinterpret_cast<void*>(GetProcAddress(hDXGI, "CreateDXGIFactory1")));
        if (!CreateFactory1) {
            FreeLibrary(hDXGI);
            return true;
        }
        bool found_hw = true;  // fail open unless we enumerate and find none
        // COM objects must be released before FreeLibrary (their vtables live in
        // dxgi.dll), so keep them in an inner scope.
        {
            ComPtr<IDXGIFactory1> factory;
            if (SUCCEEDED(CreateFactory1(IID_PPV_ARGS(&factory)))) {
                found_hw = false;
                ComPtr<IDXGIAdapter1> adapter;
                for (UINT a = 0; !found_hw &&
                     factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a) {
                    DXGI_ADAPTER_DESC1 desc{};
                    if (SUCCEEDED(adapter->GetDesc1(&desc))) {
                        // Microsoft's software adapters: WARP / Basic Render
                        // Driver (SOFTWARE flag) and the Basic Display Adapter --
                        // all carry vendor id 0x1414 and/or a "Basic" description.
                        const bool is_basic =
                            (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) ||
                            desc.VendorId == 0x1414 ||
                            wcsstr(desc.Description, L"Basic") != nullptr;
                        if (!is_basic)
                            found_hw = true;
                    }
                    adapter.Reset();
                }
            }
        }
        FreeLibrary(hDXGI);
        return found_hw;
    }();
    return has_hw;
}
#endif

#if defined(__WXMSW__)
#if defined(WINXP)
// DXGI adapter enumeration isn't available on the WINXP toolchain; assume a GPU
// is present (D3D9/software works there, and Direct3D 12 isn't built for XP).
bool VbamWindowsHasHardwareGpu() { return true; }
#endif

// True on Windows 10 or newer (where Direct3D 12 is available). Uses
// RtlGetVersion (ntdll) rather than GetVersionEx / the VersionHelpers macros,
// which lie for an unmanifested process and cap the reported version at
// Windows 8. RtlGetVersion always returns the true OS version.
bool VbamWindowsIsWin10OrGreater() {
    HMODULE hNtdll = GetModuleHandle(TEXT("ntdll.dll"));
    if (!hNtdll)
        return false;
    typedef LONG(WINAPI* LPFNRtlGetVersion)(OSVERSIONINFOW*);
    auto RtlGetVersionFn = reinterpret_cast<LPFNRtlGetVersion>(
        reinterpret_cast<void*>(GetProcAddress(hNtdll, "RtlGetVersion")));
    if (!RtlGetVersionFn)
        return false;
    OSVERSIONINFOW info{};
    info.dwOSVersionInfoSize = sizeof(info);
    if (RtlGetVersionFn(&info) != 0)  // STATUS_SUCCESS
        return false;
    return info.dwMajorVersion >= 10;
}
#endif  // defined(__WXMSW__)

#if defined(__WXMAC__)
// Defined in macsupport.mm.
extern bool VbamProbeMacosHdr();
extern bool VbamMacosHdrSupportedButOff();
extern double VbamMacosMaxEdrHeadroom();
extern double VbamMacosDisplayFloorRatio();
extern bool VbamMacosWindowOnEdrScreens(int* count);
#endif

#if defined(__WXGTK__)
#ifndef NO_OGL
// True if a 10-bit (deep color) RGBA GLX framebuffer config exists on X11.
static bool VbamProbeX11DeepColor() {
    Display* dpy = GDK_DISPLAY_XDISPLAY(gdk_display_get_default());
    if (!dpy)
        return false;
    int attribs[] = {
        GLX_RENDER_TYPE, GLX_RGBA_BIT,
        GLX_RED_SIZE,   10,
        GLX_GREEN_SIZE, 10,
        GLX_BLUE_SIZE,  10,
        None
    };
    int n = 0;
    GLXFBConfig* cfgs = glXChooseFBConfig(dpy, DefaultScreen(dpy), attribs, &n);
    if (cfgs)
        XFree(cfgs);
    return n > 0;
}
#endif  // !NO_OGL

#if !defined(NO_VULKAN) && !defined(NO_WAYLAND)
// True if a Wayland Vulkan surface advertises an HDR10 ST.2084 / A2B10G10R10
// format -- i.e. the compositor/display can present HDR right now.
static bool VbamProbeWaylandVulkanHdr() {
    if (!VbamVulkanBootstrap())
        return false;  // no Vulkan loader -> no Vulkan HDR
    GdkDisplay* gdk_dpy = gdk_display_get_default();
    if (!GDK_IS_WAYLAND_DISPLAY(gdk_dpy))
        return false;
    struct wl_display* wl_dpy = gdk_wayland_display_get_wl_display(gdk_dpy);
    if (!wl_dpy)
        return false;

    // Bind wl_compositor and create a throwaway surface to query against.
    VbamWlGlobals g;
    struct wl_registry* reg = wl_display_get_registry(wl_dpy);
    wl_registry_add_listener(reg, &kVbamWlRegistryListener, &g);
    wl_display_roundtrip(wl_dpy);
    wl_registry_destroy(reg);
    if (!g.comp) {
        if (g.subcomp) wl_subcompositor_destroy(g.subcomp);
        return false;
    }
    struct wl_surface* surf = wl_compositor_create_surface(g.comp);

    bool hdr = false;
    const char* exts[] = { VK_KHR_SURFACE_EXTENSION_NAME,
                           VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME,
                           VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME };
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = 3;
    ici.ppEnabledExtensionNames = exts;

    VkInstance inst = VK_NULL_HANDLE;
    if (vkCreateInstance(&ici, nullptr, &inst) == VK_SUCCESS) {
        VbamVulkanLoadInstanceFns(inst);
        VkWaylandSurfaceCreateInfoKHR sci{};
        sci.sType = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR;
        sci.display = wl_dpy;
        sci.surface = surf;
        VkSurfaceKHR vksurf = VK_NULL_HANDLE;
        if (vkCreateWaylandSurfaceKHR(inst, &sci, nullptr, &vksurf) == VK_SUCCESS) {
            uint32_t nd = 0;
            vkEnumeratePhysicalDevices(inst, &nd, nullptr);
            std::vector<VkPhysicalDevice> devs(nd);
            vkEnumeratePhysicalDevices(inst, &nd, devs.data());
            for (auto pd : devs) {
                uint32_t nf = 0;
                vkGetPhysicalDeviceSurfaceFormatsKHR(pd, vksurf, &nf, nullptr);
                std::vector<VkSurfaceFormatKHR> fmts(nf);
                vkGetPhysicalDeviceSurfaceFormatsKHR(pd, vksurf, &nf, fmts.data());
                for (auto& f : fmts) {
                    if (f.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 &&
                        f.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT) {
                        hdr = true;
                        break;
                    }
                }
                if (hdr) break;
            }
            vkDestroySurfaceKHR(inst, vksurf, nullptr);
        }
        vkDestroyInstance(inst, nullptr);
    }

    wl_surface_destroy(surf);
    if (g.subcomp) wl_subcompositor_destroy(g.subcomp);
    wl_compositor_destroy(g.comp);
    return hdr;
}
#endif  // Vulkan + Wayland
#endif  // __WXGTK__

// True if a native-Wayland Vulkan renderer can actually run: Vulkan is compiled
// in and an instance with VK_KHR_wayland_surface can be created with at least
// one physical device. Needs no display connection, so it is safe to call from
// main() before the GUI toolkit is up (to choose GDK_BACKEND).
bool VbamVulkanRuntimeUsable() {
#if !defined(NO_VULKAN) && !defined(NO_WAYLAND) && defined(__WXGTK__)
    if (!VbamVulkanBootstrap())
        return false;  // no Vulkan loader
    const char* exts[] = { VK_KHR_SURFACE_EXTENSION_NAME,
                           VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME };
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = 2;
    ici.ppEnabledExtensionNames = exts;

    VkInstance inst = VK_NULL_HANDLE;
    if (vkCreateInstance(&ici, nullptr, &inst) != VK_SUCCESS)
        return false;  // loader/driver missing or no Wayland surface extension
    VbamVulkanLoadInstanceFns(inst);

    uint32_t nd = 0;
    vkEnumeratePhysicalDevices(inst, &nd, nullptr);
    vkDestroyInstance(inst, nullptr);
    return nd > 0;     // a Vulkan-capable GPU is present
#else
    return false;
#endif
}

bool VbamVulkanRuntimeAvailable() {
#if defined(NO_VULKAN)
    return false;
#elif defined(VBAM_VULKAN_DYNAMIC_LOADER)
    // Vulkan is loaded dynamically on Windows/Linux/Android: report it available
    // only if the loader and the global entry points resolve. Cached by
    // VbamVulkanBootstrap.
    return VbamVulkanBootstrap();
#else
    return true;  // linked normally elsewhere (macOS / MoltenVK)
#endif
}

#if defined(__WXGTK__)
// The main frame's GdkWindow, for asking GDK which monitor the window is on; null
// before the frame exists.
static void* VbamMainGdkWindow() {
    if (!wxGetApp().frame || !wxGetApp().frame->GetHandle())
        return nullptr;
    return gtk_widget_get_window(wxGetApp().frame->GetHandle());
}
#endif

namespace hdr {
void DetectAvailability() {
    static bool done = false;
    if (done) return;
    done = true;

    bool hdr_avail = false;
    bool deep10 = false;

#if defined(__WXMSW__) && !defined(WINXP)
    hdr_avail = VbamProbeWindowsHdr();
#elif defined(__WXMAC__)
    hdr_avail = VbamProbeMacosHdr();
#elif defined(__WXGTK__)
    if (IsWayland()) {
#if !defined(NO_VULKAN) && !defined(NO_WAYLAND)
        hdr_avail = VbamProbeWaylandVulkanHdr();
#endif
        // Without Vulkan (not built, no loader or driver), or with a Vulkan WSI
        // offering no HDR10 format, ask the compositor itself: it takes BT.2020
        // PQ surfaces and a monitor is in HDR mode. The Simple (shm), OpenGL and
        // GLES renderers present HDR through that protocol with no Vulkan, and
        // ProbeOutputCapabilities() still brings each up and keeps HDR only if
        // one of them actually presents it.
        if (!hdr_avail)
            hdr_avail = WaylandHdrPqSupported() && WaylandAnyOutputHdr();
        // On KDE, if the display's HDR mode is off the compositor still accepts
        // PQ content (it tone-maps it), so the protocol probe says "available".
        // But there is no real HDR to present, so treat it as unavailable: the
        // dialog hides the HDR checkbox and (uniquely for this case) shows no
        // warning, since the user deliberately turned HDR off in KDE.
        if (KdeHdrDisabled())
            hdr_avail = false;
    } else {
        // X11/Xorg cannot signal HDR per window; only offer 10-bit deep color.
#ifndef NO_OGL
        deep10 = VbamProbeX11DeepColor();
#endif
#if defined(VBAM_ENABLE_GLES)
        // The same through EGL, for the OpenGL ES renderer (and where there is
        // no GLX, as on boards with only OpenGL ES).
        if (!deep10)
            deep10 = VbamGlesX11DeepColor();
#endif
    }
#endif

    hdr::SetAvailability(hdr_avail, deep10);
}

WindowDisplays QueryWindowDisplays() {
    WindowDisplays d;
#if defined(__WXMSW__) && !defined(WINXP)
    const VbamWindowsHdrLuminance lum = VbamWindowsDisplayLuminance();
    d.count = lum.monitors;
    d.all_hdr = lum.all_hdr;
#elif defined(__WXMAC__)
    d.all_hdr = VbamMacosWindowOnEdrScreens(&d.count);
#elif defined(__WXGTK__) && !defined(NO_WAYLAND)
    // X11 cannot present HDR per window, so there is nothing to know there.
    std::vector<WaylandOutputColor> outputs;
    if (IsWayland() && WaylandWindowOutputs(VbamMainGdkWindow(), &outputs)) {
        d.count = static_cast<int>(outputs.size());
        d.all_hdr = std::all_of(outputs.begin(), outputs.end(),
                                [](const WaylandOutputColor& o) { return o.hdr; });
    }
#endif
    d.known = d.count > 0;
    return d;
}

bool WindowsHdrDisabled() {
#if defined(__WXMSW__) && !defined(WINXP)
    return VbamWindowsHdrSupportedButOff();
#else
    return false;
#endif
}

bool MacosHdrDisabled() {
#if defined(__WXMAC__)
    return VbamMacosHdrSupportedButOff();
#else
    return false;
#endif
}

float DisplayMinNits() {
#if defined(__WXMSW__) && !defined(WINXP)
    // DXGI reports MinLuminance in nits already, fractional.
    return VbamWindowsDisplayMinNits();
#elif defined(__WXGTK__)
#if !defined(NO_WAYLAND)
    // Wayland PQ is absolute-nits, so the compositor's per-output minimum is
    // used directly. X11 has no per-window HDR, so it stays 0.
    if (IsWayland())
        return WaylandDisplayMinNits(VbamMainGdkWindow());
#endif
    return 0.0f;
#elif defined(__WXMAC__)
    // EDR is relative, so the EDID's absolute floor is not in our nits. Its
    // ratio to the EDID peak is, applied to the peak in our model (headroom x
    // reference white), from the same screen DisplayPeakNits() reads.
    return static_cast<float>(VbamMacosDisplayFloorRatio() * DisplayPeakNits());
#else
    return 0.0f;
#endif
}

uint32_t DisplayPeakNits() {
#if defined(__WXMAC__)
    // EDR headroom is a multiplier over SDR white; our encoder maps the
    // reference-white setting to 1.0, so the display's usable peak in our model
    // is headroom x reference white. Content above that just clips on EDR.
    const double head = VbamMacosMaxEdrHeadroom();
    if (head > 1.0)
        return static_cast<uint32_t>(
            head * static_cast<double>(OPTION(kDispHDRReferenceWhite)) + 0.5);
    return 0;
#elif defined(__WXMSW__) && !defined(WINXP)
    // PQ is absolute-nits, so the DXGI display peak is used directly.
    return VbamWindowsDisplayPeakNits();
#elif defined(__WXGTK__)
#if !defined(NO_WAYLAND)
    // Wayland PQ is absolute-nits too; query the compositor's per-output max
    // luminance. X11 has no per-window HDR, so it stays 0.
    if (IsWayland())
        return WaylandDisplayPeakNits(VbamMainGdkWindow());
#endif
    return 0;
#else
    return 0;
#endif
}
}  // namespace hdr
