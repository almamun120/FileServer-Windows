#include "http.h"

#include <algorithm>
#include <chrono>
#include <cerrno>
#include <cstdio>
#include <cstring>

#include "util.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using sock_t = SOCKET;
static const sock_t kBadSock = INVALID_SOCKET;
static inline void closeSock(sock_t s) { closesocket(s); }
static inline int lastSockError() { return WSAGetLastError(); }
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
using sock_t = int;
static const sock_t kBadSock = -1;
static inline void closeSock(sock_t s) { ::close(s); }
static inline int lastSockError() { return errno; }
#endif

namespace fsrv {

namespace {

constexpr size_t kMaxLine = 16 * 1024;
constexpr size_t kMaxHeaders = 100;
constexpr size_t kMaxHeaderBytes = 64 * 1024;
constexpr uint64_t kMaxInMemoryBody = 50ull * 1024 * 1024;
constexpr size_t kMaxConnections = 512;
constexpr int kHeaderTimeoutMs = 30 * 1000;
constexpr int kBodyTimeoutMs = 30 * 60 * 1000;
constexpr int kSendTimeoutMs = 10 * 60 * 1000;

inline sock_t toSock(uintptr_t v) { return static_cast<sock_t>(v); }
inline uintptr_t fromSock(sock_t s) { return static_cast<uintptr_t>(s); }

void ensureSocketsReady() {
#ifdef _WIN32
    static const bool ok = [] {
        WSADATA d;
        return WSAStartup(MAKEWORD(2, 2), &d) == 0;
    }();
    (void)ok;
#endif
}

void setTimeouts(sock_t s, int recvMs, int sendMs) {
#ifdef _WIN32
    DWORD r = static_cast<DWORD>(recvMs), w = static_cast<DWORD>(sendMs);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&r), sizeof(r));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&w), sizeof(w));
#else
    timeval r{recvMs / 1000, (recvMs % 1000) * 1000};
    timeval w{sendMs / 1000, (sendMs % 1000) * 1000};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &r, sizeof(r));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &w, sizeof(w));
#endif
}

