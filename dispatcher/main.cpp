// main.cpp - MKOD version dispatcher (installed as bin\mkod.exe and
// bin\markk.exe).
//
// The dispatcher selects one of the installed compiler versions under the MKOD
// installation root (<root>\1.0, <root>\1.0.2, ...), sets MKOD_STD /
// MKOD_RUNTIME_* for that version and starts its markk.exe. It also implements
// the version-management commands (versions, use, which, uninstall-version).
//
// It is a small standalone C++ program with the static CRT and no dependency
// on the MKOD runtime, so it starts even when no compiler is installed.
#include "../common/version.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <filesystem>
#include <iostream>
#include <memory>
#include <process.h>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using mkodver::InstalledVersion;

namespace {

constexpr wchar_t kDispatcherVersion[] = L"1.0.2";

HANDLE g_stdout = INVALID_HANDLE_VALUE;
HANDLE g_stderr = INVALID_HANDLE_VALUE;

std::wstring readEnvironment(const wchar_t* name) {
    DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
    if (size == 0) return std::wstring();
    std::wstring value(size, L'\0');
    const DWORD written = GetEnvironmentVariableW(name, value.data(), size);
    if (written == 0 || written >= size) return std::wstring();
    value.resize(written);
    return value;
}

std::wstring modulePath() {
    std::vector<wchar_t> buffer(MAX_PATH);
    for (;;) {
        const DWORD length =
            GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) return std::wstring();
        if (length < buffer.size() - 1) return std::wstring(buffer.data(), length);
        buffer.resize(buffer.size() * 2);
    }
}

std::wstring join(const std::wstring& left, const wchar_t* right) {
    return (fs::path(left) / right).wstring();
}

std::string toUtf8(const std::wstring& text) {
    if (text.empty()) return std::string();
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
    if (size <= 0) return std::string();
    std::string result(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), result.data(), size,
                        nullptr, nullptr);
    return result;
}

