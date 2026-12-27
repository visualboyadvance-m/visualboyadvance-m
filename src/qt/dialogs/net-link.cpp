#include "qt/dialogs/net-link.h"

#ifndef NO_LINK

#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QGuiApplication>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QIntValidator>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkInterface>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QProgressDialog>
#include <QPushButton>
#include <QRadioButton>
#include <QTimer>
#include <QVBoxLayout>

#include "core/base/check.h"
#include "core/gb/gb.h"
#include "core/gb/gbCartData.h"
#include "core/gb/gbGlobals.h"
#include "core/gba/gbaLink.h"
#include "core/gba/linkButtons.h"
#include "core/gba/linkUpnp.h"
#include "qt/app.h"
#include "qt/config/option-proxy.h"
#include "qt/game-area.h"
#include "qt/log.h"
#include "qt/main-window.h"
#include "qt/opts.h"

namespace dialogs {

// static
NetLink* NetLink::NewInstance(QWidget* parent) {
    VBAM_CHECK(parent);
    return new NetLink(parent);
}

NetLink::NetLink(QWidget* parent) : BaseDialog(parent, "NetLink") {
    setWindowTitle(tr("Start Network Link"));

    auto* layout = new QVBoxLayout(this);

    auto* mode = new QHBoxLayout();
    server_rb_ = new QRadioButton(tr("Server"), this);
    client_rb_ = new QRadioButton(tr("Client"), this);
    mode->addWidget(server_rb_, 0, Qt::AlignCenter);
    mode->addWidget(client_rb_, 0, Qt::AlignCenter);
    layout->addLayout(mode);
    connect(server_rb_, &QRadioButton::toggled, this, [this](bool) { OnModeChanged(); });

    auto* form = new QFormLayout();

    auto* players = new QHBoxLayout();
    const char* labels[3] = {"2", "3", "4"};
    for (int i = 0; i < 3; i++) {
        players_rb_[i] = new QRadioButton(QLatin1String(labels[i]), this);
        players->addWidget(players_rb_[i], 0, Qt::AlignCenter);
    }
    // The player radios form their own group so they do not clash with
    // Server/Client.
    auto* players_box = new QWidget(this);
    players_box->setLayout(players);
    form->addRow(tr("Players:"), players_box);

    server_ip_ = new QComboBox(this);
    server_ip_->setEditable(true);
    server_ip_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    form->addRow(tr("Server:"), server_ip_);

    server_port_ = new QLineEdit(this);
    server_port_->setValidator(new QIntValidator(1, 65535, server_port_));
    form->addRow(tr("Port:"), server_port_);
    network_only_ = {server_rb_, client_rb_, players_box, form->labelForField(players_box),
                     server_port_, form->labelForField(server_port_)};

    // Link protocol: each player's game on their own computer. Button press:
    // all on the server, each other player's in a thread of its own.
    link_mode_box_ = new QWidget(this);
    auto* link_mode = new QHBoxLayout(link_mode_box_);
    link_mode->setContentsMargins(0, 0, 0, 0);
    mode_protocol_rb_ = new QRadioButton(tr("Link protocol"), link_mode_box_);
    mode_protocol_rb_->setToolTip(tr("Each player runs the game on their own computer; the "
                                     "link's transfers go over the network"));
    mode_rollback_rb_ = new QRadioButton(tr("Rollback"), link_mode_box_);
    mode_rollback_rb_->setToolTip(tr("Each player runs the game on their own computer, without "
                                     "waiting for the others: a wrong guess of what another "
                                     "sent is corrected by going back and running those frames "
                                     "again"));
    mode_buttons_rb_ = new QRadioButton(tr("Button press"), link_mode_box_);
    mode_buttons_rb_->setToolTip(tr("This computer runs all the players' games at full speed; "
                                    "the other players send buttons and receive the picture "
                                    "and sound"));
    link_mode->addWidget(mode_protocol_rb_);
    link_mode->addWidget(mode_rollback_rb_);
    link_mode->addWidget(mode_buttons_rb_);
    link_mode->addStretch(1);
    form->addRow(tr("Mode:"), link_mode_box_);
    network_only_.push_back(link_mode_box_);
    network_only_.push_back(form->labelForField(link_mode_box_));
    auto* mode_note = new QLabel(tr("If the game runs slowly, use Rollback, or Button press mode "
                                    "if that is still slow. The server chooses the mode."), this);
    mode_note->setWordWrap(true);
    form->addRow(mode_note);
    network_only_.push_back(mode_note);
    for (QRadioButton* rb : {mode_rollback_rb_, mode_buttons_rb_})
        connect(rb, &QRadioButton::toggled, this, [this](bool) { UpdateButtonsControls(); });

    const QString rom_labels[3] = {tr("Player 2 ROM:"), tr("Player 3 ROM:"), tr("Player 4 ROM:")};
    for (int i = 0; i < 3; i++) {
        buttons_rom_row_[i] = new QWidget(this);
        auto* rom_layout = new QHBoxLayout(buttons_rom_row_[i]);
        rom_layout->setContentsMargins(0, 0, 0, 0);
        auto* edit = new QLineEdit(buttons_rom_row_[i]);
        const QString empty = i ? tr("Empty: player 2's") : tr("Empty: the game loaded here");
        edit->setPlaceholderText(empty);
        edit->setToolTip(empty);
        auto* browse = new QPushButton(tr("Browse..."), buttons_rom_row_[i]);
        rom_layout->addWidget(edit, 1);
        rom_layout->addWidget(browse);
        buttons_rom_[i] = edit;
        buttons_rom_label_[i] = new QLabel(rom_labels[i], this);
        form->addRow(buttons_rom_label_[i], buttons_rom_row_[i]);
        connect(browse, &QPushButton::clicked, this, [this, edit] {
            const QString path = QFileDialog::getOpenFileName(
                this, tr("Choose the player's ROM"), QFileInfo(edit->text()).path());
            if (!path.isEmpty())
                edit->setText(path);
        });
        connect(players_rb_[i], &QRadioButton::toggled, this,
                [this](bool) { UpdateButtonsControls(); });
    }

    layout->addLayout(form);

    no_cartridge_ = new QCheckBox(this); // ShowChoices() has its text
    no_cartridge_->setToolTip(tr("As a Game Boy Advance with no cartridge in it; a loaded game is "
                                 "closed. A BIOS file is not needed"));
    no_cartridge_->hide();
    layout->addWidget(no_cartridge_);

    upnp_ = new QCheckBox(tr("Forward the port on the router, TCP and UDP (UPnP)"), this);
    upnp_->setVisible(link_upnp::Compiled());
    layout->addWidget(upnp_);
    auto* port_note = new QLabel(
        tr("The link uses the port for TCP and, except in Button press mode, for UDP as well. To host "
           "over the internet both must be forwarded to this computer; without UDP the link "
           "works, but less smoothly over long distances."),
        this);
    port_note->setWordWrap(true);
    layout->addWidget(port_note);
    network_only_.push_back(port_note);

    auto* ip_row = new QHBoxLayout();
    auto* ip_label = new QLabel(tr("Public IP:"), this);
    ip_row->addWidget(ip_label);
    public_ip_ = new QLineEdit(this);
    public_ip_->setReadOnly(true);
    ip_row->addWidget(public_ip_, 1);
    copy_ip_ = new QPushButton(tr("Copy"), this);
    connect(copy_ip_, &QPushButton::clicked, this,
            [this] { QGuiApplication::clipboard()->setText(public_ip_->text()); });
    ip_row->addWidget(copy_ip_);
    layout->addLayout(ip_row);
    for (QWidget* w : {static_cast<QWidget*>(ip_label), static_cast<QWidget*>(public_ip_),
                       static_cast<QWidget*>(copy_ip_)})
        network_only_.push_back(w);

    public_ip_note_ = new QLabel(this);
    public_ip_note_->setWordWrap(true);
    public_ip_note_->hide();
    layout->addWidget(public_ip_note_);

    network_ = new QNetworkAccessManager(this);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    ok_button_ = buttons->button(QDialogButtonBox::Ok);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);

