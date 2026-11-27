// Minimal multi-threaded HTTP/1.1 server (one thread per connection, "Connection: close").
// Dependency-free: Winsock on Windows, BSD sockets elsewhere (used for testing on Linux).
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace fsrv {

/// Pull-style byte stream. read() returns the byte count, 0 at end of stream, < 0 on error.
class ByteSource {
public:
    virtual ~ByteSource() = default;
    virtual int64_t read(char* buf, size_t n) = 0;
};

using WriteFn = std::function<bool(const char*, size_t)>;

struct HttpRequest {
    std::string method;
    std::string uri;  // raw request target, still percent-encoded, including the query string
    std::map<std::string, std::string> headers;  // lower-case names
    std::string body;                            // small bodies (everything except multipart uploads)
    uint64_t contentLength = 0;
    ByteSource* stream = nullptr;  // multipart uploads: the body, limited to Content-Length
    std::string remoteAddr;

    std::string header(const std::string& lowerName) const {
        auto it = headers.find(lowerName);
        return it == headers.end() ? std::string() : it->second;
    }
    bool hasHeader(const std::string& lowerName) const { return headers.find(lowerName) != headers.end(); }
};

struct HttpResponse {
    std::string status = "200 OK";
    std::string contentType;
    std::vector<std::pair<std::string, std::string>> headers;

    // Exactly one body kind is used, in this order of precedence:
    std::unique_ptr<ByteSource> source;  // streamed (file download); Content-Length when sourceLength is set
    bool hasSourceLength = false;
    uint64_t sourceLength = 0;
    std::function<bool(const WriteFn&)> producer;  // pushed (folder ZIP); sent chunked
    std::string body;                              // plain in-memory body

    void set(const std::string& name, const std::string& value);

    static HttpResponse text(const std::string& status, const std::string& contentType, std::string body);
};

class HttpServer {
public:
    using Handler = std::function<HttpResponse(HttpRequest&)>;
    using Logger = std::function<void(const std::string&)>;

    explicit HttpServer(Handler handler, Logger logger = nullptr);
    ~HttpServer();
    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    /// Starts listening on all interfaces. On failure returns false and fills `error`.
    bool start(int port, std::string& error);
    void stop();
    bool running() const { return running_; }
    int port() const { return port_; }

private:
    void acceptLoop();
    void handleClient(uintptr_t sock, const std::string& remote);

    Handler handler_;
    Logger logger_;
    std::atomic<bool> running_{false};
    int port_ = 0;
    uintptr_t listenSock_ = static_cast<uintptr_t>(-1);
    std::thread acceptThread_;

    std::mutex mu_;
    std::condition_variable cv_;
    std::set<uintptr_t> active_;
};

}  // namespace fsrv
