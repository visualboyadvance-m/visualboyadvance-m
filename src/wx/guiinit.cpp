
// initialize menus & dialogs, etc.
// for most of the prefs dialogs, all code resides here in the form of
// event handlers & validators
// other non-viewer dialogs are at least validated enough that they won't crash
// viewer dialogs are not commonly used, so they are initialized on demand

#include "wx/wxvbam.h"
#include "core/base/maybe_unused.h"

#if defined(__ANDROID__)
#include <android/log.h>
#endif

#ifdef __WXGTK__
#include <gtk/gtk.h>
#endif

#include <cmath>
#include <stdexcept>
#include <typeinfo>

#include <wx/checkbox.h>
#include <wx/choice.h>
#include <wx/clrpicker.h>
#include <wx/dialog.h>
#include <wx/dir.h>
#include <wx/filehistory.h>
#include <wx/filepicker.h>
#include <wx/menu.h>
#include <wx/msgdlg.h>
#include "wx/widgets/pulse-action-dialog.h"
#include <wx/radiobut.h>
#include <wx/scrolwin.h>
#include <wx/slider.h>
#include <wx/spinctrl.h>
#include <wx/stockitem.h>
#include <wx/tokenzr.h>
#include <wx/txtstrm.h>
#include <wx/valtext.h>
#include <wx/wfstream.h>

#ifndef NO_LINK
#if wxUSE_CLIPBOARD
#include <wx/clipbrd.h>
#elif defined(__WXRETRO68__)
#include "wx/retro68/scrap.h"
#endif
#include <wx/stdpaths.h>
#include <wx/version.h>
#if wxCHECK_VERSION(3, 1, 5)
#include <wx/webrequest.h>
#if wxUSE_WEBREQUEST
// The link dialog's public address falls back to an HTTPS echo service.
#define VBAM_LINK_PUBLIC_IP_HTTPS 1
#endif
#endif
#endif

#include "core/gb/gb.h"
#include "core/gb/gbCheats.h"
#include "core/gb/gbGlobals.h"
#include "core/gba/gbaCheatSearch.h"
#include "core/gba/gbaCheats.h"
#include "core/gba/gbaFlash.h"
#include "core/gba/gbaGlobals.h"
#ifndef NO_LINK
#include "core/gba/linkButtons.h"
#endif
#include "wx/config/cmdtab.h"
#include "wx/config/option-proxy.h"
#include "wx/language-compat.h"
#include "wx/dialogs/accel-config.h"
#include "wx/dialogs/base-dialog.h"
#include "wx/dialogs/directories-config.h"
#include "wx/dialogs/display-config.h"
#include "wx/dialogs/game-boy-config.h"
#include "wx/dialogs/gb-rom-info.h"
#include "wx/dialogs/joypad-config.h"
#include "wx/dialogs/sound-config.h"
#include "wx/dialogs/speedup-config.h"
#include "wx/opts.h"
#include "wx/widgets/checkedlistctrl.h"
#include "wx/widgets/option-validator.h"
#include "wx/wxhead.h"

#if defined(__WXGTK__)
#include "wx/wayland.h"
#endif

// The program icon, in case it's missing from .xrc (MSW gets it from .rc file)
#if !defined(__WXMSW__) && !defined(__WXPM__)
// ImageMagick makes the name wxvbam, but wx expects wxvbam_xpm
#define wxvbam wxvbam_xpm
const
#include "xrc/visualboyadvance-m.xpm"
#undef wxvbam
#endif

#if __STDC_WANT_SECURE_LIB__
#define sscanf sscanf_s
#endif

#define GetXRCDialog(n) \
    wxStaticCast(wxGetApp().frame->FindWindowByName(n), wxDialog)

// Event handlers must be methods of wxEvtHandler-derived objects

// manage the network link dialog
#ifndef NO_LINK
static class NetLink_t : public wxEvtHandler {
public:
    wxDialog* dlg;
    int n_players;
    bool server;
    NetLink_t()
        : n_players(2)
        , server(false)
    {
    }
    wxButton* okb;
    void BindServerIP(wxCommandEvent& ev)
    {
        (void)ev; // unused param
        auto *tc = XRCCTRL(*dlg, "ServerIP", wxTextCtrl);
        tc->SetValidator(wxTextValidator(wxFILTER_NONE, &gopts.server_ip));
        tc->SetValue(gopts.server_ip);
    }
    void BindLinkHost(wxCommandEvent& ev)
    {
        (void)ev; // unused param
        auto *tc = XRCCTRL(*dlg, "ServerIP", wxTextCtrl);
        tc->SetValidator(wxTextValidator(wxFILTER_NONE, &gopts.link_host));
        tc->SetValue(gopts.link_host);
    }
    // The Game Boy's link cable is for two players. Three and four are on a
    // Four Player Adapter, which few games are made for.
    static bool GBCableOnly()
    {
        return wxGetApp().frame->GetConfiguredLinkMode() == LINK_GAMEBOY_SOCKET
            && !CurrentGB().g_gbCartData.four_player_adapter();
    }

    // The link to a GameCube, in Dolphin: that is always the server, and has
    // nothing to choose but its address.
    static bool ForGameCube()
    {
        return wxGetApp().frame->GetConfiguredLinkMode() == LINK_GAMECUBE_DOLPHIN;
    }
    // The GBA's link cable, where a player who joins can be without a game:
    // the first player's sends it one (Single-Pak).
    static bool ForGBACable()
    {
        return wxGetApp().frame->GetConfiguredLinkMode() == LINK_CABLE_SOCKET;
    }
    bool for_gamecube = false; // the last time it was shown
    bool lan_server = false;   // Server, in the other links

    // Before the dialog is shown: GTK has its size by the time of
    // wxEVT_INIT_DIALOG.
    void ShowChoices()
    {
        const bool gamecube = ForGameCube();
        if (gamecube != for_gamecube) {
            for_gamecube = gamecube;
            if (gamecube)
                lan_server = server;
            server = !gamecube && lan_server;
            wxCommandEvent none;
            if (server)
                BindServerIP(none);
            else
                BindLinkHost(none);
        }
        for (const char* name : {"Server", "Client", "LinkModeLab",
                 "LinkModeRollback", "LinkModeButtons", "LinkModeNote", "PlayersLab", "Link2P",
                 "ServerPortLab", "ServerPort", "ButtonsRomLab", "ButtonsRom", "LinkPortNote"})
            XRCCTRL_D(*dlg, wxString::FromAscii(name), wxWindow)->Show(!gamecube);
        wxCheckBox* no_cartridge = XRCCTRL(*dlg, "LinkNoCartridge", wxCheckBox);
        no_cartridge->SetLabel(gamecube
                ? _("Start without a game, and wait for the GameCube to send one")
                : _("Join without a game, and wait for player 1 to send one (Single-Pak)"));
        no_cartridge->Show(gamecube || ForGBACable());
        XRCCTRL(*dlg, "LinkUPnP", wxCheckBox)->Show(!gamecube && link_upnp::Compiled());
        for (const char* name : {"PublicIPLab", "PublicIP", "CopyPublicIP"})
            XRCCTRL_D(*dlg, wxString::FromAscii(name), wxWindow)
                ->Show(!gamecube && PublicIpAvailable());
        // An old note from the last show would otherwise size the dialog at
        // map; the lookup on show sets the real one.
        SetPublicIpNote(wxEmptyString);

        // Players 3 and 4, where the game can have them.
        const bool show = !gamecube && !GBCableOnly();
        for (const char* name : {"Link3P", "Link4P", "ButtonsRom3Lab", "ButtonsRom3",
                 "ButtonsRom4Lab", "ButtonsRom4"})
            XRCCTRL_D(*dlg, wxString::FromAscii(name), wxWindow)->Show(show);
        // Settle the rows before the window maps, so the dialog opens at the
        // size its choices need instead of resizing after the show.
        LoadModeControls();
        dlg->TransferDataToWindow();
        UpdateButtonsControls(); // hides the rows and fits
    }

    // The mode controls, from the settings they remember: the protocol
    // radios, the no-cartridge choice and the button press ROMs. ShowChoices
    // loads them before the dialog maps, so its rows settle at their size.
    void LoadModeControls()
    {
        const bool buttons = OPTION(kGBALinkButtons);
        // Rollback is the network link mode and its radio is labelled "Link
        // protocol" (the plain mode of that name is gone), so it is the mode
        // when button press mode is not.
        const bool rollback = !buttons;
        XRCCTRL(*dlg, "LinkModeRollback", wxRadioButton)->SetValue(rollback);
        XRCCTRL(*dlg, "LinkModeButtons", wxRadioButton)->SetValue(buttons);
        // On the cable it is not a setting, which would close a loaded game
        // the next time.
        XRCCTRL(*dlg, "LinkNoCartridge", wxCheckBox)->SetValue(ForGameCube()
                ? (bool)OPTION(kGBALinkNoCartridge)
                : wxGetApp().frame->GetPanel()->game_type() == IMAGE_UNKNOWN);
        XRCCTRL(*dlg, "ButtonsRom", wxFilePickerCtrl)->SetPath(OPTION(kGBALinkButtonsRom).Get());
        XRCCTRL(*dlg, "ButtonsRom3", wxFilePickerCtrl)->SetPath(OPTION(kGBALinkButtonsRom3).Get());
        XRCCTRL(*dlg, "ButtonsRom4", wxFilePickerCtrl)->SetPath(OPTION(kGBALinkButtonsRom4).Get());
    }

    // Runs on every show, before the validators push data into the
    // controls.
    void OnInitDialog(wxInitDialogEvent& ev)
    {
        // The rows settled before the show (ShowChoices); the data transfer
        // that follows can undo the two-player choice the Game Boy's cable
        // forces, so they settle again -- after the validators and the
        // Server radio's enablers have run.
        dlg->CallAfter([this] { UpdateButtonsControls(); });

        if (!ForGameCube())
            StartPublicIpLookup();
        ev.Skip(); // let TransferDataToWindow run
    }

    // Button press mode (core/gba/linkButtons.h) is the server's choice: the
    // client follows the server's banner.
    bool ButtonsModeSelected() const
    {
        return XRCCTRL(*dlg, "Server", wxRadioButton)->GetValue()
            && XRCCTRL(*dlg, "LinkModeButtons", wxRadioButton)->GetValue();
    }

    // Rollback mode (doc/link-rollback.md) is the server's choice too.
    bool RollbackModeSelected() const
    {
        return XRCCTRL(*dlg, "Server", wxRadioButton)->GetValue()
            && XRCCTRL(*dlg, "LinkModeRollback", wxRadioButton)->GetValue();
    }

    void UpdateButtonsControls()
    {
        const bool srv = XRCCTRL(*dlg, "Server", wxRadioButton)->GetValue();
        const bool buttons = ButtonsModeSelected();
        // The Game Boy's cable is two players when the game has no Four
        // Player Adapter.
        const bool gb2p = GBCableOnly();
        if (gb2p && !XRCCTRL(*dlg, "Link2P", wxRadioButton)->GetValue())
            XRCCTRL(*dlg, "Link2P", wxRadioButton)->SetValue(true);

        if (okb)
            okb->SetLabel(srv ? _("Start!") : _("Connect"));
        // What depends on the Server choice, the mode or the player count is
        // hidden when it does not apply, not greyed out. ShowChoices() has
        // already hidden what the GameCube link, where none of them are,
        // takes away; the conditions here carry that over.
        const bool gamecube = ForGameCube();
        XRCCTRL(*dlg, "LinkNoCartridge", wxCheckBox)
            ->Show(gamecube || (ForGBACable() && !srv));
        XRCCTRL(*dlg, "LinkModeLab", wxStaticText)->Show(!gamecube && srv);
        XRCCTRL(*dlg, "LinkModeRollback", wxRadioButton)->Show(!gamecube && srv);
        XRCCTRL(*dlg, "LinkModeButtons", wxRadioButton)->Show(!gamecube && srv);
        XRCCTRL(*dlg, "ButtonsRomLab", wxStaticText)->Show(!gamecube && buttons);
        XRCCTRL(*dlg, "ButtonsRom", wxFilePickerCtrl)->Show(!gamecube && buttons);

        const bool four = XRCCTRL(*dlg, "Link4P", wxRadioButton)->GetValue();
        const bool three = four || XRCCTRL(*dlg, "Link3P", wxRadioButton)->GetValue();
        const bool more = !gamecube && !gb2p;
        XRCCTRL(*dlg, "ButtonsRom3Lab", wxStaticText)->Show(more && buttons && three);
        XRCCTRL(*dlg, "ButtonsRom3", wxFilePickerCtrl)->Show(more && buttons && three);
        XRCCTRL(*dlg, "ButtonsRom4Lab", wxStaticText)->Show(more && buttons && four);
        XRCCTRL(*dlg, "ButtonsRom4", wxFilePickerCtrl)->Show(more && buttons && four);

        // The player count is the server's choice: the row goes with it,
        // where the enablers used to grey it out on the client.
        XRCCTRL(*dlg, "PlayersLab", wxStaticText)->Show(!gamecube && srv);
        XRCCTRL(*dlg, "Link2P", wxRadioButton)->Show(!gamecube && srv);
        XRCCTRL(*dlg, "Link3P", wxRadioButton)->Show(more && srv);
        XRCCTRL(*dlg, "Link4P", wxRadioButton)->Show(more && srv);

        // Port forwarding and the public address are the server's: the
        // client connects to the server, it does not host.
        XRCCTRL(*dlg, "LinkUPnP", wxCheckBox)
            ->Show(!gamecube && srv && link_upnp::Compiled());
        XRCCTRL(*dlg, "LinkPortNote", wxStaticText)->Show(!gamecube && srv);
        const bool pubip = PublicIpRowShown();
        XRCCTRL(*dlg, "PublicIPLab", wxStaticText)->Show(pubip);
        XRCCTRL(*dlg, "PublicIP", wxTextCtrl)->Show(pubip);
        XRCCTRL(*dlg, "CopyPublicIP", wxButton)->Show(pubip);
        wxStaticText* ipnote = XRCCTRL(*dlg, "PublicIPNote", wxStaticText);
        ipnote->Show(pubip && !ipnote->GetLabel().empty());

        // The rows come and go: not the size with all of them.
        dlg->SetMinSize(wxDefaultSize);
        dlg->GetSizer()->SetSizeHints(dlg);
        dlg->Layout();
        dlg->Fit();
    }

