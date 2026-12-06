#include "wx/dialogs/display-config.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

#include <wx/arrstr.h>
#include <wx/button.h>
#include <wx/checkbox.h>
#include <wx/choice.h>
#include <wx/clntdata.h>
#include <wx/dir.h>
#include <wx/dynlib.h>
#include <wx/filedlg.h>
#include <wx/filepicker.h>
#include <wx/log.h>
#include <wx/notebook.h>
#include <wx/object.h>
#include <wx/panel.h>
#include <wx/radiobut.h>
#include <wx/sizer.h>
#include <wx/slider.h>
#include <wx/statbox.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>

#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-copy"
#endif
#include <wx/valnum.h>
#ifdef __clang__
#pragma clang diagnostic pop
#endif

#include <wx/xrc/xmlres.h>

#include "wx/config/option-id.h"
#include "wx/config/option-proxy.h"
#include "wx/config/option.h"
#include "wx/dialogs/base-dialog.h"
#include "wx/rpi.h"
#include "wx/wayland.h"
#include "components/filters_dlssnr/dlssnr.h"
#include "wx/widgets/option-validator.h"
#include "wx/widgets/slider-value-label.h"
#include "wx/widgets/spin-value-ctrl.h"
#include "wx/macsandbox.h"

#include "components/filters_agb/filters_agb.h"
#include "components/filters_cgb/filters_cgb.h"
#include "wx/widgets/render-plugin.h"
#include "wx/wxvbam.h"

#ifdef VBAM_RPI_PROXY_SUPPORT
#include "wx/rpi-proxy/RpiProxyClient.h"
#endif

#ifdef ENABLE_SDL3
#include <SDL3/SDL.h>
#else
#include <SDL.h>
#endif

#if defined(HAVE_WAYLAND_SUPPORT)
#include <gdk/gdkwayland.h>
#include <wayland-client.h>
#endif

namespace dialogs {

namespace {

class SDLDevicesValidator : public widgets::OptionValidator {
public:
    SDLDevicesValidator() : widgets::OptionValidator(config::OptionID::kSDLRenderer) {}
    ~SDLDevicesValidator() override = default;

private:
    // OptionValidator implementation.
    wxObject* Clone() const override { return new SDLDevicesValidator(); }

    bool IsWindowValueValid() override { return true; }

    bool WriteToWindow() override {
        wxChoice* choice = wxDynamicCast(GetWindow(), wxChoice);
        VBAM_CHECK(choice);

        const wxString& device_id = option()->GetString();
        for (size_t i = 0; i < choice->GetCount(); i++) {
            const wxString& choide_id =
                dynamic_cast<wxStringClientData*>(choice->GetClientObject(i))->GetData();
            if (device_id == choide_id) {
                choice->SetSelection(i);
                return true;
            }
        }

        // There may be no devices at all (classic Mac OS has none to list).
        choice->SetSelection(choice->GetCount() == 0 ? wxNOT_FOUND : 0);
        return true;
    }

    bool WriteToOption() override {
        const wxChoice* choice = wxDynamicCast(GetWindow(), wxChoice);
        VBAM_CHECK(choice);
        const int selection = choice->GetSelection();
        if (selection == wxNOT_FOUND) {
            return option()->SetString(wxEmptyString);
        }

        return option()->SetString(
            dynamic_cast<wxStringClientData*>(choice->GetClientObject(selection))->GetData());
    }
};

// Custom validator for the kDispScale option.
//
// We extend wxFloatingPointValidator only for its UI plumbing (Clone(), the
// numeric-key filter); parsing and formatting of the value are handled here so
// the validator accepts both '.' and ',' as decimal separators regardless of
// the user's locale. See
// https://github.com/visualboyadvance-m/visualboyadvance-m/issues/836
class ScaleValidator : public wxFloatingPointValidator<double>,
                       public config::Option::Observer {
public:
    ScaleValidator()
        : wxFloatingPointValidator<double>(&value_),
          config::Option::Observer(config::OptionID::kDispScale),
          value_(option()->GetDouble()) {
        // Let wxFloatingPointValidator do the hard work.
        SetMin(option()->GetDoubleMin());
        SetMax(option()->GetDoubleMax());
        SetPrecision(1);
    }
    ~ScaleValidator() override = default;

    // Returns a copy of the object.
    wxObject* Clone() const override { return new ScaleValidator(); }
private:
    // wxValidator implementation.
    bool TransferFromWindow() final {
        wxTextCtrl* ctrl = wxDynamicCast(GetWindow(), wxTextCtrl);
        if (!ctrl) {
            // Not a text control? Fall back to base behavior.
            if (!wxFloatingPointValidator<double>::TransferFromWindow()) {
                wxLogWarning(_("Invalid value for Default magnification."));
                return false;
            }
            return option()->SetDouble(value_);
        }

        wxString text = ctrl->GetValue();
        text.Trim(true).Trim(false);
        if (text.empty()) {
            wxLogWarning(_("Invalid value for Default magnification."));
            return false;
        }

        // Accept either the C locale separator '.' or any system-locale
        // separator ',' . wxFloatingPointValidator's own round-trip
        // (format-with-locale -> parse-with-locale) is unreliable across
        // wxWidgets versions when the user's display locale uses ',' and
        // LC_NUMERIC disagrees -- the same string the validator wrote can
        // be rejected on parse, which silently breaks the OK button.
        double parsed = 0.0;
        bool ok = text.ToDouble(&parsed);          // locale-aware
        if (!ok) ok = text.ToCDouble(&parsed);     // C locale
        if (!ok) {
            wxString normalized = text;
            normalized.Replace(wxT(","), wxT("."));
            ok = normalized.ToCDouble(&parsed);
        }
        if (!ok) {
            wxLogWarning(_("Invalid value for Default magnification."));
            return false;
        }
        if (parsed < option()->GetDoubleMin() ||
            parsed > option()->GetDoubleMax()) {
            wxLogWarning(_("Invalid value for Default magnification."));
            return false;
        }
        value_ = parsed;
        return option()->SetDouble(value_);
    }

    bool TransferToWindow() final {
        value_ = option()->GetDouble();
        // Format with the C locale ('.') unconditionally so the field never
        // contains a separator the parse step might reject. wxString::FromCDouble
        // is locale-independent.
        wxTextCtrl* ctrl = wxDynamicCast(GetWindow(), wxTextCtrl);
        if (!ctrl) return wxFloatingPointValidator<double>::TransferToWindow();
        ctrl->ChangeValue(wxString::FromCDouble(value_, 1));
        return true;
    };

#if WX_HAS_VALIDATOR_SET_WINDOW_OVERRIDE
    void SetWindow(wxWindow* window) final {
        wxFloatingPointValidator<double>::SetWindow(window);
    }
#endif

    // config::Option::Observer implementation.
    void OnValueChanged() final { TransferToWindow(); }

    // A local value used for configuration.
    double value_;
};

// Validator for a wxChoice with a Filter value.
class FilterValidator : public widgets::OptionValidator {
public:
    FilterValidator() : OptionValidator(config::OptionID::kDispFilter) {}
    ~FilterValidator() override = default;

private:
    // OptionValidator implementation.
    wxObject* Clone() const override { return new FilterValidator(); }

    bool IsWindowValueValid() override { return true; }

    bool WriteToWindow() override {
        wxDynamicCast(GetWindow(), wxChoice)
            ->SetSelection(static_cast<int>(option()->GetFilter()));
        return true;
    }

    bool WriteToOption() override {
        const int selection =
            wxDynamicCast(GetWindow(), wxChoice)->GetSelection();
        if (selection == wxNOT_FOUND) {
            return false;
        }

        if (static_cast<size_t>(selection) >= option()->GetEnumMax()) {
            return false;
        }

        return option()->SetFilter(static_cast<config::Filter>(selection));
    }
};

// Validator for a wxChoice with an Interframe value.
class InterframeValidator : public widgets::OptionValidator {
public:
    InterframeValidator() : OptionValidator(config::OptionID::kDispIFB) {}
    ~InterframeValidator() override = default;

private:
    // OptionValidator implementation.
    wxObject* Clone() const override { return new InterframeValidator(); }

    bool IsWindowValueValid() override { return true; }

    bool WriteToWindow() override {
        wxDynamicCast(GetWindow(), wxChoice)
            ->SetSelection(static_cast<int>(option()->GetInterframe()));
        return true;
    }

    bool WriteToOption() override {
        const int selection =
            wxDynamicCast(GetWindow(), wxChoice)->GetSelection();
        if (selection == wxNOT_FOUND) {
            return false;
        }

        if (static_cast<size_t>(selection) >= option()->GetEnumMax()) {
            return false;
        }

        return option()->SetInterframe(
            static_cast<config::Interframe>(selection));
    }
};

// Validator for a wxRadioButton with a RenderMethod value.
class RenderValidator : public widgets::OptionValidator {
public:
    explicit RenderValidator(config::RenderMethod render_method)
        : OptionValidator(config::OptionID::kDispRenderMethod),
          render_method_(render_method) {
        VBAM_CHECK(render_method != config::RenderMethod::kLast);
    }
    ~RenderValidator() override = default;

private:
    // OptionValidator implementation.
    wxObject* Clone() const override {
        return new RenderValidator(render_method_);
    }

    bool IsWindowValueValid() override { return true; }

    bool WriteToWindow() override {
        wxDynamicCast(GetWindow(), wxRadioButton)
            ->SetValue(option()->GetRenderMethod() == render_method_);
        return true;
    }

    bool WriteToOption() override {
        if (wxDynamicCast(GetWindow(), wxRadioButton)->GetValue()) {
            return option()->SetRenderMethod(render_method_);
        }

        return true;
    }

    const config::RenderMethod render_method_;
};

// The renderer the dialog's one "OpenGL" choice stands for. OpenGL ES where it
// is built (ENABLE_GLES): it is the only GL there is on Android, and elsewhere
// it is ahead of desktop OpenGL in the renderer priority, drawing through a
// shader where the OpenGL panel is fixed-function. Desktop OpenGL where GLES is
// not built, or where GLES failed to initialize this session.
config::RenderMethod GlRenderMethod() {
#if defined(VBAM_ENABLE_GLES)
#if !defined(NO_OGL) && !defined(__ANDROID__)
    // (Not on Wayland without the wx EGL canvas, where desktop OpenGL cannot
    // run and would be drawn by the OpenGL ES panel anyway.)
    GameArea* ga = wxGetApp().frame ? wxGetApp().frame->GetPanel() : nullptr;
    bool desktop_gl = true;
#if defined(HAVE_WAYLAND_SUPPORT) && !defined(HAVE_WAYLAND_EGL)
    desktop_gl = !IsWayland();
#endif
    if (desktop_gl && ga && ga->RenderMethodInitFailed(config::RenderMethod::kGLES))
        return config::RenderMethod::kOpenGL;
#endif
    return config::RenderMethod::kGLES;
#else
    return config::RenderMethod::kOpenGL;
#endif
}

// Whether the "OpenGL" choice is offered: there is a GL renderer that can run
// here. Desktop OpenGL does not run on a native Wayland client without the wx
// EGL canvas, OpenGL ES there only with libwayland-egl
// (VBAM_GLES_WAYLAND_PANEL), and Android has only GLES (wxQt has no wxGLCanvas
// for the desktop-GL panel).
bool GlRenderMethodAvailable() {
#if defined(__ANDROID__)
#if defined(VBAM_ENABLE_GLES)
    return true;
#else
    return false;
#endif
#elif defined(NO_OGL) && !defined(VBAM_ENABLE_GLES)
    return false;
#elif defined(HAVE_WAYLAND_SUPPORT) && !defined(HAVE_WAYLAND_EGL) && \
    !defined(VBAM_GLES_WAYLAND_PANEL)
    return !IsWayland();
#else
    return true;
#endif
}

// Validator for the "OpenGL" radio: checked for either GL renderer, and saves
// whichever GlRenderMethod() picks.
class GlRenderValidator : public widgets::OptionValidator {
public:
    GlRenderValidator() : OptionValidator(config::OptionID::kDispRenderMethod) {}
    ~GlRenderValidator() override = default;

private:
    // OptionValidator implementation.
    wxObject* Clone() const override { return new GlRenderValidator(); }

