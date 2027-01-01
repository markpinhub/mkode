// MKOD 1.0.7 console installer.
//
// Installs a ready-to-use MKOD 1.0.7 tree (markk.exe, mkod.cmd / markk.cmd, std\,
// runtime\, mkod_rt.dll, examples\, tools\shader\, README.md, LICENSE) into
// %LOCALAPPDATA%\mkod\1.0.7 by default, can append that folder to the per-user
// PATH (HKCU\Environment) so "mkod" works from cmd.exe / PowerShell, and can
// remove everything again.
//
// The distribution payload is embedded in this executable as a stored (ZIP
// method 0) archive in the RCDATA resource with id 1. installer/
// build_installer.ps1 generates the archive and the resource, then links the
// finished setup executable; no external tools are needed at run time.

#include <windows.h>
#include <shellapi.h>

#include "../common/version.hpp"
#include "../common/editors.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr wchar_t kInstallerVersion[] = L"1.0.7";
constexpr wchar_t kVersion[] = L"1.0.7";
// The banner, the help text and the confirmation prompts are built from
// kVersion, so a version bump cannot leave a stale "MKOD <old> Setup" behind.
const std::wstring kAppName = std::wstring(L"MKOD ") + kVersion + L" Setup";
constexpr int kPayloadResourceId = 1;

HANDLE g_stdout = INVALID_HANDLE_VALUE;
HANDLE g_stderr = INVALID_HANDLE_VALUE;

std::string toUtf8(const std::wstring& text) {
    if (text.empty()) return std::string();
    int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                   nullptr, 0, nullptr, nullptr);
    if (size <= 0) return std::string();
    std::string result(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                        result.data(), size, nullptr, nullptr);
    return result;
}

std::wstring ansiToWide(const std::string& text) {
    if (text.empty()) return std::wstring();
    int size = MultiByteToWideChar(CP_ACP, 0, text.c_str(), static_cast<int>(text.size()),
                                   nullptr, 0);
    if (size <= 0) return std::wstring();
    std::wstring result(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_ACP, 0, text.c_str(), static_cast<int>(text.size()),
                        result.data(), size);
    return result;
}

std::wstring utf8ToWide(const uint8_t* data, size_t size) {
    if (size == 0) return std::wstring();
    int written = MultiByteToWideChar(CP_UTF8, 0, reinterpret_cast<const char*>(data),
                                      static_cast<int>(size), nullptr, 0);
    if (written <= 0) {
        written = MultiByteToWideChar(CP_ACP, 0, reinterpret_cast<const char*>(data),
                                      static_cast<int>(size), nullptr, 0);
        if (written <= 0) return std::wstring();
        std::wstring result(static_cast<size_t>(written), L'\0');
        MultiByteToWideChar(CP_ACP, 0, reinterpret_cast<const char*>(data),
                            static_cast<int>(size), result.data(), written);
        return result;
    }
    std::wstring result(static_cast<size_t>(written), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, reinterpret_cast<const char*>(data),
                        static_cast<int>(size), result.data(), written);
    return result;
}

