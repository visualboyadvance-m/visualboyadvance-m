#include "qt/dialogs/net-link.h"

#ifndef NO_LINK

#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QGuiApplication>
#include <QDialogButtonBox>
#include <QCoreApplication>
#include <QDir>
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
    form->addRow(tr("Server:"), server_ip_);

    server_port_ = new QLineEdit(this);
    server_port_->setValidator(new QIntValidator(1, 65535, server_port_));
    form->addRow(tr("Port:"), server_port_);

    // Link protocol: each player's game on their own computer. Button press:
    // both on the server, the other player's in the vbam-link-host helper.
    link_mode_box_ = new QWidget(this);
    auto* link_mode = new QHBoxLayout(link_mode_box_);
    link_mode->setContentsMargins(0, 0, 0, 0);
    mode_protocol_rb_ = new QRadioButton(tr("Link protocol"), link_mode_box_);
    mode_protocol_rb_->setToolTip(tr("Each player runs the game on their own computer; the "
                                     "link's transfers go over the network"));
    mode_buttons_rb_ = new QRadioButton(tr("Button press"), link_mode_box_);
    mode_buttons_rb_->setToolTip(tr("This computer runs both players' games at full speed; the "
                                    "other player sends buttons and receives the picture and "
                                    "sound"));
    link_mode->addWidget(mode_protocol_rb_);
    link_mode->addWidget(mode_buttons_rb_);
    link_mode->addStretch(1);
    form->addRow(tr("Mode:"), link_mode_box_);
    connect(mode_buttons_rb_, &QRadioButton::toggled, this,
            [this](bool) { UpdateButtonsControls(); });

    auto file_row = [this, form](const QString& label, QLabel*& lab, QLineEdit*& edit,
                                 QPushButton*& browse, const QString& tip) {
        auto* row = new QWidget(this);
        auto* h = new QHBoxLayout(row);
        h->setContentsMargins(0, 0, 0, 0);
        edit = new QLineEdit(row);
        edit->setPlaceholderText(tip);
        edit->setToolTip(tip);
        browse = new QPushButton(tr("Browse..."), row);
        h->addWidget(edit, 1);
        h->addWidget(browse);
        lab = new QLabel(label, this);
        form->addRow(lab, row);
    };
    file_row(tr("Player 2 ROM:"), buttons_rom_label_, buttons_rom_, buttons_rom_browse_,
             tr("Empty: the game loaded here"));
    file_row(tr("Player 2 save:"), buttons_save_label_, buttons_save_, buttons_save_browse_,
             tr("Empty: the game's name with -2.sav in the battery directory"));
    connect(buttons_rom_browse_, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(
            this, tr("Player 2 ROM"), QFileInfo(buttons_rom_->text()).path());
        if (!path.isEmpty())
            buttons_rom_->setText(path);
    });
    connect(buttons_save_browse_, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getSaveFileName(
            this, tr("Player 2 save"), buttons_save_->text(),
            tr("Battery saves (*.sav);;All files (*)"), nullptr,
            QFileDialog::DontConfirmOverwrite);
        if (!path.isEmpty())
            buttons_save_->setText(path);
    });

    layout->addLayout(form);

    upnp_ = new QCheckBox(tr("Forward the port on the router (UPnP)"), this);
    upnp_->setVisible(link_upnp::Compiled());
    layout->addWidget(upnp_);

    auto* ip_row = new QHBoxLayout();
    ip_row->addWidget(new QLabel(tr("Public IP:"), this));
    public_ip_ = new QLineEdit(this);
    public_ip_->setReadOnly(true);
    ip_row->addWidget(public_ip_, 1);
    copy_ip_ = new QPushButton(tr("Copy"), this);
    connect(copy_ip_, &QPushButton::clicked, this,
            [this] { QGuiApplication::clipboard()->setText(public_ip_->text()); });
    ip_row->addWidget(copy_ip_);
    layout->addLayout(ip_row);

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

