#include <QApplication>
#include <QDir>
#include <QLockFile>
#include <QMessageBox>

#include "MainWindow.h"
#include "core/platform.h"

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    QCoreApplication::setOrganizationName("FileServer");
    QCoreApplication::setApplicationName("FileServer");
    QCoreApplication::setApplicationVersion(QStringLiteral(APP_VERSION));
    app.setQuitOnLastWindowClosed(false);  // the tray keeps the server alive

    fsrv::platformInit();

    QLockFile lock(QDir::temp().filePath("FileServerWindows.lock"));
    if (!lock.tryLock(100)) {
        QMessageBox::information(nullptr, QObject::tr("File Server"), QObject::tr("File Server is already running (check the system tray)."));
        return 0;
    }

    const bool minimized = app.arguments().contains("--minimized");
    MainWindow w(minimized);
    return app.exec();
}