    bool IsWindowValueValid() override { return true; }

    bool WriteToWindow() override {
        const config::RenderMethod m = option()->GetRenderMethod();
        bool gl = m == config::RenderMethod::kOpenGL;
#if defined(VBAM_ENABLE_GLES)
        gl = gl || m == config::RenderMethod::kGLES;
#endif
        wxDynamicCast(GetWindow(), wxRadioButton)->SetValue(gl);
        return true;
    }

    bool WriteToOption() override {
        if (wxDynamicCast(GetWindow(), wxRadioButton)->GetValue()) {
            return option()->SetRenderMethod(GlRenderMethod());
        }

        return true;
    }
};

// Validator for a wxRadioButton with a ColorCorrectionProfile value.
class ColorCorrectionProfileValidator : public widgets::OptionValidator {
public:
    explicit ColorCorrectionProfileValidator(config::ColorCorrectionProfile color_correction_profile)
        : OptionValidator(config::OptionID::kDispColorCorrectionProfile),
          color_correction_profile_(color_correction_profile) {
        VBAM_CHECK(color_correction_profile != config::ColorCorrectionProfile::kLast);
    }
    ~ColorCorrectionProfileValidator() override = default;

private:
    // OptionValidator implementation.
    wxObject* Clone() const override {
        return new ColorCorrectionProfileValidator(color_correction_profile_);
    }

    bool IsWindowValueValid() override { return true; }

    bool WriteToWindow() override {
        wxDynamicCast(GetWindow(), wxRadioButton)
            ->SetValue(option()->GetColorCorrectionProfile() == color_correction_profile_);
        return true;
    }

    bool WriteToOption() override {
        if (wxDynamicCast(GetWindow(), wxRadioButton)->GetValue()) {
            return option()->SetColorCorrectionProfile(color_correction_profile_);
        }

        return true;
    }

    const config::ColorCorrectionProfile color_correction_profile_;
};

class PluginSelectorValidator : public widgets::OptionValidator {
public:
    PluginSelectorValidator()
        : widgets::OptionValidator(config::OptionID::kDispFilterPlugin) {}
    ~PluginSelectorValidator() override = default;

private:
    // widgets::OptionValidator implementation.
    wxObject* Clone() const override { return new PluginSelectorValidator(); }

    bool IsWindowValueValid() override { return true; }

    bool WriteToWindow() override {
        wxChoice* plugin_selector = wxDynamicCast(GetWindow(), wxChoice);
        VBAM_CHECK(plugin_selector);
        const wxString selected_plugin = option()->GetString();
        for (size_t i = 0; i < plugin_selector->GetCount(); i++) {
            const wxString& plugin_data =
                dynamic_cast<wxStringClientData*>(
                    plugin_selector->GetClientObject(i))
                    ->GetData();
            if (plugin_data == selected_plugin) {
                plugin_selector->SetSelection(i);
                return true;
            }
        }
        return false;
    }

    bool WriteToOption() override {
        wxChoice* plugin_selector = wxDynamicCast(GetWindow(), wxChoice);
        VBAM_CHECK(plugin_selector);
        const wxString& selected_window_plugin =
            dynamic_cast<wxStringClientData*>(
                plugin_selector->GetClientObject(
                    plugin_selector->GetSelection()))
                ->GetData();
        bool result = option()->SetString(selected_window_plugin);

        // Also set the filter type to Plugin when a plugin is selected
        if (!selected_window_plugin.empty()) {
            OPTION(kDispFilter) = config::Filter::kPlugin;
        }
        return result;
    }
};

// Validator for a widgets::SpinValueCtrl with a kDouble, kInt or kUnsigned
// Option. A box showing its special text ("Profile", "Off") writes
// `special_value`, and any option value below the box's minimum shows it.
class SpinValueValidator : public widgets::OptionValidator {
public:
    SpinValueValidator(config::OptionID option_id, double special_value)
        : widgets::OptionValidator(option_id), special_value_(special_value) {
        VBAM_CHECK(option()->is_double() || option()->is_int() || option()->is_unsigned());
    }
    ~SpinValueValidator() override = default;

private:
    // widgets::OptionValidator implementation.
    wxObject* Clone() const override {
        return new SpinValueValidator(option()->id(), special_value_);
    }

    bool IsWindowValueValid() override { return true; }

    bool WriteToWindow() override {
        widgets::SpinValueCtrl* ctrl = dynamic_cast<widgets::SpinValueCtrl*>(GetWindow());
        VBAM_CHECK(ctrl);
        double value;
        if (option()->is_double())
            value = option()->GetDouble();
        else if (option()->is_int())
            value = option()->GetInt();
        else
            value = option()->GetUnsigned();
        ctrl->SetValue(value < ctrl->GetMin() ? ctrl->GetMin() : value);
        return true;
    }

    bool WriteToOption() override {
        const widgets::SpinValueCtrl* ctrl =
            dynamic_cast<const widgets::SpinValueCtrl*>(GetWindow());
        VBAM_CHECK(ctrl);
        const double value = ctrl->IsSpecialValue() ? special_value_ : ctrl->GetValue();
        if (option()->is_double())
            return option()->SetDouble(value);
        if (option()->is_int())
            return option()->SetInt(static_cast<int32_t>(std::lround(value)));
        return option()->SetUnsigned(static_cast<uint32_t>(std::lround(std::max(value, 0.0))));
    }

    const double special_value_;
};

// Validator for a wxTextCtrl with a kString Option.
class StringTextValidator : public widgets::OptionValidator {
public:
    explicit StringTextValidator(config::OptionID option_id)
        : widgets::OptionValidator(option_id) {
        VBAM_CHECK(option()->is_string());
    }
    ~StringTextValidator() override = default;

private:
    // widgets::OptionValidator implementation.
    wxObject* Clone() const override { return new StringTextValidator(option()->id()); }

    bool IsWindowValueValid() override { return true; }

    bool WriteToWindow() override {
        wxTextCtrl* text = wxDynamicCast(GetWindow(), wxTextCtrl);
        VBAM_CHECK(text);
        text->ChangeValue(option()->GetString());
        return true;
    }

    bool WriteToOption() override {
        const wxTextCtrl* text = wxDynamicCast(GetWindow(), wxTextCtrl);
        VBAM_CHECK(text);
        return option()->SetString(text->GetValue().Strip(wxString::both));
    }
};

}  // namespace

// static
DisplayConfig* DisplayConfig::NewInstance(wxWindow* parent) {
    VBAM_CHECK(parent);
    return new DisplayConfig(parent);
}

DisplayConfig::DisplayConfig(wxWindow* parent)
    : BaseDialog(parent, "DisplayConfig"),
      tab_loaded_(kTabCount, false),
      dlss_nr_observer_(config::OptionID::kDispDlssNr,
                        [this](config::Option* o) {
                            SetDlssNrControlsEnabled(o->GetBool());
                            ApplyDlssNrToRenderMethods(o->GetBool());
                        }),
      filter_observer_(config::OptionID::kDispFilter,
                       std::bind(&DisplayConfig::OnFilterChanged,
                                 this,
                                 std::placeholders::_1)),
      interframe_observer_(config::OptionID::kDispIFB,
                           std::bind(&DisplayConfig::OnInterframeChanged,
                                     this,
                                     std::placeholders::_1)) {
    notebook_ = GetValidatedChild<wxNotebook>("DisplayConfigNotebook");


    Bind(wxEVT_SHOW, &DisplayConfig::OnDialogShowEvent, this, GetId());

    // Filter, interframe blending and the LCD correction controls apply as soon
    // as they change, so Cancel and the window close box have to put the
    // snapshot back. Escape routes through wxID_CANCEL as well.
    Bind(wxEVT_BUTTON, [this](wxCommandEvent& ev) {
        RestoreLiveOptions();
        ev.Skip();
    }, wxID_CANCEL);
    Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent& ev) {
        RestoreLiveOptions();
        ev.Skip();
    });
}

bool DisplayConfig::LoadLazyTab(int index) {
    if (index < 0 || index >= kTabCount || tab_loaded_[index]) {
        return false;
    }

    // Tabs must be added in order (0, 1, 2, ...) because we use
    // wxNotebook::AddPage. The preload queue and OnFirstShow both load in
    // ascending order, so this holds.
    if (index != static_cast<int>(notebook_->GetPageCount())) {
        // Out-of-order request: load any earlier missing tabs first.
        for (int i = 0; i < index; ++i) {
            if (!tab_loaded_[i]) {
                LoadLazyTab(i);
            }
        }
    }

    struct TabSpec {
        const wxChar* xrc_name;
        const wxChar* tab_label;
        void (DisplayConfig::*init)();
    };
    static const TabSpec kSpecs[kTabCount] = {
        {wxT("DisplayConfigBasicPanel"),           wxT("Basic"),           &DisplayConfig::InitBasicTab},
        {wxT("DisplayConfigBitDepthPanel"),        wxT("Bit Depth"),       &DisplayConfig::InitBitDepthTab},
        {wxT("DisplayConfigColorCorrectionPanel"), wxT("Color Correction"),&DisplayConfig::InitColorCorrectionTab},
        {wxT("DisplayConfigHdrPanel"),             wxT("HDR"),             &DisplayConfig::InitHdrTab},
        {wxT("DisplayConfigSpeedPanel"),           wxT("Speed"),           &DisplayConfig::InitSpeedTab},
        {wxT("DisplayConfigOSDPanel"),             wxT("On-Screen Display"),&DisplayConfig::InitOSDTab},
        {wxT("DisplayConfigZoomPanel"),            wxT("Zoom"),            &DisplayConfig::InitZoomTab},
        {wxT("DisplayConfigDlssNrPanel"),          wxT("DLSS-NR"),         &DisplayConfig::InitDlssNrTab},
    };

    // The DLSS-NR controls only mean anything where libnr_frame is part of the
    // build, so leave the tab out otherwise rather than offer controls that
    // cannot do anything.
    if (index == kTabDlssNr && !dlssnr::Available()) {
        tab_loaded_[index] = true;
        return true;
    }

    const TabSpec& spec = kSpecs[index];
    wxPanel* panel = wxXmlResource::Get()->LoadPanel(notebook_, spec.xrc_name);
    if (!panel) {
        wxLogError(_("Failed to load DisplayConfig tab '%s'"), spec.xrc_name);
        return false;
    }
    if (index == kTabHdr) {
        // UpdateHdrTabVisibility() decides whether it goes in the notebook.
        hdr_page_ = panel;
        panel->Hide();
    } else {
        notebook_->AddPage(panel, wxGetTranslation(spec.tab_label));
    }
    tab_loaded_[index] = true;
    (this->*spec.init)();
    if (index == kTabHdr) {
        UpdateHdrTabVisibility();
    }

    // Re-fit: page count just changed.
    Fit();
    return true;
}