    void OnModeRadio(wxCommandEvent& ev)
    {
        ev.Skip();
        dlg->CallAfter([this] { UpdateButtonsControls(); });
    }

    // What the server's other players run in button press mode, from the
    // dialog; false, after saying why, when they cannot.
    bool MakeButtonsHost(LinkButtonsHostConfig& host)
    {
        GameArea* panel = wxGetApp().frame->GetPanel();
        wxString rom = XRCCTRL(*dlg, "ButtonsRom", wxFilePickerCtrl)->GetPath();
        wxString patch;
        rom.Trim(true).Trim(false);
        if (rom.empty() && panel->game_type() != IMAGE_UNKNOWN) {
            // The game loaded here, patched as it is here.
            rom = panel->rom_path();
            patch = panel->patch_path();
        }
        if (rom.empty()) {
            wxLogError(_("Button press mode: load a game, or choose player 2's ROM."));
            return false;
        }

        host.rom = std::string(rom.utf8_str());
        host.patch = std::string(patch.utf8_str());
        const char* const more[] = {"ButtonsRom3", "ButtonsRom4"};
        for (int i = 0; i < 2; i++) {
            wxString path = XRCCTRL(*dlg, more[i], wxFilePickerCtrl)->GetPath();
            path.Trim(true).Trim(false);
            host.more[i].rom = std::string(path.utf8_str()); // empty: player 2's
        }
        if (OPTION(kPrefUseBiosGBA) && !gopts.gba_bios.empty()
            && wxGetApp().frame->GetConfiguredLinkMode() != LINK_GAMEBOY_SOCKET)
            host.bios = std::string(gopts.gba_bios.utf8_str());
        return true;
    }

    // The public address, shown read-only and looked up on every show
    // without blocking the dialog: first the router's own over UPnP (on a
    // worker thread), and when there is no router or its address is not
    // public, an HTTPS echo service (wxWebRequest, asynchronous).
    int ip_lookup = 0;          // the current lookup; older answers are dropped
    std::string upnp_address;   // the router's address when it is not public
#ifdef VBAM_LINK_PUBLIC_IP_HTTPS
    wxWebRequest ip_request;
    int ip_request_lookup = 0;
#endif

    static bool PublicIpAvailable()
    {
#ifdef VBAM_LINK_PUBLIC_IP_HTTPS
        return true;
#else
        return link_upnp::Compiled();
#endif
    }

    // The public address is the server's to show: the client connects to
    // the server's address, it hosts nothing.
    bool PublicIpRowShown() const
    {
        return !ForGameCube() && PublicIpAvailable()
            && XRCCTRL(*dlg, "Server", wxRadioButton)->GetValue();
    }

    void InitPublicIp()
    {
        auto* upnp = XRCCTRL(*dlg, "LinkUPnP", wxCheckBox);
        if (link_upnp::Compiled())
            upnp->SetValidator(widgets::OptionBoolValidator(config::OptionID::kGBALinkUPnP));
        else
            upnp->Hide();

        if (!PublicIpAvailable()) {
            XRCCTRL(*dlg, "PublicIPLab", wxStaticText)->Hide();
            XRCCTRL(*dlg, "PublicIP", wxTextCtrl)->Hide();
            XRCCTRL(*dlg, "CopyPublicIP", wxButton)->Hide();
            XRCCTRL(*dlg, "PublicIPNote", wxStaticText)->Hide();
            return;
        }

        dlg->Bind(wxEVT_BUTTON, &NetLink_t::CopyPublicIp, this, XRCID("CopyPublicIP"));
#ifdef VBAM_LINK_PUBLIC_IP_HTTPS
        dlg->Bind(wxEVT_WEBREQUEST_STATE, &NetLink_t::OnIpRequestState, this);
#endif
    }

    void StartPublicIpLookup()
    {
        if (!PublicIpAvailable())
            return;

        XRCCTRL(*dlg, "PublicIP", wxTextCtrl)->SetValue(_("Looking up..."));
        XRCCTRL(*dlg, "CopyPublicIP", wxButton)->Disable();
        SetPublicIpNote(wxEmptyString);
        upnp_address.clear();
        const int lookup = ++ip_lookup;

#ifdef VBAM_LINK_PUBLIC_IP_HTTPS
        if (ip_request.IsOk() && ip_request.GetState() == wxWebRequest::State_Active)
            ip_request.Cancel();
        ip_request = wxWebRequest();
#endif

        // Called on the worker thread, or right away when UPnP is off. The
        // dialog lives as long as the main frame, whose destructor calls
        // link_upnp::Shutdown(), after which this is never called.
        wxDialog* d = dlg;
        NetLink_t* self = this;
        link_upnp::QueryExternalAddressAsync([d, self, lookup](const std::string& address) {
            d->CallAfter([self, lookup, address] { self->OnUpnpAddress(lookup, address); });
        });
    }

    void OnUpnpAddress(int lookup, const std::string& address)
    {
        if (lookup != ip_lookup)
            return;

        if (link_upnp::IsPublic(link_upnp::ClassifyIPv4(address))) {
            ShowPublicIp(address);
            return;
        }

        upnp_address = address;

#ifdef VBAM_LINK_PUBLIC_IP_HTTPS
        // A service that answers with the bare address; it is sent nothing
        // but a generic User-Agent.
        wxWebSession& session = wxWebSession::GetDefault();
        if (session.IsOpened()) {
            ip_request = session.CreateRequest(dlg, "https://api.ipify.org");
            if (ip_request.IsOk()) {
                ip_request.SetHeader("User-Agent", "VisualBoyAdvance-M");
#if wxCHECK_VERSION(3, 3, 0)
                ip_request.SetTimeouts(10 * 1000, 10 * 1000);
#endif
                ip_request_lookup = lookup;
                ip_request.Start();
                return;
            }
        }
#endif

        ShowPublicIp(std::string());
    }

#ifdef VBAM_LINK_PUBLIC_IP_HTTPS
    void OnIpRequestState(wxWebRequestEvent& ev)
    {
        std::string address;

        switch (ev.GetState()) {
        case wxWebRequest::State_Completed: {
            if (ev.GetResponse().IsOk() && ev.GetResponse().GetStatus() == 200) {
                wxString body = ev.GetResponse().AsString();
                body.Trim(true).Trim(false);
                const std::string text(body.utf8_str());
                if (link_upnp::ClassifyIPv4(text) != link_upnp::AddressKind::kInvalid)
                    address = text;
            }
            break;
        }
        case wxWebRequest::State_Failed:
        case wxWebRequest::State_Unauthorized:
            break;
        default:
            // Active, Idle, or a lookup this one replaced (Cancelled).
            return;
        }

        if (ip_request_lookup != ip_lookup)
            return;

        ip_request = wxWebRequest();
        ShowPublicIp(address);
    }
#endif

    // Shows `address` (the router's private one, or "Unavailable", when
    // empty), with a note when the router's own address is not public.
    void ShowPublicIp(const std::string& address)
    {
        wxString shown = wxString::FromUTF8(address.c_str());
        if (shown.empty())
            shown = upnp_address.empty() ? wxString(_("Unavailable"))
                                         : wxString::FromUTF8(upnp_address.c_str());

        XRCCTRL(*dlg, "PublicIP", wxTextCtrl)->SetValue(shown);
        XRCCTRL(*dlg, "CopyPublicIP", wxButton)->Enable(!address.empty() || !upnp_address.empty());

        wxString note;
        if (!upnp_address.empty()) {
            const wxString router = wxString::FromUTF8(upnp_address.c_str());
            if (link_upnp::ClassifyIPv4(upnp_address) == link_upnp::AddressKind::kSharedCgn)
                note.Printf(_("Your router's internet address, %s, is carrier-grade NAT: players on the internet cannot connect to this computer, even with the port forwarded."),
                            router);
            else
                note.Printf(_("Your router's internet address, %s, is private (it is behind another router): players on the internet cannot connect unless that router forwards the port too."),
                            router);
        }
        SetPublicIpNote(note);
    }

    void SetPublicIpNote(const wxString& note)
    {
        auto* lab = XRCCTRL(*dlg, "PublicIPNote", wxStaticText);
        if (lab->GetLabel() == note)
            return;
        lab->SetLabel(note);
        lab->Wrap(300);
        // The lookup can finish while the dialog shows the client, which
        // has no use for the note.
        lab->Show(!note.empty() && PublicIpRowShown());
        dlg->Layout();
        dlg->Fit();
    }

    void CopyPublicIp(wxCommandEvent& ev)
    {
        (void)ev; // unused param
        const wxString address = XRCCTRL(*dlg, "PublicIP", wxTextCtrl)->GetValue();
#if wxUSE_CLIPBOARD
        if (wxTheClipboard->Open()) {
            wxTheClipboard->SetData(new wxTextDataObject(address));
            wxTheClipboard->Close();
        }
#elif defined(__WXRETRO68__)
        // wxRetro68 has no wxClipboard; an address is ASCII.
        const wxScopedCharBuffer text = address.ToAscii();
        retro68::CopyTextToScrap(text.data(), text.length());
#endif
    }
    // attached to OK, so skip when OK
    void NetConnect(wxCommandEvent& ev)
    {
        static const int length = 256;

        if (!dlg->Validate() || !dlg->TransferDataFromWindow())
            return;

        IP_LINK_PORT         = gopts.link_port;
        IP_LINK_BIND_ADDRESS = gopts.server_ip;

        if (!server) {
            bool valid = SetLinkServerHost(gopts.link_host.utf8_str());

            if (!valid) {
                wxMessageBox(_("You must enter a valid host name"),
                    _("Host name invalid"), wxICON_ERROR | wxOK);
                return;
            }
        }

        MainFrame* mf = wxGetApp().frame;

        const bool buttons = ButtonsModeSelected();
        const bool rollback = RollbackModeSelected();

        // Backstop for the 2-player limit of the Game Boy's cable: a game
        // with no Four Player Adapter, and the client (which does not choose
        // the mode), run two players.
        if (mf->GetConfiguredLinkMode() == LINK_GAMEBOY_SOCKET
            && ((!buttons && !rollback) || GBCableOnly()))
            n_players = 2;

        if (server) {
            OPTION(kGBALinkButtons) = buttons;
            OPTION(kGBALinkButtonsRom) =
                XRCCTRL(*dlg, "ButtonsRom", wxFilePickerCtrl)->GetPath();
            OPTION(kGBALinkButtonsRom3) =
                XRCCTRL(*dlg, "ButtonsRom3", wxFilePickerCtrl)->GetPath();
            OPTION(kGBALinkButtonsRom4) =
                XRCCTRL(*dlg, "ButtonsRom4", wxFilePickerCtrl)->GetPath();
        }
        LinkButtonsHostConfig buttons_host;
        if (buttons && !MakeButtonsHost(buttons_host))
            return;
        SetLinkButtonsHost(buttons ? &buttons_host : nullptr);
        SetLinkRollback(rollback);

        gopts.link_num_players = n_players;
        update_opts(); // save client host
        // Close any previous link
        CloseLink();
        wxString connmsg;
        wxString title;
        EnableLinkServer(server, gopts.link_num_players - 1);

        if (server) {
            char host[length];
            if (!GetLinkServerHost(host, length)) {
                wxMessageBox(_("You must enter a valid host name"),
                    _("Host name invalid"), wxICON_ERROR | wxOK);
            }
            title.Printf(_("Waiting for clients..."));
            connmsg.Printf(_("Server IP address is: %s\n"), wxString(host, wxConvLibc).c_str());
        } else {
            title.Printf(_("Waiting for connection..."));
            connmsg.Printf(_("Connecting to %s\n"), gopts.link_host.c_str());
        }

        // Init link
        ConnectionState state = InitLink(mf->GetConfiguredLinkMode(), &CurrentGB(), &CurrentGBA());
        const bool init_failed = state == LINK_ERROR;

        // Display a progress dialog while the connection is establishing
        if (state == LINK_NEEDS_UPDATE) {
            widgets::PulseActionDialog pdlg(dlg, title, connmsg,
                [&](wxString& msg) {
                    char message[length];
                    state = ConnectLinkUpdate(message, length);
                    connmsg = wxString(message, wxConvLibc);
                    msg = connmsg;
                    return state == LINK_NEEDS_UPDATE;
                });
            pdlg.ShowModal();
            if (pdlg.WasCancelled()) {
                state = LINK_ABORT;
            }
        }

        // The user canceled the connection attempt
        if (state == LINK_ABORT) {
            CloseLink();
        }

        // Something failed during init
        if (state == LINK_ERROR) {
            CloseLink();

            // An InitLink failure already queued a specific systemMessage
            // (bad bind address, port in use, ...); only failures from the
            // connect pulse loop need reporting here, and connmsg holds
            // the loop's last status ("Connection to server timed out.").
            if (!init_failed)
                wxLogError(_("Link connection failed: %s"), connmsg);
        }

        if (GetLinkMode() != LINK_DISCONNECTED) {
            connmsg.Replace(wxT("\n"), wxT(" "));
            systemScreenMessage(connmsg);
            ev.Skip(); // all OK
        }
    }
} net_link_handler;

void PrepareNetLinkDialog()
{
    net_link_handler.ShowChoices();
}

bool NetLinkWithoutGame()
{
    const bool chosen = XRCCTRL(*net_link_handler.dlg, "LinkNoCartridge", wxCheckBox)->GetValue();
    if (NetLink_t::ForGameCube()) {
        OPTION(kGBALinkNoCartridge) = chosen;
        return chosen;
    }
    // In button press mode the server runs this player's game.
    return chosen && NetLink_t::ForGBACable() && !net_link_handler.server
        && !LinkButtonsClientActive();
}
#endif

// manage the cheat list dialog
static class CheatList_t : public wxEvtHandler {
public:
    wxDialog* dlg;
    wxCheckedListCtrl* list;
    wxListItem item0, item1;
    int col1minw;
    wxString cheatdir, cheatfn, deffn;
    bool isgb;
    bool* dirty;

    // add/edit dialog
    wxString ce_desc;
    wxString ce_codes;
    wxChoice* ce_type_ch;
    wxControl* ce_codes_tc;
    int ce_type;

    void Reload()
    {
        list->DeleteAllItems();
        Reload(0);
    }