void writeStream(HANDLE stream, const std::wstring& text) {
    if (stream == nullptr || stream == INVALID_HANDLE_VALUE || text.empty()) return;
    DWORD mode = 0;
    if (GetConsoleMode(stream, &mode) != 0) {
        DWORD written = 0;
        WriteConsoleW(stream, text.c_str(), static_cast<DWORD>(text.size()), &written, nullptr);
        return;
    }
    const std::string utf8 = toUtf8(text);
    DWORD written = 0;
    WriteFile(stream, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
}

void writeUtf8(HANDLE stream, const std::string& utf8) {
    if (stream == nullptr || stream == INVALID_HANDLE_VALUE || utf8.empty()) return;
    DWORD mode = 0;
    if (GetConsoleMode(stream, &mode) != 0) {
        const int length = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                                               nullptr, 0);
        if (length > 0) {
            std::wstring wide(static_cast<size_t>(length), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(),
                                length);
            writeStream(stream, wide);
            return;
        }
    }
    DWORD written = 0;
    WriteFile(stream, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
}

void out(const std::wstring& text) { writeStream(g_stdout, text); }
void err(const std::wstring& text) { writeStream(g_stderr, text); }
void outLine(const std::wstring& text = std::wstring()) { out(text + L"\n"); }
void errLine(const std::wstring& text) { err(text + L"\n"); }

std::wstring trim(const std::wstring& text) {
    size_t begin = 0;
    while (begin < text.size() && iswspace(text[begin]) != 0) ++begin;
    size_t end = text.size();
    while (end > begin && iswspace(text[end - 1]) != 0) --end;
    return text.substr(begin, end - begin);
}

std::wstring lowerCase(std::wstring text) {
    for (wchar_t& ch : text) ch = static_cast<wchar_t>(towlower(ch));
    return text;
}

std::wstring defaultRoot() {
    std::wstring home = readEnvironment(L"MKOD_HOME");
    if (!home.empty()) return fs::path(home).lexically_normal().wstring();
    const std::wstring localAppData = readEnvironment(L"LOCALAPPDATA");
    if (!localAppData.empty()) return join(localAppData, L"mkod");
    const std::wstring self = modulePath();
    if (!self.empty()) {
        const fs::path binDir = fs::path(self).parent_path();
        return binDir.parent_path().wstring();
    }
    return std::wstring();
}

bool isMarkkName(const wchar_t* argv0) {
    if (argv0 == nullptr) return false;
    const std::wstring name = lowerCase(fs::path(argv0).filename().wstring());
    return name.rfind(L"markk", 0) == 0;
}

bool fileExists(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool directoryExists(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

std::string jsonEscape(const std::string& text) {
    std::string result;
    result.reserve(text.size() + 8);
    static const char* hex = "0123456789abcdef";
    for (unsigned char ch : text) {
        switch (ch) {
            case '"': result += "\\\""; break;
            case '\\': result += "\\\\"; break;
            case '\b': result += "\\b"; break;
            case '\f': result += "\\f"; break;
            case '\n': result += "\\n"; break;
            case '\r': result += "\\r"; break;
            case '\t': result += "\\t"; break;
            default:
                if (ch < 0x20) {
                    result += "\\u00";
                    result.push_back(hex[(ch >> 4) & 0xf]);
                    result.push_back(hex[ch & 0xf]);
                } else {
                    result.push_back(static_cast<char>(ch));
                }
                break;
        }
    }
    return result;
}

std::wstring readConsoleLine() {
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    if (input != INVALID_HANDLE_VALUE && input != nullptr && GetConsoleMode(input, &mode) != 0) {
        wchar_t buffer[1024] = {};
        DWORD read = 0;
        if (ReadConsoleW(input, buffer, 1023, &read, nullptr) == 0) return std::wstring();
        return trim(std::wstring(buffer, read));
    }
    if (input == INVALID_HANDLE_VALUE || input == nullptr) return std::wstring();
    std::string bytes;
    char chunk[256];
    DWORD read = 0;
    while (ReadFile(input, chunk, sizeof(chunk), &read, nullptr) != 0 && read > 0) {
        bytes.append(chunk, read);
        if (bytes.find('\n') != std::string::npos) break;
    }
    std::wstring wide;
    if (!bytes.empty()) {
        const int length = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()),
                                               nullptr, 0);
        if (length > 0) {
            wide.resize(static_cast<size_t>(length));
            MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), wide.data(),
                                length);
        }
    }
    return trim(wide);
}

bool promptYesNo(const std::wstring& question) {
    out(question + L" [y/N] ");
    const std::wstring answer = lowerCase(readConsoleLine());
    return !answer.empty() && answer.front() == L'y';
}

// ---------------------------------------------------------------------------
// User PATH (HKCU\Environment\Path) helpers, used when the last version is
// removed. The installer has its own copy; keeping the dispatcher independent
// from the installer is intentional.
// ---------------------------------------------------------------------------
std::wstring canonicalForCompare(std::wstring value) {
    value = trim(value);
    if (value.size() >= 2 && value.front() == L'"' && value.back() == L'"') {
        value = value.substr(1, value.size() - 2);
    }
    std::replace(value.begin(), value.end(), L'/', L'\\');
    while (value.size() > 3 && value.back() == L'\\') value.pop_back();
    return lowerCase(value);
}

std::vector<std::wstring> splitPathList(const std::wstring& value) {
    std::vector<std::wstring> parts;
    size_t start = 0;
    while (start <= value.size()) {
        size_t end = value.find(L';', start);
        if (end == std::wstring::npos) end = value.size();
        std::wstring part = trim(value.substr(start, end - start));
        if (!part.empty()) parts.push_back(part);
        if (end == value.size()) break;
        start = end + 1;
    }
    return parts;
}

