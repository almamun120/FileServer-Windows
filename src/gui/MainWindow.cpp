#include "MainWindow.h"

#include <algorithm>

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QNetworkInterface>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QUrl>
#include <QVBoxLayout>

#include "qrcodegen.hpp"

#ifdef Q_OS_WIN
#include <windows.h>
#include <shellapi.h>
#endif

namespace {

const char* const kRunKey = "HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Run";
const char* const kRunName = "FileServer";

QPixmap qrPixmap(const QString& text, int px) {
    try {
        const qrcodegen::QrCode code = qrcodegen::QrCode::encodeText(text.toUtf8().constData(), qrcodegen::QrCode::Ecc::MEDIUM);
        const int border = 2, n = code.getSize();
        const int scale = std::max(1, px / (n + border * 2));
        const int dim = (n + border * 2) * scale;
        QImage img(dim, dim, QImage::Format_RGB32);
        img.fill(Qt::white);
        for (int y = 0; y < n; y++) {
            for (int x = 0; x < n; x++) {
                if (!code.getModule(x, y)) continue;
                for (int dy = 0; dy < scale; dy++) {
                    for (int dx = 0; dx < scale; dx++) img.setPixel((x + border) * scale + dx, (y + border) * scale + dy, qRgb(0, 0, 0));
                }
            }
        }
        return QPixmap::fromImage(img);
    } catch (...) {
        return QPixmap();
    }
}

}  // namespace

MainWindow::MainWindow(bool startMinimized, QWidget* parent) : QMainWindow(parent) {
    setWindowTitle(tr("File Server"));
    setWindowIcon(QIcon(QStringLiteral(":/app.png")));
    resize(760, 720);
    buildUi();
    buildTray();
    loadSettings();
    connect(&controller_, &ServerController::logLine, this, &MainWindow::appendLog, Qt::QueuedConnection);
    refreshUrls();
    updateState();

    if (autoStart_->isChecked()) startServer();
    if (startMinimized && tray_ && tray_->isVisible()) hide();
    else show();
}

void MainWindow::buildUi() {
    auto* root = new QWidget(this);
    auto* col = new QVBoxLayout(root);

    // status + start/stop
    auto* top = new QHBoxLayout;
    status_ = new QLabel;
    QFont f = status_->font();
    f.setPointSize(f.pointSize() + 4);
    f.setBold(true);
    status_->setFont(f);
    toggleBtn_ = new QPushButton;
    toggleBtn_->setMinimumHeight(38);
    toggleBtn_->setMinimumWidth(140);
    connect(toggleBtn_, &QPushButton::clicked, this, &MainWindow::toggleServer);
    top->addWidget(status_, 1);
    top->addWidget(toggleBtn_);
    col->addLayout(top);

    // addresses + QR
    auto* connectBox = new QGroupBox(tr("Open from your phone or another computer (same Wi-Fi / network)"));
    auto* cl = new QHBoxLayout(connectBox);
    auto* left = new QVBoxLayout;
    urls_ = new QListWidget;
    urls_->setMinimumHeight(120);
    connect(urls_, &QListWidget::currentRowChanged, this, &MainWindow::updateQr);
    connect(urls_, &QListWidget::itemDoubleClicked, this, &MainWindow::openSelectedUrl);
    auto* btns = new QHBoxLayout;
    auto* copy = new QPushButton(tr("Copy link"));
    auto* open = new QPushButton(tr("Open in browser"));
    connect(copy, &QPushButton::clicked, this, &MainWindow::copySelectedUrl);
    connect(open, &QPushButton::clicked, this, &MainWindow::openSelectedUrl);
    btns->addWidget(copy);
    btns->addWidget(open);
    btns->addStretch(1);
    left->addWidget(urls_);
    left->addLayout(btns);
    qr_ = new QLabel;
    qr_->setFixedSize(190, 190);
    qr_->setAlignment(Qt::AlignCenter);
    qr_->setStyleSheet("background:white;border:1px solid #ccc;");
    cl->addLayout(left, 1);
    cl->addWidget(qr_);
    col->addWidget(connectBox);

    // settings
    auto* box = new QGroupBox(tr("Settings"));
    settingsBox_ = box;
    auto* form = new QFormLayout(box);
    port_ = new QSpinBox;
    port_->setRange(1024, 65535);
    port_->setValue(8080);
    password_ = new QLineEdit;
    password_->setEchoMode(QLineEdit::Password);
    password_->setPlaceholderText(tr("No password"));
    showPassword_ = new QCheckBox(tr("Show"));
    connect(showPassword_, &QCheckBox::toggled, this,
            [this](bool on) { password_->setEchoMode(on ? QLineEdit::Normal : QLineEdit::Password); });
    auto* pw = new QHBoxLayout;
    pw->addWidget(password_, 1);
    pw->addWidget(showPassword_);
    form->addRow(tr("Port"), port_);
    form->addRow(tr("Password"), pw);

    shareDrives_ = new QCheckBox(tr("Share all drives (C:, D:, USB, network drives ...)"));
    shareUser_ = new QCheckBox(tr("Show my user folder separately"));
    readOnly_ = new QCheckBox(tr("Read-only mode (browse and download only)"));
    recycle_ = new QCheckBox(tr("Delete moves files to the Recycle Bin"));
    autoStart_ = new QCheckBox(tr("Start the server when this app opens"));
    runAtLogin_ = new QCheckBox(tr("Start with Windows (minimized to tray)"));
    closeToTray_ = new QCheckBox(tr("Keep running in the tray when the window is closed"));
    for (QCheckBox* c : {shareDrives_, shareUser_, readOnly_, recycle_, autoStart_, runAtLogin_, closeToTray_}) form->addRow(c);
    connect(runAtLogin_, &QCheckBox::toggled, this, &MainWindow::setRunAtLogin);
    auto* fw = new QPushButton(tr("Allow in Windows Firewall..."));
    fw->setToolTip(tr("Adds an inbound rule for the port above (asks for administrator permission)."));
    connect(fw, &QPushButton::clicked, this, &MainWindow::addFirewallRule);
    form->addRow(fw);
    col->addWidget(box);

    // log
    log_ = new QPlainTextEdit;
    log_->setReadOnly(true);
    log_->setMaximumBlockCount(600);
    log_->setPlaceholderText(tr("Activity log"));
    col->addWidget(log_, 1);

    setCentralWidget(root);
}