void writeStream(HANDLE stream, const std::wstring& text) {
    if (stream == INVALID_HANDLE_VALUE) return;
    DWORD mode = 0;
    if (GetConsoleMode(stream, &mode) != 0) {
        DWORD written = 0;
        WriteConsoleW(stream, text.c_str(), static_cast<DWORD>(text.size()), &written, nullptr);
    } else {
        std::string utf8 = toUtf8(text);
        DWORD written = 0;
        WriteFile(stream, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
    }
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

std::wstring formatSize(uint64_t bytes) {
    wchar_t buffer[64];
    if (bytes >= 1024ull * 1024ull) {
        swprintf_s(buffer, L"%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else if (bytes >= 1024ull) {
        swprintf_s(buffer, L"%.1f KB", static_cast<double>(bytes) / 1024.0);
    } else {
        swprintf_s(buffer, L"%llu bytes", static_cast<unsigned long long>(bytes));
    }
    return std::wstring(buffer);
}

std::wstring firstLineOf(const std::wstring& text) {
    size_t end = text.find_first_of(L"\r\n");
    std::wstring line = end == std::wstring::npos ? text : text.substr(0, end);
    return trim(line);
}

}  // namespace

namespace {

struct Options {
    std::wstring installDir;
    std::wstring rootDir;
    bool assumeYes = false;
    bool addPath = false;
    bool noPath = false;
    bool installExtensions = false;
    bool noExtensions = false;
    // MKOD 1.0.6: component selection. `compiler`, `std` and `runtime` are
    // always installed; `examples`, `docs` and `editors` can be left out.
    bool componentsChosen = false;
    bool examples = true;
    bool docs = true;
    bool editors = true;
    // MKOD 1.0.6: editor selection. Empty means every editor that is found.
    std::vector<std::wstring> editorList;
    bool uninstall = false;
    std::wstring uninstallVersion;
    bool uninstallAll = false;
    bool setDefault = false;
    bool list = false;
    bool help = false;
    bool version = false;
};

// Splits a comma separated option value ("a,b" -> {"a", "b"}).
std::vector<std::wstring> splitList(const std::wstring& value) {
    std::vector<std::wstring> items;
    std::wstring current;
    for (size_t i = 0; i <= value.size(); ++i) {
        const wchar_t ch = i < value.size() ? value[i] : L',';
        if (ch == L',' || ch == L';') {
            const std::wstring item = lowerCase(trim(current));
            if (!item.empty()) items.push_back(item);
            current.clear();
        } else {
            current.push_back(ch);
        }
    }
    return items;
}

// MKOD 1.0.6: the optional parts of the payload a user can leave out. The
// compiler, the standard library and the runtime are always installed.
bool applyComponentList(const std::wstring& value, Options& options) {
    const std::vector<std::wstring> items = splitList(value);
    if (items.empty()) {
        errLine(L"error: --components expects a list (examples,docs,editors)");
        return false;
    }
    // The first list replaces the default ("everything"): `--components docs`
    // installs the documents only, `--components all` restores the default.
    if (!options.componentsChosen) {
        options.examples = false;
        options.docs = false;
        options.editors = false;
    }
    for (const std::wstring& item : items) {
        if (item == L"all") {
            options.componentsChosen = true;
            options.examples = true;
            options.docs = true;
            options.editors = true;
        } else if (item == L"none") {
            options.examples = false;
            options.docs = false;
            options.editors = false;
        } else if (item == L"examples") {
            options.examples = true;
        } else if (item == L"docs") {
            options.docs = true;
        } else if (item == L"editors" || item == L"extensions") {
            options.editors = true;
        } else if (item == L"compiler" || item == L"std" || item == L"runtime") {
            // Always installed; accepted so a full list can be written out.
        } else if (item == L"no-examples") {
            options.examples = false;
        } else if (item == L"no-docs") {
            options.docs = false;
        } else if (item == L"no-editors" || item == L"no-extensions") {
            options.editors = false;
        } else {
            errLine(L"error: unknown component '" + item +
                    L"' (expected examples, docs, editors, all or none)");
            return false;
        }
    }
    options.componentsChosen = true;
    return true;
}

// MKOD 1.0.6: the editors setup knows how to configure. The VS Code family
// (Visual Studio Code, Insiders, Cursor, VSCodium, Windsurf) installs the VSIX
// package through its launcher; the drop-in editors (JetBrains IDEs, Neovim,
// Vim, Sublime Text, Notepad++, Kate, Zed, Helix, Emacs) get configuration
// files from `extensions\<editor>\` that start `markk lsp`. Visual Studio is
// VSIX-only: setup writes no configuration file for it, it only deletes the
// obsolete `mkod-lsp.json` descriptor an earlier 1.0.6 build wrote, and the
// MKOD.VisualStudio package is installed with VSIXInstaller.exe.
bool isKnownEditor(const std::wstring& id) { return mkoded::isEditorId(id); }

bool applyEditorList(const std::wstring& value, Options& options) {
    const std::vector<std::wstring> items = splitList(value);
    if (items.empty()) {
        errLine(L"error: --editors expects a list (vscode,insiders,cursor,codium,windsurf,"
                L"jetbrains,visualstudio,neovim,vim,sublime,notepadpp,kate,zed,helix,emacs,none)");
        return false;
    }
    for (const std::wstring& item : items) {
        if (item == L"all") {
            options.editorList.clear();
        } else if (item == L"none") {
            options.noExtensions = true;
        } else if (isKnownEditor(item)) {
            options.editorList.push_back(item);
        } else {
            errLine(L"error: unknown editor '" + item +
                    L"' (expected vscode, insiders, cursor, codium, windsurf, jetbrains, "
                    L"visualstudio, neovim, vim, sublime, notepadpp, kate, zed, helix, emacs, "
                    L"all or none)");
            return false;
        }
    }
    return true;
}

void printUsage() {
    outLine(kAppName + L" - console installer for the MKOD " + kVersion + L" toolchain");
    outLine();
    outLine(L"Usage: MKOD-" + std::wstring(kVersion) + L"-Setup.exe [options]");
    outLine();
    outLine(L"Options:");
    outLine(L"  --dir <path>     Version folder (default: <root>\\" + std::wstring(kVersion) + L")");
    outLine(L"  --root <path>    Installation root holding versions, bin\\ and config.json");
    outLine(L"                   (default: MKOD_HOME, otherwise %LOCALAPPDATA%\\mkod)");
    outLine(L"  --yes, -y        Unattended: install and add <root>\\bin to PATH");
    outLine(L"  --path           Add <root>\\bin to the user PATH without asking");
    outLine(L"  --no-path        Leave the user PATH untouched");
    outLine(L"  --set-default    Make this version the global default (config.json)");
    outLine(L"  --extensions     Install the MKOD language support without asking");
    outLine(L"  --no-extensions  Do not install or remove IDE support");
    outLine(L"  --components <list>  Comma separated parts to install: examples, docs,");
    outLine(L"                   editors (default: all). compiler, std and runtime are");
    outLine(L"                   always installed.");
    outLine(L"  --editors <list> Editors to configure: vscode, insiders, cursor, codium,");
    outLine(L"                   windsurf, jetbrains, visualstudio, neovim, vim, sublime,");
    outLine(L"                   notepadpp, kate, zed, helix, emacs, all or none");
    outLine(L"                   (default: every detected editor)");
    outLine(L"  --list           List installed versions in the root");
    outLine(L"  --uninstall [v]  Remove one version (default: this version folder)");
    outLine(L"  --uninstall-all  Remove every installed version, bin\\, PATH entry and config.json");
    outLine(L"  --version        Print the installer version");
    outLine(L"  --help, -h       Show this help");
    outLine();
    outLine(L"Installs this version into <root>\\<version>\\ and installs/updates the");
    outLine(L"version dispatcher in <root>\\bin\\ (mkod.exe and markk.exe). Only");
    outLine(L"<root>\\bin is added to PATH; older direct version folders on PATH are");
    outLine(L"replaced. Other installed versions are left untouched.");
    outLine(L"When an editor is detected (Visual Studio Code, Insiders, Cursor, VSCodium,");
    outLine(L"Windsurf, JetBrains IDEs, Visual Studio, Neovim, Vim, Sublime Text, Notepad++,");
    outLine(L"Kate, Zed, Helix, Emacs), setup can configure it: the VS Code family gets");
    outLine(L"the bundled MKOD extension package, the other editors get configuration files");
    outLine(L"that start 'markk lsp'. Visual Studio is VSIX-only: setup writes no");
    outLine(L"configuration file for it (an obsolete mkod-lsp.json is deleted) and the");
    outLine(L"MKOD.VisualStudio package is installed with VSIXInstaller.exe. Foreign");
    outLine(L"settings are backed up as *.mkod-backup and uninstall removes only what MKOD");
    outLine(L"wrote. Open a new terminal after setup to pick up PATH.");
}

bool parseArguments(int argc, wchar_t** argv, Options& options) {
    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        if (arg == L"--help" || arg == L"-h" || arg == L"-?" || arg == L"/?") {
            options.help = true;
        } else if (arg == L"--version" || arg == L"-V") {
            options.version = true;
        } else if (arg == L"--yes" || arg == L"-y") {
            options.assumeYes = true;
        } else if (arg == L"--path") {
            options.addPath = true;
        } else if (arg == L"--no-path") {
            options.noPath = true;
        } else if (arg == L"--set-default") {
            options.setDefault = true;
        } else if (arg == L"--list") {
            options.list = true;
        } else if (arg == L"--uninstall-all") {
            options.uninstallAll = true;
        } else if (arg == L"--extensions" || arg == L"/extensions") {
            options.installExtensions = true;
        } else if (arg == L"--no-extensions" || arg == L"/no-extensions" ||
                   arg == L"--no-editors" || arg == L"/no-editors") {
            options.noExtensions = true;
        } else if (arg == L"--components" || arg == L"/components") {
            if (i + 1 >= argc) {
                errLine(L"error: --components expects a list (examples,docs,editors)");
                return false;
            }
            if (!applyComponentList(argv[++i], options)) return false;
        } else if (arg.rfind(L"--components=", 0) == 0) {
            if (!applyComponentList(arg.substr(13), options)) return false;
        } else if (arg == L"--editors" || arg == L"/editors") {
            if (i + 1 >= argc) {
                errLine(L"error: --editors expects a list (vscode,insiders,cursor,codium,none)");
                return false;
            }
            if (!applyEditorList(argv[++i], options)) return false;
        } else if (arg.rfind(L"--editors=", 0) == 0) {
            if (!applyEditorList(arg.substr(10), options)) return false;
        } else if (arg == L"--uninstall" || arg == L"/uninstall") {
            options.uninstall = true;
            if (i + 1 < argc && argv[i + 1][0] != L'-' && argv[i + 1][0] != L'/') {
                options.uninstallVersion = argv[++i];
            }
        } else if (arg == L"--dir" || arg == L"/dir") {
            if (i + 1 >= argc) {
                errLine(L"error: --dir expects a directory path");
                return false;
            }
            options.installDir = argv[++i];
        } else if (arg.rfind(L"--dir=", 0) == 0) {
            options.installDir = arg.substr(6);
        } else if (arg.rfind(L"/dir=", 0) == 0) {
            options.installDir = arg.substr(5);
        } else if (arg == L"--root" || arg == L"/root") {
            if (i + 1 >= argc) {
                errLine(L"error: --root expects a directory path");
                return false;
            }
            options.rootDir = argv[++i];
        } else if (arg.rfind(L"--root=", 0) == 0) {
            options.rootDir = arg.substr(7);
        } else {
            errLine(L"error: unknown option '" + arg + L"'");
            errLine(L"run MKOD-" + std::wstring(kVersion) + L"-Setup.exe --help for usage");
            return false;
        }
    }
    if (options.addPath && options.noPath) {
        errLine(L"error: --path and --no-path cannot be combined");
        return false;
    }
    if (options.installExtensions && options.noExtensions) {
        errLine(L"error: --extensions and --no-extensions cannot be combined");
        return false;
    }
    if (options.uninstall && options.uninstallAll) {
        errLine(L"error: --uninstall and --uninstall-all cannot be combined");
        return false;
    }
    return true;
}

std::wstring defaultRootDir() {
    // MKOD_HOME overrides the default root, matching the dispatcher and the
    // VS Code extension (mkod.installRoot > MKOD_HOME > %LOCALAPPDATA%\mkod).
    wchar_t home[MAX_PATH * 2] = {};
    DWORD homeLength = GetEnvironmentVariableW(L"MKOD_HOME", home,
                                               static_cast<DWORD>(std::size(home)));
    if (homeLength > 0 && homeLength < std::size(home)) {
        std::error_code homeEc;
        fs::path normalized = fs::absolute(fs::path(std::wstring(home, homeLength)), homeEc);
        if (!homeEc) return normalized.lexically_normal().wstring();
        return std::wstring(home, homeLength);
    }
    wchar_t buffer[MAX_PATH * 2] = {};
    DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer,
                                           static_cast<DWORD>(std::size(buffer)));
    std::wstring base;
    if (length > 0 && length < std::size(buffer)) {
        base.assign(buffer, length);
    } else {
        wchar_t profile[MAX_PATH * 2] = {};
        DWORD profileLength = GetEnvironmentVariableW(L"USERPROFILE", profile,
                                                     static_cast<DWORD>(std::size(profile)));
        if (profileLength > 0 && profileLength < std::size(profile)) {
            base.assign(profile, profileLength);
            base += L"\\AppData\\Local";
        } else {
            base = L".";
        }
    }
    return base + L"\\mkod";
}

std::wstring defaultInstallDir() { return defaultRootDir() + L"\\" + kVersion; }

std::wstring makeAbsolute(const std::wstring& path) {
    std::error_code ec;
    fs::path absolute = fs::absolute(fs::path(path), ec);
    if (ec) return path;
    return absolute.lexically_normal().wstring();
}

std::wstring stripTrailingSeparators(std::wstring path) {
    while (path.size() > 3 && (path.back() == L'\\' || path.back() == L'/')) path.pop_back();
    return path;
}

bool promptYesNo(const std::wstring& question, bool defaultYes) {
    out(question);
    out(defaultYes ? L" [Y/n] " : L" [y/N] ");
    std::string line;
    if (!std::getline(std::cin, line)) {
        outLine();
        return defaultYes;
    }
    size_t begin = line.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) return defaultYes;
    return line[begin] == 'y' || line[begin] == 'Y';
}