bool queryUserPath(std::wstring& value, DWORD& type) {
    value.clear();
    type = REG_EXPAND_SZ;
    HKEY key = nullptr;
    LONG status = RegOpenKeyExW(HKEY_CURRENT_USER, L"Environment", 0, KEY_QUERY_VALUE, &key);
    if (status != ERROR_SUCCESS) return false;
    DWORD size = 0;
    status = RegQueryValueExW(key, L"Path", nullptr, &type, nullptr, &size);
    if (status == ERROR_FILE_NOT_FOUND) {
        RegCloseKey(key);
        return true;
    }
    if (status != ERROR_SUCCESS) {
        RegCloseKey(key);
        return false;
    }
    std::vector<wchar_t> buffer(size / sizeof(wchar_t) + 2, L'\0');
    status = RegQueryValueExW(key, L"Path", nullptr, &type,
                              reinterpret_cast<LPBYTE>(buffer.data()), &size);
    RegCloseKey(key);
    if (status != ERROR_SUCCESS) return false;
    value.assign(buffer.data(), wcsnlen(buffer.data(), buffer.size()));
    return true;
}

bool setUserPath(const std::wstring& value, DWORD type) {
    HKEY key = nullptr;
    LONG status = RegOpenKeyExW(HKEY_CURRENT_USER, L"Environment", 0,
                                KEY_QUERY_VALUE | KEY_SET_VALUE, &key);
    if (status != ERROR_SUCCESS) return false;
    status = RegSetValueExW(key, L"Path", 0, type,
                            reinterpret_cast<const BYTE*>(value.c_str()),
                            static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    if (status != ERROR_SUCCESS) return false;
    DWORD_PTR ignored = 0;
    SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
                        reinterpret_cast<LPARAM>(L"Environment"), SMTO_ABORTIFHUNG, 5000,
                        &ignored);
    return true;
}

bool removeFromUserPath(const std::wstring& directory, bool& removed) {
    removed = false;
    std::wstring value;
    DWORD type = REG_EXPAND_SZ;
    if (!queryUserPath(value, type)) return false;
    if (value.empty()) return true;
    const std::wstring needle = canonicalForCompare(directory);
    std::wstring updated;
    bool changed = false;
    for (const std::wstring& part : splitPathList(value)) {
        if (canonicalForCompare(part) == needle) {
            changed = true;
            continue;
        }
        if (!updated.empty()) updated += L';';
        updated += part;
    }
    if (!changed) return true;
    const DWORD newType =
        (type == REG_EXPAND_SZ || updated.find(L'%') != std::wstring::npos) ? REG_EXPAND_SZ
                                                                            : REG_SZ;
    if (!setUserPath(updated, newType)) return false;
    removed = true;
    return true;
}

// ---------------------------------------------------------------------------
// Version selection and process launch
// ---------------------------------------------------------------------------
struct Selection {
    const InstalledVersion* record = nullptr;
    std::string source;
    std::string request;
};

std::wstring wideVersion(const std::string& version) {
    return std::wstring(version.begin(), version.end());
}

bool selectVersion(const std::wstring& root, const std::vector<InstalledVersion>& versions,
                   const std::string& flagVersion, Selection& selection, std::string& error) {
    selection = Selection();
    std::string request;
    std::string source;
    if (!flagVersion.empty()) {
        request = flagVersion;
        source = "flag";
    } else {
        const std::wstring envVersion = trim(readEnvironment(L"MKOD_VERSION"));
        if (!envVersion.empty()) {
            request = toUtf8(envVersion);
            source = "env";
        } else {
            std::wstring versionFile;
            std::error_code ec;
            const fs::path cwd = fs::current_path(ec);
            const std::string fileRequest =
                mkodver::readVersionFileUpwards(ec ? std::wstring(L".") : cwd.wstring(), versionFile);
            if (!fileRequest.empty()) {
                request = fileRequest;
                source = "file";
            } else {
                const std::string configured = mkodver::readConfigDefault(root);
                if (!configured.empty()) {
                    request = configured;
                    source = "global";
                } else {
                    request = "latest";
                    source = "latest";
                }
            }
        }
    }

    std::string resolveError;
    const InstalledVersion* record = mkodver::findVersion(versions, request, resolveError);
    if (record == nullptr) {
        error = resolveError;
        return false;
    }
    selection.record = record;
    selection.source = source;
    selection.request = request;
    return true;
}

std::wstring sourceText(const std::string& source) {
    if (source == "flag") return L"flag (--use)";
    if (source == "env") return L"env (MKOD_VERSION)";
    if (source == "file") return L"file (.mkod-version)";
    if (source == "global") return L"global (config.json)";
    if (source == "latest") return L"latest";
    return std::wstring(source.begin(), source.end());
}

