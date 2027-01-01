// editors.hpp - shared editor detection and drop-in configuration for MKOD.
//
// `markk editors list|install|remove` and the MKOD installer both configure
// editors on Windows. The VS Code family (Visual Studio Code, Insiders, Cursor,
// VSCodium, Windsurf) installs the VSIX package through its own launcher.
// Every other editor gets drop-in files copied from
// `<payload>\extensions\<editor>\` into the editor's per-user configuration
// folder, and every one of them starts `markk lsp`.
//
// Visual Studio is the exception: its MKOD integration is the MKOD.VisualStudio
// extension package (`extensions\visualstudio\mkod-visualstudio-<version>.vsix`,
// installed with VSIXInstaller.exe), so no file is copied into its profile. A
// `mkod-lsp.json` descriptor that an earlier 1.0.6 build wrote is obsolete:
// install and remove delete it (restoring a `.mkod-backup` when one exists).
//
// A drop-in is written in one of three ways:
//   * Copy  - the file is entirely MKOD's. An existing foreign file with the
//             same name is saved as `<file>.mkod-backup` first and restored
//             when the integration is removed.
//   * Block - a marked block (`>>> MKOD` ... `<<< MKOD`) is inserted into a
//             shared file (Helix `languages.toml`, Emacs `init.el`); the rest
//             of the file is never touched.
//   * Json  - the JSON fragment is deep-merged into a shared JSON object (Zed
//             `settings.json`) and only the keys it owns are removed again.
//
// Removing an editor's integration deletes only what MKOD wrote: files it
// created, the marked block or the JSON keys. Foreign settings stay.
#pragma once

#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace mkoded {

namespace fs = std::filesystem;

// ---------------------------------------------------------------------------
// Environment and file helpers
// ---------------------------------------------------------------------------

// GetEnvironmentVariableW uses the Windows (case-insensitive) lookup, which
// also copes with names that contain parentheses (`ProgramFiles(x86)`).
inline std::wstring envValue(const wchar_t* name) {
    wchar_t buffer[32768];
    const DWORD length =
        GetEnvironmentVariableW(name, buffer, static_cast<DWORD>(std::size(buffer)));
    if (length == 0 || length >= std::size(buffer)) return std::wstring();
    return std::wstring(buffer, length);
}

inline std::wstring lowerWide(std::wstring text) {
    for (wchar_t& ch : text) ch = static_cast<wchar_t>(towlower(ch));
    return text;
}

// Joins a folder and a relative path. An empty base yields an empty result so
// a missing environment variable can never turn into a relative path.
inline std::wstring joinPath(const std::wstring& base, const std::wstring& leaf) {
    if (base.empty()) return std::wstring();
    if (base.back() == L'\\' || base.back() == L'/') return base + leaf;
    return base + L"\\" + leaf;
}