bool sendAll(sock_t s, const char* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        size_t chunk = std::min<size_t>(len - sent, 1u << 20);
#ifdef _WIN32
        int n = send(s, data + sent, static_cast<int>(chunk), 0);
#else
        ssize_t n = send(s, data + sent, chunk, MSG_NOSIGNAL);
#endif
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

std::string remoteAddress(const sockaddr_storage& ss) {
    char host[NI_MAXHOST] = {0};
    if (getnameinfo(reinterpret_cast<const sockaddr*>(&ss), sizeof(ss), host, sizeof(host), nullptr, 0,
                    NI_NUMERICHOST) != 0) {
        return "?";
    }
    std::string a = host;
    if (a.compare(0, 7, "::ffff:") == 0) a = a.substr(7);  // IPv4-mapped IPv6
    return a;
}

/// Buffered reader over a socket.
class SocketReader : public ByteSource {
public:
    explicit SocketReader(sock_t s) : s_(s), buf_(64 * 1024) {}

    int64_t read(char* out, size_t n) override {
        if (n == 0) return 0;
        if (pos_ < end_) {
            size_t k = std::min(n, end_ - pos_);
            std::memcpy(out, buf_.data() + pos_, k);
            pos_ += k;
            return static_cast<int64_t>(k);
        }
        if (n >= buf_.size()) return recvRaw(out, n);
        int64_t got = recvRaw(buf_.data(), buf_.size());
        if (got <= 0) return got;
        pos_ = 0;
        end_ = static_cast<size_t>(got);
        size_t k = std::min(n, end_);
        std::memcpy(out, buf_.data(), k);
        pos_ = k;
        return static_cast<int64_t>(k);
    }

    /// Reads up to CRLF/LF. Returns false on EOF-before-data, error or an over-long line.
    bool readLine(std::string& line, size_t maxLen) {
        line.clear();
        while (true) {
            if (pos_ >= end_) {
                int64_t got = recvRaw(buf_.data(), buf_.size());
                if (got <= 0) return !line.empty() && got == 0 ? true : false;
                pos_ = 0;
                end_ = static_cast<size_t>(got);
            }
            while (pos_ < end_) {
                char c = buf_[pos_++];
                if (c == '\n') {
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    return true;
                }
                line.push_back(c);
                if (line.size() > maxLen) return false;
            }
        }
    }

private:
    int64_t recvRaw(char* out, size_t n) {
#ifdef _WIN32
        int r = recv(s_, out, static_cast<int>(std::min<size_t>(n, 1u << 20)), 0);
#else
        ssize_t r = recv(s_, out, std::min<size_t>(n, 1u << 20), 0);
#endif
        return r < 0 ? -1 : static_cast<int64_t>(r);
    }

    sock_t s_;
    std::vector<char> buf_;
    size_t pos_ = 0, end_ = 0;
};

/// Limits reads to Content-Length so the next request's bytes are never consumed.
class LimitedReader : public ByteSource {
public:
    LimitedReader(ByteSource& src, uint64_t remaining) : src_(src), remaining_(remaining) {}
    int64_t read(char* buf, size_t n) override {
        if (remaining_ == 0) return 0;
        size_t want = static_cast<size_t>(std::min<uint64_t>(n, remaining_));
        int64_t got = src_.read(buf, want);
        if (got > 0) remaining_ -= static_cast<uint64_t>(got);
        return got;
    }
    void drain() {
        std::vector<char> tmp(64 * 1024);
        while (remaining_ > 0) {
            if (read(tmp.data(), tmp.size()) <= 0) break;
        }
    }

private:
    ByteSource& src_;
    uint64_t remaining_;
};

/// Chunked transfer-encoding writer used for responses of unknown length.
class ChunkedWriter {
public:
    explicit ChunkedWriter(sock_t s) : s_(s) { buf_.reserve(80 * 1024); }
    bool write(const char* d, size_t n) {
        if (failed_) return false;
        buf_.append(d, n);
        if (buf_.size() >= 64 * 1024) return flush();
        return true;
    }
    bool flush() {
        if (failed_) return false;
        if (buf_.empty()) return true;
        char head[32];
        int hl = std::snprintf(head, sizeof(head), "%zx\r\n", buf_.size());
        buf_.insert(0, head, static_cast<size_t>(hl));
        buf_.append("\r\n");
        failed_ = !sendAll(s_, buf_.data(), buf_.size());
        buf_.clear();
        return !failed_;
    }
    bool finish() {
        if (!flush()) return false;
        static const char kEnd[] = "0\r\n\r\n";
        failed_ = !sendAll(s_, kEnd, sizeof(kEnd) - 1);
        return !failed_;
    }

private:
    sock_t s_;
    std::string buf_;
    bool failed_ = false;
};

std::string jsonError(const std::string& msg) { return "{\"error\":" + jsonQuote(msg) + "}"; }

void sendResponse(sock_t s, HttpResponse& resp, bool headOnly) {
    const bool noBodyStatus = resp.status.compare(0, 3, "204") == 0 || resp.status.compare(0, 3, "304") == 0;
    const bool chunked = !noBodyStatus && ((resp.source && !resp.hasSourceLength) || (!resp.source && resp.producer));

    std::string head = "HTTP/1.1 " + resp.status + "\r\n";
    auto add = [&head](const std::string& k, const std::string& v) {
        std::string clean = v;
        for (char& c : clean) {
            if (c == '\r' || c == '\n') c = ' ';  // never allow header injection through file names
        }
        head += k + ": " + clean + "\r\n";
    };
    if (!resp.contentType.empty()) add("Content-Type", resp.contentType);
    for (const auto& h : resp.headers) add(h.first, h.second);
    add("Connection", "close");
    add("X-Content-Type-Options", "nosniff");
    if (!noBodyStatus) {
        if (chunked) {
            add("Transfer-Encoding", "chunked");
        } else if (resp.source) {
            add("Content-Length", std::to_string(resp.sourceLength));
        } else {
            add("Content-Length", std::to_string(resp.body.size()));
        }
    }
    head += "\r\n";
    if (!sendAll(s, head.data(), head.size())) return;
    if (headOnly || noBodyStatus) return;

    if (resp.source) {
        std::vector<char> buf(256 * 1024);
        uint64_t sent = 0;
        if (chunked) {
            ChunkedWriter cw(s);
            while (true) {
                int64_t n = resp.source->read(buf.data(), buf.size());
                if (n < 0) return;
                if (n == 0) break;
                if (!cw.write(buf.data(), static_cast<size_t>(n))) return;
            }
            cw.finish();
        } else {
            while (sent < resp.sourceLength) {
                size_t want = static_cast<size_t>(std::min<uint64_t>(buf.size(), resp.sourceLength - sent));
                int64_t n = resp.source->read(buf.data(), want);
                if (n <= 0) return;  // source ended early: abort so the client sees a broken download
                if (!sendAll(s, buf.data(), static_cast<size_t>(n))) return;
                sent += static_cast<uint64_t>(n);
            }
        }
        return;
    }
    if (resp.producer) {
        ChunkedWriter cw(s);
        bool ok = resp.producer([&cw](const char* d, size_t n) { return cw.write(d, n); });
        if (ok) cw.finish();  // on failure the connection is dropped without the final chunk
        return;
    }
    if (!resp.body.empty()) sendAll(s, resp.body.data(), resp.body.size());
}

}  // namespace

