#include "fileservice.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>

#include "zip.h"

namespace fsrv {

namespace {

const char* const kJsonType = "application/json; charset=utf-8";
constexpr size_t kUploadBuf = 256 * 1024;

using Query = std::map<std::string, std::string>;

Query parseQuery(const std::string& uri) {
    Query q;
    size_t qm = uri.find('?');
    if (qm == std::string::npos) return q;
    std::string s = uri.substr(qm + 1);
    size_t start = 0;
    while (start <= s.size()) {
        size_t amp = s.find('&', start);
        std::string part = s.substr(start, amp == std::string::npos ? std::string::npos : amp - start);
        size_t eq = part.find('=');
        if (eq != std::string::npos) q[urlDecode(part.substr(0, eq), true)] = urlDecode(part.substr(eq + 1), true);
        if (amp == std::string::npos) break;
        start = amp + 1;
    }
    return q;
}

std::string qget(const Query& q, const char* key, const std::string& def = std::string()) {
    auto it = q.find(key);
    return it == q.end() ? def : it->second;
}

bool qhas(const Query& q, const char* key) { return q.find(key) != q.end(); }

HttpResponse jsonResp(const std::string& body, const std::string& status = "200 OK") {
    HttpResponse r = HttpResponse::text(status, kJsonType, body);
    r.set("Cache-Control", "no-store");
    return r;
}

HttpResponse jerr(const std::string& msg, const std::string& status = "400 Bad Request") {
    return jsonResp(JObj().str("error", msg).done(), status);
}

HttpResponse jok() { return jsonResp(JObj().boolean("success", true).done()); }

std::string base64Decode(const std::string& in) {
    static const std::string tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    uint32_t acc = 0;
    int bits = 0;
    for (char c : in) {
        if (c == '=') break;
        size_t v = tbl.find(c);
        if (v == std::string::npos) continue;
        acc = (acc << 6) | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((acc >> bits) & 0xFF));
        }
    }
    return out;
}

bool constantTimeEqual(const std::string& a, const std::string& b) {
    unsigned char diff = static_cast<unsigned char>(a.size() != b.size());
    size_t n = std::max(a.size(), b.size());
    for (size_t i = 0; i < n; i++) {
        unsigned char ca = i < a.size() ? static_cast<unsigned char>(a[i]) : 0;
        unsigned char cb = i < b.size() ? static_cast<unsigned char>(b[i]) : 0;
        diff |= static_cast<unsigned char>(ca ^ cb);
    }
    return diff == 0;
}

/// Symbolic links and junctions are listed but never recursed into (avoids endless loops).
bool isLinkLike(const fs::path& p) {
    std::error_code ec;
    fs::file_type t = fs::symlink_status(p, ec).type();
    if (t == fs::file_type::symlink) return true;
#ifdef _MSC_VER
    if (t == fs::file_type::junction) return true;
#endif
    return false;
}

std::string contentTypeFor(const std::string& mime) {
    if (mime.compare(0, 5, "text/") == 0 || mime == "application/json" || mime == "application/xml") {
        return mime + "; charset=utf-8";
    }
    return mime;
}

std::string asciiName(const std::string& name) {
    std::string o;
    for (unsigned char c : name) o.push_back((c >= 32 && c <= 126 && c != '"' && c != '\\') ? static_cast<char>(c) : '_');
    return o;
}

std::string contentDisposition(const char* kind, const std::string& name) {
    return std::string(kind) + "; filename=\"" + asciiName(name) + "\"; filename*=UTF-8''" + urlEncode(name);
}

std::string itemJson(const std::string& name, const std::string& vpath, bool isDir, uint64_t size, int64_t mtimeMs) {
    JObj o;
    o.str("name", name)
        .str("path", vpath)
        .boolean("isDir", isDir)
        .boolean("isStorage", false)
        .unum("size", isDir ? 0 : size)
        .str("modified", formatLocalTime(mtimeMs))
        .num("mtime", mtimeMs)
        .str("ext", isDir ? std::string() : extensionOf(name))
        .str("mime", isDir ? std::string() : mimeFor(name));
    return o.done();
}

struct EntryInfo {
    std::string name;
    fs::path path;
    bool isDir = false;
    uint64_t size = 0;
    int64_t mtime = 0;
    std::string ext;
};

bool statEntry(const fs::directory_entry& e, EntryInfo& out) {
    std::error_code ec;
    out.path = e.path();
    out.name = pathToUtf8(e.path().filename());
    out.isDir = e.is_directory(ec);
    ec.clear();
    out.size = 0;
    if (!out.isDir) {
        uint64_t sz = e.file_size(ec);
        if (!ec) out.size = sz;
        ec.clear();
    }
    auto t = e.last_write_time(ec);
    out.mtime = ec ? 0 : fileTimeToUnixMs(t);
    out.ext = out.isDir ? std::string() : extensionOf(out.name);
    return true;
}

// ---- recursive helpers ------------------------------------------------------------------------

bool removeTree(const fs::path& p, int depth = 0) {
    std::error_code ec;
    fs::file_status st = fs::symlink_status(p, ec);
    if (ec) return false;
    bool ok = true;
    if (st.type() == fs::file_type::directory && depth < 200) {
        std::vector<fs::path> kids;
        for (fs::directory_iterator it(p, ec), end; !ec && it != end; it.increment(ec)) kids.push_back(it->path());
        ec.clear();
        for (const fs::path& k : kids) ok = removeTree(k, depth + 1) && ok;
    }
    makeWritable(p);
    fs::remove(p, ec);
    return ok && !ec;
}

bool copyTree(const fs::path& src, const fs::path& dst, int depth = 0) {
    std::error_code ec;
    if (depth > 200) return false;
    if (fs::is_directory(src, ec)) {
        if (depth > 0 && isLinkLike(src)) return true;
        fs::create_directories(dst, ec);
        if (ec) return false;
        bool ok = true;
        std::vector<fs::path> kids;
        for (fs::directory_iterator it(src, ec), end; !ec && it != end; it.increment(ec)) kids.push_back(it->path());
        ec.clear();
        for (const fs::path& k : kids) ok = copyTree(k, dst / k.filename(), depth + 1) && ok;
        return ok;
    }
    fs::copy_file(src, dst, fs::copy_options::none, ec);
    if (!ec) makeWritable(dst);
    return !ec;
}