void MainWindow::buildTray() {
    if (!QSystemTrayIcon::isSystemTrayAvailable()) return;
    tray_ = new QSystemTrayIcon(windowIcon(), this);
    auto* menu = new QMenu(this);
    auto* show = menu->addAction(tr("Open window"));
    connect(show, &QAction::triggered, this, [this] { this->show(); raise(); activateWindow(); });
    trayToggle_ = menu->addAction(tr("Start server"));
    connect(trayToggle_, &QAction::triggered, this, &MainWindow::toggleServer);
    menu->addSeparator();
    auto* quit = menu->addAction(tr("Quit"));
    connect(quit, &QAction::triggered, this, &MainWindow::quitApplication);
    tray_->setContextMenu(menu);
    connect(tray_, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason r) {
        if (r == QSystemTrayIcon::Trigger || r == QSystemTrayIcon::DoubleClick) {
            this->show();
            raise();
            activateWindow();
        }
    });
    tray_->show();
}

void MainWindow::loadSettings() {
    QSettings s;
    port_->setValue(s.value("port", 8080).toInt());
    password_->setText(s.value("password").toString());
    shareDrives_->setChecked(s.value("shareDrives", true).toBool());
    shareUser_->setChecked(s.value("shareUser", true).toBool());
    readOnly_->setChecked(s.value("readOnly", false).toBool());
    recycle_->setChecked(s.value("recycle", true).toBool());
    autoStart_->setChecked(s.value("autoStart", true).toBool());
    closeToTray_->setChecked(s.value("closeToTray", true).toBool());
#ifdef Q_OS_WIN
    QSettings reg(kRunKey, QSettings::NativeFormat);
    QSignalBlocker b(runAtLogin_);
    runAtLogin_->setChecked(reg.contains(kRunName));
#else
    runAtLogin_->setEnabled(false);
#endif
}

void MainWindow::saveSettings() const {
    QSettings s;
    s.setValue("port", port_->value());
    s.setValue("password", password_->text());
    s.setValue("shareDrives", shareDrives_->isChecked());
    s.setValue("shareUser", shareUser_->isChecked());
    s.setValue("readOnly", readOnly_->isChecked());
    s.setValue("recycle", recycle_->isChecked());
    s.setValue("autoStart", autoStart_->isChecked());
    s.setValue("closeToTray", closeToTray_->isChecked());
}

bool MainWindow::startServer() {
    if (!shareDrives_->isChecked() && !shareUser_->isChecked()) {
        QMessageBox::warning(this, tr("File Server"), tr("Enable at least one of: all drives, or the user folder."));
        return false;
    }
    saveSettings();
    ServerController::Config cfg;
    cfg.port = port_->value();
    cfg.password = password_->text();
    cfg.shareDrives = shareDrives_->isChecked();
    cfg.shareUserFolder = shareUser_->isChecked();
    cfg.readOnly = readOnly_->isChecked();
    cfg.useRecycleBin = recycle_->isChecked();
    QString err;
    if (!controller_.start(cfg, err)) {
        appendLog(tr("Could not start: %1").arg(err));
        QMessageBox::critical(this, tr("File Server"), err);
        updateState();
        return false;
    }
    appendLog(tr("Server started on port %1").arg(cfg.port));
    refreshUrls();
    updateState();
    return true;
}

void MainWindow::stopServer() {
    controller_.stop();
    appendLog(tr("Server stopped"));
    updateState();
}

