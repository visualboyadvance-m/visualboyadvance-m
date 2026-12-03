#ifndef VBAM_WX_DIALOGS_DISPLAY_CONFIG_H_
#define VBAM_WX_DIALOGS_DISPLAY_CONFIG_H_

#include <cstdint>
#include <map>
#include <utility>
#include <vector>

#include <wx/filepicker.h>

#include "wx/dialogs/base-dialog.h"
#include "wx/config/option-observer.h"

// Forward declarations.
class wxCheckBox;
class wxChoice;
class wxControl;
class wxNotebook;
class wxRadioButton;
class wxWindow;

namespace config {
class Option;
enum class ColorCorrectionProfile;
enum class Filter;
enum class Interframe;
enum class RenderMethod;
}

namespace dialogs {

// Manages the display configuration dialog.
class DisplayConfig : public BaseDialog {
public:
    static DisplayConfig* NewInstance(wxWindow* parent);
    ~DisplayConfig() override = default;

    // BaseDialog lazy-tab interface.
    int LazyTabCount() const override { return kTabCount; }
    bool LoadLazyTab(int index) override;

private:
    enum Tab {
        kTabBasic = 0,
        kTabBitDepth,
        kTabColorCorrection,
        // Only in the notebook while HDR is offered and on; see
        // UpdateHdrTabVisibility().
        kTabHdr,
        kTabSpeed,
        kTabOSD,
        kTabZoom,
        // Last, so that leaving it out when DLSS-NR is not built in does not
        // shift the notebook page of any other tab.
        kTabDlssNr,
        kTabCount,
    };

    // The constructor is private so initialization has to be done via the
    // static method. This is because this class is destroyed when its
    // owner, `parent` is destroyed. This prevents accidental deletion.
    DisplayConfig(wxWindow* parent);

    // Per-tab init: called from LoadLazyTab once the tab's panel is parsed
    // and added to the notebook.
    void InitBasicTab();
    void InitBitDepthTab();
    void InitColorCorrectionTab();
    void InitHdrTab();
    void InitSpeedTab();
    void InitOSDTab();
    void InitZoomTab();
    void InitDlssNrTab();

    // Handler for the wxEVT_SHOW event.
    void OnDialogShowEvent(wxShowEvent& event);

    // Populates the plugin options.
    void PopulatePluginOptions();

    // Stops handling the plugin options.
    void StopPluginHandler();

    // Update the plugin display when filter changes.
    void UpdatePlugin(wxCommandEvent& event);

    // Update the filter when plugin selection changes.
    void OnPluginSelected(wxCommandEvent& event);

    // Displays the new filter name on the screen.
    void OnFilterChanged(config::Option* option);

    // Displays the new interframe name on the screen.
    void OnInterframeChanged(config::Option* option);

    // Renderer changed
    void FillRendererList(wxCommandEvent& event);

    // Re-evaluate which render-method radios are visible for the current HDR /
    // 10-bit deep-color option state: show every renderer applicable on this
    // build/platform and hide only the ones that can't present the active
    // feature. Called from InitBasicTab and whenever the HDR or deep-color
    // checkbox is toggled, so turning a feature off restores all hidden radios.
    void UpdateRenderMethodVisibility();

    // Puts the HDR tab in the notebook, after Color Correction, while the HDR
    // checkbox on the Basic tab is shown, enabled and checked, and takes it out
    // otherwise. The tab's panel is kept (hidden) while it is out, so its
    // validators still load and save the HDR options.
    void UpdateHdrTabVisibility();

    // Reconcile the dialog size with its current content on show. Widens if the
    // render-method radio row (a single horizontal row) would be clipped, and
    // sizes the height to content -- dropping any leftover vertical space a
    // persisted size reserved for the SDL sub-options when they are now hidden.
    // Width only ever grows (a user-widened dialog is kept). Run deferred
    // (CallAfter) from the show handler so it applies after BaseDialog restores
    // any persisted size.
    void AdjustSizeOnShow();