void setVersionEnvironment(const InstalledVersion& record, const std::string& source) {
    const fs::path dir(record.path);
    SetEnvironmentVariableW(L"MKOD_STD", (dir / L"std").wstring().c_str());
    SetEnvironmentVariableW(L"MKOD_RUNTIME_INCLUDE", (dir / L"runtime" / L"include").wstring().c_str());
    SetEnvironmentVariableW(L"MKOD_RUNTIME_LIB",
                            (dir / L"runtime" / L"lib" / L"mkod_rtlib.lib").wstring().c_str());
    SetEnvironmentVariableW(L"MKOD_RUNTIME_IMPORT_LIB",
                            (dir / L"runtime" / L"lib" / L"mkod_rt.lib").wstring().c_str());
    SetEnvironmentVariableW(L"MKOD_RUNTIME_DLL", (dir / L"mkod_rt.dll").wstring().c_str());
    SetEnvironmentVariableW(L"MKOD_VERSION_DIR", record.path.c_str());
    SetEnvironmentVariableW(L"MKOD_ACTIVE_VERSION", wideVersion(record.version).c_str());
    SetEnvironmentVariableW(L"MKOD_ACTIVE_VERSION_SOURCE", wideVersion(source).c_str());
}

// Quotes one argument for CreateProcessW's command line so the child CRT
// reconstructs the exact same argv element (including spaces and quotes).
std::wstring quoteWindowsArg(const std::wstring& arg) {
    if (arg.empty()) return L"\"\"";
    bool needsQuotes = false;
    for (wchar_t ch : arg) {
        if (ch == L' ' || ch == L'\t' || ch == L'"') {
            needsQuotes = true;
            break;
        }
    }
    if (!needsQuotes) return arg;
    std::wstring result;
    result.push_back(L'"');
    size_t backslashes = 0;
    for (wchar_t ch : arg) {
        if (ch == L'\\') {
            ++backslashes;
            continue;
        }
        if (ch == L'"') {
            result.append(backslashes * 2 + 1, L'\\');
            result.push_back(L'"');
            backslashes = 0;
            continue;
        }
        result.append(backslashes, L'\\');
        backslashes = 0;
        result.push_back(ch);
    }
    result.append(backslashes * 2, L'\\');
    result.push_back(L'"');
    return result;
}

int runSelected(const InstalledVersion& record, const std::vector<std::wstring>& args,
                const std::string& source) {
    if (record.mismatch) {
        errLine(L"warning: folder '" + record.folder + L"' contains VERSION.txt " +
                wideVersion(record.version) + L"; using VERSION.txt.");
    }
    const std::wstring compiler = (fs::path(record.path) / L"markk.exe").wstring();
    if (!fileExists(compiler)) {
        errLine(L"error MK6008: '" + compiler + L"' is missing; the installation is incomplete.");
        return 2;
    }
    setVersionEnvironment(record, source);

    std::wstring command = quoteWindowsArg(compiler);
    for (const std::wstring& arg : args) {
        command += L" ";
        command += quoteWindowsArg(arg);
    }
    std::vector<wchar_t> buffer(command.begin(), command.end());
    buffer.push_back(L'\0');

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION process{};
    if (CreateProcessW(compiler.c_str(), buffer.data(), nullptr, nullptr, TRUE, 0, nullptr,
                       nullptr, &startup, &process) == 0) {
        errLine(L"error MK6008: cannot start '" + compiler + L"'.");
        return 2;
    }
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD exitCode = 1;
    GetExitCodeProcess(process.hProcess, &exitCode);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return static_cast<int>(exitCode);
}

void printNotFound(const std::vector<InstalledVersion>& versions, const std::wstring& root,
                   const std::string& error) {
    errLine(L"error MK6008: " + std::wstring(error.begin(), error.end()));
    if (versions.empty()) {
        errLine(L"  No MKOD compiler is installed in '" + root + L"'.");
        errLine(L"  Install one with MKOD-<version>-Setup.exe (see README.md).");
        return;
    }
    outLine(L"  Installed versions:");
    for (const InstalledVersion& record : versions) {
        outLine(L"    " + wideVersion(record.version) + L"  (" + record.path + L")");
    }
    errLine(L"  Use 'mkod versions' to list them, 'mkod --use <version> ...' to pick one,");
    errLine(L"  or 'mkod use <version>' to make it the default.");
    errLine(L"  To install a missing version run MKOD-<version>-Setup.exe.");
}

