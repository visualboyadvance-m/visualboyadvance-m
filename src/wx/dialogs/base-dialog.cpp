#include "wx/dialogs/base-dialog.h"

#include <functional>

#include <wx/log.h>
#include <wx/notebook.h>
#include <wx/panel.h>
#include <wx/persist.h>
#include <wx/persist/toplevel.h>
#include <wx/sizer.h>
#include <wx/xrc/xmlres.h>

#ifdef __WXGTK__
#include <gtk/gtk.h>
#endif

#ifdef __WXMSW__
#include <windows.h>
#include <versionhelpers.h>

#ifdef FindWindow
#undef FindWindow
#endif
#endif

#include "core/base/check.h"
#include "wx/config/option-proxy.h"
#include "wx/widgets/dpi-support.h"
#include "wx/widgets/utils.h"

namespace dialogs {

namespace {

// Due to the way wxWidgets handles initialization, we need to use a custom
// persistent object to save and restore the dialog's position. In particular,
// when the dialog is constructed, the the main window is not (yet) in its final
// position. This means we need to differentiate between 2 states here:
// 1. The dialog was registered for the first time and never shown.
//    We don't want to save the position in this case.
// 2. The dialog was registered and shown at least once.
//    We want to save the position in this case. However, on restore, we need
//    to check we are not drawing out of bounds.
//
// We can't use the built-in wxPersistenceManager for this, as it doesn't allow
// us to differentiate between these 2 states.
class PersistentBaseDialog : public wxPersistentWindow<BaseDialog> {
public:
    PersistentBaseDialog(BaseDialog* window) : wxPersistentWindow<BaseDialog>(window) {}

private:
    // wxPersistentObject implementation.
    wxString GetKind() const override { return "Dialog"; }

    void Save() const override {
        if (!dialog_shown_) {
            // Do not update the position if the dialog was not shown.
            return;
        }

#if WX_RESIZE_DIALOGS
        const wxRect dialog_rect = this->Get()->GetRect();
        this->SaveValue("x", dialog_rect.x);
        this->SaveValue("y", dialog_rect.y);
        this->SaveValue("width", dialog_rect.width);
        this->SaveValue("height", dialog_rect.height);
        const long dpi = widgets::DPIScaleFactorForWindow(this->Get()) * 100;
        this->SaveValue("dpi", dpi);
#endif  // WX_RESIZE_DIALOGS
    }

    bool Restore() override {
        dialog_shown_ = true;

#if WX_RESIZE_DIALOGS
        const long current_dpi = widgets::DPIScaleFactorForWindow(this->Get()) * 100;
        long saved_dpi = 1;
        if (!this->RestoreValue("dpi", &saved_dpi)) {
            return false;
        };
        if (saved_dpi != current_dpi) {
            // DPI changed, do not restore.
            return false;
        }

        // Restore position and size.
        wxRect dialog_rect(0, 0, 0, 0);
        if (!this->RestoreValue("x", &dialog_rect.x)) {
            return false;
        };
        if (!this->RestoreValue("y", &dialog_rect.y)) {
            return false;
        };
        if (!this->RestoreValue("width", &dialog_rect.width)) {
            return false;
        };
        if (!this->RestoreValue("height", &dialog_rect.height)) {
            return false;
        };

        this->Get()->SetSize(dialog_rect);
#endif  // WX_RESIZE_DIALOGS
        return true;
    }