    // Re-fit the dialog after a child's visibility changed. Lays out and
    // repaints the page that owns `changed`, invalidates the cached best size up
    // the chain to the dialog (the notebook caches each page's best size, so
    // without this Fit() reuses the stale pre-change size and the dialog neither
    // grows nor shrinks), then fits the frame to the new content.
    void RefitForVisibilityChange(wxWindow* changed);

    // Hides/Shows the plugin-related filter options.
    void HidePluginOptions();
    void ShowPluginOptions();

    // Hides/Shows the SDL-related output options.
    void HideSDLOptions();
    void ShowSDLOptions();

    // Update SDL options visibility based on output module selection.
    void UpdateSDLOptionsVisibility(wxCommandEvent& event);

    // Handler for plugin directory change.
    void OnPluginDirChanged(wxFileDirPickerEvent& event);

    // Pushes a widget's value into its option as soon as the user changes it,
    // rather than waiting for OK. Bind on the widget's change event.
    void ApplyLive(wxCommandEvent& event);

    // Records the value of every option ApplyLive() can write, so Cancel can
    // put them back.
    void SnapshotLiveOptions();
    void RestoreLiveOptions();

    struct LiveSnapshot {
        config::Filter filter;
        config::Interframe interframe;
        uint32_t gba_variant;
        uint32_t gb_variant;
        uint32_t gba_darken;
        uint32_t gb_lighten;
        config::ColorCorrectionProfile profile;
        bool profile_auto;
        uint32_t hdr_reference_white;
        uint32_t hdr_peak_brightness;
        uint32_t hdr_highlight_knee;
        uint32_t hdr_shadow_contrast;
    };
    LiveSnapshot live_snapshot_;
    bool live_snapshot_taken_ = false;

    wxNotebook* notebook_ = nullptr;
    std::vector<bool> tab_loaded_;
    // The HDR tab's panel, in the notebook or not, once that tab is loaded.
    wxPanel* hdr_page_ = nullptr;

    wxControl* plugin_dir_label_ = nullptr;
    wxDirPickerCtrl* plugin_dir_picker_ = nullptr;
    wxControl* plugin_label_ = nullptr;
    wxChoice* plugin_selector_ = nullptr;
    wxChoice* filter_selector_ = nullptr;
    // The DLSS-NR group: the enable box and everything it enables.
    wxCheckBox* dlss_nr_ = nullptr;
    std::vector<wxWindow*> dlss_nr_controls_;
    wxChoice* interframe_selector_ = nullptr;
    wxChoice* sdlrenderer_selector_ = nullptr;
    wxControl* sdlrenderer_label_ = nullptr;
    wxControl* sdlpixelart_checkbox_ = nullptr;

    // Render-method radios that actually exist on this build/platform (validator
    // set, not statically #ifdef-hidden), paired with their RenderMethod. Drives
    // UpdateRenderMethodVisibility() so it never re-shows a radio that this build
    // hides unconditionally.
    std::vector<std::pair<const char*, config::RenderMethod>> render_method_radios_;

    // Keeps the DLSS-NR settings in step with the enable box.
    void SetDlssNrControlsEnabled(bool enabled);

    // Disables the render-method radios DLSS-NR rules out while it is on
    // (GameArea::RenderMethodForDlssNr()), moving a selection off one of them
    // to its replacement, and enables them again when it is off.
    void ApplyDlssNrToRenderMethods(bool dlss_nr_on);
    // Whether DLSS-NR is on in the dialog: the enable box once its tab is
    // built, else the option.
    bool DlssNrChecked() const;
    // The tooltips the radios ApplyDlssNrToRenderMethods() disables had before.
    std::map<const char*, wxString> dlss_nr_radio_tooltips_;

    const config::OptionsObserver dlss_nr_observer_;
    const config::OptionsObserver filter_observer_;
    const config::OptionsObserver interframe_observer_;
};

}  // namespace dialogs

#endif  // VBAM_WX_DIALOGS_DISPLAY_CONFIG_H_
