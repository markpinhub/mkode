# MKOD — the Mark Kod programming language (MarkK 1.0.7 compiler)

MKOD is a statically typed, indentation based systems language that compiles to
native Windows x64 code. The compiler, **MarkK**, is written in C++20 and
lowers MKOD source through its own front-end (lexer → parser → AST). Programs
are then compiled either by the **native x64 backend** (direct AST → x64 → PE32+
writer for the complete language and standard library, no C++ compiler required)
or by the existing **MSVC backend** (generated C++20 → cl.exe → .exe). Either
way a MKOD program becomes a real native executable with no virtual machine and
no interpreter.

```
 MKOD source (.mkod) → lexer → parser → AST → native x64 → PE32+ (.exe)
                                           └→ C++20 → MSVC → .exe (fallback)
```

## Status

| Component | State |
| --- | --- |
| Diagnostics engine | done |
| Lexer (tokens, indentation, literals) | done |
| Parser (declarations, statements, expressions) | done |
| Module loader (`import`, MK4xxx) | done |
| Semantic analysis and type checking (MK3xxx / MK4xxx) | done |
| C++20 code generation (MK5xxx) | done |
| Native x64 backend (PE32+ writer, full language + standard library) | done |
| MSVC back-end (MK6xxx) + static CRT + own `mkod_rt.dll` | done |
| `markk check` / `tokens` / `ast` / `doctor` | done |
| `markk build` / `run` (with program arguments) / `emit-cpp` / `new` / `test` / `clean` | done |
| `markk fmt` / `format` and `markk lsp` (definition, references, rename, prepareRename, signatureHelp, workspace/symbol) | done |
| Version dispatcher (`bin\mkod.exe`), side-by-side versions and `.mkod-version` | done |
| Editor support 1.0.6: VS Code extension (highlighting, build/run, version selector, problem matcher, tasks, Test Explorer, std.webview snippets), Visual Studio extension (VSIX: `.mkod` highlighting, `markk lsp`, Build/Run, Error List, project template) and drop-in `markk lsp` configuration for Windsurf, JetBrains IDEs, Visual Studio, Neovim, Vim, Sublime Text, Notepad++, Kate, Zed, Helix and Emacs | done |
| Standard library: `core`, `io`, `math`, `fs`, `file`, `path`, `env`, `args`, `system`, `time`, `process`, `log`, `hash`, `sb`, `strings`, `collections`, `random`, `datetime`, `test`, `thread`, `sync`, `net`, `http`, `json`, `gui`, `graphics`, `gfx3d`, `browser`, `compress`, `db`, `ini`, `media`, `term`, `uuid`, `url`, `csv`, `crypto`, `encoding`, `xml`, `regex`, `zip`, `dialog`, `clipboard`, `registry`, `websocket`, `devices`, `webview`, `app`, `tray`, `imgui`, `assets`, `audio`, `physics`, `engine`, `multiplayer`, `editor` (56 modules) | done |
| 3D graphics (1.0.7): `std.gfx3d` over Direct3D 11, Direct3D 12, Vulkan and OpenGL, one HLSL source translated at build time (DXBC / SPIR-V / GLSL) | done |
| Dear ImGui (1.0.7): `std.imgui` - the original C++ library vendored in `runtime/third_party/imgui` and linked into `mkod_rtlib.lib` / `mkod_rt.dll`, `imgui_impl_win32` plus a renderer backend for all four `std.gfx3d` backends, no SDK and no extra DLL | done |
| Desktop app framework (1.0.7): `std.app` on WebView2 (commands, events both ways, permissions, settings file, embedded resources) and `std.tray` (tray icon + menu, autostart, single instance, notifications) | done |
| Graphics stage (1.0.7): a shadow map for the directional light, a cubemap skybox, GPU skinning (`bones`) and the HDR post chain (`post`: bloom, ACES tonemapping, FXAA) on all four backends, the interface drawn after the chain | done |
| Animation player (1.0.7): `std.assets.Player` plays glTF clips with cross-fades, `node_matrix` gives the pose | done |
| Native runtime (`runtime/src/rt_*.cpp` + `mkod_rt.dll`) | done |

MKOD 1.0.7 is usable end to end: a program is lexed, parsed, type checked and
lowered either to native x64 machine code or to a single C++20 translation
unit compiled by MSVC. Both paths produce a native Windows executable without a
VC++ runtime dependency (`/MT` on the MSVC path, own `mkod_rt.dll` for the
native path). 1.0.7 keeps full source compatibility with 1.0 through 1.0.6.
Since 1.0.6 there is automatic release of the heap objects the native backend creates
(`markk run --memory-report` shows the counters), `Box<T>` / `Rc<T>` / `Weak<T>`,
`ref T` parameters, `move(x)`, `include_text("path")`, left-to-right evaluation
on both backends, `std.webview` (46th module, a real WebView2 window),
`markk editors list|install|remove` (VS Code family VSIX + drop-in `markk lsp`
configuration for the JetBrains IDEs, Neovim, Vim, Sublime Text, Notepad++, Kate,
Zed, Helix and Emacs), the Visual Studio extension package
(`mkod-visualstudio-1.0.7.vsix`, VSIX-only - no drop-in descriptor) and the
installer's component and editor selection - see [`CHANGELOG.md`](CHANGELOG.md).

MKOD 1.0.7 adds the 3D, engine and audio modules and keeps everything 1.0.6 had: **`std.gfx3d`**,
one 3D API over Direct3D 11, Direct3D 12, Vulkan and OpenGL (window, meshes,
textures, camera, transforms, depth buffer, one light, OBJ loading, custom
vertex buffers and custom shaders loaded from a `.g3dpack`, with Direct3D 11 as
the fallback when a backend cannot start) and the graphics stage on top of it
(a shadow map, a cubemap skybox, GPU skinning and the HDR post chain), a glTF
animation player in `std.assets`, **`std.app`**, a desktop-app
framework on WebView2 in the MKOD style (page -> MKOD commands, events both
ways, permissions, a settings file, embedded resources and a plain sentence
instead of a COM error when the WebView2 runtime is missing), **`std.tray`**
(tray icon with a menu, minimise to tray, autostart, the single-instance lock
and Windows 10/11 notifications) and **`std.imgui`** - Dear ImGui, the original
C++ library, vendored in `runtime/third_party/imgui` and linked into the runtime,
drawing through the device of `std.gfx3d` on all four backends (windows, tables,
tabs, trees, menus, popups, the widgets, the two themes, TTF fonts with Cyrillic;
no docking and no multi-viewport, which exist only in the docking branch). One
HLSL source,
`tools/shader/scene.hlsl`, is translated at build time into DXBC
(`D3DCompile` in `d3dcompiler_47.dll`), SPIR-V (dxc) and GLSL 330 (spirv-cross) by
`tools/shader/translate_shaders.ps1`; that one folder - script, HLSL source,
translators and licences - ships in `tools\shader` exactly as the source tree
has it - see
[`CHANGELOG.md`](CHANGELOG.md). A visible `std.gfx3d` window presents through a
swap chain on Direct3D 11, Direct3D 12 and Vulkan and through an FBO blit on
OpenGL, and on a laptop with two GPUs every backend renders on the **discrete**
one (`gfx3d.gpu_count()` / `gpu_name()` / `use_gpu()`, or the `MKOD_GPU`
environment variable, pick another).

