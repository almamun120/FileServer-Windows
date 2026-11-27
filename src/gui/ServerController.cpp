#include "ServerController.h"

#include <algorithm>

#include <QBuffer>
#include <QFile>
#include <QImage>
#include <QImageReader>
#include <QPainter>

#include "core/util.h"

namespace {

/// Square JPEG thumbnail (160x160, centre-cropped) using Qt's image plugins.
bool makeThumbnail(const fsrv::fs::path& file, std::string& jpegOut) {
    constexpr int kSize = 160;
    QImageReader reader(QString::fromUtf8(fsrv::pathToUtf8(file).c_str()));
    reader.setAutoTransform(true);
    const QSize orig = reader.size();
    if (orig.isValid() && orig.width() > 0 && orig.height() > 0) {
        const double scale = double(kSize) / std::min(orig.width(), orig.height());
        if (scale < 1.0) {
            reader.setScaledSize(QSize(std::max(kSize, int(orig.width() * scale + 0.5)),
                                       std::max(kSize, int(orig.height() * scale + 0.5))));
        }
    }
    QImage img = reader.read();
    if (img.isNull()) return false;

    const int side = std::min(img.width(), img.height());
    img = img.copy((img.width() - side) / 2, (img.height() - side) / 2, side, side);
    if (side > kSize) img = img.scaled(kSize, kSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);

    QImage flat(img.size(), QImage::Format_RGB32);  // transparent PNGs get a white background
    flat.fill(Qt::white);
    {
        QPainter p(&flat);
        p.drawImage(0, 0, img);
    }
    QByteArray bytes;
    QBuffer buf(&bytes);
    buf.open(QIODevice::WriteOnly);
    if (!flat.save(&buf, "JPG", 78)) return false;
    jpegOut.assign(bytes.constData(), size_t(bytes.size()));
    return true;
}

}  // namespace

ServerController::ServerController(QObject* parent) : QObject(parent) {}

ServerController::~ServerController() { stop(); }

bool ServerController::start(const Config& cfg, QString& error) {
    stop();

    QFile html(QStringLiteral(":/web/index.html"));
    if (!html.open(QIODevice::ReadOnly)) {
        error = tr("The web interface is missing from this build.");
        return false;
    }
    const QByteArray htmlBytes = html.readAll();

    fsrv::ServiceOptions opts;
    opts.password = cfg.password.toUtf8().toStdString();
    opts.shareDrives = cfg.shareDrives;
    opts.shareUserFolder = cfg.shareUserFolder;
    opts.readOnly = cfg.readOnly;
    opts.useRecycleBin = cfg.useRecycleBin;

    auto logger = [this](const std::string& s) { emit logLine(QString::fromUtf8(s.c_str())); };
    service_ = std::make_unique<fsrv::FileService>(opts, std::string(htmlBytes.constData(), size_t(htmlBytes.size())), logger);
    service_->setThumbnailProvider(makeThumbnail);

    fsrv::FileService* svc = service_.get();
    server_ = std::make_unique<fsrv::HttpServer>([svc](fsrv::HttpRequest& r) { return svc->handle(r); }, logger);

    std::string err;
    if (!server_->start(cfg.port, err)) {
        error = QString::fromUtf8(err.c_str());
        server_.reset();
        service_.reset();
        return false;
    }
    return true;
}

void ServerController::stop() {
    if (server_) server_->stop();
    server_.reset();   // the server must go first: it calls into the service
    service_.reset();
}