inline bool fileExists(const std::wstring& path) {
    if (path.empty()) return false;
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

inline bool dirExists(const std::wstring& path) {
    if (path.empty()) return false;
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

inline bool readTextFile(const std::wstring& path, std::string& out) {
    out.clear();
    if (path.empty()) return false;
    std::ifstream file(fs::path(path), std::ios::binary);
    if (!file) return false;
    std::ostringstream buffer;
    buffer << file.rdbuf();
    out = buffer.str();
    return true;
}

inline bool writeTextFile(const std::wstring& path, const std::string& data) {
    if (path.empty()) return false;
    std::error_code ec;
    const fs::path target(path);
    if (!target.parent_path().empty()) {
        fs::create_directories(target.parent_path(), ec);
        if (ec) return false;
    }
    std::ofstream file(target, std::ios::binary | std::ios::trunc);
    if (!file) return false;
    if (!data.empty()) {
        file.write(data.data(), static_cast<std::streamsize>(data.size()));
    }
    file.close();
    return static_cast<bool>(file);
}

inline bool copyTextFile(const std::wstring& from, const std::wstring& to) {
    std::string data;
    if (!readTextFile(from, data)) return false;
    return writeTextFile(to, data);
}

inline bool exeOnPath(const std::wstring& name) {
    wchar_t buffer[MAX_PATH * 2] = {};
    const DWORD length = SearchPathW(nullptr, name.c_str(), nullptr,
                                     static_cast<DWORD>(std::size(buffer)), buffer, nullptr);
    if (length == 0 || length >= std::size(buffer)) return false;
    return fileExists(std::wstring(buffer, length));
}

// Immediate sub-directory names of `dir`, sorted so the output is stable.
inline std::vector<std::wstring> subdirectories(const std::wstring& dir) {
    std::vector<std::wstring> names;
    std::error_code ec;
    if (!fs::is_directory(fs::path(dir), ec)) return names;
    for (fs::directory_iterator it(fs::path(dir), ec), end; !ec && it != end;
         it.increment(ec)) {
        std::error_code entryError;
        if (!it->is_directory(entryError) || entryError) continue;
        names.push_back(it->path().filename().wstring());
    }
    std::sort(names.begin(), names.end());
    return names;
}

// ---------------------------------------------------------------------------
// Editor registry
// ---------------------------------------------------------------------------

enum class EditorKind {
    Vsix,    // VS Code family: installs the VSIX package through its launcher
    Files,   // drop-in configuration files copied into the user config folder
    Package, // Visual Studio: the MKOD.VisualStudio VSIX, no file is written
};

struct EditorDef {
    const wchar_t* id;
    const wchar_t* label;
    EditorKind kind;
};

// Every editor MKOD knows, in the order they are listed.
inline const std::vector<EditorDef>& allEditors() {
    static const std::vector<EditorDef> defs = {
        {L"vscode", L"Visual Studio Code", EditorKind::Vsix},
        {L"insiders", L"Visual Studio Code Insiders", EditorKind::Vsix},
        {L"cursor", L"Cursor", EditorKind::Vsix},
        {L"codium", L"VSCodium", EditorKind::Vsix},
        {L"windsurf", L"Windsurf", EditorKind::Vsix},
        {L"jetbrains", L"JetBrains IDEs", EditorKind::Files},
        {L"visualstudio", L"Visual Studio", EditorKind::Package},
        {L"neovim", L"Neovim", EditorKind::Files},
        {L"vim", L"Vim", EditorKind::Files},
        {L"sublime", L"Sublime Text", EditorKind::Files},
        {L"notepadpp", L"Notepad++", EditorKind::Files},
        {L"kate", L"Kate", EditorKind::Files},
        {L"zed", L"Zed", EditorKind::Files},
        {L"helix", L"Helix", EditorKind::Files},
        {L"emacs", L"Emacs", EditorKind::Files},
    };
    return defs;
}

inline const EditorDef* findEditorDef(const std::wstring& id) {
    for (const EditorDef& def : allEditors()) {
        if (id == def.id) return &def;
    }
    return nullptr;
}

inline bool isEditorId(const std::wstring& id) { return findEditorDef(id) != nullptr; }

inline std::wstring editorLabel(const std::wstring& id) {
    const EditorDef* def = findEditorDef(id);
    return def != nullptr ? std::wstring(def->label) : id;
}

// Visual Studio is a VSIX-only editor (`EditorKind::Package`): its MKOD support
// is the MKOD.VisualStudio extension package, installed with VSIXInstaller.exe,
// so nothing is copied into its profile. The descriptor an earlier 1.0.6 build
// wrote there is obsolete: install and remove delete it.
inline const wchar_t* const kVisualStudioDescriptor = L"mkod-lsp\\mkod-lsp.json";

inline bool isPackageEditor(const std::wstring& id) {
    const EditorDef* def = findEditorDef(id);
    return def != nullptr && def->kind == EditorKind::Package;
}

// ---------------------------------------------------------------------------
// Drop-in plan
// ---------------------------------------------------------------------------

enum class MergeMode {
    Copy,   // the file belongs to MKOD; a foreign file is backed up first
    Block,  // a `>>> MKOD` ... `<<< MKOD` block inside a shared file
    Json,   // a JSON fragment deep-merged into a shared JSON object
};

struct FileDropIn {
    const wchar_t* source;    // relative to `<payload>\extensions\<editor>\`
    const wchar_t* target;    // relative to the editor configuration root
    MergeMode mode;
    const wchar_t* ownedKey;  // Json only: dotted key the fragment owns
};

// The files each editor receives. Every drop-in starts `markk lsp`. Visual
// Studio has none: it is a VSIX-only editor (`EditorKind::Package`).
inline const std::vector<FileDropIn>& editorDropIns(const std::wstring& id) {
    static const std::vector<FileDropIn> jetbrains = {
        {L"mkod-lsp.json", L"lsp4ij\\mkod.json", MergeMode::Copy, nullptr},
    };
    static const std::vector<FileDropIn> neovim = {
        {L"lsp\\mkod.lua", L"lsp\\mkod.lua", MergeMode::Copy, nullptr},
        {L"ftdetect\\mkod.lua", L"ftdetect\\mkod.lua", MergeMode::Copy, nullptr},
    };
    static const std::vector<FileDropIn> vim = {
        {L"plugin\\mkod_lsp.vim", L"plugin\\mkod_lsp.vim", MergeMode::Copy, nullptr},
        {L"ftdetect\\mkod.vim", L"ftdetect\\mkod.vim", MergeMode::Copy, nullptr},
    };
    static const std::vector<FileDropIn> sublime = {
        {L"mkod.sublime-syntax", L"Packages\\User\\mkod.sublime-syntax", MergeMode::Copy,
         nullptr},
        {L"LSP-mkod.sublime-settings", L"Packages\\User\\LSP-mkod.sublime-settings",
         MergeMode::Copy, nullptr},
    };
    static const std::vector<FileDropIn> notepadpp = {
        {L"userDefineLangs\\mkod.xml", L"userDefineLangs\\mkod.xml", MergeMode::Copy, nullptr},
        {L"mkod-lsp.xml", L"plugins\\Config\\mkod-lsp.xml", MergeMode::Copy, nullptr},
    };
    static const std::vector<FileDropIn> kate = {
        {L"lspclient\\mkod.json", L"lspclient\\mkod.json", MergeMode::Copy, nullptr},
        {L"syntax\\mkod.xml", L"syntax\\mkod.xml", MergeMode::Copy, nullptr},
    };
    static const std::vector<FileDropIn> zed = {
        {L"settings.json", L"settings.json", MergeMode::Json, L"lsp.mkod"},
    };
    static const std::vector<FileDropIn> helix = {
        {L"languages.toml", L"languages.toml", MergeMode::Block, nullptr},
    };
    static const std::vector<FileDropIn> emacs = {
        {L"mkod-lsp.el", L"mkod-lsp.el", MergeMode::Copy, nullptr},
        {L"init.el", L"init.el", MergeMode::Block, nullptr},
    };
    static const std::vector<FileDropIn> none;
    if (id == L"jetbrains") return jetbrains;
    if (id == L"neovim") return neovim;
    if (id == L"vim") return vim;
    if (id == L"sublime") return sublime;
    if (id == L"notepadpp") return notepadpp;
    if (id == L"kate") return kate;
    if (id == L"zed") return zed;
    if (id == L"helix") return helix;
    if (id == L"emacs") return emacs;
    return none;
}

// ---------------------------------------------------------------------------
// Configuration folders
// ---------------------------------------------------------------------------

inline bool isJetBrainsProduct(const std::wstring& name) {
    static const wchar_t* const prefixes[] = {
        L"intellijidea", L"ideaic", L"pycharm", L"webstorm", L"clion", L"goland",
        L"phpstorm", L"rider", L"rubymine", L"datagrip", L"rustrover", L"aqua",
        L"androidstudio", L"dataspell", L"fleet", L"writeside", L"gateway",
        L"appcode", L"mps"};
    const std::wstring lower = lowerWide(name);
    for (const wchar_t* prefix : prefixes) {
        const std::wstring text(prefix);
        if (lower.compare(0, text.size(), text) == 0) return true;
    }
    return false;
}

// The editor's configuration folder (the VS Code family has none: it installs
// the VSIX through its launcher; Visual Studio only looks for its per-user
// instance folders and an obsolete descriptor there). An empty result means the
// needed environment variable is not set.
inline std::wstring editorBaseDir(const std::wstring& id) {
    const std::wstring appData = envValue(L"APPDATA");
    const std::wstring localAppData = envValue(L"LOCALAPPDATA");
    const std::wstring userProfile = envValue(L"USERPROFILE");
    if (id == L"jetbrains") return joinPath(appData, L"JetBrains");
    if (id == L"visualstudio") return joinPath(appData, L"Microsoft\\VisualStudio");
    if (id == L"neovim") return joinPath(localAppData, L"nvim");
    if (id == L"vim") return joinPath(userProfile, L"vimfiles");
    if (id == L"sublime") return joinPath(appData, L"Sublime Text");
    if (id == L"notepadpp") return joinPath(appData, L"Notepad++");
    if (id == L"kate") return joinPath(localAppData, L"kate");
    if (id == L"zed") return joinPath(appData, L"Zed");
    if (id == L"helix") return joinPath(appData, L"helix");
    if (id == L"emacs") {
        const std::wstring roaming = joinPath(appData, L".emacs.d");
        if (dirExists(roaming)) return roaming;
        const std::wstring profile = joinPath(userProfile, L".emacs.d");
        if (dirExists(profile)) return profile;
        return roaming;
    }
    return std::wstring();
}

// The folders the drop-ins are written to. JetBrains keeps one folder per
// product (IntelliJIdea2025.1, PyCharm2025.1, ...); every other editor has one.
// Visual Studio has a single folder that holds its profile folders
// (17.0_mkodtest, ...); nothing is written there, only an obsolete descriptor
// is looked for.
inline std::vector<std::wstring> editorRoots(const std::wstring& id) {
    std::vector<std::wstring> roots;
    const std::wstring base = editorBaseDir(id);
    if (base.empty()) return roots;
    if (id == L"jetbrains") {
        for (const std::wstring& name : subdirectories(base)) {
            if (isJetBrainsProduct(name)) roots.push_back(joinPath(base, name));
        }
        return roots;
    }
    roots.push_back(base);
    return roots;
}

// The launcher of a VS Code family editor, or an empty string.
inline std::wstring findVsixLauncher(const std::wstring& id) {
    const std::wstring localAppData = envValue(L"LOCALAPPDATA");
    const std::wstring programFiles = envValue(L"ProgramFiles");
    const std::wstring programFilesX86 = envValue(L"ProgramFiles(x86)");
    std::vector<std::wstring> candidates;
    std::wstring commandName;
    if (id == L"vscode") {
        commandName = L"code.cmd";
        candidates.push_back(joinPath(localAppData, L"Programs\\Microsoft VS Code\\bin\\code.cmd"));
        candidates.push_back(joinPath(programFiles, L"Microsoft VS Code\\bin\\code.cmd"));
        candidates.push_back(joinPath(programFilesX86, L"Microsoft VS Code\\bin\\code.cmd"));
    } else if (id == L"insiders") {
        commandName = L"code-insiders.cmd";
        candidates.push_back(joinPath(localAppData,
                                      L"Programs\\Microsoft VS Code Insiders\\bin\\code-insiders.cmd"));
        candidates.push_back(joinPath(programFiles, L"Microsoft VS Code Insiders\\bin\\code-insiders.cmd"));
    } else if (id == L"cursor") {
        commandName = L"cursor.cmd";
        candidates.push_back(joinPath(localAppData,
                                      L"Programs\\cursor\\resources\\app\\bin\\cursor.cmd"));
        candidates.push_back(joinPath(localAppData,
                                      L"Programs\\Cursor\\resources\\app\\bin\\cursor.cmd"));
        candidates.push_back(joinPath(programFiles, L"Cursor\\resources\\app\\bin\\cursor.cmd"));
    } else if (id == L"codium") {
        commandName = L"codium.cmd";
        candidates.push_back(joinPath(localAppData, L"Programs\\VSCodium\\bin\\codium.cmd"));
        candidates.push_back(joinPath(programFiles, L"VSCodium\\bin\\codium.cmd"));
    } else if (id == L"windsurf") {
        commandName = L"windsurf.cmd";
        candidates.push_back(joinPath(localAppData, L"Programs\\Windsurf\\bin\\windsurf.cmd"));
        candidates.push_back(joinPath(localAppData,
                                      L"Programs\\Windsurf\\resources\\app\\bin\\windsurf.cmd"));
        candidates.push_back(joinPath(programFiles, L"Windsurf\\bin\\windsurf.cmd"));
    }
    for (const std::wstring& candidate : candidates) {
        if (!candidate.empty() && fileExists(candidate)) return candidate;
    }
    if (!commandName.empty()) {
        wchar_t found[MAX_PATH * 2] = {};
        const DWORD length = SearchPathW(nullptr, commandName.c_str(), nullptr,
                                         static_cast<DWORD>(std::size(found)), found, nullptr);
        if (length > 0 && length < std::size(found) && fileExists(found)) {
            return std::wstring(found, length);
        }
    }
    return std::wstring();
}

// ---------------------------------------------------------------------------
// Detection
// ---------------------------------------------------------------------------

struct EditorPresence {
    bool found = false;
    std::wstring launcher;    // Vsix: the launcher (code.cmd, windsurf.cmd, ...)
    std::wstring configBase;  // Files and Package: the configuration folder
};

// A drop-in editor is detected through its per-user configuration folder or a
// launcher on PATH. ProgramFiles is deliberately not consulted: it cannot be
// redirected for a child process, so a test (or a second Windows account) would
// otherwise always see the editors installed for the whole machine. Visual
// Studio (`Package`) is detected through its per-user instance folders.
inline EditorPresence detectPresence(const std::wstring& id) {
    EditorPresence presence;
    const EditorDef* def = findEditorDef(id);
    if (def == nullptr) return presence;
    if (def->kind == EditorKind::Vsix) {
        presence.launcher = findVsixLauncher(id);
        presence.found = !presence.launcher.empty();
        return presence;
    }
    presence.configBase = editorBaseDir(id);
    if (presence.configBase.empty()) return presence;
    if (id == L"jetbrains") {
        presence.found = !editorRoots(id).empty();
    } else if (id == L"visualstudio") {
        for (const std::wstring& name : subdirectories(presence.configBase)) {
            if (!name.empty() && iswdigit(name.front()) != 0) {
                presence.found = true;
                break;
            }
        }
    } else if (id == L"neovim") {
        presence.found = dirExists(presence.configBase) || exeOnPath(L"nvim.exe");
    } else if (id == L"vim") {
        const std::wstring userProfile = envValue(L"USERPROFILE");
        presence.found = dirExists(presence.configBase) ||
                         fileExists(joinPath(userProfile, L"_vimrc")) || exeOnPath(L"vim.exe");
    } else if (id == L"sublime") {
        presence.found = dirExists(presence.configBase) || exeOnPath(L"subl.exe") ||
                         exeOnPath(L"sublime_text.exe");
    } else if (id == L"notepadpp") {
        presence.found = dirExists(presence.configBase) || exeOnPath(L"notepad++.exe");
    } else if (id == L"kate") {
        presence.found = dirExists(presence.configBase) || exeOnPath(L"kate.exe");
    } else if (id == L"zed") {
        presence.found = dirExists(presence.configBase) || exeOnPath(L"zed.exe");
    } else if (id == L"helix") {
        presence.found = dirExists(presence.configBase) || exeOnPath(L"hx.exe");
    } else if (id == L"emacs") {
        presence.found = dirExists(presence.configBase) || exeOnPath(L"emacs.exe") ||
                         dirExists(joinPath(envValue(L"USERPROFILE"), L".emacs.d"));
    }
    return presence;
}

// ---------------------------------------------------------------------------
// Minimal JSON document (Zed settings.json): parse, deep-merge, remove a key
// ---------------------------------------------------------------------------

struct JsonValue {
    enum class Type { Null, Bool, Number, String, Array, Object };

    Type type = Type::Null;
    bool boolean = false;
    std::string number;
    std::string text;
    std::vector<JsonValue> items;
    std::vector<std::pair<std::string, JsonValue>> members;

    static JsonValue makeObject() {
        JsonValue value;
        value.type = Type::Object;
        return value;
    }

    JsonValue* find(const std::string& key) {
        for (std::pair<std::string, JsonValue>& member : members) {
            if (member.first == key) return &member.second;
        }
        return nullptr;
    }

    const JsonValue* find(const std::string& key) const {
        for (const std::pair<std::string, JsonValue>& member : members) {
            if (member.first == key) return &member.second;
        }
        return nullptr;
    }

    void erase(const std::string& key) {
        for (size_t i = 0; i < members.size(); ++i) {
            if (members[i].first == key) {
                members.erase(members.begin() + static_cast<std::ptrdiff_t>(i));
                return;
            }
        }
    }
};

class JsonParser {
public:
    explicit JsonParser(const std::string& text) : text_(text) {}

    bool parse(JsonValue& out) {
        skipSpace();
        if (!parseValue(out, 0)) return false;
        skipSpace();
        return pos_ == text_.size();
    }

private:
    const std::string& text_;
    size_t pos_ = 0;

    void skipSpace() {
        while (pos_ < text_.size()) {
            const char ch = text_[pos_];
            if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    static void appendUtf8(std::string& out, unsigned int codePoint) {
        if (codePoint <= 0x7Fu) {
            out.push_back(static_cast<char>(codePoint));
        } else if (codePoint <= 0x7FFu) {
            out.push_back(static_cast<char>(0xC0u | (codePoint >> 6)));
            out.push_back(static_cast<char>(0x80u | (codePoint & 0x3Fu)));
        } else if (codePoint <= 0xFFFFu) {
            out.push_back(static_cast<char>(0xE0u | (codePoint >> 12)));
            out.push_back(static_cast<char>(0x80u | ((codePoint >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (codePoint & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xF0u | (codePoint >> 18)));
            out.push_back(static_cast<char>(0x80u | ((codePoint >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((codePoint >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (codePoint & 0x3Fu)));
        }
    }

    bool parseString(std::string& out) {
        if (pos_ >= text_.size() || text_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < text_.size()) {
            const char ch = text_[pos_++];
            if (ch == '"') return true;
            if (ch != '\\') {
                out.push_back(ch);
                continue;
            }
            if (pos_ >= text_.size()) return false;
            const char escape = text_[pos_++];
            if (escape == '"') out.push_back('"');
            else if (escape == '\\') out.push_back('\\');
            else if (escape == '/') out.push_back('/');
            else if (escape == 'b') out.push_back('\b');
            else if (escape == 'f') out.push_back('\f');
            else if (escape == 'n') out.push_back('\n');
            else if (escape == 'r') out.push_back('\r');
            else if (escape == 't') out.push_back('\t');
            else if (escape == 'u') {
                if (pos_ + 4 > text_.size()) return false;
                unsigned int codePoint = 0;
                for (int i = 0; i < 4; ++i) {
                    const char hex = text_[pos_++];
                    codePoint <<= 4;
                    if (hex >= '0' && hex <= '9') codePoint |= static_cast<unsigned int>(hex - '0');
                    else if (hex >= 'a' && hex <= 'f') codePoint |= static_cast<unsigned int>(hex - 'a' + 10);
                    else if (hex >= 'A' && hex <= 'F') codePoint |= static_cast<unsigned int>(hex - 'A' + 10);
                    else return false;
                }
                appendUtf8(out, codePoint);
            } else {
                return false;
            }
        }
        return false;
    }

    bool parseNumber(JsonValue& out) {
        const size_t start = pos_;
        if (pos_ < text_.size() && text_[pos_] == '-') ++pos_;
        size_t digits = 0;
        while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
            ++pos_;
            ++digits;
        }
        if (digits == 0) return false;
        if (pos_ < text_.size() && text_[pos_] == '.') {
            ++pos_;
            size_t fraction = 0;
            while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
                ++pos_;
                ++fraction;
            }
            if (fraction == 0) return false;
        }
        if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) ++pos_;
            size_t exponent = 0;
            while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
                ++pos_;
                ++exponent;
            }
            if (exponent == 0) return false;
        }
        out.type = JsonValue::Type::Number;
        out.number = text_.substr(start, pos_ - start);
        return true;
    }

    bool parseArray(JsonValue& out, int depth) {
        ++pos_;
        out.type = JsonValue::Type::Array;
        out.items.clear();
        skipSpace();
        if (pos_ < text_.size() && text_[pos_] == ']') {
            ++pos_;
            return true;
        }
        while (pos_ < text_.size()) {
            JsonValue item;
            if (!parseValue(item, depth + 1)) return false;
            out.items.push_back(item);
            skipSpace();
            if (pos_ >= text_.size()) return false;
            if (text_[pos_] == ',') {
                ++pos_;
                skipSpace();
                continue;
            }
            if (text_[pos_] == ']') {
                ++pos_;
                return true;
            }
            return false;
        }
        return false;
    }

    bool parseObject(JsonValue& out, int depth) {
        ++pos_;
        out.type = JsonValue::Type::Object;
        out.members.clear();
        skipSpace();
        if (pos_ < text_.size() && text_[pos_] == '}') {
            ++pos_;
            return true;
        }
        while (pos_ < text_.size()) {
            skipSpace();
            std::string key;
            if (!parseString(key)) return false;
            skipSpace();
            if (pos_ >= text_.size() || text_[pos_] != ':') return false;
            ++pos_;
            skipSpace();
            JsonValue value;
            if (!parseValue(value, depth + 1)) return false;
            out.members.emplace_back(key, value);
            skipSpace();
            if (pos_ >= text_.size()) return false;
            if (text_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (text_[pos_] == '}') {
                ++pos_;
                return true;
            }
            return false;
        }
        return false;
    }

    bool parseValue(JsonValue& out, int depth) {
        if (depth > 64 || pos_ >= text_.size()) return false;
        const char ch = text_[pos_];
        if (ch == '{') return parseObject(out, depth);
        if (ch == '[') return parseArray(out, depth);
        if (ch == '"') {
            out.type = JsonValue::Type::String;
            return parseString(out.text);
        }
        if (ch == 't' && text_.compare(pos_, 4, "true") == 0) {
            out.type = JsonValue::Type::Bool;
            out.boolean = true;
            pos_ += 4;
            return true;
        }
        if (ch == 'f' && text_.compare(pos_, 5, "false") == 0) {
            out.type = JsonValue::Type::Bool;
            out.boolean = false;
            pos_ += 5;
            return true;
        }
        if (ch == 'n' && text_.compare(pos_, 4, "null") == 0) {
            out.type = JsonValue::Type::Null;
            pos_ += 4;
            return true;
        }
        if (ch == '-' || (ch >= '0' && ch <= '9')) return parseNumber(out);
        return false;
    }

};

inline void writeJsonString(const std::string& text, std::string& out) {
    out.push_back('"');
    for (unsigned char ch : text) {
        if (ch == '"') {
            out += "\\\"";
        } else if (ch == '\\') {
            out += "\\\\";
        } else if (ch == '\n') {
            out += "\\n";
        } else if (ch == '\r') {
            out += "\\r";
        } else if (ch == '\t') {
            out += "\\t";
        } else if (ch == '\b') {
            out += "\\b";
        } else if (ch == '\f') {
            out += "\\f";
        } else if (ch < 0x20) {
            static const char* const digits = "0123456789abcdef";
            out += "\\u00";
            out.push_back(digits[(ch >> 4) & 0xF]);
            out.push_back(digits[ch & 0xF]);
        } else {
            out.push_back(static_cast<char>(ch));
        }
    }
    out.push_back('"');
}

inline void writeJson(const JsonValue& value, std::string& out, int indent = 0) {
    const std::string pad(static_cast<size_t>(indent) * 2, ' ');
    const std::string inner(static_cast<size_t>(indent + 1) * 2, ' ');
    if (value.type == JsonValue::Type::Null) {
        out += "null";
    } else if (value.type == JsonValue::Type::Bool) {
        out += value.boolean ? "true" : "false";
    } else if (value.type == JsonValue::Type::Number) {
        out += value.number.empty() ? "0" : value.number;
    } else if (value.type == JsonValue::Type::String) {
        writeJsonString(value.text, out);
    } else if (value.type == JsonValue::Type::Array) {
        if (value.items.empty()) {
            out += "[]";
            return;
        }
        out += "[\n";
        for (size_t i = 0; i < value.items.size(); ++i) {
            out += inner;
            writeJson(value.items[i], out, indent + 1);
            if (i + 1 < value.items.size()) out += ",";
            out += "\n";
        }
        out += pad + "]";
    } else {
        if (value.members.empty()) {
            out += "{}";
            return;
        }
        out += "{\n";
        for (size_t i = 0; i < value.members.size(); ++i) {
            out += inner;
            writeJsonString(value.members[i].first, out);
            out += ": ";
            writeJson(value.members[i].second, out, indent + 1);
            if (i + 1 < value.members.size()) out += ",";
            out += "\n";
        }
        out += pad + "}";
    }
}

// Deep-merges `fragment` into `target`: objects merge key by key, everything
// else is replaced. Foreign keys of `target` are never dropped.
inline void jsonMerge(JsonValue& target, const JsonValue& fragment) {
    if (target.type == JsonValue::Type::Object && fragment.type == JsonValue::Type::Object) {
        for (const std::pair<std::string, JsonValue>& entry : fragment.members) {
            JsonValue* existing = target.find(entry.first);
            if (existing != nullptr && existing->type == JsonValue::Type::Object &&
                entry.second.type == JsonValue::Type::Object) {
                jsonMerge(*existing, entry.second);
            } else if (existing != nullptr) {
                *existing = entry.second;
            } else {
                target.members.push_back(entry);
            }
        }
        return;
    }
    target = fragment;
}

inline std::vector<std::string> splitDotted(const std::wstring& dotted) {
    std::vector<std::string> parts;
    std::string current;
    for (wchar_t ch : dotted) {
        if (ch == L'.') {
            parts.push_back(current);
            current.clear();
        } else if (ch < 0x80) {
            current.push_back(static_cast<char>(ch));
        }
    }
    parts.push_back(current);
    return parts;
}

inline void jsonRemovePath(JsonValue& node, const std::vector<std::string>& parts,
                           size_t index) {
    if (node.type != JsonValue::Type::Object || index >= parts.size()) return;
    JsonValue* child = node.find(parts[index]);
    if (child == nullptr) return;
    if (index + 1 == parts.size()) {
        node.erase(parts[index]);
        return;
    }
    jsonRemovePath(*child, parts, index + 1);
    if (child->type == JsonValue::Type::Object && child->members.empty()) {
        node.erase(parts[index]);
    }
}

inline bool jsonHasPath(const JsonValue& node, const std::vector<std::string>& parts,
                        size_t index) {
    if (node.type != JsonValue::Type::Object || index >= parts.size()) return false;
    const JsonValue* child = node.find(parts[index]);
    if (child == nullptr) return false;
    if (index + 1 == parts.size()) return true;
    return jsonHasPath(*child, parts, index + 1);
}

// ---------------------------------------------------------------------------
// Marked block (Helix languages.toml, Emacs init.el)
// ---------------------------------------------------------------------------

// Finds the `>>> MKOD` ... `<<< MKOD` block in `text`. `begin` and `end` are
// byte offsets of the whole block lines, line endings included.
inline bool findMkodBlock(const std::string& text, size_t& begin, size_t& end) {
    size_t start = 0;
    while (start < text.size()) {
        const size_t lineEnd = text.find('\n', start);
        const size_t lineStop = lineEnd == std::string::npos ? text.size() : lineEnd;
        const size_t next = lineEnd == std::string::npos ? text.size() : lineEnd + 1;
        if (text.find(">>> MKOD", start) < lineStop) {
            size_t cursor = next;
            while (cursor < text.size()) {
                const size_t innerEnd = text.find('\n', cursor);
                const size_t innerStop = innerEnd == std::string::npos ? text.size() : innerEnd;
                const size_t after = innerEnd == std::string::npos ? text.size() : innerEnd + 1;
                if (text.find("<<< MKOD", cursor) < innerStop) {
                    begin = start;
                    end = after;
                    return true;
                }
                if (innerEnd == std::string::npos) break;
                cursor = after;
            }
            return false;
        }
        if (lineEnd == std::string::npos) break;
        start = next;
    }
    return false;
}

inline bool isWhitespaceOnly(const std::string& text) {
    for (char ch : text) {
        if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') return false;
    }
    return true;
}

// Deletes `dir` and its parents while they are empty, never above `stopAt`
// (the editor's configuration root). Directories holding foreign files stay.
inline void removeEmptyParents(const std::wstring& dir, const std::wstring& stopAt) {
    std::wstring current = dir;
    const std::wstring stopLower = lowerWide(stopAt);
    while (!current.empty() && !stopLower.empty()) {
        const std::wstring lower = lowerWide(current);
        if (lower.size() <= stopLower.size()) break;
        if (lower.compare(0, stopLower.size(), stopLower) != 0) break;
        std::error_code ec;
        if (!fs::remove(fs::path(current), ec) || ec) break;
        current = fs::path(current).parent_path().wstring();
    }
}

// ---------------------------------------------------------------------------
// Install / remove / status
// ---------------------------------------------------------------------------

struct EditorFileChange {
    std::wstring path;
    std::wstring action;  // wrote, replaced, merged, backup, removed, restored, ...
};

struct EditorFilesResult {
    bool ok = true;
    std::wstring error;
    std::vector<EditorFileChange> changes;
};

inline void addChange(EditorFilesResult& result, const std::wstring& path,
                      const wchar_t* action) {
    EditorFileChange change;
    change.path = path;
    change.action = action;
    result.changes.push_back(change);
}

inline std::wstring backupPathOf(const std::wstring& target) {
    return target + L".mkod-backup";
}

inline std::wstring editorSourceDir(const std::wstring& id, const std::wstring& extensionsDir) {
    return joinPath(extensionsDir, id);
}

// True when every drop-in source of `id` exists in `<extensionsDir>\<id>\`.
// A VSIX-only editor (Visual Studio) ships no drop-in file, so it always has
// its sources: the VSIX is installed with VSIXInstaller.exe.
inline bool editorSourcesPresent(const std::wstring& id, const std::wstring& extensionsDir) {
    if (isPackageEditor(id)) return true;
    const std::vector<FileDropIn>& drops = editorDropIns(id);
    if (drops.empty() || extensionsDir.empty()) return false;
    const std::wstring dir = editorSourceDir(id, extensionsDir);
    for (const FileDropIn& drop : drops) {
        if (!fileExists(joinPath(dir, drop.source))) return false;
    }
    return true;
}

// Removes one Copy drop-in from `root`: a foreign file saved as
// `<file>.mkod-backup` is restored, otherwise the file is deleted, and the
// folders it leaves empty are pruned up to `root`.
inline bool removeCopyDropIn(const std::wstring& root, const std::wstring& relative,
                             EditorFilesResult& result) {
    const std::wstring target = joinPath(root, relative);
    const std::wstring backup = backupPathOf(target);
    if (fileExists(backup)) {
        if (!copyTextFile(backup, target)) {
            result.ok = false;
            result.error = L"cannot restore " + target;
            return false;
        }
        std::error_code ec;
        fs::remove(fs::path(backup), ec);
        addChange(result, target, L"restored");
        addChange(result, backup, L"removed");
    } else if (fileExists(target)) {
        std::error_code ec;
        fs::remove(fs::path(target), ec);
        if (ec) {
            result.ok = false;
            result.error = L"cannot remove " + target;
            return false;
        }
        addChange(result, target, L"removed");
    } else {
        addChange(result, target, L"absent");
        return true;
    }
    removeEmptyParents(fs::path(target).parent_path().wstring(), root);
    return true;
}

// Visual Studio is VSIX-only: nothing is written, and the obsolete
// `mkod-lsp\mkod-lsp.json` descriptor of an earlier 1.0.6 build is deleted from
// the Visual Studio folder (a foreign file saved as `mkod-lsp.json.mkod-backup`
// is restored). A folder without a descriptor or its backup is left alone, so
// the result carries no change when there is nothing to clean up.
inline EditorFilesResult removeObsoleteVisualStudioDescriptor() {
    EditorFilesResult result;
    for (const std::wstring& root : editorRoots(L"visualstudio")) {
        const std::wstring target = joinPath(root, kVisualStudioDescriptor);
        if (!fileExists(target) && !fileExists(backupPathOf(target))) continue;
        if (!removeCopyDropIn(root, kVisualStudioDescriptor, result)) return result;
    }
    return result;
}

// True when the Visual Studio folder still holds the obsolete descriptor.
inline bool obsoleteVisualStudioDescriptorPresent() {
    for (const std::wstring& root : editorRoots(L"visualstudio")) {
        if (fileExists(joinPath(root, kVisualStudioDescriptor))) return true;
    }
    return false;
}

// Copies/merges every drop-in of `id` into its configuration folders. Existing
// foreign files are backed up as `<file>.mkod-backup` before they change.
// Visual Studio is VSIX-only: nothing is copied, only an obsolete descriptor of
// an earlier 1.0.6 build is removed.
inline EditorFilesResult installEditorFiles(const std::wstring& id,
                                            const std::wstring& extensionsDir) {
    if (isPackageEditor(id)) return removeObsoleteVisualStudioDescriptor();
    EditorFilesResult result;
    const std::vector<FileDropIn>& drops = editorDropIns(id);
    if (drops.empty()) {
        result.ok = false;
        result.error = L"the editor has no drop-in configuration";
        return result;
    }
    const std::vector<std::wstring> roots = editorRoots(id);
    if (roots.empty()) {
        result.ok = false;
        result.error = L"no configuration folder was found for this editor";
        return result;
    }
    const std::wstring sourceDir = editorSourceDir(id, extensionsDir);
    for (const std::wstring& root : roots) {
        for (const FileDropIn& drop : drops) {
            const std::wstring source = joinPath(sourceDir, drop.source);
            const std::wstring target = joinPath(root, drop.target);
            const std::wstring backup = backupPathOf(target);
            std::string content;
            if (!readTextFile(source, content)) {
                result.ok = false;
                result.error = L"missing integration file: " + source;
                return result;
            }
            if (drop.mode == MergeMode::Copy) {
                std::string existing;
                const bool hadFile = readTextFile(target, existing);
                if (hadFile && existing == content) {
                    addChange(result, target, L"unchanged");
                    continue;
                }
                if (hadFile && !fileExists(backup)) {
                    if (!copyTextFile(target, backup)) {
                        result.ok = false;
                        result.error = L"cannot back up " + target;
                        return result;
                    }
                    addChange(result, backup, L"backup");
                }
                if (!writeTextFile(target, content)) {
                    result.ok = false;
                    result.error = L"cannot write " + target;
                    return result;
                }
                addChange(result, target, hadFile ? L"replaced" : L"wrote");
            } else if (drop.mode == MergeMode::Block) {
                std::string existing;
                const bool hadFile = readTextFile(target, existing);
                size_t begin = 0;
                size_t end = 0;
                const bool hasBlock = findMkodBlock(existing, begin, end);
                if (hasBlock && existing.substr(begin, end - begin) == content) {
                    addChange(result, target, L"unchanged");
                    continue;
                }
                if (hadFile && !hasBlock && !fileExists(backup)) {
                    if (!copyTextFile(target, backup)) {
                        result.ok = false;
                        result.error = L"cannot back up " + target;
                        return result;
                    }
                    addChange(result, backup, L"backup");
                }
                std::string updated;
                if (hasBlock) {
                    updated = existing.substr(0, begin) + content + existing.substr(end);
                } else {
                    updated = existing;
                    if (!updated.empty() && updated.back() != '\n') updated += "\n";
                    updated += content;
                }
                if (!writeTextFile(target, updated)) {
                    result.ok = false;
                    result.error = L"cannot write " + target;
                    return result;
                }
                addChange(result, target, hadFile ? L"merged" : L"wrote");
            } else {
                JsonValue fragment;
                JsonParser fragmentParser(content);
                if (!fragmentParser.parse(fragment) ||
                    fragment.type != JsonValue::Type::Object) {
                    result.ok = false;
                    result.error = L"the integration fragment is not a JSON object: " + source;
                    return result;
                }
                std::string existing;
                const bool hadFile = readTextFile(target, existing);
                JsonValue document = JsonValue::makeObject();
                if (hadFile) {
                    JsonParser existingParser(existing);
                    if (!existingParser.parse(document) ||
                        document.type != JsonValue::Type::Object) {
                        result.ok = false;
                        result.error = L"cannot merge into " + target + L" (not a JSON object)";
                        return result;
                    }
                }
                if (hadFile && !fileExists(backup)) {
                    if (!copyTextFile(target, backup)) {
                        result.ok = false;
                        result.error = L"cannot back up " + target;
                        return result;
                    }
                    addChange(result, backup, L"backup");
                }
                jsonMerge(document, fragment);
                std::string serialized;
                writeJson(document, serialized);
                serialized += "\n";
                if (!writeTextFile(target, serialized)) {
                    result.ok = false;
                    result.error = L"cannot write " + target;
                    return result;
                }
                addChange(result, target, hadFile ? L"merged" : L"wrote");
            }
        }
    }
    return result;
}

// Removes only what MKOD wrote: files it created, the marked block, or the
// JSON keys the fragment owns. A foreign file saved as `<file>.mkod-backup` is
// restored; foreign content inside a shared file stays. Visual Studio is
// VSIX-only: only an obsolete descriptor of an earlier 1.0.6 build is removed.
inline EditorFilesResult removeEditorFiles(const std::wstring& id) {
    if (isPackageEditor(id)) return removeObsoleteVisualStudioDescriptor();
    EditorFilesResult result;
    const std::vector<FileDropIn>& drops = editorDropIns(id);
    if (drops.empty()) {
        result.ok = false;
        result.error = L"the editor has no drop-in configuration";
        return result;
    }
    const std::vector<std::wstring> roots = editorRoots(id);
    for (const std::wstring& root : roots) {
        for (const FileDropIn& drop : drops) {
            const std::wstring target = joinPath(root, drop.target);
            const std::wstring backup = backupPathOf(target);
            if (drop.mode == MergeMode::Copy) {
                if (!removeCopyDropIn(root, drop.target, result)) return result;
            } else if (drop.mode == MergeMode::Block) {
                std::string existing;
                if (!readTextFile(target, existing)) {
                    addChange(result, target, L"absent");
                    continue;
                }
                size_t begin = 0;
                size_t end = 0;
                std::error_code ec;
                if (findMkodBlock(existing, begin, end)) {
                    const std::string stripped =
                        existing.substr(0, begin) + existing.substr(end);
                    if (isWhitespaceOnly(stripped)) {
                        fs::remove(fs::path(target), ec);
                        addChange(result, target, L"removed");
                    } else {
                        if (!writeTextFile(target, stripped)) {
                            result.ok = false;
                            result.error = L"cannot write " + target;
                            return result;
                        }
                        addChange(result, target, L"stripped");
                    }
                } else {
                    addChange(result, target, L"unchanged");
                }
                if (fileExists(backup)) {
                    fs::remove(fs::path(backup), ec);
                    addChange(result, backup, L"removed");
                }
                removeEmptyParents(fs::path(target).parent_path().wstring(), root);
            } else {
                std::string existing;
                if (!readTextFile(target, existing)) {
                    addChange(result, target, L"absent");
                    continue;
                }
                JsonValue document = JsonValue::makeObject();
                JsonParser parser(existing);
                if (!parser.parse(document) || document.type != JsonValue::Type::Object) {
                    result.ok = false;
                    result.error = L"cannot clean up " + target + L" (not a JSON object)";
                    return result;
                }
                const std::vector<std::string> parts =
                    splitDotted(drop.ownedKey != nullptr ? drop.ownedKey : L"");
                jsonRemovePath(document, parts, 0);
                std::error_code ec;
                if (document.members.empty()) {
                    fs::remove(fs::path(target), ec);
                    addChange(result, target, L"removed");
                } else {
                    std::string serialized;
                    writeJson(document, serialized);
                    serialized += "\n";
                    if (!writeTextFile(target, serialized)) {
                        result.ok = false;
                        result.error = L"cannot write " + target;
                        return result;
                    }
                    addChange(result, target, L"cleaned");
                }
                if (fileExists(backup)) {
                    fs::remove(fs::path(backup), ec);
                    addChange(result, backup, L"removed");
                }
                removeEmptyParents(fs::path(target).parent_path().wstring(), root);
            }
        }
    }
    return result;
}

inline bool dropInInstalled(const std::wstring& root, const FileDropIn& drop,
                            const std::wstring& sourceDir, bool haveSources) {
    const std::wstring target = joinPath(root, drop.target);
    std::string existing;
    if (!readTextFile(target, existing)) return false;
    if (drop.mode == MergeMode::Copy) {
        std::string source;
        if (haveSources && readTextFile(joinPath(sourceDir, drop.source), source)) {
            return existing == source;
        }
        return true;
    }
    if (drop.mode == MergeMode::Block) {
        size_t begin = 0;
        size_t end = 0;
        return findMkodBlock(existing, begin, end);
    }
    JsonValue document = JsonValue::makeObject();
    JsonParser parser(existing);
    if (!parser.parse(document) || document.type != JsonValue::Type::Object) return false;
    const std::vector<std::string> parts =
        splitDotted(drop.ownedKey != nullptr ? drop.ownedKey : L"");
    return jsonHasPath(document, parts, 0);
}

// True when one configuration folder holds every drop-in of `id`. With
// `extensionsDir` given, a Copy drop-in also has to match the shipped file.
// A VSIX-only editor (Visual Studio) has no drop-in and is never "installed".
inline bool editorFilesInstalled(const std::wstring& id, const std::wstring& extensionsDir) {
    const std::vector<FileDropIn>& drops = editorDropIns(id);
    if (drops.empty()) return false;
    const std::vector<std::wstring> roots = editorRoots(id);
    if (roots.empty()) return false;
    const std::wstring sourceDir = editorSourceDir(id, extensionsDir);
    const bool haveSources = !extensionsDir.empty();
    for (const std::wstring& root : roots) {
        bool complete = true;
        for (const FileDropIn& drop : drops) {
            if (!dropInInstalled(root, drop, sourceDir, haveSources)) {
                complete = false;
                break;
            }
        }
        if (complete) return true;
    }
    return false;
}

}  // namespace mkoded