void DisplayConfig::InitBasicTab() {
    // Render-method radio buttons. Record each radio that actually exists on
    // this build/platform so UpdateRenderMethodVisibility() can show/hide just
    // those (the statically #ifdef-hidden ones below are never recorded, so they
    // stay hidden).
#if defined(__WXMSW__)
    // On a machine with no hardware GPU only the Simple (software) renderer
    // works; every GPU-backed method fails to initialize. Offer only the Simple
    // radio there. Radios that aren't recorded below stay hidden, since
    // UpdateRenderMethodVisibility() only ever touches recorded ones.
    bool gpu_absent = !VbamWindowsHasHardwareGpu();
#else
    bool gpu_absent = false;
#endif

    render_method_radios_.clear();
    auto add_radio = [this, gpu_absent](const char* name, config::RenderMethod m) {
        if (gpu_absent && m != config::RenderMethod::kSimple) {
            GetValidatedChild(name)->Hide();
            return;
        }
        GetValidatedChild(name)->SetValidator(RenderValidator(m));
        render_method_radios_.push_back({name, m});
    };

    add_radio("OutputSimple", config::RenderMethod::kSimple);

#if defined(__WXRETRO68__)
    add_radio("OutputQuickDraw", config::RenderMethod::kQuickDraw);
#else
    GetValidatedChild("OutputQuickDraw")->Hide();
#endif

    // Android has no working SDL video or desktop-OpenGL output (see
    // NewPanelForRenderMethod); the accelerated choice there is GLES, which the
    // "OpenGL" radio below stands for.
#if defined(__ANDROID__)
    GetValidatedChild("OutputSDL")->Hide();
#else
    add_radio("OutputSDL", config::RenderMethod::kSDL);
#endif

    // Quartz2D is no longer a separate choice: on macOS the Simple renderer is
    // backed by the Quartz2D driver automatically, so there is no OutputQuartz2D
    // radio anymore.
#if defined(__WXMAC__) && !defined(NO_METAL)
    add_radio("OutputMetal", config::RenderMethod::kMetal);
#else
    GetValidatedChild("OutputMetal")->Hide();
#endif

    // One "OpenGL" choice for both GL renderers: GlRenderMethod() picks which.
    if (GlRenderMethodAvailable() && !gpu_absent) {
        GetValidatedChild("OutputOpenGL")->SetValidator(GlRenderValidator());
        render_method_radios_.push_back({"OutputOpenGL", GlRenderMethod()});
    } else {
        GetValidatedChild("OutputOpenGL")->Hide();
    }

#if defined(__WXMSW__) && !defined(NO_D3D)
    add_radio("OutputDirect3D", config::RenderMethod::kDirect3d);
#else
    GetValidatedChild("OutputDirect3D")->Hide();
#endif

#if defined(__WXMSW__) && !defined(NO_D3D12)
    // Direct3D 12 needs Windows 10+. On older Windows the renderer is disabled
    // (it falls back to Direct3D 9), so hide the radio there so it can't be
    // picked -- mirroring the run-time gating of the Vulkan radio below.
    if (VbamWindowsIsWin10OrGreater())
        add_radio("OutputDirect3D12", config::RenderMethod::kDirect3d12);
    else
        GetValidatedChild("OutputDirect3D12")->Hide();
#else
    GetValidatedChild("OutputDirect3D12")->Hide();
#endif

#ifndef NO_VULKAN
    // Offer Vulkan only when its loader is actually present at run time (it is
    // delay-loaded on Windows and may be absent). When it is not, hide the radio
    // so it cannot be selected; the renderer fallbacks skip it too.
    if (VbamVulkanRuntimeAvailable())
        add_radio("OutputVulkan", config::RenderMethod::kVulkan);
    else
        GetValidatedChild("OutputVulkan")->Hide();
#else
    GetValidatedChild("OutputVulkan")->Hide();
#endif

    // Hide renderers that can't present the active HDR / 10-bit deep-color
    // feature (and re-show them when it is turned off). Recomputed on every
    // HDR/deep-color toggle, so nothing stays hidden once the user unchecks.
    UpdateRenderMethodVisibility();

    // And disable the ones DLSS-NR rules out while it is on.
    ApplyDlssNrToRenderMethods(DlssNrChecked());

    sdlrenderer_label_ = GetValidatedChild<wxControl>("SDLRendererLab");
    sdlrenderer_selector_ = GetValidatedChild<wxChoice>("SDLRenderer");
    sdlrenderer_selector_->SetValidator(SDLDevicesValidator());

    sdlpixelart_checkbox_ = GetValidatedChild<wxControl>("SDLPixelArt");
    // The SDL3 pixel-art scaler is disabled until further investigation: hide the
    // checkbox unconditionally and do not bind it to the option, regardless of
    // ENABLE_SDL3 / HAVE_SDL3_PIXELART support.
    sdlpixelart_checkbox_->Hide();

    // Bind event handlers to all output module radio buttons.
    GetValidatedChild("OutputSimple")->Bind(wxEVT_RADIOBUTTON,
        &DisplayConfig::UpdateSDLOptionsVisibility, this);
#if defined(__WXRETRO68__)
    GetValidatedChild("OutputQuickDraw")->Bind(wxEVT_RADIOBUTTON,
        &DisplayConfig::UpdateSDLOptionsVisibility, this);
#endif
#if !defined(__ANDROID__)
    GetValidatedChild("OutputSDL")->Bind(wxEVT_RADIOBUTTON,
        &DisplayConfig::UpdateSDLOptionsVisibility, this);
#endif
#if defined(__WXMAC__) && !defined(NO_METAL)
    GetValidatedChild("OutputMetal")->Bind(wxEVT_RADIOBUTTON,
        &DisplayConfig::UpdateSDLOptionsVisibility, this);
#endif
    if (GlRenderMethodAvailable()) {
        GetValidatedChild("OutputOpenGL")->Bind(wxEVT_RADIOBUTTON,
            &DisplayConfig::UpdateSDLOptionsVisibility, this);
    }
#if defined(__WXMSW__) && !defined(NO_D3D)
    GetValidatedChild("OutputDirect3D")->Bind(wxEVT_RADIOBUTTON,
        &DisplayConfig::UpdateSDLOptionsVisibility, this);
#endif
#if defined(__WXMSW__) && !defined(NO_D3D12)
    GetValidatedChild("OutputDirect3D12")->Bind(wxEVT_RADIOBUTTON,
        &DisplayConfig::UpdateSDLOptionsVisibility, this);
#endif
#ifndef NO_VULKAN
    GetValidatedChild("OutputVulkan")->Bind(wxEVT_RADIOBUTTON,
        &DisplayConfig::UpdateSDLOptionsVisibility, this);
#endif

    // Filter / plugin selectors.
    filter_selector_ = GetValidatedChild<wxChoice>("Filter");
    filter_selector_->SetValidator(FilterValidator());
    filter_selector_->Bind(wxEVT_CHOICE, &DisplayConfig::UpdatePlugin, this);
    filter_selector_->Bind(wxEVT_CHOICE, &DisplayConfig::ApplyLive, this);

    plugin_dir_label_ = GetValidatedChild<wxControl>("PluginDirLab");
    plugin_dir_picker_ = GetValidatedChild<wxDirPickerCtrl>("PluginDir");
    plugin_label_ = GetValidatedChild<wxControl>("PluginLab");
    plugin_selector_ = GetValidatedChild<wxChoice>("Plugin");
    plugin_selector_->Bind(wxEVT_CHOICE, &DisplayConfig::OnPluginSelected, this);

    const wxString config_plugin_dir = OPTION(kDispPluginDir);
    if (!config_plugin_dir.empty()) {
        plugin_dir_picker_->SetPath(config_plugin_dir);
    } else {
        plugin_dir_picker_->SetPath(wxGetApp().GetPluginsDir());
    }

    plugin_dir_picker_->Bind(wxEVT_DIRPICKER_CHANGED, &DisplayConfig::OnPluginDirChanged, this);

    interframe_selector_ = GetValidatedChild<wxChoice>("IFB");
    interframe_selector_->SetValidator(InterframeValidator());
    interframe_selector_->Bind(wxEVT_CHOICE, &DisplayConfig::ApplyLive, this);

    // HDR / deep-color controls. HDR is for the HDR-capable platforms; X11
    // (Linux/BSD) gets the 10-bit deep-color SDR option instead.
    wxCheckBox*   hdr_check    = GetValidatedChild<wxCheckBox>("HDR");
    wxStaticText* hdr_warning  = GetValidatedChild<wxStaticText>("HDRNoEffectWarning");
    wxCheckBox*   deep_check   = GetValidatedChild<wxCheckBox>("DeepColor");
    wxStaticText* deep_warning = GetValidatedChild<wxStaticText>("DeepColorNoEffectWarning");

    bool is_x11 = false;
#ifdef __WXGTK__
    is_x11 = !IsWayland();
#endif

    // HDR vs 10-bit deep color: X11 (Linux/BSD) has no per-window HDR, so it gets
    // the 10-bit deep-color SDR toggle; the HDR-capable platforms get the HDR
    // toggle. Exactly one is shown.
    //
    // Both toggles are two-state: checked = "auto" (honor it whenever the display
    // and a renderer can present it), unchecked = "off". The default is auto.
    // Nothing turns the option off automatically -- a renderer that cannot present
    // the feature falls back at runtime but leaves the option in auto, so the
    // checkbox stays checked and a warning is shown. Only the user unchecking it
    // sets it off (and the warning then hides); re-checking returns it to auto and
    // re-probes.
    //
    // The checkbox is shown only when the startup capability probe
    // (hdr::HdrAvailable()/hdr::DeepColor10Available()) found the feature usable
    // on this platform and display. When the probe found nothing -- platform has
    // no per-window HDR, no 10-bit visual, etc. -- there is nothing to toggle, so
    // the checkbox is hidden and only the warning is shown. A mid-session renderer
    // fallback (the probe succeeded but every capable renderer later failed) is
    // distinct: there the checkbox stays visible so the user can turn it off.
    GameArea* ga = wxGetApp().frame ? wxGetApp().frame->GetPanel() : nullptr;
    if (is_x11) {
        hdr_check->Hide();
        hdr_warning->Hide();

        // Sets the deep-color warning label, overriding the XRC default only for
        // the XWayland-fallback case.
        auto set_deep_warning_label = [deep_warning]() {
            if (VbamWaylandNoNativeRenderer()) {
                // Wayland session with no native renderer fell back to XWayland,
                // which can present neither HDR nor 10-bit SDR.
                deep_warning->SetLabel(
                    _("Neither HDR nor 10-bit SDR is available: no native "
                      "Wayland (Vulkan) renderer was found, so the display fell "
                      "back to XWayland (8-bit SDR only)."));
            }
        };

        if (!hdr::DeepColor10Available()) {
            // Capability probe found no 10-bit support on this platform/display:
            // nothing to toggle, so hide the checkbox. An ordinary 8-bit screen
            // is not worth a warning -- there was never a 10-bit visual for the
            // runtime test to fail on. Only warn for the XWayland-fallback case
            // (no native renderer), which is an actionable "no native renderer"
            // condition rather than a plain non-10-bit display.
            deep_check->Hide();
            if (VbamWaylandNoNativeRenderer()) {
                set_deep_warning_label();
                deep_warning->Show(true);
            } else {
                deep_warning->Hide();
            }
        } else {
            // Applied live on toggle (no OK-deferred validator) so the renderer
            // checks run immediately and the user sees the result. Initialize the
            // checkbox from the saved option.
            deep_check->SetValue(OPTION(kDispDeepColor));

            // Warning shown only when deep color is on (auto) but it cannot
            // actually be presented (every capable renderer failed this session).
            auto update_deep_warning =
                [this, ga, deep_warning, set_deep_warning_label](bool checked) {
                const bool avail = ga ? ga->DeepColorEffectivelyAvailable()
                                      : hdr::DeepColor10Available();
                const bool show = checked && !avail;
                if (show)
                    set_deep_warning_label();
                deep_warning->Show(show);
                Layout();
            };
            update_deep_warning(OPTION(kDispDeepColor));
            deep_check->Bind(wxEVT_CHECKBOX,
                             [this, ga, update_deep_warning](wxCommandEvent& ev) {
                const bool on = ev.IsChecked();
                if (on && ga)
                    ga->ResetDeepColorRevert();  // clear session revert so re-probe is honored
                OPTION(kDispDeepColor) = on;     // apply now: resets the panel + re-runs the checks
                update_deep_warning(on);
                // Re-show/switch renderers; also re-selects the radio and syncs
                // the SDL backend picker (re-filtered, so a now-hidden backend
                // drops to "default").
                UpdateRenderMethodVisibility();
                ev.Skip();
            });
        }
    } else {
        deep_check->Hide();
        deep_warning->Hide();

        // All four HDR brightness/tone sliders (white, peak, highlight knee,
        // shadow contrast) feed only the HDR encode, so enable them only when HDR
        // is effectively active -- they're disabled in SDR (and 10-bit-SDR).
        //
        // The sliders live on the HDR tab, which is loaded lazily and
        // independently of this one -- during idle preload the Basic tab is built
        // first, so they may not exist yet. Look them up tolerantly (FindWindow,
        // not the asserting GetValidatedChild): when the HDR tab is built it sets
        // their initial enabled state itself, and a live HDR toggle updates them
        // here only if they are already present.
        auto enable_hdr_sliders = [this](bool active) {
            for (const char* n : {"HDRReferenceWhite", "HDRPeakBrightness",
                                  "HDRHighlightKnee", "HDRShadowContrast"})
                if (wxWindow* slider = FindWindow(n))
                    slider->Enable(active);
        };

        if (!hdr::HdrAvailable()) {
            // Capability probe found no HDR support on this platform/display:
            // nothing to toggle, so hide the checkbox but keep the warning.
            // Exception: when HDR is unavailable only because the user turned it
            // off (in KDE, via the Windows HDR toggle, or the macOS System
            // Settings HDR toggle), hide the warning too -- it's a deliberate
            // choice, not a missing capability, so a "no effect" warning would be
            // noise.
            hdr_check->Hide();
#if defined(__ANDROID__)
            // Android has no HDR support in the port yet: the startup probe has
            // no Android branch, so HDR always reads as unavailable regardless
            // of what the device's display can actually do. Suppress the "no
            // effect" warning until real support lands -- it would show on every
            // device, including HDR-capable ones, with nothing to act on.
            hdr_warning->Hide();
#elif defined(__WXMSW__) && defined(WINXP)
            // The 32-bit XP-compat build has no HDR-capable renderer (no
            // D3D11/D3D12/Vulkan) and cannot probe the display's HDR state (the
            // DXGI 1.6 / DisplayConfig advanced-color APIs are absent from the
            // WINVER 0x0501 toolchain), so it can neither present HDR nor tell
            // "HDR off" from "no HDR support". Suppress the "no effect" warning
            // that the modern builds show for a genuinely HDR-less display --
            // here it would be constant noise with nothing the user can act on.
            hdr_warning->Hide();
#else
            // A software-only display adapter (e.g. the Microsoft Basic Display
            // Driver on a box with no GPU) falls back to the Simple renderer,
            // which has no HDR path regardless of the monitor's capability. Like
            // the WINXP case above, that is not something the user can act on
            // from here, so suppress the "no effect" warning rather than nagging.
            bool no_hdr_renderer = false;
#if defined(__WXMSW__)
            no_hdr_renderer = !VbamWindowsHasHardwareGpu();
#endif
            hdr_warning->Show(!no_hdr_renderer && !KdeHdrDisabled() &&
                              !hdr::WindowsHdrDisabled() && !hdr::MacosHdrDisabled());
#endif
            enable_hdr_sliders(false);
        } else {
            // Applied live on toggle (no OK-deferred validator) so the renderer
            // checks run immediately. Initialize from the saved option.
            hdr_check->SetValue(OPTION(kDispHDR));

            // While the profile is in auto mode, an HDR toggle retargets it
            // (Rec2020 for HDR, sRGB for SDR). SetValue() doesn't fire the radio
            // event, so this doesn't clear auto mode.
            // The profile radios are also on the (lazily loaded) Color Correction
            // tab, so look them up tolerantly. This only mirrors the auto-chosen
            // profile into the radio UI; the profile option itself is updated by
            // the auto-follow when kDispHDR changes, so when that tab is built it
            // selects the right radio from the option regardless.
            auto retarget_profile = [this](bool checked) {
                if (OPTION(kDispColorCorrectionAuto)) {
                    const char* name = checked ? "ColorProfileRec2020" : "ColorProfileSRGB";
                    if (auto* rb = wxDynamicCast(FindWindow(name), wxRadioButton))
                        rb->SetValue(true);
                }
            };
            // Warning shown only when HDR is on (auto) but it cannot actually be
            // presented (every HDR renderer failed this session).
            auto update_hdr_warning =
                [this, ga, hdr_warning, enable_hdr_sliders](bool checked) {
                const bool avail = ga ? ga->HdrEffectivelyAvailable() : hdr::HdrAvailable();
                hdr_warning->Show(checked && !avail);
                enable_hdr_sliders(checked && avail);
                Layout();
            };
            update_hdr_warning(OPTION(kDispHDR));
            hdr_check->Bind(wxEVT_CHECKBOX,
                            [this, ga, retarget_profile, update_hdr_warning](wxCommandEvent& ev) {
                const bool on = ev.IsChecked();
                if (on && ga)
                    ga->ResetHdrRevert();  // clear session revert so re-probe is honored
                OPTION(kDispHDR) = on;     // apply now: resets the panel + re-runs the checks
                retarget_profile(on);
                update_hdr_warning(on);
                UpdateHdrTabVisibility();
                // Re-show/switch renderers; also re-selects the radio and syncs
                // the SDL backend picker (re-filtered, so a now-hidden backend
                // drops to "default").
                UpdateRenderMethodVisibility();
                ev.Skip();
            });
        }
    }
}