void printUsage() {
    outLine(L"MKOD " + std::wstring(kDispatcherVersion) + L" version dispatcher");
    outLine();
    outLine(L"Usage:");
    outLine(L"  mkod [--use <version>] <command> [options]   run a compiler command");
    outLine(L"  mkod --use 1.0.2 run file.mkod");
    outLine();
    outLine(L"Version commands (handled by the dispatcher):");
    outLine(L"  mkod versions                 List installed compiler versions");
    outLine(L"  mkod versions --json          The same list as JSON");
    outLine(L"  mkod use <version>            Make a version the global default");
    outLine(L"  mkod use <version> --local    Write .mkod-version in the current folder");
    outLine(L"  mkod which                    Print the markk.exe of the selected version");
    outLine(L"  mkod uninstall-version <v>    Remove one installed version (--yes skips the prompt)");
    outLine(L"  mkod --version                Print dispatcher and selected compiler version");
    outLine();
    outLine(L"Version selected by: --use <version> > MKOD_VERSION > .mkod-version >");
    outLine(L"global default (config.json) > latest installed version.");
    outLine(L"Requests: exact (1.0.2), prefix (1.0), latest, stable.");
    outLine(L"Root: MKOD_HOME, otherwise %LOCALAPPDATA%\\mkod.");
}

void printVersions(const std::wstring& root, const std::vector<InstalledVersion>& versions,
                   bool asJson) {
    Selection selection;
    std::string error;
    const bool hasSelection = selectVersion(root, versions, std::string(), selection, error);
    const std::string globalDefault = mkodver::readConfigDefault(root);

    if (asJson) {
        std::string json = "{\n";
        json += "  \"root\": \"" + jsonEscape(toUtf8(root)) + "\",\n";
        json += "  \"dispatcherVersion\": \"" + jsonEscape(toUtf8(kDispatcherVersion)) + "\",\n";
        json += "  \"selected\": ";
        if (hasSelection && selection.record != nullptr) {
            json += "\"" + jsonEscape(selection.record->version) + "\",\n";
        } else {
            json += "null,\n";
        }
        json += "  \"selectedSource\": ";
        json += hasSelection ? "\"" + jsonEscape(selection.source) + "\",\n" : "null,\n";
        json += "  \"request\": ";
        json += hasSelection ? "\"" + jsonEscape(selection.request) + "\",\n" : "null,\n";
        json += "  \"error\": ";
        json += hasSelection ? "null,\n" : "\"" + jsonEscape(error) + "\",\n";
        json += "  \"default\": ";
        json += globalDefault.empty() ? "null,\n" : "\"" + jsonEscape(globalDefault) + "\",\n";
        json += "  \"versions\": [";
        for (size_t i = 0; i < versions.size(); ++i) {
            const InstalledVersion& record = versions[i];
            const bool selected = hasSelection && selection.record == &record;
            const bool isDefault =
                !globalDefault.empty() &&
                mkodver::compareVersionStrings(globalDefault, record.version) == 0;
            json += i == 0 ? "\n" : ",\n";
            json += "    {\n";
            json += "      \"version\": \"" + jsonEscape(record.version) + "\",\n";
            json += "      \"folder\": \"" + jsonEscape(toUtf8(record.folder)) + "\",\n";
            json += "      \"path\": \"" + jsonEscape(toUtf8(record.path)) + "\",\n";
            json += "      \"executable\": \"" +
                    jsonEscape(toUtf8((fs::path(record.path) / L"markk.exe").wstring())) + "\",\n";
            json += "      \"prerelease\": ";
            json += record.parsed.prerelease.empty() ? "false" : "true";
            json += ",\n      \"mismatch\": ";
            json += record.mismatch ? "true" : "false";
            json += ",\n      \"selected\": ";
            json += selected ? "true" : "false";
            json += ",\n      \"source\": ";
            if (selected) {
                json += "\"" + jsonEscape(selection.source) + "\"";
            } else if (isDefault) {
                json += "\"global\"";
            } else {
                json += "null";
            }
            json += ",\n      \"default\": ";
            json += isDefault ? "true" : "false";
            json += "\n    }";
        }
        json += versions.empty() ? "]\n}\n" : "\n  ]\n}\n";
        writeUtf8(g_stdout, json);
        return;
    }

    outLine(L"MKOD installation: " + root);
    if (versions.empty()) {
        outLine(L"No compiler versions are installed.");
        outLine(L"Install one with MKOD-<version>-Setup.exe.");
        return;
    }
    for (const InstalledVersion& record : versions) {
        const bool isSelected = hasSelection && selection.record == &record;
        const bool isDefault =
            !globalDefault.empty() &&
            mkodver::compareVersionStrings(globalDefault, record.version) == 0;
        std::wstring line = L"  ";
        line += isSelected ? L"* " : L"  ";
        line += wideVersion(record.version);
        while (line.size() < 22) line += L' ';
        line += L" " + record.path;
        if (isDefault) line += L"  [default]";
        if (isSelected) line += L"  <- " + sourceText(selection.source);
        if (record.mismatch) line += L"  [folder name differs]";
        outLine(line);
    }
    if (!hasSelection) {
        outLine();
        errLine(L"error MK6008: " + std::wstring(error.begin(), error.end()));
    }
}