std::string captureCommand(const std::wstring& commandLine) {
    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = sizeof(attributes);
    attributes.bInheritHandle = TRUE;
    HANDLE readPipe = nullptr;
    HANDLE writePipe = nullptr;
    if (CreatePipe(&readPipe, &writePipe, &attributes, 0) == 0) return std::string();
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = writePipe;
    startup.hStdError = writePipe;

    PROCESS_INFORMATION process{};
    std::vector<wchar_t> commandBuffer(commandLine.begin(), commandLine.end());
    commandBuffer.push_back(L'\0');

    std::string output;
    if (CreateProcessW(nullptr, commandBuffer.data(), nullptr, nullptr, TRUE,
                       CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process) != 0) {
        CloseHandle(writePipe);
        writePipe = nullptr;
        char chunk[512];
        DWORD read = 0;
        while (ReadFile(readPipe, chunk, sizeof(chunk), &read, nullptr) != 0 && read > 0) {
            output.append(chunk, read);
        }
        WaitForSingleObject(process.hProcess, 15000);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
    if (writePipe != nullptr) CloseHandle(writePipe);
    CloseHandle(readPipe);
    return output;
}

std::wstring readEnvironment(const wchar_t* name) {
    wchar_t buffer[32768];
    const DWORD length = GetEnvironmentVariableW(name, buffer, static_cast<DWORD>(std::size(buffer)));
    if (length == 0 || length >= std::size(buffer)) return std::wstring();
    return std::wstring(buffer, length);
}

bool fileExists(const std::wstring& path) {
    if (path.empty()) return false;
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

std::wstring quoteArg(const std::wstring& value) {
    return L"\"" + value + L"\"";
}

// Builds cmd.exe /d /s /c "call "<script>" <arguments>" so a .cmd launcher such
// as code.cmd can be started without spawning an intermediate shell window.
// MKOD 1.0.6: the `call` matters - without it cmd starts a batch file
// asynchronously, does not wait for it and reports exit code 0, so a failed
// `--install-extension` looked like a success.
std::wstring shellCommand(const std::wstring& script, const std::wstring& arguments) {
    std::wstring command = L"cmd.exe /d /s /c \"call \"";
    command += script;
    command += L"\"";
    if (!arguments.empty()) {
        command += L" ";
        command += arguments;
    }
    command += L"\"";
    return command;
}

struct ProcessResult {
    bool started = false;
    DWORD exitCode = 1;
    std::string output;
};

ProcessResult runProcess(const std::wstring& commandLine, DWORD timeoutMs) {
    ProcessResult result;
    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = sizeof(attributes);
    attributes.bInheritHandle = TRUE;
    HANDLE readPipe = nullptr;
    HANDLE writePipe = nullptr;
    if (CreatePipe(&readPipe, &writePipe, &attributes, 0) == 0) return result;
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = writePipe;
    startup.hStdError = writePipe;

    PROCESS_INFORMATION process{};
    std::vector<wchar_t> commandBuffer(commandLine.begin(), commandLine.end());
    commandBuffer.push_back(L'\0');
    if (CreateProcessW(nullptr, commandBuffer.data(), nullptr, nullptr, TRUE,
                       CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process) == 0) {
        CloseHandle(readPipe);
        CloseHandle(writePipe);
        return result;
    }
    result.started = true;
    CloseHandle(writePipe);

    char chunk[512];
    DWORD read = 0;
    while (ReadFile(readPipe, chunk, sizeof(chunk), &read, nullptr) != 0 && read > 0) {
        result.output.append(chunk, read);
    }
    CloseHandle(readPipe);

    const DWORD wait = WaitForSingleObject(process.hProcess, timeoutMs);
    if (wait == WAIT_TIMEOUT) {
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, 2000);
    }
    DWORD exitCode = 1;
    if (GetExitCodeProcess(process.hProcess, &exitCode) == 0) exitCode = 1;
    result.exitCode = exitCode;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return result;
}

std::wstring commandOutputText(const std::string& output) {
    return utf8ToWide(reinterpret_cast<const uint8_t*>(output.data()), output.size());
}

// Returns the first line that starts with a digit; used for "code --version"
// so that stray warnings written to stderr are not mistaken for the version.
std::wstring firstVersionLine(const std::wstring& text) {
    size_t start = 0;
    while (start <= text.size()) {
        const size_t end = text.find_first_of(L"\r\n", start);
        const std::wstring line =
            trim(text.substr(start, end == std::wstring::npos ? std::wstring::npos : end - start));
        if (!line.empty() && iswdigit(line.front()) != 0) return line;
        if (end == std::wstring::npos) break;
        start = end + 1;
    }
    return std::wstring();
}

struct EditorInfo {
    std::wstring id;        // vscode, windsurf, jetbrains, neovim, ...
    std::wstring label;     // "Visual Studio Code", "Neovim", ...
    std::wstring launcher;  // VSIX launcher or the drop-in configuration folder
    std::wstring version;
    bool files = false;     // drop-in editor (no VSIX launcher)
    bool package = false;   // VSIX-only editor (Visual Studio): no files written
};

std::wstring editorLabel(const std::wstring& id) { return mkoded::editorLabel(id); }

// MKOD 1.0.6: every editor is looked for on its own through the shared engine
// (common/editors.hpp): the VS Code family by its launcher, the drop-in
// editors by their per-user configuration folder and Visual Studio
// (EditorKind::Package) by the profile that holds its obsolete descriptor. The
// launcher's version is read with `<launcher> --version`.
bool findEditor(const std::wstring& id, EditorInfo& info) {
    info = EditorInfo();
    info.id = id;
    info.label = editorLabel(id);
    const mkoded::EditorDef* def = mkoded::findEditorDef(id);
    if (def == nullptr) return false;
    const mkoded::EditorPresence presence = mkoded::detectPresence(id);
    if (!presence.found) return false;
    if (def->kind == mkoded::EditorKind::Files) {
        info.files = true;
        info.launcher = presence.configBase;
        return true;
    }
    if (def->kind == mkoded::EditorKind::Package) {
        // Visual Studio is VSIX-only: the profile path is only used to find and
        // delete the obsolete mkod-lsp.json descriptor.
        info.package = true;
        info.launcher = presence.configBase;
        return true;
    }
    info.launcher = presence.launcher;
    const ProcessResult version = runProcess(shellCommand(info.launcher, L"--version"), 20000);
    if (version.started && version.exitCode == 0) {
        info.version = firstVersionLine(commandOutputText(version.output));
    }
    return true;
}

// The wording used in the setup log: the drop-in editors are configured with
// files, the VS Code family gets a VSIX package and Visual Studio is VSIX-only.
std::wstring editorWhat(const EditorInfo& info) {
    if (info.package) return L"MKOD.VisualStudio extension (VSIX-only)";
    return info.files ? L"MKOD LSP configuration" : L"MKOD extension";
}

// Every supported editor that is installed on this machine, in the order of
// `mkoded::allEditors`.
std::vector<EditorInfo> detectEditors() {
    std::vector<EditorInfo> editors;
    for (const mkoded::EditorDef& def : mkoded::allEditors()) {
        EditorInfo info;
        if (findEditor(def.id, info)) editors.push_back(info);
    }
    return editors;
}

std::wstring currentVsixFileName() {
    return std::wstring(L"mkod-") + kVersion + L".vsix";
}

std::wstring findVsixFile(const std::wstring& directory, const std::wstring& preferred) {
    std::error_code ec;
    if (!fs::is_directory(directory, ec)) return std::wstring();
    std::vector<fs::path> matches;
    for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code entryError;
        if (!it->is_regular_file(entryError) || entryError) continue;
        if (lowerCase(it->path().extension().wstring()) == L".vsix") {
            matches.push_back(it->path());
        }
    }
    if (matches.empty()) return std::wstring();
    const std::wstring preferredLower = lowerCase(preferred);
    for (const fs::path& match : matches) {
        if (lowerCase(match.filename().wstring()) == preferredLower) {
            return match.wstring();
        }
    }
    std::sort(matches.begin(), matches.end());
    return matches.front().wstring();
}