void DisplayConfig::InitBitDepthTab() {
    GetValidatedChild("BitDepth")
        ->SetValidator(
            widgets::OptionChoiceValidator(config::OptionID::kBitDepth));
}

void DisplayConfig::InitColorCorrectionTab() {
    wxWindow* color_profile_srgb = GetValidatedChild("ColorProfileSRGB");
    color_profile_srgb->SetValidator(
        ColorCorrectionProfileValidator(config::ColorCorrectionProfile::kSRGB));

    wxWindow* color_profile_dci = GetValidatedChild("ColorProfileDCI");
    color_profile_dci->SetValidator(
        ColorCorrectionProfileValidator(config::ColorCorrectionProfile::kDCI));

    wxWindow* color_profile_rec2020 = GetValidatedChild("ColorProfileRec2020");
    color_profile_rec2020->SetValidator(
        ColorCorrectionProfileValidator(config::ColorCorrectionProfile::kRec2020));

    switch (OPTION(kDispColorCorrectionProfile)) {
        case config::ColorCorrectionProfile::kSRGB:
            wxDynamicCast(color_profile_srgb, wxRadioButton)->SetValue(true);
            break;
        case config::ColorCorrectionProfile::kDCI:
            wxDynamicCast(color_profile_dci, wxRadioButton)->SetValue(true);
            break;
        case config::ColorCorrectionProfile::kRec2020:
            wxDynamicCast(color_profile_rec2020, wxRadioButton)->SetValue(true);
            break;
        default:
            wxLogError(_("Invalid color correction profile"));
    }

    // An explicit pick takes the profile out of auto mode (where it otherwise
    // follows HDR: sRGB for SDR, Rec2020 for HDR).
    auto clear_auto = [](wxCommandEvent& ev) {
        OPTION(kDispColorCorrectionAuto) = false;
        ev.Skip();
    };
    // Apply the profile as it changes rather than on OK. Only the newly checked
    // radio fires, and the unchecked validators write nothing. Bound before
    // clear_auto: wx runs dynamic handlers newest first, and the auto flag has
    // to be cleared before the profile write reaches UpdateLcdFilter(), which
    // consults it.
    color_profile_srgb->Bind(wxEVT_RADIOBUTTON, &DisplayConfig::ApplyLive, this);
    color_profile_dci->Bind(wxEVT_RADIOBUTTON, &DisplayConfig::ApplyLive, this);
    color_profile_rec2020->Bind(wxEVT_RADIOBUTTON, &DisplayConfig::ApplyLive, this);

    color_profile_srgb->Bind(wxEVT_RADIOBUTTON, clear_auto);
    color_profile_dci->Bind(wxEVT_RADIOBUTTON, clear_auto);
    color_profile_rec2020->Bind(wxEVT_RADIOBUTTON, clear_auto);

    // The XRC item order must match GbaFilterVariant / GbcFilterVariant.
    wxChoice* gba_variant = GetValidatedChild<wxChoice>("GBALCDFilterVariant");
    gba_variant->SetValidator(
        widgets::OptionChoiceValidator(config::OptionID::kGBALCDFilterVariant));

    wxChoice* gb_variant = GetValidatedChild<wxChoice>("GBLCDFilterVariant");
    gb_variant->SetValidator(
        widgets::OptionChoiceValidator(config::OptionID::kGBLCDFilterVariant));

    wxSlider* gba_darken_slider = GetValidatedChild<wxSlider>("GBADarken");
    gba_darken_slider->SetValidator(widgets::OptionUnsignedValidator(config::OptionID::kGBADarken));
    widgets::AttachSliderValueLabel(gba_darken_slider, "%", [] {
        config::Option::ByID(config::OptionID::kGBADarken)->ResetToDefault();
    });

    wxSlider* gbc_lighten_slider = GetValidatedChild<wxSlider>("GBCLighten");
    gbc_lighten_slider->SetValidator(widgets::OptionUnsignedValidator(config::OptionID::kGBLighten));
    widgets::AttachSliderValueLabel(gbc_lighten_slider, "%", [] {
        config::Option::ByID(config::OptionID::kGBLighten)->ResetToDefault();
    });

    // Grey out the slider for variants whose shader has no darken/lighten term.
    auto sync_slider_enable = [gba_variant, gb_variant, gba_darken_slider,
                               gbc_lighten_slider]() {
        // The choice has no selection until TransferDataToWindow() runs.
        const int gba_sel = gba_variant->GetSelection() == wxNOT_FOUND
                                ? static_cast<int>(OPTION(kGBALCDFilterVariant))
                                : gba_variant->GetSelection();
        const int gb_sel = gb_variant->GetSelection() == wxNOT_FOUND
                               ? static_cast<int>(OPTION(kGBLCDFilterVariant))
                               : gb_variant->GetSelection();
        gba_darken_slider->Enable(gbafilter_variant_has_darken(gba_sel));
        gbc_lighten_slider->Enable(gbcfilter_variant_has_lighten(gb_sel));
    };
    gba_variant->Bind(wxEVT_CHOICE, [sync_slider_enable](wxCommandEvent& ev) {
        sync_slider_enable();
        ev.Skip();
    });
    gb_variant->Bind(wxEVT_CHOICE, [sync_slider_enable](wxCommandEvent& ev) {
        sync_slider_enable();
        ev.Skip();
    });
    sync_slider_enable();

    // Apply the correction controls as they change rather than on OK.
    gba_variant->Bind(wxEVT_CHOICE, &DisplayConfig::ApplyLive, this);
    gb_variant->Bind(wxEVT_CHOICE, &DisplayConfig::ApplyLive, this);
    gba_darken_slider->Bind(wxEVT_SLIDER, &DisplayConfig::ApplyLive, this);
    gbc_lighten_slider->Bind(wxEVT_SLIDER, &DisplayConfig::ApplyLive, this);
}

void DisplayConfig::InitHdrTab() {
    // HDR brightness sliders (the HDR enable checkbox lives on the Basic tab).
    for (const auto& entry : {
             std::make_pair("HDRReferenceWhite", config::OptionID::kDispHDRReferenceWhite),
             std::make_pair("HDRPeakBrightness", config::OptionID::kDispHDRPeakBrightness),
             std::make_pair("HDRHighlightKnee",  config::OptionID::kDispHDRHighlightKnee),
             std::make_pair("HDRShadowContrast", config::OptionID::kDispHDRShadowContrast),
         }) {
        wxSlider* slider = GetValidatedChild<wxSlider>(entry.first);
        // Cap the peak-brightness slider at the display's actual peak when known
        // (macOS): higher values only clip/compress, and the option default is the
        // slider max, so this also makes the default resolve to the display peak.
        // Set the range before the validator loads the value so it isn't clamped
        // to the stale XRC max. 0 = unknown -> keep the XRC range.
        if (entry.second == config::OptionID::kDispHDRPeakBrightness) {
            if (const uint32_t dp = hdr::DisplayPeakNits())
                slider->SetRange(slider->GetMin(), static_cast<int>(dp));
        }
        slider->SetValidator(widgets::OptionUnsignedValidator(entry.second));
        widgets::AttachSliderValueLabel(
            slider, entry.second == config::OptionID::kDispHDRShadowContrast ? "%" : "",
            [id = entry.second] { config::Option::ByID(id)->ResetToDefault(); });
        slider->Bind(wxEVT_SLIDER, &DisplayConfig::ApplyLive, this);
    }

    // All four HDR brightness/tone sliders (white, peak, highlight knee, shadow
    // contrast) feed only the HDR encode (LumScale), so they have no effect in
    // SDR or 10-bit-SDR (deep color) modes. Set their initial enabled state to
    // match whether HDR is effectively active; on the HDR platforms the HDR
    // checkbox handler keeps it in sync as the user toggles, and on X11 (no HDR)
    // this leaves them disabled.
    {
        GameArea* ga = wxGetApp().frame ? wxGetApp().frame->GetPanel() : nullptr;
        const bool hdr_active = OPTION(kDispHDR) &&
            (ga ? ga->HdrEffectivelyAvailable() : hdr::HdrAvailable());
        for (const char* n : {"HDRReferenceWhite", "HDRPeakBrightness",
                              "HDRHighlightKnee", "HDRShadowContrast"})
            GetValidatedChild(n)->Enable(hdr_active);
    }
}

