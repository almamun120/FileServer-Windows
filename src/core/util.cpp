#include "util.h"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <unordered_map>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace fsrv {

// ================================================================================================
// text
// ================================================================================================

std::string toLowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

bool startsWithNoCase(const std::string& s, const std::string& prefix) {
    if (s.size() < prefix.size()) return false;
    return toLowerAscii(s.substr(0, prefix.size())) == toLowerAscii(prefix);
}

bool endsWithNoCase(const std::string& s, const std::string& suffix) {
    if (s.size() < suffix.size()) return false;
    return toLowerAscii(s.substr(s.size() - suffix.size())) == toLowerAscii(suffix);
}

bool containsNoCase(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return true;
    return toLowerAscii(haystack).find(toLowerAscii(needle)) != std::string::npos;
}

bool isValidUtf8(const std::string& s) {
    size_t i = 0;
    const size_t n = s.size();
    while (i < n) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        size_t extra;
        uint32_t cp;
        if (c < 0x80) { i++; continue; }
        else if ((c & 0xE0) == 0xC0) { extra = 1; cp = c & 0x1F; }
        else if ((c & 0xF0) == 0xE0) { extra = 2; cp = c & 0x0F; }
        else if ((c & 0xF8) == 0xF0) { extra = 3; cp = c & 0x07; }
        else return false;
        if (i + extra >= n) return false;
        for (size_t k = 1; k <= extra; k++) {
            unsigned char cc = static_cast<unsigned char>(s[i + k]);
            if ((cc & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (cc & 0x3F);
        }
        if ((extra == 1 && cp < 0x80) || (extra == 2 && cp < 0x800) || (extra == 3 && cp < 0x10000)) return false;
        if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        i += extra + 1;
    }
    return true;
}

int naturalCompare(const std::string& a, const std::string& b) {
    size_t i = 0, j = 0;
    const size_t na = a.size(), nb = b.size();
    auto isDigit = [](char c) { return c >= '0' && c <= '9'; };
    while (i < na && j < nb) {
        if (isDigit(a[i]) && isDigit(b[j])) {
            size_t si = i, sj = j;
            while (si < na && a[si] == '0') si++;
            while (sj < nb && b[sj] == '0') sj++;
            size_t ei = si, ej = sj;
            while (ei < na && isDigit(a[ei])) ei++;
            while (ej < nb && isDigit(b[ej])) ej++;
            size_t la = ei - si, lb = ej - sj;
            if (la != lb) return la < lb ? -1 : 1;
            int c = a.compare(si, la, b, sj, lb);
            if (c != 0) return c < 0 ? -1 : 1;
            i = ei;
            j = ej;
        } else {
            unsigned char ca = static_cast<unsigned char>(a[i]);
            unsigned char cb = static_cast<unsigned char>(b[j]);
            if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca - 'A' + 'a');
            if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb - 'A' + 'a');
            if (ca != cb) return ca < cb ? -1 : 1;
            i++;
            j++;
        }
    }
    if (i < na) return 1;
    if (j < nb) return -1;
    return 0;
}

// ================================================================================================
// URL / JSON
// ================================================================================================

std::string urlEncode(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 15]);
        }
    }
    return out;
}