// ================================================================================================
// HttpResponse
// ================================================================================================

void HttpResponse::set(const std::string& name, const std::string& value) {
    for (auto& h : headers) {
        if (h.first == name) {
            h.second = value;
            return;
        }
    }
    headers.emplace_back(name, value);
}

HttpResponse HttpResponse::text(const std::string& status, const std::string& contentType, std::string body) {
    HttpResponse r;
    r.status = status;
    r.contentType = contentType;
    r.body = std::move(body);
    return r;
}

// ================================================================================================
// HttpServer
// ================================================================================================

HttpServer::HttpServer(Handler handler, Logger logger) : handler_(std::move(handler)), logger_(std::move(logger)) {}

HttpServer::~HttpServer() { stop(); }

bool HttpServer::start(int port, std::string& error) {
    if (running_) return true;
    ensureSocketsReady();

    auto describe = [&](int err) {
        std::string p = std::to_string(port);
#ifdef _WIN32
        if (err == WSAEADDRINUSE) return "Port " + p + " is already in use by another program.";
        if (err == WSAEACCES) return "Port " + p + " is reserved or blocked by Windows. Try another port.";
#else
        if (err == EADDRINUSE) return "Port " + p + " is already in use by another program.";
        if (err == EACCES) return "Port " + p + " needs administrator rights. Use a port above 1024.";
#endif
        return "Cannot listen on port " + p + " (error " + std::to_string(err) + ").";
    };

    auto prepare = [&](int family, sock_t& out, int& err) -> bool {
        sock_t s = socket(family, SOCK_STREAM, IPPROTO_TCP);
        if (s == kBadSock) {
            err = lastSockError();
            return false;
        }
#ifdef _WIN32
        int one = 1;
        setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&one), sizeof(one));
#else
        int one = 1;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#endif
        int rc;
        if (family == AF_INET6) {
            int off = 0;
            setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&off), sizeof(off));
            sockaddr_in6 a6;
            std::memset(&a6, 0, sizeof(a6));
            a6.sin6_family = AF_INET6;
            a6.sin6_addr = in6addr_any;
            a6.sin6_port = htons(static_cast<uint16_t>(port));
            rc = bind(s, reinterpret_cast<sockaddr*>(&a6), sizeof(a6));
        } else {
            sockaddr_in a4;
            std::memset(&a4, 0, sizeof(a4));
            a4.sin_family = AF_INET;
            a4.sin_addr.s_addr = htonl(INADDR_ANY);
            a4.sin_port = htons(static_cast<uint16_t>(port));
            rc = bind(s, reinterpret_cast<sockaddr*>(&a4), sizeof(a4));
        }
        if (rc != 0 || listen(s, 128) != 0) {
            err = lastSockError();
            closeSock(s);
            return false;
        }
        out = s;
        return true;
    };

    sock_t s = kBadSock;
    int err = 0;
    if (!prepare(AF_INET6, s, err)) {  // dual-stack first so http://localhost:PORT works for IPv6 too
        if (!prepare(AF_INET, s, err)) {
            error = describe(err);
            return false;
        }
    }

    listenSock_ = fromSock(s);
    port_ = port;
    running_ = true;
    acceptThread_ = std::thread([this] { acceptLoop(); });
    return true;
}

void HttpServer::stop() {
    if (!running_.exchange(false)) return;
    if (acceptThread_.joinable()) acceptThread_.join();
    if (listenSock_ != static_cast<uintptr_t>(-1)) {
        closeSock(toSock(listenSock_));
        listenSock_ = static_cast<uintptr_t>(-1);
    }
    std::unique_lock<std::mutex> lock(mu_);
    for (uintptr_t c : active_) {
#ifdef _WIN32
        shutdown(toSock(c), SD_BOTH);
#else
        shutdown(toSock(c), SHUT_RDWR);
#endif
    }
    cv_.wait_for(lock, std::chrono::seconds(10), [this] { return active_.empty(); });
}

void HttpServer::acceptLoop() {
    sock_t ls = toSock(listenSock_);
    while (running_) {
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(ls, &rf);
        timeval tv{0, 300 * 1000};
#ifdef _WIN32
        int r = select(0, &rf, nullptr, nullptr, &tv);
#else
        int r = select(ls + 1, &rf, nullptr, nullptr, &tv);
#endif
        if (r <= 0) continue;

        sockaddr_storage ss;
        std::memset(&ss, 0, sizeof(ss));
        socklen_t len = sizeof(ss);
        sock_t c = accept(ls, reinterpret_cast<sockaddr*>(&ss), &len);
        if (c == kBadSock) continue;

        std::string remote = remoteAddress(ss);
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (!running_ || active_.size() >= kMaxConnections) {
                closeSock(c);
                continue;
            }
            active_.insert(fromSock(c));
        }
        try {
            std::thread([this, c, remote] {
                handleClient(fromSock(c), remote);
                {
                    std::lock_guard<std::mutex> lock(mu_);
                    active_.erase(fromSock(c));
                    cv_.notify_all();
                }
                closeSock(c);
            }).detach();
        } catch (...) {
            std::lock_guard<std::mutex> lock(mu_);
            active_.erase(fromSock(c));
            closeSock(c);
        }
    }
}