void DisplayConfig::UpdateHdrTabVisibility() {
    if (!hdr_page_) {
        return;
    }

    // The checkbox is hidden on X11 and wherever the startup probe found no
    // HDR. The Basic tab loads before this one, so it exists.
    const wxCheckBox* hdr_check = wxDynamicCast(FindWindow("HDR"), wxCheckBox);
    const bool show = hdr_check && hdr_check->IsShown() &&
                      hdr_check->IsEnabled() && hdr_check->GetValue();

    const int page = notebook_->FindPage(hdr_page_);
    if (show == (page != wxNOT_FOUND)) {
        return;
    }

    if (show) {
        // Right after Color Correction: the tabs before it are always in the
        // notebook, and the tabs load in order, so it is a page by now.
        notebook_->InsertPage(kTabColorCorrection + 1, hdr_page_,
                              _("HDR"));
    } else {
        if (notebook_->GetSelection() == page) {
            notebook_->SetSelection(kTabBasic);
        }
        notebook_->RemovePage(page);
        hdr_page_->Hide();
    }
}

void DisplayConfig::InitSpeedTab() {
    GetValidatedChild("FrameSkip")
        ->SetValidator(
            widgets::OptionIntValidator(config::OptionID::kPrefFrameSkip));
}

void DisplayConfig::InitOSDTab() {
    GetValidatedChild("SpeedIndicator")
        ->SetValidator(
            widgets::OptionChoiceValidator(config::OptionID::kPrefShowSpeed));
}

void DisplayConfig::InitZoomTab() {
    GetValidatedChild("DefaultScale")->SetValidator(ScaleValidator());
    GetValidatedChild("MaxScale")
        ->SetValidator(MakeIntValidator(&gopts.max_scale));
}

void DisplayConfig::OnDialogShowEvent(wxShowEvent& event) {
    wxCommandEvent dummy_event;

    if (event.IsShown()) {
        // Retake every time: the dialog instance is cached and reused.
        SnapshotLiveOptions();

        PopulatePluginOptions();

        // The validators have just set the radios from the options, which can
        // name a renderer DLSS-NR rules out (an older configuration).
        ApplyDlssNrToRenderMethods(DlssNrChecked());

        // Set initial SDL options visibility based on current selection
        wxRadioButton* sdl_button = wxDynamicCast(GetValidatedChild("OutputSDL"), wxRadioButton);
        if (sdl_button && sdl_button->GetValue()) {
            ShowSDLOptions();
            // Only fill renderer list when SDL output is selected
            // FillRendererList calls SDL_Init which can corrupt OpenGL rendering
            FillRendererList(dummy_event);
        } else {
            HideSDLOptions();
        }

        Fit();

        // BaseDialog restores any persisted size on this same wxEVT_SHOW, after
        // this handler returns (its handler runs later in the chain). That
        // restored size can be too narrow for the render-method radio row, or
        // too tall (it reserved space for the SDL sub-options that are hidden
        // this time). Defer the size reconciliation so it runs after the restore.
        CallAfter(&DisplayConfig::AdjustSizeOnShow);
    } else {
        StopPluginHandler();
        live_snapshot_taken_ = false;
    }

    // Let the event propagate.
    event.Skip();
}

void DisplayConfig::AdjustSizeOnShow() {
    if (render_method_radios_.empty())
        return;
    wxWindow* radio = GetValidatedChild(render_method_radios_.front().first);
    if (!radio)
        return;

    // Lay out the page first so its sizer recomputes its min size after the
    // show handler hid/showed the SDL sub-options; GetBestSize() reads that
    // cached sizer min size, which a bare InvalidateBestSize() does not refresh.
    // Without this the fitting height still includes the hidden SDL options and
    // the slack is not removed until some later Layout (e.g. clicking a radio).
    if (wxWindow* page = radio->GetParent()) {
        page->Layout();
        page->Refresh();
    }

    // GetBestSize() on the dialog is derived from the notebook, which caches
    // each page's best size; invalidate that cache up the chain so the fitting
    // size reflects the currently visible widgets (radios shown, SDL sub-options
    // shown/hidden).
    for (wxWindow* w = radio; w; w = w->GetParent()) {
        w->InvalidateBestSize();
        if (w == this)
            break;
    }

    const wxSize best = GetBestSize();
    const wxSize current = GetSize();
    // Width: grow if the radio row would be clipped, but keep a user-widened
    // dialog (never shrink). Height: size to content, which removes any leftover
    // vertical space a persisted size reserved for the now-hidden SDL options
    // (and grows if the visible content needs more).
    const int width =
        current.GetWidth() < best.GetWidth() ? best.GetWidth() : current.GetWidth();
    const int height = best.GetHeight();
    if (width != current.GetWidth() || height != current.GetHeight())
        SetSize(width, height);
}

void DisplayConfig::PopulatePluginOptions() {
    // Populate the plugin values, if any.
    wxArrayString plugins;
    const wxString plugin_path = wxGetApp().GetPluginsDir();

    wxDir::GetAllFiles(plugin_path, &plugins, "*.rpi",
                       wxDIR_FILES | wxDIR_DIRS);

    if (plugins.empty()) {
        HidePluginOptions();
        Layout();
        Fit();
        return;
    }

    plugin_selector_->Clear();
    plugin_selector_->Append(_("None"), new wxStringClientData());

    const wxString selected_plugin = OPTION(kDispFilterPlugin);
    bool is_plugin_selected = false;

    // Maps plugin path -> name for all valid plugins (direct + proxy)
    struct PluginEntry {
        wxString path;
        wxString name;
    };
    std::vector<PluginEntry> valid_entries;

#ifdef VBAM_RPI_PROXY_SUPPORT
    // Collect 32-bit plugins that need proxy validation
    std::vector<wxString> proxy_paths;
#endif

    for (const wxString& plugin : plugins) {
        // First try direct loading (works for same-architecture plugins)
        wxDynamicLibrary filter_plugin;
        const RENDER_PLUGIN_INFO* plugin_info =
            widgets::MaybeLoadFilterPlugin(plugin, &filter_plugin);
        if (plugin_info) {
            valid_entries.push_back({plugin, wxString(plugin_info->Name, wxConvUTF8)});
            continue;
        }

#ifdef VBAM_RPI_PROXY_SUPPORT
        if (widgets::PluginNeedsProxy(plugin)) {
            proxy_paths.push_back(plugin);
        }
#endif
    }

#ifdef VBAM_RPI_PROXY_SUPPORT
    // Batch validate all 32-bit plugins in a single IPC round trip
    if (!proxy_paths.empty()) {
        rpi_proxy::RpiProxyClient enumeration_proxy;
        auto results = enumeration_proxy.EnumeratePlugins(proxy_paths);
        for (const auto& r : results) {
            if (r.valid) {
                valid_entries.push_back({r.path, r.name});
            }
        }
    }
#endif

    for (const auto& entry : valid_entries) {
        wxFileName file_name(entry.path);
        file_name.MakeRelativeTo(plugin_path);

        const int added_index = plugin_selector_->Append(
            file_name.GetName() + ": " + entry.name,
            new wxStringClientData(entry.path));

        if (entry.path == selected_plugin) {
            plugin_selector_->SetSelection(added_index);
            is_plugin_selected = true;
        }
    }

    if (plugin_selector_->GetCount() == 1u) {
        wxLogWarning(wxString::Format(_("No usable rpi plugins found in %s"),
                                      plugin_path));
        HidePluginOptions();
        Layout();
        Fit();
        return;
    }

    if (!is_plugin_selected) {
        OPTION(kDispFilterPlugin) = wxEmptyString;
    }

    plugin_selector_->SetValidator(PluginSelectorValidator());
    ShowPluginOptions();
    Layout();
    Fit();
}

void DisplayConfig::StopPluginHandler() {
    // Reset the validator to stop handling events while this dialog is hidden.
    plugin_selector_->SetValidator(wxValidator());
}

void DisplayConfig::UpdatePlugin(wxCommandEvent& event) {
    const bool is_plugin = (static_cast<config::Filter>(event.GetSelection()) ==
                            config::Filter::kPlugin);

    // Reset plugin selector to "None" when a built-in filter is selected
    // This only affects the UI; config is written by validators on dialog close
    if (!is_plugin) {
        plugin_selector_->SetSelection(0);  // 0 = "None" in GUI
    }

    // Let the event propagate.
    event.Skip();
}

void DisplayConfig::OnPluginSelected(wxCommandEvent& event) {
    // When a plugin is selected, automatically set Filter to "Plugin"
    // Check if selection is not "None" (index 0)
    if (plugin_selector_->GetSelection() > 0) {
        filter_selector_->SetSelection(static_cast<int>(config::Filter::kPlugin));
    }

    // Let the event propagate.
    event.Skip();
}