static int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string urlDecode(const std::string& s, bool plusAsSpace) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); i++) {
        char c = s[i];
        if (c == '%' && i + 2 < s.size() && hexVal(s[i + 1]) >= 0 && hexVal(s[i + 2]) >= 0) {
            out.push_back(static_cast<char>(hexVal(s[i + 1]) * 16 + hexVal(s[i + 2])));
            i += 2;
        } else if (c == '+' && plusAsSpace) {
            out.push_back(' ');
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::string jsonQuote(const std::string& s) {
    static const char* hex = "0123456789abcdef";
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    // Invalid UTF-8 (possible in odd file names) would make the whole JSON unparsable in a browser.
    const bool valid = isValidUtf8(s);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            default:
                if (c < 0x20) {
                    out += "\\u00";
                    out.push_back(hex[c >> 4]);
                    out.push_back(hex[c & 15]);
                } else if (c >= 0x80 && !valid) {
                    out.push_back('?');
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    out.push_back('"');
    return out;
}

static void appendUtf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

std::vector<std::string> parseJsonStringArray(const std::string& body) {
    std::vector<std::string> out;
    size_t i = 0;
    const size_t n = body.size();
    auto skipWs = [&]() {
        while (i < n && (body[i] == ' ' || body[i] == '\t' || body[i] == '\r' || body[i] == '\n')) i++;
    };
    auto hex4 = [&](uint32_t& v) -> bool {
        if (i + 4 > n) return false;
        v = 0;
        for (int k = 0; k < 4; k++) {
            int h = hexVal(body[i + k]);
            if (h < 0) return false;
            v = v * 16 + static_cast<uint32_t>(h);
        }
        i += 4;
        return true;
    };
    skipWs();
    if (i >= n || body[i] != '[') return out;
    i++;
    while (true) {
        skipWs();
        if (i >= n || body[i] == ']') break;
        if (body[i] == ',') { i++; continue; }
        if (body[i] != '"') break;
        i++;
        std::string cur;
        bool closed = false;
        while (i < n) {
            char c = body[i++];
            if (c == '"') { closed = true; break; }
            if (c != '\\') { cur.push_back(c); continue; }
            if (i >= n) break;
            char e = body[i++];
            switch (e) {
                case '"': cur.push_back('"'); break;
                case '\\': cur.push_back('\\'); break;
                case '/': cur.push_back('/'); break;
                case 'b': cur.push_back('\b'); break;
                case 'f': cur.push_back('\f'); break;
                case 'n': cur.push_back('\n'); break;
                case 'r': cur.push_back('\r'); break;
                case 't': cur.push_back('\t'); break;
                case 'u': {
                    uint32_t cp;
                    if (!hex4(cp)) return out;
                    if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < n && body[i] == '\\' && body[i + 1] == 'u') {
                        size_t save = i;
                        i += 2;
                        uint32_t lo;
                        if (hex4(lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        } else {
                            i = save;
                        }
                    }
                    appendUtf8(cur, cp);
                    break;
                }
                default: cur.push_back(e);
            }
        }
        if (!closed) break;
        out.push_back(cur);
    }
    return out;
}

JObj::JObj() : s_("{") {}

void JObj::key(const char* k) {
    if (!first_) s_.push_back(',');
    first_ = false;
    s_ += jsonQuote(k);
    s_.push_back(':');
}
JObj& JObj::str(const char* k, const std::string& v) { key(k); s_ += jsonQuote(v); return *this; }
JObj& JObj::num(const char* k, int64_t v) { key(k); s_ += std::to_string(v); return *this; }
JObj& JObj::unum(const char* k, uint64_t v) { key(k); s_ += std::to_string(v); return *this; }
JObj& JObj::boolean(const char* k, bool v) { key(k); s_ += v ? "true" : "false"; return *this; }
JObj& JObj::raw(const char* k, const std::string& r) { key(k); s_ += r; return *this; }
std::string JObj::done() const { return s_ + "}"; }

// ================================================================================================
// files
// ================================================================================================

std::string extensionOf(const std::string& name) {
    size_t dot = name.rfind('.');
    if (dot == std::string::npos || dot == 0 || dot + 1 >= name.size()) return "";
    return toLowerAscii(name.substr(dot + 1));
}

std::string stemOf(const std::string& name) {
    size_t dot = name.rfind('.');
    if (dot == std::string::npos || dot == 0) return name;
    return name.substr(0, dot);
}

std::string mimeFor(const std::string& fileName) {
    static const std::unordered_map<std::string, const char*> table = {
        {"txt", "text/plain"}, {"text", "text/plain"}, {"log", "text/plain"}, {"md", "text/plain"},
        {"ini", "text/plain"}, {"conf", "text/plain"}, {"cfg", "text/plain"}, {"yml", "text/plain"},
        {"yaml", "text/plain"}, {"toml", "text/plain"}, {"properties", "text/plain"}, {"gradle", "text/plain"},
        {"c", "text/plain"}, {"cpp", "text/plain"}, {"cc", "text/plain"}, {"h", "text/plain"}, {"hpp", "text/plain"},
        {"cs", "text/plain"}, {"java", "text/plain"}, {"kt", "text/plain"}, {"py", "text/plain"}, {"sh", "text/plain"},
        {"bat", "text/plain"}, {"cmd", "text/plain"}, {"ps1", "text/plain"}, {"sql", "text/plain"}, {"php", "text/plain"},
        {"rb", "text/plain"}, {"go", "text/plain"}, {"rs", "text/plain"}, {"ts", "text/plain"}, {"tsx", "text/plain"},
        {"jsx", "text/plain"}, {"srt", "text/plain"}, {"tsv", "text/plain"}, {"reg", "text/plain"},
        {"html", "text/html"}, {"htm", "text/html"}, {"css", "text/css"}, {"js", "text/javascript"},
        {"mjs", "text/javascript"}, {"json", "application/json"}, {"xml", "application/xml"},
        {"csv", "text/csv"}, {"pdf", "application/pdf"},
        {"jpg", "image/jpeg"}, {"jpeg", "image/jpeg"}, {"jpe", "image/jpeg"}, {"png", "image/png"},
        {"gif", "image/gif"}, {"webp", "image/webp"}, {"bmp", "image/bmp"}, {"svg", "image/svg+xml"},
        {"ico", "image/x-icon"}, {"heic", "image/heic"}, {"heif", "image/heif"}, {"tif", "image/tiff"},
        {"tiff", "image/tiff"}, {"avif", "image/avif"},
        {"mp4", "video/mp4"}, {"m4v", "video/mp4"}, {"mkv", "video/x-matroska"}, {"webm", "video/webm"},
        {"mov", "video/quicktime"}, {"avi", "video/x-msvideo"}, {"wmv", "video/x-ms-wmv"}, {"flv", "video/x-flv"},
        {"3gp", "video/3gpp"}, {"mpg", "video/mpeg"}, {"mpeg", "video/mpeg"}, {"ogv", "video/ogg"},
        {"mp3", "audio/mpeg"}, {"wav", "audio/wav"}, {"ogg", "audio/ogg"}, {"oga", "audio/ogg"},
        {"opus", "audio/ogg"}, {"m4a", "audio/mp4"}, {"aac", "audio/aac"}, {"flac", "audio/flac"},
        {"wma", "audio/x-ms-wma"}, {"mid", "audio/midi"}, {"midi", "audio/midi"},
        {"zip", "application/zip"}, {"rar", "application/vnd.rar"}, {"7z", "application/x-7z-compressed"},
        {"tar", "application/x-tar"}, {"gz", "application/gzip"},
        {"doc", "application/msword"},
        {"docx", "application/vnd.openxmlformats-officedocument.wordprocessingml.document"},
        {"xls", "application/vnd.ms-excel"},
        {"xlsx", "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet"},
        {"ppt", "application/vnd.ms-powerpoint"},
        {"pptx", "application/vnd.openxmlformats-officedocument.presentationml.presentation"},
        {"odt", "application/vnd.oasis.opendocument.text"}, {"ods", "application/vnd.oasis.opendocument.spreadsheet"},
        {"apk", "application/vnd.android.package-archive"}, {"exe", "application/vnd.microsoft.portable-executable"},
        {"msi", "application/x-msi"}, {"iso", "application/x-iso9660-image"},
    };
    std::string ext = extensionOf(fileName);
    if (ext.empty()) return "application/octet-stream";
    auto it = table.find(ext);
    return it == table.end() ? "application/octet-stream" : it->second;
}

std::string formatLocalTime(int64_t unixMs) {
    std::time_t t = static_cast<std::time_t>(unixMs / 1000);
    std::tm tmv{};
#ifdef _WIN32
    if (localtime_s(&tmv, &t) != 0) return "";
#else
    if (!localtime_r(&t, &tmv)) return "";
#endif
    char buf[32];
    if (std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &tmv) == 0) return "";
    return buf;
}

int64_t fileTimeToUnixMs(const fs::file_time_type& t) {
    using namespace std::chrono;
    auto sctp = time_point_cast<milliseconds>(t - fs::file_time_type::clock::now() + system_clock::now());
    return static_cast<int64_t>(sctp.time_since_epoch().count());
}

#ifdef _WIN32
std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return std::wstring();
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &w[0], n);
    return w;
}