bool addTreeToZip(ZipStreamWriter& zw, const fs::path& p, const std::string& name, const fs::path* skip, int depth) {
    if (depth > 200) return true;
    if (skip && pathsEqual(p, *skip)) return true;
    std::error_code ec;
    if (fs::is_directory(p, ec)) {
        if (depth > 0 && isLinkLike(p)) return true;
        auto t = fs::last_write_time(p, ec);
        if (!zw.addDirectory(name, ec ? 0 : fileTimeToUnixMs(t))) return false;
        ec.clear();
        std::vector<fs::path> kids;
        for (fs::directory_iterator it(p, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
             it.increment(ec)) {
            kids.push_back(it->path());
        }
        for (const fs::path& k : kids) {
            if (!addTreeToZip(zw, k, name + "/" + pathToUtf8(k.filename()), skip, depth + 1)) return false;
        }
        return true;
    }
    if (fs::is_regular_file(p, ec)) {
        uint64_t size = fs::file_size(p, ec);
        if (ec) return true;
        ec.clear();
        auto t = fs::last_write_time(p, ec);
        return zw.addFile(name, p, size, ec ? 0 : fileTimeToUnixMs(t));
    }
    return true;
}

uint64_t dirSize(const fs::path& dir, std::chrono::steady_clock::time_point deadline, bool& truncated, int depth) {
    uint64_t size = 0;
    if (depth > 100) return 0;
    std::error_code ec;
    for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
         it.increment(ec)) {
        if (std::chrono::steady_clock::now() > deadline) {
            truncated = true;
            return size;
        }
        std::error_code e2;
        if (it->is_directory(e2)) {
            if (!isLinkLike(it->path())) size += dirSize(it->path(), deadline, truncated, depth + 1);
        } else {
            uint64_t s = it->file_size(e2);
            if (!e2) size += s;
        }
        if (truncated) return size;
    }
    return size;
}

// ---- multipart upload -------------------------------------------------------------------------

/// Byte reader that allows pushing back bytes that were read past a boundary.
class PushbackReader {
public:
    explicit PushbackReader(ByteSource& src) : src_(src) {}

    int64_t read(char* out, size_t n) {
        if (ppos_ < pend_.size()) {
            size_t k = std::min(n, pend_.size() - ppos_);
            std::memcpy(out, pend_.data() + ppos_, k);
            ppos_ += k;
            return static_cast<int64_t>(k);
        }
        return src_.read(out, n);
    }

    int readByte() {
        if (ppos_ >= pend_.size()) {
            pend_.assign(8192, '\0');
            ppos_ = 0;
            int64_t n = src_.read(&pend_[0], pend_.size());
            if (n <= 0) {
                pend_.clear();
                return -1;
            }
            pend_.resize(static_cast<size_t>(n));
        }
        return static_cast<unsigned char>(pend_[ppos_++]);
    }

    void unread(const char* p, size_t n) {
        std::string np(p, n);
        np.append(pend_, ppos_, std::string::npos);
        pend_ = std::move(np);
        ppos_ = 0;
    }

private:
    ByteSource& src_;
    std::string pend_;
    size_t ppos_ = 0;
};

bool readLine(PushbackReader& in, std::string& line) {
    line.clear();
    while (true) {
        int b = in.readByte();
        if (b < 0) return !line.empty();
        if (b == '\n') {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            return true;
        }
        line.push_back(static_cast<char>(b));
        if (line.size() > 16 * 1024) throw std::runtime_error("Multipart header too long");
    }
}

void skipToBoundary(PushbackReader& in, const std::string& boundary) {
    std::string window;
    while (true) {
        int b = in.readByte();
        if (b < 0) return;
        window.push_back(static_cast<char>(b));
        if (window.size() > boundary.size()) window.erase(0, 1);
        if (window == boundary) return;
    }
}

/// Copies file content to `out` until "\r\n--boundary"; bytes read beyond it are pushed back.
void streamToBoundary(PushbackReader& in, std::ofstream& out, const std::string& boundary, std::vector<char>& buf) {
    const std::string pattern = "\r\n" + boundary;
    const size_t plen = pattern.size();
    size_t filled = 0;
    while (true) {
        int64_t n = in.read(buf.data() + filled, buf.size() - filled);
        if (n <= 0) throw std::runtime_error("Upload interrupted");
        filled += static_cast<size_t>(n);

        size_t idx = std::string::npos;
        if (filled >= plen) {
            for (size_t i = 0; i + plen <= filled; i++) {
                if (buf[i] == pattern[0] && std::memcmp(buf.data() + i, pattern.data(), plen) == 0) {
                    idx = i;
                    break;
                }
            }
        }
        if (idx != std::string::npos) {
            out.write(buf.data(), static_cast<std::streamsize>(idx));
            size_t after = idx + plen;
            if (filled > after) in.unread(buf.data() + after, filled - after);
            if (!out) throw std::runtime_error("Disk write failed");
            return;
        }
        size_t keep = std::min(plen - 1, filled);
        size_t writeLen = filled - keep;
        if (writeLen > 0) {
            out.write(buf.data(), static_cast<std::streamsize>(writeLen));
            if (!out) throw std::runtime_error("Disk write failed");
            std::memmove(buf.data(), buf.data() + writeLen, keep);
        }
        filled = keep;
    }
}

std::string extractBoundary(const std::string& contentType) {
    size_t pos = 0;
    while (pos <= contentType.size()) {
        size_t semi = contentType.find(';', pos);
        std::string part = contentType.substr(pos, semi == std::string::npos ? std::string::npos : semi - pos);
        size_t a = part.find_first_not_of(" \t");
        if (a != std::string::npos) part = part.substr(a);
        if (startsWithNoCase(part, "boundary=")) {
            std::string b = part.substr(9);
            if (b.size() >= 2 && b.front() == '"' && b.back() == '"') b = b.substr(1, b.size() - 2);
            return b;
        }
        if (semi == std::string::npos) break;
        pos = semi + 1;
    }
    return std::string();
}

std::string extractFilename(const std::string& headers) {
    // filename*=UTF-8''...
    size_t p = toLowerAscii(headers).find("filename*=");
    if (p != std::string::npos) {
        size_t q1 = headers.find('\'', p);
        size_t q2 = q1 == std::string::npos ? q1 : headers.find('\'', q1 + 1);
        if (q2 != std::string::npos) {
            size_t end = headers.find_first_of(";\r\n", q2 + 1);
            return urlDecode(headers.substr(q2 + 1, end == std::string::npos ? std::string::npos : end - q2 - 1), false);
        }
    }
    p = toLowerAscii(headers).find("filename=");
    if (p == std::string::npos) return std::string();
    p += 9;
    while (p < headers.size() && (headers[p] == ' ' || headers[p] == '\t')) p++;
    if (p < headers.size() && headers[p] == '"') {
        std::string out;
        for (size_t i = p + 1; i < headers.size(); i++) {
            if (headers[i] == '\\' && i + 1 < headers.size()) { out.push_back(headers[++i]); continue; }
            if (headers[i] == '"') break;
            out.push_back(headers[i]);
        }
        return out;
    }
    size_t end = headers.find_first_of("; \r\n", p);
    return headers.substr(p, end == std::string::npos ? std::string::npos : end - p);
}

