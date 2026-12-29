// editors.hpp - editor integration (MKOD 1.0.6, stage 5)
//
// The VS Code family (Visual Studio Code, Insiders, Cursor, VSCodium,
// Windsurf) installs the MKOD extension package (VSIX) with
// `--install-extension` and removes it with `--uninstall-extension`.
// Visual Studio is VSIX-only as well: its MKOD support is the MKOD.VisualStudio
// package (`extensions\visualstudio\mkod-visualstudio-<version>.vsix`, installed
// with VSIXInstaller.exe), so no configuration file is written for it; the
// `mkod-lsp.json` descriptor an earlier 1.0.6 build wrote is obsolete and is
// deleted by install and remove. Every other supported editor (JetBrains IDEs,
// Neovim, Vim, Sublime Text, Notepad++, Kate, Zed, Helix, Emacs) receives
// drop-in configuration files that start `markk lsp`; the files come from
// `<payload>\extensions\<editor>\` and are merged with backup into the editor's
// user configuration. This module finds the editors on the machine and drives
// both kinds, so `markk editors list|install|remove` does what the installer's
// IDE step does without reinstalling the toolchain.
#pragma once

#include <string>
#include <vector>

namespace mkod {

struct EditorInfo {
    std::string id;        // vscode, insiders, cursor, codium, windsurf, neovim, ...
    std::string label;     // "Visual Studio Code", "Cursor", "Neovim", ...
    std::string launcher;  // VSIX: code.cmd / windsurf.cmd; drop-in: config folder
    std::string version;   // from `<launcher> --version` (may be empty)
    bool found = false;
    bool files = false;    // true for the drop-in editors (no VSIX launcher)
    bool package = false;  // true for Visual Studio (VSIX-only, no drop-in file)
};

// The editors `markk editors` knows, in the order they are listed.
const std::vector<std::string>& supportedEditorIds();
bool isSupportedEditor(const std::string& id);
std::string editorLabel(const std::string& id);

// Finds one editor: the per-user install folder, the machine-wide folders and
// finally PATH for the VS Code family; the user configuration folder (or a
// launcher on PATH) for the drop-in editors; the per-user instance folders
// (17.0, ...) for Visual Studio. Every editor is looked for on its own, so an
// installed Insiders is not mistaken for a stable Visual Studio Code.
EditorInfo findEditor(const std::string& id);

// Every supported editor that is installed on this machine, in `supportedEditorIds` order.
std::vector<EditorInfo> detectEditors();

// Locates the VSIX package: `explicitPath` when given (an empty result means it
// does not exist), otherwise next to the compiler -
// `<exeDir>/extensions/vscode/mkod-<version>.vsix` (the installed layout),
// `<exeDir>/../extensions/vscode/...`, `<exeDir>/mkod-<version>.vsix` - and
// finally any `.vsix` in those extension folders.
std::string findVsixPackage(const std::string& explicitPath, const std::string& exeDir);

// True when the MKOD support is present: `--list-extensions` reports
// `mkod.mkod` for a VS Code family editor, or the drop-in files are in place
// for a configuration editor. Always false for Visual Studio (`package`): its
// extension is installed with VSIXInstaller.exe and leaves no file behind.
bool editorHasExtension(const EditorInfo& editor, const std::string& extensionsDir);

// True when a Visual Studio profile still holds the obsolete `mkod-lsp.json`
// descriptor of an earlier 1.0.6 build; install and remove delete it. Always
// false for every other editor.
bool editorHasObsoleteDescriptor(const EditorInfo& editor);

// True when the drop-in source files of the editor exist in
// `<extensionsDir>/<editor>/`. Visual Studio ships no drop-in, so it always has
// its sources (the VSIX is installed with VSIXInstaller.exe).
bool editorHasSources(const EditorInfo& editor, const std::string& extensionsDir);

// Removes the unpacked `mkod.mkod-*` extension folders of every editor profile,
// so an in-place reinstall cannot reuse stale extension code (the installer does
// the same before it installs the package).
void removeOldExtensionDirectories();

// VSIX: runs `<launcher> --install-extension <vsix> --force`. Drop-in: copies
// or merges the configuration files, backing up foreign files first. Visual
// Studio (`package`): writes nothing, deletes the obsolete `mkod-lsp.json`
// descriptor (restoring a `mkod-lsp.json.mkod-backup` when one exists). Returns
// true on success; `exitCode` and `output` carry the result either way.
bool installEditorExtension(const EditorInfo& editor, const std::string& vsix,
                            const std::string& extensionsDir, int& exitCode,
                            std::string& output);

// VSIX: runs `<launcher> --uninstall-extension mkod.mkod`. Drop-in: removes only
// what MKOD wrote (restoring backed-up foreign files). Visual Studio
// (`package`): removes only the obsolete `mkod-lsp.json` descriptor.
bool uninstallEditorExtension(const EditorInfo& editor, const std::string& extensionsDir,
                              int& exitCode, std::string& output);

}  // namespace mkod