void MainWindow::toggleServer() {
    if (controller_.isRunning()) stopServer();
    else startServer();
}

void MainWindow::updateState() {
    const bool on = controller_.isRunning();
    status_->setText(on ? tr("● Running") : tr("○ Stopped"));
    status_->setStyleSheet(on ? "color:#1b8a3a;" : "color:#888;");
    toggleBtn_->setText(on ? tr("Stop server") : tr("Start server"));
    settingsBox_->setEnabled(!on);
    if (trayToggle_) trayToggle_->setText(on ? tr("Stop server") : tr("Start server"));
    if (tray_) tray_->setToolTip(on ? tr("File Server - running on port %1").arg(port_->value()) : tr("File Server - stopped"));
    updateQr();
}

void MainWindow::refreshUrls() {
    urls_->clear();
    const int port = port_->value();
    for (const QNetworkInterface& ni : QNetworkInterface::allInterfaces()) {
        const auto fl = ni.flags();
        if (!(fl & QNetworkInterface::IsUp) || !(fl & QNetworkInterface::IsRunning) || (fl & QNetworkInterface::IsLoopBack)) continue;
        for (const QNetworkAddressEntry& e : ni.addressEntries()) {
            const QHostAddress a = e.ip();
            if (a.protocol() != QAbstractSocket::IPv4Protocol || a.isLoopback()) continue;
            if (a.toString().startsWith("169.254.")) continue;  // link-local: no real network
            auto* it = new QListWidgetItem(QStringLiteral("http://%1:%2/    (%3)").arg(a.toString()).arg(port).arg(ni.humanReadableName()));
            it->setData(Qt::UserRole, QStringLiteral("http://%1:%2/").arg(a.toString()).arg(port));
            urls_->addItem(it);
        }
    }
    auto* local = new QListWidgetItem(QStringLiteral("http://localhost:%1/    (this computer)").arg(port));
    local->setData(Qt::UserRole, QStringLiteral("http://localhost:%1/").arg(port));
    urls_->addItem(local);
    urls_->setCurrentRow(0);
}

QString MainWindow::currentUrl() const {
    auto* it = urls_->currentItem();
    return it ? it->data(Qt::UserRole).toString() : QString();
}

void MainWindow::updateQr() {
    const QString url = currentUrl();
    if (url.isEmpty() || !controller_.isRunning()) {
        qr_->clear();
        qr_->setText(tr("Start the server\nto see a QR code"));
        return;
    }
    qr_->setPixmap(qrPixmap(url, 184));
}

void MainWindow::copySelectedUrl() {
    const QString u = currentUrl();
    if (!u.isEmpty()) QApplication::clipboard()->setText(u);
}

void MainWindow::openSelectedUrl() {
    const QString u = currentUrl();
    if (!u.isEmpty()) QDesktopServices::openUrl(QUrl(u));
}

void MainWindow::appendLog(const QString& line) {
    log_->appendPlainText(QDateTime::currentDateTime().toString("HH:mm:ss  ") + line);
}

void MainWindow::setRunAtLogin(bool on) {
#ifdef Q_OS_WIN
    QSettings reg(kRunKey, QSettings::NativeFormat);
    if (on) {
        reg.setValue(kRunName, QStringLiteral("\"%1\" --minimized").arg(QDir::toNativeSeparators(QCoreApplication::applicationFilePath())));
    } else {
        reg.remove(kRunName);
    }
#else
    Q_UNUSED(on);
#endif
}

void MainWindow::addFirewallRule() {
#ifdef Q_OS_WIN
    const QString args = QStringLiteral("advfirewall firewall add rule name=\"File Server (port %1)\" dir=in action=allow protocol=TCP localport=%1 profile=private,public")
                             .arg(port_->value());
    const HINSTANCE r = ShellExecuteW(nullptr, L"runas", L"netsh.exe", reinterpret_cast<const wchar_t*>(args.utf16()), nullptr, SW_HIDE);
    if (reinterpret_cast<quintptr>(r) <= 32) {
        QMessageBox::warning(this, tr("File Server"), tr("The firewall rule was not added (administrator permission was refused)."));
    } else {
        appendLog(tr("Requested a Windows Firewall rule for port %1").arg(port_->value()));
    }
#else
    QMessageBox::information(this, tr("File Server"), tr("Only available on Windows."));
#endif
}

void MainWindow::closeEvent(QCloseEvent* e) {
    if (!quitting_ && closeToTray_->isChecked() && tray_ && tray_->isVisible()) {
        hide();
        if (!trayHintShown_) {
            tray_->showMessage(tr("File Server"), tr("Still running in the tray. Right-click the icon to quit."), QSystemTrayIcon::Information, 4000);
            trayHintShown_ = true;
        }
        e->ignore();
        return;
    }
    controller_.stop();
    e->accept();
    QApplication::quit();
}

void MainWindow::quitApplication() {
    quitting_ = true;
    controller_.stop();
    QApplication::quit();
}