std::string sanitizeFilename(const std::string& in) {
    size_t slash = in.find_last_of("/\\");
    std::string name = slash == std::string::npos ? in : in.substr(slash + 1);
    std::string out;
    for (unsigned char c : name) {
        if (c == 0) continue;
        if (c < 0x20 || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') out.push_back('_');
        else out.push_back(static_cast<char>(c));
    }
    if (kIsWindows) {
        while (!out.empty() && (out.back() == '.' || out.back() == ' ')) out.pop_back();
    }
    size_t a = out.find_first_not_of(' ');
    if (a == std::string::npos) return std::string();
    out = out.substr(a);
    if (out == "." || out == "..") return std::string();
    if (isInvalidFileName(out)) out = "_" + out;
    return out;
}

}  // namespace

// ================================================================================================
// FileService: basics
// ================================================================================================

FileService::FileService(ServiceOptions options, std::string indexHtml, HttpServer::Logger logger)
    : opts_(std::move(options)), html_(std::move(indexHtml)), logger_(std::move(logger)) {
    auto r = roots(true);
    std::string names;
    for (const auto& x : r) names += (names.empty() ? "" : ", ") + x.key;
    log("Sharing: " + (names.empty() ? std::string("nothing (no drives found)") : names));
}

std::vector<StorageRoot> FileService::roots(bool refresh) {
    std::lock_guard<std::mutex> lock(rootsMu_);
    auto now = std::chrono::steady_clock::now();
    if (refresh || roots_.empty() || now - rootsAt_ > std::chrono::seconds(15)) {
        RootOptions ro;
        ro.drives = opts_.shareDrives;
        ro.userFolder = opts_.shareUserFolder;
        roots_ = discoverRoots(ro);
        rootsAt_ = now;
    }
    return roots_;
}

bool FileService::findRoot(const std::string& key, StorageRoot& out) {
    for (int attempt = 0; attempt < 2; attempt++) {
        for (const auto& r : roots(attempt == 1)) {
            if (r.key == key) {
                out = r;
                return true;
            }
        }
    }
    return false;
}

bool FileService::resolve(const std::string& virtualPath, Resolved& out) {
    size_t b = virtualPath.find_first_not_of(" /");
    if (b == std::string::npos) return false;
    size_t e = virtualPath.find_last_not_of(" /");
    std::string clean = virtualPath.substr(b, e - b + 1);

    std::vector<std::string> parts;
    size_t start = 0;
    while (true) {
        size_t slash = clean.find('/', start);
        parts.push_back(clean.substr(start, slash == std::string::npos ? std::string::npos : slash - start));
        if (slash == std::string::npos) break;
        start = slash + 1;
    }

    StorageRoot root;
    if (!findRoot(urlDecode(parts[0], false), root)) return false;
    fs::path p = root.path;
    for (size_t i = 1; i < parts.size(); i++) {
        if (parts[i].empty()) continue;
        std::string seg = urlDecode(parts[i], false);
        if (seg == ".") continue;
        if (seg == ".." || seg.find('/') != std::string::npos || seg.find('\\') != std::string::npos ||
            seg.find('\0') != std::string::npos) {
            return false;
        }
        if (isInvalidFileName(seg)) return false;
        p /= pathFromUtf8(seg);
    }
    out.path = withLongPathPrefix(p);
    out.root = root;
    return true;
}

bool FileService::isStorageRoot(const fs::path& p) {
    fs::path n = p.lexically_normal();
    for (const auto& r : roots(false)) {
        if (pathsEqual(n, r.path.lexically_normal())) return true;
        // the same location reached with/without a trailing separator
        if (pathsEqual(n.parent_path() / n.filename(), r.path.lexically_normal().parent_path() / r.path.lexically_normal().filename())) {
            if (!n.filename().empty()) return true;
        }
    }
    return false;
}

fs::path FileService::uniquePath(const fs::path& wanted) const {
    std::error_code ec;
    if (!fs::exists(wanted, ec)) return wanted;
    std::string name = pathToUtf8(wanted.filename());
    std::string stem = stemOf(name);
    std::string ext = name.size() > stem.size() ? name.substr(stem.size()) : std::string();
    fs::path parent = wanted.parent_path();
    for (int i = 1; i < 10000; i++) {
        fs::path cand = parent / pathFromUtf8(stem + "_(" + std::to_string(i) + ")" + ext);
        if (!fs::exists(cand, ec)) return cand;
    }
    return wanted;
}

bool FileService::authorized(const HttpRequest& req) const {
    if (opts_.password.empty()) return true;
    std::string h = req.header("authorization");
    if (!startsWithNoCase(h, "Basic ")) return false;
    std::string decoded = base64Decode(h.substr(6));
    size_t colon = decoded.find(':');
    std::string given = colon == std::string::npos ? std::string() : decoded.substr(colon + 1);
    return constantTimeEqual(given, opts_.password);
}

std::string FileService::describe(const HttpRequest& req) const {
    std::string route = req.uri.substr(0, req.uri.find('?'));
    Query q = parseQuery(req.uri);
    auto it = q.find("path");
    if (it == q.end()) return route;
    std::string shown;
    size_t start = 0;
    const std::string& p = it->second;
    while (start <= p.size()) {
        size_t slash = p.find('/', start);
        shown += urlDecode(p.substr(start, slash == std::string::npos ? std::string::npos : slash - start), false);
        if (slash == std::string::npos) break;
        shown += "/";
        start = slash + 1;
    }
    return route + "  " + shown;
}

// ================================================================================================
// routing
// ================================================================================================