void DisplayConfig::InitDlssNrTab() {
    wxPanel* panel = GetValidatedChild<wxPanel>("DlssNrPanel");

    // The same group as PCSX2's DLSS-NR settings: nr_frame's command line,
    // with Profile / Off standing for a value left to the profile or unset.
    wxStaticBoxSizer* group = new wxStaticBoxSizer(wxVERTICAL, panel, _("DLSS-NR (Experimental)"));
    wxWindow* box = group->GetStaticBox();
    const int gap = panel->FromDIP(5);

    auto label = [box](const wxString& text) {
        return new wxStaticText(box, wxID_ANY, text);
    };
    auto spin = [this, box](double min, double max, double step, int decimals,
                            const wxString& suffix, const wxString& special,
                            config::OptionID id, double special_value, const wxString& tip) {
        widgets::SpinValueCtrl* ctrl =
            new widgets::SpinValueCtrl(box, wxID_ANY, min, max, step, decimals, suffix, special);
        ctrl->SetValidator(SpinValueValidator(id, special_value));
        ctrl->SetToolTip(tip);
        dlss_nr_controls_.push_back(ctrl);
        return ctrl;
    };

    // Enable DLSS-NR, Use Frame History, Adaptive Frame Rate.
    dlss_nr_ = new wxCheckBox(box, wxID_ANY, _("Enable &DLSS-NR"));
    dlss_nr_->SetToolTip(_("Runs every frame through the DLSS-NR neural rendering model. Very slow and experimental."));
    dlss_nr_->SetValidator(widgets::OptionBoolValidator(config::OptionID::kDispDlssNr));
    wxCheckBox* history = new wxCheckBox(box, wxID_ANY, _("Use Frame &History"));
    history->SetToolTip(_("Feeds the previous filtered frame back into the model, for steadier motion. Unchecked, every frame is filtered on its own exactly as the nr_frame command filters a picture, and the filter runs faster."));
    history->SetValidator(widgets::OptionBoolValidator(config::OptionID::kDispDlssNrHistory));
    dlss_nr_controls_.push_back(history);
    wxCheckBox* adaptive = new wxCheckBox(box, wxID_ANY, _("Adaptive &Frame Rate"));
    adaptive->SetToolTip(_("Runs the model less often while the game falls short of its full frame rate at the current throttle, so a laptop that heats up keeps the game at speed. The picture keeps its frame rate; the filtering refreshes less often."));
    adaptive->SetValidator(widgets::OptionBoolValidator(config::OptionID::kDispDlssNrAdaptiveFrameRate));
    dlss_nr_controls_.push_back(adaptive);
    wxCheckBox* compose_scaled = new wxCheckBox(box, wxID_ANY, _("Compose at S&caled Height"));
    compose_scaled->SetToolTip(_("Works the correction out at Scaled Height and spreads it over the frame, rather than at the frame's own size. Much faster at the large scale factors, and it leaves the display filter's own detail on screen -- composed at full size the correction replaces it with the model's scaled-up output. The picture is sharper, and no longer the model's exactly."));
    compose_scaled->SetValidator(
        widgets::OptionBoolValidator(config::OptionID::kDispDlssNrComposeScaled));
    dlss_nr_controls_.push_back(compose_scaled);
    wxGridSizer* checks = new wxGridSizer(3, 0, gap * 2);
    checks->Add(dlss_nr_, 0, wxALIGN_CENTER_VERTICAL);
    checks->Add(history, 0, wxALIGN_CENTER_VERTICAL);
    checks->Add(adaptive, 0, wxALIGN_CENTER_VERTICAL);
    checks->Add(compose_scaled, 0, wxALIGN_CENTER_VERTICAL);
    group->Add(checks, 0, wxEXPAND | wxALL, gap);

    // Apply: Pre-filter / Post-filter / At display size -- which side of the
    // display filter the pass runs on (VBA-M's own; PCSX2 has one place).
    // In dlssnr::Stage order: kBeforeFilter, kAfterFilter, kAtDisplay.
    wxRadioButton* pre = new wxRadioButton(box, wxID_ANY, _("&Pre-filter"), wxDefaultPosition,
                                           wxDefaultSize, wxRB_GROUP);
    pre->SetToolTip(_("Run DLSS-NR on the emulated image, then let the display filter scale the result. The cheapest: the model sees the unscaled frame."));
    pre->SetValidator(widgets::OptionSelectedValidator(config::OptionID::kDispDlssNrStage,
                                                       dlssnr::kBeforeFilter));
    wxRadioButton* post = new wxRadioButton(box, wxID_ANY, _("P&ost-filter"));
    post->SetToolTip(_("Run DLSS-NR over the display filter's output, at the filtered size."));
    post->SetValidator(widgets::OptionSelectedValidator(config::OptionID::kDispDlssNrStage,
                                                        dlssnr::kAfterFilter));
    wxRadioButton* at_display = new wxRadioButton(box, wxID_ANY, _("At display si&ze"));
    at_display->SetToolTip(_("Scale the display filter's output up to the size it is shown at and run DLSS-NR over that, as over a screenshot of the game. Scaled Height bounds the cost."));
    at_display->SetValidator(widgets::OptionSelectedValidator(config::OptionID::kDispDlssNrStage,
                                                              dlssnr::kAtDisplay));
    wxStaticText* apply_label = label(_("Apply:"));
    dlss_nr_controls_.push_back(apply_label);
    dlss_nr_controls_.push_back(pre);
    dlss_nr_controls_.push_back(post);
    dlss_nr_controls_.push_back(at_display);
    wxBoxSizer* apply = new wxBoxSizer(wxHORIZONTAL);
    apply->Add(apply_label, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, gap * 2);
    apply->Add(pre, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, gap * 3);
    apply->Add(post, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, gap * 3);
    apply->Add(at_display, 0, wxALIGN_CENTER_VERTICAL);
    group->Add(apply, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, gap);

    // Profile, Intensity, Scaled Height.
    wxChoice* profile = new wxChoice(box, wxID_ANY);
    profile->Append(_("Standard"));
    profile->Append(_("Natural"));
    profile->Append(_("Cinematic"));
    profile->Append(_("Neutral"));
    profile->Append(_("Vendor"));
    profile->SetToolTip(_("The style, local tone and local structure the model is conditioned on. Neutral turns local tone and structure off, Vendor raises structure."));
    profile->SetValidator(widgets::OptionChoiceValidator(config::OptionID::kDispDlssNrProfile));
    dlss_nr_controls_.push_back(profile);

    wxFlexGridSizer* top = new wxFlexGridSizer(6, gap, gap * 2);
    top->AddGrowableCol(1);
    top->AddGrowableCol(3);
    top->AddGrowableCol(5);
    top->Add(label(_("Profile:")), 0, wxALIGN_CENTER_VERTICAL);
    top->Add(profile, 0, wxEXPAND | wxALIGN_CENTER_VERTICAL);
    top->Add(label(_("Intensity:")), 0, wxALIGN_CENTER_VERTICAL);
    top->Add(spin(0, 400, 1, 0, wxT("%"), wxEmptyString, config::OptionID::kDispDlssNrIntensity, 0,
                  _("Blend of the model's picture against the game's. Above 100% extrapolates.")),
             0, wxEXPAND | wxALIGN_CENTER_VERTICAL);
    top->Add(label(_("Scaled Height:")), 0, wxALIGN_CENTER_VERTICAL);
    top->Add(spin(128, 2160, 1, 0, _("px"), wxEmptyString, config::OptionID::kDispDlssNrMaxHeight, 0,
                  _("Frames taller than this are scaled down before the model runs, and back up after. Lower is faster.")),
             0, wxEXPAND | wxALIGN_CENTER_VERTICAL);
    group->Add(top, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, gap);

    // The explicit overrides, two to a row.
    const wxString keep = _("Profile");
    const wxString off = _("Off");
    wxFlexGridSizer* grid = new wxFlexGridSizer(4, gap, gap * 2);
    grid->AddGrowableCol(1);
    grid->AddGrowableCol(3);
    auto row = [&](const wxString& text, wxWindow* ctrl) {
        grid->Add(label(text), 0, wxALIGN_CENTER_VERTICAL);
        grid->Add(ctrl, 0, wxEXPAND | wxALIGN_CENTER_VERTICAL);
    };
    row(_("Style Index:"),
        spin(-1, 127, 1, 0, wxEmptyString, keep, config::OptionID::kDispDlssNrStyleIndex, -1,
             _("The vendor style index the model is conditioned on (nr_frame --style-index). Profile keeps the profile's.")));
    row(_("Local Tone:"),
        spin(-0.05, 4, 0.05, 2, wxEmptyString, keep, config::OptionID::kDispDlssNrLocalTone, -1,
             _("Local tone the model is conditioned on (nr_frame --local-tone). Profile keeps the profile's.")));
    row(_("Local Structure:"),
        spin(-0.05, 4, 0.05, 2, wxEmptyString, keep, config::OptionID::kDispDlssNrLocalStructure, -1,
             _("Local structure the model is conditioned on (nr_frame --local-structure). Profile keeps the profile's.")));
    row(_("Skin Structure:"),
        spin(-0.05, 4, 0.05, 2, wxEmptyString, off, config::OptionID::kDispDlssNrSkinStructure, -1,
             _("Structure on skin, through the automatic mask (nr_frame --skin-structure). Setting this or Automatic Mask turns the automatic mask on.")));
    row(_("Automatic Mask:"),
        spin(-0.05, 4, 0.05, 2, wxEmptyString, off, config::OptionID::kDispDlssNrAutoMask, -1,
             _("Structure through the automatic mask outside skin (nr_frame --auto-mask).")));
    row(_("Frame Index:"),
        spin(0, 1000000, 1, 0, wxEmptyString, wxEmptyString, config::OptionID::kDispDlssNrFrameIndex, 0,
             _("Seeds the model's noise channels (nr_frame --frame-index).")));
    row(_("Detail Strength:"),
        spin(0, 4, 0.05, 2, wxEmptyString, wxEmptyString, config::OptionID::kDispDlssNrDetailStrength, 0,
             _("High-frequency weight of the model's change (nr_frame --detail-strength).")));
    row(_("Colour Strength:"),
        spin(0, 4, 0.05, 2, wxEmptyString, wxEmptyString, config::OptionID::kDispDlssNrColourStrength, 0,
             _("Low-frequency weight of the model's change (nr_frame --colour-strength).")));
    row(_("Detail Radius:"),
        spin(0.1, 32, 0.5, 1, _("px"), wxEmptyString, config::OptionID::kDispDlssNrDetailRadius, 0,
             _("Radius of the split between detail and colour (nr_frame --detail-radius).")));

    group->Add(grid, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, gap);

    // Control Mask: [path] Browse... Clear
    wxTextCtrl* mask = new wxTextCtrl(box, wxID_ANY);
    mask->SetToolTip(_("A PNG control mask (nr_frame --control-mask): red scales the blend, green the tone and blue the structure. It is resized to the filtered frame."));
    mask->SetValidator(StringTextValidator(config::OptionID::kDispDlssNrControlMask));
    wxButton* browse = new wxButton(box, wxID_ANY, _("Browse..."));
    wxButton* clear = new wxButton(box, wxID_ANY, _("Clear"));
    browse->Bind(wxEVT_BUTTON, [this, mask](wxCommandEvent&) {
        wxFileDialog dialog(this, _("Select a DLSS-NR control mask"), wxEmptyString,
                            mask->GetValue(), _("PNG Images (*.png)|*.png;*.PNG"),
                            wxFD_OPEN | wxFD_FILE_MUST_EXIST);
        if (dialog.ShowModal() != wxID_OK)
            return;
        // Keep the sandboxed build's access to the picked file across launches.
        macsandbox::RememberPath(dialog.GetPath());
        mask->ChangeValue(dialog.GetPath());
    });
    clear->Bind(wxEVT_BUTTON, [mask](wxCommandEvent&) { mask->ChangeValue(wxEmptyString); });
    dlss_nr_controls_.push_back(mask);
    dlss_nr_controls_.push_back(browse);
    dlss_nr_controls_.push_back(clear);
    wxBoxSizer* mask_row = new wxBoxSizer(wxHORIZONTAL);
    mask_row->Add(label(_("Control Mask:")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, gap * 2);
    mask_row->Add(mask, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, gap * 2);
    mask_row->Add(browse, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, gap * 2);
    mask_row->Add(clear, 0, wxALIGN_CENTER_VERTICAL);
    group->Add(mask_row, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, gap);

    wxBoxSizer* outer = new wxBoxSizer(wxVERTICAL);
    outer->Add(group, 1, wxEXPAND);
    panel->SetSizer(outer);

    // OptionValidator only writes the option on TransferFromWindow (dialog
    // OK), so the observer alone never fires while the dialog is open.
    // Track the checkbox itself for the live case.
    dlss_nr_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent& ev) {
        SetDlssNrControlsEnabled(ev.IsChecked());
        ApplyDlssNrToRenderMethods(ev.IsChecked());
        ev.Skip();
    });
    SetDlssNrControlsEnabled(OPTION(kDispDlssNr));
}

void DisplayConfig::SetDlssNrControlsEnabled(bool enabled) {
    // The DLSS-NR tab owns these. The observer can fire before that tab has been
    // lazy-loaded, exactly as it can for the filter selectors above.
    for (wxWindow* control : dlss_nr_controls_)
        control->Enable(enabled);
}

bool DisplayConfig::DlssNrChecked() const {
    return dlss_nr_ ? dlss_nr_->GetValue() : OPTION(kDispDlssNr).Get();
}

