// ZIP support without third-party libraries:
//  * ZipStreamWriter - streaming "stored" (uncompressed) writer, ZIP64 aware. It can write straight to a
//    socket (folder download) or to a file (Create ZIP).
//  * zipExtractAll   - reads stored/deflated archives (built-in inflate), protects against zip-slip.
//  * Crc32 / Md5     - checksums.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "util.h"

namespace fsrv {

uint32_t crc32Update(uint32_t crc, const void* data, size_t n);  // start with crc = 0

class Md5 {
public:
    Md5();
    void update(const void* data, size_t n);
    std::string finishHex();

private:
    void block(const uint8_t* p);
    uint32_t a_, b_, c_, d_;
    uint64_t bytes_ = 0;
    uint8_t buf_[64];
    size_t fill_ = 0;
};

using ZipSink = std::function<bool(const char*, size_t)>;

class ZipStreamWriter {
public:
    explicit ZipStreamWriter(ZipSink sink);
    /// `name` uses '/' separators; a trailing '/' is added for directories.
    bool addDirectory(const std::string& name, int64_t mtimeMs);
    /// Streams the file's bytes. Unreadable files are skipped. Returns false only when the sink failed.
    bool addFile(const std::string& name, const fs::path& file, uint64_t size, int64_t mtimeMs);
    /// Writes the central directory. Returns false when the sink failed at any point.
    bool finish();
    bool ok() const { return !failed_; }

private:
    struct Entry {
        std::string name;
        bool isDir = false;
        bool zip64 = false;
        uint32_t crc = 0;
        uint64_t size = 0;
        uint64_t offset = 0;
        uint16_t dosTime = 0, dosDate = 0;
    };
    bool raw(const char* d, size_t n);
    bool raw(const std::string& s) { return raw(s.data(), s.size()); }

    ZipSink sink_;
    std::vector<Entry> entries_;
    uint64_t offset_ = 0;
    bool failed_ = false;
};

struct UnzipResult {
    int extracted = 0;
    int skipped = 0;
    int failed = 0;
    std::string error;  // archive-level error, or the first entry error
};

/// Extracts every entry into destDir (created if needed).
UnzipResult zipExtractAll(const fs::path& zipFile, const fs::path& destDir);

}  // namespace fsrv
