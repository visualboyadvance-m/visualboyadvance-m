#include "wx/config/option.h"

// Helper implementation file to define and compile all of these huge constants
// separately. These should not be updated very often, so having these in a
// separate file improves incremental build time.

#include <algorithm>
#include <limits>
#include <map>

#include <wx/log.h>
#include <wx/translation.h>

#include "core/base/check.h"
#include "core/base/system.h"
#include "core/gb/gbGlobals.h"
#include "core/gba/gbaSound.h"
#include "wx/opts.h"

#define VBAM_OPTION_INTERNAL_INCLUDE
#include "wx/config/internal/option-internal.h"

#include "components/filters_agb/filters_agb.h"
#include "components/filters_cgb/filters_cgb.h"
#undef VBAM_OPTION_INTERNAL_INCLUDE

struct CoreOptions coreOptions;

namespace config {

namespace {

// clang-format off
// These MUST follow the same order as the definitions of the enum.
// Adding an option without adding to this array will result in a compiler
// error since kNbFilters is automatically updated.
static const std::array<wxString, kNbFilters> kFilterStrings = {
    "none",
    "super2xsai",
    "supereagle",
    "pixelate",
    "advmame",
    "bilinearplus",
    "scanlines",
    "tvmode",
    "hq4x",
    "lq2x",
    "simple4x",
    "xbrz2x",
    "xbrz6x",
    "xbrz9x",
    "scalefx3x",
    "scalefx9x",
    "plugin",
};

// These MUST follow the same order as the definitions of the enum.
// Adding an option without adding to this array will result in a compiler
// error since kNbInterframes is automatically updated.
static const std::array<wxString, kNbInterframes> kInterframeStrings = {
    "none",
    "smart",
    "motionblur",
};

// These MUST follow the same order as the definitions of the enum.
// Adding an option without adding to this array will result in a compiler
// error since kNbRenderMethods is automatically updated.
static const std::array<wxString, kNbRenderMethods> kRenderMethodStrings = {
    "simple",
    "opengl",
    "sdl_video",
#if defined(VBAM_ENABLE_GLES)
    "gles",
#endif
#if defined(__WXMSW__)
#if defined(__WXMSW__) && !defined(NO_D3D12)
    "direct3d12",
#endif
#if defined(__WXMSW__) && !defined(NO_D3D)
    "direct3d",
#endif
#elif defined(__WXRETRO68__)
    "quickdraw",
#elif defined(__WXMAC__)
    "quartz2d",
#ifndef NO_METAL
    "metal",
#endif
#endif
#ifndef NO_VULKAN
    "vulkan",
#endif
};

// These MUST follow the same order as the definitions of the enum.
// Adding an option without adding to this array will result in a compiler
// error since kNbColorCorrectionProfiles is automatically updated.
static const std::array<wxString, kNbColorCorrectionProfiles> kColorCorrectionProfileStrings = {
    "srgb",
    "dci",
    "rec2020"
};

// These MUST follow the same order as the definitions of the enum above.
// Adding an option without adding to this array will result in a compiler
// error since kNbAudioApis is automatically updated.
static const std::array<wxString, kNbAudioApis> kAudioApiStrings = {
#if defined(VBAM_ENABLE_OPENAL)
    "openal",
#endif
    "sdl_audio",
#if defined(__WXMSW__)
    "directsound",
#endif
#if defined(VBAM_ENABLE_XAUDIO2)
    "xaudio2",
#endif
#if defined(VBAM_ENABLE_FAUDIO)
    "faudio",
#endif
#if defined(__WXMAC__)
    "coreaudio",
#endif
#if defined(VBAM_ENABLE_AAUDIO)
    "aaudio",
#endif
#if defined(__WXRETRO68__)
    "soundmanager",
#endif
    "null",
};

// These MUST follow the same order as the definitions of the enum above.
// Adding an option without adding to this array will result in a compiler
// error since kNbSoundQualities is automatically updated.
static const std::array<wxString, kNbSoundRate> kAudioRateStrings = {
    "48",
    "44",
    "22",
    "11",
};
// clang-format on

// Builds the "all enum values" string for a given array defined above.
template <std::size_t SIZE>
wxString AllEnumValuesForArray(const std::array<wxString, SIZE>& input) {
    // 15 characters per option is a reasonable higher bound. Probably.
    static constexpr size_t kMaxOptionLength = 15u;

    wxString all_options;
    all_options.reserve(kMaxOptionLength * SIZE);

    std::for_each(input.cbegin(), input.cend(),
                  [&all_options](const auto& elt) {
                      all_options.append(elt);
                      all_options.append('|');
                  });
    // Remove last value
    all_options.RemoveLast(1u);
    return all_options;
}

}  // namespace

// static
std::array<Option, kNbOptions>& Option::All() {
    struct OwnedOptions {
        /// Display
        bool bilinear = false;
        bool sdl_pixel_art = false;
        // First launch runs a runtime probe (GameArea::StepFilterProbe) that
        // measures real frame rate once a ROM loads and picks the best filter,
        // persisting it; this stored default is only the pre-probe placeholder.
        Filter filter = Filter::kXbrz2x;
        wxString filter_plugin = wxEmptyString;
        wxString plugin_dir = wxEmptyString;
        Interframe interframe = Interframe::kNone;
        bool keep_on_top = false;
        int32_t max_threads = 0;

#if defined(__WXMAC__) && !defined(NO_METAL)
        // Metal is the pre-resolution default. load_opts() downgrades this to
        // OpenGL on Intel Macs without an HDR display (it needs NSScreen, which
        // isn't up this early at static-init time); Apple Silicon keeps Metal.
        RenderMethod render_method = RenderMethod::kMetal;
#elif defined(__WXMSW__) && !defined(WINDOWSXP) && !defined(NO_D3D12)
        RenderMethod render_method = RenderMethod::kDirect3d12;
#elif defined(__WXMSW__) && !defined(NO_D3D)
        RenderMethod render_method = RenderMethod::kDirect3d;
#else
        // Linux/BSD and other X11/Wayland platforms. Priority head is Vulkan
        // (then SDL, OpenGL, Simple via the runtime fallback); pick the first
        // that is compiled in for the static default.
#if defined(VBAM_ENABLE_GLES) && defined(__ANDROID__)
        // wxQt/Android: render in-tree via a GLES2 QOpenGLWidget
        // (GLESDrawingPanel). Desktop OpenGL and SDL video don't work there, so
        // GLES is the only accelerated choice; Simple is the fallback.
        RenderMethod render_method = RenderMethod::kGLES;
#elif defined(__WXRETRO68__)
        // Classic Mac OS: straight to QuickDraw, Simple (through wx) the
        // fallback.
        RenderMethod render_method = RenderMethod::kQuickDraw;
#elif defined(__ANDROID__)
        // GLES compiled out: the software Simple renderer is all that is left.
        RenderMethod render_method = RenderMethod::kSimple;
#elif !defined(NO_VULKAN)
        RenderMethod render_method = RenderMethod::kVulkan;
#elif !defined(NO_OGL)
        RenderMethod render_method = RenderMethod::kOpenGL;
#else
        RenderMethod render_method = RenderMethod::kSDL;
#endif
#endif

        ColorCorrectionProfile color_correction_profile = ColorCorrectionProfile::kSRGB;
        // When true (default), the profile auto-follows output: sRGB for SDR,
        // Rec2020 for HDR. Cleared once the user picks a profile explicitly.
        bool color_correction_auto = true;

        // On by default: takes effect only where the display/renderer supports
        // it (gated by DrawingPanelBase::SupportsHdr()); otherwise it stays on
        // but inert and the display dialog shows a "no effect" warning.
        bool hdr = true;
        uint32_t hdr_reference_white = 220;
        // Auto peak: the HDR encoder and the dialog peak slider both cap peak at
        // the display's real peak (hdr::DisplayPeakNits), so defaulting to the
        // slider max resolves to the exact display peak per screen. Safe on every
        // platform whose peak probe is validated to be non-zero whenever HDR is
        // actually live -- macOS (EDR headroom), Windows (DXGI MaxLuminance) and
        // Wayland (compositor max luminance). X11 never presents HDR
        // (HdrAvailable() is false, so the encode is inert and DisplayPeakNits
        // returns 0), so this value stays unused there rather than driving a
        // compositor's phantom 10000-nit range. Linux picks X11 vs Wayland at
        // runtime, so this cannot be a compile-time split anyway.
        uint32_t hdr_peak_brightness = 10000;
        uint32_t hdr_highlight_knee = 50;
        // Shadow contrast as a percentage gamma (100 == 1.0, neutral). Higher
        // deepens blacks/dark shades below the highlight knee. Defaults to a
        // moderately aggressive 1.7 for punchier blacks out of the box.
        uint32_t hdr_shadow_contrast = 170;
        // 10-bit "deep color" SDR for OpenGL on X11 (banding reduction). On by
        // default; reset to off at startup when the X11 visual is unavailable.
        bool deep_color = true;

        double video_scale = 3;
        bool retain_aspect = true;
        bool dlss_nr = false;
        uint32_t dlss_nr_stage = 1;  // dlssnr::Stage: pre-filter, post-filter, at display size
        uint32_t dlss_nr_intensity = 150;
        uint32_t dlss_nr_profile = 0;  // standard, natural, cinematic, neutral, vendor
        uint32_t dlss_nr_max_height = 480;
        bool dlss_nr_history = true;
        bool dlss_nr_adaptive_frame_rate = true;
        bool dlss_nr_compose_scaled = true;
        int32_t dlss_nr_style_index = -1;  // negative keeps the profile's
        double dlss_nr_local_tone = -1.0;  // negative keeps the profile's
        double dlss_nr_local_structure = -1.0;  // negative keeps the profile's
        double dlss_nr_skin_structure = -1.0;  // negative leaves it off
        double dlss_nr_auto_mask = -1.0;  // negative leaves it off
        double dlss_nr_detail_strength = 1.0;
        double dlss_nr_colour_strength = 1.0;
        double dlss_nr_detail_radius = 4.0;
        uint32_t dlss_nr_frame_index = 0;
        wxString dlss_nr_control_mask = wxEmptyString;

        /// GB
        wxString gb_bios = wxEmptyString;
        bool colorizer_hack = false;
        bool gb_lcd_filter = true;
        // Index into GbcFilterVariant.
        uint32_t gb_lcd_filter_variant = 0;
        wxString gbc_bios = wxEmptyString;
        bool print_auto_page = true;
        bool print_screen_cap = false;
        wxString gb_rom_dir = wxEmptyString;
        wxString gbc_rom_dir = wxEmptyString;
        uint32_t gb_lighten = 0;

        /// GBA
        bool gba_lcd_filter = true;
        // Index into GbaFilterVariant.
        uint32_t gba_lcd_filter_variant = 0;
#ifndef NO_LINK
        bool link_auto = false;
        bool link_buttons = false;
        wxString link_buttons_rom;
        wxString link_buttons_rom3;
        wxString link_buttons_rom4;
        bool link_rollback = false;
        bool link_hacks = true;
        bool link_proto = false;
        bool link_no_cartridge = false;
        bool link_upnp = true;
#endif
        wxString gba_rom_dir;
        uint32_t gba_darken = 37;

        /// Core
        bool agb_print = false;
        bool auto_frame_skip = false;
        bool auto_patch = true;
        bool autoload_cheats = false;
        uint32_t capture_format = 0;
        bool disable_status_messages = false;
        uint32_t flash_size = 0;
        int32_t frame_skip = 0;
        bool gdb_break_on_load  = false;
        bool pause_when_inactive = false;
        uint32_t show_speed = 0;
        bool use_bios_file_gb = false;
        bool use_bios_file_gba = false;
        bool use_bios_file_gbc = false;
#if defined(__WXMAC__)
        // On by default on macOS: the compositor shows the newest frame at each
        // refresh whatever this says, so vsync off cannot tear and only trades
        // smooth motion -- a frame dropped or repeated whenever one arrives near
        // a refresh -- for a frame or so of latency.
        bool vsync = true;
#else
        bool vsync = false;
#endif

        /// General
        bool autoload_state = false;
        wxString battery_dir = wxEmptyString;
        bool recent_freeze = false;
        wxString recording_dir = wxEmptyString;
        wxString screenshot_dir = wxEmptyString;
        wxString state_dir = wxEmptyString;
        bool statusbar = true;
        uint32_t ini_version = kIniLatestVersion;

        /// Joypad
        uint32_t default_stick = 1;
        bool sdl_game_controller_mode = true;

        /// Geometry
        bool fullscreen = false;
        bool window_maximized = false;
        uint32_t window_height = 0;
        uint32_t window_width = 0;
        int32_t window_pos_x = -1;
        int32_t window_pos_y = -1;

        /// UI
        bool allow_keyboard_background_input = false;
        bool allow_joystick_background_input = true;

        /// Sound
#if defined(VBAM_ENABLE_AAUDIO)
        AudioApi audio_api = AudioApi::kAAudio;
#elif defined(__WXRETRO68__)
        AudioApi audio_api = AudioApi::kSoundManager;
#elif defined(__WXMAC__) && !defined(NO_COREAUDIO_DEFAULT)
        AudioApi audio_api = AudioApi::kCoreAudio;
#elif defined(__WXMSW__) && !defined(NO_DIRECTAUDIO_DEFAULT)
		AudioApi audio_api = AudioApi::kDirectSound;
#elif defined(VBAM_ENABLE_FAUDIO) && !defined(NO_FAUDIO_DEFAULT)
        AudioApi audio_api = AudioApi::kFAudio;
#elif defined(VBAM_ENABLE_XAUDIO2) && !defined(NO_XAUDIO2_DEFAULT)
        AudioApi audio_api = AudioApi::kXAudio2;
#elif defined(VBAM_ENABLE_OPENAL) && !defined(NO_OPENAL_DEFAULT)
        AudioApi audio_api = AudioApi::kOpenAL;
#else
        AudioApi audio_api = AudioApi::kSDL;
#endif
        wxString audio_dev;
        // Buffer count is latency: each one is a frame of audio, so this is
        // 50ms at 3. Keep it as low as the backend tolerates without crackling
        // rather than padding it for headroom.
        int32_t audio_buffers = 3;
        int32_t gba_sound_filtering = 50;
        bool gb_declicking = true;
        int32_t gb_echo = 20;
        bool gb_effects_config_enabled = false;
        int32_t gb_stereo = 15;
        bool gb_effects_config_surround = false;
        AudioRate sound_quality = AudioRate::k44kHz;
        bool dsound_hw_accel = false;
        bool upmix = false;
        int32_t volume = 100;
        uint32_t bitdepth = 3;
        wxString sdlrenderer = wxString("default");
        int32_t locale = wxLANGUAGE_DEFAULT;
        bool exttrans = false;
    };
    static OwnedOptions g_owned_opts;

    // These MUST follow the same order as the definitions in OptionID.
    // Adding an option without adding to this array will result in a compiler
    // error since kNbOptions is automatically updated.
    // This will be initialized on the first call, in load_opts(), ensuring the
    // translation initialization has already happened.
    // clang-format off
    static std::array<Option, kNbOptions> g_all_opts = {
        /// Display
        Option(OptionID::kDispBilinear, &g_owned_opts.bilinear),
        Option(OptionID::kDispSDLPixelArt, &g_owned_opts.sdl_pixel_art),
        Option(OptionID::kDispFilter, &g_owned_opts.filter),
        Option(OptionID::kDispFilterPlugin, &g_owned_opts.filter_plugin),
        Option(OptionID::kDispDlssNr, &g_owned_opts.dlss_nr),
        Option(OptionID::kDispDlssNrStage, &g_owned_opts.dlss_nr_stage, 0, 2),
        Option(OptionID::kDispDlssNrIntensity, &g_owned_opts.dlss_nr_intensity, 0, 400),
        Option(OptionID::kDispDlssNrProfile, &g_owned_opts.dlss_nr_profile, 0, 4),
        Option(OptionID::kDispDlssNrMaxHeight, &g_owned_opts.dlss_nr_max_height, 128, 2160),
        Option(OptionID::kDispDlssNrHistory, &g_owned_opts.dlss_nr_history),
        Option(OptionID::kDispDlssNrAdaptiveFrameRate, &g_owned_opts.dlss_nr_adaptive_frame_rate),
        Option(OptionID::kDispDlssNrComposeScaled, &g_owned_opts.dlss_nr_compose_scaled),
        Option(OptionID::kDispDlssNrStyleIndex, &g_owned_opts.dlss_nr_style_index, -1, 127),
        Option(OptionID::kDispDlssNrLocalTone, &g_owned_opts.dlss_nr_local_tone, -1, 4),
        Option(OptionID::kDispDlssNrLocalStructure, &g_owned_opts.dlss_nr_local_structure, -1, 4),
        Option(OptionID::kDispDlssNrSkinStructure, &g_owned_opts.dlss_nr_skin_structure, -1, 4),
        Option(OptionID::kDispDlssNrAutoMask, &g_owned_opts.dlss_nr_auto_mask, -1, 4),
        Option(OptionID::kDispDlssNrDetailStrength, &g_owned_opts.dlss_nr_detail_strength, 0, 4),
        Option(OptionID::kDispDlssNrColourStrength, &g_owned_opts.dlss_nr_colour_strength, 0, 4),
        Option(OptionID::kDispDlssNrDetailRadius, &g_owned_opts.dlss_nr_detail_radius, 0.1, 32),
        Option(OptionID::kDispDlssNrFrameIndex, &g_owned_opts.dlss_nr_frame_index, 0, 1000000),
        Option(OptionID::kDispDlssNrControlMask, &g_owned_opts.dlss_nr_control_mask),
        Option(OptionID::kDispPluginDir, &g_owned_opts.plugin_dir),
        Option(OptionID::kDispIFB, &g_owned_opts.interframe),
        Option(OptionID::kBitDepth, &g_owned_opts.bitdepth, 0, 3),
        Option(OptionID::kDispKeepOnTop, &g_owned_opts.keep_on_top),
        Option(OptionID::kDispMaxThreads, &g_owned_opts.max_threads, 0, 256),
        Option(OptionID::kDispRenderMethod, &g_owned_opts.render_method),
        Option(OptionID::kDispScale, &g_owned_opts.video_scale, 1, 6),
        Option(OptionID::kDispStretch, &g_owned_opts.retain_aspect),
        Option(OptionID::kSDLRenderer, &g_owned_opts.sdlrenderer),
        Option(OptionID::kDispColorCorrectionProfile, &g_owned_opts.color_correction_profile),
        Option(OptionID::kDispColorCorrectionAuto, &g_owned_opts.color_correction_auto),
        Option(OptionID::kDispHDR, &g_owned_opts.hdr),
        Option(OptionID::kDispHDRReferenceWhite, &g_owned_opts.hdr_reference_white, 80, 400),
        Option(OptionID::kDispHDRPeakBrightness, &g_owned_opts.hdr_peak_brightness, 100, 10000),
        Option(OptionID::kDispHDRHighlightKnee, &g_owned_opts.hdr_highlight_knee, 0, 100),
        Option(OptionID::kDispHDRShadowContrast, &g_owned_opts.hdr_shadow_contrast, 100, 300),
        Option(OptionID::kDispDeepColor, &g_owned_opts.deep_color),

        /// GB
        Option(OptionID::kGBBiosFile, &g_owned_opts.gb_bios),
        Option(OptionID::kGBColorizerHack, &g_owned_opts.colorizer_hack),
        Option(OptionID::kGBLCDFilter, &g_owned_opts.gb_lcd_filter),
        Option(OptionID::kGBLCDFilterVariant, &g_owned_opts.gb_lcd_filter_variant, 0,
               kGbcFilterVariantCount - 1),
        Option(OptionID::kGBGBCBiosFile, &g_owned_opts.gbc_bios),
        Option(OptionID::kGBPalette0, systemGbPalette),
        Option(OptionID::kGBPalette1, systemGbPalette + 8),
        Option(OptionID::kGBPalette2, systemGbPalette + 16),
        Option(OptionID::kGBPrintAutoPage, &g_owned_opts.print_auto_page),
        Option(OptionID::kGBPrintScreenCap, &g_owned_opts.print_screen_cap),
        Option(OptionID::kGBROMDir, &g_owned_opts.gb_rom_dir),
        Option(OptionID::kGBGBCROMDir, &g_owned_opts.gbc_rom_dir),
        Option(OptionID::kGBLighten, &g_owned_opts.gb_lighten, 0, 100),

        /// GBA
        Option(OptionID::kGBABiosFile, &gopts.gba_bios),
        Option(OptionID::kGBALCDFilter, &g_owned_opts.gba_lcd_filter),
        Option(OptionID::kGBALCDFilterVariant, &g_owned_opts.gba_lcd_filter_variant, 0,
               kGbaFilterVariantCount - 1),
#ifndef NO_LINK
        Option(OptionID::kGBALinkAuto, &g_owned_opts.link_auto),
        Option(OptionID::kGBALinkButtons, &g_owned_opts.link_buttons),
        Option(OptionID::kGBALinkButtonsRom, &g_owned_opts.link_buttons_rom),
        Option(OptionID::kGBALinkButtonsRom3, &g_owned_opts.link_buttons_rom3),
        Option(OptionID::kGBALinkButtonsRom4, &g_owned_opts.link_buttons_rom4),
        Option(OptionID::kGBALinkRollback, &g_owned_opts.link_rollback),
        Option(OptionID::kGBALinkFast, &g_owned_opts.link_hacks),
        Option(OptionID::kGBALinkHost, &gopts.link_host),
        Option(OptionID::kGBALinkNoCartridge, &g_owned_opts.link_no_cartridge),
        Option(OptionID::kGBAServerIP, &gopts.server_ip),
        Option(OptionID::kGBALinkPort, &gopts.link_port, 0, 65535),
        Option(OptionID::kGBALinkProto, &g_owned_opts.link_proto),
        Option(OptionID::kGBALinkType, &gopts.gba_link_type, 0, 5),
        Option(OptionID::kGBALinkUPnP, &g_owned_opts.link_upnp),
#endif
        Option(OptionID::kGBAROMDir, &g_owned_opts.gba_rom_dir),
        Option(OptionID::kGBADarken, &g_owned_opts.gba_darken, 0, 100),

        /// General
        Option(OptionID::kGenAutoLoadLastState, &g_owned_opts.autoload_state),
        Option(OptionID::kGenBatteryDir, &g_owned_opts.battery_dir),
        Option(OptionID::kGenFreezeRecent, &g_owned_opts.recent_freeze),
        Option(OptionID::kGenRecordingDir, &g_owned_opts.recording_dir),
        Option(OptionID::kGenRewindInterval, &gopts.rewind_interval, 0, 600),
        Option(OptionID::kGenScreenshotDir, &g_owned_opts.screenshot_dir),
        Option(OptionID::kGenStateDir, &g_owned_opts.state_dir),
        Option(OptionID::kGenStatusBar, &g_owned_opts.statusbar),
        Option(OptionID::kGenIniVersion, &g_owned_opts.ini_version, 0, std::numeric_limits<uint32_t>::max()),

        /// Joypad
        Option(OptionID::kJoy),
        Option(OptionID::kJoyAutofireThrottle, &gopts.autofire_rate, 1, 1000),
        Option(OptionID::kJoyDefault, &g_owned_opts.default_stick, 1, 4),
        Option(OptionID::kSDLGameControllerMode, &g_owned_opts.sdl_game_controller_mode),

        /// Keyboard
        Option(OptionID::kKeyboard),

        /// Core
        Option(OptionID::kPrefAgbPrint, &g_owned_opts.agb_print),
        Option(OptionID::kPrefAutoFrameSkip, &g_owned_opts.auto_frame_skip),
        Option(OptionID::kPrefAutoPatch, &g_owned_opts.auto_patch),
        Option(OptionID::kPrefAutoSaveLoadCheatList, &g_owned_opts.autoload_cheats),
        Option(OptionID::kPrefBorderAutomatic, &gbBorderAutomatic),
        Option(OptionID::kPrefBorderOn, &gbBorderOn),
        Option(OptionID::kPrefCaptureFormat, &g_owned_opts.capture_format, 0, 1),
        Option(OptionID::kPrefCheatsEnabled, &coreOptions.cheatsEnabled, 0, 1),
        Option(OptionID::kPrefDisableStatus, &g_owned_opts.disable_status_messages),
        Option(OptionID::kPrefEmulatorType, &gbEmulatorType, 0, 5),
        Option(OptionID::kPrefFlashSize, &g_owned_opts.flash_size, 0, 1),
        Option(OptionID::kPrefFrameSkip, &g_owned_opts.frame_skip, -1, 9),
        Option(OptionID::kPrefGBPaletteOption, &gbPaletteOption, 0, 2),
        Option(OptionID::kPrefGBPrinter, &coreOptions.gbPrinterEnabled, 0, 1),
        Option(OptionID::kPrefGDBBreakOnLoad, &g_owned_opts.gdb_break_on_load),
        Option(OptionID::kPrefGDBPort, &gopts.gdb_port, 0, 65535),
#ifndef NO_LINK
        Option(OptionID::kPrefLinkNumPlayers, &gopts.link_num_players, 2, 4),
#endif
        Option(OptionID::kPrefMaxScale, &gopts.max_scale, 0, 100),
        Option(OptionID::kPrefPauseWhenInactive, &g_owned_opts.pause_when_inactive),
        Option(OptionID::kPrefRTCEnabled, &coreOptions.rtcEnabled, 0, 1),
        Option(OptionID::kPrefSaveType, &coreOptions.cpuSaveType, 0, 5),
        Option(OptionID::kPrefShowSpeed, &g_owned_opts.show_speed, 0, 2),
        Option(OptionID::kPrefSkipBios, &coreOptions.skipBios),
        Option(OptionID::kPrefSkipSaveGameCheats, &coreOptions.skipSaveGameCheats, 0, 1),
        Option(OptionID::kPrefSkipSaveGameBattery, &coreOptions.skipSaveGameBattery, 0, 1),
        Option(OptionID::kPrefThrottle, &coreOptions.throttle, 0, kMaxThrottlePercent),
        Option(OptionID::kPrefSpeedupThrottle, &coreOptions.speedup_throttle, 0, kMaxThrottlePercent),
        Option(OptionID::kPrefSpeedupFrameSkip, &coreOptions.speedup_frame_skip, 0, 60),
        Option(OptionID::kPrefSpeedupThrottleFrameSkip, &coreOptions.speedup_throttle_frame_skip),
        Option(OptionID::kPrefSpeedupMute, &coreOptions.speedup_mute),
        Option(OptionID::kPrefUseBiosGB, &g_owned_opts.use_bios_file_gb),
        Option(OptionID::kPrefUseBiosGBA, &g_owned_opts.use_bios_file_gba),
        Option(OptionID::kPrefUseBiosGBC, &g_owned_opts.use_bios_file_gbc),
        Option(OptionID::kPrefVsync, &g_owned_opts.vsync),

        /// Geometry
        Option(OptionID::kGeomFullScreen, &g_owned_opts.fullscreen),
        Option(OptionID::kGeomIsMaximized, &g_owned_opts.window_maximized),
        Option(OptionID::kGeomWindowHeight, &g_owned_opts.window_height, 0, 99999),
        Option(OptionID::kGeomWindowWidth, &g_owned_opts.window_width, 0, 99999),
        Option(OptionID::kGeomWindowX, &g_owned_opts.window_pos_x, std::numeric_limits<int32_t>::min(), std::numeric_limits<int32_t>::max()),
        Option(OptionID::kGeomWindowY, &g_owned_opts.window_pos_y, std::numeric_limits<int32_t>::min(), std::numeric_limits<int32_t>::max()),

        /// UI
        Option(OptionID::kUIAllowKeyboardBackgroundInput, &g_owned_opts.allow_keyboard_background_input),
        Option(OptionID::kUIAllowJoystickBackgroundInput, &g_owned_opts.allow_joystick_background_input),
        Option(OptionID::kUIHideMenuBar, &gopts.hide_menu_bar),
        Option(OptionID::kUIShowOnScreenController, &gopts.show_onscreen_controller),
        Option(OptionID::kUISuspendScreenSaver, &gopts.suspend_screensaver),

        /// Sound
        Option(OptionID::kSoundAudioAPI, &g_owned_opts.audio_api),
        Option(OptionID::kSoundAudioDevice, &g_owned_opts.audio_dev),
        Option(OptionID::kSoundBuffers, &g_owned_opts.audio_buffers, 2, 10),
        Option(OptionID::kSoundEnable, &gopts.sound_en, 0, 0x30f),
        Option(OptionID::kSoundGBAFiltering, &g_owned_opts.gba_sound_filtering, 0, 100),
        Option(OptionID::kSoundGBAInterpolation, &g_gbaSoundInterpolation),
        Option(OptionID::kSoundGBDeclicking, &g_owned_opts.gb_declicking),
        Option(OptionID::kSoundGBEcho, &g_owned_opts.gb_echo, 0, 100),
        Option(OptionID::kSoundGBEnableEffects, &g_owned_opts.gb_effects_config_enabled),
        Option(OptionID::kSoundGBStereo, &g_owned_opts.gb_stereo, 0, 100),
        Option(OptionID::kSoundGBSurround, &g_owned_opts.gb_effects_config_surround),
        Option(OptionID::kSoundAudioRate, &g_owned_opts.sound_quality),
        Option(OptionID::kSoundDSoundHWAccel, &g_owned_opts.dsound_hw_accel),
        Option(OptionID::kSoundUpmix, &g_owned_opts.upmix),
        Option(OptionID::kSoundVolume, &g_owned_opts.volume, 0, 200),
        Option(OptionID::kLocale, &g_owned_opts.locale, 0, 911),
        Option(OptionID::kExternalTranslations, &g_owned_opts.exttrans)
    };
    // clang-format on
    return g_all_opts;
}

namespace internal {

// These MUST follow the same order as the definitions in OptionID.
// Adding an option without adding to this array will result in a compiler
// error since kNbOptions is automatically updated.
const std::array<OptionData, kNbOptions + 1> kAllOptionsData = {
    /// Display
    OptionData{"Display/Bilinear", "Bilinear", _("Use bilinear filter with 3d renderer")},
    OptionData{"Display/SDLPixelArt", "SDLPixelArt", _("Use the SDL pixel art filter with an SDL renderer")},
    OptionData{"Display/Filter", "", _("Full-screen filter to apply")},
    OptionData{"Display/FilterPlugin", "", _("Filter plugin library")},
    OptionData{"Display/DlssNr", "",
               _("Run the DLSS NR neural filter alongside the display filter")},
    OptionData{"Display/DlssNrStage", "",
               _("Whether DLSS NR runs before or after the display filter, or at display size")},
    OptionData{"Display/DlssNrIntensity", "",
               _("Blend of the DLSS NR picture against the source, in percent; above 100 extrapolates")},
    OptionData{"Display/DlssNrProfile", "",
               _("DLSS NR profile: 0 standard, 1 natural, 2 cinematic, 3 neutral, 4 vendor")},
    OptionData{"Display/DlssNrMaxHeight", "",
               _("Frames taller than this are scaled down before DLSS NR runs, and back up after")},
    OptionData{"Display/DlssNrHistory", "",
               _("Feed the previous DLSS NR output back into the model")},
    OptionData{"Display/DlssNrAdaptiveFrameRate", "",
               _("Run DLSS NR less often while the frame rate falls short of the throttle's")},
    OptionData{"Display/DlssNrComposeScaled", "",
               _("Lay DLSS NR's correction down at the scaled height rather than the frame's")},
    OptionData{"Display/DlssNrStyleIndex", "",
               _("DLSS NR style index; -1 keeps the profile's")},
    OptionData{"Display/DlssNrLocalTone", "",
               _("DLSS NR local tone; negative keeps the profile's")},
    OptionData{"Display/DlssNrLocalStructure", "",
               _("DLSS NR local structure; negative keeps the profile's")},
    OptionData{"Display/DlssNrSkinStructure", "",
               _("DLSS NR structure on skin through the automatic mask; negative is off")},
    OptionData{"Display/DlssNrAutoMask", "",
               _("DLSS NR structure through the automatic mask outside skin; negative is off")},
    OptionData{"Display/DlssNrDetailStrength", "",
               _("High-frequency weight of the DLSS NR change")},
    OptionData{"Display/DlssNrColourStrength", "",
               _("Low-frequency weight of the DLSS NR change")},
    OptionData{"Display/DlssNrDetailRadius", "",
               _("Radius of the DLSS NR split between detail and colour, in pixels")},
    OptionData{"Display/DlssNrFrameIndex", "",
               _("Seeds the DLSS NR model's noise channels")},
    OptionData{"Display/DlssNrControlMask", "",
               _("PNG control mask for DLSS NR: red scales the blend, green the tone, blue the structure")},
    OptionData{"Display/PluginDir", "", _("Directory containing RPI filter plugins")},
    OptionData{"Display/IFB", "", _("Interframe blending function")},
    OptionData{"Display/BitDepth", "BitDepth", _("Bit depth")},
    OptionData{"Display/KeepOnTop", "KeepOnTop", _("Keep window on top")},
    OptionData{"Display/MaxThreads", "Multithread",
               _("Maximum number of threads to run filters in")},
    OptionData{"Display/RenderMethod", "",
               _("Render method; if unsupported, simple method will be used")},
    OptionData{"Display/Scale", "", _("Default scale factor")},
    OptionData{"Display/Stretch", "RetainAspect", _("Retain aspect ratio when resizing")},
    OptionData{"Display/SDLRenderer", "", _("SDL renderer")},
    OptionData{"Display/ColorCorrectionProfile", "", _("Color correction profile")},
    OptionData{"Display/ColorCorrectionAuto", "",
               _("Auto-select color correction profile (sRGB for SDR, Rec2020 for HDR)")},
    OptionData{"Display/HDR", "", _("Output HDR on supported displays and renderers")},
    OptionData{"Display/HDRReferenceWhite", "",
               _("HDR diffuse (paper) white luminance, in nits")},
    OptionData{"Display/HDRPeakBrightness", "",
               _("HDR peak/highlight luminance, in nits")},
    OptionData{"Display/HDRHighlightKnee", "",
               _("Input level percentage above which HDR highlights ramp to peak")},
    OptionData{"Display/HDRShadowContrast", "",
               _("HDR shadow contrast as a percentage gamma (100 = neutral; "
                 "higher deepens blacks)")},
    OptionData{"Display/DeepColor", "",
               _("Use a 10-bit deep color SDR visual for OpenGL (X11; reduces banding)")},

    /// GB
    OptionData{"GB/BiosFile", "", _("BIOS file to use for Game Boy, if enabled")},
    OptionData{"GB/ColorizerHack", "ColorizerHack", _("Enable DX Colorization Hacks")},
    OptionData{"GB/LCDFilter", "GBLcdFilter", _("Apply LCD filter, if enabled")},
    OptionData{"GB/LCDFilterVariant", "",
               _("LCD panel the GBC color correction emulates "
                 "(0 = GBC, 1 = NSO)")},
    OptionData{"GB/GBCBiosFile", "", _("BIOS file to use for Game Boy Color, if enabled")},
    OptionData{"GB/Palette0", "",
               _("The default palette, as 8 comma-separated 4-digit hex "
                 "integers (rgb555).")},
    OptionData{"GB/Palette1", "",
               _("The first user palette, as 8 comma-separated 4-digit hex "
                 "integers (rgb555).")},
    OptionData{"GB/Palette2", "",
               _("The second user palette, as 8 comma-separated 4-digit hex "
                 "integers (rgb555).")},
    OptionData{"GB/PrintAutoPage", "PrintGather",
               _("Automatically gather a full page before printing")},
    OptionData{"GB/PrintScreenCap", "PrintSnap",
               _("Automatically save printouts as screen captures with -print "
                 "suffix")},
    OptionData{"GB/ROMDir", "", _("Directory to look for ROM files")},
    OptionData{"GB/GBCROMDir", "", _("Directory to look for Game Boy Color ROM files")},
    OptionData{"GB/GBCLighten", "", _("Color lightness factor")},

    /// GBA
    OptionData{"GBA/BiosFile", "", _("BIOS file to use, if enabled")},
    OptionData{
        "GBA/LCDFilter",
        "GBALcdFilter",
        _("Apply LCD filter, if enabled"),
    },
    OptionData{"GBA/LCDFilterVariant", "",
               _("LCD panel the GBA color correction emulates (0 = GBA, "
                 "1 = GBASP Backlit, 2 = Micro, 3 = DS, 4 = DS-Lite, 5 = NSO)")},
#ifndef NO_LINK
    OptionData{
        "GBA/LinkAuto",
        "LinkAuto",
        _("Enable link at boot"),
    },
    OptionData{"GBA/LinkButtons", "",
               _("Network link server: run the other players' games here too, and send their "
                 "picture and sound (button press mode)")},
    OptionData{"GBA/LinkButtonsROM", "",
               _("Player 2's ROM in button press mode (empty: the game loaded here)")},
    OptionData{"GBA/LinkButtonsROM3", "",
               _("Player 3's ROM in button press mode (empty: player 2's)")},
    OptionData{"GBA/LinkButtonsROM4", "",
               _("Player 4's ROM in button press mode (empty: player 2's)")},
    OptionData{"GBA/LinkRollback", "",
               _("Network link server: link the players' games in rollback mode, "
                 "without waiting for the network")},
    OptionData{
        "GBA/LinkFast",
        "SpeedOn",
        _("Enable faster network protocol by default"),
    },
    OptionData{"GBA/LinkHost", "", _("Default network link client host")},
    OptionData{
        "GBA/LinkNoCartridge",
        "",
        _("Start the link to a GameCube without a game, which it sends"),
    },
    OptionData{"GBA/ServerIP", "", _("Default network link server IP to bind")},
    OptionData{"GBA/LinkPort", "", _("Default network link port (server and client)")},
    OptionData{"GBA/LinkProto", "LinkProto", _("Default network protocol")},
    OptionData{"GBA/LinkType", "LinkType", _("Link cable type")},
    OptionData{"GBA/LinkUPnP", "", _("Forward the link server port on the router with UPnP")},
#endif
    OptionData{"GBA/ROMDir", "", _("Directory to look for ROM files")},
    OptionData{"GBA/GBADarken", "", _("Color darkness factor")},

    /// General
    OptionData{"General/AutoLoadLastState", "", _("Automatically load last saved state")},
    OptionData{"General/BatteryDir", "",
               _("Directory to store game save files (relative paths are "
                 "relative to the executable; blank is ROM dir)")},
    OptionData{"General/FreezeRecent", "", _("Freeze recent load list")},
    OptionData{"General/RecordingDir", "",
               _("Directory to store A / V and game recordings (relative paths "
                 "paths are relative to the executable; blank is ROM dir)")},
    OptionData{"General/RewindInterval", "",
               _("Number of seconds between rewind snapshots (0 to disable)")},
    OptionData{"General/ScreenshotDir", "",
               _("Directory to store screenshots (relative paths are relative "
                 "to the executable; blank is ROM dir)")},
    OptionData{"General/StateDir", "",
               _("Directory to store saved state files (relative paths are "
                 "relative to the executable; blank is ROM dir)")},
    OptionData{"General/StatusBar", "StatusBar", _("Enable status bar")},
    OptionData{"General/IniVersion", "", _("INI file version (DO NOT MODIFY)")},

    /// Joypad
    OptionData{"Joypad/*/*", "",
               _("The parameter Joypad/<n>/<button> contains a comma-separated "
                 "list of key names which map to joypad #<n> button <button>. "
                 "Button is one of Up, Down, Left, Right, A, B, L, R, Select, "
                 "Start, MotionUp, MotionDown, MotionLeft, MotionRight, AutoA, "
                 "AutoB, Speed, Capture, GS")},
    OptionData{"Joypad/AutofireThrottle", "", _("The autofire toggle period, in frames (1/60 s)")},
    OptionData{"Joypad/Default", "", _("The number of the stick to use in single-player mode")},
    OptionData{"Joypad/SDLGameControllerMode", "SDLGameControllerMode",
               _("Whether to enable SDL GameController mode")},

    /// Keyboard
    OptionData{"Keyboard/*", "",
               _("The parameter Keyboard/<cmd> contains a comma-separated list "
                 "of key names (e.g. Alt-Shift-F1).  When the named key is "
                 "pressed, the command <cmd> is executed.")},

    /// Core
    OptionData{"preferences/agbPrint", "AGBPrinter", _("Enable AGB debug print")},
    OptionData{"preferences/autoFrameSkip", "FrameSkipAuto", _("Auto skip frames")},
    OptionData{"preferences/autoPatch", "ApplyPatches",
               _("Apply IPS / UPS / IPF patches if found")},
    OptionData{"preferences/autoSaveLoadCheatList", "",
               _("Automatically save and load cheat list")},
    OptionData{
        "preferences/borderAutomatic",
        "",
        _("Automatically enable border for Super Game Boy games"),
    },
    OptionData{"preferences/borderOn", "", _("Always enable border")},
    OptionData{"preferences/captureFormat", "", _("Screen capture file format")},
    OptionData{"preferences/cheatsEnabled", "", _("Enable cheats")},
    OptionData{"preferences/disableStatus", "NoStatusMsg", _("Disable on-screen status messages")},
    OptionData{"preferences/emulatorType", "", _("Type of system to emulate")},
    OptionData{"preferences/flashSize", "", _("Flash size 0 = 64 KB 1 = 128 KB")},
    OptionData{"preferences/frameSkip", "FrameSkip",
               _("Skip frames. Values are 0-9 or -1 to skip automatically "
                 "based on time.")},
    OptionData{"preferences/gbPaletteOption", "", _("The palette to use")},
    OptionData{"preferences/gbPrinter", "Printer", _("Enable printer emulation")},
    OptionData{"preferences/gdbBreakOnLoad", "DebugGDBBreakOnLoad",
               _("Break into GDB after loading the game.")},
    OptionData{"preferences/gdbPort", "DebugGDBPort", _("Port to connect GDB to")},
#ifndef NO_LINK
    OptionData{"preferences/LinkNumPlayers", "", _("Number of players in network")},
#endif
    OptionData{"preferences/maxScale", "", _("Maximum scale factor (0 = no limit)")},
    OptionData{"preferences/pauseWhenInactive", "PauseWhenInactive",
               _("Pause game when main window loses focus")},
    OptionData{"preferences/rtcEnabled", "RTC",
               _("Enable RTC (vba-over.ini override is rtcEnabled")},
    OptionData{"preferences/saveType", "", _("Native save (\"battery\") hardware type")},
    OptionData{"preferences/showSpeed", "", _("Show speed indicator")},
    OptionData{"preferences/skipBios", "SkipIntro", _("Skip BIOS initialization")},
    OptionData{"preferences/skipSaveGameCheats", "",
               _("Do not overwrite cheat list when loading state")},
    OptionData{"preferences/skipSaveGameBattery", "",
               _("Do not overwrite native (battery) save when loading state")},
    OptionData{"preferences/throttle", "",
               _("Throttle game speed, even when accelerated (0-450 %, 0 = no "
                 "throttle)")},
    OptionData{"preferences/speedupThrottle", "",
               _("Set throttle for speedup key (0-3000 %, 0 = no throttle)")},
    OptionData{"preferences/speedupFrameSkip", "",
               _("Number of frames to skip with speedup (instead of speedup "
                 "throttle)")},
    OptionData{"preferences/speedupThrottleFrameSkip", "",
               _("Use frame skip for speedup throttle")},
    OptionData{"preferences/speedupMute", "",
               _("Mute sound during speedup")},
    OptionData{"preferences/useBiosGB", "BootRomGB", _("Use the specified BIOS file for Game Boy")},
    OptionData{"preferences/useBiosGBA", "BootRomEn", _("Use the specified BIOS file")},
    OptionData{"preferences/useBiosGBC", "BootRomGBC",
               _("Use the specified BIOS file for Game Boy Color")},
    OptionData{"preferences/vsync", "VSync", _("Wait for vertical sync")},

    /// Geometry
    OptionData{"geometry/fullScreen", "Fullscreen", _("Enter fullscreen mode at startup")},
    OptionData{"geometry/isMaximized", "Maximized", _("Window maximized")},
    OptionData{"geometry/windowHeight", "Height", _("Window height at startup")},
    OptionData{"geometry/windowWidth", "Width", _("Window width at startup")},
    OptionData{"geometry/windowX", "X", _("Window axis X position at startup")},
    OptionData{"geometry/windowY", "Y", _("Window axis Y position at startup")},

    /// UI
    OptionData{"ui/allowKeyboardBackgroundInput", "AllowKeyboardBackgroundInput",
               _("Capture key events while on background")},
    OptionData{"ui/allowJoystickBackgroundInput", "AllowJoystickBackgroundInput",
               _("Capture joy events while on background")},
    OptionData{"ui/hideMenuBar", "HideMenuBar", _("Hide menu bar when mouse is inactive")},
    OptionData{"ui/onScreenController", "OnScreenController",
               _("Show the on-screen touch controller")},
    OptionData{"ui/suspendScreenSaver", "SuspendScreenSaver",
               _("Suspend screensaver when game is running")},

    /// Sound
    OptionData{"Sound/AudioAPI", "", _("Sound API; if unsupported, default API will be used")},
    OptionData{"Sound/AudioDevice", "", _("Device ID of chosen audio device for chosen driver")},
    OptionData{"Sound/Buffers", "", _("Number of sound buffers")},
    OptionData{"Sound/Enable", "", _("Bit mask of sound channels to enable")},
    OptionData{"Sound/GBAFiltering", "", _("Game Boy Advance sound filtering (%)")},
    OptionData{"Sound/GBAInterpolation", "GBASoundInterpolation",
               _("Game Boy Advance sound interpolation")},
    OptionData{"Sound/GBDeclicking", "GBDeclicking", _("Game Boy sound declicking")},
    OptionData{"Sound/GBEcho", "", _("Game Boy echo effect (%)")},
    OptionData{"Sound/GBEnableEffects", "GBEnhanceSound", _("Enable Game Boy sound effects")},
    OptionData{"Sound/GBStereo", "", _("Game Boy stereo effect (%)")},
    OptionData{"Sound/GBSurround", "GBSurround", _("Game Boy surround sound effect (%)")},
    OptionData{"Sound/Quality", "", _("Sound sample rate (kHz)")},
    OptionData{"Sound/DSoundHWAccel", "DSoundHWAccel", _("Use DirectSound hardware acceleration")},
    OptionData{"Sound/Upmix", "Upmix", _("Upmix stereo to surround")},
    OptionData{"Sound/Volume", "", _("Sound volume (%)")},
    OptionData{"Language/Locale", "", _("Language")},
    OptionData{"Language/ExternalTranslations", "", _("External translations")},

    // Last. This should never be used, it actually maps to OptionID::kLast.
    // This is to prevent a memory access violation error in case something
    // attempts to instantiate a OptionID::kLast. It will trigger a check
    // in the Option constructor, but that is after the constructor has
    // accessed this entry.
    OptionData{"", "", ""},
};

nonstd::optional<OptionID> StringToOptionId(const wxString& input) {
    static const std::map<wxString, OptionID> kStringToOptionId([] {
        std::map<wxString, OptionID> string_to_option_id;
        for (size_t i = 0; i < kNbOptions; i++) {
            string_to_option_id.emplace(kAllOptionsData[i].config_name, static_cast<OptionID>(i));
        }
        VBAM_CHECK(string_to_option_id.size() == kNbOptions);
        return string_to_option_id;
    }());

    const auto iter = kStringToOptionId.find(input);
    if (iter == kStringToOptionId.end()) {
        return nonstd::nullopt;
    }
    return iter->second;
}

wxString FilterToString(const Filter& value) {
    const size_t size_value = static_cast<size_t>(value);
    VBAM_CHECK(size_value < kNbFilters);
    return kFilterStrings[size_value];
}

wxString InterframeToString(const Interframe& value) {
    const size_t size_value = static_cast<size_t>(value);
    VBAM_CHECK(size_value < kNbInterframes);
    return kInterframeStrings[size_value];
}

wxString RenderMethodToString(const RenderMethod& value) {
    const size_t size_value = static_cast<size_t>(value);
    VBAM_CHECK(size_value < kNbRenderMethods);
    return kRenderMethodStrings[size_value];
}

wxString ColorCorrectionProfileToString(const ColorCorrectionProfile& value) {
    const size_t size_value = static_cast<size_t>(value);
    VBAM_CHECK(size_value < kNbColorCorrectionProfiles);
    return kColorCorrectionProfileStrings[size_value];
}

wxString AudioApiToString(const AudioApi& value) {
    const size_t size_value = static_cast<size_t>(value);
    VBAM_CHECK(size_value < kNbAudioApis);
    return kAudioApiStrings[size_value];
}

wxString AudioRateToString(const AudioRate& value) {
    const size_t size_value = static_cast<size_t>(value);
    VBAM_CHECK(size_value < kNbSoundRate);
    return kAudioRateStrings[size_value];
}

Filter StringToFilter(const wxString& config_name, const wxString& input) {
    static const std::map<wxString, Filter> kStringToFilter([] {
        std::map<wxString, Filter> string_to_filter;
        for (size_t i = 0; i < kNbFilters; i++) {
            string_to_filter.emplace(kFilterStrings[i], static_cast<Filter>(i));
        }
        VBAM_CHECK(string_to_filter.size() == kNbFilters);
        return string_to_filter;
    }());

    const auto iter = kStringToFilter.find(input);
    if (iter == kStringToFilter.end()) {
        wxLogWarning(_("Invalid value %s for option %s; valid values are %s"),
                     input, config_name,
                     AllEnumValuesForType(Option::Type::kFilter));
        return Filter::kNone;
    }
    return iter->second;
}

Interframe StringToInterframe(const wxString& config_name, const wxString& input) {
    static const std::map<wxString, Interframe> kStringToInterframe([] {
        std::map<wxString, Interframe> string_to_interframe;
        for (size_t i = 0; i < kNbInterframes; i++) {
            string_to_interframe.emplace(kInterframeStrings[i], static_cast<Interframe>(i));
        }
        VBAM_CHECK(string_to_interframe.size() == kNbInterframes);
        return string_to_interframe;
    }());

    const auto iter = kStringToInterframe.find(input);
    if (iter == kStringToInterframe.end()) {
        wxLogWarning(_("Invalid value %s for option %s; valid values are %s"),
                     input, config_name,
                     AllEnumValuesForType(Option::Type::kInterframe));
        return Interframe::kNone;
    }
    return iter->second;
}

RenderMethod StringToRenderMethod(const wxString& config_name,
                                  const wxString& input) {
    static const std::map<wxString, RenderMethod> kStringToRenderMethod([] {
        std::map<wxString, RenderMethod> string_to_render_method;
        for (size_t i = 0; i < kNbRenderMethods; i++) {
            string_to_render_method.emplace(kRenderMethodStrings[i], static_cast<RenderMethod>(i));
        }
        VBAM_CHECK(string_to_render_method.size() == kNbRenderMethods);
        return string_to_render_method;
    }());

    const auto iter = kStringToRenderMethod.find(input);
    if (iter == kStringToRenderMethod.end()) {
        wxLogWarning(_("Invalid value %s for option %s; valid values are %s"),
                     input, config_name,
                     AllEnumValuesForType(Option::Type::kRenderMethod));
        return RenderMethod::kSimple;
    }
    return iter->second;
}

ColorCorrectionProfile StringToColorCorrectionProfile(const wxString& config_name,
                                  const wxString& input) {
    static const std::map<wxString, ColorCorrectionProfile> kStringToColorCorrectionProfile([] {
        std::map<wxString, ColorCorrectionProfile> string_to_color_correction_profile;
        for (size_t i = 0; i < kNbColorCorrectionProfiles; i++) {
            string_to_color_correction_profile.emplace(kColorCorrectionProfileStrings[i], static_cast<ColorCorrectionProfile>(i));
        }
        VBAM_CHECK(string_to_color_correction_profile.size() == kNbColorCorrectionProfiles);
        return string_to_color_correction_profile;
    }());

    const auto iter = kStringToColorCorrectionProfile.find(input);
    if (iter == kStringToColorCorrectionProfile.end()) {
        wxLogWarning(_("Invalid value %s for option %s; valid values are %s"),
                     input, config_name,
                     AllEnumValuesForType(Option::Type::kColorCorrectionProfile));
        return ColorCorrectionProfile::kSRGB;
    }
    return iter->second;
}

AudioApi StringToAudioApi(const wxString& config_name, const wxString& input) {
    static const std::map<wxString, AudioApi> kStringToAudioApi([] {
        std::map<wxString, AudioApi> string_to_audio_api;
        for (size_t i = 0; i < kNbAudioApis; i++) {
            string_to_audio_api.emplace(kAudioApiStrings[i], static_cast<AudioApi>(i));
        }
        VBAM_CHECK(string_to_audio_api.size() == kNbAudioApis);
        return string_to_audio_api;
    }());

    const auto iter = kStringToAudioApi.find(input);
    if (iter == kStringToAudioApi.end()) {
        wxLogWarning(_("Invalid value %s for option %s; valid values are %s"),
                     input, config_name,
                     AllEnumValuesForType(Option::Type::kAudioApi));
        return AudioApi::kSDL;
    }
    return iter->second;
}

AudioRate StringToSoundQuality(const wxString& config_name, const wxString& input) {
    static const std::map<wxString, AudioRate> kStringToSoundQuality([] {
        std::map<wxString, AudioRate> string_to_sound_quality;
        for (size_t i = 0; i < kNbSoundRate; i++) {
            string_to_sound_quality.emplace(kAudioRateStrings[i], static_cast<AudioRate>(i));
        }
        VBAM_CHECK(string_to_sound_quality.size() == kNbSoundRate);
        return string_to_sound_quality;
    }());

    const auto iter = kStringToSoundQuality.find(input);
    if (iter == kStringToSoundQuality.end()) {
        wxLogWarning(_("Invalid value %s for option %s; valid values are %s"), input, config_name,
                     AllEnumValuesForType(Option::Type::kAudioRate));
        return AudioRate::k44kHz;
    }
    return iter->second;
}

wxString AllEnumValuesForType(Option::Type type) {
    switch (type) {
        case Option::Type::kFilter: {
            static const wxString kAllFilterValues(AllEnumValuesForArray(kFilterStrings));
            return kAllFilterValues;
        }
        case Option::Type::kInterframe: {
            static const wxString kAllInterframeValues(AllEnumValuesForArray(kInterframeStrings));
            return kAllInterframeValues;
        }
        case Option::Type::kRenderMethod: {
            static const wxString kAllRenderValues(AllEnumValuesForArray(kRenderMethodStrings));
            return kAllRenderValues;
        }
        case Option::Type::kColorCorrectionProfile: {
            static const wxString kAllColorCorrectionValues(AllEnumValuesForArray(kColorCorrectionProfileStrings));
            return kAllColorCorrectionValues;
        }
        case Option::Type::kAudioApi: {
            static const wxString kAllAudioApiValues(AllEnumValuesForArray(kAudioApiStrings));
            return kAllAudioApiValues;
        }
        case Option::Type::kAudioRate: {
            static const wxString kAllSoundQualityValues(AllEnumValuesForArray(kAudioRateStrings));
            return kAllSoundQualityValues;
        }

        // We don't use default here to explicitly trigger a compiler warning
        // when adding a new value.
        case Option::Type::kNone:
        case Option::Type::kBool:
        case Option::Type::kDouble:
        case Option::Type::kInt:
        case Option::Type::kUnsigned:
        case Option::Type::kString:
        case Option::Type::kGbPalette:
            VBAM_NOTREACHED_RETURN(wxEmptyString);
    }
    VBAM_NOTREACHED_RETURN(wxEmptyString);
}

size_t MaxForType(Option::Type type) {
    switch (type) {
        case Option::Type::kFilter:
            return kNbFilters;
        case Option::Type::kInterframe:
            return kNbInterframes;
        case Option::Type::kRenderMethod:
            return kNbRenderMethods;
        case Option::Type::kColorCorrectionProfile:
            return kNbColorCorrectionProfiles;
        case Option::Type::kAudioApi:
            return kNbAudioApis;
        case Option::Type::kAudioRate:
            return kNbSoundRate;

        // We don't use default here to explicitly trigger a compiler warning
        // when adding a new value.
        case Option::Type::kNone:
        case Option::Type::kBool:
        case Option::Type::kDouble:
        case Option::Type::kInt:
        case Option::Type::kUnsigned:
        case Option::Type::kString:
        case Option::Type::kGbPalette:
            VBAM_NOTREACHED_RETURN(0);
    }
    VBAM_NOTREACHED_RETURN(0);
}

}  // namespace internal
}  // namespace config