    server_rb_->setChecked(true);
}

// static
bool NetLink::ForGameCube() {
    return vbamApp().frame && vbamApp().frame->GetConfiguredLinkMode() == LINK_GAMECUBE_DOLPHIN;
}

// static
bool NetLink::ForGBACable() {
    return vbamApp().frame && vbamApp().frame->GetConfiguredLinkMode() == LINK_CABLE_SOCKET;
}

bool NetLink::WithoutGame() const {
    if (ForGameCube())
        return no_cartridge_->isChecked();
    // In button press mode the server runs this player's game.
    return no_cartridge_->isChecked() && ForGBACable() && !server_ && !LinkButtonsClientActive();
}

void NetLink::ShowChoices() {
    const bool gamecube = ForGameCube();
    if (gamecube != for_gamecube_) {
        for_gamecube_ = gamecube;
        if (gamecube)
            lan_server_ = server_rb_->isChecked();
        (gamecube || !lan_server_ ? client_rb_ : server_rb_)->setChecked(true);
    }
    for (QWidget* w : network_only_)
        w->setVisible(!gamecube);
    no_cartridge_->setText(
        gamecube ? tr("Start without a game, and wait for the GameCube to send one")
                 : tr("Join without a game, and wait for player 1 to send one (Single-Pak)"));
    no_cartridge_->setVisible(gamecube || ForGBACable());
    upnp_->setVisible(!gamecube && link_upnp::Compiled());
}