std::string wideToUtf8(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), &s[0], n, nullptr, nullptr);
    return s;
}
#endif

fs::path pathFromUtf8(const std::string& s) {
#ifdef _WIN32
    return fs::path(utf8ToWide(s));
#else
    return fs::path(s);
#endif
}

std::string pathToUtf8(const fs::path& p) {
#ifdef _WIN32
    return wideToUtf8(p.native());
#else
    return p.string();
#endif
}

bool pathsEqual(const fs::path& a, const fs::path& b) {
#ifdef _WIN32
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
#else
    return a == b;
#endif
}

static std::vector<fs::path> pathParts(const fs::path& p) {
    std::vector<fs::path> parts;
    for (const auto& c : p) {
        if (c.empty()) continue;
        parts.push_back(c);
    }
    return parts;
}

bool pathIsInside(const fs::path& child, const fs::path& parent) {
    auto cp = pathParts(child.lexically_normal());
    auto pp = pathParts(parent.lexically_normal());
    if (cp.size() < pp.size()) return false;
    for (size_t i = 0; i < pp.size(); i++) {
        if (!pathsEqual(cp[i], pp[i])) return false;
    }
    return true;
}

bool isInvalidFileName(const std::string& name) {
    if (!kIsWindows) return false;
    if (name.empty()) return true;
    for (unsigned char c : name) {
        if (c < 0x20) return true;
        switch (c) {
            case '<': case '>': case ':': case '"': case '/': case '\\': case '|': case '?': case '*': return true;
            default: break;
        }
    }
    char last = name.back();
    if (last == '.' || last == ' ') return true;
    std::string base = toLowerAscii(name.substr(0, name.find('.')));
    while (!base.empty() && base.back() == ' ') base.pop_back();
    static const char* reserved[] = {"con", "prn", "aux", "nul"};
    for (const char* r : reserved) {
        if (base == r) return true;
    }
    if (base.size() == 4 && (base.compare(0, 3, "com") == 0 || base.compare(0, 3, "lpt") == 0) && base[3] >= '1' &&
        base[3] <= '9') {
        return true;
    }
    return false;
}

}  // namespace fsrv