// Splits "--use X" / "--use=X" / "--mkod-version X" / "-U X" out of the
// argument list. Returns false when the option is missing its value.
// Options after "--" or after "run <file>" belong to the program and are kept.
bool extractUseFlag(const std::vector<std::wstring>& args, std::string& version,
                    std::vector<std::wstring>& rest) {
    version.clear();
    rest.clear();
    bool afterDoubleDash = false;
    bool commandSeen = false;
    bool commandIsRun = false;
    bool runInputSeen = false;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& arg = args[i];
        const std::wstring lower = lowerCase(arg);
        if (afterDoubleDash) {
            rest.push_back(arg);
            continue;
        }
        if (arg == L"--") {
            afterDoubleDash = true;
            rest.push_back(arg);
            continue;
        }
        const bool programArgument = commandIsRun && runInputSeen;
        if (!programArgument &&
            (lower == L"--use" || lower == L"--mkod-version" || lower == L"-u")) {
            if (i + 1 >= args.size()) {
                errLine(L"error MK6008: option '" + arg + L"' expects a version.");
                return false;
            }
            version = toUtf8(args[++i]);
            continue;
        }
        if (!programArgument && lower.rfind(L"--use=", 0) == 0) {
            version = toUtf8(arg.substr(6));
            continue;
        }
        if (!programArgument && lower.rfind(L"--mkod-version=", 0) == 0) {
            version = toUtf8(arg.substr(15));
            continue;
        }
        rest.push_back(arg);
        if (!commandSeen) {
            if (!arg.empty() && arg[0] != L'-') {
                commandSeen = true;
                commandIsRun = lower == L"run";
            }
        } else if (commandIsRun && !runInputSeen && !arg.empty() && arg[0] != L'-') {
            runInputSeen = true;
        }
    }
    return true;
}

bool versionIsDirectoryName(const std::wstring& folder) {
    for (wchar_t ch : folder) {
        if (ch == L'.' || ch == L'-' || ch == L'_' || ch == L'+') continue;
        if (ch >= L'0' && ch <= L'9') continue;
        if (ch >= L'a' && ch <= L'z') continue;
        if (ch >= L'A' && ch <= L'Z') continue;
        return false;
    }
    return !folder.empty();
}