    void Reload(int start)
    {
        if (isgb) {
            for (int i = start; i < CurrentGB().gbCheatNumber; i++) {
                item0.SetId(i);
                item0.SetText(wxString(CurrentGB().gbCheatList[i].cheatCode, wxConvLibc));
                list->InsertItem(item0);
                item1.SetId(i);
                item1.SetText(wxString(CurrentGB().gbCheatList[i].cheatDesc, wxConvUTF8));
                list->SetItem(item1);
                list->Check(i, CurrentGB().gbCheatList[i].enabled);
            }
        } else {
            for (int i = start; i < CurrentGBA().cheatsNumber; i++) {
                item0.SetId(i);
                item0.SetText(wxString(CurrentGBA().cheatsList[i].codestring, wxConvLibc));
                list->InsertItem(item0);
                item1.SetId(i);
                item1.SetText(wxString(CurrentGBA().cheatsList[i].desc, wxConvUTF8));
                list->SetItem(item1);
                list->Check(i, CurrentGBA().cheatsList[i].enabled);
            }
        }

        AdjustDescWidth();
    }

    void Tool(wxCommandEvent& ev)
    {
        switch (ev.GetId()) {
        case wxID_OPEN: {
            wxFileDialog subdlg(dlg, _("Select cheat file"), cheatdir, cheatfn,
                _("VBA cheat lists (*.clt)|*.clt|CHT cheat lists (*.cht)|*.cht"),
                wxFD_OPEN | wxFD_FILE_MUST_EXIST);

            SetGenericPath(subdlg, cheatdir);

            int ret = subdlg.ShowModal();
            cheatdir = subdlg.GetDirectory();
            cheatfn = subdlg.GetPath();

            if (ret != wxID_OK)
                break;

            bool cld;

            if (isgb)
                cld = CurrentGB().gbCheatsLoadCheatList(UTF8(cheatfn));
            else {
                if (cheatfn.EndsWith(wxT(".clt"))) {
                    cld = CurrentGBA().cheatsLoadCheatList(UTF8(cheatfn));

                    if (cld) {
                        *dirty = cheatfn != deffn;
                        systemScreenMessage(_("Loaded cheats"));
                    } else
                        *dirty = true; // attempted load always clears
                } else {
                    // cht format
                    wxFileInputStream input(cheatfn);
                    wxTextInputStream text(input, wxT("\x09"), wxConvUTF8);
                    wxString cheat_desc = wxT("");

                    while (input.IsOk() && !input.Eof()) {
                        wxString line = text.ReadLine().Trim();

                        if (line.Contains(wxT("[")) && !line.Contains(wxT("="))) {
                            cheat_desc = line.AfterFirst('[').BeforeLast(']');
                        }

                        if (line.Contains(wxT("=")) && cheat_desc != wxT("GameInfo")) {
                            while ((input.IsOk() && !input.Eof()) && (line.EndsWith(wxT(";")) || line.EndsWith(wxT(",")))) {
                                line = line + text.ReadLine().Trim();
                            }

                            ParseChtLine(cheat_desc, line);
                        }
                    }

                    *dirty = true;
                }
            }

            Reload();
        } break;

        case wxID_SAVE: {
            wxFileDialog subdlg(dlg, _("Select cheat file"), cheatdir,
                cheatfn, _("VBA cheat lists (*.clt)|*.clt"),
                wxFD_SAVE | wxFD_OVERWRITE_PROMPT);

            SetGenericPath(subdlg, cheatdir);

            int ret = subdlg.ShowModal();
            cheatdir = subdlg.GetDirectory();
            cheatfn = subdlg.GetPath();

            if (ret != wxID_OK)
                break;

            // note that there is no way to test for succes of save
            if (isgb)
                CurrentGB().gbCheatsSaveCheatList(UTF8(cheatfn));
            else
                CurrentGBA().cheatsSaveCheatList(UTF8(cheatfn));

            if (cheatfn == deffn)
                *dirty = false;

            systemScreenMessage(_("Saved cheats"));
        } break;

        case wxID_ADD: {
            int ncheats = isgb ? CurrentGB().gbCheatNumber : CurrentGBA().cheatsNumber;
            ce_codes = wxEmptyString;
            wxDialog* subdlg = GetXRCDialog("CheatEdit");
            dlg->SetWindowStyle(wxCAPTION | wxRESIZE_BORDER);

            // Clear the code the last close left: wxMSW refuses to show a dialog whose return code is non-zero (wxWidgets 2c91688252), and this is a reused instance.
            subdlg->SetReturnCode(0);
            subdlg->ShowModal();
            AddCheat();
            Reload(ncheats);
        } break;

        case wxID_REMOVE: {
            bool asked = false, restore = false;

            for (int i = list->GetItemCount() - 1; i >= 0; i--)
                if (list->GetItemState(i, wxLIST_STATE_SELECTED)) {
                    list->DeleteItem(i);

                    if (isgb)
                        CurrentGB().gbCheatRemove(i);
                    else {
                        if (!asked) {
                            asked = true;
                            restore = wxMessageBox(_("Restore old values?"),
                                          _("Removing cheats"),
                                          wxYES_NO | wxICON_QUESTION)
                                == wxYES;
                        }

                        CurrentGBA().cheatsDelete(i, restore);
                    }
                }
        } break;

        case wxID_CLEAR:
            if (isgb) {
                if (CurrentGB().gbCheatNumber) {
                    *dirty = true;
                    CurrentGB().gbCheatRemoveAll();
                }
            } else {
                if (CurrentGBA().cheatsNumber) {
                    bool restore = wxMessageBox(_("Restore old values?"),
                                       _("Removing cheats"),
                                       wxYES_NO | wxICON_QUESTION)
                        == wxYES;
                    *dirty = true;
                    CurrentGBA().cheatsDeleteAll(restore);
                }
            }

            Reload();
            break;

        case wxID_SELECTALL:
            // FIXME: probably ought to limit to selected items if any items
            // are selected
            *dirty = true;

            if (isgb) {
                int i;

                for (i = 0; i < CurrentGB().gbCheatNumber; i++)
                    if (!CurrentGB().gbCheatList[i].enabled)
                        break;

                if (i < CurrentGB().gbCheatNumber)
                    for (; i < CurrentGB().gbCheatNumber; i++) {
                        CurrentGB().gbCheatEnable(i);
                        list->Check(i, true);
                    }
                else
                    for (i = 0; i < CurrentGB().gbCheatNumber; i++) {
                        CurrentGB().gbCheatDisable(i);
                        list->Check(i, false);
                    }
            } else {
                int i;

                for (i = 0; i < CurrentGBA().cheatsNumber; i++)
                    if (!CurrentGBA().cheatsList[i].enabled)
                        break;

                if (i < CurrentGBA().cheatsNumber)
                    for (; i < CurrentGBA().cheatsNumber; i++) {
                        CurrentGBA().cheatsEnable(i);
                        list->Check(i, true);
                    }
                else
                    for (i = 0; i < CurrentGBA().cheatsNumber; i++) {
                        CurrentGBA().cheatsDisable(i);
                        list->Check(i, false);
                    }
            }

            break;
        }
    }

    void Check(wxListEvent& ev)
    {
        int ch = ev.GetIndex();

        if (isgb) {
            if (!CurrentGB().gbCheatList[ch].enabled) {
                CurrentGB().gbCheatEnable(ev.GetIndex());
                *dirty = true;
            }
        } else {
            if (!CurrentGBA().cheatsList[ch].enabled) {
                CurrentGBA().cheatsEnable(ev.GetIndex());
                *dirty = true;
            }
        }
    }

    void UnCheck(wxListEvent& ev)
    {
        int ch = ev.GetIndex();

        if (isgb) {
            if (CurrentGB().gbCheatList[ch].enabled) {
                CurrentGB().gbCheatDisable(ev.GetIndex());
                *dirty = true;
            }
        } else {
            if (CurrentGBA().cheatsList[ch].enabled) {
                CurrentGBA().cheatsDisable(ev.GetIndex());
                *dirty = true;
            }
        }
    }

    void AddCheat()
    {
        wxStringTokenizer tk(ce_codes.MakeUpper());

        while (tk.HasMoreTokens()) {
            wxString tok = tk.GetNextToken();

            if (isgb) {
                if (!ce_type)
                    CurrentGB().gbAddGsCheat(tok.utf8_str(), ce_desc.utf8_str());
                else
                    CurrentGB().gbAddGgCheat(tok.utf8_str(), ce_desc.utf8_str());
            } else {
                // Flashcart CHT format
                if (tok.Contains(wxT("="))) {
                    ParseChtLine(ce_desc, tok);
                }
                // Generic Code
                else if (tok.Contains(wxT(":")))
                    CurrentGBA().cheatsAddCheatCode(tok.utf8_str(), ce_desc.utf8_str());
                // following determination of type by lengths is
                // same used by win32 and gtk code
                // and like win32/gtk code, user-chosen fmt is ignored
                else if (tok.size() == 12) {
                    tok = tok.substr(0, 8) + wxT(' ') + tok.substr(8);
                    CurrentGBA().cheatsAddCBACode(tok.utf8_str(), ce_desc.utf8_str());
                } else if (tok.size() == 16)
                    // not sure why 1-tok is !v3 and 2-tok is v3..
                    CurrentGBA().cheatsAddGSACode(tok.utf8_str(), ce_desc.utf8_str(), false);
                // CBA codes are assumed to be N+4, and anything else
                // is assumed to be GSA v3 (although I assume the
                // actual formats should be 8+4 and 8+8)
                else {
                    if (!tk.HasMoreTokens()) {
                        // throw an error appropriate to chosen type
                        if (ce_type == 1) // GSA
                            CurrentGBA().cheatsAddGSACode(tok.utf8_str(), ce_desc.utf8_str(), false);
                        else
                            CurrentGBA().cheatsAddCBACode(tok.utf8_str(), ce_desc.utf8_str());
                    } else {
                        wxString tok2 = tk.GetNextToken();

                        if (tok2.size() == 4) {
                            tok += wxT(' ') + tok2;
                            CurrentGBA().cheatsAddCBACode(tok.utf8_str(), ce_desc.utf8_str());
                        } else {
                            tok += tok2;
                            CurrentGBA().cheatsAddGSACode(tok.utf8_str(), ce_desc.utf8_str(), true);
                        }
                    }
                }
            }
        }
    }

    void ParseChtLine(wxString desc, wxString tok);

    void Edit(wxListEvent& ev)
    {
        int id = ev.GetIndex();
        // GetItem() followed by GetText doesn't work, so retrieve from
        // source
        wxString odesc, ocode;
        bool ochecked;
        int otype;

        if (isgb) {
            ochecked = CurrentGB().gbCheatList[id].enabled;
            ce_codes = ocode = wxString(CurrentGB().gbCheatList[id].cheatCode, wxConvLibc);
            ce_desc = odesc = wxString(CurrentGB().gbCheatList[id].cheatDesc, wxConvUTF8);

            if (ce_codes.find(wxT('-')) == wxString::npos)
                otype = ce_type = 0;
            else
                otype = ce_type = 1;
        } else {
            ochecked = CurrentGBA().cheatsList[id].enabled;
            ce_codes = ocode = wxString(CurrentGBA().cheatsList[id].codestring, wxConvLibc);
            ce_desc = odesc = wxString(CurrentGBA().cheatsList[id].desc, wxConvUTF8);

            if (ce_codes.find(wxT(':')) != wxString::npos)
                otype = ce_type = 0;
            else if (ce_codes.find(wxT(' ')) == wxString::npos)
                otype = ce_type = 1;
            else
                otype = ce_type = 2;
        }

        wxDialog* subdlg = GetXRCDialog("CheatEdit");
        dlg->SetWindowStyle(wxCAPTION | wxRESIZE_BORDER);

        // Clear the code the last close left: wxMSW refuses to show a dialog whose return code is non-zero (wxWidgets 2c91688252), and this is a reused instance.
        subdlg->SetReturnCode(0);
        if (subdlg->ShowModal() != wxID_OK)
            return;

        if (otype != ce_type || ocode != ce_codes) {
            // vba core certainly doesn't make this easy
            // there is no "change" function, so the only way to retain
            // the old order is to delete this and all subsequent items, and
            // then re-add them
            // The MFC code got around this by not even supporting edits on
            // gba codes (which have order dependencies) and just forcing
            // edited codes to the rear on gb codes.
            // It might be safest to only support desc edits, and force the
            // user to re-enter codes to change them
            int ncodes = isgb ? CurrentGB().gbCheatNumber : CurrentGBA().cheatsNumber;

            if (ncodes > id + 1) {
                wxString codes[MAX_CHEATS];
                wxString descs[MAX_CHEATS];
                bool checked[MAX_CHEATS];
                bool v3[MAX_CHEATS];

                for (int i = id + 1; i < ncodes; i++) {
                    codes[i - id - 1] = wxString(isgb ? CurrentGB().gbCheatList[i].cheatCode : CurrentGBA().cheatsList[i].codestring,
                        wxConvLibc);
                    descs[i - id - 1] = wxString(isgb ? CurrentGB().gbCheatList[i].cheatDesc : CurrentGBA().cheatsList[i].desc,
                        wxConvUTF8);
                    checked[i - id - 1] = isgb ? CurrentGB().gbCheatList[i].enabled : CurrentGBA().cheatsList[i].enabled;
                    v3[i - id - 1] = isgb ? false : CurrentGBA().cheatsList[i].code == 257;
                }

                for (int i = ncodes - 1; i >= id; i--) {
                    list->DeleteItem(i);

                    if (isgb)
                        CurrentGB().gbCheatRemove(i);
                    else
                        CurrentGBA().cheatsDelete(i, CurrentGBA().cheatsList[i].enabled);
                }

                AddCheat();

                if (!ochecked) {
                    if (isgb)
                        CurrentGB().gbCheatDisable(id);
                    else
                        CurrentGBA().cheatsDisable(id);
                }

                for (int i = id + 1; i < ncodes; i++) {
                    ce_codes = codes[i - id - 1];
                    ce_desc = descs[i - id - 1];

                    if (isgb) {
                        if (ce_codes.find(wxT('-')) == wxString::npos)
                            ce_type = 0;
                        else
                            ce_type = 1;
                    } else {
                        if (ce_codes.find(wxT(':')) != wxString::npos)
                            ce_type = 0;
                        else if (ce_codes.find(wxT(' ')) == wxString::npos) {
                            ce_type = 1;

                            if (v3[i - id - 1])
                                ce_codes.insert(8, 1, wxT(' '));
                        } else {
                            ce_type = 2;
                        }
                    }

                    AddCheat();

                    if (!checked[i - id - 1]) {
                        if (isgb)
                            CurrentGB().gbCheatDisable(i);
                        else
                            CurrentGBA().cheatsDisable(i);
                    }
                }
            } else {
                list->DeleteItem(id);

                if (isgb)
                    CurrentGB().gbCheatRemove(id);
                else
                    CurrentGBA().cheatsDelete(id, CurrentGBA().cheatsList[id].enabled);

                AddCheat();

                if (!ochecked) {
                    if (isgb)
                        CurrentGB().gbCheatDisable(id);
                    else
                        CurrentGBA().cheatsDisable(id);
                }
            }

            Reload(id);
        } else if (ce_desc != odesc) {
            *dirty = true;
            char* p = isgb ? CurrentGB().gbCheatList[id].cheatDesc : CurrentGBA().cheatsList[id].desc;
#if __STDC_WANT_SECURE_LIB__
            strncpy_s(p, sizeof(CurrentGBA().cheatsList[0].desc), ce_desc.utf8_str(), sizeof(CurrentGBA().cheatsList[0].desc));
#else
            strncpy(p, ce_desc.utf8_str(), sizeof(CurrentGBA().cheatsList[0].desc));
#endif
            p[sizeof(CurrentGBA().cheatsList[0].desc) - 1] = 0;
            item1.SetId(id);
            item1.SetText(wxString(p, wxConvUTF8));
            list->SetItem(item1);
        }
    }