// Remove VSIX packages left over from earlier MKOD versions so an in-place
// update never installs an obsolete extension (the package version follows
// the MKOD version).
void removeObsoleteVsixFiles(const std::wstring& directory, const std::wstring& keepName) {
    std::error_code ec;
    if (!fs::is_directory(directory, ec)) return;
    const std::wstring keepLower = lowerCase(keepName);
    for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code entryError;
        if (!it->is_regular_file(entryError) || entryError) continue;
        if (lowerCase(it->path().extension().wstring()) != L".vsix") continue;
        if (lowerCase(it->path().filename().wstring()) == keepLower) continue;
        std::error_code removeError;
        fs::remove(it->path(), removeError);
    }
}

void removeOldVsCodeExtensionDirectories() {
    std::vector<std::wstring> extensionRoots;
    const std::wstring userProfile = readEnvironment(L"USERPROFILE");
    if (!userProfile.empty()) {
        extensionRoots.push_back(userProfile + L"\\.vscode\\extensions");
        extensionRoots.push_back(userProfile + L"\\.vscode-insiders\\extensions");
        extensionRoots.push_back(userProfile + L"\\.cursor\\extensions");
        extensionRoots.push_back(userProfile + L"\\.vscodium\\extensions");
        extensionRoots.push_back(userProfile + L"\\.windsurf\\extensions");
    }
    const std::wstring customExtensions = readEnvironment(L"VSCODE_EXTENSIONS");
    if (!customExtensions.empty()) {
        extensionRoots.push_back(customExtensions);
    }
    for (const std::wstring& root : extensionRoots) {
        std::error_code ec;
        if (!fs::is_directory(root, ec)) continue;
        for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code entryError;
            if (!it->is_directory(entryError) || entryError) continue;
            const std::wstring name = lowerCase(it->path().filename().wstring());
            if (name.rfind(L"mkod.mkod-", 0) != 0) continue;
            std::error_code removeError;
            fs::remove_all(it->path(), removeError);
        }
    }
}

void printEditorChanges(const mkoded::EditorFilesResult& result) {
    for (const mkoded::EditorFileChange& change : result.changes) {
        outLine(L"    " + change.action + L" " + change.path);
    }
    if (!result.ok && !result.error.empty()) outLine(L"    " + result.error);
}

// MKOD 1.0.6: the VS Code family gets the VSIX package through its launcher;
// every drop-in editor gets its configuration files copied/merged by the
// shared engine (common/editors.hpp), with a backup of foreign files. Visual
// Studio (`package`) is VSIX-only: the engine only deletes the obsolete
// mkod-lsp.json descriptor and writes nothing.
bool installEditorExtension(const EditorInfo& info, const std::wstring& vsix,
                            const std::wstring& extensionsDir, DWORD& exitCode) {
    exitCode = 1;
    if (info.files || info.package) {
        const mkoded::EditorFilesResult result =
            mkoded::installEditorFiles(info.id, extensionsDir);
        exitCode = result.ok ? 0 : 1;
        printEditorChanges(result);
        return result.ok;
    }
    // Install with --force after deleting the previous unpacked extension
    // folder, so an in-place reinstall of the same version cannot reuse stale
    // extension code or an old VSIX.
    removeOldVsCodeExtensionDirectories();
    const std::wstring command = shellCommand(
        info.launcher, L"--install-extension " + quoteArg(vsix) + L" --force");
    const ProcessResult result = runProcess(command, 300000);
    exitCode = result.exitCode;
    return result.started && result.exitCode == 0;
}

bool uninstallEditorExtension(const EditorInfo& info, DWORD& exitCode) {
    exitCode = 1;
    if (info.files || info.package) {
        const mkoded::EditorFilesResult result = mkoded::removeEditorFiles(info.id);
        exitCode = result.ok ? 0 : 1;
        printEditorChanges(result);
        return result.ok;
    }
    const std::wstring command = shellCommand(
        info.launcher, L"--uninstall-extension mkod.mkod");
    const ProcessResult result = runProcess(command, 120000);
    exitCode = result.exitCode;
    return result.started && result.exitCode == 0;
}

}  // namespace