## What ships in the box

| Area | Module | Highlights |
| --- | --- | --- |
| 2D graphics | `std.graphics` | software ARGB canvas, line/rect/ellipse/triangle/circle, GDI text, blit, BMP + PNG writers, PNG/JPEG/GIF/BMP/TIFF loading (WIC), window presentation |
| GPU backends | `std.graphics` | Direct3D 11 clear + GPU read-back, Direct3D 12 device, OpenGL context + read-back, Vulkan loader/instance probe (SEH-guarded) |
| Embedded browser | `std.browser` | WebView2 runtime detection, Edge `--app` windows (track/wait/close), `open_external` |
| Web UI (1.0.6) | `std.webview` | real WebView2 window of the program's own (title, icon, size): open any site, `from_html`, script on load, F12 DevTools, profile folder, events (`navigating`, `navigated`, `title`, `message`, `newwindow`, `script`, `failed`, `closed`), bridge script (`mkod.send`/`mkod.onMessage`), `show`/`hide` (1.0.7) |
| 3D graphics (1.0.7) | `std.gfx3d` | one API, four backends (Direct3D 11, Direct3D 12, Vulkan, OpenGL 3.3; Vulkan and OpenGL loaded at run time): off-screen colour + depth target, visible window (swap chain on Direct3D 11/12 and Vulkan, FBO blit on OpenGL), camera, model matrix, one directional light, tint, meshes (built-in cube/plane, Wavefront OBJ), textures (solid, checker, PNG/BMP/JPEG/GIF/TIFF), custom vertex buffers, custom shaders from a `.g3dpack`, pixel read-back, backend selection with Direct3D 11 fallback; **physically based lighting** (`pbr`, `material`, `emissive`), **eight point lights**, frustum culling (`visible_box`), instancing (`draw_instanced`, `gfx3d.Batch`), particles (`gfx3d.Particles`), **the graphics stage** - a shadow map for the directional light (`shadows`, `shadow_size`, `shadow_box`, 3x3 PCF), a cubemap skybox (`Texture.cubemap`, `skybox`), GPU skinning (`Mesh.skin_vertex`, `bones`, up to 64 bones) and HDR post-processing (`post`, `post_setup`: bloom, ACES tonemapping, FXAA) - and window input (`key_down`, `key_pressed`, `mouse_x`, `mouse_y`, `mouse_down`, `mouse_pressed`) |
| Game assets (1.0.7) | `std.assets` | glTF 2.0 models through cgltf (nodes, meshes, primitives, materials, positions/normals/UVs/indices, skin joints and weights, images, animation clips) and PNG/JPEG images through stb_image, synchronous or loaded in the background (`Job.model_async` / `Job.image_async`), `Mesh.to_gfx` / `Node.apply` straight to `std.gfx3d`, and an animation `Player` (clip playback with cross-fades between clips, `play`/`update`/`stop`, `node_matrix` for the pose) |
| Audio engine (1.0.7) | `std.audio` | a mixer on miniaudio: WAV/FLAC/MP3/OGG, a voice per sound (play, stop, volume, pan, pitch, loop), 3D sound with a listener, master volume |
| Physics (1.0.7) | `std.physics` | rigid-body physics on **Jolt Physics** (vendored, MIT): boxes, spheres, capsules, convex hulls and static triangle meshes, rotations (quaternion and Euler), angular velocity and torque, joints (fixed, hinge with limits, point, distance), sensor triggers, raycasts with normals, overlap queries and a character controller on Jolt `CharacterVirtual` |
| Game layer (1.0.7) | `std.engine` | written in MKOD on top of the above: `Transform`, `Scene` with a parent hierarchy (`set_parent`, `world_matrix`), components (`add_component`, `set_value`, `value`), prefabs (`save_prefab`, `spawn_prefab`), `draw` and JSON `save`/`Scene.load`, `Camera` (`look_from`, `orbit`), `InputMap` (actions on keys, mouse and gamepad, WASD/stick axes, right stick, triggers, `rumble`), `FixedStep` |
| Multiplayer (1.0.7) | `std.multiplayer` | **ENet** 1.3.18 (MIT) vendored in `runtime/third_party/enet`: a server or a client host, reliable and unreliable channels on two channel ids, connect/disconnect/receive events and peer RTT; a text wire format with a validation gate on every packet (size 1..512 bytes, known type, sender rights - a client may only send its own input and RPCs); `NetWorld` object replication with snapshots, interpolation between the last two snapshots, client prediction with reconciliation, an RPC queue, removal of a player's objects when they leave (`remove`, `remove_owned`, automatic on disconnect), and a LAN lobby (UDP beacon on port 27400, `discover`) |
| Editor (1.0.7) | `std.editor` + `examples\editor.mkod` | the editor is an MKOD program on `std.imgui`: a 3D viewport with a three-colour gizmo (and the 1.0.7 graphics stage: skybox, shadows, a skinned marker, post-processing, each switchable from the View menu), Hierarchy / Inspector / Scene panels, transform drags, parenting, components, glTF import, Play / Stop on `std.physics`, scene save / load and prefab export; `std.editor` is the document behind it so the logic is tested without a window |
| Two-player game (1.0.7) | `examples\game_two_players.mkod` | a host (server + player 1 in one window) and a join (player 2 over ENet) in the same arena: Jolt physics on the server, `NetWorld` snapshots, prediction and interpolation on the client, kick RPCs, a HUD on `std.imgui`, and the graphics stage - a cubemap sky, a shadow map, post-processing and a skinned flag over the ball |
| GPU choice (1.0.7) | `std.gfx3d` | `gpu_count()`, `gpu_name(index)`, `use_gpu(index)` and `gpu_choice()`, plus the `MKOD_GPU` environment variable (a name or an index): every backend renders on the **discrete** GPU of a two-GPU laptop unless the program (or `MKOD_GPU`) asks for the integrated one; `Device.info()` reports the adapter that is really in use |
| Desktop apps (1.0.7) | `std.app` | WebView2 app framework: `mkod.invoke` calls into MKOD `command` handlers, events both ways (`mkod.emit`/`mkod.on`), permissions (`allow`/`allow_all`), a JSON settings file per app in `%APPDATA%\MKOD\<name>`, embedded resources (`include_text` + `add_resource`), `minimise_to_tray`, `notify`, `available`/`unavailable_message` |
| Tray and startup (1.0.7) | `std.tray` | tray icon with tooltip and `.ico`, right-click menu (`add_item`/`add_separator`), `poll` events, Windows 10/11 notifications through the icon, autostart (`HKCU\...\Run`), single-instance lock |
| User interface (1.0.7) | `std.imgui` | Dear ImGui 1.93.1 (MIT) vendored in `runtime/third_party/imgui` and linked into the runtime: `imgui_impl_win32` plus a renderer backend for each `std.gfx3d` backend (Direct3D 11/12, Vulkan without an SDK, OpenGL 3), windows and layout (children, columns, tables, tabs, trees, menus, popups, tooltips), widgets with `ref` values (checkbox, radio, sliders, drags, inputs, combo, list box, colour, progress, image of a `std.gfx3d` texture, plots), dark and light themes, TTF fonts with Cyrillic, `want_capture_mouse`/`want_capture_keyboard`, DPI and window resize |
| Compression | `std.compress` | MSZIP (Windows Compression API), own DEFLATE/zlib/gzip (1.0.2), Base64, hex |
| Data | `std.db`, `std.ini` | embedded key/value database with persistence + compaction, INI parser/serialiser |
| Media | `std.media` | asynchronous WAV playback, RIFF duration, system sounds |
| Input devices (1.0.4) | `std.devices` | XInput gamepads loaded at run time: connect state, sticks/triggers/buttons, rumble, battery, deadzone helper |
| Console input (1.0.4) | `std.io`, `std.term` | `read_line`, `input`, `try_read_i32/i64/f64`, `read_password`, `ask_yes_no`, `read_key`/`key_pressed` with `KEY_*`, polled `is_key_down`, `mouse_x`/`mouse_y`/`mouse_button_down`, window title, progress bar |
| Platform | `std.fs`, `std.net`, `std.http`, `std.websocket`, `std.json`, `std.gui`, `std.thread`, `std.sync`, `std.hash`, `std.log`, `std.time`, `std.process` | files, TCP/UDP/DNS, HTTP server + client, WebSocket client (1.0.2, ws:// and wss://), JSON, Win32 GUI, threads, hashing, logging, clocks, child processes |
| Text & data (1.0.1) | `std.sb`, `std.strings`, `std.collections`, `std.random`, `std.datetime`, `std.test` | StringBuilder, parsing/formatting/UTF-8 helpers, typed maps/sets/stacks/queues and array algorithms, PRNG + BCrypt secure random, ISO 8601 dates, assertions/reporting |
| P2 modules (1.0.1, extended in 1.0.2) | `std.term`, `std.uuid`, `std.url`, `std.csv`, `std.crypto`, `std.encoding`, `std.xml`, `std.regex`, `std.zip`, `std.dialog`, `std.clipboard`, `std.registry` | ANSI/VT terminal control, UUID v4/v7, URL encoding/parsing, RFC 4180 CSV, SHA/HMAC/PBKDF2, Base64URL/hex/UTF-16/CP1251, XML DOM, own regex engine (1.0.2, with a `Regex` type and step limit), ZIP archives (stored and deflated in 1.0.2), native dialogs, clipboard and registry |

## AI model reference

AI coding assistants should read [`PROMPT_FOR_AI_MODELS.MD`](PROMPT_FOR_AI_MODELS.MD)
before generating MKOD code. It is the complete MKOD 1.0.7 reference: lexical
and syntactic rules, the type system, the built-in array/string methods, the
foreign function interface (including the `extern "<dll>":` form), every
standard-library module and its public API, the diagnostic codes, idioms,
pitfalls and complete working examples. The file ships in the installer payload
(installed next to `README.md`) and in the source release archive.

## Requirements

* Windows 10/11 x64
* **No Visual Studio is required** to run the compiler or to build MKOD
  programs: the native x64 backend supports the complete language and all 56
  standard-library modules. The compiler, `mkod_rt.dll` and generated programs
  use the static CRT and depend only on Windows DLLs.
* Visual Studio 2022 or 2026 (the *Desktop development with C++* workload) is
  needed only to build the MarkK compiler itself from source and for the
  optional **MSVC backend** (`--backend=msvc`). CMake ≥ 3.20 and Ninja (bundled
  with Visual Studio) are only needed for a source build.
* No Visual C++ Redistributable is needed: `markk.exe`, generated `.exe` files
  (/MT) and `mkod_rt.dll` are linked against the static CRT.

## Install

The release ships a console installer, `MKOD-1.0.7-Setup.exe`, built from
`installer/`. It installs one compiler version next to any already installed
versions and updates a small version dispatcher:

```
%LOCALAPPDATA%\mkod\             (installation root, override with MKOD_HOME)
    bin\mkod.exe, bin\markk.exe  (version dispatcher, the only PATH entry)
    1.0.6\                       (older release, found automatically)
    1.0.7\                       (this release)
    config.json                  (global default version)
```

`MKOD-1.0.7-Setup.exe` installs into `<root>\1.0.7`, copies the dispatcher to
`<root>\bin` and adds only `<root>\bin` to the per-user `PATH`. Without
`--root`, the installation root is `MKOD_HOME` when set and
`%LOCALAPPDATA%\mkod` otherwise (the same rule the dispatcher and the VS Code
extension use). Old direct version folders on `PATH` (for example
`...\mkod\1.0`) are replaced by `<root>\bin` during setup, so a previous 1.0
installation keeps working without being reinstalled.

```bat
MKOD-1.0.7-Setup.exe               :: interactive: confirm the folder and PATH
MKOD-1.0.7-Setup.exe --yes         :: unattended: install and add <root>\bin to PATH
MKOD-1.0.7-Setup.exe --yes --no-path
MKOD-1.0.7-Setup.exe --yes --no-extensions   :: skip the editor support
MKOD-1.0.7-Setup.exe --extensions            :: configure every detected editor silently
MKOD-1.0.7-Setup.exe --editors neovim,zed    :: only the named editors
MKOD-1.0.7-Setup.exe --dir D:\tools\mkod\1.0.2 --yes
MKOD-1.0.7-Setup.exe --root D:\tools\mkod --yes  :: explicit installation root
MKOD-1.0.7-Setup.exe --set-default  :: make 1.0.2 the global default
MKOD-1.0.7-Setup.exe --list         :: list installed versions
MKOD-1.0.7-Setup.exe --uninstall 1.0 --yes --no-extensions
MKOD-1.0.7-Setup.exe --uninstall-all --yes --no-extensions
```

Options: `--dir <path>` (version folder), `--root <path>`, `--yes` (`-y`),
`--path`, `--no-path`, `--set-default`, `--list`, `--uninstall [version]`,
`--uninstall-all`, `--extensions`, `--no-extensions` / `--no-editors`,
`--components <list>` (`examples`, `docs`, `editors`; the compiler, `std` and
the runtime are always installed), `--editors <list>` (`vscode`, `insiders`,
`cursor`, `codium`, `windsurf`, `jetbrains`, `visualstudio`, `neovim`, `vim`,
`sublime`, `notepadpp`, `kate`, `zed`, `helix`, `emacs`, `none`), `--help`. A direct
version folder (`--dir`) continues to mean exactly that folder; the installation
root is its parent. The installer copies only the release payload; programs need
no Visual Studio, while the optional MSVC backend needs the Visual Studio C++
workload described above.

### Several versions at once

All installed versions live side by side; the dispatcher chooses one per call:

```bat
mkod versions                 :: list versions, current marked with *
mkod versions --json          :: machine-readable list (VS Code extension)
mkod use 1.0.2                :: make 1.0.2 the global default
mkod use 1.0.2 --local        :: write .mkod-version in the current folder
mkod which                    :: print the selected markk.exe
mkod --use 1.0 build app.mkod :: run a command with a specific version
mkod uninstall-version 1.0    :: remove one version (--yes skips the prompt)
mkod --version                :: dispatcher + selected compiler version
```

Selection priority (highest first): `--use <version>` (`--mkod-version`, `-U`),
`MKOD_VERSION`, `.mkod-version` in the current folder or any parent, the global
default in `config.json`, then the newest installed version by semver.
Version requests accept an exact version (`1.0.2`), a prefix (`1.0` selects the
exact `1.0` folder when it exists, otherwise the newest `1.0.x`), `latest` and
`stable` (newest release without `-beta`/`-rc`). An unknown version reports
**MK6008**, lists the installed versions and exits with code 2. `markk new`
writes `.mkod-version` into the new project; keep that file in version control.

`mkod.cmd` / `markk.cmd` inside a version folder still set `MKOD_STD`,
`MKOD_RUNTIME_INCLUDE` and `MKOD_RUNTIME_LIB` relative to that folder, so the
portable `dist\\mkod-1.0.7\\` copy can be moved anywhere. The dispatcher does the
same for every version it launches. A new terminal is needed before the updated
`PATH` is visible:

```bat
mkod --version
mkod versions
mkod new hello
mkod run examples\hello.mkod
```

## Editor support

The MKOD editor support ships inside the installer payload and can be
installed directly from `MKOD-1.0.7-Setup.exe`. The extension version always
matches the MKOD version (currently 1.0.7).

* **Visual Studio Code** (`mkod.mkod` 1.0.7) - TextMate syntax highlighting for
  `.mkod`, auto-closing brackets and quotes, line comments, string
  interpolation, numbers, functions, types and keywords, a snippet library for
  the core constructs (including `std.compress`, `std.zip`, `std.regex`,
  `std.thread` and `std.http`), `.mkod` file association, a **Get Started with
  MKOD** walkthrough on the Welcome/Get Started page, the commands **MKOD: Build
  Current File**, **MKOD: Build and Run Current File**, **MKOD: Check Current
  File**, **MKOD: New Project** and **MKOD: Select Version**, plus a status-bar
  version indicator. The extension scans the installation root, lists installed
  versions (with the selection source, `default` and `workspace` markers), pins
  a version for the workspace by writing `.mkod-version` or switches the global
  default through `mkod use`. Build/Run/Check/New Project and the integrated
  terminal use the selected version through `mkod --use <version>` or the
  version's `markk.exe` directly. Settings: `mkod.version`,
  `mkod.installRoot`, `mkod.executablePath` (highest priority when set). File
  watchers on the install root and `.mkod-version` update the status bar
  without restarting VS Code; a missing pinned version offers **Select another
  version** and **How to install**. If `mkod` is not on `PATH` the extension
  falls back to the default install folder `%LOCALAPPDATA%\mkod`.
  **MKOD: Select Version** is also a button in the editor title bar for `.mkod`
  files and in the Explorer title bar, and it is available in the editor context
  menu, the status bar and the Command Palette. If commands ever report
  `command 'mkod.runFile' not found`, open the **MKOD** output channel and
  **Developer: Show Running Extensions** to inspect activation errors.

  New in 1.0.2:

  * **Problems panel** - the `mkod` problem matcher parses
    `file:line:col: error MK####: message` lines produced by
    `markk --diagnostics-format colon` (the default `text` layout is unchanged).
  * **Tasks** - a `mkod` task type and provider contribute **MKOD: Build**,
    **MKOD: Run**, **MKOD: Check** and **MKOD: Test**; the tasks run
    `markk <command> --diagnostics-format colon <file>` with the `$mkod`
    problem matcher attached.
  * **Test Explorer** - a `MKOD` test controller discovers `.mkod` files under
    the workspace `tests` folder and runs `markk test <file>` with the build
    cache and the Markdown report in a temporary folder, so the workspace is
    never polluted.
  * **Snippets** - import and round-trip snippets for `std.compress`, `std.zip`,
    `std.regex`, `std.thread` and `std.http`.

### Reinstalling the VS Code extension

The extension version equals the MKOD version (`mkod.mkod` 1.0.7, package
`mkod-1.0.7.vsix`). To replace an existing copy with the same version:

```bat
code --uninstall-extension mkod.mkod
:: close every VS Code window and start VS Code again
code --install-extension "<path>\mkod-1.0.7.vsix" --force
```

`<path>` is for example `dist\\mkod-1.0.7\\extensions\vscode\mkod-1.0.7.vsix`
or `%LOCALAPPDATA%\\mkod\\1.0.7\\extensions\vscode\mkod-1.0.7.vsix`. The MKOD
setup executable performs the same update: it deletes the previous
`mkod.mkod-*` extension folder and runs `code --install-extension <vsix>
--force`.

MKOD 1.0.6 does the same in one command, for every editor that is installed:

```bat
markk editors list                              :: what is installed, where, configured?
markk editors install                           :: configure every detected editor
markk editors install --editors vscode,cursor   :: only the named editors
markk editors install --vsix D:\mkod-1.0.7.vsix :: a VS Code package from somewhere else
markk editors remove                            :: remove the MKOD configuration
```

`--editors` takes `vscode`, `insiders`, `cursor`, `codium`, `windsurf`,
`jetbrains`, `visualstudio`, `neovim`, `vim`, `sublime`, `notepadpp`, `kate`,
`zed`, `helix`, `emacs`, `all` (the default) or `none`; `--components editors`
and `--editors` of the installer select the same editors during an
installation. A failed launcher (exit code other than 0) is reported and makes
the command exit 1. Visual Studio is VSIX-only: `markk editors install
--editors visualstudio` writes no configuration file, it only deletes the
obsolete `mkod-lsp.json` descriptor an earlier 1.0.6 build left in
`%APPDATA%\Microsoft\VisualStudio\mkod-lsp\` (restoring a foreign file saved as
`mkod-lsp.json.mkod-backup`) and points at the package below.

### Visual Studio extension (VSIX)

`extensions\visualstudio\mkod-visualstudio-1.0.7.vsix` is the MKOD extension
for Visual Studio 2022 and Visual Studio 2026 (`mkod.visualstudio` 1.0.7),
built by `extensions\build_extensions.ps1` with the Visual Studio MSBuild from
`extensions\visualstudio\MKOD.VisualStudio`. It is the only Visual Studio
delivery: MKOD writes no drop-in descriptor for Visual Studio, and the
installer and `markk editors` print the `VSIXInstaller.exe` command instead of
copying a file.

Install it with `VSIXInstaller.exe` (or double-click the file, or **Extensions >
Manage Extensions > Install from file**):

```bat
"C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\VSIXInstaller.exe" ^
    /quiet "dist\\mkod-1.0.7\\extensions\visualstudio\mkod-visualstudio-1.0.7.vsix"
```

* `.mkod` content type and lexical syntax highlighting (comments, strings,
  characters, numbers, keywords, primitive type names, function calls) with the
  standard Visual Studio classification types, so the colours follow the theme
  and **Tools > Options > Environment > Fonts and Colors**
* the MKOD language server - `markk lsp` through the MKOD dispatcher
  `<root>\bin\markk.exe`, so `.mkod-version`, `MKOD_VERSION`, `config.json` and
  the latest version apply exactly as on the command line; diagnostics in the
  Error List, hover, completion, signature help, go to definition, references,
  rename, document symbols and formatting
* **MKOD: Build**, **MKOD: Build and Run** and **MKOD: Run** in the Tools menu,
  in the code editor context menu and on **F5** / **Ctrl+F5** while a `.mkod`
  file has focus; the compiler output goes to the **MKOD** output pane and the
  diagnostics (MK3xxx / MK4xxx / MK6xxx) to the Error List, where a double-click
  opens the file at the line and column
* the **MKOD Project** project template (**File > New > Project**):
  `main.mkod`, `mkod.json` and a Makefile-based `.vcxproj` that builds with
  `markk build` (needs the *Desktop development with C++* workload)

The toolchain is found through `MKOD_HOME` or the default install folder
`%LOCALAPPDATA%\mkod`, then `markk.exe` on `PATH`; without one the commands say
so and the language client shows a notification. Building the VSIX needs the
*Visual Studio extension development* workload; the intermediates go to
`extensions\build\visualstudio\` (ignored by git). Details:
[`extensions/visualstudio/README.md`](extensions/visualstudio/README.md).

### Other editors (drop-in `markk lsp` configuration)

The VS Code family installs the VSIX package; the other editors receive
drop-in files from `extensions\<editor>\` that start `markk lsp`. Visual Studio
is the exception: it is VSIX-only, so no drop-in file is written for it (the
obsolete `mkod-lsp.json` of an earlier build is deleted instead). An existing
foreign file with the same name is saved as `<file>.mkod-backup` first, a
shared file (`Zed\settings.json`, `Helix\languages.toml`, `Emacs\init.el`) is
merged (a `lsp.mkod` key or a `>>> MKOD` ... `<<< MKOD` block) and only that
part is removed again - the rest of the file is never touched.

| Editor | `--editors` id | Written to |
| --- | --- | --- |
| Windsurf | `windsurf` | `windsurf.cmd --install-extension mkod-<version>.vsix --force` (VS Code family) |
| JetBrains IDEs | `jetbrains` | `%APPDATA%\JetBrains\<Product>\lsp4ij\mkod.json` |
| Visual Studio | `visualstudio` | nothing (VSIX-only): `mkod-visualstudio-<version>.vsix` with `VSIXInstaller.exe`; an obsolete `mkod-lsp.json` is deleted |
| Neovim | `neovim` | `%LOCALAPPDATA%\nvim\lsp\mkod.lua`, `...\ftdetect\mkod.lua` |
| Vim | `vim` | `%USERPROFILE%\vimfiles\plugin\mkod_lsp.vim`, `...\ftdetect\mkod.vim` |
| Sublime Text | `sublime` | `%APPDATA%\Sublime Text\Packages\User\mkod.sublime-syntax`, `LSP-mkod.sublime-settings` |
| Notepad++ | `notepadpp` | `%APPDATA%\Notepad++\userDefineLangs\mkod.xml`, `...\plugins\Config\mkod-lsp.xml` |
| Kate | `kate` | `%LOCALAPPDATA%\kate\lspclient\mkod.json`, `...\syntax\mkod.xml` |
| Zed | `zed` | `%APPDATA%\Zed\settings.json` (`lsp.mkod` entry) |
| Helix | `helix` | `%APPDATA%\helix\languages.toml` (`>>> MKOD` block) |
| Emacs | `emacs` | `%APPDATA%\.emacs.d\mkod-lsp.el`, `...\init.el` (`>>> MKOD` block) |

A compiler installed without the `extensions\<editor>` files reports `MK6012`.

### Source and console encoding

The compiler accepts UTF-8 sources with or without a BOM, UTF-16 LE/BE files and
files saved in the Windows ANSI code page (Windows-1251 on Russian Windows), so a
file saved by Visual Studio, Notepad or the VS Code "Save with encoding" command
builds without conversion. `mkod` and the generated programs write UTF-8 text
through the console API (or convert it to the console code page for pipes), so
Russian strings are shown correctly in cmd.exe, Windows PowerShell 5.1, Windows
Terminal and the VS Code integrated terminal. `mkod run` now runs the produced
executable with the terminal attached: output appears live and programs that read
from stdin keep working.

## Build

From a *Developer Command Prompt for VS*, or by calling `VsDevCmd.bat` first:

```bat
call "C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\Tools\VsDevCmd.bat" -arch=x64
cmake -G Ninja -B build -S .
cmake --build build
```

The compiler executable is written to `build\bin\markk.exe`. The build uses the
static CRT (`/MT`) for `markk.exe`, `mkod_rtlib.lib` and `mkod_rt.dll`, so the
release binaries do not require the Visual C++ Redistributable at run time.

The editor packages are built separately and staged into the payload folder:

```bat
powershell -ExecutionPolicy Bypass -File extensions\build_extensions.ps1
```

That writes the VS Code VSIX, the Visual Studio VSIX (built with the Visual
Studio MSBuild, so Visual Studio 2022/2026 with MSBuild must be installed) and
the drop-in files of the other editors to
`dist\mkod-<version>\extensions\vscode\`, `...\visualstudio\` and
`...\<editor>\`.

## Test

```bat
ctest --test-dir build --output-on-failure
```

The suite contains unit tests for the lexer, the parser, semantic analysis and
the code generator, CLI integration tests that drive the real `markk.exe`
(including `fmt --check`, a live LSP client that exercises every language-server
request, and `markk test` on a single file), end-to-end tests that compile and
run MKOD programs, native/MSVC backend parity tests for every program under
`tests/`, P2 module end-to-end tests, a DLL dependency whitelist check that
rejects any `vcruntime`/`msvcp` dependency in a generated executable, PE resource
and reproducibility tests, native cache and debug-map tests, and a repository
layout check (`scripts/check_repo_layout.ps1`). `tests/perf/` contains the
string/print benchmarks (`scripts/perf.ps1`).

`markk` can also build and execute the programs under `tests/` itself:

```bat
build\bin\markk.exe test tests --suite all --report .mkod-cache\test-report.md
build\bin\markk.exe test --suite web --timeout 120000
build\bin\markk.exe test tests\std
build\bin\markk.exe test tests\std\compress_test.mkod   :: a single test file
build\bin\markk.exe test tests\perf
```

Exit code 0 means PASS, 77 means SKIP and 124 means the timeout expired. Reports
are only written when `--report <file>` is given; `.mkod-cache\` is ignored by
git.

## Command line

```
markk <command> [options] <file.mkod>

  check <file>      Lex, parse and type-check a file
  tokens <file>     Print the token stream produced by the lexer
  ast <file>        Parse a file and summarise the syntax tree
  build <file>      Compile a file to a native executable
  run <file> [args] Build and run a file; extra arguments are passed to the program
  emit-cpp <file>   Write the generated C++ and stop
  fmt <file>        Format a source file in place (--check verifies only)
  lsp               Run the MKOD language server (JSON-RPC on stdin/stdout)
  new <name>        Create a new project
  test [dir|file]   Build and run every .mkod file in a directory, or one file
  clean             Remove the build cache
  doctor            Show available backends, toolchain and runtime paths
  editors <action>  Install, remove or list the MKOD language support:
                    list (default), install, remove. The VS Code family
                    (vscode, insiders, cursor, codium, windsurf) gets the
                    VSIX package; jetbrains, neovim, vim, sublime,
                    notepadpp, kate, zed, helix and emacs get drop-in
                    configuration files that start 'markk lsp'; Visual
                    Studio (visualstudio) is VSIX-only: install the
                    MKOD.VisualStudio package with VSIXInstaller.exe
                    (--editors <list> narrows the editors, --vsix <path>
                    points at a package that is not next to markk.exe)

Options:
  -o, --output <exe>    Output executable (build/run/net)
  --cache-dir <dir>     Build cache directory (default .mkod-cache)
  --std <dir>           Location of the MKOD standard library
  -I, --lib <dir>       Additional module search directory
  --backend <mode>      Backend: auto (default), native, msvc
  --strict              Ownership and borrow checks (MK3060-MK3065, opt-in)
  --link <mode>         MSVC runtime linking: static (default) or dll
  --diagnostics-format <text|colon>
                        Diagnostic layout: text (default) or one
                        `file:line:col: error MK####: message` line per diagnostic
                        (`msvc` is accepted as an alias of colon)
  --subsystem <name>    PE subsystem: console (default) or windows (native/GUI)
  --icon <file.ico>     Embed an application icon in the executable
  --manifest <file>     Replace the built-in application manifest
  --product-name <text>, --company <text>, --description <text>,
  --file-version <a.b.c.d>  PE version resource fields
  --report <file>       Write a Markdown report of the test run
  --suite <name>, --timeout <ms>  Test selection and per-test timeout
  --editors <list>      editors: vscode, insiders, cursor, codium, windsurf,
                        jetbrains, visualstudio, neovim, vim, sublime,
                        notepadpp, kate, zed, helix, emacs, all or none
  --vsix <file>         editors install: the VS Code family package to install
  --emit-cpp            Keep the generated C++ (build)
  --check               fmt: report whether the file is already formatted
  -f, --force           Rebuild even when nothing changed
  -g, --debug           Build with debug information (.mkodmap + panic stack)
  -v, --verbose         Print the backend command lines
  --dump-tokens, --dump-ast, -q/--quiet, -V/--version, -h/--help
```

`mkod` additionally handles the dispatcher commands `versions`, `use`, `which`
and `uninstall-version`, and the `--use <version>` option; see
[Several versions at once](#several-versions-at-once). The table above is
implemented by the selected version's `markk.exe`, so `mkod check ...` and
`markk check ...` are equivalent after selection.

Examples:

```bat
build\bin\markk.exe --version
build\bin\markk.exe doctor
build\bin\markk.exe check examples\hello.mkod
build\bin\markk.exe build examples\hello.mkod -o hello.exe
build\bin\markk.exe build examples\hello.mkod --backend=native --link=dll
build\bin\markk.exe run examples\fibonacci.mkod
build\bin\markk.exe run examples\p2_text_demo.mkod
build\bin\markk.exe emit-cpp examples\hello.mkod
build\bin\markk.exe fmt examples\hello.mkod
build\bin\markk.exe fmt --check examples\hello.mkod
build\bin\markk.exe new demo
build\bin\markk.exe test examples --suite all
build\bin\markk.exe clean
```

`--backend=auto` (default) uses the native x64 backend, which now supports the
full language (arrays, structs/classes, enums, `match`, function values,
pointers/`new`/`delete`, floats, interpolation, globals) and all 44
standard-library modules. It falls back to MSVC only for constructs that need a
C/C++ header and library (the legacy `extern "C": include ... link ...` form).
`--link=static` (default) links `mkod_rtlib.lib` statically (/MT, no VC++
runtime); `--link=dll` links `mkod_rt.lib` and copies `mkod_rt.dll` next to the
produced executable. Native executables always import the shipped
`mkod_rt.dll` and system DLLs only.

`examples/` holds thirty-six complete programs — console, files, graphics,
browser, database, compression, media, HTTP/JSON, a system report, the
standard-library demos, the P2 text/tools demos and more — and
[`examples/build_all.ps1`](examples/build_all.ps1) builds them all into a
clean `dist\examples\` folder (`-Run` also executes every one and checks its exit
code; the script runs `scripts\check_repo_layout.ps1` first and fails when the
source tree is not clean):

```bat
powershell -File examples\build_all.ps1 -Clean -Run
```

`markk build` keeps its intermediates in `.mkod-cache\` (the generated
`<name>.gen.cpp`, the object file and a content hash). When neither the program
nor the flags changed, the next build reports `<name>.exe up to date` instead of
re-running MSVC.

The backend locates `VsDevCmd.bat` automatically; set `MKOD_VSDEVCMD` to point at
a different installation. `MKOD_STD` and `MKOD_RUNTIME_INCLUDE` override the
standard library and runtime header locations. `MKOD_RUNTIME_LIB`,
`MKOD_RUNTIME_DLL` and `MKOD_RUNTIME_IMPORT_LIB` override the static library,
runtime DLL and import library paths.


## Language tour

```mkod
import std.io                      // dotted module path, optional 'as' alias

const VERSION: i32 = 1             // constants must be initialised
var counter = 0                    // mutable global

struct Point:                      // value type
    x: i32
    y: i32

    pub fn length_sq(self) -> i32:
        return self.x * self.x + self.y * self.y

class Counter:                     // value type in 1.0.x (same as struct)
    value: i32

    fn bump(self):
        self.value += 1

enum Color:
    Red
    Green = 5

extern "C":                        // direct C interoperability (MSVC backend)
    include "stdio.h"
    link "user32"
    fn puts(text: ptr u8) -> i32

extern "kernel32.dll":             // DLL import form, no C headers (both backends)
    fn GetTickCount() -> u32

fn add(a: i32, b: i32) -> i32:
    return a + b

fn main() -> i32:
    let origin = Point{x = 0, y = 0}
    let message = "point = ({origin.x}, {origin.y})"
    var total = 0
    for i in 1..10:                // inclusive range: 1 through 10
        total += i
    while total > 100:
        total -= 1
    match total:
        case 0:
            return 0
        case 1..10:
            return add(total, VERSION)
        default:
            total = 0
    return total
```

Syntax essentials:

* Blocks are indentation based; four spaces per level, tabs are expanded and
  reported as a warning (MK1006).
* `let` is immutable, `var` is mutable, `const` requires an initialiser.
* In 1.0.x field/element assignment through a `let` aggregate is accepted by the
  checker (a known quirk); prefer `var` for values that change. Assigning the
  name itself or mutating an array on a `let` still reports MK3005.
* Ranges are inclusive: `1..10` covers 1 through 10. Exclusive ranges (`..=`)
  are rejected with MK2037.
* Expressions support `and`, `or`, `not`, `is`, arithmetic and bitwise
  operators, postfix chains (`a.b(1)[2]`), casts (`x as i32`), object creation
  (`new Point{x = 1, y = 2}`) and struct initialisers (`Point{x = 1, y = 2}`).
  MKOD 1.0.x types have no constructors: every field of a struct must be given.
* String interpolation uses braces: `"total = {total}"`. Only numbers, booleans,
  characters and `str` values can be interpolated (MK3024 otherwise) - a
  `struct`/`class` value cannot be interpolated directly; interpolate its fields
  instead, as in `"point = ({origin.x}, {origin.y})"` above.
* Build large strings with `std.sb` (`StringBuilder.append`) instead of repeated
  `text = text + ...`; `append` is amortised O(1).

## Types

| MKOD | C++ | Notes |
| --- | --- | --- |
| `i8` `i16` `i32` `i64` (`isize`) | `std::int*_t` | signed integers |
| `u8` `u16` `u32` `u64` (`usize`, `byte`) | `std::uint*_t` | unsigned integers |
| `f32` `f64` | `float` / `double` | floating point |
| `bool`, `char` | `bool`, `char` | |
| `str` | `mkod::str` (`std::string`) | UTF-8 byte string |
| `ptr T`, `ref T` | `T*`, `T&` | `ptr u8` / `ptr char` become `const char*` |
| `[T]` | `mkod::Array<T>` (`std::vector<T>`) | dynamic array |
| `[T; N]` | `std::array<T, N>` | fixed-size array |
| `struct` / `class` | `struct` | value type, methods are member functions |
| `enum: i32` | `enum class ... : std::int32_t` | scoped enumerators |

Numeric conversions are implicit. Assigning a `str` to a `ptr u8` parameter is
allowed and inserts `.c_str()`, which is how MKOD talks to C.

## Generated C++

`markk emit-cpp examples\hello.mkod` writes the translation unit that the backend
hands to MSVC. Every declaration is mangled with its module (`mkod_hello_main`),
so two modules may declare the same name. A short example:

```cpp
#include <mkod/runtime.hpp>
#include <stdio.h>

extern "C" mkod::i32 puts(const char* text);

void mkod_std_io_print_line(const char* text) { puts(text); }

mkod::i32 mkod_hello_main() {
    const mkod::str message = mkod::str("Hello, MKOD!");
    mkod_std_io_print_line((message).c_str());
    return 0;
}

int main() { return static_cast<int>(mkod_hello_main()); }
```

Integer `/` and `%` are routed through `mkod::checkedDiv` / `mkod::checkedMod`
(division by zero panics), and every `a[i]` is bounds checked through
`mkod::checkIndex`.

## Diagnostics

Every diagnostic carries a stable code so tooling can key off it:

| Range | Area |
| --- | --- |
| MK1001-MK1099 | Lexer (characters, literals, indentation) |
| MK2001-MK2099 | Parser (syntax) |
| MK3001-MK3099 | Semantics and type checking |
| MK4001-MK4099 | Modules, imports and the entry point |
| MK5001-MK5099 | Code generation (reserved) |
| MK6001-MK6099 | Driver, toolchain and packaging |
| MK7001-MK7099 | Warnings |

Frequently seen codes:

| Code | Meaning |
| --- | --- |
| MK3003 | unknown identifier |
| MK3004 | unknown type |
| MK3005 | assignment to an immutable binding or a `const` |
| MK3006 | type mismatch (expected / found) |
| MK3007 | condition is not `bool` |
| MK3008 / MK3009 | unknown / missing struct field |
| MK3010 | value cannot be indexed |
| MK3011 / MK3012 | wrong argument count / argument type |
| MK3013 | invalid `return` |
| MK3014 | duplicate declaration |
| MK3016 | invalid `case` pattern |
| MK3017 | operator not defined for the operand types |
| MK3022 | invalid cast |
| MK3024 | value cannot be interpolated into a string |
| MK3026 | `match` is not exhaustive |
| MK3029 | expected a value (found a function, type or module) |
| MK3032 | type cannot be iterated with `for ... in` |
| MK4002 / MK4003 | module not found / cyclic import |
| MK4005 / MK4008 | missing or invalid `main` |
| MK4006 | declaration is private to its module |
| MK6001 | reserved for commands that are not implemented in a future build |
| MK6002 | bad `new` invocation / invalid command options |
| MK6005 / MK6006 | MSVC toolchain not found / backend failure |
| MK6007 | native backend unsupported construct or no available backend |
| MK6008 | cannot write project/test files, unknown version selection or incomplete installation |
| MK6009 | MKOD runtime library/DLL not found |
| MK7001 | control may reach the end of a non-void function |

Rendering style:

```
tests\integration\bad_syntax.mkod:8:1: error MK2003: Unexpected token 'x' at
  top level; expected a declaration (import, fn, struct, enum, const, var, extern).
```

`markk --diagnostics-format colon` (alias `msvc`) prints one line per diagnostic
instead, for editors and CI:

```
C:\proj\main.mkod:6:23: error MK3006: Type mismatch in answer: expected 'i32', found 'str'.
```

The default `--diagnostics-format text` keeps the multi-line MarkK layout above.

## Project layout

```
CMakeLists.txt          top level build (C++20, MSVC, Ninja)
common/version.hpp      shared semver parsing/scanning/selection helpers
dispatcher/main.cpp     mkod/markk version dispatcher (bin\mkod.exe)
compiler/
  ast/ast.hpp           syntax tree nodes (expressions, statements, decls)
  diagnostics/          diagnostic engine and renderer
  lexer/                token definitions and lexer
  parser/               recursive descent parser producing the AST
  modules/              import resolution and program loading (MK4xxx)
  sema/                 type system, symbol tables, type checking (MK3xxx)
  codegen/              C++20 translation unit emitter (MK5xxx)
  backend/              MSVC / VsDevCmd invocation and native x64 backend (MK6xxx)
  driver/main.cpp       the markk command line driver
runtime/include/mkod/   runtime headers used by generated C++
runtime/src/            runtime library / mkod_rt.dll implementation
runtime/lib/            mkod_rtlib.lib (static) and mkod_rt.lib (DLL import)
std/                    MKOD standard library sources (56 modules)
examples/               example MKOD programs (36)
installer/              console installer sources (MKOD-1.0.7-Setup.exe)
extensions/             editor support: vscode (VS Code family VSIX, mkod.mkod
                        1.0.7), visualstudio (MKOD.VisualStudio sources, VSIX
                        mkod-visualstudio-1.0.7.vsix, project template - no
                        drop-in file) and drop-in `markk lsp` configuration for
                        windsurf, jetbrains, neovim, vim, sublime, notepadpp,
                        kate, zed, helix, emacs
tests/                  unit tests, CLI/e2e/native tests, perf benchmarks, std tests
CHANGELOG.md            release notes (1.0.7)
PROMPT_FOR_AI_MODELS.MD complete AI reference for MKOD 1.0.7
```

## Native backend features (1.0.2)

* **PE resources and metadata** - every native executable gets a
  `VS_VERSIONINFO` resource (ProductName, CompanyName, FileDescription,
  FileVersion, defaults to the MKOD compiler version), a built-in application
  manifest (`asInvoker`, UTF-8 active code page, DPI PerMonitorV2, long paths,
  Windows 10/11 `supportedOS`), and optional `--icon`, `--manifest`,
  `--subsystem console|windows`, `--product-name`, `--company`, `--description`
  and `--file-version`. The PE header carries `DYNAMIC_BASE`, `NX_COMPAT`,
  `HIGH_ENTROPY_VA` and a correct checksum.
* **Reproducible builds** - the PE `TimeDateStamp` is `SOURCE_DATE_EPOCH` or 0,
  so building the same input twice yields bit-identical executables.
* **Panic with source location** - after the unchanged first line
  `MKOD panic: <message>`, both backends print
  `  at <file.mkod>:<line>:<col> in fn <name>` to stderr.
* **Debug map (`-g`)** - a `<name>.mkodmap` file with function boundaries and a
  string table is written next to the executable; with `-g` every function
  pushes/pops a frame and panic output includes a `call stack:` trace.
* **Incremental native cache** - the cache key combines the compiler version,
  build options, PE options, source hashes and the `mkod_rt.dll` hash; unchanged
  input reports `<name>.exe up to date`, `--force` rebuilds.

## Repository layout check and release scripts

`scripts/check_repo_layout.ps1` validates the source tree (`-Root`), the
installer payload (`-Payload`) and a release archive (`-Zip`, inspected without
extracting) for forbidden work files (`MKOD_TEST_REPORT.md`, `PATCH_NOTES.md`,
`PROGRESS.md`, `VERIFY.md`), unexpected root entries and build artifacts; it is
wired into CTest as `repo_layout`, into `examples/build_all.ps1` and into the
installer/archive builds. Other scripts: `scripts/parity.ps1` (native vs MSVC
output parity for every test program), `scripts/check_dependencies.ps1` (rejects
`vcruntime`/`msvcp` imports), `scripts/perf.ps1` (benchmarks), `scripts/sign.ps1`
(optional Authenticode signing when `MKOD_SIGN_CERT` is set) and
`scripts/verify_clean_machine.ps1` (Windows Sandbox verification).

## Language limitations (MKOD 1.0.5)

What 1.0.5 adds on top of the 1.0.x language: generic functions, interfaces with
`impl` blocks and dynamic dispatch, `match` as an expression, enums with payloads
and payload patterns, `defer`, `Option<T>` / `Result<T, E>` with `?`, lambdas and
capturing closures, the opt-in `--strict` ownership checks (MK3060-MK3065, also
`"strict": true` in `mkod.json` and the `mkod.strict` editor setting), separate
compilation with a per-module object cache on the MSVC backend, and
`async fn` / `await` with *eager* tasks.

Still not supported:

* inheritance and subtyping - compose structs, or use an `interface` + `impl` block
  for dynamic dispatch;
* generic structs and enums (`struct Pair<T>`, `enum Tree<T>`) - generic
  *functions* (`fn max_of<T>(a: T, b: T) -> T`) exist;
* interface bounds (`<T: Shape>`) and interfaces implemented by enums;
* empty array literals: declare `var xs: [T]` instead of `var xs = []`;
* exclusive ranges: `0..3` is 0, 1, 2, 3 (`..=` is MK2037);
* pattern matching on `Option` / `Result` (`case Some(x):`) - use `is_some()`,
  `is_none()`, `unwrap()`, `unwrap_or()` and `?`;
* payload *value* patterns (`case Circle(2.0):`) - bind the value and compare it in
  the arm (MK2041);
* constructors and destructors - use `new T{...}` and `delete`;
* shadowing inside the same block (MK3014);
* `str` parameters in `extern "C"` blocks: declare `ptr u8` in the extern block;
* suspension points and an event loop for `async` / `await`: tasks are eager, so
  `await f(x)` is simply the value of `f(x)`; use `std.thread` for real
  concurrency;
* the native backend leaks a string temporary that is never bound to a local
  (`("a" + "b").len()`); bound locals are released, and `Option` / `Result` /
  payload-enum blocks are not freed.

Native backend: the default `--backend=auto` compiles the complete MKOD language
directly to x64 machine code and PE32+ — scalar and floating-point arithmetic,
strings, arrays, `[T; N]`, structs/classes with methods, enums, `match`,
function values/callbacks (Windows x64 ABI), pointers/`new`/`delete`, `for-in`
over ranges/arrays/strings and all 44 standard-library modules. The generated
executable imports its runtime helpers from the shipped `mkod_rt.dll` and
system DLLs only. `extern "<dll>":` imports work in both backends; the legacy
`extern "C": include ... link ...` form (C headers and arbitrary import
libraries) remains MSVC-only, in which case `--backend=msvc` is used.

Formatter and language server: `markk fmt <file>` normalises line endings,
indentation (4 spaces), trailing whitespace and the final newline;
`--check` reports whether a file is already formatted. `markk lsp` speaks
JSON-RPC LSP over stdin/stdout with diagnostics (`publishDiagnostics`),
completion, hover, document symbols, document formatting
(`textDocument/formatting`), go-to-definition, find-references, rename with
`textDocument/prepareRename`, `textDocument/signatureHelp` and
`workspace/symbol`. Diagnostics for an unsaved buffer run the full semantic
check too: the buffer text is parsed in memory and its imports are loaded from
disk, so type errors and missing modules are reported before saving (only
diagnostics that belong to the buffer's own path are published).

## License

MIT - see `LICENSE`.
