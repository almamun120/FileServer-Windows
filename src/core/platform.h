// Everything that differs between Windows (the real target) and POSIX (only used for testing the
// server core on Linux): drive discovery, user folder, hidden attributes, Recycle Bin, long paths.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "util.h"

namespace fsrv {

struct StorageRoot {
    std::string key;    // URL segment used in web paths, e.g. "C:" or the user name
    std::string label;  // display name, e.g. "Local Disk (C:)"
    std::string kind;   // "user", "fixed", "removable", "cdrom", "network", "ram", "mount"
    fs::path path;      // real location, e.g. C:\ or C:\Users\Rahim
    uint64_t total = 0;
    uint64_t freeBytes = 0;
};

struct RootOptions {
    bool drives = true;      // every mounted drive (fixed, USB, optical, mapped network, folder mounts)
    bool userFolder = true;  // the signed-in user's profile folder, listed separately
};

/// One-time process setup (suppresses Windows "no disk in drive" dialogs).
void platformInit();

std::vector<StorageRoot> discoverRoots(const RootOptions& opts);

std::string computerName();
std::string currentUserName();
fs::path userProfilePath();

bool isHiddenOrSystem(const fs::path& p, const std::string& name);
bool isReadOnlyFile(const fs::path& p);
void makeWritable(const fs::path& p);
/// Moves a file/folder to the Recycle Bin (Windows). Returns false if that was not possible.
bool moveToRecycleBin(const fs::path& p);

/// Windows: adds the \\?\ prefix to very long paths so they work without a manifest. No-op elsewhere.
fs::path withLongPathPrefix(const fs::path& p);
/// UTF-8 path for display, without the \\?\ prefix.
std::string displayPath(const fs::path& p);

}  // namespace fsrv
