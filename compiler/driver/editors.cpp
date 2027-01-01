// editors.cpp - editor integration (MKOD 1.0.6, stage 5)
#include "editors.hpp"

#include "../../common/editors.hpp"
#include "backend/toolchain.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <sstream>
#include <system_error>
#include <windows.h>

namespace mkod {

namespace fs = std::filesystem;

namespace {

// The shared editor engine (common/editors.hpp) works with UTF-16 like the
// Windows API; the driver keeps its paths as narrow (ANSI code page) strings.
std::wstring toWide(const std::string& text) {
    if (text.empty()) return std::wstring();
    const int size = MultiByteToWideChar(CP_ACP, 0, text.c_str(), static_cast<int>(text.size()),
                                         nullptr, 0);
    if (size <= 0) return std::wstring();
    std::wstring result(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_ACP, 0, text.c_str(), static_cast<int>(text.size()), result.data(),
                        size);
    return result;
}

std::string toNarrow(const std::wstring& text) {
    if (text.empty()) return std::string();
    const int size = WideCharToMultiByte(CP_ACP, 0, text.c_str(), static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
    if (size <= 0) return std::string();
    std::string result(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_ACP, 0, text.c_str(), static_cast<int>(text.size()), result.data(),
                        size, nullptr, nullptr);
    return result;
}

std::string lower(std::string text) {
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

bool fileExists(const std::string& path) {
    if (path.empty()) return false;
    std::error_code ec;
    return fs::is_regular_file(fs::path(path), ec);
}

std::string quoteArg(const std::string& value) { return "\"" + value + "\""; }

// `<launcher> --version` prints the version on its first line; stray warnings
// may come first, so the first line that starts with a digit wins.
std::string firstVersionLine(const std::string& text) {
    size_t start = 0;
    while (start <= text.size()) {
        const size_t end = text.find_first_of("\r\n", start);
        std::string line =
            text.substr(start, end == std::string::npos ? std::string::npos : end - start);
        while (!line.empty() && (line.back() == ' ' || line.back() == '\t')) line.pop_back();
        const size_t first = line.find_first_not_of(" \t");
        if (first != std::string::npos) line = line.substr(first);
        if (!line.empty() && std::isdigit(static_cast<unsigned char>(line.front())) != 0) return line;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return std::string();
}

// The launchers are `.cmd` scripts, so they run through cmd.exe with the
// `cmd.exe /d /s /c "call \"<launcher>\" <arguments>"` idiom the installer uses:
// a folder with spaces survives, the output is captured and the exit code is
// the script's own. Without `call` cmd does not wait for a batch file and
// reports 0 even when the script failed; `_popen` adds another `cmd /c` that
// mangles the quotes of a path with spaces.
ProcessResult runLauncher(const std::string& launcher, const std::string& arguments,
                          size_t maxOutputBytes) {
    std::string shell = toNarrow(mkoded::envValue(L"ComSpec"));
    if (shell.empty()) shell = toNarrow(mkoded::envValue(L"SystemRoot")) + "\\System32\\cmd.exe";
    std::string line = quoteArg(shell) + " /d /s /c \"call " + quoteArg(launcher);
    if (!arguments.empty()) line += " " + arguments;
    line += "\"";
    return runCommandLine(line, 300000, maxOutputBytes);
}

std::string findVsixIn(const std::string& directory, const std::string& preferred) {
    std::error_code ec;
    if (!fs::is_directory(fs::path(directory), ec)) return std::string();
    std::vector<fs::path> matches;
    for (fs::directory_iterator it(fs::path(directory), ec), end; !ec && it != end;
         it.increment(ec)) {
        std::error_code entryError;
        if (!it->is_regular_file(entryError) || entryError) continue;
        if (lower(it->path().extension().string()) == ".vsix") matches.push_back(it->path());
    }
    if (matches.empty()) return std::string();
    const std::string wanted = lower(preferred);
    for (const fs::path& match : matches) {
        if (lower(match.filename().string()) == wanted) return match.string();
    }
    std::sort(matches.begin(), matches.end());
    return matches.front().string();
}

// One line per file the shared engine wrote, merged, backed up or removed.
std::string describeChanges(const mkoded::EditorFilesResult& result) {
    std::ostringstream text;
    for (const mkoded::EditorFileChange& change : result.changes) {
        text << toNarrow(change.action) << " " << toNarrow(change.path) << "\n";
    }
    if (!result.ok && !result.error.empty()) text << toNarrow(result.error) << "\n";
    return text.str();
}

}  // namespace

const std::vector<std::string>& supportedEditorIds() {
    static const std::vector<std::string> ids = [] {
        std::vector<std::string> out;
        for (const mkoded::EditorDef& def : mkoded::allEditors()) out.push_back(toNarrow(def.id));
        return out;
    }();
    return ids;
}

bool isSupportedEditor(const std::string& id) {
    for (const std::string& known : supportedEditorIds()) {
        if (known == id) return true;
    }
    return false;
}

std::string editorLabel(const std::string& id) {
    return toNarrow(mkoded::editorLabel(toWide(id)));
}

EditorInfo findEditor(const std::string& id) {
    EditorInfo info;
    info.id = id;
    info.label = editorLabel(id);
    const mkoded::EditorDef* def = mkoded::findEditorDef(toWide(id));
    if (def == nullptr) return info;
    const mkoded::EditorPresence presence = mkoded::detectPresence(toWide(id));
    if (!presence.found) return info;
    info.found = true;
    if (def->kind == mkoded::EditorKind::Files) {
        info.files = true;
        info.launcher = toNarrow(presence.configBase);
        return info;
    }
    if (def->kind == mkoded::EditorKind::Package) {
        // Visual Studio is VSIX-only: `launcher` carries its configuration
        // folder, there is no launcher to ask for a version.
        info.package = true;
        info.launcher = toNarrow(presence.configBase);
        return info;
    }
    info.launcher = toNarrow(presence.launcher);
    const ProcessResult version = runLauncher(info.launcher, "--version", 4096);
    if (version.exitCode == 0) info.version = firstVersionLine(version.output);
    return info;
}

std::vector<EditorInfo> detectEditors() {
    std::vector<EditorInfo> editors;
    for (const std::string& id : supportedEditorIds()) {
        EditorInfo info = findEditor(id);
        if (info.found) editors.push_back(info);
    }
    return editors;
}

std::string findVsixPackage(const std::string& explicitPath, const std::string& exeDir) {
    if (!explicitPath.empty()) return fileExists(explicitPath) ? explicitPath : std::string();
    const std::string preferred = std::string("mkod-") + MKOD_VERSION + ".vsix";
    if (!exeDir.empty()) {
        for (const std::string& path :
             {exeDir + "\\" + preferred, exeDir + "\\..\\" + preferred}) {
            if (fileExists(path)) return path;
        }
        for (const std::string& folder :
             {exeDir + "\\extensions\\vscode", exeDir + "\\..\\extensions\\vscode"}) {
            const std::string found = findVsixIn(folder, preferred);
            if (!found.empty()) return found;
        }
    }
    return std::string();
}

bool editorHasExtension(const EditorInfo& editor, const std::string& extensionsDir) {
    if (!editor.found) return false;
    // Visual Studio installs the MKOD.VisualStudio package with VSIXInstaller
    // and MKOD writes no file into its profile, so there is nothing to check.
    if (editor.package) return false;
    if (editor.files) {
        return mkoded::editorFilesInstalled(toWide(editor.id), toWide(extensionsDir));
    }
    const ProcessResult result = runLauncher(editor.launcher, "--list-extensions", 64 * 1024);
    if (result.exitCode != 0) return false;
    return lower(result.output).find("mkod.mkod") != std::string::npos;
}

bool editorHasObsoleteDescriptor(const EditorInfo& editor) {
    if (!editor.package) return false;
    return mkoded::obsoleteVisualStudioDescriptorPresent();
}

bool editorHasSources(const EditorInfo& editor, const std::string& extensionsDir) {
    // The VS Code family and Visual Studio ship no drop-in source file.
    if (!editor.files) return true;
    return mkoded::editorSourcesPresent(toWide(editor.id), toWide(extensionsDir));
}

void removeOldExtensionDirectories() {
    std::vector<std::string> roots;
    const std::string userProfile = toNarrow(mkoded::envValue(L"USERPROFILE"));
    if (!userProfile.empty()) {
        roots.push_back(userProfile + "\\.vscode\\extensions");
        roots.push_back(userProfile + "\\.vscode-insiders\\extensions");
        roots.push_back(userProfile + "\\.cursor\\extensions");
        roots.push_back(userProfile + "\\.vscodium\\extensions");
        roots.push_back(userProfile + "\\.windsurf\\extensions");
    }
    const std::string custom = toNarrow(mkoded::envValue(L"VSCODE_EXTENSIONS"));
    if (!custom.empty()) roots.push_back(custom);
    for (const std::string& root : roots) {
        std::error_code ec;
        if (!fs::is_directory(fs::path(root), ec)) continue;
        for (fs::directory_iterator it(fs::path(root), ec), end; !ec && it != end;
             it.increment(ec)) {
            std::error_code entryError;
            if (!it->is_directory(entryError) || entryError) continue;
            const std::string name = lower(it->path().filename().string());
            if (name.rfind("mkod.mkod-", 0) != 0) continue;
            std::error_code removeError;
            fs::remove_all(it->path(), removeError);
        }
    }
}

bool installEditorExtension(const EditorInfo& editor, const std::string& vsix,
                            const std::string& extensionsDir, int& exitCode,
                            std::string& output) {
    exitCode = 1;
    if (editor.files || editor.package) {
        const mkoded::EditorFilesResult result =
            mkoded::installEditorFiles(toWide(editor.id), toWide(extensionsDir));
        exitCode = result.ok ? 0 : 1;
        output = describeChanges(result);
        return result.ok;
    }
    // Install with --force after deleting the previous unpacked extension
    // folders, so an in-place reinstall cannot reuse stale extension code.
    removeOldExtensionDirectories();
    const ProcessResult result = runLauncher(
        editor.launcher, "--install-extension " + quoteArg(vsix) + " --force", 64 * 1024);
    exitCode = result.exitCode;
    output = result.output;
    return result.exitCode == 0;
}

bool uninstallEditorExtension(const EditorInfo& editor, const std::string& /*extensionsDir*/,
                              int& exitCode, std::string& output) {
    exitCode = 1;
    if (editor.files || editor.package) {
        const mkoded::EditorFilesResult result = mkoded::removeEditorFiles(toWide(editor.id));
        exitCode = result.ok ? 0 : 1;
        output = describeChanges(result);
        return result.ok;
    }
    const ProcessResult result =
        runLauncher(editor.launcher, "--uninstall-extension mkod.mkod", 64 * 1024);
    exitCode = result.exitCode;
    output = result.output;
    return result.exitCode == 0;
}

}  // namespace mkod