    void AdjustDescWidth()
    {
        // why is it so hard to get an accurate measurement out of wx?
        // on msw, wxLIST_AUTOSIZE might actually be accurate.  On wxGTK,
        // and probably wxMAC (both of which use generic impl) wrong
        // font is used both for rendering (col 0's font) and for
        // wxLIST_AUTOSIZE calculation (the widget's font).
        // The only way to defeat this is to calculate size manually
        // Instead, this just allows user to set max size, and retains
        // it.
        int ow = list->GetColumnWidth(1);
        list->SetColumnWidth(1, wxLIST_AUTOSIZE);
        int cw = list->GetColumnWidth(1);
        // subtracted in renderer from width avail for text
        // but not added in wxLIST_AUTOSIZE
        cw += 8;

        if (cw < col1minw)
            cw = col1minw;

        if (cw < ow)
            cw = ow;

        list->SetColumnWidth(1, cw);
    }
} cheat_list_handler;

void CheatList_t::ParseChtLine(wxString desc, wxString tok)
{
    wxString cheat_opt = tok.BeforeFirst(wxT('='));
    wxString cheat_set = tok.AfterFirst(wxT('='));
    wxStringTokenizer addr_tk(cheat_set.MakeUpper(), wxT(";"));

    while (addr_tk.HasMoreTokens()) {
        wxString addr_token = addr_tk.GetNextToken();
        wxString cheat_addr = addr_token.BeforeFirst(wxT(','));
        wxString values = addr_token.AfterFirst(wxT(','));
        wxString cheat_desc = desc + wxT(":") + cheat_opt;
        wxString cheat_line;
        wxString cheat_value;
        uint32_t address = 0;
        uint32_t value = 0;
        sscanf(cheat_addr.utf8_str(), "%8x", &address);

        if (address < 0x40000)
            address += 0x2000000;
        else
            address += 0x3000000 - 0x40000;

        wxStringTokenizer value_tk(values.MakeUpper(), wxT(","));

        while (value_tk.HasMoreTokens()) {
            wxString value_token = value_tk.GetNextToken();
            sscanf(value_token.utf8_str(), "%2x", &value);
            cheat_line.Printf(wxT("%08X"), address);
            cheat_value.Printf(wxT("%02X"), value);
            cheat_line = cheat_line + wxT(":") + cheat_value;
            CurrentGBA().cheatsAddCheatCode(cheat_line.utf8_str(), cheat_desc.utf8_str());
            address++;
        }
    }
}

// onshow handler for above, in the form of an overzealous validator
class CheatListFill : public wxValidator {
public:
    CheatListFill()
        : wxValidator()
    {
    }
    CheatListFill(const CheatListFill& e)
        : wxValidator()
    {
        (void)e; // unused params
    }
    wxObject* Clone() const { return new CheatListFill(*this); }
    bool TransferFromWindow() { return true; }
    bool Validate(wxWindow* p) {
        (void)p; // unused params
        return true;
    }
    bool TransferToWindow()
    {
        CheatList_t& clh = cheat_list_handler;
        GameArea* panel = wxGetApp().frame->GetPanel();
        clh.isgb = panel->game_type() == IMAGE_GB;
        clh.dirty = &panel->cheats_dirty;
        clh.cheatfn = panel->game_name() + wxT(".clt");
        clh.cheatdir = panel->game_dir();
        clh.deffn = wxFileName(clh.cheatdir, clh.cheatfn).GetFullPath();
        clh.Reload();
        clh.ce_desc = wxEmptyString;
        wxChoice* ch = clh.ce_type_ch;
        ch->Clear();

        if (clh.isgb) {
            // DO NOT TRANSLATE
            ch->Append("Game Shark");
            ch->Append("Game Genie");
        } else {
            ch->Append(_("Generic Code"));
            // DO NOT TRANSLATE
            ch->Append("Game Shark Advance");
            ch->Append("Code Breaker Advance");
            ch->Append("Flashcart CHT");
        }

        ch->SetSelection(0);
        return true;
    }
};

// manage the cheat search dialog
enum cf_vfmt {
    CFVFMT_SD,
    CFVFMT_UD,
    CFVFMT_UH
};

// virtual ListCtrl for cheat search results
class CheatListCtrl : public wxListCtrl {
public:
    wxArrayInt addrs;
    int cap_size; // size in effect when addrs were generated
    int count8, count16, count32; // number of aligned addresses in addrs
    wxString OnGetItemText(long item, long column) const;

    DECLARE_DYNAMIC_CLASS(CheatListCtrl)
};

IMPLEMENT_DYNAMIC_CLASS(CheatListCtrl, wxListCtrl);

static class CheatFind_t : public wxEvtHandler {
public:
    wxDialog* dlg;
    int valsrc, size, op, fmt;
    int ofmt, osize;
    wxString val_s;
    wxTextCtrl* val_tc;
    CheatListCtrl* list;

    // for enable/disable
    wxRadioButton *old_rb, *val_rb;
    wxControl *update_b, *clear_b, *add_b;

    bool isgb;

    // add dialog
    wxString ca_desc, ca_val;
    wxTextCtrl* ca_val_tc;
    wxControl *ca_fmt, *ca_addr;

    CheatFind_t()
        : wxEvtHandler()
        , dlg(nullptr)
        , valsrc(0)
        , size(0)
        , op(0)
        , fmt(0)
        , val_s()
        , val_tc(nullptr)
        , list(nullptr)
        , old_rb(nullptr)
        , val_rb(nullptr)
        , update_b(nullptr)
        , clear_b(nullptr)
        , add_b(nullptr)
        , ca_val_tc(nullptr)
        , ca_fmt(nullptr)
        , ca_addr(nullptr)
    {
    }
    ~CheatFind_t()
    {
        // not that it matters to anyone but mem leak detectors..
        cheatSearchCleanup(&cheatSearchData);
    }

    void Search(wxCommandEvent& ev)
    {
        dlg->TransferDataFromWindow();

        if (!valsrc && val_s.empty()) {
            wxLogError(_("Number cannot be empty"));
            return;
        }

        if (!cheatSearchData.count)
            ResetSearch(ev);

        if (valsrc)
            cheatSearch(&cheatSearchData, op, size, fmt == CFVFMT_SD);
        else
            cheatSearchValue(&cheatSearchData, op, size, fmt == CFVFMT_SD,
                SignedValue());

        Deselect();
        list->addrs.clear();
        list->count8 = list->count16 = list->count32 = 0;
        list->cap_size = size;

        for (int i = 0; i < cheatSearchData.count; i++) {
            CheatSearchBlock* block = &cheatSearchData.blocks[i];

            for (int j = 0; j < block->size; j += (1 << size)) {
                if (IS_BIT_SET(block->bits, j)) {
                    list->addrs.push_back((i << 28) + j);

                    if (!(j & 1))
                        list->count16++;

                    if (!(j & 3))
                        list->count32++;

// since listctrl is virtual, it should be able to handle
// at least 256k results, which is about the most you
// will ever get
/*

                                        if (list->addrs.size() > 1000)
                                        {
                                                wxLogError(_("Search produced %d results.  Please refine better"),
                                                           list->addrs.size());
                                                list->addrs.clear();
                                                return;
                                        }

*/
                }
            }
        }

        if (list->addrs.empty()) {
            wxLogError(_("Search produced no results"));
            // no point in keeping empty search results around
            ResetSearch(ev);

            if (old_rb->GetValue()) {
                val_rb->SetValue(true);
                // SetValue doesn't generate an event
                val_tc->Enable();
            }

            old_rb->Disable();
            update_b->Disable();
            clear_b->Disable();
        } else {
            switch (size) {
            case BITS_32:
                list->count16 = list->count32 * 2;

            // fall through
            case BITS_16:
                list->count8 = list->count16 * 2;
                break;

            case BITS_8:
                list->count8 = list->addrs.size();
            }

            old_rb->Enable();
            update_b->Enable();
            clear_b->Enable();
        }

        list->SetItemCount(list->addrs.size());
        list->Refresh();
    }

    void UpdateVals(wxCommandEvent& ev)
    {
        (void)ev; // unused params
        if (cheatSearchData.count) {
            cheatSearchUpdateValues(&cheatSearchData);

            if (list->count8)
                list->Refresh();

            update_b->Disable();
        }
    }

    void ResetSearch(wxCommandEvent& ev)
    {
        (void)ev; // unused params
        if (!cheatSearchData.count) {
            CheatSearchBlock* block = cheatSearchData.blocks;

            if (isgb) {
                block->offset = 0xa000;

                if (CurrentGB().gbRam)
                    block->data = CurrentGB().gbRam;
                else
                    block->data = &CurrentGB().gbMemory[0xa000];

                block->saved = (uint8_t*)malloc(CurrentGB().g_gbCartData.ram_size());
                block->size = CurrentGB().g_gbCartData.ram_size();
                block->bits = (uint8_t*)malloc(CurrentGB().g_gbCartData.ram_size() >> 3);

                if (CurrentGB().gbCgbMode) {
                    block++;
                    block->offset = 0xc000;
                    block->data = &CurrentGB().gbMemory[0xc000];
                    block->saved = (uint8_t*)malloc(0x1000);
                    block->size = 0x1000;
                    block->bits = (uint8_t*)malloc(0x1000 >> 3);
                    block++;
                    block->offset = 0xd000;
                    block->data = CurrentGB().gbWram;
                    block->saved = (uint8_t*)malloc(0x8000);
                    block->size = 0x8000;
                    block->bits = (uint8_t*)malloc(0x8000 >> 3);
                } else {
                    block++;
                    block->offset = 0xc000;
                    block->data = &CurrentGB().gbMemory[0xc000];
                    block->saved = (uint8_t*)malloc(0x2000);
                    block->size = 0x2000;
                    block->bits = (uint8_t*)malloc(0x2000 >> 3);
                }
            } else {
                block->size = 0x40000;
                block->offset = 0x2000000;
                block->bits = (uint8_t*)malloc(0x40000 >> 3);
                block->data = CurrentGBA().g_workRAM;
                block->saved = (uint8_t*)malloc(0x40000);
                block++;
                block->size = 0x8000;
                block->offset = 0x3000000;
                block->bits = (uint8_t*)malloc(0x8000 >> 3);
                block->data = CurrentGBA().g_internalRAM;
                block->saved = (uint8_t*)malloc(0x8000);
            }

            cheatSearchData.count = (int)((block + 1) - cheatSearchData.blocks);
        }

        cheatSearchStart(&cheatSearchData);

        if (list->count8) {
            Deselect();
            list->count8 = list->count16 = list->count32 = 0;
            list->addrs.clear();
            list->SetItemCount(0);
            list->Refresh();

            if (old_rb->GetValue()) {
                val_rb->SetValue(true);
                // SetValue doesn't generate an event
                val_tc->Enable();
            }

            old_rb->Disable();
            update_b->Disable();
            clear_b->Disable();
        }
    }

    void Deselect()
    {
        int idx = list->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED);

        if (idx >= 0)
            list->SetItemState(idx, 0, wxLIST_STATE_SELECTED);

