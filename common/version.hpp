// version.hpp - shared MKOD version parsing, scanning and selection helpers.
//
// Used by the `mkod`/`markk` version dispatcher and by the installer so both
// agree on what counts as an installed version, how versions are ordered and
// how a version request ("1.0", "latest", "stable") is resolved.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace mkodver {

namespace fs = std::filesystem;

inline std::string trimText(const std::string& value) {
    size_t begin = 0;
    while (begin < value.size() &&
           (value[begin] == ' ' || value[begin] == '\t' || value[begin] == '\r' ||
            value[begin] == '\n')) {
        ++begin;
    }
    size_t end = value.size();
    while (end > begin &&
           (value[end - 1] == ' ' || value[end - 1] == '\t' || value[end - 1] == '\r' ||
            value[end - 1] == '\n')) {
        --end;
    }
    return value.substr(begin, end - begin);
}

inline std::string lowerAscii(std::string value) {
    for (char& ch : value) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return value;
}

inline std::string narrowAscii(const std::wstring& value) {
    std::string result;
    result.reserve(value.size());
    for (wchar_t ch : value) {
        if (ch < 0 || ch > 0x7f) return std::string();
        result.push_back(static_cast<char>(ch));
    }
    return result;
}

// A parsed semantic version. `components` records how many numeric components
// the user wrote (1 for "1", 2 for "1.0", 3 for "1.0.1") so prefix requests can
// be resolved. Missing numeric components default to zero: 1.0 == 1.0.0.
struct Version {
    int major = 0;
    int minor = 0;
    int patch = 0;
    int components = 0;
    std::string prerelease;
    std::string text;
    bool valid = false;
};