void DisplayConfig::ApplyDlssNrToRenderMethods(bool dlss_nr_on) {
    // The Basic tab owns the radios; nothing to do until it is built.
    if (render_method_radios_.empty())
        return;

    auto radio_for = [this](config::RenderMethod m) -> wxRadioButton* {
        for (const auto& radio : render_method_radios_)
            if (radio.second == m)
                return wxDynamicCast(GetValidatedChild(radio.first), wxRadioButton);
        return nullptr;
    };

    bool moved = false;
    for (const auto& radio : render_method_radios_) {
        const config::RenderMethod replacement =
            GameArea::RenderMethodForDlssNr(radio.second);
        if (replacement == radio.second)
            continue;
        wxRadioButton* rb = wxDynamicCast(GetValidatedChild(radio.first), wxRadioButton);
        if (!rb)
            continue;

        if (dlss_nr_on) {
            if (!dlss_nr_radio_tooltips_.count(radio.first))
#if wxUSE_TOOLTIPS
                dlss_nr_radio_tooltips_[radio.first] = rb->GetToolTipText();
#else
                dlss_nr_radio_tooltips_[radio.first] = wxString();
#endif
            rb->SetToolTip(_("Not available while DLSS-NR is on."));
            // Selected: move to the replacement. The render method, like the
            // DLSS-NR box, is applied on OK, so this only moves the radios;
            // SetValue() fires no wxEVT_RADIOBUTTON.
            wxRadioButton* to = radio_for(replacement);
            if (rb->GetValue() && to) {
                to->SetValue(true);
                moved = true;
            }
            rb->Enable(false);
        } else {
            rb->Enable(true);
            auto it = dlss_nr_radio_tooltips_.find(radio.first);
            if (it != dlss_nr_radio_tooltips_.end()) {
                rb->SetToolTip(it->second);
                dlss_nr_radio_tooltips_.erase(it);
            }
        }
    }

    // Leaving SDL hides its sub-options, and the dialog gives their room back
    // as UpdateSDLOptionsVisibility() does.
    if (moved && sdlrenderer_selector_) {
        HideSDLOptions();
        RefitForVisibilityChange(sdlrenderer_selector_);
    }
}

void DisplayConfig::OnFilterChanged(config::Option* option) {
    // The Basic tab owns the Filter/Plugin selectors. The observer can fire
    // before that tab has been lazy-loaded (e.g. another part of the app
    // mutates kDispFilter while we're still preloading).
    if (!filter_selector_ || !plugin_selector_) {
        return;
    }

    const config::Filter option_filter = option->GetFilter();
    const bool is_plugin = (option_filter == config::Filter::kPlugin);

    // Plugin needs to be handled separately, in case it was removed. The panel
    // will eventually reset if it can't actually use the plugin.
    wxString filter_name;
    if (is_plugin) {
        const int plugin_sel = plugin_selector_->GetSelection();
        if (plugin_sel > 0) {
            // Selector entries are formatted as "<filename>: <plugin name>";
            // prefer the plugin name, falling back to the whole entry.
            const wxString entry_text = plugin_selector_->GetString(plugin_sel);
            const size_t sep = entry_text.find(wxT(": "));
            if (sep != wxString::npos) {
                filter_name = entry_text.substr(sep + 2);
            } else {
                filter_name = entry_text;
            }
        } else {
            // Selector isn't populated yet (dialog never shown). Fall back to
            // the file name from the configured plugin path.
            const wxString plugin_path = OPTION(kDispFilterPlugin);
            if (!plugin_path.empty()) {
                filter_name = wxFileName(plugin_path).GetName();
            } else {
                filter_name = _("Plugin");
            }
        }
    } else {
        filter_name =
            filter_selector_->GetString(static_cast<size_t>(option_filter));
    }

    systemScreenMessage(
        wxString::Format(_("Using pixel filter: %s"), filter_name));
}

void DisplayConfig::OnInterframeChanged(config::Option* option) {
    if (!interframe_selector_) {
        return;
    }
    const config::Interframe interframe = option->GetInterframe();

    systemScreenMessage(wxString::Format(
        _("interframe blend: %s"),
        interframe_selector_->GetString(static_cast<size_t>(interframe))));
}

void DisplayConfig::UpdateRenderMethodVisibility() {
    // When HDR or 10-bit deep color is available and on, hide every renderer that
    // can't present the active feature (and any capable renderer that failed this
    // session). When neither is on, RenderMethodHiddenFor*() return false for
    // every method, so all applicable renderers are shown -- restoring radios
    // that an earlier "on" state had hidden. Only the radios recorded as existing
    // on this build/platform are touched; statically hidden ones stay hidden.
    GameArea* ga = wxGetApp().frame ? wxGetApp().frame->GetPanel() : nullptr;

    auto is_visible = [&](config::RenderMethod m) {
        for (const auto& r : render_method_radios_)
            if (r.second == m)
                return !(ga && (ga->RenderMethodHiddenForHdr(m) ||
                                ga->RenderMethodHiddenForDeepColor(m)));
        return false;  // not an applicable radio on this build/platform
    };

    // The render method is applied on OK, not live, so OPTION(kDispRenderMethod)
    // can lag a manual radio click. Use the checked radio as the source of truth
    // for the active selection (fall back to the option if none is checked yet),
    // so a manual selection isn't reverted to the stale option below.
    config::RenderMethod current = OPTION(kDispRenderMethod);
    for (const auto& radio : render_method_radios_)
        if (auto* rb = wxDynamicCast(GetValidatedChild(radio.first), wxRadioButton))
            if (rb->GetValue()) { current = radio.second; break; }

    bool current_hidden = false;
    for (const auto& radio : render_method_radios_) {
        const bool hide = ga && (ga->RenderMethodHiddenForHdr(radio.second) ||
                                 ga->RenderMethodHiddenForDeepColor(radio.second));
        GetValidatedChild(radio.first)->Show(!hide);
        if (radio.second == current && hide)
            current_hidden = true;
    }

    // The active renderer was just hidden -- it can't present the feature that's
    // now on. Move the selection to one that can: the SDL renderer falls back to
    // Vulkan (its native equivalent), anything else to the next available
    // renderer in priority order. Setting the option drives both the radio
    // selection (via the option observer) and the panel.
    if (current_hidden) {
        static const config::RenderMethod kPriority[] = {
#ifndef NO_VULKAN
            config::RenderMethod::kVulkan,
#endif
#if defined(__WXMSW__) && !defined(NO_D3D12)
            config::RenderMethod::kDirect3d12,
#endif
#if defined(__WXMSW__) && !defined(NO_D3D)
            config::RenderMethod::kDirect3d,
#endif
#if defined(__WXMAC__) && !defined(NO_METAL)
            config::RenderMethod::kMetal,
#endif
#if defined(VBAM_ENABLE_GLES)
            config::RenderMethod::kGLES,
#endif
#if defined(__WXRETRO68__)
            config::RenderMethod::kQuickDraw,
#endif
            config::RenderMethod::kOpenGL,
            config::RenderMethod::kSimple,
            config::RenderMethod::kSDL,
        };
        config::RenderMethod target = current;
#ifndef NO_VULKAN
        if (current == config::RenderMethod::kSDL &&
            is_visible(config::RenderMethod::kVulkan)) {
            target = config::RenderMethod::kVulkan;
        } else
#endif
        {
            for (const config::RenderMethod m : kPriority)
                if (m != current && is_visible(m)) { target = m; break; }
        }
        if (target != current) {
            // Leaving SDL because this build can't present the feature (e.g. an
            // SDL2 build with 10-bit deep color on): reset its backend to
            // "default" so returning to SDL later starts from a clean, working
            // backend rather than the incapable one that was selected.
            if (current == config::RenderMethod::kSDL)
                OPTION(kSDLRenderer) = wxString("default");
            // Forced switch (the selected renderer can't present the feature now
            // on): apply it live and reflect it in the radios -- SetSelection()
            // fires no wxEVT_RADIOBUTTON, so set them explicitly.
            OPTION(kDispRenderMethod) = target;
            for (const auto& radio : render_method_radios_)
                if (auto* rb = wxDynamicCast(GetValidatedChild(radio.first), wxRadioButton))
                    rb->SetValue(radio.second == target);
            current = target;
        }
    }

    // Sync the SDL sub-options to the active selection (the checked radio, which
    // `current` tracks). Don't re-sync the radios from the option otherwise: the
    // render method is applied on OK, so the option can lag a manual radio click,
    // and forcing the radios from it would revert the user's selection. The SDL
    // sub-options are created later in InitBasicTab, so the selector may be null
    // on the initial call (OnDialogShowEvent sets their first-time visibility).
    if (sdlrenderer_selector_) {
        if (current == config::RenderMethod::kSDL) {
            ShowSDLOptions();
            wxCommandEvent dummy;
            FillRendererList(dummy);
        } else {
            HideSDLOptions();
        }
    }

    // Re-fit so the dialog grows/shrinks to the radios just shown/hidden (and
    // the SDL sub-options toggled above).
    if (!render_method_radios_.empty())
        RefitForVisibilityChange(
            GetValidatedChild(render_method_radios_.front().first));
}

void DisplayConfig::RefitForVisibilityChange(wxWindow* changed) {
    if (!changed)
        return;

    // Lay out and repaint the page that owns `changed` first. A dialog-level
    // Fit()/Layout() only re-runs a notebook page's sizer when the dialog's
    // computed size changes; when a toggle changes a page's content without
    // changing the overall best size, that cascade never fires and the affected
    // widgets stay unplaced (drawing garbled / overlapping until a stray
    // repaint). Lay out and repaint the page explicitly so the toggle alone
    // reflects the change.
    if (wxWindow* page = changed->GetParent()) {
        page->Layout();
        page->Refresh();
    }

    // Fit() below computes the dialog's fitting size from the notebook, which
    // caches each page's best size. After a visibility change that cache is
    // stale (it still reflects the pre-change layout), so the dialog neither
    // grows nor shrinks. Invalidate the cached best size up the chain --
    // changed -> sizers' window -> page -> notebook -> dialog -- so Fit() sees
    // the new content.
    for (wxWindow* w = changed; w; w = w->GetParent()) {
        w->InvalidateBestSize();
        if (w == this)
            break;
    }

    // Re-fit the frame to the new content. Match the existing platform
    // convention used elsewhere in this dialog.
#ifdef __WXMAC__
    Layout();
#else
    Fit();
#endif
}

void DisplayConfig::FillRendererList(wxCommandEvent& event) {
#ifndef ENABLE_SDL3
    SDL_RendererInfo render_info;
#endif
    int num_drivers = 0;

#if defined(HAVE_WAYLAND_SUPPORT) && defined(ENABLE_SDL3)
    // On Wayland, every SDL video init in this process must share GDK's
    // wl_display. SDL reads this global property only at the first video init;
    // if we let SDL open its own connection here (just to enumerate render
    // drivers), that stale display sticks. The SDL panel would then hand SDL a
    // wl_surface (its subsurface) created on GDK's display while SDL's event
    // queue belongs to its own -- and wl_proxy_set_queue aborts the process.
    // Import GDK's display first so the enumeration init and the later panel
    // init agree on one display. (The panel sets the same property; this just
    // covers the case where the dialog brings video up first.)
    if (IsWayland()) {
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "wayland");
        if (wl_display* wl = gdk_wayland_display_get_wl_display(gdk_display_get_default()))
            SDL_SetPointerProperty(SDL_GetGlobalProperties(),
                SDL_PROP_GLOBAL_VIDEO_WAYLAND_WL_DISPLAY_POINTER, wl);
    }
#endif

    SDL_InitSubSystem(SDL_INIT_VIDEO);
    SDL_Init(SDL_INIT_VIDEO);

    num_drivers = SDL_GetNumRenderDrivers();

    sdlrenderer_selector_->Clear();
    sdlrenderer_selector_->Append("default", new wxStringClientData("default"));
    sdlrenderer_selector_->SetSelection(0);

    // When HDR is on, only the HDR-capable SDL3 render backends can present it;
    // hide the legacy (SDL2-era) drivers that can only do SDR.
    const bool sdl_hdr_only =
#ifdef ENABLE_SDL3
        hdr::HdrAvailable() && OPTION(kDispHDR);
#else
        false;