void HttpServer::handleClient(uintptr_t rawSock, const std::string& remote) {
    sock_t s = toSock(rawSock);
    try {
        setTimeouts(s, kHeaderTimeoutMs, kSendTimeoutMs);
        int one = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one));

        SocketReader in(s);
        std::string line;
        if (!in.readLine(line, kMaxLine) || line.empty()) return;

        HttpRequest req;
        req.remoteAddr = remote;
        {
            size_t a = line.find(' ');
            size_t b = a == std::string::npos ? a : line.find(' ', a + 1);
            if (a == std::string::npos) return;
            req.method = line.substr(0, a);
            req.uri = line.substr(a + 1, b == std::string::npos ? std::string::npos : b - a - 1);
            for (char& c : req.method) {
                if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
            }
            if (req.uri.empty() || req.uri[0] != '/') return;
        }

        size_t headerBytes = 0;
        size_t headerCount = 0;
        while (true) {
            if (!in.readLine(line, kMaxLine)) return;
            if (line.empty()) break;
            headerBytes += line.size();
            if (++headerCount > kMaxHeaders || headerBytes > kMaxHeaderBytes) return;
            size_t colon = line.find(':');
            if (colon == std::string::npos || colon == 0) continue;
            std::string name = toLowerAscii(line.substr(0, colon));
            size_t vs = colon + 1;
            while (vs < line.size() && (line[vs] == ' ' || line[vs] == '\t')) vs++;
            size_t ve = line.size();
            while (ve > vs && (line[ve - 1] == ' ' || line[ve - 1] == '\t')) ve--;
            req.headers[name] = line.substr(vs, ve - vs);
        }

        const bool headOnly = req.method == "HEAD";
        auto reply = [&](HttpResponse r) { sendResponse(s, r, headOnly); };

        if (containsNoCase(req.header("transfer-encoding"), "chunked")) {
            reply(HttpResponse::text("411 Length Required", "application/json", jsonError("Content-Length required")));
            return;
        }

        uint64_t contentLength = 0;
        {
            std::string cl = req.header("content-length");
            if (!cl.empty()) {
                char* endp = nullptr;
                unsigned long long v = std::strtoull(cl.c_str(), &endp, 10);
                if (endp == cl.c_str()) {
                    reply(HttpResponse::text("400 Bad Request", "application/json", jsonError("Bad Content-Length")));
                    return;
                }
                contentLength = v;
            }
        }
        req.contentLength = contentLength;
        const bool isMultipart = containsNoCase(req.header("content-type"), "multipart/form-data");

        setTimeouts(s, kBodyTimeoutMs, kSendTimeoutMs);
        if (contentLength > 0 && containsNoCase(req.header("expect"), "100-continue")) {
            static const char kCont[] = "HTTP/1.1 100 Continue\r\n\r\n";
            if (!sendAll(s, kCont, sizeof(kCont) - 1)) return;
        }

        auto serveSafely = [&](HttpRequest& r) -> HttpResponse {
            try {
                return handler_(r);
            } catch (const std::exception& e) {
                return HttpResponse::text("500 Internal Server Error", "application/json", jsonError(e.what()));
            } catch (...) {
                return HttpResponse::text("500 Internal Server Error", "application/json", jsonError("Unknown error"));
            }
        };

        if (contentLength > 0 && isMultipart) {
            LimitedReader limited(in, contentLength);
            req.stream = &limited;
            HttpResponse resp = serveSafely(req);
            limited.drain();
            reply(std::move(resp));
        } else if (contentLength > kMaxInMemoryBody) {
            reply(HttpResponse::text("413 Payload Too Large", "application/json", jsonError("Request body too large")));
        } else {
            if (contentLength > 0) {
                req.body.resize(static_cast<size_t>(contentLength));
                size_t got = 0;
                while (got < req.body.size()) {
                    int64_t n = in.read(&req.body[got], req.body.size() - got);
                    if (n <= 0) return;  // client went away mid-body
                    got += static_cast<size_t>(n);
                }
            }
            reply(serveSafely(req));
        }
    } catch (...) {
        // a broken connection must never take the server down
    }
}

}  // namespace fsrv