int uninstallVersion(const std::wstring& root, std::vector<InstalledVersion>& versions,
                     const std::wstring& request, bool assumeYes) {
    std::string error;
    const InstalledVersion* record = nullptr;
    const std::string requestUtf8 = toUtf8(request);
    for (const InstalledVersion& candidate : versions) {
        if (lowerCase(candidate.folder) == lowerCase(request)) {
            record = &candidate;
            break;
        }
    }
    if (record == nullptr) record = mkodver::findVersion(versions, requestUtf8, error);
    if (record == nullptr) {
        errLine(L"error MK6008: " + std::wstring(error.begin(), error.end()));
        return 2;
    }
    const InstalledVersion target = *record;
    const std::wstring targetPath = target.path;
    if (!versionIsDirectoryName(target.folder)) {
        errLine(L"error MK6008: refusing to remove '" + targetPath +
                L"': the folder name is not a version.");
        return 2;
    }
    if (!assumeYes) {
        if (!promptYesNo(L"Remove MKOD " + wideVersion(target.version) + L" from '" + targetPath + L"'?")) {
            outLine(L"Removal cancelled.");
            return 1;
        }
    }

    std::error_code ec;
    fs::remove_all(fs::path(targetPath), ec);
    if (ec) {
        errLine(L"error MK6008: cannot remove '" + targetPath + L"': " +
                std::wstring(ec.message().begin(), ec.message().end()));
        return 1;
    }
    outLine(L"Removed MKOD " + wideVersion(target.version) + L" (" + targetPath + L").");

    versions.erase(std::remove_if(versions.begin(), versions.end(),
                                  [&](const InstalledVersion& candidate) {
                                      return candidate.path == targetPath;
                                  }),
                   versions.end());
    if (versions.empty()) {
        // Last version: remove the dispatcher and its PATH entry. The install
        // root, config and this executable itself are removed best-effort; a
        // later path lookup simply fails instead of pointing at a stale folder.
        const std::wstring binDir = join(root, L"bin");
        bool removedPath = false;
        removeFromUserPath(binDir, removedPath);
        if (removedPath) outLine(L"Removed the user PATH entry for '" + binDir + L"'.");
        fs::remove(mkodver::configPath(root), ec);
        for (const wchar_t* name : {L"mkod.exe", L"markk.exe"}) {
            std::error_code removeError;
            fs::remove(fs::path(binDir) / name, removeError);
        }
        fs::remove(fs::path(binDir), ec);
        fs::remove(fs::path(root), ec);
        outLine(L"No MKOD versions remain; the dispatcher and PATH entry were removed.");
        return 0;
    }

    const std::string globalDefault = mkodver::readConfigDefault(root);
    if (!globalDefault.empty() &&
        mkodver::compareVersionStrings(globalDefault, target.version) == 0) {
        if (mkodver::writeConfigDefault(root, versions.front().version)) {
            outLine(L"The default version is now " + wideVersion(versions.front().version) + L".");
        }
    }
    return 0;
}