        add_b->Disable();
    }

    void Select(wxListEvent& ev)
    {
        add_b->Enable(list->GetItemState(ev.GetIndex(), wxLIST_STATE_SELECTED) != 0);
    }

    void AddCheatB(wxCommandEvent& ev)
    {
        (void)ev; // unused params
        int idx = list->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED);

        if (idx >= 0)
            AddCheat(idx);
    }

    void AddCheatL(wxListEvent& ev)
    {
        AddCheat(ev.GetIndex());
    }

    void AddCheat(int idx)
    {
        wxString addr_s = list->OnGetItemText(idx, 0);
        ca_addr->SetLabel(addr_s);
        wxString s;

        switch (size) {
        case BITS_8:
            s = _("8-bit ");
            break;

        case BITS_16:
            s = _("16-bit ");
            break;

        case BITS_32:
            s = _("32-bit ");
            break;
        }

        switch (fmt) {
        case CFVFMT_SD:
            s += _("Signed decimal");
            break;

        case CFVFMT_UD:
            s += _("Unsigned decimal");
            break;

        case CFVFMT_UH:
            s += _("Unsigned hexadecimal");
            break;
        }

        ca_fmt->SetLabel(s);
        // probably pointless (but inoffensive) to suggest a value
        ca_val = list->OnGetItemText(idx, 2); // sugest "New" value
        SetValVal(ca_val_tc);
        wxDialog* subdlg = GetXRCDialog("CheatAdd");
        dlg->SetWindowStyle(wxCAPTION | wxRESIZE_BORDER);

        // Clear the code the last close left: wxMSW refuses to show a dialog whose return code is non-zero (wxWidgets 2c91688252), and this is a reused instance.
        subdlg->SetReturnCode(0);
        if (subdlg->ShowModal() != wxID_OK)
            return;

        if (ca_val.empty()) {
            wxLogError(_("Number cannot be empty"));
            return;
        }

        uint32_t val = GetValue(ca_val, fmt);

        if (isgb) {
            long bank, addr;
            addr_s.ToLong(&bank, 16);
            addr_s.erase(0, 3);
            addr_s.ToLong(&addr, 16);

            if (addr >= 0xd000)
                bank += 0x90;
            else
                bank = 1;

            for (int i = 0; i < (1 << size); i++) {
                // wxString::Printf validates that each argument's type
                // matches the format specifier exactly. `%02X` wants
                // `unsigned int`; `bank`/`addr` are `long` (64-bit on
                // arm64) so we have to narrow them, otherwise the
                // strict-format assert dismisses the dialog.
                addr_s.Printf(wxT("%02X%02X%02X%02X"),
                              static_cast<unsigned int>(bank),
                              static_cast<unsigned int>(val & 0xff),
                              static_cast<unsigned int>(addr & 0xff),
                              static_cast<unsigned int>(addr >> 8));
                CurrentGB().gbAddGsCheat(addr_s.utf8_str(), ca_desc.utf8_str());
                val >>= 8;
                addr++;
            }
        } else {
            wxString _s;

            switch (size) {
            case BITS_8:
                _s.Printf(wxT(":%02X"), val);
                break;

            case BITS_16:
                _s.Printf(wxT(":%04X"), val);
                break;

            case BITS_32:
                _s.Printf(wxT(":%08X"), val);
                break;
            }

            addr_s.append(_s);
            CurrentGBA().cheatsAddCheatCode(addr_s.utf8_str(), ca_desc.utf8_str());
        }

        // CheatFind_t doesn't share CheatList_t's `dirty` pointer, so
        // cheats added via the cheat-search dialog otherwise never set
        // panel->cheats_dirty and UnloadGame()'s auto-save block (see
        // panel.cpp's `kPrefAutoSaveLoadCheatList && cheats_dirty`
        // guard) would silently skip them.
        if (GameArea* p = wxGetApp().frame->GetPanel())
            p->cheats_dirty = true;
    }

    void SetValVal(wxTextCtrl* tc)
    {
        wxTextValidator* v = wxStaticCast(tc->GetValidator(), wxTextValidator);

        switch (fmt) {
        case CFVFMT_SD:
            v->SetIncludes(val_sigdigits);
            break;

        case CFVFMT_UD:
            v->SetIncludes(val_unsdigits);
            break;

        case CFVFMT_UH:
            v->SetIncludes(val_hexdigits);
            break;
        }
    }

    uint32_t GetValue(wxString& s, int _fmt)
    {
        long val;
        // FIXME: probably ought to throw an error if ToLong
        // returns false or val is out of range
        s.ToLong(&val, _fmt == CFVFMT_UH ? 16 : 10);

        if (size != BITS_32)
            val &= size == BITS_8 ? 0xff : 0xffff;

        return val;
    }

    uint32_t GetValue(int _fmt)
    {
        return GetValue(val_s, _fmt);
    }

    uint32_t GetValue()
    {
        return GetValue(fmt);
    }

    int32_t SignedValue(wxString& s, int _fmt)
    {
        int32_t val = GetValue(s, _fmt);

        if (fmt == CFVFMT_SD) {
            if (size == BITS_8)
                val = (int32_t)(int8_t)val;
            else if (size == BITS_16)
                val = (int32_t)(int16_t)val;
        }

        return val;
    }

    int32_t SignedValue(int _fmt)
    {
        return SignedValue(val_s, _fmt);
    }

    int32_t SignedValue()
    {
        return SignedValue(fmt);
    }

    void FormatValue(int32_t val, wxString& s)
    {
        if (fmt != CFVFMT_SD && size != BITS_32)
            val &= size == BITS_8 ? 0xff : 0xffff;

        // wxString::Printf strict-format checking expects an exact
        // type match: `%u`/`%X` want `unsigned int`, `%d` wants `int`.
        // `val` is `int32_t`, so cast to the type the specifier
        // requires.
        switch (fmt) {
        case CFVFMT_SD:
            s.Printf(wxT("%d"), static_cast<int>(val));
            break;

        case CFVFMT_UD:
            s.Printf(wxT("%u"), static_cast<unsigned int>(val));
            break;

        case CFVFMT_UH:
            switch (size) {
            case BITS_8:
                s.Printf(wxT("%02X"), static_cast<unsigned int>(val));
                break;

            case BITS_16:
                s.Printf(wxT("%04X"), static_cast<unsigned int>(val));
                break;

            case BITS_32:
                s.Printf(wxT("%08X"), static_cast<unsigned int>(val));
                break;
            }
        }
    }

    void UpdateView(wxCommandEvent& ev)
    {
        (void)ev; // unused params
        dlg->TransferDataFromWindow();

        if (ofmt != fmt && !val_s.empty()) {
            int32_t val = GetValue(ofmt);

            switch (fmt) {
            case CFVFMT_SD:
                switch (size) {
                case BITS_8:
                    val = (int32_t)(int8_t)val;
                    break;

                case BITS_16:
                    val = (int32_t)(int16_t)val;
                }

                val_s.Printf(wxT("%d"), static_cast<int>(val));
                break;

            case CFVFMT_UD:
                val_s.Printf(wxT("%u"), static_cast<unsigned int>(val));
                break;

            case CFVFMT_UH:
                val_s.Printf(wxT("%x"), static_cast<unsigned int>(val));
                break;
            }

            val_tc->SetValue(val_s);
        }

        if (ofmt != fmt)
            SetValVal(val_tc);

        if (list->count8 && osize != size) {
            switch (size) {
            case BITS_32:
                list->SetItemCount(list->count32);
                break;

            case BITS_16:
                list->SetItemCount(list->count16);
                break;

            case BITS_8:
                list->SetItemCount(list->count8);
                break;
            }
        }

        if (ofmt != fmt || osize != size)
            list->Refresh();

        ofmt = fmt;
        osize = size;
    }

    void EnableVal(wxCommandEvent& ev)
    {
        val_tc->Enable(ev.GetId() == XRCID("SpecificValue"));
    }

} cheat_find_handler;

// clear cheat find dialog between games
void MainFrame::ResetCheatSearch()
{
    CheatFind_t& cfh = cheat_find_handler;
    cfh.fmt = cfh.size = cfh.op = cfh.valsrc = 0;
    cfh.val_s = wxEmptyString;
    cfh.ca_desc = wxEmptyString;
    cheatSearchCleanup(&cheatSearchData);

    // Only access list if the CheatCreate dialog has been loaded
    if (cfh.list) {
        cfh.Deselect();
        cfh.list->SetItemCount(0);
        cfh.list->count8 = cfh.list->count16 = cfh.list->count32 = 0;
        cfh.list->addrs.clear();
    }
}

// onshow handler for above, in the form of an overzealous validator
class CheatFindFill : public wxValidator {
public:
    CheatFindFill()
        : wxValidator()
    {
    }
    CheatFindFill(const CheatFindFill& e)
        : wxValidator()
    {
        (void)e; // unused params
    }
    wxObject* Clone() const { return new CheatFindFill(*this); }
    bool TransferFromWindow() { return true; }
    bool Validate(wxWindow* p) {
        (void)p; // unused params
        return true;
    }
    bool TransferToWindow()
    {
        CheatFind_t& cfh = cheat_find_handler;
        GameArea* panel = wxGetApp().frame->GetPanel();
        cfh.isgb = panel->game_type() == IMAGE_GB;
        cfh.val_tc->Enable(!cfh.valsrc);
        cfh.ofmt = cfh.fmt;
        cfh.SetValVal(cfh.val_tc);
        return true;
    }
};

// the implementation of the virtual list ctrl for search results
// requires CheatFind_t to be implemented
wxString CheatListCtrl::OnGetItemText(long item, long column) const
{
    wxString s;
    CheatFind_t& cfh = cheat_find_handler;
    // allowing GUI to change format after search makes this a little
    // more complicated than necessary...
    int off = 0;
    int size = cfh.size;

    if (cap_size > size) {
        off = (item & ((1 << (cap_size - size)) - 1)) << size;
        item >>= cap_size - size;
    } else if (cap_size < size) {
        for (size_t i = 0; i < addrs.size(); i++) {
            if (!(addrs[i] & ((1 << size) - 1)) && !item--) {
                item = i;
                break;
            }
        }
    }

    CheatSearchBlock* block = &cheatSearchData.blocks[addrs[item] >> 28];
    off += addrs[item] & 0xfffffff;

    switch (column) {
    case 0: // address
        if (cfh.isgb) {
            int bank = 0;
            int addr = block->offset;

            if (block->offset == 0xa000) {
                bank = off / 0x2000;
                addr += off % 0x2000;
            } else if (block->offset == 0xd000) {
                bank = off / 0x1000;
                addr += off % 0x1000;
            } else
                addr += off;

            s.Printf(wxT("%02X:%04X"),
                     static_cast<unsigned int>(bank),
                     static_cast<unsigned int>(addr));
        } else
            s.Printf(wxT("%08X"),
                     static_cast<unsigned int>(block->offset + off));

        break;

    case 1: // old
        cfh.FormatValue(cheatSearchSignedRead(block->saved, off, size), s);
        break;

    case 2: // new
        cfh.FormatValue(cheatSearchSignedRead(block->data, off, size), s);
        break;
    }

    return s;
}

// disable controls if a GBA game is not loaded
class GBACtrlEnabler : public wxValidator {
public:
    GBACtrlEnabler()
        : wxValidator()
    {
    }
    GBACtrlEnabler(const GBACtrlEnabler& e)
        : wxValidator()
    {
        (void)e; // unused params
    }
    wxObject* Clone() const { return new GBACtrlEnabler(*this); }
    bool TransferFromWindow() { return true; }
    bool Validate(wxWindow* p) {
        (void)p; // unused params
        return true;
    }
    bool TransferToWindow()
    {
        GetWindow()->Enable(wxGetApp().frame->GetPanel()->game_type() == IMAGE_GBA);
        return true;
    }
};

// manage save game area settings for GBA prefs
static class BatConfig_t : public wxEvtHandler {
public:
    wxChoice *type, *size;
    void ChangeType(wxCommandEvent& ev)
    {
        int i = ev.GetSelection();
        size->Enable(!i || i == 3); // automatic/flash
    }
    void Detect(wxCommandEvent& ev)
    {
        (void)ev; // unused params
        uint32_t sz = wxGetApp().frame->GetPanel()->game_size();
        // Only the dialog's choices: the game that runs keeps its chip.
        const GBA::SaveDetection found = CurrentGBA().flashDetect(sz);
        type->SetSelection(found.save_type);

        if (found.save_type == GBA_SAVE_FLASH) {
            size->SetSelection(found.flash_size == 0x20000 ? 1 : 0);
            size->Enable();
        } else {
            size->Disable();
        }
    }
} BatConfigHandler;

// manage throttle spinctrl/canned setting choice interaction
static class ThrottleCtrl_t : public wxEvtHandler {
public:
    wxSpinCtrl* thr;
    wxChoice* thrsel;

    // set thrsel from thr
    void SetThrottleSel(wxSpinEvent& evt)
    {
        (void)evt; // unused params
        DoSetThrottleSel(thr->GetValue());
    }

    void DoSetThrottleSel(uint32_t val)
    {
        if (val <= kMaxThrottlePercent)
            thrsel->SetSelection(static_cast<int>(std::lround((double)val / 25)));
        else
            thrsel->SetSelection(100 / 25);
    }

    // set thr from thrsel
    void SetThrottle(wxCommandEvent& evt)
    {
        (void)evt; // unused params
        uint32_t val = thrsel->GetSelection() * 25;

        if (val <= kMaxThrottlePercent)
            thr->SetValue(val);
        else
            thr->SetValue(100);
    }

    // since this is not the actual dialog, derived from wxDialog, which is
    // the normal way of doing things, do init on the show event instead of
    // constructor
    // could've also used a validator, I guess...
    void Init(wxShowEvent& ev)
    {
        ev.Skip();
        DoSetThrottleSel(coreOptions.throttle);
        // The games run at their own speed while linked.
        thr->Enable(!coreOptions.linked);
        thrsel->Enable(!coreOptions.linked);
    }
} throttle_ctrl;

/////////////////////////////
//Check if a pointer from the XRC file is valid. If it's not, throw an error telling the user.
template <typename T>
void CheckThrowXRCError(T pointer, const wxString& name)
{
    if (pointer == NULL) {
        std::string errormessage = "Unable to load a \"";
        errormessage += typeid(pointer).name();
        errormessage += "\" from the builtin xrc file: ";
        errormessage += name.utf8_str();
        throw std::runtime_error(errormessage);
    }
}

template <typename T>
void CheckThrowXRCError(T pointer, const char* name)
{
    if (pointer == NULL) {
        std::string errormessage = "Unable to load a \"";
        errormessage += typeid(pointer).name();
        errormessage += "\" from the builtin xrc file: ";
        errormessage += name;
        throw std::runtime_error(errormessage);
    }
}

wxDialog* MainFrame::LoadXRCDialog(const char* name)
{
    wxString dname = wxString::FromUTF8(name);
    wxDialog* dialog = dialogs::BaseDialog::LoadDialog(this, dname);
    CheckThrowXRCError(dialog, name);
    return dialog;
}

//This just adds some error checking to the wx XRCCTRL macro
template <typename T>
T* SafeXRCCTRL(wxWindow* parent, const char* name)
{
    wxString dname = wxString::FromUTF8(name);
    //This is needed to work around a bug in XRCCTRL
    wxString Ldname = dname;
    (void)Ldname;
    T* output = XRCCTRL_D(*parent, dname, T);
    CheckThrowXRCError(output, name);
    return output;
}

template <typename T>
T* SafeXRCCTRL(wxWindow* parent, const wxString& name)
{
    T* output = XRCCTRL_D(*parent, name, T);
    CheckThrowXRCError(output, name);
    return output;
}

///Get an object, and set the appropriate validator
//T is the object type, and V is the validator type
template <typename T, typename V>
T* GetValidatedChild(wxWindow* parent, const char* name, const V& validator)
{
    T* child = SafeXRCCTRL<T>(parent, name);
    child->SetValidator(validator);
    return child;
}

void MainFrame::MenuOptionBool(const wxString& menuName, bool field)
{
    int id = wxXmlResource::GetXRCID(menuName);

    for (size_t i = 0; i < checkable_mi.size(); i++) {
        if (checkable_mi[i].cmd != id)
            continue;

        checkable_mi[i].initialized = true;
        checkable_mi[i].mi->Check(field);
        break;
    }
}