#endif
    auto sdl_driver_is_hdr_capable = [](const wxString& name) {
        // On Wayland we drive HDR through the compositor with a 10-bit PQ
        // surface, and only SDL's "vulkan" backend actually presents that into
        // our borrowed subsurface -- "gpu" advertises support but shows a black
        // frame. So offer only vulkan for SDL HDR there.
        if (IsWayland())
            return name == "vulkan";
        return name == "direct3d11" || name == "direct3d12" ||
               name == "vulkan" || name == "metal" || name == "gpu";
    };

    // When 10-bit deep color is on (X11 only), keep only the SDL backends that
    // can actually render to a 10-bit target; drop the rest. Of the SDL render
    // backends only "vulkan" advertises a 2101010 texture format on X11: the
    // "opengl"/"opengles2" renderers expose 8-bit formats only, "software"
    // likewise, and the "gpu" (SDL_GPU) backend can't present into our borrowed
    // X11 window at all -- SDL_GPU builds its own VkSurfaceKHR, and for a window
    // SDL did not create SDL_WindowSupportsGPUSwapchainComposition reports every
    // composition (even SDR) unsupported, so ClaimWindowForGPUDevice fails ("Device
    // does not support requested swapchain composition"). The native "vulkan"
    // render backend uses the video subsystem's surface path, which does handle
    // an external window, so it is the only working 10-bit SDL backend here.
    // (The panel substitutes vulkan if one of those is somehow selected, but
    // there's no reason to offer a backend that only works by being silently
    // replaced.)
    GameArea* ga = wxGetApp().frame ? wxGetApp().frame->GetPanel() : nullptr;
    const bool sdl_deep_color_only =
#ifdef ENABLE_SDL3
        OPTION(kDispDeepColor) &&
        (ga ? ga->DeepColorEffectivelyAvailable() : hdr::DeepColor10Available());
#else
        ((void)ga, false);
#endif
    auto sdl_driver_is_deep_color_capable = [](const wxString& name) {
        return name == "vulkan";
    };

    // Normalize a saved backend that is exactly what "default" resolves to at
    // runtime back to "default", so picking "default" doesn't come back pinned to
    // the specific backend it happened to run as. "default" resolves to:
    //   * vulkan in the high-bit-depth modes (HDR / 10-bit deep color) -- the
    //     panel forces it; and
    //   * SDL's own first/most-preferred render driver otherwise (what
    //     SDL_CreateRenderer(NULL) selects -- e.g. opengl on X11).
    wxString eff_default;
    if (sdl_hdr_only || sdl_deep_color_only) {
        eff_default = wxString("vulkan");
    } else if (num_drivers > 0) {
#ifdef ENABLE_SDL3
        eff_default = wxString(SDL_GetRenderDriver(0));
#else
        SDL_RendererInfo first_info;
        SDL_GetRenderDriverInfo(0, &first_info);
        eff_default = wxString(first_info.name);
#endif
    }
    if (!eff_default.empty() && OPTION(kSDLRenderer) == eff_default) {
        OPTION(kSDLRenderer) = wxString("default");
    }

    // Track whether the saved backend survived the filtering above. "default" is
    // always offered; a named backend that got filtered out (e.g. opengl/gpu once
    // deep color or HDR is on) is no longer selectable, so we fall the option
    // back to "default" below.
    bool selected_shown = (OPTION(kSDLRenderer) == wxString("default"));

    for (int i = 0; i < num_drivers; i++) {
#ifdef ENABLE_SDL3
        // Two SDL backends don't work into our borrowed Wayland subsurface and
        // are never offered there: "gpu" presents a black frame, and "opengles2"
        // fails to create (EGL_BAD_SURFACE). "vulkan" (accelerated) and "opengl"
        // (GL) both work.
        if (IsWayland() && (wxString(SDL_GetRenderDriver(i)) == "gpu" ||
                            wxString(SDL_GetRenderDriver(i)) == "opengles2"))
            continue;
#if defined(__WXMAC__)
        // SDL's "vulkan" backend on macOS is MoltenVK loaded through the Vulkan
        // Portability dynamic library, which is absent in our build -- the
        // renderer fails to create ("Failed to load Vulkan Portability library").
        // Metal is the accelerated/HDR backend here, so never offer "vulkan".
        // "opengles2" likewise fails to create (macOS has no native OpenGL ES);
        // desktop "opengl" is the working GL backend, so never offer opengles2.
        if (wxString(SDL_GetRenderDriver(i)) == "vulkan" ||
            wxString(SDL_GetRenderDriver(i)) == "opengles2")
            continue;
#endif
#if defined(WINXP)
        // The 32-bit XP-compat build targets legacy Windows/hardware where these
        // SDL render backends rely on APIs or GPU features that are absent
        // (Direct3D 11/12, Vulkan, OpenGL ES 2, SDL_GPU), so never offer them.
        {
            const wxString drv(SDL_GetRenderDriver(i));
            if (drv == "direct3d11" || drv == "direct3d12" ||
                drv == "opengles2" || drv == "vulkan" || drv == "gpu")
                continue;
        }
#endif
        if (sdl_hdr_only && !sdl_driver_is_hdr_capable(wxString(SDL_GetRenderDriver(i))))
            continue;
        if (sdl_deep_color_only && !sdl_driver_is_deep_color_capable(wxString(SDL_GetRenderDriver(i))))
            continue;

        sdlrenderer_selector_->Append(SDL_GetRenderDriver(i), new wxStringClientData(SDL_GetRenderDriver(i)));

        if (OPTION(kSDLRenderer) == wxString(SDL_GetRenderDriver(i))) {
            // Use the actual appended index: filtered-out drivers above mean it
            // is not i+1.
            sdlrenderer_selector_->SetSelection(sdlrenderer_selector_->GetCount() - 1);
            selected_shown = true;
        }
#else
        (void)sdl_hdr_only; (void)sdl_driver_is_hdr_capable;
        (void)sdl_deep_color_only; (void)sdl_driver_is_deep_color_capable;
        SDL_GetRenderDriverInfo(i, &render_info);

#if defined(WINXP)
        // See the SDL3-branch note: the XP-compat build cannot use these
        // backends, so never offer them.
        {
            const wxString drv(render_info.name);
            if (drv == "direct3d11" || drv == "direct3d12" ||
                drv == "opengles2" || drv == "vulkan" || drv == "gpu")
                continue;
        }
#endif

        sdlrenderer_selector_->Append(render_info.name, new wxStringClientData(render_info.name));

        if (OPTION(kSDLRenderer) == wxString(render_info.name)) {
            sdlrenderer_selector_->SetSelection(sdlrenderer_selector_->GetCount() - 1);
            selected_shown = true;
        }
#endif
    }

    // The saved SDL backend is no longer offered (hidden for the active HDR /
    // deep-color mode): fall back to "default", which the panel resolves to a
    // working backend (vulkan for the high-bit-depth modes). Apply it to the
    // option too so the choice is consistent and persists, not just the UI.
    if (!selected_shown) {
        OPTION(kSDLRenderer) = wxString("default");
        sdlrenderer_selector_->SetSelection(0);
    }

    // Let the event propagate.
    event.Skip();
}

void DisplayConfig::HidePluginOptions() {
    // Plugin directory picker is always visible so users can set the path
    plugin_label_->Hide();
    plugin_selector_->Hide();

    // Remove the Plugin option, which should be the last.
    if (filter_selector_->GetCount() == config::kNbFilters) {
        // Make sure we have not selected the plugin option. The validator
        // will take care of updating the selector value.
        if (OPTION(kDispFilter) == config::Filter::kPlugin) {
            OPTION(kDispFilter) = config::Filter::kNone;
        }
        filter_selector_->Delete(config::kNbFilters - 1);
    }

    // Also erase the Plugin value to avoid issues down the line.
    OPTION(kDispFilterPlugin) = wxEmptyString;
}

void DisplayConfig::ShowPluginOptions() {
    // Plugin directory picker is always visible
    plugin_label_->Show();
    plugin_selector_->Show();

    // Re-add the Plugin option, if needed.
    if (filter_selector_->GetCount() != config::kNbFilters) {
        filter_selector_->Append(_("Plugin"));
    }
}

void DisplayConfig::ApplyLive(wxCommandEvent& event) {
    wxWindow* window = wxDynamicCast(event.GetEventObject(), wxWindow);
    if (window && window->GetValidator()) {
        window->GetValidator()->TransferFromWindow();
    }
    event.Skip();
}

void DisplayConfig::SnapshotLiveOptions() {
    live_snapshot_.filter = OPTION(kDispFilter);
    live_snapshot_.interframe = OPTION(kDispIFB);
    live_snapshot_.gba_variant = OPTION(kGBALCDFilterVariant);
    live_snapshot_.gb_variant = OPTION(kGBLCDFilterVariant);
    live_snapshot_.gba_darken = OPTION(kGBADarken);
    live_snapshot_.gb_lighten = OPTION(kGBLighten);
    live_snapshot_.profile = OPTION(kDispColorCorrectionProfile);
    live_snapshot_.profile_auto = OPTION(kDispColorCorrectionAuto);
    live_snapshot_.hdr_reference_white = OPTION(kDispHDRReferenceWhite);
    live_snapshot_.hdr_peak_brightness = OPTION(kDispHDRPeakBrightness);
    live_snapshot_.hdr_highlight_knee = OPTION(kDispHDRHighlightKnee);
    live_snapshot_.hdr_shadow_contrast = OPTION(kDispHDRShadowContrast);
    live_snapshot_taken_ = true;
}

void DisplayConfig::RestoreLiveOptions() {
    if (!live_snapshot_taken_) {
        return;
    }
    OPTION(kDispFilter) = live_snapshot_.filter;
    OPTION(kDispIFB) = live_snapshot_.interframe;
    OPTION(kGBALCDFilterVariant) = live_snapshot_.gba_variant;
    OPTION(kGBLCDFilterVariant) = live_snapshot_.gb_variant;
    OPTION(kGBADarken) = live_snapshot_.gba_darken;
    OPTION(kGBLighten) = live_snapshot_.gb_lighten;
    OPTION(kDispColorCorrectionProfile) = live_snapshot_.profile;
    OPTION(kDispColorCorrectionAuto) = live_snapshot_.profile_auto;
    OPTION(kDispHDRReferenceWhite) = live_snapshot_.hdr_reference_white;
    OPTION(kDispHDRPeakBrightness) = live_snapshot_.hdr_peak_brightness;
    OPTION(kDispHDRHighlightKnee) = live_snapshot_.hdr_highlight_knee;
    OPTION(kDispHDRShadowContrast) = live_snapshot_.hdr_shadow_contrast;
}

void DisplayConfig::OnPluginDirChanged(wxFileDirPickerEvent& event) {
    const wxString& new_path = event.GetPath();

    // Save the new path to config
    OPTION(kDispPluginDir) = new_path;

    // Invalidate the app-level plugin cache so hotkey cycling picks up the new dir
    wxGetApp().InvalidatePluginCache();

    // Reload the plugin list
    PopulatePluginOptions();

    // Let the event propagate.
    event.Skip();
}

void DisplayConfig::HideSDLOptions() {
    sdlrenderer_label_->Hide();
    sdlrenderer_selector_->Hide();
    sdlpixelart_checkbox_->Hide();
}

void DisplayConfig::ShowSDLOptions() {
    sdlrenderer_label_->Show();
    sdlrenderer_selector_->Show();
    // Pixel-art checkbox intentionally left hidden (disabled until further
    // investigation); see InitBasicTab.
}

void DisplayConfig::UpdateSDLOptionsVisibility(wxCommandEvent& event) {
    // Check if SDL output module is selected
    wxRadioButton* sdl_button = wxDynamicCast(GetValidatedChild("OutputSDL"), wxRadioButton);
    if (sdl_button && sdl_button->GetValue()) {
        ShowSDLOptions();
        // Populate the renderer list now that SDL has just been selected. It is
        // filled on selection rather than at dialog-open (where OnDialogShowEvent
        // only fills it if SDL was already the active renderer) because
        // FillRendererList calls SDL_Init, which can disturb a live OpenGL panel.
        wxCommandEvent dummy_event;
        FillRendererList(dummy_event);
    } else {
        HideSDLOptions();
    }

    // Re-fit so the dialog gains room for the renderer dropdown when SDL options
    // are shown and gives it back when hidden. A plain Fit() can't shrink/grow
    // here because the notebook caches the page's pre-toggle best size; the
    // helper invalidates that cache up the chain first.
    RefitForVisibilityChange(sdlrenderer_selector_);

    // Let the event propagate
    event.Skip();
}

}  // namespace dialogs