void NetLink::PopulateLocalAddresses() {
    const QString current = server_ip_->currentText();
    server_ip_->clear();
    server_ip_->addItem(QStringLiteral("*"));
    for (const QHostAddress& addr : QNetworkInterface::allAddresses()) {
        if (addr.protocol() != QAbstractSocket::IPv4Protocol)
            continue;
        if (addr.isLoopback())
            continue;
        server_ip_->addItem(addr.toString());
    }
    server_ip_->setCurrentText(current);
}

void NetLink::OnModeChanged() {
    server_ = server_rb_->isChecked();
    if (server_) {
        ok_button_->setText(tr("Start!"));
        // Bind address for the server: the local interfaces.
        PopulateLocalAddresses();
        server_ip_->setCurrentText(gopts.server_ip);
    } else {
        ok_button_->setText(tr("Connect"));
        server_ip_->clear();
        server_ip_->setCurrentText(gopts.link_host);
    }
    UpdateButtonsControls();
}

bool NetLink::ButtonsModeSelected() const {
    return server_rb_->isChecked() && mode_buttons_rb_->isChecked();
}

bool NetLink::RollbackModeSelected() const {
    return server_rb_->isChecked() && mode_rollback_rb_->isChecked();
}

void NetLink::UpdateButtonsControls() {
    const bool srv = server_rb_->isChecked();
    const bool buttons = ButtonsModeSelected();
    // Also called from the constructor, through the Server radio.
    // The Game Boy's link cable is for two players. Three and four are on a
    // Four Player Adapter, which few games are made for; the choices are not
    // shown for the others. The link protocol mode does not have it.
    const bool gb = vbamApp().frame
        && vbamApp().frame->GetConfiguredLinkMode() == LINK_GAMEBOY_SOCKET;
    const bool cable_only = gb && !CurrentGB().g_gbCartData.four_player_adapter();
    const bool more = !cable_only && !ForGameCube();
    const bool gb2p = cable_only || (gb && mode_protocol_rb_->isChecked());
    for (int i = 1; i < 3; i++) {
        players_rb_[i]->setVisible(more);
        buttons_rom_label_[i]->setVisible(more);
        buttons_rom_row_[i]->setVisible(more);
    }
    buttons_rom_label_[0]->setVisible(!ForGameCube());
    buttons_rom_row_[0]->setVisible(!ForGameCube());
    if (gb2p && !players_rb_[0]->isChecked())
        players_rb_[0]->setChecked(true);

    link_mode_box_->setEnabled(srv);
    no_cartridge_->setEnabled(ForGameCube() || !srv);
    // Player 2's always, 3's and 4's with as many players.
    const int players = players_rb_[2]->isChecked() ? 4 : players_rb_[1]->isChecked() ? 3 : 2;
    for (int i = 0; i < 3; i++) {
        buttons_rom_label_[i]->setEnabled(buttons && i + 2 <= players);
        buttons_rom_row_[i]->setEnabled(buttons && i + 2 <= players);
    }

    players_rb_[1]->setEnabled(!gb2p);
    players_rb_[2]->setEnabled(!gb2p);
}