HttpResponse FileService::handle(HttpRequest& req) {
    if (req.method == "OPTIONS") return HttpResponse::text("204 No Content", "text/plain", "");
    if (!authorized(req)) {
        HttpResponse r = HttpResponse::text("401 Unauthorized", "text/plain; charset=utf-8", "Password required");
        r.set("WWW-Authenticate", "Basic realm=\"File Server\", charset=\"UTF-8\"");
        return r;
    }

    const std::string route = req.uri.substr(0, req.uri.find('?'));
    const bool isApi = route.compare(0, 5, "/api/") == 0;

    // CSRF protection: a page on another site cannot add this custom header without a CORS
    // pre-flight, and this server never approves one.
    if (isApi && !req.hasHeader("x-fs")) return jerr("Forbidden", "403 Forbidden");

    if (route != "/thumb" && route != "/preview" && route != "/api/clipboard" && route != "/api/about") {
        log(req.remoteAddr + "  " + req.method + " " + describe(req));
    }

    static const char* const mutating[] = {"/api/delete", "/api/mkdir", "/api/mkfile", "/api/rename", "/api/cut",
                                           "/api/paste",  "/api/upload", "/api/save",  "/api/zip",    "/api/unzip"};
    if (opts_.readOnly) {
        for (const char* m : mutating) {
            if (route == m) return jerr("This server is in read-only mode", "403 Forbidden");
        }
    }

    Query q = parseQuery(req.uri);
    try {
        if (route == "/" || route == "/index.html") return serveHtml();
        if (route == "/api/about") return apiAbout();
        if (route == "/api/list") return apiList(q);
        if (route == "/api/search") return apiSearch(q);
        if (route == "/api/delete") return apiDelete(req);
        if (route == "/api/mkdir") return apiMkdir(q);
        if (route == "/api/mkfile") return apiMkfile(req, q);
        if (route == "/api/save") return apiSave(req, q);
        if (route == "/api/rename") return apiRename(q);
        if (route == "/api/copy") return apiCopy(req, false);
        if (route == "/api/cut") return apiCopy(req, true);
        if (route == "/api/paste") return apiPaste(req, q);
        if (route == "/api/clipboard") return apiClipboard(req);
        if (route == "/api/clear-clipboard") {
            std::lock_guard<std::mutex> lock(clipMu_);
            clipboards_.erase(req.remoteAddr);
            return jok();
        }
        if (route == "/api/upload") return apiUpload(req, q);
        if (route == "/api/info") return apiInfo(q);
        if (route == "/api/read") return apiRead(q);
        if (route == "/api/zip") return apiZip(req, q);
        if (route == "/api/unzip") return apiUnzip(q);
        if (route == "/download") return serveDownload(req, q);
        if (route == "/preview") return servePreview(req, q);
        if (route == "/thumb") return serveThumb(q);
        if (isApi) return jerr("Unknown endpoint", "404 Not Found");
        return serveHtml();
    } catch (const std::exception& e) {
        log(std::string("Error: ") + e.what());
        return jerr(e.what(), "500 Internal Server Error");
    }
}

HttpResponse FileService::serveHtml() {
    HttpResponse r = HttpResponse::text("200 OK", "text/html; charset=utf-8", html_);
    r.set("Cache-Control", "no-cache");
    return r;
}

HttpResponse FileService::apiAbout() {
    JObj o;
    o.str("device", computerName())
        .str("user", currentUserName())
        .str("os", "windows")
        .boolean("auth", !opts_.password.empty())
        .boolean("readOnly", opts_.readOnly)
        .boolean("recycle", opts_.useRecycleBin);
    return jsonResp(o.done());
}

// ================================================================================================
// listing / search
// ================================================================================================

HttpResponse FileService::apiList(const Query& q) {
    std::string path = qget(q, "path", "/");
    while (path.size() > 1 && path.back() == '/') path.pop_back();
    if (path.empty()) path = "/";
    const std::string sortBy = qget(q, "sort", "name");
    const bool desc = qget(q, "order") == "desc";
    const bool showHidden = qget(q, "hidden") == "true";

    if (path == "/") {
        std::string out = "[";
        bool first = true;
        for (const auto& r : roots(true)) {
            if (!first) out += ",";
            first = false;
            JObj o;
            o.str("name", r.label)
                .str("path", "/" + urlEncode(r.key))
                .boolean("isDir", true)
                .boolean("isStorage", true)
                .str("kind", r.kind)
                .str("realPath", displayPath(r.path))
                .unum("size", 0)
                .str("modified", "")
                .unum("free", r.freeBytes)
                .unum("total", r.total);
            out += o.done();
        }
        out += "]";
        return jsonResp(out);
    }

    Resolved res;
    if (!resolve(path, res)) return jerr("Invalid path", "404 Not Found");
    std::error_code ec;
    if (!fs::is_directory(res.path, ec)) return jerr("Folder not found", "404 Not Found");

    std::vector<EntryInfo> dirs, files;
    fs::directory_iterator it(res.path, fs::directory_options::skip_permission_denied, ec);
    if (ec) return jerr("Cannot read this folder (permission denied)", "403 Forbidden");
    for (fs::directory_iterator end; it != end; it.increment(ec)) {
        if (ec) break;
        EntryInfo info;
        statEntry(*it, info);
        if (info.name.empty()) continue;
        if (!showHidden && isHiddenOrSystem(info.path, info.name)) continue;
        (info.isDir ? dirs : files).push_back(std::move(info));
    }

    auto nameCmp = [](const EntryInfo& a, const EntryInfo& b) {
        int c = naturalCompare(a.name, b.name);
        if (c != 0) return c;
        return a.name < b.name ? -1 : (a.name > b.name ? 1 : 0);
    };
    auto three = [](auto a, auto b) { return a < b ? -1 : (a > b ? 1 : 0); };

    std::sort(dirs.begin(), dirs.end(), [&](const EntryInfo& a, const EntryInfo& b) {
        int c = (sortBy == "date") ? three(a.mtime, b.mtime) : nameCmp(a, b);
        if (desc) c = -c;
        if (c == 0) c = nameCmp(a, b);
        return c < 0;
    });
    std::sort(files.begin(), files.end(), [&](const EntryInfo& a, const EntryInfo& b) {
        int c;
        if (sortBy == "size") c = three(a.size, b.size);
        else if (sortBy == "date") c = three(a.mtime, b.mtime);
        else if (sortBy == "type") c = a.ext.compare(b.ext);
        else c = nameCmp(a, b);
        if (desc) c = -c;
        if (c == 0) c = nameCmp(a, b);
        return c < 0;
    });

    std::string out = "[";
    bool first = true;
    auto emit = [&](const EntryInfo& e) {
        if (!first) out += ",";
        first = false;
        out += itemJson(e.name, path + "/" + urlEncode(e.name), e.isDir, e.size, e.mtime);
    };
    for (const auto& d : dirs) emit(d);
    for (const auto& f : files) emit(f);
    out += "]";
    return jsonResp(out);
}

