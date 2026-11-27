#include "platform.h"

#include <algorithm>
#include <cstdlib>
#include <cwchar>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winnetwk.h>
#include <shellapi.h>
#include <objbase.h>
#else
#include <unistd.h>
#endif

namespace fsrv {

namespace {

void fillSpace(StorageRoot& r) {
    std::error_code ec;
    fs::space_info sp = fs::space(r.path, ec);
    if (!ec) {
        r.total = static_cast<uint64_t>(sp.capacity);
        r.freeBytes = static_cast<uint64_t>(sp.available);
    }
}

std::string sanitizeKey(const std::string& s) {
    std::string out;
    for (unsigned char c : s) {
        if (c == '/' || c == '\\' || c == ':' || c < 0x20) out.push_back('_');
        else out.push_back(static_cast<char>(c));
    }
    return out.empty() ? std::string("user") : out;
}

#ifdef _WIN32
std::wstring envW(const wchar_t* name) {
    DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
    if (n == 0) return std::wstring();
    std::wstring v(n, L'\0');
    DWORD got = GetEnvironmentVariableW(name, &v[0], n);
    v.resize(got);
    return v;
}
#endif

}  // namespace

void platformInit() {
#ifdef _WIN32
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
#endif
}

std::string computerName() {
#ifdef _WIN32
    wchar_t buf[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD n = MAX_COMPUTERNAME_LENGTH + 1;
    if (GetComputerNameW(buf, &n)) return wideToUtf8(std::wstring(buf, n));
    return "Windows PC";
#else
    char buf[256] = {0};
    if (gethostname(buf, sizeof(buf) - 1) == 0 && buf[0]) return buf;
    return "Computer";
#endif
}

std::string currentUserName() {
#ifdef _WIN32
    std::wstring u = envW(L"USERNAME");
    if (u.empty()) {
        wchar_t buf[257];
        DWORD n = 257;
        if (GetUserNameW(buf, &n) && n > 0) u.assign(buf, n - 1);
    }
    return u.empty() ? std::string("User") : wideToUtf8(u);
#else
    const char* u = std::getenv("USER");
    return (u && *u) ? u : "user";
#endif
}

fs::path userProfilePath() {
#ifdef _WIN32
    std::wstring p = envW(L"USERPROFILE");
    return p.empty() ? fs::path() : fs::path(p);
#else
    const char* h = std::getenv("HOME");
    return (h && *h) ? fs::path(h) : fs::path();
#endif
}

std::vector<StorageRoot> discoverRoots(const RootOptions& opts) {
    std::vector<StorageRoot> roots;

    // The user's own folder first, shown separately from the drives.
    if (opts.userFolder) {
        fs::path prof = userProfilePath();
        std::error_code ec;
        if (!prof.empty() && fs::is_directory(prof, ec)) {
            StorageRoot r;
            r.label = currentUserName();
            r.key = sanitizeKey(r.label);
            r.kind = "user";
            r.path = prof;
            fillSpace(r);
            roots.push_back(std::move(r));
        }
    }
    if (!opts.drives) return roots;

#ifdef _WIN32
    // ---- drive letters (fixed, USB, optical, mapped network drives) ----
    DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; i++) {
        if (!(mask & (1u << i))) continue;
        wchar_t letter = static_cast<wchar_t>(L'A' + i);
        std::wstring rootW;
        rootW.push_back(letter);
        rootW += L":\\";
        UINT type = GetDriveTypeW(rootW.c_str());
        if (type == DRIVE_NO_ROOT_DIR || type == DRIVE_UNKNOWN) continue;

        wchar_t volName[MAX_PATH + 1] = {0};
        bool ready = GetVolumeInformationW(rootW.c_str(), volName, MAX_PATH + 1, nullptr, nullptr, nullptr, nullptr, 0) != 0;
        if (!ready && (type == DRIVE_CDROM || type == DRIVE_REMOVABLE)) continue;  // no disc / card inserted

        StorageRoot r;
        r.key = std::string(1, static_cast<char>('A' + i)) + ":";
        std::wstring label = volName;
        switch (type) {
            case DRIVE_FIXED: r.kind = "fixed"; if (label.empty()) label = L"Local Disk"; break;
            case DRIVE_REMOVABLE: r.kind = "removable"; if (label.empty()) label = L"Removable Disk"; break;
            case DRIVE_CDROM: r.kind = "cdrom"; if (label.empty()) label = L"CD/DVD Drive"; break;
            case DRIVE_RAMDISK: r.kind = "ram"; if (label.empty()) label = L"RAM Disk"; break;
            case DRIVE_REMOTE: {
                r.kind = "network";
                wchar_t remote[MAX_PATH + 1] = {0};
                DWORD len = MAX_PATH;
                std::wstring local = std::wstring(1, letter) + L":";
                if (WNetGetConnectionW(local.c_str(), remote, &len) == NO_ERROR && remote[0]) label = remote;
                else if (label.empty()) label = L"Network Drive";
                break;
            }
            default: r.kind = "fixed"; if (label.empty()) label = L"Drive"; break;
        }
        r.label = wideToUtf8(label) + " (" + r.key + ")";
        r.path = fs::path(rootW);
        if (ready) fillSpace(r);
        roots.push_back(std::move(r));
    }

    // ---- volumes mounted into folders (no drive letter) ----
    wchar_t vol[MAX_PATH + 1];
    HANDLE h = FindFirstVolumeW(vol, MAX_PATH);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            DWORD need = 0;
            GetVolumePathNamesForVolumeNameW(vol, nullptr, 0, &need);
            if (need < 2) continue;
            std::vector<wchar_t> names(need);
            if (!GetVolumePathNamesForVolumeNameW(vol, names.data(), need, &need)) continue;
            for (const wchar_t* p = names.data(); *p; p += wcslen(p) + 1) {
                std::wstring mp = p;
                if (mp.size() <= 3) continue;  // plain drive letters were handled above
                wchar_t vn[MAX_PATH + 1] = {0};
                if (!GetVolumeInformationW(mp.c_str(), vn, MAX_PATH + 1, nullptr, nullptr, nullptr, nullptr, 0)) continue;
                StorageRoot r;
                std::string shown = wideToUtf8(mp);
                while (!shown.empty() && (shown.back() == '\\' || shown.back() == '/')) shown.pop_back();
                std::string key;
                for (unsigned char c : shown) {
                    key.push_back((c == '\\' || c == '/' || c == ':') ? '-' : static_cast<char>(c));
                }
                r.key = key;
                r.kind = "mount";
                std::string lbl = wideToUtf8(vn);
                r.label = (lbl.empty() ? std::string("Volume") : lbl) + " (" + shown + ")";
                r.path = fs::path(mp);
                fillSpace(r);
                roots.push_back(std::move(r));
            }
        } while (FindNextVolumeW(h, vol, MAX_PATH));
        FindVolumeClose(h);
    }