void MainFrame::MenuOptionIntMask(const wxString& menuName, int field, int mask)
{
    int id = wxXmlResource::GetXRCID(menuName);
    int value = mask;

    for (size_t i = 0; i < checkable_mi.size(); i++) {
        if (checkable_mi[i].cmd != id)
            continue;

        checkable_mi[i].initialized = true;
        checkable_mi[i].mask = mask;
        checkable_mi[i].val = value;
        checkable_mi[i].mi->Check((field & mask) == value);
        break;
    }
}

void MainFrame::MenuOptionIntRadioValue(const wxString& menuName, int field, int value)
{
    int id = wxXmlResource::GetXRCID(menuName);

    for (size_t i = 0; i < checkable_mi.size(); i++) {
        if (checkable_mi[i].cmd != id)
            continue;

        checkable_mi[i].initialized = true;
        checkable_mi[i].val = field;
        checkable_mi[i].mi->Check(field == value);
        break;
    }
}

// The Windows icon loading code is from:
//
// https://stackoverflow.com/questions/17949693/windows-volume-mixer-icon-size-is-too-large/46310786#46310786
//
// This works around a Windows bug where the icon is too large in the
// app-specific volume controls.

#ifdef __WXMSW__
    #include <windows.h>
    #include <versionhelpers.h>
    #include <commctrl.h>
    #include <wx/msw/private.h>
    typedef int (WINAPI *func_LoadIconWithScaleDown)(HINSTANCE, LPCWSTR, int, int, HICON*);
#endif

void MainFrame::BindAppIcon() {
    // Always go through SetIcon() first, even on Windows where the scaled
    // icons below replace what it puts on the frame. SetIcon() is what fills
    // in the wxIconBundle that GetIcons() hands out, and that bundle is the
    // only way the rest of the app can get at the application icon -- the
    // About box takes its icon from there. Skipping it left the bundle empty,
    // and wxIconBundle::GetIcon() dereferences its (null) ref data on an empty
    // bundle, so Help -> About crashed.
    wxIcon icon = wxXmlResource::Get()->LoadIcon(wxT("MainIcon"));

    if (!icon.IsOk()) {
        wxLogInfo(_("Main icon not found"));
        icon = wxICON(wxvbam);
    }

    SetIcon(icon);

#ifdef __WXMSW__
    // The icon wx just set is scaled down from the 256x256 image in the XRC,
    // which makes the app-specific entry in the Windows volume mixer huge (see
    // #149 and #121). Replace both sizes with properly scaled ones, straight
    // through WM_SETICON so wx's own scaling is not involved.
    if (IsWindowsVistaOrGreater()) {
        wxDynamicLibrary comctl32("comctl32", wxDL_DEFAULT | wxDL_QUIET);
        func_LoadIconWithScaleDown load_icon_scaled = reinterpret_cast<func_LoadIconWithScaleDown>(comctl32.GetSymbol("LoadIconWithScaleDown"));

        HICON hIconLg;
        if (load_icon_scaled && SUCCEEDED(load_icon_scaled(wxGetInstance(), _T("AAAAA_MAINICON"), ::GetSystemMetrics(SM_CXICON), ::GetSystemMetrics(SM_CYICON), &hIconLg))) {
            ::SendMessage(GetHandle(), WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(hIconLg));
        }
        HICON hIconSm;
        if (load_icon_scaled && SUCCEEDED(load_icon_scaled(wxGetInstance(), _T("AAAAA_MAINICON"), ::GetSystemMetrics(SM_CXSMICON), ::GetSystemMetrics(SM_CYSMICON), &hIconSm))) {
            ::SendMessage(GetHandle(), WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(hIconSm));
        }
    }
#endif
}

// If there is a menubar, store all special menuitems
#define XRCITEM_I(id) menubar->FindItem(id, NULL)
#define XRCITEM_D(s) XRCITEM_I(XRCID_D(s))
#define XRCITEM(s) XRCITEM_D(wxT(s))

bool MainFrame::BindControls()
{
    // Make sure display panel present and correct type
    panel = XRCCTRL(*this, "DisplayArea", GameArea);

    if (!panel) {
        wxLogError(_("Main display panel not found"));
        return false;
    }

    panel->SetMainFrame(this);

    panel->AdjustSize(false);
    // only the panel does idle events (the emulator loop)
    // however, do not enable until end of init, since errors will start
    // the idle loop on wxGTK
    wxIdleEvent::SetMode(wxIDLE_PROCESS_SPECIFIED);

    // NOOP if no status area
    SetStatusText(wxT(""));

    wxMenuBar* menubar = GetMenuBar();
    ctx_menu = NULL;

    if (menubar) {
#if 0 // doesn't work in 2.9 at all (causes main menu to malfunction)
                // to fix, recursively copy entire menu insted of just copying
                // menubar.  This means that every saved menu item must also be
                // saved twice...  A lot of work for a mostly worthless feature.
                // If you want the menu, just exit full-screen mode.
                // Either that, or add an option to retain the regular
                // menubar in full-screen mode
                // create a context menu for fullscreen mode
                // FIXME: on gtk port, this gives Gtk-WARNING **:
                //   gtk_menu_attach_to_widget(): menu already attached to GtkMenuItem
                // but it works anyway
                // Note: menu default accelerators (e.g. alt-f for file menu) don't
                // work with context menu (and can never work, since there is no
                // way to pop up a submenu)
                // It would probably be better, in the end, to use a collapsed menu
                // bar (either Amiga-style press RMB to make appear, or Windows
                // collapsed toolbar-style move mouse to within a pixel of top to
                // make appear).  Not supported in wx without a lot of work, though.
                // Maybe this feature should just be dropped; the user would simply
                // have to exit fullscreen mode to use the menu.
                ctx_menu = new wxMenu();

                for (int i = 0; i < menubar->GetMenuCount(); i++)
                        ctx_menu->AppendSubMenu(menubar->GetMenu(i), menubar->GetMenuLabel(i));

#endif

        // save all menu items in the command table
        for (cmditem& cmd_item : cmdtab) {
            wxMenuItem* mi = cmd_item.mi = XRCITEM_I(cmd_item.cmd_id);
// remove unsupported commands first
#ifdef NO_FFMPEG

            if (cmd_item.mask_flags & (CMDEN_SREC | CMDEN_NSREC | CMDEN_VREC | CMDEN_NVREC)) {
                if (mi)
                    mi->GetMenu()->Remove(mi);
                cmd_item.mi = NULL;
                continue;
            }

#endif
#ifndef GBA_LOGGING

            if (cmd_item.cmd_id == XRCID("Logging")) {
                if (mi)
                    mi->GetMenu()->Remove(mi);
                cmd_item.mi = NULL;
                continue;
            }

#endif
#if defined(__WXMAC__) || defined(__WXGTK__)

            if (cmd_item.cmd_id == XRCID("AllowKeyboardBackgroundInput")
#if defined(__WXGTK__) && !defined(NO_WAYLAND)
                && IsWayland()
#endif
               ) {
                if (mi)
                    mi->GetMenu()->Remove(mi);
                cmd_item.mi = NULL;
                continue;
            }

#endif
#ifdef NO_LINK

            if (cmd_item.cmd_id == XRCID("LanLink") || cmd_item.cmd_id == XRCID("LinkType0Nothing") || cmd_item.cmd_id == XRCID("LinkType1Cable") || cmd_item.cmd_id == XRCID("LinkType2Wireless") || cmd_item.cmd_id == XRCID("LinkType3GameCube") || cmd_item.cmd_id == XRCID("LinkType4Gameboy") || cmd_item.cmd_id == XRCID("LinkAuto") || cmd_item.cmd_id == XRCID("LinkProto")) {
                if (mi)
                    mi->GetMenu()->Remove(mi);
                cmd_item.mi = NULL;
                continue;
            }

#endif
#if !defined(VBAM_ENABLE_DEBUGGER)

            if (cmd_item.cmd_id == XRCID("DebugGDBBreak") || cmd_item.cmd_id == XRCID("DebugGDBDisconnect") || cmd_item.cmd_id == XRCID("DebugGDBBreakOnLoad") || cmd_item.cmd_id == XRCID("DebugGDBPort"))
            {
                if (mi)
                {
                    mi->GetMenu()->Enable(mi->GetId(), false);
                    //mi->GetMenu()->Remove(mi);
                }
                cmd_item.mi = NULL;
                continue;
            }
#endif  // !defined(VBAM_ENABLE_DEBUGGER)
#if defined(NO_ONLINEUPDATES)
            if (cmd_item.cmd_id == XRCID("UpdateEmu"))
            {
                if (mi)
                    mi->GetMenu()->Remove(mi);
                cmd_item.mi = NULL;
                continue;
            }
#endif

            if (mi) {
                // wxgtk provides no way to retrieve stock label/accel
                // and does not override wxGetStockLabel()
                // as of 2.8.12/2.9.1
                // so override with wx's stock label  <sigh>
                // at least you still get gtk's stock icon
                if (mi->GetItemLabel().empty())
                    mi->SetItemLabel(wxGetStockLabel(mi->GetId(),
                        wxSTOCK_WITH_MNEMONIC | wxSTOCK_WITH_ACCELERATOR));

                // store checkable items
                if (mi->IsCheckable()) {
                    checkable_mi_t cmi = { cmd_item.cmd_id, mi, 0, 0 };
                    checkable_mi.push_back(cmi);

                    for (const config::Option& option : config::Option::All()) {
                        if (cmd_item.cmd == option.command()) {
                            if (option.is_int()) {
                                MenuOptionIntMask(
                                    option.command(), option.GetInt(), (1 << 0));
                            } else if (option.is_bool()) {
                                MenuOptionBool(
                                    option.command(), option.GetBool());
                            }
                        }
                    }
                }
            }
        }

#if !defined(VBAM_ENABLE_DEBUGGER)
        // remove this item from the menu completely
        wxMenuItem* gdbmi = XRCITEM("GDBMenu");
        gdbmi->GetMenu()->Remove(gdbmi);
        gdbmi = NULL;
#endif  // !defined(VBAM_ENABLE_DEBUGGER)
#ifdef NO_LINK
        // remove this item from the menu completely
        wxMenuItem* linkmi = XRCITEM("LinkMenu");
        linkmi->GetMenu()->Remove(linkmi);
        linkmi = NULL;
#endif

#ifdef __WXMAC__
        // Remove hide menubar in the UI Config submenu on macOS, because it is meaningless there.
        wxMenuItem* hide_menu_bar = XRCITEM("HideMenuBar");
        hide_menu_bar->GetMenu()->Remove(hide_menu_bar);
        hide_menu_bar = NULL;
#endif

        // if a recent menu is present, save its location
        wxMenuItem *recentmi = XRCITEM("RecentMenu");
            
        if (recentmi && recentmi->IsSubMenu()) {
            recent = recentmi->GetSubMenu();
            gopts.recent->UseMenu(recent);
            gopts.recent->AddFilesToMenu();
        } else
            recent = NULL;

        // if save/load state menu items present, save their locations
        for (int i = 0; i < 10; i++) {
            wxString n;
            n.Printf(wxT("LoadGame%02d"), i + 1);
            loadst_mi[i] = XRCITEM_D(n);
            n.Printf(wxT("SaveGame%02d"), i + 1);
            savest_mi[i] = XRCITEM_D(n);
        }
    } else {
        recent = NULL;

        for (int i = 0; i < 10; i++)
            loadst_mi[i] = savest_mi[i] = NULL;
    }

#ifdef __WXGTK__
    // Force mnemonic underlines to always be visible in menus
    // GTK3 hides them by default until Alt is pressed, but we want them always visible
    GtkSettings* settings = gtk_settings_get_default();
    if (settings) {
        // Disable auto-mnemonics so underlines are always visible (GTK < 3.10)
        g_object_set(settings, "gtk-auto-mnemonics", FALSE, NULL);
        // Ensure mnemonics are enabled
        g_object_set(settings, "gtk-enable-mnemonics", TRUE, NULL);
    }

    GtkWidget* toplevel = GetHandle();
    if (toplevel && GTK_IS_WINDOW(toplevel)) {
        gtk_window_set_mnemonics_visible(GTK_WINDOW(toplevel), TRUE);
    }
#endif

    // just setting to UNLOAD_CMDEN_KEEP is invalid
    // so just set individual flags here
    cmd_enable = CMDEN_NGDB_ANY | CMDEN_NREC_ANY | CMDEN_LINK_OFF | CMDEN_LINK_ALONE;
    update_state_ts(true);

    // set pointers for checkable menu items
    // and set initial checked status
    if (checkable_mi.size()) {
        MenuOptionBool("RecentFreeze", OPTION(kGenFreezeRecent));
        MenuOptionBool("OnScreenController", OPTION(kUIShowOnScreenController));
        MenuOptionBool("Pause", paused);
        MenuOptionIntMask("SoundChannel1", gopts.sound_en, (1 << 0));
        MenuOptionIntMask("SoundChannel2", gopts.sound_en, (1 << 1));
        MenuOptionIntMask("SoundChannel3", gopts.sound_en, (1 << 2));
        MenuOptionIntMask("SoundChannel4", gopts.sound_en, (1 << 3));
        MenuOptionIntMask("DirectSoundA", gopts.sound_en, (1 << 8));
        MenuOptionIntMask("DirectSoundB", gopts.sound_en, (1 << 9));
        MenuOptionIntMask("VideoLayersBG0", coreOptions.layerSettings, (1 << 8));
        MenuOptionIntMask("VideoLayersBG1", coreOptions.layerSettings, (1 << 9));
        MenuOptionIntMask("VideoLayersBG2", coreOptions.layerSettings, (1 << 10));
        MenuOptionIntMask("VideoLayersBG3", coreOptions.layerSettings, (1 << 11));
        MenuOptionIntMask("VideoLayersOBJ", coreOptions.layerSettings, (1 << 12));
        MenuOptionIntMask("VideoLayersWIN0", coreOptions.layerSettings, (1 << 13));
        MenuOptionIntMask("VideoLayersWIN1", coreOptions.layerSettings, (1 << 14));
        MenuOptionIntMask("VideoLayersOBJWIN", coreOptions.layerSettings, (1 << 15));
        MenuOptionBool("CheatsAutoSaveLoad", OPTION(kPrefAutoSaveLoadCheatList));
        MenuOptionIntMask("CheatsEnable", coreOptions.cheatsEnabled, 1);
        SetMenuOption("ColorizerHack", OPTION(kGBColorizerHack));
        MenuOptionIntMask("KeepSaves", coreOptions.skipSaveGameBattery, 1);
        MenuOptionIntMask("KeepCheats", coreOptions.skipSaveGameCheats, 1);
        MenuOptionBool("LoadGameAutoLoad", OPTION(kGenAutoLoadLastState));
        MenuOptionIntMask("JoypadAutofireA", autofire, KEYM_A);
        MenuOptionIntMask("JoypadAutofireB", autofire, KEYM_B);
        MenuOptionIntMask("JoypadAutofireL", autofire, KEYM_L);
        MenuOptionIntMask("JoypadAutofireR", autofire, KEYM_R);
        MenuOptionIntMask("JoypadAutoholdUp", autohold, KEYM_UP);
        MenuOptionIntMask("JoypadAutoholdDown", autohold, KEYM_DOWN);
        MenuOptionIntMask("JoypadAutoholdLeft", autohold, KEYM_LEFT);
        MenuOptionIntMask("JoypadAutoholdRight", autohold, KEYM_RIGHT);
        MenuOptionIntMask("JoypadAutoholdA", autohold, KEYM_A);
        MenuOptionIntMask("JoypadAutoholdB", autohold, KEYM_B);
        MenuOptionIntMask("JoypadAutoholdL", autohold, KEYM_L);
        MenuOptionIntMask("JoypadAutoholdR", autohold, KEYM_R);
        MenuOptionIntMask("JoypadAutoholdSelect", autohold, KEYM_SELECT);
        MenuOptionIntMask("JoypadAutoholdStart", autohold, KEYM_START);
        MenuOptionBool("EmulatorSpeedupToggle", turbo);
        MenuOptionIntRadioValue("LinkType0Nothing", gopts.gba_link_type, 0);
        MenuOptionIntRadioValue("LinkType1Cable", gopts.gba_link_type, 1);
        MenuOptionIntRadioValue("LinkType2Wireless", gopts.gba_link_type, 2);
        MenuOptionIntRadioValue("LinkType3GameCube", gopts.gba_link_type, 3);
        MenuOptionIntRadioValue("LinkType4Gameboy", gopts.gba_link_type, 4);
        // Keep in sync with the Language<N> handlers in cmdevents.cpp and the
        // Language<N> menu items in xrc/MainMenu.xrc; see the comment there.
        MenuOptionIntRadioValue("Language0", OPTION(kLocale), wxLANGUAGE_DEFAULT);
        MenuOptionIntRadioValue("Language1", OPTION(kLocale), wxLANGUAGE_SPANISH_LATIN_AMERICA);
        MenuOptionIntRadioValue("Language2", OPTION(kLocale), wxLANGUAGE_SPANISH);
        MenuOptionIntRadioValue("Language3", OPTION(kLocale), wxLANGUAGE_FRENCH_FRANCE);
        MenuOptionIntRadioValue("Language4", OPTION(kLocale), wxLANGUAGE_HEBREW_ISRAEL);
        MenuOptionIntRadioValue("Language5", OPTION(kLocale), wxLANGUAGE_HUNGARIAN_HUNGARY);
        MenuOptionIntRadioValue("Language6", OPTION(kLocale), wxLANGUAGE_INDONESIAN);
        MenuOptionIntRadioValue("Language7", OPTION(kLocale), wxLANGUAGE_ITALIAN_ITALY);
        MenuOptionIntRadioValue("Language8", OPTION(kLocale), wxLANGUAGE_KOREAN_KOREA);
        MenuOptionIntRadioValue("Language9", OPTION(kLocale), wxLANGUAGE_POLISH_POLAND);
        MenuOptionIntRadioValue("Language10", OPTION(kLocale), wxLANGUAGE_PORTUGUESE_BRAZILIAN);
        MenuOptionIntRadioValue("Language11", OPTION(kLocale), wxLANGUAGE_SWEDISH);
        MenuOptionIntRadioValue("Language12", OPTION(kLocale), wxLANGUAGE_TURKISH);
        MenuOptionIntRadioValue("Language13", OPTION(kLocale), wxLANGUAGE_UKRAINIAN);
        MenuOptionIntRadioValue("Language14", OPTION(kLocale), wxLANGUAGE_CHINESE_CHINA);
        MenuOptionBool("ExternalTranslations", OPTION(kExternalTranslations));
    }


    for (size_t i = 0; i < checkable_mi.size(); i++) {
        if (!checkable_mi[i].initialized) {
            wxLogError(_("Invalid menu item %s; removing"),
                checkable_mi[i].mi->GetItemLabelText().c_str());
            checkable_mi[i].mi->GetMenu()->Remove(checkable_mi[i].mi);
            checkable_mi[i].mi = NULL;
        }
    }

    ResetMenuAccelerators();

    wxMenuItem* suspend_scr_saver_mi = XRCITEM("SuspendScreenSaver");
    if (suspend_scr_saver_mi)
    {
        // TODO: change preprocessor directive to fit other platforms
#if !defined(HAVE_XSS) && !(defined(__WXQT__) && defined(__ANDROID__))
        suspend_scr_saver_mi->GetMenu()->Remove(suspend_scr_saver_mi);
#elif !defined(HAVE_XSS)
        // Android: kept, and implemented as a wake lock rather than XScreenSaver.
#else
#ifndef NO_WAYLAND
        if (wxGetApp().UsingWayland())
            suspend_scr_saver_mi->GetMenu()->Remove(suspend_scr_saver_mi);
#endif
#endif // !HAVE_XSS
    }

// activate OnDropFile event handler
#if wxUSE_DRAG_AND_DROP && (!defined(__WXGTK__) || wxCHECK_VERSION(2, 8, 10))
    // may not actually do anything, but verfied to work w/ Linux/Nautilus
    DragAcceptFiles(true);
#endif

    // delayed fullscreen
    if (wxGetApp().pending_fullscreen) {
        panel->ShowFullScreen(true);
    }

#ifndef NO_LINK
    LinkMode link_mode = GetConfiguredLinkMode();

    if (link_mode == LINK_GAMECUBE_DOLPHIN) {
        bool isv = !gopts.link_host.empty();

        if (isv) {
            isv = SetLinkServerHost(gopts.link_host.utf8_str());
        }

        if (!isv) {
            wxLogError(_("JoyBus host invalid; disabling"));
            link_mode = LINK_DISCONNECTED;
        }
    }

    ConnectionState linkState = InitLink(link_mode, &CurrentGB(), &CurrentGBA());

    if (linkState != LINK_OK) {
        CloseLink();
    }

    if (GetLinkMode() != LINK_DISCONNECTED) {
        cmd_enable |= CMDEN_LINK_ANY;
    }

    EnableNetworkMenu();
#endif
    enable_menus();
    panel->SetFrameTitle();
    // All OK; activate idle loop
    panel->SetExtraStyle(panel->GetExtraStyle() | wxWS_EX_PROCESS_IDLE);
    SetExtraStyle(GetExtraStyle() | wxWS_EX_PROCESS_IDLE);

    // Re-adjust size now to nudge some sense into Widgets.
    panel->AdjustSize(false);

    // Frame initialization is complete.
    init_complete_ = true;

    return true;
}

