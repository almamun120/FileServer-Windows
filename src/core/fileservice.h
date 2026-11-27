// The file-manager HTTP API (port of the Android FileHttpServer) on top of HttpServer.
#pragma once

#include <chrono>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "http.h"
#include "platform.h"
#include "util.h"

namespace fsrv {

struct ServiceOptions {
    std::string password;          // empty = no password
    bool shareDrives = true;       // every mounted drive
    bool shareUserFolder = true;   // the signed-in user's folder, shown separately
    bool readOnly = false;         // block every operation that changes files
    bool useRecycleBin = true;     // Delete moves to the Recycle Bin when possible
};

/// Creates a JPEG thumbnail (about 160x160, centre-cropped). Returns false when not possible.
using ThumbnailFn = std::function<bool(const fs::path& file, std::string& jpegBytes)>;

class FileService {
public:
    FileService(ServiceOptions options, std::string indexHtml, HttpServer::Logger logger);

    void setThumbnailProvider(ThumbnailFn fn) { thumb_ = std::move(fn); }
    HttpResponse handle(HttpRequest& req);

private:
    struct Resolved {
        fs::path path;
        StorageRoot root;
    };
    struct Clip {
        std::vector<std::string> paths;
        bool cut = false;
    };

    // helpers
    void log(const std::string& s) const { if (logger_) logger_(s); }
    std::vector<StorageRoot> roots(bool refresh);
    bool findRoot(const std::string& key, StorageRoot& out);
    bool resolve(const std::string& virtualPath, Resolved& out);
    bool isStorageRoot(const fs::path& p);
    fs::path uniquePath(const fs::path& wanted) const;
    bool authorized(const HttpRequest& req) const;
    std::string describe(const HttpRequest& req) const;

    // routes
    HttpResponse apiAbout();
    HttpResponse apiList(const std::map<std::string, std::string>& q);
    HttpResponse apiSearch(const std::map<std::string, std::string>& q);
    HttpResponse apiDelete(HttpRequest& req);
    HttpResponse apiMkdir(const std::map<std::string, std::string>& q);
    HttpResponse apiMkfile(HttpRequest& req, const std::map<std::string, std::string>& q);
    HttpResponse apiSave(HttpRequest& req, const std::map<std::string, std::string>& q);
    HttpResponse apiRename(const std::map<std::string, std::string>& q);
    HttpResponse apiCopy(HttpRequest& req, bool cut);
    HttpResponse apiClipboard(HttpRequest& req);
    HttpResponse apiPaste(HttpRequest& req, const std::map<std::string, std::string>& q);
    HttpResponse apiInfo(const std::map<std::string, std::string>& q);
    HttpResponse apiRead(const std::map<std::string, std::string>& q);
    HttpResponse apiZip(HttpRequest& req, const std::map<std::string, std::string>& q);
    HttpResponse apiUnzip(const std::map<std::string, std::string>& q);
    HttpResponse apiUpload(HttpRequest& req, const std::map<std::string, std::string>& q);
    HttpResponse serveDownload(HttpRequest& req, const std::map<std::string, std::string>& q);
    HttpResponse servePreview(HttpRequest& req, const std::map<std::string, std::string>& q);
    HttpResponse serveThumb(const std::map<std::string, std::string>& q);
    HttpResponse serveFile(HttpRequest& req, const fs::path& file, bool download);
    HttpResponse serveFolderZip(const fs::path& dir);
    HttpResponse serveHtml();

    ServiceOptions opts_;
    std::string html_;
    HttpServer::Logger logger_;
    ThumbnailFn thumb_;

    std::mutex rootsMu_;
    std::vector<StorageRoot> roots_;
    std::chrono::steady_clock::time_point rootsAt_{};

    std::mutex clipMu_;
    std::map<std::string, Clip> clipboards_;
};

}  // namespace fsrv