bool NetLink::MakeButtonsHost(LinkButtonsHostConfig& host) {
    GameArea* panel = vbamApp().frame->GetPanel();
    QString rom = buttons_rom_[0]->text().trimmed();
    QString patch;
    if (rom.isEmpty() && panel && panel->game_type() != IMAGE_UNKNOWN) {
        // The game loaded here, patched as it is here.
        rom = panel->rom_path();
        patch = panel->patch_path();
    }
    if (rom.isEmpty()) {
        QMessageBox::critical(this, tr("Button press mode"),
                              tr("Load a game, or choose player 2's ROM."));
        return false;
    }

    host.rom = vbam::ToPath(rom);
    if (!patch.isEmpty())
        host.patch = vbam::ToPath(patch);
    for (int i = 0; i < 2; i++) {
        const QString path = buttons_rom_[i + 1]->text().trimmed();
        if (!path.isEmpty())
            host.more[i].rom = vbam::ToPath(path); // else player 2's
    }
    if (OPTION(kPrefUseBiosGBA) && !gopts.gba_bios.isEmpty()
        && vbamApp().frame->GetConfiguredLinkMode() != LINK_GAMEBOY_SOCKET)
        host.bios = vbam::ToPath(gopts.gba_bios);
    return true;
}

void NetLink::OnDialogShown() {
    n_players_ = gopts.link_num_players;

    server_port_->setText(QString::number(gopts.link_port));
    upnp_->setChecked(OPTION(kGBALinkUPnP));
    // On the cable it is not a setting, which would close a loaded game the
    // next time.
    no_cartridge_->setChecked(ForGameCube()
                                  ? static_cast<bool>(OPTION(kGBALinkNoCartridge))
                                  : vbamApp().frame->GetPanel()->game_type() == IMAGE_UNKNOWN);
    ShowChoices();

    const bool buttons = OPTION(kGBALinkButtons);
    const bool rollback = !buttons && OPTION(kGBALinkRollback);
    mode_protocol_rb_->setChecked(!buttons && !rollback);
    mode_rollback_rb_->setChecked(rollback);
    mode_buttons_rb_->setChecked(buttons);
    // After the mode, which not every number of players goes with.
    players_rb_[qBound(2, n_players_, 4) - 2]->setChecked(true);
    buttons_rom_[0]->setText(OPTION(kGBALinkButtonsRom));
    buttons_rom_[1]->setText(OPTION(kGBALinkButtonsRom3));
    buttons_rom_[2]->setText(OPTION(kGBALinkButtonsRom4));
    OnModeChanged();
    if (ForGameCube())
        public_ip_note_->hide();
    else
        StartPublicIpLookup();
    adjustSize();
}

void NetLink::StartPublicIpLookup() {
    public_ip_->setText(tr("Looking up..."));
    copy_ip_->setEnabled(false);
    public_ip_note_->clear();
    public_ip_note_->hide();
    upnp_address_.clear();
    const int lookup = ++ip_lookup_;

    if (ip_reply_) {
        ip_reply_->abort();
        ip_reply_ = nullptr;
    }

    // Called on the worker thread, or right away when UPnP is off; after
    // link_upnp::Shutdown() (in ~MainWindow) never. The QPointer drops the
    // answer if the dialog is gone by the time it is delivered.
    QPointer<NetLink> self(this);
    link_upnp::QueryExternalAddressAsync([self, lookup](const std::string& address) {
        QMetaObject::invokeMethod(
            qApp,
            [self, lookup, address] {
                if (self)
                    self->OnUpnpAddress(lookup, address);
            },
            Qt::QueuedConnection);
    });
}

