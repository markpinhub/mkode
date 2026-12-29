# MKOD for Visual Studio

The `visualstudio` payload folder ships one thing:

| file | what it is |
| --- | --- |
| `mkod-visualstudio-1.0.6.vsix` | the MKOD extension for Visual Studio 2022 / 2026 (`mkod.visualstudio` 1.0.6) |

Visual Studio is VSIX-only: MKOD 1.0.6 writes no drop-in configuration file for
it.

## The extension package (VSIX)

`extensions\build_extensions.ps1` builds the VSIX from
`extensions\visualstudio\MKOD.VisualStudio` with the Visual Studio MSBuild
(`MSBuild.exe -t:Restore`, then `-t:Build -p:Configuration=Release`), so the
package is produced by the same script that stages the payload. The project
template in
`extensions\visualstudio\templates\MKODProject` is packed into
`MKODProject.zip` and expanded into the VSIX as a
`Microsoft.VisualStudio.ProjectTemplate` asset.

Install it by double-clicking the file or with `VSIXInstaller.exe`:

```bat
"C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\VSIXInstaller.exe" ^
    /quiet "dist\mkod-1.0.6\extensions\visualstudio\mkod-visualstudio-1.0.6.vsix"
```

What the extension adds:

* **`.mkod` content type and syntax highlighting** - `.mkod` files open in the
  code editor and are classified by `MkodClassifier` (comments, strings,
  characters, numbers, keywords, primitive type names, function calls) using the
  standard Visual Studio classification types, so the colours follow the theme
  and can be changed in **Tools > Options > Environment > Fonts and Colors**.
* **The MKOD language server** - `MkodLanguageClient` (Visual Studio's
  `ILanguageClient`) starts `markk lsp` through the MKOD dispatcher
  `<root>\bin\markk.exe` in the folder of the project, so the normal version
  selection applies (`.mkod-version` upwards, `MKOD_VERSION`, `config.json`,
  latest). Diagnostics land in the Error List with navigation, and hover,
  completion, signature help, go to definition, references, rename, document
  symbols and formatting come from the same server. A change to
  `.mkod-version` restarts the server.
* **MKOD: Build**, **MKOD: Build and Run** and **MKOD: Run** - in the **Tools**
  menu, in the code editor context menu, and on **F5** (**Build and Run**) /
  **Ctrl+F5** (**Run**) while a `.mkod` file has focus. The target is the active
  `.mkod` document, else `main.mkod` of the solution folder. The compiler output
  goes to the **MKOD** output pane; the parsed diagnostics (MK3xxx / MK4xxx /
  MK6xxx) are added to the Error List and a double-click opens the file at the
  line and column. `markk build <file> -o <file folder>\bin\<name>.exe` is run
  (the incremental cache makes a repeat run cheap) and Build and Run / Run then
  start that executable, so the result is the same as on the command line.
* **The MKOD Project project template** - **File > New > Project > MKOD
  Project** creates `main.mkod`, `mkod.json` and a Makefile-based `.vcxproj`
  that builds and runs the program with `markk build` (it needs the *Desktop
  development with C++* workload for the Makefile project system).

The toolchain is located through `MKOD_HOME` (the MKOD installation root) or
the default `%LOCALAPPDATA%\mkod`, then `markk.exe` on `PATH`. Without a
toolchain the Build commands report it and the language client shows a
notification that names `MKOD-1.0.6-Setup.exe` and `MKOD_HOME`.

Building the package requires the *Visual Studio extension development*
workload (MSBuild + the VSSDK BuildTools NuGet package, restored automatically)
and the .NET Framework 4.7.2 targeting pack. The build output goes to
`extensions\build\visualstudio\` (ignored by git).

## No drop-in descriptor

`mkod-lsp.json` (a drop-in language-server descriptor of the earlier 1.0.6
build) is no longer shipped. Visual Studio is detected through its per-user
instance folders (`%APPDATA%\Microsoft\VisualStudio\17.0_*`, ...), and
`markk editors install --editors visualstudio` (and the installer) write no
configuration file: they delete a stale
`%APPDATA%\Microsoft\VisualStudio\mkod-lsp\mkod-lsp.json` left by an earlier
1.0.6 build, prune the folder when it becomes empty, restore a foreign file
that was saved as `mkod-lsp.json.mkod-backup`, and point at the VSIX package
instead. `markk editors remove --editors visualstudio` does the same and never
writes a descriptor.

The MKOD support is installed through `VSIXInstaller.exe` or the Extension
Manager only.

