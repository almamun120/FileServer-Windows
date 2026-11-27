// Headless server (no Qt). Used for automated tests / CI smoke test:
//   FileServerCli [--port 8080] [--password secret] [--html path/to/index.html] [--readonly]
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <thread>

#include "core/fileservice.h"
#include "core/platform.h"

int main(int argc, char** argv) {
    int port = 8080;
    std::string html = "<html><body>File Server</body></html>";
    fsrv::ServiceOptions opts;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--port" && i + 1 < argc) port = std::atoi(argv[++i]);
        else if (a == "--password" && i + 1 < argc) opts.password = argv[++i];
        else if (a == "--readonly") opts.readOnly = true;
        else if (a == "--no-recycle") opts.useRecycleBin = false;
        else if (a == "--html" && i + 1 < argc) {
            std::ifstream f(argv[++i], std::ios::binary);
            std::stringstream ss;
            ss << f.rdbuf();
            html = ss.str();
        }
    }
    fsrv::platformInit();
    auto logger = [](const std::string& s) { std::printf("%s\n", s.c_str()); std::fflush(stdout); };
    fsrv::FileService service(opts, html, logger);
    fsrv::HttpServer server([&](fsrv::HttpRequest& r) { return service.handle(r); }, logger);
    std::string err;
    if (!server.start(port, err)) {
        std::fprintf(stderr, "%s\n", err.c_str());
        return 1;
    }
    std::printf("Listening on port %d\n", port);
    std::fflush(stdout);
    while (true) std::this_thread::sleep_for(std::chrono::seconds(1));
}