inline bool isIdentifierChar(char ch) {
    return (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
           ch == '-' || ch == '.';
}

inline bool parseNonNegativeInt(const std::string& text, int& value) {
    if (text.empty()) return false;
    long long result = 0;
    for (char ch : text) {
        if (ch < '0' || ch > '9') return false;
        result = result * 10 + (ch - '0');
        if (result > 1000000000LL) return false;
    }
    value = static_cast<int>(result);
    return true;
}

inline Version parseVersion(const std::string& raw) {
    Version result;
    std::string text = trimText(raw);
    if (!text.empty() && (text.front() == 'v' || text.front() == 'V') && text.size() > 1 &&
        text[1] >= '0' && text[1] <= '9') {
        text.erase(0, 1);
    }
    if (text.empty()) return result;

    // Build metadata is ignored for precedence and storage.
    const size_t plus = text.find('+');
    if (plus != std::string::npos) text.erase(plus);

    std::string core = text;
    std::string prerelease;
    const size_t dash = text.find('-');
    if (dash != std::string::npos) {
        core = text.substr(0, dash);
        prerelease = text.substr(dash + 1);
        if (prerelease.empty()) return result;
        for (char ch : prerelease) {
            if (!isIdentifierChar(ch)) return result;
        }
        if (prerelease.front() == '.' || prerelease.back() == '.') return result;
    }

    std::vector<std::string> parts;
    size_t start = 0;
    while (start <= core.size()) {
        const size_t dot = core.find('.', start);
        const std::string part =
            dot == std::string::npos ? core.substr(start) : core.substr(start, dot - start);
        if (part.empty()) return result;
        parts.push_back(part);
        if (dot == std::string::npos) break;
        start = dot + 1;
    }
    if (parts.empty() || parts.size() > 3) return result;

    int values[3] = {0, 0, 0};
    for (size_t i = 0; i < parts.size(); ++i) {
        if (!parseNonNegativeInt(parts[i], values[i])) return result;
    }
    result.major = values[0];
    result.minor = values[1];
    result.patch = values[2];
    result.components = static_cast<int>(parts.size());
    result.prerelease = prerelease;
    result.text = text;
    result.valid = true;
    return result;
}

inline bool isNumericIdentifier(const std::string& value) {
    if (value.empty()) return false;
    for (char ch : value) {
        if (ch < '0' || ch > '9') return false;
    }
    return true;
}

inline std::vector<std::string> splitDots(const std::string& text) {
    std::vector<std::string> parts;
    size_t start = 0;
    while (start <= text.size()) {
        const size_t dot = text.find('.', start);
        parts.push_back(dot == std::string::npos ? text.substr(start) : text.substr(start, dot - start));
        if (dot == std::string::npos) break;
        start = dot + 1;
    }
    return parts;
}

inline int comparePrerelease(const std::string& left, const std::string& right) {
    if (left.empty() && right.empty()) return 0;
    if (left.empty()) return 1;   // release > prerelease
    if (right.empty()) return -1;

    const std::vector<std::string> a = splitDots(left);
    const std::vector<std::string> b = splitDots(right);
    const size_t count = (std::min)(a.size(), b.size());
    for (size_t i = 0; i < count; ++i) {
        const bool aNum = isNumericIdentifier(a[i]);
        const bool bNum = isNumericIdentifier(b[i]);
        if (aNum && bNum) {
            const long long av = std::atoll(a[i].c_str());
            const long long bv = std::atoll(b[i].c_str());
            if (av != bv) return av < bv ? -1 : 1;
        } else if (aNum != bNum) {
            return aNum ? -1 : 1;
        } else if (a[i] != b[i]) {
            return a[i] < b[i] ? -1 : 1;
        }
    }
    if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
    return 0;
}

inline int compareVersions(const Version& left, const Version& right) {
    if (left.major != right.major) return left.major < right.major ? -1 : 1;
    if (left.minor != right.minor) return left.minor < right.minor ? -1 : 1;
    if (left.patch != right.patch) return left.patch < right.patch ? -1 : 1;
    return comparePrerelease(left.prerelease, right.prerelease);
}

inline int compareVersionStrings(const std::string& left, const std::string& right) {
    return compareVersions(parseVersion(left), parseVersion(right));
}

inline std::string normalizedKey(const Version& version) {
    return std::to_string(version.major) + "." + std::to_string(version.minor) + "." +
           std::to_string(version.patch) +
           (version.prerelease.empty() ? std::string() : "-" + version.prerelease);
}

struct InstalledVersion {
    std::wstring folder;
    std::wstring path;
    std::string version;
    std::string folderVersion;
    bool mismatch = false;
    Version parsed;
};

// Reads the version token from VERSION.txt ("MKOD 1.0.1 - release build...").
// Returns an empty string when the file does not contain a parsable version.
inline std::string readVersionTxt(const fs::path& directory) {
    std::ifstream file(directory / L"VERSION.txt");
    if (!file) return std::string();
    std::string line;
    if (!std::getline(file, line)) return std::string();
    line = trimText(line);
    std::string token;
    size_t begin = 0;
    if (line.rfind("MKOD ", 0) == 0) {
        begin = 5;
        while (begin < line.size() && (line[begin] == ' ' || line[begin] == '\t')) ++begin;
    }
    size_t end = begin;
    while (end < line.size() && line[end] != ' ' && line[end] != '\t') ++end;
    token = line.substr(begin, end - begin);
    if (parseVersion(token).valid) return token;
    return std::string();
}

inline std::vector<InstalledVersion> scanRoot(const std::wstring& root) {
    std::vector<InstalledVersion> found;
    std::error_code ec;
    if (root.empty() || !fs::is_directory(fs::path(root), ec)) return found;

    for (fs::directory_iterator it(fs::path(root), ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code entryError;
        if (!it->is_directory(entryError) || entryError) continue;
        const fs::path dir = it->path();
        const std::wstring folder = dir.filename().wstring();
        if (lowerAscii(narrowAscii(folder)) == "bin") continue;
        if (!fs::is_regular_file(dir / L"markk.exe", entryError) || entryError) continue;
        if (!fs::is_directory(dir / L"std", entryError) || entryError) continue;

        const std::string folderAscii = narrowAscii(folder);
        std::string effective = readVersionTxt(dir);
        if (effective.empty()) effective = folderAscii;
        const Version parsed = parseVersion(effective);
        if (!parsed.valid) continue;

        // A folder that cannot be parsed as a version (e.g. Cyrillic name) is
        // still usable through VERSION.txt and is flagged as a mismatch.
        const Version folderParsed = parseVersion(folderAscii);
        InstalledVersion record;
        record.folder = folder;
        record.path = dir.wstring();
        record.version = effective;
        record.folderVersion = folderAscii;
        record.parsed = parsed;
        record.mismatch = !folderParsed.valid || compareVersions(folderParsed, parsed) != 0;
        found.push_back(record);
    }

    std::sort(found.begin(), found.end(),
              [](const InstalledVersion& a, const InstalledVersion& b) {
                  const int cmp = compareVersions(a.parsed, b.parsed);
                  if (cmp != 0) return cmp > 0;
                  return a.folder < b.folder;
              });

    // Keep one folder per effective version. A folder whose name matches the
    // VERSION.txt version wins over a mismatching duplicate.
    std::vector<InstalledVersion> unique;
    for (const InstalledVersion& record : found) {
        const std::string key = normalizedKey(record.parsed);
        auto existing = std::find_if(unique.begin(), unique.end(),
                                     [&](const InstalledVersion& candidate) {
                                         return normalizedKey(candidate.parsed) == key;
                                     });
        if (existing == unique.end()) {
            unique.push_back(record);
        } else if (existing->mismatch && !record.mismatch) {
            *existing = record;
        }
    }
    return unique;
}

// Resolves a user request: exact version/folder, prefix ("1.0"), "latest" or
// "stable". Returns nullptr and fills `error` when the request cannot be met.
inline const InstalledVersion* findVersion(const std::vector<InstalledVersion>& versions,
                                           const std::string& rawRequest, std::string& error) {
    error.clear();
    const std::string request = lowerAscii(trimText(rawRequest));
    if (versions.empty()) {
        error = "no MKOD compiler versions are installed";
        return nullptr;
    }
    if (request.empty() || request == "latest") return &versions.front();
    if (request == "stable") {
        for (const InstalledVersion& record : versions) {
            if (record.parsed.prerelease.empty()) return &record;
        }
        error = "no stable MKOD version is installed (only pre-release builds were found)";
        return nullptr;
    }

    // Exact folder name match first (so "1.0" selects folder "1.0" even when a
    // newer 1.0.x is also installed).
    for (const InstalledVersion& record : versions) {
        if (lowerAscii(record.folderVersion) == request) return &record;
    }

    const Version wanted = parseVersion(request);
    if (!wanted.valid) {
        error = "invalid version request '" + trimText(rawRequest) + "'";
        return nullptr;
    }
    for (const InstalledVersion& record : versions) {
        if (compareVersions(record.parsed, wanted) == 0) return &record;
    }

    // Prefix request: "1.0" (or "1") selects the newest matching version when
    // there is no exact folder. A prerelease request is always exact.
    if (wanted.prerelease.empty() && wanted.components < 3) {
        for (const InstalledVersion& record : versions) {
            if (wanted.components >= 1 && record.parsed.major != wanted.major) continue;
            if (wanted.components >= 2 && record.parsed.minor != wanted.minor) continue;
            return &record;
        }
    }

    error = "MKOD version '" + trimText(rawRequest) + "' is not installed";
    return nullptr;
}

inline fs::path configPath(const std::wstring& root) {
    return fs::path(root) / L"config.json";
}

// Reads "defaultVersion" from <root>\config.json without a JSON dependency.
inline std::string readConfigDefault(const std::wstring& root) {
    std::ifstream file(configPath(root), std::ios::binary);
    if (!file) return std::string();
    std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    const std::string key = "\"defaultVersion\"";
    size_t position = text.find(key);
    if (position == std::string::npos) return std::string();
    position += key.size();
    while (position < text.size() &&
           (text[position] == ' ' || text[position] == '\t' || text[position] == '\r' ||
            text[position] == '\n')) {
        ++position;
    }
    if (position >= text.size() || text[position] != ':') return std::string();
    ++position;
    while (position < text.size() &&
           (text[position] == ' ' || text[position] == '\t' || text[position] == '\r' ||
            text[position] == '\n')) {
        ++position;
    }
    if (position >= text.size() || text[position] != '"') return std::string();
    ++position;
    std::string value;
    while (position < text.size() && text[position] != '"') {
        if (text[position] == '\\' && position + 1 < text.size()) {
            ++position;
            value.push_back(text[position]);
        } else {
            value.push_back(text[position]);
        }
        ++position;
    }
    return trimText(value);
}

inline bool writeConfigDefault(const std::wstring& root, const std::string& version) {
    std::error_code ec;
    fs::create_directories(fs::path(root), ec);
    std::ofstream file(configPath(root), std::ios::binary | std::ios::trunc);
    if (!file) return false;
    file << "{\n  \"defaultVersion\": \"" << version << "\"\n}\n";
    return static_cast<bool>(file);
}

inline bool deleteConfig(const std::wstring& root) {
    std::error_code ec;
    fs::remove(configPath(root), ec);
    return !ec;
}

// Finds the nearest `.mkod-version` file walking from `startDir` to the root.
// Empty lines and lines starting with '#' are ignored. Returns the version
// request and stores the file path in `filePath` when found.
inline std::string readVersionFileUpwards(const std::wstring& startDir, std::wstring& filePath) {
    filePath.clear();
    std::error_code ec;
    fs::path dir = fs::absolute(fs::path(startDir), ec);
    if (ec) dir = fs::path(startDir);
    while (!dir.empty()) {
        const fs::path candidate = dir / L".mkod-version";
        if (fs::is_regular_file(candidate, ec) && !ec) {
            std::ifstream file(candidate);
            if (file) {
                std::string line;
                while (std::getline(file, line)) {
                    line = trimText(line);
                    if (line.empty() || line.front() == '#') continue;
                    filePath = candidate.wstring();
                    return line;
                }
            }
            filePath = candidate.wstring();
            return std::string();
        }
        const fs::path parent = dir.parent_path();
        if (parent == dir || parent.empty()) break;
        dir = parent;
    }
    return std::string();
}

inline bool writeVersionFile(const std::wstring& directory, const std::string& version) {
    const fs::path file = fs::path(directory) / L".mkod-version";
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out << version << "\n";
    return static_cast<bool>(out);
}

}  // namespace mkodver
