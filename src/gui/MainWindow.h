#pragma once

#include <QMainWindow>
#include <QSystemTrayIcon>

#include "ServerController.h"

class QAction;
class QCheckBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QWidget;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(bool startMinimized, QWidget* parent = nullptr);

    void quitApplication();

protected:
    void closeEvent(QCloseEvent* e) override;

private slots:
    void toggleServer();
    void appendLog(const QString& line);
    void copySelectedUrl();
    void openSelectedUrl();
    void updateQr();
    void addFirewallRule();
    void setRunAtLogin(bool on);

private:
    void buildUi();
    void buildTray();
    void loadSettings();
    void saveSettings() const;
    bool startServer();
    void stopServer();
    void refreshUrls();
    void updateState();
    QString currentUrl() const;

    ServerController controller_;
    QSystemTrayIcon* tray_ = nullptr;
    QAction* trayToggle_ = nullptr;
    bool quitting_ = false;
    bool trayHintShown_ = false;

    QLabel* status_ = nullptr;
    QPushButton* toggleBtn_ = nullptr;
    QListWidget* urls_ = nullptr;
    QLabel* qr_ = nullptr;
    QWidget* settingsBox_ = nullptr;
    QSpinBox* port_ = nullptr;
    QLineEdit* password_ = nullptr;
    QCheckBox* showPassword_ = nullptr;
    QCheckBox* shareDrives_ = nullptr;
    QCheckBox* shareUser_ = nullptr;
    QCheckBox* readOnly_ = nullptr;
    QCheckBox* recycle_ = nullptr;
    QCheckBox* autoStart_ = nullptr;
    QCheckBox* runAtLogin_ = nullptr;
    QCheckBox* closeToTray_ = nullptr;
    QPlainTextEdit* log_ = nullptr;
};
