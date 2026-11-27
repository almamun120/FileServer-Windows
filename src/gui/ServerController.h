#pragma once

#include <memory>

#include <QObject>
#include <QString>

#include "core/fileservice.h"
#include "core/http.h"

/// Owns the HTTP server + file service and bridges log lines to Qt signals.
class ServerController : public QObject {
    Q_OBJECT
public:
    struct Config {
        int port = 8080;
        QString password;
        bool shareDrives = true;
        bool shareUserFolder = true;
        bool readOnly = false;
        bool useRecycleBin = true;
    };

    explicit ServerController(QObject* parent = nullptr);
    ~ServerController() override;

    bool start(const Config& cfg, QString& error);
    void stop();
    bool isRunning() const { return server_ && server_->running(); }

signals:
    void logLine(const QString& line);

private:
    std::unique_ptr<fsrv::FileService> service_;
    std::unique_ptr<fsrv::HttpServer> server_;
};