#else
    StorageRoot r;
    r.key = "root";
    r.label = "Root (/)";
    r.kind = "fixed";
    r.path = fs::path("/");
    fillSpace(r);
    roots.push_back(std::move(r));
#endif
    return roots;
}

bool isHiddenOrSystem(const fs::path& p, const std::string& name) {
#ifdef _WIN32
    (void)name;
    DWORD a = GetFileAttributesW(p.c_str());
    if (a == INVALID_FILE_ATTRIBUTES) return false;
    return (a & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) != 0;
#else
    (void)p;
    return !name.empty() && name[0] == '.';
#endif
}

bool isReadOnlyFile(const fs::path& p) {
#ifdef _WIN32
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY) != 0;
#else
    return access(p.c_str(), W_OK) != 0;
#endif
}

void makeWritable(const fs::path& p) {
#ifdef _WIN32
    DWORD a = GetFileAttributesW(p.c_str());
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY)) {
        SetFileAttributesW(p.c_str(), a & ~static_cast<DWORD>(FILE_ATTRIBUTE_READONLY));
    }
#else
    std::error_code ec;
    fs::permissions(p, fs::perms::owner_write, fs::perm_options::add, ec);
#endif
}

bool moveToRecycleBin(const fs::path& p) {
#ifdef _WIN32
    std::wstring from = p.native();
    if (from.compare(0, 4, L"\\\\?\\") == 0) {
        if (from.compare(0, 8, L"\\\\?\\UNC\\") == 0) return false;  // network shares have no Recycle Bin
        from = from.substr(4);
    }
    if (from.size() >= 240) return false;  // the shell API does not take long paths
    std::replace(from.begin(), from.end(), L'/', L'\\');
    from.push_back(L'\0');  // SHFileOperation wants a double-NUL terminated list

    HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    SHFILEOPSTRUCTW op;
    ZeroMemory(&op, sizeof(op));
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;
    int rc = SHFileOperationW(&op);
    if (SUCCEEDED(co)) CoUninitialize();
    return rc == 0 && !op.fAnyOperationsAborted;
#else
    (void)p;
    return false;
#endif
}

fs::path withLongPathPrefix(const fs::path& p) {
#ifdef _WIN32
    std::wstring w = p.native();
    if (w.size() < 240 || w.compare(0, 4, L"\\\\?\\") == 0) return p;
    std::replace(w.begin(), w.end(), L'/', L'\\');
    if (w.compare(0, 2, L"\\\\") == 0) return fs::path(L"\\\\?\\UNC\\" + w.substr(2));
    return fs::path(L"\\\\?\\" + w);
#else
    return p;
#endif
}

std::string displayPath(const fs::path& p) {
    std::string s = pathToUtf8(p);
    if (s.compare(0, 4, "\\\\?\\") == 0) {
        if (s.compare(0, 8, "\\\\?\\UNC\\") == 0) s = "\\\\" + s.substr(8);
        else s = s.substr(4);
    }
    return s;
}

}  // namespace fsrv