int useVersion(const std::wstring& root, const std::vector<InstalledVersion>& versions,
               const std::wstring& request, bool local) {
    std::string error;
    const InstalledVersion* record = mkodver::findVersion(versions, toUtf8(request), error);
    if (record == nullptr) {
        errLine(L"error MK6008: " + std::wstring(error.begin(), error.end()));
        if (!versions.empty()) {
            outLine(L"  Installed versions:");
            for (const InstalledVersion& candidate : versions) {
                outLine(L"    " + wideVersion(candidate.version) + L"  (" + candidate.path + L")");
            }
        }
        return 2;
    }
    if (local) {
        std::error_code ec;
        const fs::path cwd = fs::current_path(ec);
        if (ec) {
            errLine(L"error MK6008: cannot determine the current directory.");
            return 1;
        }
        if (!mkodver::writeVersionFile(cwd.wstring(), record->version)) {
            errLine(L"error MK6008: cannot write '.mkod-version' in '" + cwd.wstring() + L"'.");
            return 1;
        }
        outLine(L"Wrote .mkod-version: " + wideVersion(record->version) + L" (for "
                + cwd.wstring() + L").");
        return 0;
    }
    if (!mkodver::writeConfigDefault(root, record->version)) {
        errLine(L"error MK6008: cannot write '" + mkodver::configPath(root).wstring() + L"'.");
        return 1;
    }
    outLine(L"Global default MKOD version: " + wideVersion(record->version) + L".");
    return 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    g_stdout = GetStdHandle(STD_OUTPUT_HANDLE);
    g_stderr = GetStdHandle(STD_ERROR_HANDLE);

    std::vector<std::wstring> rawArgs;
    for (int i = 1; i < argc; ++i) rawArgs.emplace_back(argv[i]);
    const bool calledAsMarkk = isMarkkName(argc > 0 ? argv[0] : nullptr);

    // `markk --help` keeps printing the compiler help; every other command is
    // routed through the same selection logic as `mkod`.
    const std::wstring root = defaultRoot();
    std::vector<InstalledVersion> versions = mkodver::scanRoot(root);

    std::string flagVersion;
    std::vector<std::wstring> args;
    if (!extractUseFlag(rawArgs, flagVersion, args)) return 2;

    const std::wstring command = args.empty() ? std::wstring() : lowerCase(args[0]);

    if (!calledAsMarkk) {
        if (command == L"--help" || command == L"-h" || command == L"help") {
            printUsage();
            return 0;
        }
        if (command == L"versions" || command == L"list") {
            bool json = false;
            for (size_t i = 1; i < args.size(); ++i) {
                if (lowerCase(args[i]) == L"--json") json = true;
            }
            printVersions(root, versions, json);
            return 0;
        }
        if (command == L"use") {
            bool local = false;
            std::wstring request;
            for (size_t i = 1; i < args.size(); ++i) {
                const std::wstring lower = lowerCase(args[i]);
                if (lower == L"--local") {
                    local = true;
                } else if (lower == L"--global") {
                    local = false;
                } else if (request.empty() && !args[i].empty() && args[i][0] != L'-') {
                    request = args[i];
                }
            }
            if (request.empty()) {
                errLine(L"error MK6008: 'mkod use' needs a version, e.g. 'mkod use 1.0.2' or "
                        L"'mkod use 1.0 --local'.");
                return 2;
            }
            return useVersion(root, versions, request, local);
        }
        if (command == L"which") {
            Selection selection;
            std::string error;
            if (!selectVersion(root, versions, flagVersion, selection, error)) {
                printNotFound(versions, root, error);
                return 2;
            }
            if (selection.record->mismatch) {
                errLine(L"warning: folder '" + selection.record->folder +
                        L"' contains VERSION.txt " + wideVersion(selection.record->version) +
                        L"; using VERSION.txt.");
            }
            outLine((fs::path(selection.record->path) / L"markk.exe").wstring());
            return 0;
        }
        if (command == L"uninstall-version") {
            bool assumeYes = false;
            std::wstring request;
            for (size_t i = 1; i < args.size(); ++i) {
                const std::wstring lower = lowerCase(args[i]);
                if (lower == L"--yes" || lower == L"-y") {
                    assumeYes = true;
                } else if (request.empty() && !args[i].empty() && args[i][0] != L'-') {
                    request = args[i];
                }
            }
            if (request.empty()) {
                errLine(L"error MK6008: 'mkod uninstall-version' needs a version.");
                return 2;
            }
            return uninstallVersion(root, versions, request, assumeYes);
        }
    }

    Selection selection;
    std::string selectionError;
    if (!selectVersion(root, versions, flagVersion, selection, selectionError)) {
        printNotFound(versions, root, selectionError);
        return 2;
    }

    if (args.empty()) {
        // `mkod` / `markk` without arguments: behave like the compilers do.
        if (!calledAsMarkk) {
            printUsage();
            return 1;
        }
        return runSelected(*selection.record, args, selection.source);
    }
    if (command == L"--version" || command == L"-v" || command == L"version") {
        outLine(L"MKOD " + std::wstring(kDispatcherVersion) + L" (dispatcher)");
        outLine(L"Compiler: " + wideVersion(selection.record->version) + L" ("
                + (fs::path(selection.record->path) / L"markk.exe").wstring() + L")");
        outLine(L"Selected by: " + sourceText(selection.source));
        return 0;
    }
    if (command == L"--help" || command == L"-h" || command == L"help") {
        printUsage();
        return 0;
    }

    return runSelected(*selection.record, args, selection.source);
}