void NetLink::UpdateButtonsControls() {
    const bool srv = server_rb_->isChecked();
    const bool buttons = ButtonsModeSelected();
    // Also called from the constructor, through the Server radio.
    const bool gb2p = vbamApp().frame
        && vbamApp().frame->GetConfiguredLinkMode() == LINK_GAMEBOY_SOCKET;

    link_mode_box_->setEnabled(srv);
    for (QWidget* w : {static_cast<QWidget*>(buttons_rom_label_),
                       static_cast<QWidget*>(buttons_rom_),
                       static_cast<QWidget*>(buttons_rom_browse_),
                       static_cast<QWidget*>(buttons_save_label_),
                       static_cast<QWidget*>(buttons_save_),
                       static_cast<QWidget*>(buttons_save_browse_)})
        w->setEnabled(buttons);

    if (buttons)
        players_rb_[0]->setChecked(true);
    players_rb_[1]->setEnabled(!gb2p && !buttons);
    players_rb_[2]->setEnabled(!gb2p && !buttons);
}

bool NetLink::MakeButtonsHost(LinkButtonsHostConfig& host) {
    const QString helper = QDir(QCoreApplication::applicationDirPath())
                               .filePath(QString::fromUtf8(kLinkButtonsHelperName));
    if (!QFileInfo::exists(helper)) {
        QMessageBox::critical(this, tr("Button press mode"),
                              tr("Button press mode needs %1, which is missing.").arg(helper));
        return false;
    }

    GameArea* panel = vbamApp().frame->GetPanel();
    QString rom = buttons_rom_->text().trimmed();
    if (rom.isEmpty() && panel && panel->game_type() != IMAGE_UNKNOWN)
        rom = QDir(panel->game_dir()).filePath(panel->game_name());
    if (rom.isEmpty()) {
        QMessageBox::critical(this, tr("Button press mode"),
                              tr("Load a game, or choose player 2's ROM."));
        return false;
    }

    QString save = buttons_save_->text().trimmed();
    if (save.isEmpty()) {
        QString dir = panel ? panel->bat_dir() : QString();
        if (dir.isEmpty())
            dir = QFileInfo(rom).path();
        save = QDir(dir).filePath(QFileInfo(rom).fileName() + QStringLiteral("-2.sav"));
    }

    host.helper = vbam::ToPath(helper);
    host.rom = vbam::ToPath(rom);
    host.save = vbam::ToPath(save);
    if (OPTION(kPrefUseBiosGBA) && !gopts.gba_bios.isEmpty()
        && vbamApp().frame->GetConfiguredLinkMode() != LINK_GAMEBOY_SOCKET)
        host.bios = vbam::ToPath(gopts.gba_bios);
    return true;
}

void NetLink::OnDialogShown() {
    n_players_ = gopts.link_num_players;

    // The GB serial protocol is strictly 2-player, so clamp the player count
    // and gray the 3P/4P choices for a GB session.
    const bool gb2p = vbamApp().frame->GetConfiguredLinkMode() == LINK_GAMEBOY_SOCKET;

    if (gb2p && n_players_ > 2)
        n_players_ = 2;

    players_rb_[1]->setEnabled(!gb2p);
    players_rb_[2]->setEnabled(!gb2p);

    const int idx = qBound(2, n_players_, 4) - 2;
    players_rb_[idx]->setChecked(true);

    server_port_->setText(QString::number(gopts.link_port));
    upnp_->setChecked(OPTION(kGBALinkUPnP));

    const bool buttons = OPTION(kGBALinkButtons);
    mode_protocol_rb_->setChecked(!buttons);
    mode_buttons_rb_->setChecked(buttons);
    buttons_rom_->setText(OPTION(kGBALinkButtonsRom));
    buttons_save_->setText(OPTION(kGBALinkButtonsSave));
    OnModeChanged();
    StartPublicIpLookup();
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

    // Backstop for the 2-player GB serial limit: a GB server with more slaves
    // would never transfer (the exchange code requires exactly one slave).
    if (mf->GetConfiguredLinkMode() == LINK_GAMEBOY_SOCKET)
        n_players_ = 2;

    // Button press mode: the server and its helper, two players.
    const bool buttons = ButtonsModeSelected();
    if (server_) {
        OPTION(kGBALinkButtons) = buttons;
        OPTION(kGBALinkButtonsRom) = buttons_rom_->text().trimmed();
        OPTION(kGBALinkButtonsSave) = buttons_save_->text().trimmed();
    }
    LinkButtonsHostConfig buttons_host;
    if (buttons) {
        if (!MakeButtonsHost(buttons_host))
            return false;
        n_players_ = 2;
    }
    SetLinkButtonsHost(buttons ? &buttons_host : nullptr);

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
    ConnectionState state = InitLink(mf->GetConfiguredLinkMode());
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