namespace {
struct SearchCtx {
    std::string query;
    bool hidden = false;
    std::string results = "[";
    int count = 0;
    std::chrono::steady_clock::time_point deadline;
};

void searchDir(SearchCtx& c, const fs::path& dir, const std::string& vpath, const std::string& display, int depth) {
    if (depth > 12 || c.count >= 200 || std::chrono::steady_clock::now() > c.deadline) return;
    std::error_code ec;
    std::vector<EntryInfo> kids;
    for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
         it.increment(ec)) {
        EntryInfo info;
        statEntry(*it, info);
        kids.push_back(std::move(info));
    }
    for (const EntryInfo& k : kids) {
        if (c.count >= 200 || std::chrono::steady_clock::now() > c.deadline) return;
        if (k.name.empty()) continue;
        if (!c.hidden && isHiddenOrSystem(k.path, k.name)) continue;
        std::string childV = vpath + "/" + urlEncode(k.name);
        if (containsNoCase(k.name, c.query)) {
            std::string item = itemJson(k.name, childV, k.isDir, k.size, k.mtime);
            item.pop_back();  // reopen the object to append "location"
            item += ",\"location\":" + jsonQuote(display) + "}";
            if (c.count > 0) c.results += ",";
            c.results += item;
            c.count++;
        }
        if (k.isDir && !isLinkLike(k.path)) searchDir(c, k.path, childV, display + "/" + k.name, depth + 1);
    }
}
}  // namespace

HttpResponse FileService::apiSearch(const Query& q) {
    std::string base = qget(q, "path", "/");
    while (base.size() > 1 && base.back() == '/') base.pop_back();
    if (base.empty()) base = "/";
    SearchCtx c;
    c.query = qget(q, "q");
    c.hidden = qget(q, "hidden") == "true";
    if (c.query.size() < 2) return jsonResp("[]");
    c.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);

    if (base == "/") {
        for (const auto& r : roots(false)) {
            // the user folder is part of the drive it lives on; searching it twice only adds duplicates
            if (r.kind == "user") continue;
            searchDir(c, r.path, "/" + urlEncode(r.key), r.key, 0);
        }
        // when no drives are shared (user folder only) search that instead
        if (c.count == 0) {
            for (const auto& r : roots(false)) {
                if (r.kind == "user") searchDir(c, r.path, "/" + urlEncode(r.key), r.key, 0);
            }
        }
    } else {
        Resolved res;
        if (!resolve(base, res)) return jerr("Invalid path", "404 Not Found");
        std::string display;
        size_t start = 0;
        std::string tb = base;
        while (!tb.empty() && tb.front() == '/') tb.erase(0, 1);
        while (start <= tb.size()) {
            size_t slash = tb.find('/', start);
            display += urlDecode(tb.substr(start, slash == std::string::npos ? std::string::npos : slash - start), false);
            if (slash == std::string::npos) break;
            display += "/";
            start = slash + 1;
        }
        searchDir(c, res.path, base, display, 0);
    }
    return jsonResp(c.results + "]");
}

// ================================================================================================
// file operations
// ================================================================================================

HttpResponse FileService::apiDelete(HttpRequest& req) {
    int ok = 0, fail = 0;
    for (const std::string& p : parseJsonStringArray(req.body)) {
        Resolved res;
        std::error_code ec;
        if (!resolve(p, res) || !fs::exists(fs::symlink_status(res.path, ec)) || isStorageRoot(res.path)) {
            fail++;
            continue;
        }
        bool done = false;
        if (opts_.useRecycleBin) done = moveToRecycleBin(res.path);
        if (!done) done = removeTree(res.path);
        (done ? ok : fail)++;
    }
    if (ok == 0 && fail > 0) return jerr("Could not delete (not found / protected / in use / permission denied)");
    return jsonResp(JObj().boolean("success", true).num("deleted", ok).num("failed", fail).done());
}

HttpResponse FileService::apiMkdir(const Query& q) {
    if (!qhas(q, "path")) return jerr("No path");
    Resolved res;
    if (!resolve(qget(q, "path"), res)) return jerr("Invalid path");
    std::error_code ec;
    if (fs::exists(res.path, ec)) return jerr("Already exists");
    if (fs::create_directories(res.path, ec) && !ec) return jok();
    return jerr("Could not create folder");
}

HttpResponse FileService::apiMkfile(HttpRequest& req, const Query& q) {
    if (!qhas(q, "path")) return jerr("No path");
    Resolved res;
    if (!resolve(qget(q, "path"), res)) return jerr("Invalid path");
    std::error_code ec;
    if (fs::exists(res.path, ec)) return jerr("A file with this name already exists");
    std::ofstream out(res.path, std::ios::binary | std::ios::trunc);
    if (!out) return jerr("Could not create file");
    out.write(req.body.data(), static_cast<std::streamsize>(req.body.size()));
    out.close();
    if (!out) return jerr("Could not write file");
    return jok();
}

HttpResponse FileService::apiSave(HttpRequest& req, const Query& q) {
    if (!qhas(q, "path")) return jerr("No path");
    Resolved res;
    if (!resolve(qget(q, "path"), res)) return jerr("Invalid path");
    std::error_code ec;
    if (!fs::is_regular_file(res.path, ec)) return jerr("File not found", "404 Not Found");
    // Without Content-Length we cannot tell "empty file" from "body was not received".
    if (!req.hasHeader("content-length")) return jerr("Content-Length required", "411 Length Required");
    std::ofstream out(res.path, std::ios::binary | std::ios::trunc);
    if (!out) return jerr("Cannot write this file (read-only or in use)");
    out.write(req.body.data(), static_cast<std::streamsize>(req.body.size()));
    out.close();
    if (!out) return jerr("Save failed");
    return jok();
}

HttpResponse FileService::apiRename(const Query& q) {
    if (!qhas(q, "path")) return jerr("No path");
    if (!qhas(q, "name")) return jerr("No name");
    std::string newName = qget(q, "name");
    size_t a = newName.find_first_not_of(' ');
    size_t b = newName.find_last_not_of(' ');
    newName = a == std::string::npos ? std::string() : newName.substr(a, b - a + 1);

    Resolved res;
    if (!resolve(qget(q, "path"), res)) return jerr("Invalid path");
    if (isStorageRoot(res.path)) return jerr("Cannot rename a drive or the user folder");
    if (newName.empty() || newName == "." || newName == ".." || newName.find('/') != std::string::npos ||
        newName.find('\\') != std::string::npos || newName.size() > 255 || isInvalidFileName(newName)) {
        return jerr("Invalid name");
    }
    fs::path target = res.path.parent_path() / pathFromUtf8(newName);
    std::error_code ec;
    if (fs::exists(target, ec)) {
        if (pathToUtf8(res.path.filename()) == newName) return jok();  // nothing to do
        // A case-only change ("a.txt" -> "A.txt") refers to the same file on Windows and is allowed.
        if (!fs::equivalent(res.path, target, ec)) return jerr("A file named \"" + newName + "\" already exists");
    }
    ec.clear();
    fs::rename(res.path, target, ec);
    return ec ? jerr("Rename failed: " + ec.message()) : jok();
}

