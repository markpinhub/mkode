# MKOD Language for Visual Studio Code

Syntax highlighting, snippets, a New Project walkthrough, build/run/check
commands, **compiler version switching**, tasks and a **problem matcher** for
the MKOD (MarkK) language.

The extension version always matches the MKOD compiler version (currently
1.0.3) and is released together with it.

## Language client (extension 1.0.3)

`mkod.lsp.enabled` (default `true`) starts `markk lsp` of the **selected
compiler version** through the same dispatcher invocation the build commands
use. The client is restarted when the selected version, the installation root or
the setting changes; errors are written to the **MKOD** output channel.

* Diagnostics from the language server appear in the Problems panel (the range
  covers the whole identifier, not one character).
* Go to definition, find references, rename (`F2`, with `prepareRename`) and
  signature help work through the extension.
* **MKOD: Restart Language Server** restarts the server by hand.

## Quick fixes and CodeLens (extension 1.0.3)

* Quick fixes: **Add `import std.<module>`** (MK3003, when a standard module
  declares the name), **Change `let` to `var`** (MK3005), **Annotate the array
  as `[i32]`** (MK3030) and **Replace with '...'** for every "Did you mean ...?"
  suggestion in a diagnostic.
* CodeLens: **Run** and **Build** above `fn main`, **Test** above test files
  and `fn test_*` functions.
* Panic locations: `at file.mkod:12:5 in fn name` in a terminal is a link that
  opens the file, and the `$mkod-panic` problem matcher reports it in the
  Problems panel.

## Diagnostics in the Problems panel (extension 1.0.2)

The extension contributes a `mkod` **problem matcher** and the `mkod` **task
type**, so compiler diagnostics show up in the Problems panel with file, line,
column, severity and the `MK####` code:

* Run **Tasks: Run Task** and pick **MKOD: Check** or **MKOD: Build**, or use
  the `tasks.json` snippet below. The tasks run
  `markk check|build --diagnostics-format colon <file>` in the workspace folder
  and attach the `$mkod` problem matcher.
* `markk --diagnostics-format colon` prints one line per diagnostic:
  `C:\proj\main.mkod:6:23: error MK3006: Type mismatch ...`. The default
  `--diagnostics-format text` keeps the classic multi-line MarkK layout, and
  `msvc` is accepted as an alias of `colon`.

```json
{
  "version": "2.0.0",
  "tasks": [
    {
      "type": "mkod",
      "command": "check",
      "file": "${file}",
      "problemMatcher": ["$mkod"],
      "group": "build",
      "label": "MKOD: Check"
    }
  ]
}
```

## Test Explorer (extension 1.0.2)

The extension registers a `MKOD` **Test Controller**. Every `.mkod` file below
the workspace `tests` folder (or the workspace root when there is no `tests`
folder) appears in the Test Explorer; `fixtures`, `build`, `dist` and
`.mkod-cache` are skipped. Running a test item executes
`markk test <file> --cache-dir <temp>\cache --report <temp>\report\<name>.md`
with both the build cache and the report in the system temporary folder, so the
workspace stays clean.

## Version switching (extension 1.0.1)

The extension finds installed compiler versions under the MKOD installation
root (`%LOCALAPPDATA%\mkod` by default, or `mkod.installRoot` / `MKOD_HOME`) and
shows the active one in the status bar as `MKOD 1.0.2`.

* Click the status bar item, the **MKOD: Select Version** button in the editor
  title bar (for `.mkod` files) or Explorer title bar, or run **MKOD: Select
  Version** from the editor context menu or Command Palette to open the version
  list. The list shows the version, folder, selection source, `default`
  and `workspace` markers.
* Choosing a version asks whether to pin it **for this project** (writes
  `.mkod-version` in the workspace root and sets the workspace `mkod.version`
  setting) or **globally** (runs `mkod use <version>`).
* The list footer offers **Refresh list**, **Set install folder...** and
  **Reset selection**.
* `mkod.version` selects a version explicitly (`1.0.1`, `1.0`, `latest`,
  `stable`). `mkod.installRoot` points at a non-default installation root.
  `mkod.executablePath` still has the highest priority when set.

Priority when nothing is configured: `mkod.version` > `.mkod-version` >
`config.json` default > latest installed version. The extension invokes the
`mkod` dispatcher with `--use <version>`, so Build/Run/Check/New Project and the
integrated terminal use the selected compiler.

The status bar is updated by file watchers on the installation root and on
`.mkod-version`; no VS Code restart is needed after installing or removing a
version. If the selected version is missing, a warning offers **Select another
version** and **How to install**.

## Commands

* **MKOD: Build Current File**
* **MKOD: Build and Run Current File**
* **MKOD: Check Current File**
* **MKOD: Run Test File**
* **MKOD: New Project**
* **MKOD: Select Version**
* **MKOD: Show Installed Versions**
* **MKOD: How to Install MKOD**
* **MKOD: Run Doctor** (`markk doctor` into the MKOD output channel)
* **MKOD: Restart Language Server**

## Settings

| Setting | Default | Meaning |
| --- | --- | --- |
| `mkod.version` | `""` | Explicit version request; empty means automatic. |
| `mkod.installRoot` | `""` | Installation root; empty means `MKOD_HOME`, then `%LOCALAPPDATA%\mkod`. |
| `mkod.executablePath` | `""` | Highest-priority mkod.exe/markk.exe path. |
| `mkod.backend` | `""` | `--backend` for build, run and the MKOD tasks (`auto`, `native`, `msvc`). |
| `mkod.link` | `""` | `--link` for build and run (`static`, `dll`). |
| `mkod.subsystem` | `""` | `--subsystem` for build and run (`console`, `windows`). |
| `mkod.includeDirs` | `[]` | Extra module folders, each passed as `-I <dir>`. |
| `mkod.formatOnSave` | `false` | Run `markk fmt <file>` after saving a MKOD file. |
| `mkod.lsp.enabled` | `true` | Start `markk lsp` for diagnostics, definition, references, rename and signature help. |

## Requirements

Windows 10/11 x64 with the MKOD dispatcher (`<root>\bin\mkod.exe`) and at least
one installed compiler version. The extension has no other runtime
dependencies.