// Load and initialize a dialog by name (lazy loading)
wxDialog* MainFrame::LoadDialog(const wxString& name)
{
    // Check if already initialized
    if (dialogs_initialized_.count(name)) {
        return wxStaticCast(FindWindowByName(name), wxDialog);
    }

    wxMenuBar* menubar = GetMenuBar();

    // Helper macros for dialog setup
    wxDialog* d = NULL;
    wxControl* lab = nullptr;
    wxRadioButton* rb = nullptr;
    wxTextCtrl* tc = nullptr;
    wxSpinCtrl* sc = nullptr;
    wxChoice* ch = nullptr;
    VBAM_MAYBE_UNUSED wxFilePickerCtrl* fp = nullptr;
    VBAM_MAYBE_UNUSED wxBoolEnValidator* benval = nullptr;
    VBAM_MAYBE_UNUSED wxBoolEnHandler* ben = nullptr;
    VBAM_MAYBE_UNUSED wxBoolRevEnValidator* brenval = nullptr;

#define getlab(n) lab = SafeXRCCTRL<wxControl>(d, n)
#define getrbo(name, option_id, value)                             \
    do {                                                           \
        rb = SafeXRCCTRL<wxRadioButton>(d, name);                  \
        rb->SetValidator(                                          \
            ::widgets::OptionSelectedValidator(option_id, value)); \
    } while (0)
#define getrbi(n, o, v)                              \
    do {                                             \
        rb = SafeXRCCTRL<wxRadioButton>(d, n);       \
        rb->SetValidator(wxBoolIntValidator(&o, v)); \
    } while (0)
#define getbe(n, o, cv, t, wt)                                        \
    do {                                                              \
        cv = SafeXRCCTRL<t>(d, n);                                    \
        cv->SetValidator(wxBoolEnValidator(&o));                      \
        benval = wxStaticCast(cv->GetValidator(), wxBoolEnValidator); \
        static wxBoolEnHandler _ben;                                  \
        _ben.controls.clear();                                        \
        _ben.reverse.clear();                                         \
        ben = &_ben;                                                  \
        wx##wt##BoolEnHandlerConnect(cv, wxID_ANY, _ben);             \
    } while (0)
#define getbre(n, o, cv, t, wt)                                           \
    do {                                                                  \
        cv = SafeXRCCTRL<t>(d, n);                                        \
        cv->SetValidator(wxBoolRevEnValidator(&o));                       \
        brenval = wxStaticCast(cv->GetValidator(), wxBoolRevEnValidator); \
        wx##wt##BoolEnHandlerConnect(rb, wxID_ANY, *ben);                 \
    } while (0)
#define addbe(n)                       \
    do {                               \
        ben->controls.push_back(n);    \
        benval->controls.push_back(n); \
    } while (0)
#define addrbe(n)                       \
    do {                                \
        addbe(n);                       \
        brenval->controls.push_back(n); \
    } while (0)
#define addber(n, r)                   \
    do {                               \
        ben->controls.push_back(n);    \
        ben->reverse.push_back(r);     \
        benval->controls.push_back(n); \
        benval->reverse.push_back(r);  \
    } while (0)
#define addrber(n, r)                   \
    do {                                \
        addber(n, r);                   \
        brenval->controls.push_back(n); \
        brenval->reverse.push_back(r);  \
    } while (0)
#define getrbbe(n, o) getbe(n, o, rb, wxRadioButton, RBE)
#define getrbbd(n, o) getbre(n, o, rb, wxRadioButton, RBD)
#define gettc(n, o)                                           \
    do {                                                      \
        tc = SafeXRCCTRL<wxTextCtrl>(d, n);                   \
        tc->SetValidator(wxTextValidator(wxFILTER_NONE, &o)); \
    } while (0)
#define getutc(n, o)                                          \
    do {                                                      \
        tc = SafeXRCCTRL<wxTextCtrl>(d, n);                   \
        tc->SetValidator(wxUIntValidator(&o));                \
    } while (0)
#define getsc(n, o)                               \
    do {                                          \
        sc = SafeXRCCTRL<wxSpinCtrl>(d, n);       \
        sc->SetValidator(MakeIntValidator(&o));   \
    } while (0)
#define getsc_uint(n, o)                          \
    do {                                          \
        sc = SafeXRCCTRL<wxSpinCtrl>(d, n);       \
        sc->SetValidator(wxUIntValidator(&o));    \
    } while (0)
#define getfp(n, o, l)                                     \
    do {                                                   \
        fp = SafeXRCCTRL<wxFilePickerCtrl>(d, n);          \
        fp->SetValidator(wxFileDirPickerValidator(&o, l)); \
    } while (0)
#define getgbaw(n)                             \
    do {                                       \
        wxWindow* w = d->FindWindow(XRCID(n)); \
        CheckThrowXRCError(w, n);              \
        w->SetValidator(GBACtrlEnabler());     \
    } while (0)

    try {
        if (name == "GBPrinter") {
            d = LoadXRCDialog("GBPrinter");
            wxPanel* prev;
            prev = SafeXRCCTRL<wxPanel>(d, "Preview");

            if (!wxDynamicCast(prev->GetParent(), wxScrolledWindow))
                throw std::runtime_error("Unable to load a dialog control from the builtin xrc file: Preview");

            SafeXRCCTRL<wxChoice>(d, "Magnification");
            d->Fit();
        }
        else if (name == "GBAROMInfo") {
            d = LoadXRCDialog("GBAROMInfo");
            getlab("Title");
            getlab("GameCode");
            getlab("MakerCode");
            getlab("MakerName");
            getlab("UnitCode");
            getlab("DeviceType");
            getlab("Version");
            getlab("CRC");
            d->Fit();
        }
        else if (name == "GBROMInfo") {
            dialogs::GbRomInfo::NewInstance(this);
            d = wxStaticCast(FindWindowByName(name), wxDialog);
        }
        else if (name == "CodeSelect") {
            d = LoadXRCDialog("CodeSelect");
            SafeXRCCTRL<wxControlWithItems>(d, "CodeList");
            d->Fit();
        }
        else if (name == "ExportSPS") {
            d = LoadXRCDialog("ExportSPS");
            SafeXRCCTRL<wxTextCtrl>(d, "Title");
            SafeXRCCTRL<wxTextCtrl>(d, "Description");
            SafeXRCCTRL<wxTextCtrl>(d, "Notes");
            d->Fit();
        }
#ifndef NO_LINK
        else if (name == "NetLink") {
            d = LoadXRCDialog("NetLink");
            {
                net_link_handler.dlg = d;
                net_link_handler.n_players = gopts.link_num_players;
                getrbbe("Server", net_link_handler.server);
                getrbbd("Client", net_link_handler.server);
                getlab("PlayersLab");
                addrber(lab, false);
                getrbi("Link2P", net_link_handler.n_players, 2);
                addrber(rb, false);
                getrbi("Link3P", net_link_handler.n_players, 3);
                addrber(rb, false);
                getrbi("Link4P", net_link_handler.n_players, 4);
                addrber(rb, false);
                getlab("ServerIPLab");
                gettc("ServerIP", gopts.link_host);
                getutc("ServerPort", gopts.link_port);
                wxWindow* okb = d->FindWindow(wxID_OK);

                net_link_handler.okb = okb ? wxStaticCast(okb, wxButton) : nullptr;
                d->Connect(XRCID("Server"), wxEVT_COMMAND_RADIOBUTTON_SELECTED,
                    wxCommandEventHandler(NetLink_t::BindServerIP),
                    NULL, &net_link_handler);
                d->Connect(XRCID("Client"), wxEVT_COMMAND_RADIOBUTTON_SELECTED,
                    wxCommandEventHandler(NetLink_t::BindLinkHost),
                    NULL, &net_link_handler);
                d->Connect(wxID_OK, wxEVT_COMMAND_BUTTON_CLICKED,
                    wxCommandEventHandler(NetLink_t::NetConnect),
                    NULL, &net_link_handler);
                d->Connect(wxEVT_INIT_DIALOG,
                    wxInitDialogEventHandler(NetLink_t::OnInitDialog),
                    NULL, &net_link_handler);
                for (const char* radio : {"Server", "Client", "LinkModeRollback",
                         "LinkModeButtons", "Link2P", "Link3P", "Link4P"})
                    d->Bind(wxEVT_RADIOBUTTON, &NetLink_t::OnModeRadio, &net_link_handler,
                        XRCID(radio));
                net_link_handler.InitPublicIp();
                d->Fit();
            }
            dialogs_initialized_.insert("NetLink");
        }
#endif
        else if (name == "CheatList") {
            d = LoadXRCDialog("CheatList");
            cheat_list_handler.dlg = d;
            d->SetEscapeId(wxID_OK);
            wxCheckedListCtrl* cl;
            cl = SafeXRCCTRL<wxCheckedListCtrl>(d, "Cheats");

            if (!cl->Init())
                throw std::runtime_error("Unable to initialize the Cheats dialog control from the builtin xrc file!");

            cheat_list_handler.list = cl;
            cl->SetValidator(CheatListFill());
            cl->InsertColumn(0, _("Code"));
            wxFont of = cl->GetFont();
            wxFont f(of.GetPointSize(), wxFONTFAMILY_MODERN, of.GetStyle(),
                of.GetWeight());
            cheat_list_handler.item0.SetFont(f);
            cheat_list_handler.item0.SetColumn(0);
            cl->InsertColumn(1, _("Description"));
            cheat_list_handler.col1minw = cl->GetColumnWidth(1);
            cheat_list_handler.item1.SetFont(cl->GetFont());
            cheat_list_handler.item1.SetColumn(1);

            int w, h;
            cl->GetImageList(wxIMAGE_LIST_SMALL)->GetSize(0, w, h);
            w += 5;
            w += 8;
            {
                int charwidth, charheight;
                wxClientDC dc(cl);
                dc.SetFont(f);
                dc.GetTextExtent(wxT('M'), &charwidth, &charheight);
                w += (8 + 1 + 8) * charwidth;
            }
            cl->SetColumnWidth(0, w);

            d->Connect(wxEVT_COMMAND_TOOL_CLICKED,
                wxCommandEventHandler(CheatList_t::Tool),
                NULL, &cheat_list_handler);
            d->Connect(wxEVT_COMMAND_LIST_ITEM_CHECKED,
                wxListEventHandler(CheatList_t::Check),
                NULL, &cheat_list_handler);
            d->Connect(wxEVT_COMMAND_LIST_ITEM_UNCHECKED,
                wxListEventHandler(CheatList_t::UnCheck),
                NULL, &cheat_list_handler);
            d->Connect(wxEVT_COMMAND_LIST_ITEM_ACTIVATED,
                wxListEventHandler(CheatList_t::Edit),
                NULL, &cheat_list_handler);
            d->Fit();

            // CheatEdit is used by CheatList, so load it now
            LoadDialog("CheatEdit");
        }
        else if (name == "CheatEdit") {
            d = LoadXRCDialog("CheatEdit");
            ch = GetValidatedChild<wxChoice, wxGenericValidator>(d, "Type", wxGenericValidator(&cheat_list_handler.ce_type));
            cheat_list_handler.ce_type_ch = ch;
            gettc("Desc", cheat_list_handler.ce_desc);
            tc->SetMaxLength(sizeof(CurrentGBA().cheatsList[0].desc) - 1);
            gettc("Codes", cheat_list_handler.ce_codes);
            cheat_list_handler.ce_codes_tc = tc;
            d->Fit();
        }
        else if (name == "CheatCreate") {
            d = LoadXRCDialog("CheatCreate");
            cheat_find_handler.dlg = d;
            d->SetEscapeId(wxID_OK);
            CheatListCtrl* list;
            list = SafeXRCCTRL<CheatListCtrl>(d, "CheatList");
            cheat_find_handler.list = list;
            list->SetValidator(CheatFindFill());
            list->InsertColumn(0, _("Address"));
            list->InsertColumn(1, _("Old Value"));
            list->InsertColumn(2, _("New Value"));
            getrbi("EQ", cheat_find_handler.op, SEARCH_EQ);
            getrbi("NE", cheat_find_handler.op, SEARCH_NE);
            getrbi("LT", cheat_find_handler.op, SEARCH_LT);
            getrbi("LE", cheat_find_handler.op, SEARCH_LE);
            getrbi("GT", cheat_find_handler.op, SEARCH_GT);
            getrbi("GE", cheat_find_handler.op, SEARCH_GE);
#define cf_make_update()                                \
    rb->Connect(wxEVT_COMMAND_RADIOBUTTON_SELECTED,     \
        wxCommandEventHandler(CheatFind_t::UpdateView), \
        NULL, &cheat_find_handler)
            getrbi("Size8", cheat_find_handler.size, BITS_8);
            cf_make_update();
            getrbi("Size16", cheat_find_handler.size, BITS_16);
            cf_make_update();
            getrbi("Size32", cheat_find_handler.size, BITS_32);
            cf_make_update();
            getrbi("Signed", cheat_find_handler.fmt, CFVFMT_SD);
            cf_make_update();
            getrbi("Unsigned", cheat_find_handler.fmt, CFVFMT_UD);
            cf_make_update();
            getrbi("Hexadecimal", cheat_find_handler.fmt, CFVFMT_UH);
            cf_make_update();
#define cf_make_valen()                                \
    rb->Connect(wxEVT_COMMAND_RADIOBUTTON_SELECTED,    \
        wxCommandEventHandler(CheatFind_t::EnableVal), \
        NULL, &cheat_find_handler)
            getrbi("OldValue", cheat_find_handler.valsrc, 1);
            cf_make_valen();
            cheat_find_handler.old_rb = rb;
            rb->Disable();
            getrbi("SpecificValue", cheat_find_handler.valsrc, 0);
            cf_make_valen();
            cheat_find_handler.val_rb = rb;
            gettc("Value", cheat_find_handler.val_s);
            cheat_find_handler.val_tc = tc;
            wxStaticCast(tc->GetValidator(), wxTextValidator)->SetStyle(wxFILTER_INCLUDE_CHAR_LIST);
#define cf_button(n, f)                                \
    d->Connect(XRCID(n), wxEVT_COMMAND_BUTTON_CLICKED, \
        wxCommandEventHandler(CheatFind_t::f),         \
        NULL, &cheat_find_handler);
#define cf_enbutton(n, v)                                   \
    do {                                                    \
        cheat_find_handler.v = SafeXRCCTRL<wxButton>(d, n); \
        cheat_find_handler.v->Disable();                    \
    } while (0)
            cf_button("Search", Search);
            cf_button("Update", UpdateVals);
            cf_enbutton("Update", update_b);
            cf_button("Clear", ResetSearch);
            cf_enbutton("Clear", clear_b);
            cf_button("AddCheat", AddCheatB);
            cf_enbutton("AddCheat", add_b);
            d->Connect(wxEVT_COMMAND_LIST_ITEM_ACTIVATED,
                wxListEventHandler(CheatFind_t::AddCheatL),
                NULL, &cheat_find_handler);
            d->Connect(wxEVT_COMMAND_LIST_ITEM_SELECTED,
                wxListEventHandler(CheatFind_t::Select),
                NULL, &cheat_find_handler);
            d->Fit();

            // CheatAdd is used by CheatCreate, so load it now
            LoadDialog("CheatAdd");
        }
        else if (name == "CheatAdd") {
            d = LoadXRCDialog("CheatAdd");
            gettc("Desc", cheat_find_handler.ca_desc);
            tc->SetMaxLength(sizeof(CurrentGBA().cheatsList[0].desc) - 1);
            gettc("Value", cheat_find_handler.ca_val);
            cheat_find_handler.ca_val_tc = tc;
            getlab("Format");
            cheat_find_handler.ca_fmt = lab;
            getlab("Address");
            cheat_find_handler.ca_addr = lab;
            d->Fit();
        }
        else if (name == "GeneralConfig") {
            d = LoadXRCDialog("GeneralConfig");
            getrbo("PNG", config::OptionID::kPrefCaptureFormat, 0);
            getrbo("BMP", config::OptionID::kPrefCaptureFormat, 1);
            getsc("RewindInterval", gopts.rewind_interval);
            getsc_uint("Throttle", coreOptions.throttle);
            throttle_ctrl.thr = sc;
            throttle_ctrl.thrsel = SafeXRCCTRL<wxChoice>(d, "ThrottleSel");
            throttle_ctrl.thr->Connect(wxEVT_COMMAND_SPINCTRL_UPDATED,
                wxSpinEventHandler(ThrottleCtrl_t::SetThrottleSel),
                NULL, &throttle_ctrl);
            throttle_ctrl.thrsel->Connect(wxEVT_COMMAND_CHOICE_SELECTED,
                wxCommandEventHandler(ThrottleCtrl_t::SetThrottle),
                NULL, &throttle_ctrl);
            d->Connect(wxEVT_SHOW, wxShowEventHandler(ThrottleCtrl_t::Init),
                NULL, &throttle_ctrl);
            d->Fit();
        }
        else if (name == "GameBoyConfig") {
            dialogs::GameBoyConfig::NewInstance(this);
            d = wxStaticCast(FindWindowByName(name), wxDialog);
        }
        else if (name == "GameBoyAdvanceConfig") {
            d = LoadXRCDialog("GameBoyAdvanceConfig");
            auto* base = wxStaticCast(d, dialogs::BaseDialog);
            base->SetupLazyTabs("GameBoyAdvanceConfigNotebook", {
                {"GameBoyAdvanceConfigSaveTypePanel", _("Save type"),
                 [d](wxPanel*) {
                     wxChoice* save_type =
                         GetValidatedChild<wxChoice>(
                             d, "SaveType",
                             MakeIntValidator(&coreOptions.cpuSaveType));
                     BatConfigHandler.type = save_type;
                     wxChoice* flash_size = GetValidatedChild<
                         wxChoice, widgets::OptionChoiceValidator>(
                         d, "FlashSize",
                         widgets::OptionChoiceValidator(
                             config::OptionID::kPrefFlashSize));
                     BatConfigHandler.size = flash_size;
                     d->Connect(XRCID("SaveType"),
                                wxEVT_COMMAND_CHOICE_SELECTED,
                                wxCommandEventHandler(BatConfig_t::ChangeType),
                                NULL, &BatConfigHandler);
                     wxWindow* detect = d->FindWindow(XRCID("Detect"));
                     CheckThrowXRCError(detect, "Detect");
                     detect->SetValidator(GBACtrlEnabler());
                     d->Connect(XRCID("Detect"),
                                wxEVT_COMMAND_BUTTON_CLICKED,
                                wxCommandEventHandler(BatConfig_t::Detect),
                                NULL, &BatConfigHandler);
                 }},
                {"GameBoyAdvanceConfigBootRomPanel", _("Boot ROM"),
                 [d](wxPanel*) {
                     wxStaticText* label =
                         SafeXRCCTRL<wxStaticText>(d, "BiosFile");
                     if (!gopts.gba_bios.empty())
                         label->SetLabel(gopts.gba_bios);
                     wxFilePickerCtrl* fp =
                         SafeXRCCTRL<wxFilePickerCtrl>(d, "BootRom");
                     fp->SetValidator(
                         wxFileDirPickerValidator(&gopts.gba_bios, label, true));
                     wxControl* boot_rom_lab =
                         SafeXRCCTRL<wxControl>(d, "BootRomLab");
                     (void)boot_rom_lab;
                 }},
                {"GameBoyAdvanceConfigGameOverridesPanel", _("Game Overrides"),
                 [d](wxPanel*) {
                     wxWindow* gs = d->FindWindow(XRCID("GameSettings"));
                     CheckThrowXRCError(gs, "GameSettings");
                     gs->SetValidator(GBACtrlEnabler());
                     SafeXRCCTRL<wxTextCtrl>(d, "Comment");
                     SafeXRCCTRL<wxChoice>(d, "OvRTC");
                     SafeXRCCTRL<wxChoice>(d, "OvSaveType");
                     SafeXRCCTRL<wxChoice>(d, "OvFlashSize");
                     SafeXRCCTRL<wxChoice>(d, "OvMirroring");
                 }},
            });
        }
        else if (name == "DisplayConfig") {
            dialogs::DisplayConfig::NewInstance(this);
            d = wxStaticCast(FindWindowByName(name), wxDialog);
        }
        else if (name == "SoundConfig") {
            dialogs::SoundConfig::NewInstance(this);
            d = wxStaticCast(FindWindowByName(name), wxDialog);
        }
        else if (name == "DirectoriesConfig") {
            dialogs::DirectoriesConfig::NewInstance(this);
            d = wxStaticCast(FindWindowByName(name), wxDialog);
        }
        else if (name == "JoypadConfig") {
            dialogs::JoypadConfig::NewInstance(this, std::bind(&wxvbamApp::bindings, &wxGetApp()));
            d = wxStaticCast(FindWindowByName(name), wxDialog);
        }
        else if (name == "SpeedupConfig") {
            dialogs::SpeedupConfig::NewInstance(this);
            d = wxStaticCast(FindWindowByName(name), wxDialog);
        }
        else if (name == "AccelConfig") {
            dialogs::AccelConfig::NewInstance(this, menubar, recent,
                                              std::bind(&wxvbamApp::bindings, &wxGetApp()));
            d = wxStaticCast(FindWindowByName(name), wxDialog);
        }
        else {
            // Unknown dialog - just try to load it from XRC
            d = LoadXRCDialog(name.utf8_str());
        }
    } catch (std::exception& e) {
        wxLogError(wxString::FromUTF8(e.what()));
#if defined(__ANDROID__)
        __android_log_print(ANDROID_LOG_ERROR, "VBAM", "LoadDialog('%s') threw: %s",
                            (const char*)name.utf8_str(), e.what());
#endif
        return nullptr;
    }

    dialogs_initialized_.insert(name);
    return d;
}

LogDialog* MainFrame::GetLogDialog()
{
    if (!logdlg) {
        logdlg = std::make_unique<LogDialog>();
    }
    return logdlg.get();
}
