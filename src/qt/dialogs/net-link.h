#ifndef VBAM_QT_DIALOGS_NET_LINK_H_
#define VBAM_QT_DIALOGS_NET_LINK_H_

#ifndef NO_LINK

#include "qt/dialogs/base-dialog.h"

#include <string>
#include <vector>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QNetworkAccessManager;
class QNetworkReply;
class QPushButton;
class QRadioButton;
class QWidget;
struct LinkButtonsHostConfig;

namespace dialogs {

// "Start Network Link": server / client, player count, host or bind address
// and port. Accepting the dialog closes any running link session and starts a
// new one for MainWindow::GetConfiguredLinkMode(), waiting for the peers with
// a cancellable progress dialog. The dialog only closes with Accepted when a
// session is up afterwards.
class NetLink : public BaseDialog {
    Q_OBJECT

public:
    static NetLink* NewInstance(QWidget* parent);
    ~NetLink() override = default;

    // After it was accepted: whether to start without a game.
    bool WithoutGame() const;

protected:
    void OnDialogShown() override;
    bool OnAccept() override;

private:
    explicit NetLink(QWidget* parent);

    // The link to a GameCube, in Dolphin: that is always the server, and has
    // nothing to choose but its address.
    static bool ForGameCube();
    // The GBA's link cable, where a player who joins can be without a game.
    static bool ForGBACable();
    void ShowChoices();

    void OnModeChanged();
    // Button press mode (core/gba/linkButtons.h): the server's choice;
    // the client follows the server's banner.
    bool ButtonsModeSelected() const;
    void UpdateButtonsControls();
    // What the other players run, from the dialog; false, after saying why,
    // when they cannot.
    bool MakeButtonsHost(LinkButtonsHostConfig& host);
    // Rollback mode (doc/link-rollback.md).
    bool RollbackModeSelected() const;
    void PopulateLocalAddresses();

    // The public address, looked up on every show without blocking: the
    // router's own over UPnP (on a worker thread), then, when there is no
    // router or its address is not public, an HTTPS echo service.
    void StartPublicIpLookup();
    void OnUpnpAddress(int lookup, const std::string& address);
    void OnIpReply(QNetworkReply* reply, int lookup);
    void ShowPublicIp(const QString& address);

    QRadioButton* server_rb_;
    QRadioButton* client_rb_;
    QRadioButton* players_rb_[3];  // 2, 3, 4
    QComboBox* server_ip_;
    QLineEdit* server_port_;
    QWidget* link_mode_box_;
    QRadioButton* mode_protocol_rb_;
    QRadioButton* mode_rollback_rb_;
    QRadioButton* mode_buttons_rb_;
    QWidget* buttons_rom_row_[3];  // players 2, 3, 4
    QLabel* buttons_rom_label_[3];
    QLineEdit* buttons_rom_[3];
    QCheckBox* no_cartridge_;
    QCheckBox* upnp_;
    // What the link to a GameCube has no use for.
    std::vector<QWidget*> network_only_;
    QLineEdit* public_ip_;
    QPushButton* copy_ip_;
    QLabel* public_ip_note_;
    QPushButton* ok_button_;
    QNetworkAccessManager* network_ = nullptr;
    QNetworkReply* ip_reply_ = nullptr;

    int ip_lookup_ = 0;         // the current lookup; older answers are dropped
    std::string upnp_address_;  // the router's address when it is not public

    int n_players_ = 2;
    bool server_ = false;
    bool for_gamecube_ = false;  // the last time it was shown
    bool lan_server_ = true;     // Server, in the other links
};

}  // namespace dialogs

#endif  // NO_LINK

#endif  // VBAM_QT_DIALOGS_NET_LINK_H_