HttpResponse FileService::apiCopy(HttpRequest& req, bool cut) {
    Clip clip;
    clip.cut = cut;
    for (const std::string& p : parseJsonStringArray(req.body)) {
        Resolved res;
        if (resolve(p, res) && !isStorageRoot(res.path)) clip.paths.push_back(p);
    }
    if (clip.paths.empty()) return jerr("Nothing to copy");
    size_t n = clip.paths.size();
    {
        std::lock_guard<std::mutex> lock(clipMu_);
        clipboards_[req.remoteAddr] = std::move(clip);
    }
    return jsonResp(JObj().boolean("success", true).num("count", static_cast<int64_t>(n)).boolean("cut", cut).done());
}

HttpResponse FileService::apiClipboard(HttpRequest& req) {
    std::lock_guard<std::mutex> lock(clipMu_);
    auto it = clipboards_.find(req.remoteAddr);
    JObj o;
    if (it == clipboards_.end()) {
        o.boolean("hasData", false);
    } else {
        o.boolean("hasData", true).num("count", static_cast<int64_t>(it->second.paths.size())).boolean("cut", it->second.cut);
    }
    return jsonResp(o.done());
}

HttpResponse FileService::apiPaste(HttpRequest& req, const Query& q) {
    if (!qhas(q, "path")) return jerr("No path");
    Clip clip;
    {
        std::lock_guard<std::mutex> lock(clipMu_);
        auto it = clipboards_.find(req.remoteAddr);
        if (it == clipboards_.end()) return jerr("Clipboard is empty");
        clip = it->second;
    }
    Resolved dest;
    if (!resolve(qget(q, "path"), dest)) return jerr("Invalid destination");
    std::error_code ec;
    if (!fs::is_directory(dest.path, ec)) return jerr("Destination is not a folder");

    int ok = 0, skipped = 0;
    for (const std::string& src : clip.paths) {
        Resolved s;
        if (!resolve(src, s) || !fs::exists(s.path, ec)) { skipped++; continue; }
        // never copy a folder into itself
        if (fs::is_directory(s.path, ec) && pathIsInside(dest.path, s.path)) { skipped++; continue; }
        // moving into the folder it is already in is a no-op
        if (clip.cut && pathsEqual(s.path.parent_path(), dest.path)) { ok++; continue; }
        fs::path target = uniquePath(dest.path / s.path.filename());
        bool done = false;
        if (clip.cut) {
            ec.clear();
            fs::rename(s.path, target, ec);
            if (!ec) {
                done = true;
            } else if (copyTree(s.path, target)) {  // e.g. moving to another drive
                removeTree(s.path);
                done = true;
            }
        } else {
            done = copyTree(s.path, target);
        }
        if (done) ok++;
        else { skipped++; log("Paste failed: " + pathToUtf8(s.path.filename())); }
    }
    if (clip.cut) {
        std::lock_guard<std::mutex> lock(clipMu_);
        clipboards_.erase(req.remoteAddr);
    }
    return jsonResp(JObj().boolean("success", true).num("pasted", ok).num("skipped", skipped).done());
}

// ================================================================================================
// info / read
// ================================================================================================