namespace {

struct PayloadView {
    const uint8_t* data = nullptr;
    size_t size = 0;
};

bool readU16(const PayloadView& payload, size_t offset, uint16_t& value) {
    if (offset > payload.size || payload.size - offset < 2) return false;
    value = static_cast<uint16_t>(payload.data[offset]) |
            static_cast<uint16_t>(static_cast<uint16_t>(payload.data[offset + 1]) << 8);
    return true;
}

bool readU32(const PayloadView& payload, size_t offset, uint32_t& value) {
    if (offset > payload.size || payload.size - offset < 4) return false;
    value = static_cast<uint32_t>(payload.data[offset]) |
            (static_cast<uint32_t>(payload.data[offset + 1]) << 8) |
            (static_cast<uint32_t>(payload.data[offset + 2]) << 16) |
            (static_cast<uint32_t>(payload.data[offset + 3]) << 24);
    return true;
}

struct PayloadEntry {
    std::wstring relativePath;
    uint32_t method = 0;
    uint32_t compressedSize = 0;
    uint32_t uncompressedSize = 0;
    uint32_t localHeaderOffset = 0;
};

bool pathIsSafe(const std::wstring& name) {
    if (name.empty()) return false;
    if (name.size() >= 2 && name[1] == L':') return false;
    if (name.front() == L'\\' || name.front() == L'/') return false;
    std::wstring component;
    for (size_t i = 0; i <= name.size(); ++i) {
        const wchar_t ch = i < name.size() ? name[i] : L'\\';
        if (ch == L'\\' || ch == L'/') {
            if (component == L"..") return false;
            if (component.empty() && i != 0 && i != name.size()) return false;
            component.clear();
        } else {
            component.push_back(ch);
        }
    }
    return true;
}

bool loadPayload(PayloadView& payload) {
    HMODULE module = GetModuleHandleW(nullptr);
    HRSRC info = FindResourceW(module, MAKEINTRESOURCEW(kPayloadResourceId), RT_RCDATA);
    if (info == nullptr) {
        errLine(L"error: the embedded payload is missing; the installer is corrupt.");
        return false;
    }
    const DWORD size = SizeofResource(module, info);
    HGLOBAL handle = LoadResource(module, info);
    const void* bytes = handle != nullptr ? LockResource(handle) : nullptr;
    if (bytes == nullptr || size == 0) {
        errLine(L"error: the embedded payload cannot be read; the installer is corrupt.");
        return false;
    }
    payload.data = static_cast<const uint8_t*>(bytes);
    payload.size = size;
    return true;
}

bool collectEntries(const PayloadView& payload, std::vector<PayloadEntry>& entries) {
    if (payload.size < 22) {
        errLine(L"error: the embedded payload is not an archive.");
        return false;
    }
    const size_t lastPossible = payload.size - 22;
    const size_t lowest = payload.size > 65557 ? payload.size - 65557 : 0;
    size_t eocdOffset = SIZE_MAX;
    for (size_t offset = lastPossible + 1; offset-- > 0;) {
        uint32_t signature = 0;
        if (readU32(payload, offset, signature) && signature == 0x06054b50u) {
            eocdOffset = offset;
            break;
        }
        if (offset == lowest) break;
    }
    if (eocdOffset == SIZE_MAX) {
        errLine(L"error: the embedded payload is not a ZIP archive.");
        return false;
    }

    uint16_t entryCount = 0;
    uint32_t centralOffset = 0;
    if (!readU16(payload, eocdOffset + 10, entryCount) ||
        !readU32(payload, eocdOffset + 16, centralOffset)) {
        errLine(L"error: the embedded payload is truncated.");
        return false;
    }

    entries.clear();
    size_t cursor = centralOffset;
    for (uint16_t index = 0; index < entryCount; ++index) {
        uint32_t signature = 0;
        if (!readU32(payload, cursor, signature) || signature != 0x02014b50u) {
            errLine(L"error: the embedded payload has a corrupt directory.");
            return false;
        }
        uint16_t method = 0;
        uint16_t nameLength = 0;
        uint16_t extraLength = 0;
        uint16_t commentLength = 0;
        PayloadEntry entry;
        if (!readU16(payload, cursor + 10, method) ||
            !readU32(payload, cursor + 20, entry.compressedSize) ||
            !readU32(payload, cursor + 24, entry.uncompressedSize) ||
            !readU16(payload, cursor + 28, nameLength) ||
            !readU16(payload, cursor + 30, extraLength) ||
            !readU16(payload, cursor + 32, commentLength) ||
            !readU32(payload, cursor + 42, entry.localHeaderOffset)) {
            errLine(L"error: the embedded payload has a corrupt directory entry.");
            return false;
        }
        if (cursor + 46 + static_cast<size_t>(nameLength) > payload.size) {
            errLine(L"error: the embedded payload has a truncated entry name.");
            return false;
        }
        entry.method = method;
        entry.relativePath = utf8ToWide(payload.data + cursor + 46, nameLength);
        std::replace(entry.relativePath.begin(), entry.relativePath.end(), L'/', L'\\');
        if (entry.method != 0) {
            errLine(L"error: payload entry '" + entry.relativePath +
                    L"' uses unsupported compression.");
            return false;
        }
        if (!pathIsSafe(entry.relativePath)) {
            errLine(L"error: payload entry '" + entry.relativePath + L"' has an unsafe path.");
            return false;
        }
        entries.push_back(entry);
        cursor += 46 + static_cast<size_t>(nameLength) + static_cast<size_t>(extraLength) +
                  static_cast<size_t>(commentLength);
    }
    if (entries.empty()) {
        errLine(L"error: the embedded payload is empty.");
        return false;
    }
    return true;
}

// MKOD 1.0.6: which payload entries belong to the selected components. The
// compiler, the standard library and the runtime are always installed; the
// examples, the documents and the editor integration are optional.
bool componentSelected(const std::wstring& relativePath, const Options& options) {
    const std::wstring lower = lowerCase(relativePath);
    const size_t slash = lower.find(L'\\');
    const std::wstring head = slash == std::wstring::npos ? lower : lower.substr(0, slash);
    if (head == L"examples") return options.examples;
    if (head == L"extensions") return options.editors;
    if (head == L"std" || head == L"runtime") return true;
    if (slash == std::wstring::npos) {
        const std::wstring extension = fs::path(lower).extension().wstring();
        if (head == L"license" || extension == L".md" || extension == L".txt") return options.docs;
    }
    return true;
}

bool extractPayload(const PayloadView& payload, const std::vector<PayloadEntry>& entries,
                    const std::wstring& targetDir, uint64_t& extractedBytes,
                    const Options& options, size_t& writtenFiles) {
    extractedBytes = 0;
    writtenFiles = 0;
    for (const PayloadEntry& entry : entries) {
        if (!componentSelected(entry.relativePath, options)) continue;
        uint32_t signature = 0;
        if (!readU32(payload, entry.localHeaderOffset, signature) || signature != 0x04034b50u) {
            errLine(L"error: corrupt payload near '" + entry.relativePath + L"'.");
            return false;
        }
        uint16_t nameLength = 0;
        uint16_t extraLength = 0;
        if (!readU16(payload, static_cast<size_t>(entry.localHeaderOffset) + 26, nameLength) ||
            !readU16(payload, static_cast<size_t>(entry.localHeaderOffset) + 28, extraLength)) {
            errLine(L"error: corrupt payload near '" + entry.relativePath + L"'.");
            return false;
        }
        const uint64_t dataOffset = static_cast<uint64_t>(entry.localHeaderOffset) + 30 +
                                    nameLength + extraLength;
        if (dataOffset + entry.compressedSize > payload.size) {
            errLine(L"error: the payload is truncated near '" + entry.relativePath + L"'.");
            return false;
        }

        const fs::path destination = fs::path(targetDir) / fs::path(entry.relativePath);
        std::error_code ec;
        fs::create_directories(destination.parent_path(), ec);
        if (ec) {
            errLine(L"error: cannot create '" + destination.parent_path().wstring() +
                    L"': " + ansiToWide(ec.message()));
            return false;
        }
        std::ofstream file(destination, std::ios::binary | std::ios::trunc);
        if (!file) {
            errLine(L"error: cannot write '" + destination.wstring() + L"'.");
            return false;
        }
        file.write(reinterpret_cast<const char*>(payload.data + dataOffset),
                   static_cast<std::streamsize>(entry.compressedSize));
        file.close();
        if (!file) {
            errLine(L"error: failed while writing '" + destination.wstring() + L"'.");
            return false;
        }
        extractedBytes += entry.uncompressedSize;
        ++writtenFiles;
    }
    return true;
}

}  // namespace