void NetLink::OnUpnpAddress(int lookup, const std::string& address) {
    if (lookup != ip_lookup_)
        return;

    if (link_upnp::IsPublic(link_upnp::ClassifyIPv4(address))) {
        ShowPublicIp(QString::fromStdString(address));
        return;
    }

    upnp_address_ = address;

    // A service that answers with the bare address; it is sent nothing but
    // a generic User-Agent.
    QNetworkRequest request(QUrl(QStringLiteral("https://api.ipify.org")));
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("VisualBoyAdvance-M"));
    request.setTransferTimeout(10 * 1000);
    ip_reply_ = network_->get(request);
    QNetworkReply* reply = ip_reply_;
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, lookup] { OnIpReply(reply, lookup); });
}

void NetLink::OnIpReply(QNetworkReply* reply, int lookup) {
    reply->deleteLater();
    if (reply == ip_reply_)
        ip_reply_ = nullptr;
    if (lookup != ip_lookup_)
        return;

    QString address;
    if (reply->error() == QNetworkReply::NoError) {
        const QString body = QString::fromUtf8(reply->readAll()).trimmed();
        if (link_upnp::ClassifyIPv4(body.toStdString()) != link_upnp::AddressKind::kInvalid)
            address = body;
    }
    ShowPublicIp(address);
}

void NetLink::ShowPublicIp(const QString& address) {
    const QString router = QString::fromStdString(upnp_address_);
    QString shown = address;
    if (shown.isEmpty())
        shown = router.isEmpty() ? tr("Unavailable") : router;
    public_ip_->setText(shown);
    copy_ip_->setEnabled(!address.isEmpty() || !router.isEmpty());

    QString note;
    if (!router.isEmpty()) {
        if (link_upnp::ClassifyIPv4(upnp_address_) == link_upnp::AddressKind::kSharedCgn)
            note = tr("Your router's internet address, %1, is carrier-grade NAT: players on the "
                      "internet cannot connect to this computer, even with the port forwarded.")
                       .arg(router);
        else
            note = tr("Your router's internet address, %1, is private (it is behind another "
                      "router): players on the internet cannot connect unless that router "
                      "forwards the port too.")
                       .arg(router);
    }
    public_ip_note_->setText(note);
    public_ip_note_->setVisible(!note.isEmpty());
}