    bool dialog_shown_ = false;
};

}  // namespace

// static
wxDialog* BaseDialog::LoadDialog(wxWindow* parent, const wxString& xrc_file) {
    VBAM_CHECK(parent);
    return new BaseDialog(parent, xrc_file);
}

BaseDialog::BaseDialog(wxWindow* parent, const wxString& xrc_file)
    : wxDialog(), keep_on_top_styler_(this) {
#if !wxCHECK_VERSION(3, 1, 0)
    // This needs to be set before loading any element on the window. This also
    // has no effect since wx 3.1.0, where it became the default.
    this->SetExtraStyle(wxWS_EX_VALIDATE_RECURSIVELY);
#endif

    VBAM_CHECK(wxXmlResource::Get()->LoadDialog(this, parent, xrc_file));

#ifdef __WXMSW__
    // Force white background on all notebook pages on Windows XP where dark mode is unsupported.
    if (!IsWindowsVistaOrGreater()) {
        // This function recursively finds all notebooks, including nested ones.
        std::function<void(wxWindow*)> fix_notebooks = [&fix_notebooks](wxWindow* window) {
            wxWindowList& children = window->GetChildren();
            for (wxWindowList::iterator it = children.begin(); it != children.end(); ++it) {
                wxWindow* child = *it;
                if (wxNotebook* notebook = wxDynamicCast(child, wxNotebook)) {
                    // Fix the notebook itself so the tab bar scroll arrows
                    // don't have a black background.
                    notebook->SetBackgroundColour(*wxWHITE);
                    for (size_t i = 0; i < notebook->GetPageCount(); ++i) {
                        wxWindow* page = notebook->GetPage(i);
                        if (page) {
                            page->SetBackgroundColour(*wxWHITE);
                            // Recursively check for nested notebooks
                            fix_notebooks(page);
                        }
                    }
                } else {
                    // Recursively check children
                    fix_notebooks(child);
                }
            }
        };
        fix_notebooks(this);
    }
#endif

    // Bind the event handler.
    this->Bind(wxEVT_SHOW, &BaseDialog::OnBaseDialogShow, this);

    // Resize to what shows when a control that can change what is visible
    // changes: a radio or a checkbox hiding rows, a choice or a combo, a
    // notebook page switch, text that rewraps a label. The dialog's own
    // handlers run with the event; the refit is queued behind them, so it
    // sees the visibility they leave behind.
    auto refit = [this](wxCommandEvent& event) {
        event.Skip();
        RequestRefit();
    };
    this->Bind(wxEVT_RADIOBUTTON, refit);
    this->Bind(wxEVT_CHECKBOX, refit);
    this->Bind(wxEVT_CHOICE, refit);
    this->Bind(wxEVT_COMBOBOX, refit);
    this->Bind(wxEVT_LISTBOX, refit);
    this->Bind(wxEVT_TEXT, refit);
    this->Bind(wxEVT_NOTEBOOK_PAGE_CHANGED, [this](wxNotebookEvent& event) {
        event.Skip();
        RequestRefit();
    });

    wxPersistenceManager::Get().Register(this, new PersistentBaseDialog(this));
}

int BaseDialog::LazyTabCount() const {
    return static_cast<int>(lazy_tabs_.size());
}

bool BaseDialog::LoadLazyTab(int index) {
    if (!lazy_notebook_ || index < 0 ||
        index >= static_cast<int>(lazy_tabs_.size()) ||
        lazy_tab_loaded_[index]) {
        return false;
    }

    // Tabs must be added in order (notebook->AddPage appends). If a later
    // tab is requested first, load any earlier missing tabs first.
    if (index != static_cast<int>(lazy_notebook_->GetPageCount())) {
        for (int i = 0; i < index; ++i) {
            if (!lazy_tab_loaded_[i]) {
                LoadLazyTab(i);
            }
        }
    }

    const LazyTabSpec& spec = lazy_tabs_[index];
    wxPanel* panel =
        wxXmlResource::Get()->LoadPanel(lazy_notebook_, spec.xrc_name);
    if (!panel) {
        wxLogError(_("Failed to load lazy tab '%s'"), spec.xrc_name);
        return false;
    }
    lazy_notebook_->AddPage(panel, wxGetTranslation(spec.tab_label));
    lazy_tab_loaded_[index] = true;
    if (spec.init) {
        spec.init(panel);
    }
    Fit();
    return true;
}

void BaseDialog::SetupLazyTabs(const wxString& notebook_name,
                               std::vector<LazyTabSpec> tabs) {
    lazy_notebook_ = wxDynamicCast(FindWindow(notebook_name), wxNotebook);
    VBAM_CHECK(lazy_notebook_);
    lazy_tabs_ = std::move(tabs);
    lazy_tab_loaded_.assign(lazy_tabs_.size(), false);
}

bool BaseDialog::Show(bool show) {
    if (show) {
        // Force-load any lazy tabs that the preload queue hasn't reached
        // yet, so the dialog is fully constructed before it is rendered.
        const int count = LazyTabCount();
        for (int i = 0; i < count; ++i) {
            LoadLazyTab(i);
        }

        // Android: make the now-complete dialog fit the screen and scroll.
        // This is the right moment for it: subclass constructors and the
        // initialization code in guiinit.cpp are done adding controls, and
        // wxDialog::ShowModal() routes through here as well.
        widgets::AdaptDialogToScreen(this);
    }
    return wxDialog::Show(show);
}

void BaseDialog::Fit() {
    if (widgets::AdaptDialogToScreen(this, /*wrap=*/false)) {
        return;
    }
    wxDialog::Fit();
#ifdef __WXGTK__
    // MainFrame::ShowModal() adds wxRESIZE_BORDER after the dialog was
    // created, which wxGTK does not pass on to GTK: wx then thinks the
    // window is resizable while GTK does not, so Fit() only lowers the
    // size request and a mapped window keeps the size it has. Ask GTK
    // for the fitted size, as wx's own resizable branch would.
    GtkWidget* const widget = GetHandle();
    if (widget && gtk_widget_get_realized(widget)) {
        const wxSize client = GetClientSize();
        if (client.x > 0 && client.y > 0) {
            gtk_window_resize(GTK_WINDOW(widget), client.x, client.y);
        }
    }
#endif
}

wxWindow* BaseDialog::GetValidatedChild(const wxString& name) const {
    wxWindow* window = this->FindWindow(name);
    VBAM_CHECK(window);
    return window;
}

void BaseDialog::OnBaseDialogShow(wxShowEvent& event) {
    // Let the event propagate.
    event.Skip();

    if (!event.IsShown()) {
        return;
    }

    // Resize to what shows. Queued, so it runs after the dialog's own show
    // handling, wxEVT_INIT_DIALOG and the validators have populated the
    // controls and decided what is visible.
    RequestRefit();

#if defined(__WXQT__) && defined(__ANDROID__)
    // Nothing to restore or bounds-check: BaseDialog::Show() has just sized the
    // dialog to the activity's content area, so it only needs to be moved to
    // that area's origin. A saved or default position could only push it off.
    dialog_shown_ = true;
    this->RepositionDialog();
    return;
#endif

    if (!dialog_shown_) {
        // First time call.
        dialog_shown_ = true;

        // Restore the dialog saved position.
        if (wxPersistenceManager::Get().Restore(this)) {
            // Ensure we are not restoring the dialog out of bounds.
            if (!widgets::GetDisplayRect().Intersects(this->GetRect())) {
                this->RepositionDialog();
            }
        } else {
            // First time this dialog is shown.
            this->RepositionDialog();
        }

        return;
    } 

    // The screen setup might have changed, check we are not out of bounds.
    if (!widgets::GetDisplayRect().Intersects(this->GetRect())) {
        this->RepositionDialog();
    }
}

void BaseDialog::RepositionDialog() {
#if defined(__WXQT__) && defined(__ANDROID__)
    // The dialog is sized to the activity's content area, whose origin is the
    // origin of Qt's window; offsetting from the parent would only push it off
    // the bottom-right of the screen.
    this->SetPosition(wxPoint(0, 0));
    return;
#endif

    // Re-position the dialog slightly to the bottom-right of the parent.
    const wxWindow* parent = this->GetParent();
    wxPoint parent_pos;
    if (parent) {
        parent_pos = parent->GetPosition();
    } else {
        parent_pos = wxPoint(OPTION(kGeomWindowX), OPTION(kGeomWindowY));
    }
    const wxPoint dialog_pos = parent_pos + wxPoint(40, 40);
    this->SetPosition(dialog_pos);
}

void BaseDialog::RequestRefit() {
    if (refit_pending_) {
        return;
    }
    refit_pending_ = true;
    this->CallAfter([this] {
        refit_pending_ = false;
        RefitToContent();
    });
}

void BaseDialog::RefitToContent() {
#if defined(__WXQT__) && defined(__ANDROID__)
    // On Android the dialog is sized to the screen and its content lives in a
    // scroller (AdaptDialogToScreen); fitting to the content would collapse it
    // to the scroller's minimum. The screen sizing owns the size here.
    return;
#else
    wxSizer* sizer = this->GetSizer();
    if (!sizer) {
        // Hand-built dialogs without a sizer have nothing to reflow.
        this->Fit();
        return;
    }
    // The size hints are whatever the last layout computed -- they can be the
    // size with rows that are now hidden, and a window will not shrink below
    // its minimum. Clear them and recompute from the content that shows, so
    // the dialog shrinks as well as grows, then fit.
    this->SetMinSize(wxDefaultSize);
    sizer->SetSizeHints(this);
    this->Layout();
    this->Fit();
#endif
}

}  // namespace dialogs