namespace {

std::wstring expandEnvironment(const std::wstring& value) {
    if (value.find(L'%') == std::wstring::npos) return value;
    wchar_t buffer[32768] = {};
    const DWORD length =
        ExpandEnvironmentStringsW(value.c_str(), buffer, static_cast<DWORD>(std::size(buffer)));
    if (length == 0 || length >= std::size(buffer)) return value;
    return std::wstring(buffer, length > 0 ? length - 1 : 0);
}

std::wstring canonicalForCompare(const std::wstring& value) {
    std::wstring text = trim(expandEnvironment(value));
    if (text.size() >= 2 && text.front() == L'"' && text.back() == L'"') {
        text = text.substr(1, text.size() - 2);
    }
    std::replace(text.begin(), text.end(), L'/', L'\\');
    while (text.size() > 3 && text.back() == L'\\') text.pop_back();
    return lowerCase(text);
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

bool queryUserPath(std::wstring& value, DWORD& type, bool& present) {
    value.clear();
    type = REG_EXPAND_SZ;
    present = false;
    HKEY key = nullptr;
    LONG status = RegOpenKeyExW(HKEY_CURRENT_USER, L"Environment", 0, KEY_QUERY_VALUE, &key);
    if (status != ERROR_SUCCESS) {
        errLine(L"error: cannot open HKCU\\Environment (code " + std::to_wstring(status) + L").");
        return false;
    }
    DWORD size = 0;
    status = RegQueryValueExW(key, L"Path", nullptr, &type, nullptr, &size);
    if (status == ERROR_FILE_NOT_FOUND) {
        RegCloseKey(key);
        return true;
    }
    if (status != ERROR_SUCCESS) {
        RegCloseKey(key);
        errLine(L"error: cannot read the user PATH (code " + std::to_wstring(status) + L").");
        return false;
    }
    std::vector<wchar_t> buffer(size / sizeof(wchar_t) + 2, L'\0');
    status = RegQueryValueExW(key, L"Path", nullptr, &type,
                              reinterpret_cast<LPBYTE>(buffer.data()), &size);
    RegCloseKey(key);
    if (status != ERROR_SUCCESS) {
        errLine(L"error: cannot read the user PATH (code " + std::to_wstring(status) + L").");
        return false;
    }
    present = true;
    value.assign(buffer.data(), wcsnlen(buffer.data(), buffer.size()));
    return true;
}

bool setUserPath(const std::wstring& value, DWORD type) {
    HKEY key = nullptr;
    LONG status = RegOpenKeyExW(HKEY_CURRENT_USER, L"Environment", 0,
                                KEY_QUERY_VALUE | KEY_SET_VALUE, &key);
    if (status != ERROR_SUCCESS) {
        errLine(L"error: cannot open HKCU\\Environment for writing (code " +
                std::to_wstring(status) + L").");
        return false;
    }
    status = RegSetValueExW(key, L"Path", 0, type,
                            reinterpret_cast<const BYTE*>(value.c_str()),
                            static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    if (status != ERROR_SUCCESS) {
        errLine(L"error: cannot write the user PATH (code " + std::to_wstring(status) + L").");
        return false;
    }
    DWORD_PTR ignored = 0;
    SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
                        reinterpret_cast<LPARAM>(L"Environment"), SMTO_ABORTIFHUNG, 5000,
                        &ignored);
    return true;
}

bool pathListContains(const std::wstring& value, const std::wstring& directory) {
    const std::wstring needle = canonicalForCompare(directory);
    for (const std::wstring& part : splitPathList(value)) {
        if (canonicalForCompare(part) == needle) return true;
    }
    return false;
}

DWORD pathValueType(const std::wstring& value, DWORD originalType) {
    if (originalType == REG_EXPAND_SZ || value.find(L'%') != std::wstring::npos) return REG_EXPAND_SZ;
    return REG_SZ;
}

bool addToUserPath(const std::wstring& directory, bool& added) {
    added = false;
    std::wstring value;
    DWORD type = REG_EXPAND_SZ;
    bool present = false;
    if (!queryUserPath(value, type, present)) return false;
    if (pathListContains(value, directory)) return true;
    std::wstring updated = value;
    if (!updated.empty() && updated.back() != L';') updated += L';';
    updated += directory;
    if (!setUserPath(updated, pathValueType(updated, type))) return false;
    added = true;
    return true;
}

bool removeFromUserPath(const std::wstring& directory, bool& removed) {
    removed = false;
    std::wstring value;
    DWORD type = REG_EXPAND_SZ;
    bool present = false;
    if (!queryUserPath(value, type, present)) return false;
    if (!present) return true;
    const std::wstring needle = canonicalForCompare(directory);
    const std::vector<std::wstring> parts = splitPathList(value);
    std::wstring updated;
    bool changed = false;
    for (const std::wstring& part : parts) {
        if (canonicalForCompare(part) == needle) {
            changed = true;
            continue;
        }
        if (!updated.empty()) updated += L';';
        updated += part;
    }
    if (!changed) return true;
    if (!setUserPath(updated, pathValueType(updated, type))) return false;
    removed = true;
    return true;
}

bool removeVersionPathsFromUserPath(const std::wstring& root, bool& changed) {
    changed = false;
    std::wstring value;
    DWORD type = REG_EXPAND_SZ;
    bool present = false;
    if (!queryUserPath(value, type, present)) return false;
    if (!present) return true;
    const std::wstring rootCanon = canonicalForCompare(root);
    const std::wstring binCanon = canonicalForCompare(root + L"\\bin");
    std::wstring updated;
    for (const std::wstring& part : splitPathList(value)) {
        const std::wstring canon = canonicalForCompare(part);
        const fs::path parsed(canon);
        if (canon != binCanon && parsed.parent_path().wstring() == rootCanon) {
            changed = true;
            continue;
        }
        if (!updated.empty()) updated += L';';
        updated += part;
    }
    if (!changed) return true;
    return setUserPath(updated, pathValueType(updated, type));
}

bool copyFileOverwrite(const std::wstring& source, const std::wstring& destination) {
    std::error_code ec;
    fs::create_directories(fs::path(destination).parent_path(), ec);
    fs::copy_file(fs::path(source), fs::path(destination), fs::copy_options::overwrite_existing,
                  ec);
    return !ec;
}

// The payload keeps the dispatcher in <version>\bin\; the installation layout
// puts it in <root>\bin\. The version folder keeps its own markk.exe compiler
// and launchers, so the bin folder is removed from the version tree after the
// copy.
bool installDispatcher(const std::wstring& versionDir, const std::wstring& root) {
    const fs::path sourceDir = fs::path(versionDir) / L"bin";
    const fs::path targetDir = fs::path(root) / L"bin";
    std::error_code ec;
    if (!fs::is_directory(sourceDir, ec)) {
        errLine(L"error: the payload does not contain bin\\ (mkod.exe / markk.exe).");
        return false;
    }
    fs::create_directories(targetDir, ec);
    if (ec) {
        errLine(L"error: cannot create '" + targetDir.wstring() + L"': " + ansiToWide(ec.message()));
        return false;
    }
    for (const wchar_t* name : {L"mkod.exe", L"markk.exe"}) {
        const fs::path source = sourceDir / name;
        if (!fileExists(source.wstring())) {
            errLine(L"error: the payload is missing bin\\" + std::wstring(name) + L".");
            return false;
        }
        if (!copyFileOverwrite(source.wstring(), (targetDir / name).wstring())) {
            errLine(L"error: cannot install '" + (targetDir / name).wstring() + L"'.");
            return false;
        }
    }
    fs::remove_all(sourceDir, ec);
    return true;
}

void applyDefaultVersion(const std::wstring& root, const std::string& targetVersion,
                         bool forceDefault) {
    const std::vector<mkodver::InstalledVersion> versions = mkodver::scanRoot(root);
    if (versions.empty()) return;
    const bool isLatest =
        mkodver::compareVersionStrings(targetVersion, versions.front().version) == 0;
    if (forceDefault || isLatest) {
        mkodver::writeConfigDefault(root, targetVersion);
    }
}

void printVersionList(const std::wstring& root) {
    const std::vector<mkodver::InstalledVersion> versions = mkodver::scanRoot(root);
    const std::string globalDefault = mkodver::readConfigDefault(root);
    outLine(L"MKOD installation: " + root);
    if (versions.empty()) {
        outLine(L"No compiler versions are installed.");
        return;
    }
    for (const mkodver::InstalledVersion& record : versions) {
        const bool isDefault =
            !globalDefault.empty() &&
            mkodver::compareVersionStrings(globalDefault, record.version) == 0;
        std::wstring line = L"  " + std::wstring(record.version.begin(), record.version.end());
        while (line.size() < 14) line += L' ';
        line += L" " + record.path;
        if (isDefault) line += L"  [default]";
        if (record.mismatch) line += L"  [folder name differs]";
        outLine(line);
    }
}

void removeRootArtifacts(const std::wstring& root) {
    std::error_code ec;
    const fs::path targetRoot(root);
    const fs::path binDir = targetRoot / L"bin";
    bool removedPath = false;
    removeFromUserPath(binDir.wstring(), removedPath);
    fs::remove_all(binDir, ec);
    fs::remove(mkodver::configPath(root), ec);
    fs::remove(targetRoot, ec);
}
void removeExtensionsOnUninstall(const Options& options) {
    if (options.noExtensions || !options.editors) {
        outLine(L"IDE extensions: skipped (--no-extensions)");
        return;
    }
    std::vector<EditorInfo> editors;
    for (const EditorInfo& detected : detectEditors()) {
        if (!options.editorList.empty()) {
            bool selected = false;
            for (const std::wstring& id : options.editorList) {
                if (lowerCase(detected.id) == id) selected = true;
            }
            if (!selected) continue;
        }
        editors.push_back(detected);
    }
    const bool autoRemove = options.assumeYes || options.installExtensions;
    if (editors.empty()) {
        outLine(L"IDE extensions: no supported editor was found; skipping.");
        return;
    }
    outLine(L"IDE extensions:");
    for (const EditorInfo& info : editors) {
        const std::wstring label =
            !info.version.empty() ? info.label + L" " + info.version : info.label;
        const std::wstring what = editorWhat(info);
        bool removeExtension = autoRemove;
        if (!autoRemove) {
            removeExtension = promptYesNo(L"Remove the " + what + L" from " + info.label + L"?", true);
        }
        if (!removeExtension) {
            outLine(L"  kept the " + what + L" of " + info.label);
            continue;
        }
        DWORD exitCode = 1;
        if (uninstallEditorExtension(info, exitCode)) {
            if (info.package) {
                // Visual Studio is VSIX-only: only the obsolete descriptor could
                // be removed, the extension itself is uninstalled in Visual Studio.
                outLine(L"  " + label + L" is VSIX-only: no configuration file to remove;");
                outLine(L"    uninstall MKOD.VisualStudio with VSIXInstaller.exe /u:mkod.visualstudio");
            } else {
                outLine(L"  removed the " + what + L" from " + label);
            }
        } else {
            outLine(L"  the " + what + L" of " + info.label + L" was not removed (exit code " +
                    std::to_wstring(exitCode) + L")");
        }
    }
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    g_stdout = GetStdHandle(STD_OUTPUT_HANDLE);
    g_stderr = GetStdHandle(STD_ERROR_HANDLE);

    Options options;
    if (!parseArguments(argc, argv, options)) {
        printUsage();
        return 2;
    }
    if (options.help) {
        printUsage();
        return 0;
    }
    if (options.version) {
        outLine(kAppName + L" " + kInstallerVersion);
        return 0;
    }

    std::wstring root;
    std::wstring target;
    if (!options.rootDir.empty()) {
        root = stripTrailingSeparators(makeAbsolute(options.rootDir));
        target = options.installDir.empty()
                     ? root + L"\\" + kVersion
                     : stripTrailingSeparators(makeAbsolute(options.installDir));
    } else {
        target = options.installDir.empty() ? defaultInstallDir()
                                            : stripTrailingSeparators(makeAbsolute(options.installDir));
        root = stripTrailingSeparators(fs::path(target).parent_path().wstring());
    }

    if (options.list) {
        printVersionList(root);
        return 0;
    }

    std::error_code ec;
    if (options.uninstall || options.uninstallAll) {
        outLine(kAppName);
        outLine(L"=============");
        outLine(L"Installation root: " + root);
        outLine();

        std::vector<mkodver::InstalledVersion> versions = mkodver::scanRoot(root);
        if (options.uninstallAll) {
            if (versions.empty()) {
                outLine(L"No compiler versions are installed.");
                return 0;
            }
            if (!options.assumeYes &&
                !promptYesNo(L"Remove all installed MKOD versions from '" + root + L"'?", true)) {
                outLine(L"Uninstall cancelled.");
                return 1;
            }
            for (const mkodver::InstalledVersion& record : versions) {
                std::error_code removeError;
                fs::remove_all(fs::path(record.path), removeError);
                if (removeError) {
                    errLine(L"error: cannot remove '" + record.path + L"': " +
                            ansiToWide(removeError.message()));
                    return 1;
                }
                outLine(L"  removed " + std::wstring(record.version.begin(), record.version.end()) +
                        L"  (" + record.path + L")");
            }
            bool removedOldPath = false;
            if (!removeVersionPathsFromUserPath(root, removedOldPath)) return 1;
            removeRootArtifacts(root);
            removeExtensionsOnUninstall(options);
            outLine(L"Uninstall complete.");
            return 0;
        }



        const mkodver::InstalledVersion* selected = nullptr;
        if (!options.uninstallVersion.empty()) {
            std::string resolveError;
            selected = mkodver::findVersion(versions, toUtf8(options.uninstallVersion), resolveError);
            if (selected == nullptr) {
                errLine(L"error MK6008: " + std::wstring(resolveError.begin(), resolveError.end()));
                if (!versions.empty()) {
                    outLine(L"  Installed versions:");
                    for (const mkodver::InstalledVersion& record : versions) {
                        outLine(L"    " + std::wstring(record.version.begin(), record.version.end()) +
                                L"  (" + record.path + L")");
                    }
                }
                return 2;
            }
        } else {
            for (const mkodver::InstalledVersion& record : versions) {
                if (canonicalForCompare(record.path) == canonicalForCompare(target)) {
                    selected = &record;
                    break;
                }
            }
            if (selected == nullptr && !fs::exists(fs::path(target))) {
                errLine(L"error MK6008: no MKOD version was found at '" + target + L"'.");
                return 2;
            }
        }

        const std::wstring removePath = selected != nullptr ? selected->path : target;
        const std::string removedVersion =
            selected != nullptr ? selected->version : std::string();
        const std::wstring label =
            removedVersion.empty() ? removePath
                                   : std::wstring(removedVersion.begin(), removedVersion.end());
        if (!options.assumeYes &&
            !promptYesNo(L"Remove MKOD " + label + L" from '" + removePath + L"'?", true)) {
            outLine(L"Uninstall cancelled.");
            return 1;
        }
        fs::remove_all(fs::path(removePath), ec);
        if (ec) {
            errLine(L"error: cannot remove '" + removePath + L"': " + ansiToWide(ec.message()));
            return 1;
        }
        outLine(L"Removed MKOD " + label + L" (" + removePath + L").");

        versions = mkodver::scanRoot(root);
        if (versions.empty()) {
            bool removedOldPath = false;
            if (!removeVersionPathsFromUserPath(root, removedOldPath)) return 1;
            removeFromUserPath(target, removedOldPath);
            removeRootArtifacts(root);
            removeExtensionsOnUninstall(options);
            outLine(L"Uninstall complete.");
            return 0;
        }

        const std::string globalDefault = mkodver::readConfigDefault(root);
        if (!globalDefault.empty() &&
            (removedVersion.empty() ||
             mkodver::compareVersionStrings(globalDefault, removedVersion) == 0)) {
            mkodver::writeConfigDefault(root, versions.front().version);
            outLine(L"The default version is now " +
                    std::wstring(versions.front().version.begin(), versions.front().version.end()) +
                    L".");
        }
        outLine(L"Other versions remain installed; the IDE extension was kept.");
        return 0;
    }

    outLine(kAppName);
    outLine(L"=============");
    outLine(L"Install folder: " + target);
    outLine(L"Install root  : " + root);
    outLine();

    PayloadView payload;
    if (!loadPayload(payload)) return 1;
    std::vector<PayloadEntry> entries;
    if (!collectEntries(payload, entries)) return 1;

    bool addPath = options.addPath || options.assumeYes;
    if (options.noPath) addPath = false;
    if (!options.assumeYes) {
        if (!promptYesNo(L"Install MKOD " + std::wstring(kVersion) + L" here?", true)) {
            outLine(L"Installation cancelled.");
            return 1;
        }
        if (!options.noPath && !options.addPath) {
            addPath = promptYesNo(L"Add '" + root + L"\\bin' to the user PATH?", true);
        }
        if (!options.componentsChosen && (options.examples || options.docs)) {
            if (!promptYesNo(L"Install the examples and the documentation too?", true)) {
                options.examples = false;
                options.docs = false;
            }
        }
    }


    outLine(L"Installing...");
    if (fs::exists(fs::path(target) / L"markk.exe", ec)) {
        outLine(L"  updating the existing installation");
    }
    removeObsoleteVsixFiles(target + L"\\extensions\\vscode", currentVsixFileName());
    fs::create_directories(target, ec);
    if (ec) {
        errLine(L"error: cannot create '" + target + L"': " + ansiToWide(ec.message()));
        return 1;
    }
    uint64_t extractedBytes = 0;
    size_t writtenFiles = 0;
    if (!extractPayload(payload, entries, target, extractedBytes, options, writtenFiles)) return 1;
    outLine(L"  " + std::to_wstring(writtenFiles) + L" files (" + formatSize(extractedBytes) +
            L") written");
    outLine(L"  components: compiler, std, runtime" +
            std::wstring(options.examples ? L", examples" : L"") +
            std::wstring(options.docs ? L", docs" : L"") +
            std::wstring(options.editors ? L", editors" : L""));

    if (!installDispatcher(target, root)) return 1;
    outLine(L"  dispatcher installed in " + root + L"\\bin (mkod.exe, markk.exe)");
    applyDefaultVersion(root, toUtf8(kVersion), options.setDefault);

    bool pathAdded = false;
    if (addPath) {
        // Migrate away from direct version folders: <root>\<old-version> is
        // replaced by <root>\bin.
        bool migrated = false;
        if (!removeVersionPathsFromUserPath(root, migrated)) return 1;
        const std::wstring binDir = root + L"\\bin";
        if (!addToUserPath(binDir, pathAdded)) return 1;
        if (migrated) outLine(L"  replaced old version folders on PATH with " + binDir);
        outLine(pathAdded ? L"  added " + binDir + L" to the user PATH (open a new terminal)"
                          : L"  " + binDir + L" is already on the user PATH");
    } else {
        outLine(L"  PATH was not modified");
    }

    outLine();
    if (options.noExtensions || !options.editors) {
        outLine(L"IDE extensions: skipped (--no-extensions)");
    } else {
        std::vector<EditorInfo> editors;
        for (const EditorInfo& detected : detectEditors()) {
            if (!options.editorList.empty()) {
                bool selected = false;
                for (const std::wstring& id : options.editorList) {
                    if (lowerCase(detected.id) == id) selected = true;
                }
                if (!selected) continue;
            }
            editors.push_back(detected);
        }
        const bool autoInstall = options.assumeYes || options.installExtensions;
        if (editors.empty()) {
            outLine(L"IDE extensions: no supported editor was found; skipping.");
        } else {
            const std::wstring vsix =
                findVsixFile(target + L"\\extensions\\vscode", currentVsixFileName());
            const std::wstring vsPackage = target + L"\\extensions\\visualstudio\\mkod-visualstudio-" +
                                            std::wstring(kVersion) + L".vsix";
            const std::wstring extensionsDir = target + L"\\extensions";
            outLine(L"IDE extensions:");
            for (const EditorInfo& info : editors) {
                const std::wstring label = !info.version.empty()
                                               ? info.label + L" " + info.version
                                               : info.label;
                outLine(L"  detected " + label);
                const std::wstring what = editorWhat(info);
                bool want = autoInstall;
                if (!autoInstall) {
                    want = promptYesNo(L"Install the " + what + L" for " + info.label + L"?", true);
                }
                if (!want) {
                    outLine(L"  skipped the " + what + L" of " + info.label);
                    continue;
                }
                DWORD exitCode = 1;
                if (!info.files && !info.package && vsix.empty()) {
                    outLine(L"  warning: the VS Code extension package is missing from the install folder");
                } else if (installEditorExtension(info, vsix, extensionsDir, exitCode)) {
                    if (info.package) {
                        // Visual Studio is VSIX-only: setup writes no file, it only
                        // deletes the obsolete mkod-lsp.json descriptor.
                        outLine(L"  " + info.label + L" is VSIX-only: no configuration file was written");
                        outLine(L"    install " + vsPackage + L" with VSIXInstaller.exe");
                    } else {
                        outLine(L"  installed the " + what + L" for " + info.label);
                    }
                } else {
                    outLine(L"  warning: the " + what + L" of " + info.label +
                            L" could not be installed (exit code " +
                            std::to_wstring(exitCode) + L")");
                }
            }
        }
    }

    const std::wstring compiler = target + L"\\markk.exe";
    if (!fs::is_regular_file(compiler, ec)) {
        errLine(L"error: installation failed (markk.exe is missing).");
        return 1;
    }
    const std::wstring dispatcher = root + L"\\bin\\mkod.exe";
    const std::wstring probe =
        fs::is_regular_file(dispatcher, ec) ? dispatcher : compiler;
    const std::wstring versionLine =
        firstLineOf(ansiToWide(captureCommand(L"\"" + probe + L"\" --version")));

    outLine();
    outLine(L"MKOD " + std::wstring(kVersion) + L" installed successfully.");
    if (!versionLine.empty()) outLine(L"  " + versionLine);
    outLine();
    if (addPath) {
        outLine(L"Next steps (open a new terminal first):");
        outLine(L"  mkod --version");
        outLine(L"  mkod versions");
        outLine(L"  mkod new hello");
        outLine(L"  mkod run examples\\hello.mkod");
        outLine(L"  mkod fmt examples\\hello.mkod");
    } else {
        outLine(L"To use MKOD without changing PATH:");
        outLine(L"  \"" + compiler + L"\" --version");
        outLine(L"  \"" + root + L"\\bin\\mkod.exe\" --version");
        outLine(L"  rerun setup with --path to get the mkod command everywhere");
    }
    outLine();
    outLine(L"Note: compiling programs with the default native backend needs no Visual");
    outLine(L"Studio (full language and standard library). The optional MSVC backend (for");
    outLine(L"legacy extern \"C\" C headers) needs Visual Studio Build Tools (Desktop");
    outLine(L"development with C++); run 'mkod doctor'.");
    return 0;
}

