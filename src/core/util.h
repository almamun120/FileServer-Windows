// Small helpers shared by the whole server core (no Qt, no third-party dependencies).
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace fsrv {

namespace fs = std::filesystem;

#ifdef _WIN32
constexpr bool kIsWindows = true;
#else
constexpr bool kIsWindows = false;
#endif

// ---- text -----------------------------------------------------------------------------------
std::string toLowerAscii(std::string s);
bool startsWithNoCase(const std::string& s, const std::string& prefix);
bool containsNoCase(const std::string& haystack, const std::string& needle);
bool endsWithNoCase(const std::string& s, const std::string& suffix);
bool isValidUtf8(const std::string& s);
/// Natural, case-insensitive compare ("file2" < "file10"). Returns <0, 0, >0.
int naturalCompare(const std::string& a, const std::string& b);

// ---- URL / JSON -----------------------------------------------------------------------------
/// Percent-encodes everything except A-Z a-z 0-9 - _ . ~ (space -> %20).
std::string urlEncode(const std::string& s);
/// Percent-decodes. '+' is kept as '+' unless plusAsSpace is set (query strings).
std::string urlDecode(const std::string& s, bool plusAsSpace);
/// Returns the string as a quoted JSON string literal.
std::string jsonQuote(const std::string& s);
/// Parses a JSON array of strings ("[\"a\",\"b\"]"). Malformed input yields what was parsed so far.
std::vector<std::string> parseJsonStringArray(const std::string& body);

/// Tiny JSON object builder.
class JObj {
public:
    JObj();
    JObj& str(const char* key, const std::string& v);
    JObj& num(const char* key, int64_t v);
    JObj& unum(const char* key, uint64_t v);
    JObj& boolean(const char* key, bool v);
    JObj& raw(const char* key, const std::string& rawJson);
    std::string done() const;

private:
    void key(const char* k);
    std::string s_;
    bool first_ = true;
};

// ---- files ----------------------------------------------------------------------------------
std::string extensionOf(const std::string& name);   // lower-case, without the dot, may be empty
std::string stemOf(const std::string& name);        // name without the last extension
std::string mimeFor(const std::string& fileName);   // never empty

/// "yyyy-MM-dd HH:mm" in local time.
std::string formatLocalTime(int64_t unixMs);
int64_t fileTimeToUnixMs(const fs::file_time_type& t);

#ifdef _WIN32
std::wstring utf8ToWide(const std::string& s);
std::string wideToUtf8(const std::wstring& w);
#endif

fs::path pathFromUtf8(const std::string& s);
std::string pathToUtf8(const fs::path& p);

/// True when both paths refer to the same location (case-insensitive on Windows).
bool pathsEqual(const fs::path& a, const fs::path& b);
/// True when `child` is `parent` or lies below it.
bool pathIsInside(const fs::path& child, const fs::path& parent);

/// Names that Windows cannot store or treats specially (CON, NUL, trailing dot/space, ':' '*' '?' ...).
/// Only enforced on Windows; always false elsewhere.
bool isInvalidFileName(const std::string& name);

}  // namespace fsrv