HttpResponse FileService::apiInfo(const Query& q) {
    if (!qhas(q, "path")) return jerr("No path");
    Resolved res;
    if (!resolve(qget(q, "path"), res)) return jerr("Invalid path");
    std::error_code ec;
    if (!fs::exists(res.path, ec)) return jerr("Not found", "404 Not Found");

    const bool isDir = fs::is_directory(res.path, ec);
    ec.clear();
    auto t = fs::last_write_time(res.path, ec);
    JObj o;
    o.str("name", pathToUtf8(res.path.filename()))
        .str("path", displayPath(res.path))
        .boolean("isDir", isDir)
        .str("modified", ec ? std::string() : formatLocalTime(fileTimeToUnixMs(t)))
        .boolean("readable", true)
        .boolean("writable", !isReadOnlyFile(res.path) && !opts_.readOnly);

    if (!isDir) {
        uint64_t size = fs::file_size(res.path, ec);
        o.unum("size", ec ? 0 : size);
        o.str("mime", mimeFor(pathToUtf8(res.path.filename())));
        if (!ec && size < 50ull * 1024 * 1024) {
            std::ifstream in(res.path, std::ios::binary);
            if (in) {
                Md5 md5;
                std::vector<char> buf(64 * 1024);
                while (in) {
                    in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
                    std::streamsize got = in.gcount();
                    if (got > 0) md5.update(buf.data(), static_cast<size_t>(got));
                }
                o.str("md5", md5.finishHex());
            }
        }
    } else {
        bool truncated = false;
        uint64_t size = dirSize(res.path, std::chrono::steady_clock::now() + std::chrono::seconds(4), truncated, 0);
        o.unum("size", size).boolean("approx", truncated);
        int files = 0, dirs = 0;
        ec.clear();
        for (fs::directory_iterator it(res.path, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
             it.increment(ec)) {
            std::error_code e2;
            if (it->is_directory(e2)) dirs++;
            else files++;
        }
        o.num("files", files).num("dirs", dirs);
    }
    return jsonResp(o.done());
}

HttpResponse FileService::apiRead(const Query& q) {
    if (!qhas(q, "path")) return jerr("No path");
    Resolved res;
    if (!resolve(qget(q, "path"), res)) return jerr("Invalid path");
    std::error_code ec;
    if (!fs::is_regular_file(res.path, ec)) return jerr("Not found", "404 Not Found");
    uint64_t size = fs::file_size(res.path, ec);
    if (size > 5ull * 1024 * 1024) return jerr("File too large to preview/edit (max 5MB)", "413 Payload Too Large");
    std::ifstream in(res.path, std::ios::binary);
    if (!in) return jerr("Cannot read this file (in use or protected)", "403 Forbidden");
    std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (!isValidUtf8(content)) {
        return jerr("This file is not UTF-8 text, so it cannot be edited safely. Download it instead.");
    }
    return jsonResp(JObj().boolean("success", true).str("content", content).done());
}

// ================================================================================================
// zip / unzip
// ================================================================================================

HttpResponse FileService::apiZip(HttpRequest& req, const Query& q) {
    if (!qhas(q, "dest")) return jerr("No destination");
    Resolved dest;
    if (!resolve(qget(q, "dest"), dest)) return jerr("Invalid destination");
    fs::path destFile = dest.path;
    if (!endsWithNoCase(pathToUtf8(destFile.filename()), ".zip")) {
        destFile = destFile.parent_path() / pathFromUtf8(pathToUtf8(destFile.filename()) + ".zip");
    }
    destFile = uniquePath(destFile);

    std::vector<fs::path> sources;
    for (const std::string& p : parseJsonStringArray(req.body)) {
        Resolved r;
        std::error_code ec;
        if (resolve(p, r) && fs::exists(r.path, ec) && !isStorageRoot(r.path)) sources.push_back(r.path);
    }
    if (sources.empty()) return jerr("Nothing to zip");

    std::ofstream out(destFile, std::ios::binary | std::ios::trunc);
    if (!out) return jerr("Cannot create the ZIP file here");
    ZipStreamWriter zw([&out](const char* d, size_t n) {
        out.write(d, static_cast<std::streamsize>(n));
        return static_cast<bool>(out);
    });
    bool ok = true;
    for (const fs::path& s : sources) {
        if (!addTreeToZip(zw, s, pathToUtf8(s.filename()), &destFile, 0)) { ok = false; break; }
    }
    ok = ok && zw.finish();
    out.close();
    if (!ok || !out) {
        std::error_code ec;
        fs::remove(destFile, ec);
        return jerr("Zip failed (disk full or write error)");
    }
    return jsonResp(JObj().boolean("success", true).str("name", pathToUtf8(destFile.filename())).done());
}

HttpResponse FileService::apiUnzip(const Query& q) {
    if (!qhas(q, "path")) return jerr("No path");
    if (!qhas(q, "dest")) return jerr("No destination");
    Resolved zip, parent;
    if (!resolve(qget(q, "path"), zip)) return jerr("Invalid zip");
    if (!resolve(qget(q, "dest"), parent)) return jerr("Invalid destination");
    std::error_code ec;
    if (!fs::is_regular_file(zip.path, ec)) return jerr("Zip not found", "404 Not Found");

    // Extract into a new folder named after the archive, never over existing files.
    std::string stem = stemOf(pathToUtf8(zip.path.filename()));
    if (stem.empty()) stem = "extracted";
    fs::path destDir = uniquePath(parent.path / pathFromUtf8(stem));
    UnzipResult r = zipExtractAll(zip.path, destDir);
    if (r.extracted == 0 && (r.failed > 0 || !r.error.empty())) {
        fs::remove_all(destDir, ec);
        return jerr(r.error.empty() ? "Extraction failed" : r.error);
    }
    return jsonResp(JObj()
                        .boolean("success", true)
                        .str("folder", pathToUtf8(destDir.filename()))
                        .num("extracted", r.extracted)
                        .num("failed", r.failed)
                        .done());
}

// ================================================================================================
// download / preview / thumbnails
// ================================================================================================

namespace {
class FileSource : public ByteSource {
public:
    FileSource(const fs::path& p, uint64_t start, uint64_t count) : in_(p, std::ios::binary), remaining_(count) {
        if (in_ && start > 0) in_.seekg(static_cast<std::streamoff>(start), std::ios::beg);
    }
    bool ok() const { return static_cast<bool>(in_); }
    int64_t read(char* buf, size_t n) override {
        if (remaining_ == 0) return 0;
        size_t want = static_cast<size_t>(std::min<uint64_t>(n, remaining_));
        in_.read(buf, static_cast<std::streamsize>(want));
        std::streamsize got = in_.gcount();
        if (got <= 0) return -1;  // file shrank while sending
        remaining_ -= static_cast<uint64_t>(got);
        return got;
    }

private:
    std::ifstream in_;
    uint64_t remaining_;
};
}  // namespace

HttpResponse FileService::serveFile(HttpRequest& req, const fs::path& f, bool download) {
    std::error_code ec;
    uint64_t len = fs::file_size(f, ec);
    if (ec) return jerr("Cannot read this file", "403 Forbidden");
    const std::string name = pathToUtf8(f.filename());
    const std::string mime = mimeFor(name);

    uint64_t start = 0, end = len == 0 ? 0 : len - 1;
    bool partial = false;
    std::string range = req.header("range");
    if (!range.empty() && len > 0 && startsWithNoCase(range, "bytes=")) {
        std::string spec = range.substr(6);
        spec = spec.substr(0, spec.find(','));
        size_t dash = spec.find('-');
        if (dash != std::string::npos) {
            std::string a = spec.substr(0, dash), b = spec.substr(dash + 1);
            auto trim = [](std::string s) {
                size_t x = s.find_first_not_of(' ');
                size_t y = s.find_last_not_of(' ');
                return x == std::string::npos ? std::string() : s.substr(x, y - x + 1);
            };
            a = trim(a);
            b = trim(b);
            auto isNum = [](const std::string& s) {
                return !s.empty() && s.find_first_not_of("0123456789") == std::string::npos && s.size() < 19;
            };
            if (a.empty() && isNum(b)) {
                uint64_t n = std::stoull(b);
                start = n >= len ? 0 : len - n;
                end = len - 1;
                partial = true;
            } else if (isNum(a) && (b.empty() || isNum(b))) {
                start = std::stoull(a);
                end = b.empty() ? len - 1 : std::min<uint64_t>(std::stoull(b), len - 1);
                partial = true;
            }
            if (partial && (start > end || start >= len)) {
                HttpResponse r = HttpResponse::text("416 Range Not Satisfiable", "text/plain", "");
                r.set("Content-Range", "bytes */" + std::to_string(len));
                return r;
            }
        }
    }

    uint64_t count = len == 0 ? 0 : end - start + 1;
    auto src = std::make_unique<FileSource>(f, start, count);
    if (!src->ok()) return jerr("Cannot open this file (it may be in use or protected)", "403 Forbidden");

    HttpResponse r;
    r.status = partial ? "206 Partial Content" : "200 OK";
    r.contentType = contentTypeFor(mime);
    r.source = std::move(src);
    r.hasSourceLength = true;
    r.sourceLength = count;
    r.set("Accept-Ranges", "bytes");
    if (partial) r.set("Content-Range", "bytes " + std::to_string(start) + "-" + std::to_string(end) + "/" + std::to_string(len));
    if (download) {
        r.set("Content-Disposition", contentDisposition("attachment", name));
    } else if (mime == "text/html" || mime == "image/svg+xml" || mime.find("xml") != std::string::npos) {
        // stored HTML/SVG must never run scripts with access to this server's origin
        r.set("Content-Security-Policy", "sandbox");
    }
    return r;
}

HttpResponse FileService::serveFolderZip(const fs::path& dir) {
    HttpResponse r;
    r.contentType = "application/zip";
    std::string name = pathToUtf8(dir.filename());
    if (name.empty()) name = "folder";
    r.set("Content-Disposition", contentDisposition("attachment", name + ".zip"));
    r.producer = [dir, name](const WriteFn& write) {
        ZipStreamWriter zw(write);
        if (!addTreeToZip(zw, dir, name, nullptr, 0)) return false;
        return zw.finish();
    };
    return r;
}

HttpResponse FileService::serveDownload(HttpRequest& req, const Query& q) {
    if (!qhas(q, "path")) return jerr("No path");
    Resolved res;
    if (!resolve(qget(q, "path"), res)) return jerr("Invalid path", "404 Not Found");
    std::error_code ec;
    if (!fs::exists(res.path, ec)) return jerr("Not found", "404 Not Found");
    if (fs::is_directory(res.path, ec)) return serveFolderZip(res.path);
    return serveFile(req, res.path, true);
}

HttpResponse FileService::servePreview(HttpRequest& req, const Query& q) {
    if (!qhas(q, "path")) return jerr("No path");
    Resolved res;
    if (!resolve(qget(q, "path"), res)) return jerr("Invalid path", "404 Not Found");
    std::error_code ec;
    if (!fs::is_regular_file(res.path, ec)) return jerr("Not found", "404 Not Found");
    return serveFile(req, res.path, false);
}

HttpResponse FileService::serveThumb(const Query& q) {
    if (!qhas(q, "path")) return jerr("No path");
    Resolved res;
    if (!resolve(qget(q, "path"), res)) return jerr("Invalid path", "404 Not Found");
    std::error_code ec;
    if (!fs::is_regular_file(res.path, ec) || mimeFor(pathToUtf8(res.path.filename())).compare(0, 6, "image/") != 0) {
        return jerr("Not an image", "404 Not Found");
    }
    if (!thumb_) return jerr("Thumbnails are not available", "404 Not Found");
    uint64_t size = fs::file_size(res.path, ec);
    if (ec || size > 100ull * 1024 * 1024) return jerr("Image too large", "413 Payload Too Large");
    std::string jpeg;
    if (!thumb_(res.path, jpeg) || jpeg.empty()) return jerr("Cannot decode", "415 Unsupported Media Type");
    HttpResponse r = HttpResponse::text("200 OK", "image/jpeg", std::move(jpeg));
    r.set("Cache-Control", "private, max-age=600");
    return r;
}

// ================================================================================================
// upload (direct streaming, nothing is buffered in memory or in temp files)
// ================================================================================================

HttpResponse FileService::apiUpload(HttpRequest& req, const Query& q) {
    if (!qhas(q, "path")) return jerr("No destination");
    Resolved dest;
    if (!resolve(qget(q, "path"), dest)) return jerr("Invalid destination folder");
    std::error_code ec;
    if (!fs::exists(dest.path, ec)) {
        fs::create_directories(dest.path, ec);
        if (ec) return jerr("Cannot create folder");
    }
    if (!fs::is_directory(dest.path, ec)) return jerr("Destination is not a folder");

    const std::string contentType = req.header("content-type");
    if (!containsNoCase(contentType, "multipart/form-data")) return jerr("Expected multipart/form-data");
    const std::string boundaryName = extractBoundary(contentType);
    if (boundaryName.empty()) return jerr("No multipart boundary");
    if (!req.stream) return jerr("No data received");

    const std::string boundary = "--" + boundaryName;
    PushbackReader in(*req.stream);
    std::vector<char> buf(kUploadBuf);
    std::vector<std::string> uploaded, errors;

    try {
        skipToBoundary(in, boundary);
        std::string line;
        while (true) {
            if (!readLine(in, line) || line.compare(0, 2, "--") == 0) break;

            std::string headers;
            while (true) {
                if (!readLine(in, line) || line.empty()) break;
                headers += line + "\r\n";
            }
            std::string filename = extractFilename(headers);
            if (filename.empty()) {
                skipToBoundary(in, boundary);
                continue;
            }
            std::string safe = sanitizeFilename(filename);
            if (safe.empty()) {
                errors.push_back(filename + ": invalid file name");
                skipToBoundary(in, boundary);
                continue;
            }

            fs::path target = uniquePath(dest.path / pathFromUtf8(safe));
            std::ofstream out(target, std::ios::binary | std::ios::trunc);
            if (!out) {
                errors.push_back(filename + ": cannot create file here");
                skipToBoundary(in, boundary);
                continue;
            }
            try {
                streamToBoundary(in, out, boundary, buf);
                out.close();
                if (!out) throw std::runtime_error("Disk write failed");
                uploaded.push_back(pathToUtf8(target.filename()));
                log("Uploaded: " + pathToUtf8(target.filename()));
            } catch (const std::exception& e) {
                out.close();
                std::error_code e2;
                fs::remove(target, e2);
                errors.push_back(filename + ": " + e.what());
                log("Error saving " + filename + ": " + e.what());
                if (std::string(e.what()) == "Upload interrupted") throw;
                skipToBoundary(in, boundary);
            }
        }
    } catch (const std::exception& e) {
        log(std::string("Upload error: ") + e.what());
        return jerr(std::string("Upload failed: ") + e.what(), "500 Internal Server Error");
    }

    std::string files = "[", errs = "[";
    for (size_t i = 0; i < uploaded.size(); i++) files += (i ? "," : "") + jsonQuote(uploaded[i]);
    for (size_t i = 0; i < errors.size(); i++) errs += (i ? "," : "") + jsonQuote(errors[i]);
    JObj o;
    o.boolean("success", errors.empty() || !uploaded.empty())
        .num("uploaded", static_cast<int64_t>(uploaded.size()))
        .num("failed", static_cast<int64_t>(errors.size()))
        .raw("files", files + "]")
        .raw("errors", errs + "]");
    return jsonResp(o.done());
}

}  // namespace fsrv
