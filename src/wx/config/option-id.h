#ifndef VBAM_WX_CONFIG_OPTION_ID_H_
#define VBAM_WX_CONFIG_OPTION_ID_H_

#include <cstddef>

namespace config {

enum class OptionID {
    /// Display
    kDispBilinear = 0,
    kDispSDLPixelArt,
    kDispFilter,
    kDispFilterPlugin,
    kDispDlssNr,
    kDispDlssNrStage,
    kDispDlssNrIntensity,
    kDispDlssNrProfile,
    kDispDlssNrMaxHeight,
    kDispDlssNrHistory,
    kDispDlssNrAdaptiveFrameRate,
    kDispDlssNrComposeScaled,
    kDispDlssNrStyleIndex,
    kDispDlssNrLocalTone,
    kDispDlssNrLocalStructure,
    kDispDlssNrSkinStructure,
    kDispDlssNrAutoMask,
    kDispDlssNrDetailStrength,
    kDispDlssNrColourStrength,
    kDispDlssNrDetailRadius,
    kDispDlssNrFrameIndex,
    kDispDlssNrControlMask,
    kDispPluginDir,
    kDispIFB,
    kBitDepth,
    kDispKeepOnTop,
    kDispMaxThreads,
    kDispRenderMethod,
    kDispScale,
    kDispStretch,
    kSDLRenderer,
    kDispColorCorrectionProfile,
    kDispColorCorrectionAuto,
    kDispHDR,
    kDispHDRReferenceWhite,
    kDispHDRPeakBrightness,
    kDispHDRHighlightKnee,
    kDispHDRShadowContrast,
    kDispDeepColor,

    /// GB
    kGBBiosFile,
    kGBColorizerHack,
    kGBLCDFilter,
    kGBLCDFilterVariant,
    kGBGBCBiosFile,
    kGBPalette0,
    kGBPalette1,
    kGBPalette2,
    kGBPrintAutoPage,
    kGBPrintScreenCap,
    kGBROMDir,
    kGBGBCROMDir,
    kGBLighten,

    /// GBA
    kGBABiosFile,
    kGBALCDFilter,
    kGBALCDFilterVariant,
#ifndef NO_LINK
    kGBALinkAuto,
    kGBALinkButtons,
    kGBALinkButtonsRom,
    kGBALinkButtonsRom3,
    kGBALinkButtonsRom4,
    kGBALinkRollback,
    kGBALinkFast,
    kGBALinkHost,
    kGBALinkNoCartridge,
    kGBAServerIP,
    kGBALinkPort,
    kGBALinkProto,
    kGBALinkType,
    kGBALinkUPnP,
#endif
    kGBAROMDir,
    kGBADarken,

    /// General
    kGenAutoLoadLastState,
    kGenBatteryDir,
    kGenFreezeRecent,
    kGenRecordingDir,
    kGenRewindInterval,
    kGenScreenshotDir,
    kGenStateDir,
    kGenStatusBar,
    kGenIniVersion,

    /// Joypad
    kJoy,
    kJoyAutofireThrottle,
    kJoyDefault,
    kSDLGameControllerMode,

    /// Keyboard
    kKeyboard,

    /// Core
    kPrefAgbPrint,
    kPrefAutoFrameSkip,
    kPrefAutoPatch,
    kPrefAutoSaveLoadCheatList,
    kPrefBorderAutomatic,
    kPrefBorderOn,
    kPrefCaptureFormat,
    kPrefCheatsEnabled,
    kPrefDisableStatus,
    kPrefEmulatorType,
    kPrefFlashSize,
    kPrefFrameSkip,
    kPrefGBPaletteOption,
    kPrefGBPrinter,
    kPrefGDBBreakOnLoad,
    kPrefGDBPort,
#ifndef NO_LINK
    kPrefLinkNumPlayers,
#endif
    kPrefMaxScale,
    kPrefPauseWhenInactive,
    kPrefRTCEnabled,
    kPrefSaveType,
    kPrefShowSpeed,
    kPrefSkipBios,
    kPrefSkipSaveGameCheats,
    kPrefSkipSaveGameBattery,
    kPrefThrottle,
    kPrefSpeedupThrottle,
    kPrefSpeedupFrameSkip,
    kPrefSpeedupThrottleFrameSkip,
    kPrefSpeedupMute,
    kPrefUseBiosGB,
    kPrefUseBiosGBA,
    kPrefUseBiosGBC,
    kPrefVsync,

    /// Geometry
    kGeomFullScreen,
    kGeomIsMaximized,
    kGeomWindowHeight,
    kGeomWindowWidth,
    kGeomWindowX,
    kGeomWindowY,

    /// UI
    kUIAllowKeyboardBackgroundInput,
    kUIAllowJoystickBackgroundInput,
    kUIHideMenuBar,
    kUIShowOnScreenController,
    kUISuspendScreenSaver,

    /// Sound
    kSoundAudioAPI,
    kSoundAudioDevice,
    kSoundBuffers,
    kSoundEnable,
    kSoundGBAFiltering,
    kSoundGBAInterpolation,
    kSoundGBDeclicking,
    kSoundGBEcho,
    kSoundGBEnableEffects,
    kSoundGBStereo,
    kSoundGBSurround,
    kSoundAudioRate,
    kSoundDSoundHWAccel,
    kSoundUpmix,
    kSoundVolume,
    kLocale,
    kExternalTranslations,

    // Do not add anything under here.
    Last,
};
static constexpr size_t kNbOptions = static_cast<size_t>(OptionID::Last);

}  // namespace config

#endif  // VBAM_WX_CONFIG_OPTION_ID_H_