bool NetLink::OnAccept() {
    static const int length = 256;

    server_ = server_rb_->isChecked();
    for (int i = 0; i < 3; i++)
        if (players_rb_[i]->isChecked())
            n_players_ = i + 2;

    bool port_ok = false;
    const uint32_t port = server_port_->text().toUInt(&port_ok);
    if (!port_ok || port == 0 || port > 65535) {
        QMessageBox::critical(this, tr("Invalid port"), tr("You must enter a valid port number"));
        return false;
    }
    gopts.link_port = port;
    if (link_upnp::Compiled())
        OPTION(kGBALinkUPnP) = upnp_->isChecked();
    if (ForGameCube())
        OPTION(kGBALinkNoCartridge) = no_cartridge_->isChecked();

    if (server_)
        gopts.server_ip = server_ip_->currentText().trimmed();
    else
        gopts.link_host = server_ip_->currentText().trimmed();

    IP_LINK_PORT = gopts.link_port;
    IP_LINK_BIND_ADDRESS = vbam::ToStd(gopts.server_ip);

    if (!server_) {
        const bool valid = SetLinkServerHost(gopts.link_host.toUtf8().constData());

        if (!valid) {
            QMessageBox::critical(this, tr("Host name invalid"),
                                  tr("You must enter a valid host name"));
            return false;
        }
    }

    MainWindow* mf = vbamApp().frame;

    const bool buttons = ButtonsModeSelected();
    const bool rollback = RollbackModeSelected();

    // Backstop for the 2-player limit of the Game Boy's cable: a server with
    // more slaves would not start in the link protocol mode.
    if (mf->GetConfiguredLinkMode() == LINK_GAMEBOY_SOCKET
        && ((!buttons && !rollback) || !CurrentGB().g_gbCartData.four_player_adapter()))
        n_players_ = 2;
    if (server_) {
        OPTION(kGBALinkButtons) = buttons;
        OPTION(kGBALinkRollback) = rollback;
        OPTION(kGBALinkButtonsRom) = buttons_rom_[0]->text().trimmed();
        OPTION(kGBALinkButtonsRom3) = buttons_rom_[1]->text().trimmed();
        OPTION(kGBALinkButtonsRom4) = buttons_rom_[2]->text().trimmed();
    }
    LinkButtonsHostConfig buttons_host;
    if (buttons && !MakeButtonsHost(buttons_host))
        return false;
    SetLinkButtonsHost(buttons ? &buttons_host : nullptr);
    SetLinkRollback(rollback);

    gopts.link_num_players = n_players_;
    update_opts(); // save fast flag and client host
    // Close any previous link
    CloseLink();
    QString connmsg;
    QString title;
    EnableSpeedHacks(OPTION(kGBALinkFast));
    EnableLinkServer(server_, gopts.link_num_players - 1);

    if (server_) {
        char host[length];
        if (!GetLinkServerHost(host, length)) {
            QMessageBox::critical(this, tr("Host name invalid"),
                                  tr("You must enter a valid host name"));
        }
        title = tr("Waiting for clients...");
        connmsg = tr("Server IP address is: %1\n").arg(QString::fromLatin1(host));
    } else {
        title = tr("Waiting for connection...");
        connmsg = tr("Connecting to %1\n").arg(gopts.link_host);
    }

    // Init link
    ConnectionState state = InitLink(mf->GetConfiguredLinkMode(), &CurrentGB(), &CurrentGBA());
    const bool init_failed = state == LINK_ERROR;

    // Display a progress dialog while the connection is establishing
    if (state == LINK_NEEDS_UPDATE) {
        QProgressDialog pdlg(connmsg, tr("Cancel"), 0, 0, this);
        pdlg.setWindowTitle(title);
        pdlg.setWindowModality(Qt::WindowModal);
        pdlg.setMinimumDuration(0);
        pdlg.setAutoClose(false);
        pdlg.setAutoReset(false);

        QElapsedTimer elapsed;
        elapsed.start();

        QTimer poll;
        poll.setInterval(50);
        QObject::connect(&poll, &QTimer::timeout, &pdlg, [&] {
            char message[length];
            state = ConnectLinkUpdate(message, length);
            connmsg = QString::fromLatin1(message);
            pdlg.setLabelText(QStringLiteral("%1\n%2").arg(
                connmsg, tr("Elapsed: %1 s").arg(elapsed.elapsed() / 1000)));
            if (state != LINK_NEEDS_UPDATE)
                pdlg.accept();
        });
        poll.start();
        const int rc = pdlg.exec();
        poll.stop();

        if (rc == QDialog::Rejected || pdlg.wasCanceled()) {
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

        // An InitLink failure already queued a specific systemMessage (bad
        // bind address, port in use, ...); only failures from the connect
        // pulse loop need reporting here, and connmsg holds the loop's last
        // status ("Connection to server timed out.").
        if (!init_failed)
            vbam::LogError(tr("Link connection failed: %1").arg(connmsg));
    }

    if (GetLinkMode() != LINK_DISCONNECTED) {
        connmsg.replace('\n', ' ');
        systemScreenMessage(connmsg);
        return true;  // all OK
    }

    return false;
}

}  // namespace dialogs

#endif  // NO_LINK
