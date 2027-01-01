# MKOD 1.0.7 - Complete Reference for AI Models

This document is the authoritative, self-contained description of **MKOD 1.0.7**
(the Mark Kod programming language) and the **MarkK 1.0.7** compiler. It is
written for AI models that must read, write, review, explain or port MKOD code
without access to the compiler source. Everything below was verified against the
MarkK 1.0.7 sources, the MKOD runtime headers and the 56 modules of the shipped
standard library.

Read this file completely before generating MKOD code. Do not invent syntax,
functions, modules, methods or flags: only the surface described here exists.
When something is not listed, it is not available in MKOD 1.0.7.

> **New in 1.0.7:** **`std.gfx3d`** - one 3D API with four backends (Direct3D 11,
> Direct3D 12, Vulkan, OpenGL 3.3, the last two loaded at run time, §14.x), with
> the **graphics stage**: shadow map, cubemap skybox, GPU skinning and the HDR
> post chain - bloom, ACES tonemap, FXAA (§14.ai) - plus physically based
> lighting, culling, batching and particles (§14.ab); **`std.imgui`** - Dear ImGui
> (the original C++ library, vendored and linked into the runtime) drawing through
> the same device, on all four backends and on top of the post chain (§14.47);
> **`std.app`** - a desktop-app framework on WebView2 (§14.y); **`std.tray`** -
> tray icon, autostart and single instance (§14.z); **`std.assets`** - glTF
> 2.0/GLB models, images and the animation `Player` (§14.aa); **`std.audio`** -
> WAV/FLAC/MP3/OGG mixing and 3D sound on miniaudio (§14.ac);
> **`std.physics`** - rigid bodies on Jolt (§14.ad); **`std.engine`** - the game
> layer: `Transform`, `Scene`, `Camera`, `InputMap`, `FixedStep` (§14.ae);
> **`std.multiplayer`** - ENet hosts, replication, prediction, RPCs, LAN lobby
> (§14.af); **`std.editor`** and the MKOD editor (§14.ag); the
> two-player 3D game (§14.ah);
> `device.read_pixel` for pixel-exact tests of the four backends;
> `tools\shader` with the HLSL translators and the default shader; a swap-chain
> window on Direct3D 11, Direct3D 12 and Vulkan, and the **discrete GPU** of a
> two-GPU laptop picked automatically (`g3d.gpu_count`/`gpu_name`/`use_gpu`,
> `MKOD_GPU`). Every
> 1.0-1.0.6 program stays source compatible.

> **New in 1.0.6:** automatic release of the heap objects the native backend
> creates (temporaries, bindings, struct fields, array elements, closure
> environments; `new` objects release their fields with `delete`) and
> `markk run --memory-report`; the leak diagnostics of `markk --strict`
> (MK3063-MK3065); the owning pointer types **`Box<T>`**, **`Rc<T>`** and
> **`Weak<T>`** (§11.5); **`ref T` parameters** - a mutable alias of the
> caller's binding (§5.3); **`move(x)`** and **`include_text("path")`** (§11.4);
> **left-to-right evaluation** of interpolation parts, operator operands and
> call arguments on both backends (§12); the new module **`std.webview`** - a
> real WebView2 window (46th module, §14); and `markk editors
> list|install|remove` plus the installer's `--components` / `--editors`
> selection - the VS Code family (Visual Studio Code, Insiders, Cursor,
> VSCodium, Windsurf) gets the VSIX package, JetBrains IDEs, Visual Studio,
> Neovim, Vim, Sublime Text, Notepad++, Kate, Zed, Helix and Emacs get drop-in
> files that start `markk lsp` (§3.2). Every 1.0-1.0.5 program stays source
> compatible.
>
> **New in 1.0.5:** `{{` and `}}` in a string literal always produce literal
> braces (`"a{{3}}"` is the regex `a{3}`, `"{x} {{y}}"` interpolates only `x`);
> a newline right after a binary operator, `=`, `,`, `->` or `.` continues
> the expression on the next line (the continuation line's indentation is
> ignored); **function overloads** (one name, several parameter lists, the best
> match by argument type wins; unmatched/ambiguous = MK3012, identical
> signatures = MK3014, an overloaded name is not a function value);
> `std.io.print_line` also takes `i32`, `i64`, `f32`, `f64`, `bool`, `char` and
> no argument; `std.math` is complete (`sin cos tan asin acos atan atan2 sinh
> cosh tanh deg2rad rad2deg sqrt cbrt pow exp log log2 log10 hypot floor ceil
> round trunc fmod is_nan is_inf`, `abs`/`min`/`max` for i32/i64/f64, `TAU`);
> checked `enum <-> number` casts (`e as i32` gives the variant value, `n as
> Color` panics on a number that is not a variant value); the new module
> **`std.file`** reads and writes a file in parts (`File`, `open`, `open_read`,
> `open_write`, `open_append`, `copy_parts`). No new keywords; every MKOD
> 1.0-1.0.4 program compiles to the same output. Language work shipped in
> 1.0.5: generic functions (§5.3.1), interfaces with `impl` blocks and dynamic
> dispatch (§8.7), `match` as an expression (§8.4.1), `defer` (§9.6.1),
> `Option<T>` / `Result<T, E>` with `?` (§9.6.2), enums with payloads plus
> payload patterns (§8.4.2), lambdas and capturing closures
> (`fn(a: i32) -> i32: a * 2`, §7.5.1) and the opt-in ownership checks of
> `markk --strict` (MK3060-MK3066, §12.1), separate compilation with a per-module
> object cache (§3) and `async fn` / `await` (§7.5.2, eager tasks). Generic
> structs/enums do **not** exist in 1.0.5.
>

> **New in 1.0.4:** console, keyboard and mouse input — `std.io.read_line`,
> `input(prompt)`, `input_closed`, `try_read_i32`/`try_read_i64`/`try_read_f64`,
> `read_password`, `ask_yes_no`, `flush`; `std.term.read_key`, `key_pressed`,
> `is_key_down`, `mouse_x`, `mouse_y`, `mouse_button_down` with the `KEY_*` and
> `MOUSE_*` constants; the new module **`std.devices`** (XInput gamepads:
> `gamepad_state`, `gamepad_vibrate`, `gamepad_count`, ...); desktop extras
> `std.term.set_window_title`/`window_title`/`progress_bar`/`progress`,
> `std.browser.open_url`/`is_web_url`, `std.system.notify`,
> `std.zip.zip_folder`/`zip_folder_ex`, `std.graphics.capture_screen`/
> `screenshot`, `std.websocket.connect_ex(url, headers)`. No new syntax; all
> MKOD 1.0.3 code stays source compatible.

> **New in 1.0.3:** `std.compress` now has own DEFLATE/zlib/gzip with levels 0-9
> (`deflate_level`, `zlib_compress_level`, `gzip_compress_ex`, `*_limited`,
> `set_max_ratio`, `compress_file`/`decompress_file`); `std.zip` reads and writes
> Zip64 archives, comments and per-entry levels; `std.websocket` gained the
> **server** (`WebSocketServer`, `upgrade_request`, `upgrade_stream`),
> `connect_ex`, `ping_wait`, `send_fragment`; `std.regex` has a new own engine
> with lookahead/lookbehind, flags `(?imsxu)`, `\uHHHH`, `\Q...\E`, POSIX
> classes, named groups and `\p{...}` (`Regex.create_ex`, `find_all`, `split`,
> `replace`, `group_by_name`, ...); `std.fs` (`copy_tree`, `temp_file`,
> `walk`), `std.json` (`to_pretty_width`, `keys`, `set_str_at`, `remove`),
> `std.http` (`headers_text`, `request_ex`, `request_full`, `download`) and
> `std.strings`/`std.collections` grew; compiler warnings **MK7001-MK7004**
> (unused local/import, unreachable code; `_` prefix silences, and
> `--warnings-as-errors` turns them into errors); "Did you mean ...?" hints for
> MK3003/MK3004/MK3008/MK3018; the **`mkod.json`** project file (entry, output,
> include, backend, link, subsystem, icon) drives `markk build` / `markk run`
> without arguments (CLI options win, a bad file is MK6009); `markk new <name>
> --template console|gui|http|lib`; `markk fmt <dir>` with `--check` over a
> folder. All MKOD 1.0 / 1.0.1 / 1.0.2 code remains source compatible.
>
> **New in 1.0.2:** the language server gained `textDocument/definition`,
> `textDocument/references`, `textDocument/rename` with `prepareRename`,
> `textDocument/signatureHelp` and `workspace/symbol`; unsaved editor buffers now
> get full semantic diagnostics (types + imports from disk);
> `--diagnostics-format colon` prints `file:line:col: error MK####: message`
> lines; the native backend writes PE version/manifest/icon resources, is
> reproducible (`SOURCE_DATE_EPOCH`), prints a panic source location
> (`  at file:line:col in fn name`), writes `<name>.mkodmap` with `-g` and keeps
> an incremental cache; `std.compress` has own DEFLATE/zlib/gzip and `std.zip`
> reads and writes deflated entries.
>
> **New in 1.0.1:** the native x64 backend for the complete language
> (`--backend=auto|native|msvc`), own `mkod_rt.dll` and `--link=static|dll`,
> `markk doctor`, the `extern "<dll>":` import form, `std.sb` and the new
> `std.strings`, `std.collections`, `std.random`, `std.datetime`, `std.test` and
> `std.process` modules.

## 0. Ten rules that prevent most mistakes

1. Blocks are **indentation based**. Use four spaces per level, never tabs
   (tabs are expanded to four spaces and produce warning MK1006).
2. A block starts with `:` at the end of the header line:
   `fn main() -> i32:` / `if ready:` / `struct Point:`.
3. `let` binds a name that cannot be reassigned, `var` is mutable, `const`
   requires an initialiser. Mutating **array methods** require a `var` binding.
4. Integers are not booleans. Conditions and operands of `and`/`or`/`not` must
   be `bool` (MK3007).
5. Statements end at the newline. Do not write semicolons except inside a
   C-style `for` header (and optionally after `return`).
6. Ranges are **inclusive**: `0..3` is 0, 1, 2, 3. Exclusive `..=` is rejected
   with MK2037.
7. String interpolation uses braces: `"x = {x}"`. Only numbers, `bool`, `char`
   and `str` can be interpolated (MK3024 otherwise). Literal braces are doubled:
   `"a{{3}}"` is `a{3}` and `"{x} {{y}}"` interpolates only `x` (see 7.6).
8. Empty array literals have no inferable element type: declare
   `var xs: [i32]` instead of `var xs = []` (MK3030).
9. No shadowing in the same block (MK3014), no operator overloading, no generic
   structs/enums and no inheritance. Overloaded functions, generic functions,
   interfaces with `impl`, lambdas/closures, `defer`, `match` expressions and
   `Option`/`Result` do exist (1.0.5); constructors are static factories and heap
   values use `new T{field = value}` / `delete p`.
10. A whole MKOD program is one translation unit; the MSVC backend caches one
    object per module (§3). Every `import` is resolved at compile time from
    `std/`, `-I` directories or the importing file's folder.

## 1. What MKOD is

MKOD is a statically typed, indentation-based systems language for Windows x64.
The compiler, **MarkK**, is written in C++20. A program is lowered through this
pipeline:

```
source.mkod -> lexer -> parser -> AST -> semantic analysis
            -> native x64 backend: AST -> IR -> x64 machine code -> PE32+ (.exe)
            -> C++20 (msvc backend) -> cl.exe via VsDevCmd.bat -> native .exe
```

There is no virtual machine and no interpreter. `--backend=auto` (default) tries
the native x64 backend first; C++ and Visual Studio are only needed for the
optional MSVC backend (`--backend=msvc`) and for legacy `extern "C": include ...
link ...` declarations. The generated C++ is a single translation unit that
force-includes `runtime/include/mkod/runtime.hpp` and
`runtime/include/mkod/rt_platform.hpp`. Both backends call the same runtime
library (`runtime/lib/mkod_rtlib.lib` statically or `mkod_rt.dll`), which
provides files, sockets, GUI, graphics, threads, HTTP, JSON, compression, media
and other Windows integration.

Key properties:

* Value semantics for primitives, `str`, arrays and structs; explicit pointers
  (`ptr T`, bare `ptr`) and references (`ref T`) when indirection is needed.
* Bounds-checked indexing, checked integer division and modulo, deterministic
  panics instead of undefined behaviour.
* UTF-8 source files (UTF-8 with/without BOM, UTF-16 LE/BE and ANSI are
  accepted) and UTF-8 console output through the Windows console API.
* The standard library is written in MKOD itself (`std/*.mkod`) on top of a
  C ABI runtime; the language-level container and string methods are built in.

## 2. Installation and directory layout

The release ships `MKOD-1.0.7-Setup.exe`, a console installer. Default install
root: `%LOCALAPPDATA%\mkod` (override with `MKOD_HOME`). Versions live side by
side and a small dispatcher selects one:

```
%LOCALAPPDATA%\mkod\
    bin\mkod.exe, bin\markk.exe   version dispatcher (the only PATH entry)
    1.0\                          older release (found automatically)
    1.0.7\                        this release
    config.json                   global default version
```

`MKOD-1.0.7-Setup.exe` installs into `<root>\1.0.7`, copies the dispatcher to
`<root>\bin` and adds only `<root>\bin` to the per-user `PATH`; a direct version
folder left on `PATH` by an older setup is replaced. The installer embeds the
whole payload as a stored ZIP and does not need a decompressor.

```bat
MKOD-1.0.7-Setup.exe                          :: interactive
MKOD-1.0.7-Setup.exe --yes                    :: unattended, add <root>\bin to PATH
MKOD-1.0.7-Setup.exe --yes --no-path
MKOD-1.0.7-Setup.exe --yes --no-extensions    :: skip the VS Code extension
MKOD-1.0.7-Setup.exe --extensions             :: install VS Code extension silently
MKOD-1.0.7-Setup.exe --dir D:\tools\mkod\1.0.7 --yes
MKOD-1.0.7-Setup.exe --root D:\tools\mkod --yes
MKOD-1.0.7-Setup.exe --set-default
MKOD-1.0.7-Setup.exe --list
MKOD-1.0.7-Setup.exe --uninstall 1.0 --yes --no-extensions
MKOD-1.0.7-Setup.exe --uninstall-all --yes --no-extensions
```

Installer options: `--dir <path>` (version folder), `--root <path>`,
`--yes` / `-y`, `--path`, `--no-path`, `--set-default`, `--list`,
`--uninstall [version]`, `--uninstall-all`, `--extensions`,
`--no-extensions` / `--no-editors`, `--components <list>` (`examples`, `docs`,
`editors`, `all`, `none`; the compiler, `std` and the runtime are always
installed), `--editors <list>` (`vscode`, `insiders`, `cursor`, `codium`,
`windsurf`, `jetbrains`, `visualstudio`, `neovim`, `vim`, `sublime`,
`notepadpp`, `kate`, `zed`, `helix`, `emacs`, `all`, `none`; default: every
editor that is found), `--version`,
`--help` / `-h`.
`--yes` implies adding `<root>\bin` to the per-user `PATH`
(`HKCU\Environment`). Open a new terminal afterwards.

Installed version folder:

```
markk.exe                     the compiler / driver
mkod.cmd, markk.cmd           launchers that set MKOD_STD,
                              MKOD_RUNTIME_INCLUDE and MKOD_RUNTIME_LIB
                              relative to their own location
mkod_rt.dll                   own MKOD runtime DLL (static CRT, no VC runtime)
std\                          50 standard-library modules (*.mkod)
runtime\include\mkod\*.hpp    runtime headers used by generated C++
runtime\lib\mkod_rtlib.lib    runtime static library (--link=static)
runtime\lib\mkod_rt.lib       runtime DLL import library (--link=dll)
examples\                     complete example programs
extensions\vscode\*.vsix      MKOD language extension for Visual Studio Code
README.md, LICENSE, VERSION.txt, CHANGELOG.md, PROMPT_FOR_AI_MODELS.MD
```

Environment variables understood by the toolchain:

| Variable | Meaning |
| --- | --- |
| `MKOD_HOME` | Installation root with versions, `bin\` and `config.json`. |
| `MKOD_VERSION` | Version request for the dispatcher (same as `--use`). |
| `MKOD_STD` | Folder that contains `std\*.mkod` (overrides the bundled `std`). |
| `MKOD_RUNTIME_INCLUDE` | Folder that contains `mkod\runtime.hpp` (the `include` root). |
| `MKOD_RUNTIME_LIB` | Path of `mkod_rtlib.lib` (or the folder that contains it). |
| `MKOD_RUNTIME_DLL` | Path of `mkod_rt.dll` (used by `--link=dll` and native). |
| `MKOD_RUNTIME_IMPORT_LIB` | Path of `mkod_rt.lib` (used by `--link=dll`). |
| `MKOD_VSDEVCMD` | Full path of `VsDevCmd.bat` when MSVC is in a non-standard place. |

Requirements: Windows 10/11 x64. **No Visual Studio and no Visual C++
Redistributable are required** to run the compiler or to compile/run programs:
the native x64 backend supports the complete language and all 42
standard-library modules. Visual Studio 2022 (or newer) with the **Desktop
development with C++** workload is needed only to build the compiler from
source and for the optional MSVC backend (`--backend=msvc`, e.g. for legacy
`extern "C": include ... link ...` C headers). CMake >= 3.20 and Ninja are only
needed to build the compiler itself.

## 3. Command line

Both `mkod` and `markk` are dispatcher shims (`<root>\bin\mkod.exe`,
`<root>\bin\markk.exe`). They select an installed compiler version and run that
version's `markk.exe`, which understands the commands below. Usage:

```
mkod [--use <version>] <command> [options] <file.mkod>
```

Commands:

| Command | Effect |
| --- | --- |
| `check <file>` | Lex, parse, import and type-check only. No MSVC, no output file. |
| `tokens <file>` | Print the token stream produced by the lexer. |
| `ast <file>` | Parse and print a summary of the syntax tree. |
| `build <file>` | Compile to a native executable (`.mkod-cache` by default). |
| `run <file> [args...]` | Build, then run the executable with the terminal attached; extra arguments (including flags after `--`) are forwarded to the program and visible through `std.args`. |
| `emit-cpp <file>` | Write the generated C++ and stop. `cgen` is an alias. |
| `fmt <file>` | Format a source file in place (LF, 4-space indentation levels, no trailing whitespace, final newline). `format` is an alias. |
| `lsp` | Run the MKOD language server (JSON-RPC over stdin/stdout: diagnostics, completion, hover, document symbols, formatting, definition, references, rename). |
| `new <name>` | Create `name\src\main.mkod`, `name\README.md`, `name\.gitignore` and `name\.mkod-version` (the project's version pin). |
| `test [dir]` | Build and run every `.mkod` file under `dir` (default `tests`). |
| `clean` | Remove the build cache (`--cache-dir`, default `.mkod-cache`). |
| `doctor` | Print available backends, VsDevCmd, std/runtime paths, the active version and readiness. |
| `editors <action>` | Install, remove or list the MKOD extension for the VS Code family editors: `list` (default), `install`, `remove` (§3.2). |
| `versions [--json]` | Dispatcher: list installed versions, the current one marked `*`; `--json` also reports the selection source. |
| `use <version> [--local]` | Dispatcher: set the global default in `config.json`, or write `.mkod-version` in the current folder with `--local`. |
| `which [--json]` | Dispatcher: print the selected version's `markk.exe`. |
| `uninstall-version <version> [--yes]` | Dispatcher: delete one installed version folder. |

Options:

| Option | Effect |
| --- | --- |
| `--use <version>` | Dispatcher: run this call with the requested version. `--mkod-version`, `-U` and `--use=<value>` are accepted too. |
| `-o, --output <exe>` | Output executable for `build` / `run`. |
| `--cache-dir <dir>` | Build cache directory (default `.mkod-cache`). |
| `--std <dir>` | Location of the MKOD standard library. |
| `-I, --lib <dir>` | Additional module search directory (repeatable). |
| `--backend <mode>` | `auto` (default), `native` or `msvc`. |
| `--strict` | Enable the ownership / borrowing checks MK3060-MK3066 (§12.1). Off by default; the flag also exists in `mkod.json` as `"strict": true` (1.0.5). |
| `--link <mode>` | MSVC runtime linking: `static` (default) or `dll`. |
| `--emit-cpp` | Keep the generated C++ next to the cache (`<name>.gen.cpp`). |
| `--check` | With `fmt`: report whether the file is already formatted (exit 1 if not). |
| `-f, --force` | Rebuild even when nothing changed. |
| `-g, --debug` | Build with debug information (native: `.mkodmap` + panic call stack). |
| `--memory-report` | `run`: print the native runtime's allocation counters (objects allocated / released / live / peak, peak working set) at program exit (MKOD 1.0.6, §5.6). The MSVC backend uses C++ value types and prints a note instead. |
| `--diagnostics-format <text\|colon>` | `text` (default) prints the multi-line MarkK layout; `colon` prints one `file:line:col: error MK####: message` line per diagnostic (used by the VS Code problem matcher). `msvc` is accepted as an alias of `colon`. |
| `--editors <list>` | `editors`: the editors to work on - `vscode`, `insiders`, `cursor`, `codium`, `all` (default: every editor that is installed) or `none`. |
| `--vsix <file>` | `editors install`: the extension package to install (default: `mkod-<version>.vsix` next to `markk.exe`). |
| `-v, --verbose` | Print the backend command lines. |
| `--dump-tokens`, `--dump-ast` | Debug dumps. |
| `-q, --quiet` | Suppress the success message. |
| `-V, --version` | The selected compiler's version (`MarkK 1.0.7 (MKOD)`) + target line; the dispatcher prints its own and the selected version. |
| `-h, --help` | Usage text. |

`--backend=auto` tries the full native x64 backend first and falls back to MSVC
only for constructs that need a C/C++ header and import library (legacy
`extern "C": include ... link ...`); if neither can build the program the
driver reports MK6007 with the exact reason. `--link=static` links
`mkod_rtlib.lib` statically (/MT, no vcredist), `--link=dll` links against
`mkod_rt.lib` and copies `mkod_rt.dll` next to the executable. Native programs
always use `mkod_rt.dll` (no VC++ runtime).

`test` additionally accepts `--suite <name>` (`applications`, `web`, `system`,
`graphics`, `browser`, `all`, or any directory segment such as `gui`),
`--report <file>` (Markdown report) and `--timeout <ms>` (per-test run timeout,
default 120000). Test exit codes: `0` = PASS, `77` = SKIP, `124` = timeout.

Driver exit codes: `0` success; non-zero on diagnostics; `2` for usage and
driver errors (MK6xxx). `fn main() -> i32` returns the process exit code.

Examples:

```bat
mkod check examples\hello.mkod
mkod build examples\hello.mkod -o hello.exe
mkod run examples\fibonacci.mkod
mkod emit-cpp examples\hello.mkod
mkod new demo
mkod test tests --suite all --report MKOD_TEST_REPORT.md
mkod clean
mkod versions
mkod --use 1.0 run examples\hello.mkod
```

`markk build` caches everything it produces in `.mkod-cache\`: an unchanged
build reports `<name>.exe up to date` instead of re-running the backend, and
`--force` rebuilds from scratch.

**Incremental module compilation (MKOD 1.0.5, stage 7).** Every module of the
program gets a *fingerprint*: a hash of its own source plus the fingerprints of
the modules it imports (mixed with the compiler version, the backend and the
debug/release mode). With `--backend msvc` each module is compiled as its own
translation unit into `.mkod-cache\mods\<module>@<fingerprint>.obj` and the
objects are linked; the cached object of a module whose fingerprint did not
change is reused, so editing one module recompiles only that module (and the
modules that import it). The native backend compiles the program in one pass and
keys its whole-program cache on the same graph. `markk build -v` prints the
module fingerprints and
`incremental: compiled N of M module unit(s), reused K cached object(s)`; there
is nothing to configure, and a `.mkod-cache` directory is safe to delete at any
time (`markk clean`).

`markk new demo` produces a project that already builds:

```
demo\src\main.mkod      import std.io / fn main() -> i32: print_line("Hello from demo!") / return 0
demo\README.md          build and run instructions
demo\.gitignore         .mkod-cache/, *.exe, *.obj
demo\.mkod-version      the MKOD version the project was created with
```

## 3.1 Multiple versions and version selection

Several compiler versions can be installed side by side under the installation
root (`%LOCALAPPDATA%\mkod` or `MKOD_HOME`). `bin\mkod.exe` and `bin\markk.exe`
are the same dispatcher; version folders (`1.0`, `1.0.2`, `1.1.0-beta`, ...) are
found by scanning the root, and `config.json` stores the global default
(`{"default":"1.0.7"}`).

Selection priority, highest first:

1. `--use <version>` on the command line (also `--use=<value>`, `--mkod-version`,
   `-U`); the flag is consumed by the dispatcher and not passed to the compiler.
2. `MKOD_VERSION` environment variable.
3. `.mkod-version` in the current folder or the nearest parent folder (plain
   text, one version per line, `#` comments allowed).
4. The global default in `config.json`.
5. The newest installed version by semantic version (stable releases preferred
   over pre-releases when both match).

Version requests: exact version (`1.0.7`), prefix (`1.0` selects the exact `1.0`
folder when it exists, otherwise the newest `1.0.x`), `latest` and `stable`
(newest release without `-beta`/`-rc` suffix). An unknown or unavailable request
reports **MK6008**, lists the installed versions and exits with code 2.

```bat
mkod versions                 :: installed versions, current marked with *
mkod versions --json          :: {"root":"...","selected":"1.0.7","selectedSource":"default","versions":[...]}
mkod use 1.0.7                :: write the global default to config.json
mkod use 1.0.7 --local        :: write .mkod-version in the current folder
mkod which                    :: full path of the selected markk.exe
mkod --use 1.0 check app.mkod :: one call with version 1.0
mkod uninstall-version 1.0    :: remove a version folder (--yes skips confirmation)
```

The dispatcher sets `MKOD_STD`, `MKOD_RUNTIME_INCLUDE`, `MKOD_RUNTIME_LIB` and
`MKOD_RUNTIME_DLL` for the selected version folder (when they are not already
set) and launches `<root>\<version>\markk.exe` with the remaining arguments.
`markk new` writes `.mkod-version` with the version that created the project;
commit it so every checkout and the VS Code extension select the same compiler.
The VS Code extension (`mkod.mkod` 1.0.7) reads the same folders and files for
its status bar and **MKOD: Select Version** command.


## 3.2 Editors (MKOD 1.0.6)

Three kinds of editor support are configured by the installer (§2) and by
`markk editors` for a compiler that is already installed:

* the **VS Code family** - Visual Studio Code (`vscode`), Visual Studio Code
  Insiders (`insiders`), Cursor (`cursor`), VSCodium (`codium`) and Windsurf
  (`windsurf`) - installs the VSIX package `mkod.mkod` with
  `--install-extension` and removes it with `--uninstall-extension`;
* the **drop-in editors** - JetBrains IDEs (`jetbrains`), Neovim (`neovim`),
  Vim (`vim`), Sublime Text (`sublime`), Notepad++ (`notepadpp`), Kate
  (`kate`), Zed (`zed`), Helix (`helix`) and Emacs (`emacs`) - receive drop-in
  configuration files from `<payload>\extensions\<editor>\` that start
  `markk lsp` (§3.1 `lsp`);
* **Visual Studio** (`visualstudio`) is **VSIX-only**: its MKOD support is the
  `MKOD.VisualStudio` package
  (`extensions\visualstudio\mkod-visualstudio-<version>.vsix`, installed with
  `VSIXInstaller.exe`), so no configuration file is written for it.
  `markk editors install|remove` and the installer delete the obsolete
  `mkod-lsp.json` descriptor an earlier 1.0.6 build wrote to
  `%APPDATA%\Microsoft\VisualStudio\mkod-lsp\` (a foreign file saved as
  `mkod-lsp.json.mkod-backup` is restored) and point at the package.

```
markk editors list                      # supported editors, where they are, MKOD support present?
markk editors install                   # configure every editor that is installed
markk editors install --editors vscode  # only Visual Studio Code
markk editors install --editors neovim,zed
markk editors install --vsix D:\mkod-1.0.6.vsix
markk editors remove --editors cursor   # remove the MKOD support
```

- **Detection.** Each editor is looked for on its own, so an installed Insiders
  is never mistaken for a stable Visual Studio Code. The VS Code family:
  `%LOCALAPPDATA%\Programs\Microsoft VS Code\bin\code.cmd`,
  `%ProgramFiles%\Microsoft VS Code\bin\code.cmd`, `%ProgramFiles(x86)%\...`;
  for Insiders `...\Microsoft VS Code Insiders\bin\code-insiders.cmd`; for
  Cursor `...\Programs\Cursor\resources\app\bin\cursor.cmd` (also `cursor\...`
  and `%ProgramFiles%\Cursor\...`); for VSCodium `...\Programs\VSCodium\bin\codium.cmd`
  and `%ProgramFiles%\VSCodium\bin\codium.cmd`; for Windsurf
  `...\Programs\Windsurf\bin\windsurf.cmd`, `...\Windsurf\resources\app\bin\windsurf.cmd`
  and `%ProgramFiles%\Windsurf\bin\windsurf.cmd`. A launcher that is not in
  those folders is taken from `PATH` (`code.cmd`, `code-insiders.cmd`,
  `cursor.cmd`, `codium.cmd`, `windsurf.cmd`); its version is read with
  `<launcher> --version`.
  The drop-in editors are detected through their per-user configuration folder
  (or a launcher on `PATH`): JetBrains product folders under
  `%APPDATA%\JetBrains` (`IntelliJIdea2025.1`, `PyCharm2025.1`, ...), Visual
  Studio instance folders under `%APPDATA%\Microsoft\VisualStudio`
  (`17.0_*`, VSIX-only), `%LOCALAPPDATA%\nvim`, `%USERPROFILE%\vimfiles` (or `_vimrc`),
  `%APPDATA%\Sublime Text`, `%APPDATA%\Notepad++`, `%LOCALAPPDATA%\kate`,
  `%APPDATA%\Zed`, `%APPDATA%\helix` and `%APPDATA%\.emacs.d` (or
  `%USERPROFILE%\.emacs.d`). `ProgramFiles` is deliberately not consulted for
  them: it cannot be redirected for a child process.
- **The VSIX package.** `install` uses `--vsix <file>` when given, otherwise
  `mkod-<version>.vsix` next to `markk.exe`:
  `<exeDir>\extensions\vscode\mkod-<version>.vsix` (the installed layout),
  `<exeDir>\..\extensions\vscode\...` or `<exeDir>\mkod-<version>.vsix`, and
  finally any `.vsix` in those two folders. A missing package is MK6010.
- **VS Code family install.** The unpacked `mkod.mkod-*` folders of every
  profile (`%USERPROFILE%\.vscode\extensions`, `-insiders`, `.cursor`,
  `.vscodium`, `.windsurf`, plus `VSCODE_EXTENSIONS`) are removed first, then
  `<launcher> --install-extension <vsix> --force` runs; a launcher exit code
  other than 0 is reported and makes the command exit 1.
- **Drop-in editors.** The files come from `<exeDir>\extensions\<editor>\`
  (the payload ships them next to `markk.exe`):

  | editor | files written (relative to the configuration folder) |
  | --- | --- |
  | `jetbrains` | `<product>\lsp4ij\mkod.json` (`%APPDATA%\JetBrains\<product>`) |
  | `neovim` | `lsp\mkod.lua`, `ftdetect\mkod.lua` (`%LOCALAPPDATA%\nvim`) |
  | `vim` | `plugin\mkod_lsp.vim`, `ftdetect\mkod.vim` (`%USERPROFILE%\vimfiles`) |
  | `sublime` | `Packages\User\mkod.sublime-syntax`, `Packages\User\LSP-mkod.sublime-settings` (`%APPDATA%\Sublime Text`) |
  | `notepadpp` | `userDefineLangs\mkod.xml`, `plugins\Config\mkod-lsp.xml` (`%APPDATA%\Notepad++`) |
  | `kate` | `lspclient\mkod.json`, `syntax\mkod.xml` (`%LOCALAPPDATA%\kate`) |
  | `zed` | `settings.json` (`lsp.mkod` entry, `%APPDATA%\Zed`) |
  | `helix` | `languages.toml` (`>>> MKOD` ... `<<< MKOD` block, `%APPDATA%\helix`) |
  | `emacs` | `mkod-lsp.el`, `init.el` (`>>> MKOD` block, `%APPDATA%\.emacs.d`) |

  Every file is installed in one of three ways: a **copy** (the file belongs to
  MKOD), a **marked block** appended to a shared file, or a **JSON merge** of
  the `lsp.mkod` key into `settings.json`. Before a foreign file is changed it
  is saved as `<file>.mkod-backup` (the first backup is kept across repeated
  installs); `remove` deletes only what MKOD wrote - files it created, the
  marked block, the `lsp.mkod` key - restores a backed-up foreign file and
  removes directories that became empty. Foreign settings in a shared file are
  never touched. A compiler installed without the `extensions\<editor>` files
  reports MK6012 (exit 2). `visualstudio` is not in this table: it is VSIX-only
  (no drop-in file; only a stale `mkod-lsp.json` is deleted).
- **`list`** prints one line per selected editor: id, label, version (VS Code
  family), launcher path or configuration folder, and whether the MKOD support
  is present (`--list-extensions` for the VS Code family, the drop-in files or
  their block / `lsp.mkod` key for the others). Visual Studio prints its
  configuration folder, `MKOD extension (VSIX package, no configuration files)`
  and, when an earlier build left one, `obsolete mkod-lsp.json found`.
- **Selection.** `--editors <list>` takes `vscode`, `insiders`, `cursor`,
  `codium`, `windsurf`, `jetbrains`, `visualstudio`, `neovim`, `vim`,
  `sublime`, `notepadpp`, `kate`, `zed`, `helix`, `emacs`, `all` (default) or
  `none`. Without `--editors` the command works on every editor that is
  installed and prints `no supported editor was found` on a machine without one
  (exit 0); naming an editor that is not installed is MK6011 (exit 1). An
  unknown name is MK6002 and an unknown action MK6004.
- The installer takes the same names: `--editors <list>` and
  `--components editors` (§2). It detects the editors, asks per editor (unless
  `--yes` / `--extensions`), prints the files it wrote and backs up foreign
  settings the same way; `--uninstall` / `--uninstall-all` removes only the
  MKOD support again.


## 4. Source files and lexical rules

### 4.1 Encoding

Sources are read as UTF-8 (a leading BOM is skipped). UTF-16 LE/BE and the
Windows ANSI code page (for example Windows-1251) are also detected and
decoded. String literals are UTF-8 byte strings.

### 4.2 Comments

```mkod
// line comment
/* block comment
   spanning lines */
```

Block comments do not nest. Comments are ignored for indentation purposes.

### 4.3 Identifiers and keywords

Identifiers are `[A-Za-z_][A-Za-z0-9_]*`. The reserved words are:

```
import as from fn let var const struct class enum interface impl extern
return if elif else while for in match case default break continue
true false null and or not is void pub self new delete
```

`interface` and `impl` are implemented since 1.0.5 (see 8.7). `from` is reserved
but has no syntax. `is` is an equality operator (see 7.3). `class` is accepted
but compiles exactly like `struct` (see 8.5). `defer` is contextual (it is only
a keyword at the start of a statement) and `Some` / `None` / `Ok` / `Err` are
ordinary identifiers unless no user symbol of that name is visible (see 9.6).

### 4.4 Numeric literals

* Decimal: `42`, `1_000_000`
* Hexadecimal: `0xFF`, `0x10`
* Binary: `0b1010`
* Octal: `0o755`
* Underscores may separate digits anywhere after the prefix.
* Floats: `3.14`, `1.0e9`, `2E-3`. A number is a float only when it contains
  `.` followed by a digit or an exponent.
* An unsigned suffix is recognised: `10u8`, `200u16`, `4000000000u32`,
  `0u64`. (Other suffixes are ignored by the lexer.)

### 4.5 String and character literals

Strings use double quotes and may not contain a raw newline. Escapes:

| Escape | Meaning |
| --- | --- |
| `\n` `\t` `\r` | newline, tab, carriage return |
| `\\` `\"` `\'` | backslash, double quote, single quote |
| `\0` | NUL byte |
| `\xNN` | one byte from two hex digits (for example `\x41` = `A`) |

`char` literals use single quotes and must contain exactly one character
(`'a'`, `'\n'`, `'\x41'`). MK1004/MK1005 report malformed character literals.

### 4.6 String interpolation

A string that contains `{...}` performs interpolation at run time:

```mkod
let name = "MKOD"
let count = 3
let message = "hello {name}, count = {count}"
print_line(message)
```

Only numeric values (`i8`..`u64`, `f32`, `f64`), `bool`, `char` and `str` are
formattable inside `{...}` (MK3024 otherwise). Booleans render as `true` /
`false`. The expression inside the braces is a full MKOD expression.

> Literal braces: the lexer can collapse `{{` and `}}`, but when the same
> string also contains a real interpolation the parser will re-interpret the
> collapsed brace, so literal braces inside interpolated strings are unsafe in
> 1.0. Build such text with concatenation, or keep braces in a separate plain
> string literal (this is what `examples\web_dashboard.mkod` does).

### 4.7 Indentation and line structure

* Indentation defines blocks. Four spaces per level is the convention; a tab is
  expanded to four spaces and emits warning MK1006.
* Blank lines and comment-only lines do not affect indentation.
* Statements terminate at the newline token. Semicolons are **not** statement
  terminators; they are only used inside a C-style `for` header.
* Inside `(` ... `)` and `[` ... `]`, newlines are ignored, so a call or an
  array literal may span several physical lines:

```mkod
let total = add(
    1,
    2,
    3
)
```

* An operator at the end of a line does **not** continue the expression unless
  it is inside parentheses or brackets. Keep binary expressions on one line.
* Misaligned dedents report MK1002.

## 5. Program structure and declarations

A `.mkod` file is a module. Top-level declarations may appear in any order:
`import`, `extern "C":`, `struct` / `class`, `enum`, `fn`, `const`, `var`,
`let`. Functions are visible to the whole module regardless of order, so helper
functions may be declared after `main`.

```mkod
import std.io
import std.fs as fs

const VERSION: i32 = 1
var counter = 0

fn main() -> i32:
    print_line("version {VERSION}")
    return 0
```

### 5.1 Imports and module resolution

```mkod
import std.io                    // names become visible unqualified
import std.fs as fs              // adds the qualifier fs.
import game.entities
```

* `import std.x` resolves to `<MKOD_STD>/x.mkod` (the bundled `std` folder).
* Any other path resolves, in order, from: every `-I` / `--lib` directory, then
  the directory of the importing file (`import util` -> `util.mkod` next to the
  file; `import pkg.name` -> `pkg/name.mkod`).
* All `pub` declarations of an imported module become visible unqualified.
  The last path segment is always a qualifier (`import std.io` also allows
  `io.print_line(...)`); `as` adds another qualifier, and the full dotted name
  (`std.fs.exists(...)`) works as well.
* Imports are loaded depth-first; cyclic imports report MK4003. A module is
  loaded once even if several modules import it.
* Only `pub` declarations are visible across modules. Using a private name
  reports MK4006. Extern declarations are automatically public.

### 5.2 Bindings

```mkod
const LIMIT: i32 = 10       // must be initialised; cannot be reassigned
var total = 0               // mutable, type inferred
var buffer: [u8]            // mutable, default/zero-initialised
let name = "MKOD"           // immutable binding, initialiser required
let ratio: f64 = 0.5        // explicit type
```

* `let` prevents reassigning the **name** and blocks mutating array methods
  (MK3005). Field and element assignment through a `let` aggregate is still
  accepted in 1.0.x (known quirk), so prefer `var` for values that change.
* `var x: T` without an initialiser is default/zero-initialised.
* `const` may be used at module level and inside functions; it requires an
  initialiser (MK2022).
* Duplicate names in the same scope report MK3014; there is no shadowing
  inside one block.

### 5.3 Functions

```mkod
fn add(a: i32, b: i32) -> i32:
    return a + b

fn log(message: str) -> void:
    print_line(message)

fn main() -> i32:
    log("starting")
    return add(1, 2)
```

* Parameter syntax: `name: Type`; `self` is written without a type and only in
  methods. Every other parameter needs a type annotation (MK3017).
* `-> Type` is optional; omitting it means `void`.
* `return` without a value is only valid in a `void` function (MK3013).
* If control can reach the end of a non-void function, warning MK7001 is
  emitted and the backend appends `return {};` so the C++ still compiles.
* Functions are values: writing the name of a function without `()` produces a
  function value of type `fn(params) -> ret` (see 7.5).
* One name may be declared several times in a module with different parameter
  types (overloads, MKOD 1.0.5). A call picks the best match by argument type;
  an unmatched or ambiguous call is MK3012 with the candidate list, two
  identical signatures are MK3014, and an overloaded name cannot be used as a
  function value. Methods are keyed by `Type.method`.

#### `ref T` parameters (MKOD 1.0.6)

A `ref T` parameter is a mutable alias of the caller's binding: reading it
yields the `T`, assigning to it (or to a field or an element of it) writes
through to the caller, and a `ref` argument passes the same binding on.

```mkod
fn bump(n: ref i32) -> void:
    n = n + 1

fn append_bang(text: ref str) -> void:
    text = text + "!"

fn grow(xs: ref [i32]) -> void:
    xs.push(xs.len() + 1)

fn main() -> i32:
    var x = 41
    bump(x)                  // x == 42
    var text = "hi"
    append_bang(text)        // text == "hi!"
    var xs: [i32]
    grow(xs)                 // xs.len() == 1
    return x
```

* The argument must be a place: a variable, a field or an array element. A
  temporary, a literal or a computed value is MK3012 (`bump(41)`, `bump(x + 1)`).
* A variable declared as `ref T` (`var r: ref i32 = x`) is not a binding: MK3017.
* Passing the same variable to two `ref` parameters of one call is the strict
  mode MK3062 (`--strict`), accepted without `--strict`.
* The native backend passes the address of the caller's slot; the MSVC backend
  emits `T&`. Both write through identically.

#### 5.3.1 Generic functions (MKOD 1.0.5, stage 1)

```mkod
fn max_of<T>(a: T, b: T) -> T:
    if a > b:
        return a
    return b

fn main() -> i32:
    let i = max_of(3, 9)             // T = i32
    let f = max_of(2.5, 1.5)         // T = f64
    let s = max_of("a", "b")         // T = str
    return i
```

* A type parameter list `<T, U>` follows the function name. Inside the
  declaration `T` is a type: it may be used for parameters, the return type,
  locals (`var total: T = 0`) and nested types (`[T]`, `ptr T`).
* There is no explicit instantiation syntax: the type arguments are inferred
  from the call arguments. A type parameter that no argument mentions is MK3019
  ("cannot infer type parameter 'T' of 'f'").
* Every distinct set of type arguments is monomorphized once: the compiler
  clones the body, substitutes the types and emits an ordinary function with a
  mangled name (`mkod_main_max_of__g__i32`). Both backends emit the instances;
  the template itself is never emitted.
* A generic function can call other generics and recurse; recursion inside an
  instance resolves to the same instance.
* A generic function is not a first class value (MK3020) and cannot share its
  name with another declaration in the module (MK3014).
* Generic structs/enums and interface bounds are not part of 1.0.5; see
  DESIGN.md for the planned stages.


### 5.4 Entry point

A program's root module must declare exactly one of:

```mkod
fn main() -> i32:
    return 0

fn main():                  // void main is allowed
    return
```

`main` takes no parameters (MK4008); use `std.args` to read `argv`. The `i32`
result becomes the process exit code.

### 5.5 `pub` and visibility

`pub` may prefix a top-level `fn`, `struct`, `class`, `enum`, `const`, `var`,
`let`, and fields/methods inside a type body. Only public declarations are
importable. Private helpers stay inside their module.

```mkod
pub struct Config:
    pub name: str
    retries: i32

    pub fn create(name: str) -> Config:
        return Config{name = name, retries = 3}
```

### 5.6 Memory and ownership (MKOD 1.0.6)

A value of an owning type - `str`, `[T]`, a struct, a closure, `Option<T>`,
`Result<T, E>`, `Box<T>`, `Rc<T>`, `Weak<T>`, an enum with data, an interface
value and a range - lives in its own heap object. The native backend releases
those objects automatically:

- **Temporaries.** A statement that creates an object (a call, a concatenation,
  an interpolated string, a struct literal, a closure, a conversion to `str`, a
  `match` expression, `?`) runs between a runtime mark and a release. Objects
  the statement did not hand to a binding, a struct field or an array element
  are freed when the statement ends. A statement that creates nothing pays no
  runtime call: a call to a function whose body allocates nothing (`echo(s)`,
  `sized(s)`), a builtin that returns a plain number (`s.len()`, `s.to_i32()`)
  and any arithmetic around them need no mark and no release.
- **Bindings.** A local whose every use is a read is released when its block
  ends and on every early exit (`return`, `break`, `continue`, `?`). Passing the
  value to a function is a read: the callee copies what it stores, a struct
  parameter is copied at entry and `return s` of a parameter stays borrowed
  (§5.6 "Function results"). A binding that hands out a raw pointer (`&s`,
  `s as ptr u8`, `s.data()`) is never released - that pointer may outlive the
  block, so the object leaks instead of dangling. `return s` of a private
  binding moves the object to the caller.
- **Values you store** (a struct field, an array element, an assignment target)
  are copied, so a stored value never aliases the binding it came from. Storing
  over an old value releases the old one (a field, an array element, a local).
- **Struct fields.** A struct block carries a *slot descriptor* in its header
  (which of its fields are heap objects), so a `str`, array, struct, closure,
  `Option`/`Result`, enum or interface field is released with the struct and
  copied with it: `var b = a; b.name = "x"` leaves `a.name` untouched. The same
  descriptor travels with an array of structs (`[Reading]`), so `pop`,
  `remove_at`, `clear`, `resize` and the array itself release the fields of the
  elements they drop.
- **Closures.** A closure value is a `{code, environment}` block; the environment
  block is reference counted and shared by every closure value that points at
  it, so it is freed with the last closure that uses it (an array of closures
  releases its environments when it is cleared or dropped). A capture is a
  value: the environment holds a copy of what it captured, so a closure cannot
  reach the container it is stored in (`xs.push(fn() -> i32: xs.len())` keeps a
  snapshot of `xs`, not `xs` itself) and a reference cycle cannot be built.
- **Function results.** A function that builds a new object hands it to the
  caller, and the calling statement owns it (released at the end of the
  statement unless it became a binding or an element). A function that can
  return a borrowed object (a shared parameter, a global, a field or an element
  - `fn echo(s: str) -> str: return s`) keeps its hands off the result, so the
  owner of that object is unchanged. `let a = echo("literal")` therefore costs
  one call and no allocation at all: the callee is inlined, the parameter is
  read-only, and the binding holds the pinned literal.
- **String literals** bound to a name that is never written (`let s = "x";
  s.len()`) stay pinned: no copy and no release.

Known limits (reported by `--strict` in MKOD 1.0.6 as MK3063-MK3065, §12.1): a
binding whose address or raw byte pointer is taken, the result of an indirect
(closure) call and a global keep their objects alive until the program ends. A
`new` object is manual memory: `delete` releases it together with the fields its
descriptor names, and a field written through the pointer releases the value it
replaces.

`markk run prog.mkod --memory-report` sets `MKOD_MEMORY_REPORT=1` for the
program; the runtime prints the counters at exit:

```
MKOD memory report:
  allocations: 160007 objects, 5820329 bytes
  releases:    160006 objects, 5820282 bytes
  unfreed:     1 objects, 47 bytes
  peak live:   5 objects, 235 bytes
  peak temps:  4
  peak working set: 4960256 bytes
```

String literals are pinned static objects: they are never released and are not
counted. `tests/integration/memory_report.ps1` asserts the flat numbers, and
`tests/std/memory_test.mkod` checks the values a program still uses after its
objects were released (strings, arrays, structs with owning fields, closures,
`Option`/`Result`).

## 6. Type system

### 6.1 Primitive types

| MKOD spelling | Meaning | C++ type |
| --- | --- | --- |
| `i8` `i16` `i32` `i64` | signed integers | `std::int8_t` ... `std::int64_t` |
| `u8` `u16` `u32` `u64` | unsigned integers | `std::uint8_t` ... `std::uint64_t` |
| `isize` | signed 64-bit | `std::int64_t` |
| `usize` | unsigned 64-bit | `std::uint64_t` |
| `int` | alias of `i32` | `std::int32_t` |
| `uint` | alias of `u32` | `std::uint32_t` |
| `byte` | alias of `u8` | `std::uint8_t` |
| `f32` / `float` | 32-bit float | `float` |
| `f64` / `double` | 64-bit float | `double` |
| `bool` | boolean | `bool` |
| `char` | single byte/character | `char` |
| `str` / `string` | UTF-8 byte string | `mkod::str` (`std::string`) |
| `void` | no value | `void` |

### 6.2 Composite types

| MKOD | Meaning | C++ |
| --- | --- | --- |
| `[T]` | dynamic array | `mkod::Array<T>` = `std::vector<T>` |
| `[T; N]` | fixed-size array (`N` positive constant) | `std::array<T, N>` |
| `ptr T` | typed pointer | `T*` (`ptr u8` / `ptr char` -> `const char*`) |
| `ptr` | opaque handle | `void*` |
| `ref T` | reference | `T&` |
| `fn(a: i32, b: str) -> bool` | function value | function pointer |
| `struct` / `class` | value type with fields and methods | `struct` |
| `enum: i32` | scoped enum with an integer base | `enum class ... : std::int32_t` |
| `a..b` | inclusive range value | `mkod::Range<T>` |
| `null` | null pointer literal | `std::nullptr_t` |

`[T]` is a value type: assigning it copies the vector. Function parameters of
type `[T]` are lowered to `const std::vector<T>&`, so passing is cheap and the
callee cannot mutate the caller's array through the parameter. To return data,
return a new array or fill a `ptr` out-parameter.

### 6.3 Arrays

```mkod
var numbers = [1, 2, 3]          // [i32]
var names: [str]                 // empty, element type declared
var grid: [i32; 16]              // fixed-size, 16 elements
```

An array literal infers the element type from its first element; all later
elements must be convertible to it. An empty literal `[]` has no type and is
rejected (MK3030) - declare the type instead. Fixed-size arrays need a positive
constant length (MK3033).

### 6.4 Pointers, references and `null`

```mkod
var value = 10
let p: ptr i32 = &value          // address of an l-value
print(*p)                        // dereference
let handle: ptr = null           // opaque handle, can be compared with null
if handle == null:
    print_line("empty")
```

* `&x` takes the address of a variable, field or element; `*p` dereferences.
* Bare `ptr` is `void*` and is how Windows/Vulkan/Direct3D handles cross the FFI.
* Any `T*` converts implicitly to `ptr` (void*), and `ptr` converts implicitly
  to any `T*`. Conversions between two different typed pointers need `as`.
* `null` may be assigned to any pointer type and compared with `==` / `!=`.
* `ref T` is a C++ reference; it converts implicitly to `T` when read.

### 6.5 Implicit conversions

The checker accepts these conversions without `as`:

* Any numeric type to any numeric type (`char` counts as numeric).
* `null` to any pointer type.
* `str` to `ptr u8` / `ptr char` (inserts `.c_str()`); `str` to bare `ptr`.
* `[T]` to `ptr T` (pointer to the first element; 8-bit element -> `const char*`).
* `ptr u8` <-> `ptr char`.
* `T*` to bare `ptr` (`void*`), and bare `ptr` to `T*`.
* `ref T` to `T`.
* A function value only to an identical function type.

Everything else needs an explicit cast: `expr as Type` (MK3006 otherwise).
Casts are permissive: pointer <-> integer, pointer <-> pointer, numeric
conversions and `str` -> pointer are all allowed, which is how generated code
talks to the Win32 ABI.

### 6.6 Type inference

`let`/`var` with an initialiser infer the type from it. `var x: T` or `let
x: T` declare it explicitly. If a binding has neither type nor initialiser it
reports MK3028. Literal `0` and other untyped numeric literals adapt to the
expected numeric type.

## 7. Expressions and operators

### 7.1 Primary and postfix expressions

Primary expressions: integer/float/char/string/bool/`null` literals, `self`,
parenthesised expressions `(e)`, array literals `[a, b, c]`, identifiers and
struct initialisers `Type{field = value}`.

Postfix (applied left to right):

* call `f(args)`, including named arguments `f(name = value)`
* index `a[i]` (bounds-checked)
* member access `obj.field`, `module.name`, `Type.method`
* struct initialiser `Type{field = value, ...}` when the base is a type name
  (an identifier starting with an uppercase letter, or a dotted member)
* cast `expr as Type`

```mkod
let config = Config{name = "app", retries = 3}
print(config.retries)
let first = numbers[0]
let result = math.max(2, 9)
```

### 7.2 Operator precedence

From tightest to loosest:

| Level | Operators |
| --- | --- |
| 1 | postfix: `()` `[]` `.` `{}` (struct init), `as` |
| 2 | prefix: `-` `+` `!` `~` `*` (deref) `&` (address) `delete` `new` |
| 3 | `*` `/` `%` |
| 4 | `+` `-` |
| 5 | `<<` `>>` |
| 6 | `&` (bitwise and) |
| 7 | `^` (bitwise xor) |
| 8 | bitwise or |
| 9 | `<` `<=` `>` `>=` `==` `!=` `is` |
| 10 | `not` |
| 11 | `and` / `&&` |
| 12 | logical or (`or`) |
| 13 | range `a..b` (lowest) |

Assignment is a statement, not an expression. `a = b` and the compound forms
`+= -= *= /= %= &= |= ^= <<= >>=` are parsed at statement level.

### 7.3 Comparisons and `is`

`== != < <= > >=` compare two numeric values, two `str` values, or two
`char` values; `< <= > >=` also work for strings and chars. `is` is an alias
of equality: `a is b` is emitted as `a == b`. Comparing incompatible types
reports MK3017.

```mkod
if status == 200 && body.len() > 0:
    print_line("ok")
if handle == null:
    print_line("no handle")
if color is Color.Red:
    print_line("red")
```

### 7.4 Ranges

`a..b` builds an inclusive range value (`mkod::Range<T>`). Ranges are primarily
used by `for` and `match`:

```mkod
for i in 0..9:          // 0,1,...,9
    print(i)
```

Range bounds must be numeric (MK3017). `for` over a float range is rejected
(MK3025). `..` is inclusive; exclusive ranges (`..=`) are not supported
anywhere (MK2037).

### 7.5 Function values

A function name used without `(...)` is a first-class function value of type
`fn(paramTypes) -> retType`. Parameter names in the type are optional.

```mkod
fn add(a: i32, b: i32) -> i32:
    return a + b

fn apply(f: fn(i32, i32) -> i32, a: i32, b: i32) -> i32:
    return f(a, b)

fn main() -> i32:
    let op: fn(i32, i32) -> i32 = add
    let r = apply(op, 2, 3)
    let g = add                    // type inferred
    print(apply(g, 4, 5))
    return 0
```

Function values are used for GUI callbacks, thread entry points and anything
that needs a callback. A function value is the fat closure value `{code, env}`;
a named function is simply a closure with no environment (see 7.5.1 for
lambdas, which carry one).

Calling a null function value panics with the source location. Any expression of
function type can be called: a variable, an array element (`fs[0](9)`), a struct
field (`holder.cb(43)`) or the result of another call (`make_adder(5)(1)`).

#### 7.5.1 Lambdas and capturing closures (MKOD 1.0.5, stage 5)

A lambda is written with `fn` and a parameter list, followed by either an
expression body or an indented block body:

```mkod
let double = fn(x: i32) -> i32: x * 2          // expression body
let add = fn(a: i32, b: i32) -> i32: a + b
let greet = fn(name: str) -> str:               // block body (indented)
    let text = "hello, " + name
    return text
let run = fn():                                 // no parameters, unit body
    print_line("tick")
```

* The type of a lambda is the ordinary function type `fn(i32) -> i32`, so it
  fits a `fn(...) -> ...` parameter, a struct field, an array of functions or a
  `let` binding with an explicit annotation.
* A malformed lambda (missing parameter name, missing `:` or body) is `MK2013`.
* **Captures are by value.** A lambda that mentions a local or a parameter of
  the enclosing function copies the value into its own environment block when
  the lambda is created, so the closure keeps working after the enclosing call
  returns. A nested lambda forwards the captures of the outer lambda; a lambda
  written inside a method also captures `self`. A captured variable is still
  writable inside the lambda, but the write lands in the closure's own copy
  (the enclosing binding is unchanged). There is no borrow analysis: captures
  are values.

```mkod
fn make_adder(k: i32) -> fn(i32) -> i32:
    return fn(x: i32) -> i32: x + k             // k is captured by value

fn main() -> i32:
    let plus5 = make_adder(5)
    print_line(plus5(1))                        // 6
    print_line(make_adder(10)(1))               // 11 - called directly
    var count = 0
    let bump = fn() -> i32:
        count = count + 1                       // writes the closure's copy
        return count
    print_line(bump())                          // 1
    print_line(bump())                          // 2
    print_line(count)                           // 0
    return 0
```

* **`extern "C"` boundaries take a named function only.** A parameter of
  function type in an `extern "C"` / `extern "<dll>"` declaration keeps the
  plain C function-pointer ABI: pass a top-level function (`Thread.spawn(serve, &job)`
  still works). A lambda written directly as that argument is `MK3050`; a closure
  with captures that reaches the boundary panics at run time with
  `this function value cannot be passed to an extern "C" function; pass a named
  function` (same message in both backends).
* Not in 1.0.5: closures passed to `Thread.spawn`, and LSP hover/completion
  entries for lambdas.

#### 7.5.2 `async fn` and `await` (MKOD 1.0.5, stage 8)

A function or method can be declared `async fn`; inside it (and inside `main`)
`await <expr>` takes the value of a task.

```mkod
async fn add(a: i32, b: i32) -> i32:
    return a + b

fn main() -> i32:
    let sum = await add(2, 3)          // 5
    print_line(sum)
    return 0
```

* **Tasks are eager in 1.0.5.** Calling an `async fn` runs its body right away and
  `await` is the place where the result is taken, so `await f(x)` has the type of
  `f(x)` and behaves exactly like `f(x)`; `await` compiles to its operand. There
  is no suspension point, no task handle and no event loop yet - do not write
  code that depends on concurrency, `async` is a declaration marker that keeps
  the code ready for a later scheduler.
* `async` and `await` stay **contextual**: `async` is a modifier only in front of
  `fn`, and `await` is the operator only when a value starts right after it
  (`await x`, `await f()`, `await (a + b)`, `await c.m()`). A variable or function
  named `await` keeps working anywhere else - but not as `await(...)`, which
  always parses as the operator applied to `(...)`; name such a function
  differently.
* Diagnostics: `await` outside an `async fn` / `main` is `MK3070`; awaiting an
  expression that returns nothing is `MK3071`; `async fn main` is `MK4008`.
* Calling an `async fn` without `await` is allowed and yields the value
  (`let v = add(1, 2)`).
* Not in 1.0.5: a real coroutine lowering, `Task<T>` as a distinct type, task
  cancellation and `std.async` scheduling (`std.thread` covers real concurrency:
  `spawn` / `join`).

### 7.6 String interpolation and concatenation

`+` concatenates two `str` values (and only strings - use `as`/`str` helpers
for numbers). Interpolation `"{expr}"` is the normal way to build text from
other values:

```mkod
let port = 8080
let url = "http://127.0.0.1:{port}/health"
let ok = "status={200 == 200}"
```

Interpolation lowers through `mkod::toString`, so integers print plainly,
`bool` prints `true`/`false`, `char` prints the character, and floating point
values use C++ `std::to_string` formatting (six fractional digits). Do not put
literal `{` or `}` in an interpolated string (see 4.6); concatenate instead.

### 7.7 Casts, `new` and `delete`

```mkod
let raw: ptr = &config
let typed = raw as ptr Config
let byte_value = code as u8
let object = new Config{name = "heap", retries = 1}
print(object.name)          // member access auto-dereferences a pointer
delete object
```

`new T{...}` heap-allocates a `T` and returns `ptr T`; `delete p` releases it.
`new T(...)` constructors are not supported (MK3031) - always use the struct
initialiser form. Casts between unrelated pointers, or pointer/integer, are
allowed and are the normal way to move between `ptr` handles and typed values
(for example `job_ptr as ptr Service`).

## 8. Structs, enums, methods and classes

### 8.1 Structs

```mkod
struct Point:
    x: i32
    y: i32

    pub fn length_sq(self) -> i32:
        return self.x * self.x + self.y * self.y

    pub fn create(x: i32, y: i32) -> Point:
        return Point{x = x, y = y}
```

* A struct is a value type: assigning or passing it copies it.
* Struct initialisers name every field: `Point{x = 0, y = 0}`. Missing fields
  report MK3009, unknown fields MK3008. Fields are initialised in any order.
* Access fields with `obj.field`; assign with `obj.field = value`.
* There are no constructors or destructors (MK3031 for `new T(...)`).

### 8.2 Methods

A method is a function declared inside a type body. The first parameter
`self` marks an instance method; a method without `self` is a static factory
or helper.

```mkod
struct Counter:
    value: i32

    pub fn bump(self, by: i32) -> i32:
        self.value += by
        return self.value

    pub fn create(start: i32) -> Counter:
        return Counter{value = start}

fn main() -> i32:
    var c = Counter.create(10)
    c.bump(5)
    print(c.value)          // 15
    return 0
```

* Instance methods are called as `value.method(...)`; static methods as
  `Type.create(...)` (or `module.Type.create(...)` from another module).
* `self` is only valid inside an instance method and refers to the receiver.
* Struct and method bodies use the same indentation rules as everything else;
  a type body may mix fields and methods.

### 8.3 Enums

```mkod
enum Color: i32
    Red
    Green = 5
    Blue
```

* The base type is optional and defaults to `i32`; if present it must be an
  integer type (MK3017). Variants auto-increment from 0 unless an explicit
  value is given; `Green = 5`, then `Blue` becomes 6.
* Enumerators are scoped: `Color.Red`, `Color.Green`.
* A plain enum (no payload) is comparable with `==` / `!=`, usable in `match`,
  and passed around as its own enum type. `c as i32` / `c as i64` yields the
  variant value; `n as Color` is a **checked** cast that panics with
  `invalid value <n> for enum '<Name>'` when the number is not a variant value
  (MK3022 for any other cast). Enums with payloads are described in §8.4.2 and
  reject `==`, `is` and `as` (MK3049).

### 8.4 `match` support for enums

`match` over an enum must cover every variant unless a `default`, `else`, `_`
or binding pattern is present (MK3026). See section 9.5.

```mkod
fn describe(c: Color) -> i32:
    match c:
        case Color.Red:
            return 1
        case Color.Green:
            return 5
        case Color.Blue:
            return 6
    return 0
```

(Here `return 0` after the `match` satisfies MK7001 even though every variant
is covered; a `default:` block would also work.)

#### 8.4.1 `match` as an expression (MKOD 1.0.5, stage 3)

```mkod
fn name_of(code: i32) -> str:
    return match code:
        case 1: "one"
        case 3..5: "few"
        default: "many"

let n = match x:
    case 0: 0
    default: x * 2
```

* Same `case` / `default` syntax as the statement form, but every arm is a
  single expression on the same line and the whole `match` is a value.
* All arms must have one type: the first arm's type is the result type and the
  other arms convert to it (MK3006 when an arm does not fit).
* Exhaustiveness works like the statement form (MK3026). A binding arm
  (`case x:`) binds the matched value inside its arm.
* A `match` expression may be the initialiser of `let`/`var` or the value of a
  `return`; it consumes the dedent of its own block, so no statement newline
  follows it.

#### 8.4.2 Enums with payloads (MKOD 1.0.5, stage 3b)

A variant may carry values. An enum with at least one payload variant is a
*payload enum*; its other variants stay payloadless.

```mkod
enum Shape:
    Point
    Circle(f64)
    Rect(w: f64, h: f64)

fn area(s: Shape) -> f64:
    return match s:
        case Shape.Point: 0.0
        case Shape.Circle(r): 3.0 * r * r
        case Shape.Rect(w, h): w * h

let p = Shape.Point            // payloadless variant of a payload enum
let c = Shape.Circle(2.0)      // constructor: the variant name is called
```

* **Declaration.** `Variant`, `Variant(T1, T2)` or `Variant(name: T1, ...)`.
  Field names are optional and only used in diagnostic hints. A payload variant
  has no `= value` initialiser.
* **Construction.** `Shape.Circle(2.0)` is a call on a variant; the argument
  count and types must match the declaration (MK3047). A payloadless variant of
  a payload enum is still written `Shape.Point`; using a payload variant without
  arguments, or calling a payloadless one, is MK3047.
* **Patterns.** A payload variant is matched with its values in parentheses:

  | Pattern | Meaning |
  | --- | --- |
  | `case Shape.Circle(r):` | qualified form; binds `r` |
  | `case Circle(r):` | the enum is inferred from the matched value |
  | `case Rect(w, h):` | one binding per payload value, in declaration order |
  | `case Rect(_, h):` | `_` ignores a value |
  | `case Shape.Point:` | a payloadless variant keeps the qualified form |

  * A bare name **without** parentheses is always a binding (`case Point:` binds
    the matched value to `Point`), so a payloadless variant of a payload enum
    must be qualified.
  * Bindings live in the arm's own scope and work in both the `match` statement
    and the `match` expression; the binding count must equal the variant's
    payload count (MK3048). Inside a payload pattern only a name or `_` is
    accepted (MK2041); literals such as `case Circle(2.0):` are not supported.
* **Exhaustiveness.** MK3026 counts every variant, payload or not.
* **Not available on payload enums:** `==` / `!=` (use `match`), `is`, and
  `as` (MK3049) - there is no total order or value equality for data. `e as i32`
  only works on a plain enum.
* **Value semantics.** A payload enum value is copied on assignment, so a local,
  a struct field, an array element and an `Option<T>` payload each own their
  copy. A `str` payload is a normal `str` value.

### 8.5 Classes

`class` is accepted by the parser but, in MKOD 1.0.x, is compiled exactly like a
`struct`: a value type with fields and methods, emitted as a C++ `struct`.
There is no inheritance, no virtual dispatch and no implicit reference
semantics. Use `new`/`ptr` or `ref` when you need indirection.

```mkod
class Box:
    label: str

    pub fn create(name: str) -> Box:
        return Box{label = name}

    pub fn describe(self) -> str:
        return "box:{self.label}"
```

Do not rely on `class` differing from `struct` in any way.

### 8.6 Field and method visibility

Fields and methods may be prefixed with `pub`. Public types, functions, globals
and methods form the module's API; non-public top-level declarations are
module-private (MK4006 when an importer tries to use them).

### 8.7 Interfaces and `impl` blocks (MKOD 1.0.5, stage 2)

```mkod
interface Shape:
    fn area() -> f64
    fn name() -> str

struct Circle:
    r: f64

impl Shape for Circle:
    fn area(self) -> f64:
        return 3.0 * self.r * self.r
    fn name(self) -> str:
        return "circle"

fn measure(s: Shape) -> f64:
    return s.area()

fn main() -> i32:
    let c = Circle{r = 2.0}
    let s: Shape = c          // Circle -> Shape (it implements Shape)
    print_line(measure(s))    // dynamic dispatch on the runtime type
    return 0
```

* `interface Name:` declares a set of method signatures (`self` is optional in
  the declaration; an interface method never has a body).
* `impl Interface for Type:` defines the interface methods on a struct. The
  methods are ordinary methods of the struct (`fn area(self) -> f64`), so they
  can be called directly on a `Circle` value as well.
* A struct converts implicitly to an interface it implements; the value becomes
  a `{data, tag}` pair. A method call on an interface value dispatches on the
  tag to the implementing struct's method. Both backends produce the same
  result.
* Diagnostics: MK3036 a required method is missing, MK3038 the method signature
  does not match the interface, MK3039 the name is not an interface, MK3040 the
  implementing type is not a struct, MK3006 a struct that does not implement
  the interface is used where the interface is expected, MK3018 unknown method
  of the interface.
* Not in 1.0.5: generic bounds (`<T: Shape>`) and interfaces implemented by enums
  or by generic structs.

## 9. Statements and control flow

### 9.1 Binding and assignment

```mkod
let x = 1
var y = 2
var z: i64
y = 3
y += 4            // += -= *= /= %= &= |= ^= <<= >>= are supported
z = y as i64
```

Assignments are statements. The target must be a variable, field or element;
assigning to a `let`/`const` name reports MK3005.

### 9.2 `if` / `elif` / `else`

```mkod
if temperature > 30:
    print_line("hot")
elif temperature > 15:
    print_line("warm")
else:
    print_line("cold")
```

The condition must be `bool` (MK3007). A one-line body is allowed:
`if ready: return 0`.

### 9.3 `while`

```mkod
var i = 0
while i < 10:
    print(i)
    i += 1
```

### 9.4 `for`

Three forms exist.

`for`-in over an inclusive range:

```mkod
for i in 0..9:          // 0..9 inclusive
    print(i)
```

`for`-in over an array (element type is the array element):

```mkod
let names = ["ada", "alan"]
for name in names:
    print_line(name)
```

`for`-in over a `str` yields each `char`:

```mkod
for ch in "abc":
    print(ch)
```

C-style `for` with a semicolon-separated header (the only place semicolons are
used):

```mkod
for var i = 0; i < 10; i += 1:
    print(i)
```

`for ... in` accepts a range, an array or a `str`; anything else reports
MK3032, and a float range reports MK3025.

### 9.5 `match`

`match` is a **statement** (not an expression). It compares a value against
`case` patterns and runs the first matching block. A `default:` (or `else:`)
block is the fallback.

```mkod
match code:
    case 0:
        print_line("zero")
    case 1..9:
        print_line("small")
    case 10:
        print_line("ten")
    default:
        print_line("other")
```

Patterns:

| Pattern | Example | Meaning |
| --- | --- | --- |
| literal | `case 42:` | equal to a constant expression |
| range | `case 1..9:` | inclusive numeric range |
| enum variant | `case Color.Red:` | that enumerator |
| wildcard | `case _:` | matches anything (acts like default) |
| binding | `case other:` | matches anything and binds `other` |

Rules:

* A `match` must be exhaustive: an enum must list every variant, or have a
  `default` / `else` / `_` / binding pattern; any other type needs one of those
  catch-alls (MK3026).
* `match` is a statement. To produce a value, `return` inside each case or
  assign to a mutable outer variable.
* `break` is **not** valid inside `match` (it is not a loop): use `return` or a
  flag if you need early exit.

### 9.6 `return`, `break`, `continue`

* `return` / `return value` exits the function; the value must match the
  declared return type (MK3013).
* `break` and `continue` are only valid inside `while`/`for` (MK3001/MK3002).
* A bare `return` is valid only in a `void` function.

### 9.7 Expression statements

Any expression can be used as a statement, which is how calls and method
calls are made:

```mkod
print_line("hello")
numbers.push(4)
config.set("app", "name", "demo")
```

### 9.6.1 `defer` (MKOD 1.0.5, stage 4)

```mkod
fn copy(src: str, dst: str) -> bool:
    let input = open_file(src)
    defer close_file(input)
    let output = open_file(dst)
    defer close_file(output)
    ...
```

* `defer <statement>` schedules a simple statement (a call or an assignment) to
  run when the **enclosing block** is left: at its end, on `return`, and on
  `break`/`continue` that leave the block.
* Several `defer`s in one block run in reverse order (last deferred first);
  an inner block's defers run before the outer block's.
* `defer` is a contextual word: it is only special at the start of a statement
  and only when it is not used as a value, so `let defer = 3` and `defer.x`
  still work.
* The deferred statement is type checked where it is written; the native
  backend runs it inline on each exit path and the C++ backend uses a RAII
  guard (`mkod::DeferGuard`).
* Not in 1.0.5: deferred statements cannot contain `return`/`break`, and a
  `defer` inside a loop body runs once per iteration.

### 9.6.2 `Option<T>` / `Result<T, E>` and `?` (MKOD 1.0.5, stage 4)

```mkod
fn find(xs: [i32], needle: i32) -> Option<i32>:
    for x in xs:
        if x == needle:
            return Some(x)
    return None

fn parse(text: str) -> Result<i32, str>:
    if !text.is_int():
        return Err("not a number")
    return Ok(text.to_i32())

fn sum(a: str, b: str) -> Result<i32, str>:
    let x = parse(a)?          // Err("...") returns here
    let y = parse(b)?
    return Ok(x + y)
```

* `Option<T>` is `Some(value)` or `None`; `Result<T, E>` is `Ok(value)` or
  `Err(error)`. Both are built-in generic value types - the only generic types
  in 1.0.5 - and are written `Option<i32>` / `Result<i32, str>` in a type
  position. `None`, `Ok` and `Err` take the open side of their type from the
  context (`let o: Option<i32> = None`, `return Err("x")` in a function that
  returns `Result<i32, str>`).
* Methods - `Option`: `is_some()`, `is_none()`, `unwrap()`, `unwrap_or(value)`;
  `Result`: `is_ok()`, `is_err()`, `unwrap()`, `unwrap_err()`,
  `unwrap_or(value)`. `unwrap()` on `None` / `Err` panics with
  `unwrap() on None` / `unwrap() on Err`.
* `expr?` unwraps the payload of an `Option<T>` / `Result<T, E>` and, when
  there is nothing to unwrap, returns the enclosing function's own `None` /
  `Err(...)` (the error value is carried along). The function must return the
  same family (MK3043) and, for a `Result`, the same error type (MK3044);
  `?` on anything else is MK3042.
* `?` is not allowed inside a loop condition or a match expression arm (MK3046)
  - assign to a local first.
* Not in 1.0.5: pattern matching on `Option` / `Result` (`case Some(x):`),
  `==` on them, generic user types (`struct Pair<T>`), and combining `?` with
  a different error type (`map_err`-style conversions).

## 10. Foreign function interface (`extern "C"`)

MKOD calls C and Win32 directly. An `extern "C":` block declares bodyless
functions, C headers to include and libraries to link:

```mkod
extern "C":
    include "stdio.h"
    link "user32"
    fn puts(text: ptr u8) -> i32
    fn printf(format: ptr u8, ...) -> i32
    fn MessageBoxA(window: ptr, text: ptr u8, caption: ptr u8, flags: u32) -> i32
```

Rules:

* `include "header.h"` emits `#include <header.h>` in the generated C++.
* `link "name"` (one or more strings on the same line) adds `name.lib` to the
  MSVC link line. Standard library modules do this, e.g. `link "ws2_32"`.
* Every `fn` inside the block is a declaration only: no `:` body. Extern
  declarations are automatically `pub`.
* A trailing `...` marks a variadic function; in practice it is used for C
  functions declared inside `extern "C"` blocks (for example `printf`).
* Types on the boundary: use `ptr u8` for C strings, bare `ptr` for opaque
  handles/`void*`, `ptr T` for typed out-parameters, and the fixed-width
  integer types for Win32 (`i32`, `u32`, `i64`, ...).
* `str` converts implicitly to `ptr u8`/`ptr char` (the compiler inserts
  `.c_str()`), so `puts("hello")` and `MessageBoxA(null, text, title, 0)` work.
* For out-parameters pass the address of a local: `mk_fs_read(path, &text)`,
  `mk_udp_recv_from(socket, &data, &host, &port, timeout)`. The extern
  parameter is declared `ptr` / `ptr str` / `ptr i32` accordingly.
* A `ptr` handle can be compared with `null` and passed back to other extern
  functions. Cast to a typed pointer (`handle as ptr Service`) when you need
  fields or methods.

### 10.1 DLL import form (new in 1.0.1)

`extern "<dll>":` declares functions imported directly from a Windows DLL without
C headers. It works in both backends (MSVC links the import library; the native
backend writes the DLL into its PE import table):

```mkod
extern "kernel32.dll":
    fn GetTickCount() -> u32
    fn GetCurrentProcessId() -> u32

extern "user32.dll":
    fn MessageBoxA(window: ptr, text: ptr u8, caption: ptr u8, flags: u32) -> i32
```

The ABI string is the DLL file name (`.dll` is optional; `extern "kernel32":`
also works). Each `fn` name must match the exported symbol; `ptr u8` maps to
`const char*`-style pointers and `str` arguments convert implicitly. The old
`extern "C": include ... link ...` form remains fully supported and is the right
choice for CRT headers or libraries that need a header; it is MSVC-only. The
`extern "<dll>":` form is accepted by both the full native backend and MSVC.
When a program uses `extern "C"` blocks with `include`/`link`, `--backend=auto`
falls back to MSVC and `--backend=native` reports MK6007.

Complete example:

```mkod
import std.io

extern "user32.dll":
    fn MessageBoxA(window: ptr, text: ptr u8, caption: ptr u8, flags: u32) -> i32

fn main() -> i32:
    let text = "MKOD talks to Win32 directly."
    let title = "MKOD"
    MessageBoxA(null, text, title, 0)
    return 0
```

### 10.2 Writing a new extern wrapper

Writing a new extern wrapper is a three-step pattern (MSVC backend or a DLL
import):

```mkod
extern "C":
    fn mk_example_do(input: ptr u8, out: ptr) -> i32

pub fn do_example(input: str) -> str:
    var result: str = ""
    if mk_example_do(input, &result) != 1:
        return ""
    return result
```

`std/*.mkod` is a large, working catalogue of this pattern: each module
declares the C ABI functions, links the Windows library and exposes typed MKOD
wrappers.

## 11. Built-in methods of `[T]` and `str`

MKOD 1.0.5 added generic *functions* (§5.3.1) but no generic containers, so the
dynamic-array and string APIs are part of the language. They are emitted onto
helpers in `runtime.hpp`. Calling an unknown method reports MK3018.

### 11.1 `[T]` (dynamic array)

| Method | Signature | Notes |
| --- | --- | --- |
| `len()` | `-> i32` | number of elements |
| `push(v)` | `-> void` | append; requires a `var` binding |
| `pop()` | `-> T` | remove and return the last element; panics when empty; `var` |
| `first()` | `-> T` | first element; panics when empty |
| `last()` | `-> T` | last element; panics when empty |
| `clear()` | `-> void` | remove all; `var` |
| `insert(i, v)` | `-> void` | insert at index `0..len`; panics out of range; `var` |
| `remove_at(i)` | `-> T` | remove and return element `i`; panics out of range; `var` |
| `contains(v)` | `-> bool` | membership using `==` |
| `index_of(v)` | `-> i32` | index of the first match, or `-1` |
| `reverse()` | `-> void` | reverse in place; `var` |
| `sort()` | `-> void` | ascending sort; element must be numeric, `char` or `str`; `var` |
| `slice(from, to)` | `-> [T]` | copy of `[from, to)`; bounds are clamped |
| `copy()` | `-> [T]` | shallow copy of the vector |
| `resize(n, v)` | `-> void` | grow/shrink to `n`, filling with `v`; `var` |
| `join(sep)` | `-> str` | only on `[str]`; joins with `sep` |

Mutating methods (`push pop clear insert remove_at reverse sort resize`) require
the receiver to be a `var` binding; on a `let`/`const` they report MK3005.

```mkod
var xs = [3, 1, 2]
xs.push(5)
xs.sort()
print(xs.len())          // 4
print(xs[0])             // 1
print(xs.index_of(5))    // 3
let part = xs.slice(1, 3)
let text = ["a", "b", "c"].join("-")   // "a-b-c"
```

`len(xs)` is an alternative spelling of `xs.len()` (see 11.3).

### 11.2 `str`

| Method | Signature | Notes |
| --- | --- | --- |
| `len()` | `-> i32` | byte length |
| `substr(start, count)` | `-> str` | clamped substring |
| `find(needle)` | `-> i32` | first index or `-1` |
| `find_from(needle, start)` | `-> i32` | first index at/after `start` or `-1` |
| `contains(needle)` | `-> bool` | substring test |
| `starts_with(prefix)` | `-> bool` | prefix test |
| `ends_with(suffix)` | `-> bool` | suffix test |
| `replace(from, to)` | `-> str` | replace all occurrences |
| `trim()` | `-> str` | strip leading/trailing whitespace |
| `upper()` / `lower()` | `-> str` | ASCII case conversion |
| `repeat(count)` | `-> str` | repeat `count` times |
| `char_at(index)` | `-> char` | bounds-checked; panics out of range |
| `split(sep)` | `-> [str]` | split on `sep` (an empty separator yields the whole string) |
| `lines()` | `-> [str]` | split on `\n`, strip trailing `\r`, drop trailing empty lines |
| `is_int()` | `-> bool` | optional sign + digits after trimming |
| `is_float()` | `-> bool` | `strtod`-parsable after trimming |
| `to_i32()` / `to_i64()` | `-> i32` / `i64` | 0 when not numeric |
| `to_f32()` / `to_f64()` | `-> f32` / `f64` | 0.0 when not numeric |

```mkod
let text = "  Hello, MKOD!  "
let trimmed = text.trim()
print(trimmed.len())                 // 12
print(trimmed.find("MKOD"))          // 7
let parts = "a,b,c".split(",")
print(parts.len())                   // 3
print(parts.join("-"))               // "a-b-c"
if "8080".is_int():
    let port = "8080".to_i32()
    print(port)
```

`print(value)` only accepts `i32`; use `print_i64`, `print_f32`, `print_f64`
or `print_line` for other types (see `std.io`).

### 11.3 The `len()` builtin

`len(x)` is a built-in function equivalent to `x.len()` for arrays and strings.
It takes exactly one argument (MK3011) that must be an array or `str` (MK3017).

```mkod
print(len(xs))
print(len("hello"))
```

### 11.4 `move(x)` and `include_text("path")` (MKOD 1.0.6)

`move(binding)` / `move(value.field)` hands the object over: the destination
owns it and the source is left empty, so the release at the end of the scope
never releases the same object twice. Only a binding or a struct field can be
moved (MK3011 otherwise). Under `--strict` a second `move` of the same binding
and any read of a moved binding are MK3066.

```mkod
let first = "abc" + "def"
let second = move(first)      // `second` owns the string, `first` is empty
return move(second)           // hand it to the caller
```

`include_text("path")` reads a text file while the module is compiled and
returns it as a pinned `str` literal. The path is relative to the file that
contains the call (an absolute path is used as it is); it must be a string
literal (MK2042) and the file must be readable (MK2043).

```mkod
let page = include_text("page.html")
```

### 11.5 `Box<T>`, `Rc<T>` and `Weak<T>` (MKOD 1.0.6, stage 3)

Three built-in generic types own a value on the heap.

| Type | Constructor | Methods |
| --- | --- | --- |
| `Box<T>` | `Box(v)` | `get() -> T`, `set(v)` |
| `Rc<T>` | `Rc(v)` | `get() -> T`, `set(v)`, `clone() -> Rc<T>`, `downgrade() -> Weak<T>`, `strong_count() -> i32`, `weak_count() -> i32` |
| `Weak<T>` | `rc.downgrade()` | `upgrade() -> Option<Rc<T>>`, `strong_count() -> i32`, `weak_count() -> i32` |

* **`Box<T>`** is one value the binding owns. A copy of a `Box` owns its own
  slot: `set` on the copy leaves the original alone. `Box(v)` of an owning value
  (`str`, struct, array) releases the old value on `set` and on release.
* **`Rc<T>`** shares one control block between every handle: `clone()` adds a
  strong handle, a copy of a binding is another handle (the same control block),
  `downgrade()` adds a weak handle, and the value is released when the last
  strong handle goes away. `set(v)` writes through to every handle.
* **`Weak<T>`** never keeps the value alive: `upgrade()` returns
  `Some(Rc<T>)` while a strong handle exists and `None` after the last one is
  gone; the control block itself is kept while weak handles exist, so a weak
  handle may be copied and outlive the strong ones. `strong_count()` /
  `weak_count()` report the two counters (a live `upgrade()` result counts as a
  strong handle).
* A binding, a struct field and an array element each own the handle they hold:
  `push`, `insert`, `resize` and an array literal keep the counters right.

```mkod
let shared = Rc(5)
let second = shared.clone()          // strong_count == 2
let weak = shared.downgrade()        // weak_count == 1
second.set(9)
print_line("{shared.get()}")         // 9 - one control block
let back = weak.upgrade()            // Some(Rc) while a strong handle exists
print_line("{back.is_some()}")       // true
```

Both backends agree. Known limit: the strong count a single statement prints
while it holds an `upgrade()` (or `clone()`) temporary differs - the native
backend releases the temporary at the end of the statement, the MSVC backend at
the end of the sub-expression - so compare counters in separate statements
rather than inside one expression.

## 12. Runtime semantics and safety

* **Bounds checks.** Every `a[i]` goes through `mkod::checkIndex`; an index that
  is negative or `>= len` aborts with `MKOD panic: ... index out of range`.
* **Checked integer arithmetic.** Integer `/` and `%` are routed through
  `mkod::checkedDiv` / `mkod::checkedMod`; dividing by zero panics with
  `integer division by zero` / `integer modulo by zero`. Floating point uses the
  normal C++ operators (no check). `%` is integer-only (MK3017 on floats).
* **Panics** print `MKOD panic: <message>` to stderr and call `abort()`, so a
  process exits non-zero. Empty `pop()`, `first()`, `last()`, out-of-range
  `insert`/`remove_at`/`char_at` and negative `resize` all panic.
* **Value semantics.** `str`, arrays and structs are values: assignment copies.
  Function parameters of array type are `const std::vector<T>&`; structs are
  passed by value. Use `ptr T` / `ref T` or return values to share or mutate.
* **`let` is shallow.** Reassigning a `let` name is rejected (MK3005) and array
  mutator methods are rejected on a `let`, but field/element assignment through
  a `let` aggregate is allowed and the C++ declaration stays mutable. Prefer
  `var` whenever a value changes.
* **Output and text.** All console output goes through the MKOD runtime, which
  buffers UTF-8 output (64 KiB for files/pipes, line-buffered for real consoles)
  and flushes on exit; it writes UTF-8 through the Windows console API or
  converts to the console code page for pipes. Strings are UTF-8 byte sequences;
  `len` is a byte count. `std.io.print_line` is safe to call in tight loops.
* **Native backend.** The native x64 backend compiles the complete language
  (all types, arrays, structs/classes, enums, `match`, function values/floats,
  interpolation, pointers/`new`/`delete`, globals, std modules) and produces the
  same observable results and panic diagnostics as MSVC (`MKOD panic: integer
  division by zero`, exit via `abort`). Functions use the Windows x64 ABI, so
  function values work as threads/GUI/graphics callbacks. It imports runtime
  helpers from `mkod_rt.dll` (shipped with MKOD) plus system DLLs, and calls
  `mk_rt_stdout_flush` before `ExitProcess`.
* **Integer widths.** MKOD integer types have fixed widths; mixing signed and
  unsigned follows the usual arithmetic conversions with a minimum width of 32
  bits. Cast explicitly (`as`) when you need a precise width.
* **Handles and resources.** Types from `std` that own OS resources
  (`Canvas`, `Db`, `Json`, `HttpServer`, `HttpRequest`, `TcpStream`, `Mutex`,
  `Atomic`, ...) expose `close()` / `free()` / `clear()`. Call them to release
  memory and OS handles; a `Json` child is owned by its document, so free only
  the root.
* **Determinism.** There is no garbage collector. Heap values created with
  `new` are released with `delete`; library handles are released with their
  `close`/`free` method.
* **Evaluation order (MKOD 1.0.6).** Both backends evaluate left to right: the
  parts of an interpolation, the operands of an operator, the arguments of a
  call - of a function, a method (the receiver first), a constructor, an enum
  payload, a closure and a builtin - and the bounds of `for i in lo..hi` (the
  lower bound first). `&&` and `||` short-circuit, so the right operand runs
  only when the left one did not decide the result. The MSVC backend binds every
  operand that is not a constant to a named reference in source order whenever
  one of them can call, panic or mutate something, because C++ leaves the order
  of function arguments and of the operands of `operator+` unspecified.


### 12.1 Strict ownership mode (`markk --strict`, MKOD 1.0.5, stage 6; extended in 1.0.6)

By default MKOD reports nothing about pointer lifetimes: value semantics and
bounds checks keep a program safe. `markk --strict` (on `check`, `build` and
`run`) adds six diagnostics: three for programs that name raw memory (1.0.5) and
three for the objects the automatic release of 1.0.6 cannot free. The checks
never change what a program means - they only reject patterns that are mistakes
in every language that lets a program name memory - and without the flag nothing
is reported.

The checks are also switched on by `"strict": true` in `mkod.json` (the project
file; `markk check` without a file uses the project file too) and in the
language server by `initializationOptions.strict` or the
`workspace/didChangeConfiguration` setting `settings.markk.strict`; a buffer whose
project `mkod.json` has `"strict": true` gets the diagnostics as well.

| Code | What `--strict` reports |
| --- | --- |
| MK3060 | The address of a local escapes the function: `return &x`, storing `&x` into a global, a field/element reached through a pointer or a `new` object, or capturing `&x` in a closure (the closure environment outlives the frame). |
| MK3061 | Use after `delete`: reading a deleted name, deleting it twice, or a compound assignment (`x += 1`). Assigning to the name clears the mark. |
| MK3062 | One call borrowing the same variable twice: `merge(x, x)` when two parameters of the callee are `ref T` (`baseName` ignores `&`, indexing and member access). |
| MK3063 | A binding that owns a heap object (§5.6) hands out its address (`&s`) or a raw byte pointer (`raw(s)` where the parameter is `ptr u8`/`ptr char`, `xs as ptr T`), so the native backend never releases it. |
| MK3064 | The result of an indirect (closure) call is an owning value: the calling statement cannot own it, so a fresh object the closure built is never released. |
| MK3065 | A global of an owning type (or a store of an owning value into one) keeps its object until the process ends; a global initialised with a string literal holds the pinned literal and is not reported. |
| MK3066 | Use of a binding after `move(x)` (a second `move` of the same binding, or any read of it): the binding is empty, so the program hands over an object that is no longer there. Assigning a new value to the binding clears the mark. |

```mkod
fn bad() -> ptr i32:
    var x = 1
    return &x                  // MK3060 under --strict

fn use_after_delete() -> i32:
    let n = new Node{v = 1}
    delete n
    return n.v                 // MK3061 under --strict

fn leak() -> i32:
    let s = "a" + "b"
    let p: ptr str = &s        // MK3063 under --strict
    if p == null:
        return 0
    return 1

fn closure_result() -> i32:
    let f = fn() -> str: "x" + "y"
    let s = f()                // MK3064 under --strict
    return s.len()
```

* A branch (`if` / `match`) only counts as deleting a name when every path did;
  a loop body may run zero times, so the state before a loop is what holds after
  it.
* `defer delete n` runs when the frame ends, so it does not hide the uses of `n`
  in the body: `defer delete n` followed by `return n.v` is clean under
  `--strict`.
* MKOD 1.0.6 stage 2 adds the three shapes that keep a heap object alive for the
  rest of the run (the ownership model is §5.6): `MK3063` a binding that hands
  out its address or a raw byte pointer, `MK3064` the result of an indirect
  (closure) call, `MK3065` a global of an owning type. They are reported for the
  modules the program is made of; the standard library (`std.*`) is exempt,
  because it talks to the Windows API through raw pointers on purpose.
* Not covered: lifetimes and non-lexical scopes (an address stored in a local
  struct field is not tracked), move semantics and use-after-move.

## 13. Idioms and pitfalls

### 13.1 Things that do not exist in MKOD 1.0.7

| Missing feature | What to do instead |
| --- | --- |
| Generic user types (`struct Pair<T>`) | Generic *functions* exist (§5.3.1); use concrete types for structs and enums. |
| Interface bounds (`<T: Shape>`), interfaces on enums | `interface` + `impl Interface for Type` exist (§8.7); bounds do not. |
| Inheritance / subtyping | Compose structs; use `ptr` handles for OS objects. |
| Operator overloading | Only the built-in operators exist; write a named function (`add(a, b)`). |
| Method overloading | One method per name per struct; functions may be overloaded (§5.3). A duplicated method name passes `markk check` but fails to build. |
| Constructors / destructors | Static factory `Type.create(...)` + `Type{...}` + `delete`. |
| Payload *value* patterns (`case Circle(2.0):`) | Bind the value and compare it in the arm body (`case Circle(r): if r == 2.0 ...`); only a name or `_` is allowed in a payload pattern (MK2041). |
| `==` / `is` / `as` on an enum with payloads | `match` on the variant (MK3049). |
| Generic payloads (`enum Tree<T>`) | Use a concrete payload type. |
| `Option` / `Result` patterns (`case Some(x):`) | `is_some()` / `is_none()` / `unwrap()` / `unwrap_or()` and `?` (§9.6.2). |
| Empty array literal `[]` | `var xs: [T]` (MK3030). |
| Ownership / lifetime errors reported by default | `markk --strict` enables MK3060-MK3066 (§12.1); without it MKOD reports nothing about pointer lifetimes. |
| Exclusive ranges `..=` | Use inclusive `..` (MK2037). |
| Shadowing in one block | Rename the binding (MK3014). |
| Multi-line infix expressions | Keep on one line, or wrap in `(...)`. |
| `str` parameters in `extern "C"` | Declare `ptr u8`; the call converts. |
| Separate compilation | The MSVC backend compiles one translation unit per module with a cached object per module (see §3, "Incremental module compilation"); there is no `import`-level interface file to edit by hand. |
| Formatter / language server | `markk fmt <file>` normalises formatting; `markk lsp` speaks LSP (diagnostics including semantic checks on unsaved buffers, completion, hover, symbols, formatting, definition, references, rename + prepareRename, signatureHelp, workspace/symbol). |
| Legacy `extern "C": include ... link ...` on native | Use `extern "<dll>":` (both backends) or build with `--backend=msvc`. |
| Deflate-compressed ZIP entries in `std.zip` | `std.zip` reads and writes stored (method 0) and DEFLATE (method 8) entries: `add_text_deflated`, `add_bytes_deflated`, `entry_method`, `set_limits`. |

### 13.2 Frequent mistakes

* **Immutable array mutation.** `let xs = [1]; xs.push(2)` -> MK3005. Use
  `var xs = [1]`.
* **Using `print` for non-`i32`.** `print` takes `i32`. Use `print_i64`,
  `print_f32`, `print_f64`, or `print_line` (which accepts a string).
* **Missing import.** `print_line` needs `import std.io`; `fs.*` needs
  `import std.fs`; etc. Calling an unseen function reports MK3003.
* **Comparing non-bool in a condition.** `if count:` -> MK3007. Write
  `if count != 0:`.
* **`%` on floats.** Rejected (MK3017); use integer operands or a math helper.
* **Semicolons.** `let x = 1;` at statement level is a parse error; remove it.
  Semicolons are only valid in `for var i = 0; i < n; i += 1:`.
* **Literal braces in interpolated HTML/JSON.** `{` / `}` start an
  interpolation; write `{{` / `}}` for literal braces (`"{{ \"a\": {v} }}"`),
  or concatenate, as `examples\web_dashboard.mkod` does.
* **`break` inside `match`.** Invalid (not a loop). Use `return` or a flag.
* **`new T(...)`.** Unsupported (MK3031). Use `new T{field = value}`.
* **Forgetting to `free`/`close`.** `Json`, `Db`, `Canvas`, `HttpRequest`,
  `TcpStream`, mutexes and atomics need explicit release.
* **Passing an array to mutate it.** Array parameters are const references;
  return a new array or accept `ref [T]` / `ptr T` when mutation is required.
* **Assuming `class` is a reference type.** It is a struct value type in 1.0.x.
* **Interpolating a struct or array.** MK3024 - only numbers, bool, char and
  str; print members individually.

### 13.3 Idiomatic patterns

```mkod
// Iterate with an index when you need both position and value.
var i = 0
while i < xs.len():
    print_line("item {i} = {xs[i]}")
    i += 1

// Accumulate a result through a var.
var total = 0
for value in xs:
    total += value

// Build a string with interpolation and concatenation.
var report = "results:"
for name in names:
    report = report + " " + name

// Build a string with std.sb instead of repeated concatenation.
import std.sb
var builder = sb.StringBuilder.create()
for i in 0..9:
    builder.append("item {i}\n")
let report = builder.to_str()
builder.free()

// Early return keeps functions flat.
fn first_negative(values: [i32]) -> i32:
    for v in values:
        if v < 0:
            return v
    return 0
```

## 14. Standard library

The shipped standard library contains 56 modules under `std\`. Each is imported
with `import std.<name>` (optionally `as <alias>`). All signatures below are
public (`pub`) and are the complete module API.

| Module | Purpose |
| --- | --- |
| `std.core` | small numeric predicates and helpers |
| `std.io` | console input/output |
| `std.math` | constants and math functions |
| `std.fs` | files, directories, paths on disk |
| `std.file` | streaming file handles: read/write a file in parts (1.0.5) |
| `std.path` | string path manipulation |
| `std.env` | environment variables |
| `std.args` | command-line arguments |
| `std.system` | Windows system information, clipboard, message box (kept for compatibility; new code uses `std.clipboard` and `std.dialog`) |
| `std.time` | clocks, dates, formatting, sleeping |
| `std.log` | timestamped file/console logger |
| `std.hash` | SHA-256, MD5, CRC-32 (kept for compatibility; `std.crypto` has the wider, recommended digest/HMAC/PBKDF2 API) |
| `std.thread` | OS threads and atomics |
| `std.sync` | mutexes and condition variables |
| `std.json` | JSON parsing, building, writing |
| `std.ini` | INI configuration files |
| `std.compress` | MSZIP, DEFLATE/zlib/gzip (1.0.2), Base64, hex |
| `std.db` | embedded key/value database |
| `std.media` | WAV playback and system sounds |
| `std.net` | TCP/UDP sockets, DNS |
| `std.browser` | WebView2/Edge discovery, chromeless Edge windows |
| `std.webview` | web UI in a WebView2 window of its own: any site, page scripts, F12, profile folder, events (1.0.6) |
| `std.http` | HTTP/1.1 server, WinHTTP client, URL/query helpers |
| `std.gui` | Win32 GUI: windows, controls, menus, dialogs |
| `std.graphics` | software ARGB canvas, images, GPU backends |
| `std.gfx3d` | 3D graphics: one API over Direct3D 11, Direct3D 12, Vulkan and OpenGL, discrete GPU preferred, the graphics stage - shadows, skybox, skinning, HDR post - plus PBR lighting, culling, batching and particles (1.0.7, §14.x, §14.ab, §14.ai) |
| `std.imgui` | Dear ImGui user interface on a `std.gfx3d` device, on all four backends and on top of the post chain (1.0.7, §14.47) |
| `std.assets` | game assets: glTF 2.0 models (cgltf), PNG/JPEG images (stb_image), animation `Player`, asynchronous loading (1.0.7, §14.aa) |
| `std.audio` | audio engine: WAV/FLAC/MP3/OGG, mixing, 3D sound (miniaudio, 1.0.7, §14.ac) |
| `std.physics` | rigid-body physics on Jolt: boxes, spheres, capsules, convex hulls, triangle meshes, rotations, joints, triggers, raycasts, character controller (1.0.7, §14.ad) |
| `std.engine` | the game layer over gfx3d, physics and devices: `Transform`, `Scene` with hierarchy, components, prefabs and JSON save/load, `Camera`, `InputMap` (keys, mouse, gamepad sticks/triggers/rumble), `FixedStep` (1.0.7, §14.ae) |
| `std.multiplayer` | multiplayer on ENet: server/client hosts, reliable and unreliable channels, packet validation, object replication, interpolation, prediction, RPCs, LAN lobby (1.0.7, §14.af) |
| `std.editor` | the document behind the MKOD editor: selection, transforms, components, parenting, deleting, glTF import, play mode on `std.physics`, save/load, prefab export (1.0.7, §14.ag) |
| `std.app` | desktop-app framework on WebView2: commands, events, permissions, settings, resources (1.0.7, §14.y) |
| `std.tray` | tray icon and menu, autostart, single-instance lock, notifications (1.0.7, §14.z) |
| `std.sb` | amortised O(1) StringBuilder |
| `std.strings` | parsing, formatting, padding and UTF-8 helpers |
| `std.collections` | typed maps, sets, stacks, queues and array algorithms |
| `std.random` | deterministic PRNG and BCrypt secure random |
| `std.datetime` | calendar date/time, ISO 8601 and date arithmetic |
| `std.test` | assertions, counters and test report |
| `std.process` | child processes (run, capture, start) |
| `std.term` | ANSI/VT styles, 24-bit/256 colours, cursor movement, terminal size |
| `std.uuid` | UUID v4/v7 generation, parse/format/validate |
| `std.url` | URL percent-encoding, Query parsing/building, Url splitter |
| `std.csv` | RFC 4180 CSV parser/formatter for `[[str]]` |
| `std.crypto` | SHA-1/256/512, HMAC, PBKDF2, constant-time compare |
| `std.encoding` | Base64/Base64URL/hex, UTF-8↔UTF-16, CP1251 |
| `std.xml` | XML DOM parser (`XmlDoc`) and escaping helpers |
| `std.regex` | own non-recursive regex engine (1.0.2): match/find/split/replace, `Regex` type, step limit |
| `std.zip` | ZIP archive writer/reader/extractor (stored and deflated entries) |
| `std.dialog` | native message boxes and file/folder pickers |
| `std.clipboard` | Windows clipboard text access |
| `std.registry` | Windows registry read/write/delete/list |
| `std.websocket` | WebSocket client and server (RFC 6455) for ws:// and wss:// (server since 1.0.3) |
| `std.devices` | XInput gamepads (1.0.4): connect state, sticks/triggers/buttons, rumble, battery |

### 14.1 `std.core`

```mkod
pub fn is_even(value: i32) -> bool
pub fn is_odd(value: i32) -> bool
pub fn clamp(value: i32, low: i32, high: i32) -> i32
pub fn lerp(a: i32, b: i32, t: i32) -> i32      // t is a percentage (0..100)
```

### 14.2 `std.io`

```mkod
pub fn print(value: i32) -> void               // prints i32 + newline
pub fn print_i64(value: i64) -> void           // prints i64 + newline
pub fn print_f32(value: f32) -> void           // prints f32 + newline
pub fn print_f64(value: f64) -> void           // prints f64 + newline
pub fn print_line(text: ptr u8) -> void        // prints a string + newline
pub fn print_line() -> void                    // empty line (1.0.5)
pub fn print_line(value: i32) -> void          // 1.0.5 overloads:
pub fn print_line(value: i64) -> void          //   i32, i64, f32, f64, bool, char
pub fn print_line(value: f32) -> void
pub fn print_line(value: f64) -> void
pub fn print_line(value: bool) -> void         // prints true / false
pub fn print_line(value: char) -> void         // prints the UTF-8 character
pub fn write(text: ptr u8) -> void             // prints a string, no newline
```

`print_line` / `write` accept a `str` argument through the implicit `str ->
ptr u8` conversion (`.c_str()`). `print_line` is overloaded (MKOD 1.0.5): the
compiler picks the overload by the argument type, so `print_line(42)`,
`print_line(3.5)`, `print_line(true)` and `print_line('A')` all work without a
manual conversion.

Console and keyboard input (MKOD 1.0.4):

```mkod
pub fn read_line() -> str                 // one line, "" at end of input
pub fn input(prompt: str) -> str          // write(prompt) + read_line()
pub fn input_closed() -> bool             // stdin reached end of input
pub fn try_read_i32(out: ptr i32) -> bool // whole line as i32; false keeps `out`
pub fn try_read_i64(out: ptr i64) -> bool
pub fn try_read_f64(out: ptr f64) -> bool
pub fn read_password(prompt: str) -> str  // no echo on a real console
pub fn ask_yes_no(prompt: str) -> bool    // y/yes/да/d and n/no/нет/н
pub fn flush() -> void                    // flush pending output
```

Output is flushed before every read. On a real console a line is read with
`ReadConsoleW`, so Cyrillic and any other Unicode text typed in the console
arrives as UTF-8; with redirected stdin (a file, a pipe) the byte stream is
used, so a Windows-1251 file works too. End of input never blocks:
`read_line()` returns `""` and `input_closed()` becomes true.

```mkod
let name = io.input("Name: ")
var age: i32 = 0
if io.try_read_i32(&age):
    io.print_line("{name}: {age}")
```

### 14.3 `std.math`

```mkod
pub const PI: f64 = 3.141592653589793
pub const E: f64  = 2.718281828459045
pub const TAU: f64 = 6.283185307179586        // 1.0.5

pub fn abs(value: i32) -> i32
pub fn min(a: i32, b: i32) -> i32
pub fn max(a: i32, b: i32) -> i32
pub fn sign(value: i32) -> i32                 // -1, 0 or 1

// MKOD 1.0.5 overloads: i64 and f64
pub fn abs(value: i64) -> i64
pub fn abs(value: f64) -> f64
pub fn min(a: i64, b: i64) -> i64
pub fn max(a: i64, b: i64) -> i64
pub fn min(a: f64, b: f64) -> f64
pub fn max(a: f64, b: f64) -> f64

// MKOD 1.0.5: trigonometry (radians), powers, logarithms, rounding.
// Implemented in the runtime (rt_math.cpp), so both backends support them.
pub fn sin(x: f64) -> f64
pub fn cos(x: f64) -> f64
pub fn tan(x: f64) -> f64
pub fn asin(x: f64) -> f64
pub fn acos(x: f64) -> f64
pub fn atan(x: f64) -> f64
pub fn atan2(y: f64, x: f64) -> f64
pub fn sinh(x: f64) -> f64
pub fn cosh(x: f64) -> f64
pub fn tanh(x: f64) -> f64
pub fn deg2rad(degrees: f64) -> f64
pub fn rad2deg(radians: f64) -> f64
pub fn sqrt(x: f64) -> f64
pub fn cbrt(x: f64) -> f64
pub fn pow(base: f64, exponent: f64) -> f64
pub fn exp(x: f64) -> f64
pub fn log(x: f64) -> f64                      // natural logarithm
pub fn log2(x: f64) -> f64
pub fn log10(x: f64) -> f64
pub fn hypot(x: f64, y: f64) -> f64
pub fn floor(x: f64) -> f64
pub fn ceil(x: f64) -> f64
pub fn round(x: f64) -> f64                    // halves away from zero
pub fn trunc(x: f64) -> f64
pub fn fmod(x: f64, y: f64) -> f64
pub fn is_nan(x: f64) -> bool
pub fn is_inf(x: f64) -> bool
```

### 14.4 `std.fs`

Files and directories. Paths are `str` (UTF-8), converted to UTF-16 internally.

```mkod
pub fn exists(path: str) -> bool
pub fn is_file(path: str) -> bool
pub fn is_dir(path: str) -> bool
pub fn size(path: str) -> i64                  // bytes, or -1
pub fn mtime_ms(path: str) -> i64              // Unix ms, or -1
pub fn read_text(path: str) -> str             // "" on failure
pub fn try_read_text(path: str, out: ptr str) -> bool
pub fn read_bytes(path: str) -> [u8]
pub fn write_text(path: str, text: str) -> bool
pub fn append_text(path: str, text: str) -> bool
pub fn write_bytes(path: str, data: [u8]) -> bool
pub fn remove(path: str) -> bool
pub fn rename(from_path: str, to_path: str) -> bool
pub fn copy(from_path: str, to_path: str) -> bool        // keeps existing target
pub fn copy_over(from_path: str, to_path: str) -> bool   // overwrites
pub fn mkdir(path: str) -> bool                // creates parents
pub fn remove_tree(path: str) -> bool          // removes a directory tree
pub fn list(dir: str) -> [str]                 // names in a directory
pub fn find(dir: str, pattern: str) -> [str]   // recursive glob
pub fn cwd() -> str
pub fn set_cwd(path: str) -> bool
pub fn temp_dir() -> str
pub fn exe_path() -> str
pub fn absolute(path: str) -> str
// MKOD 1.0.3
pub fn copy_tree(from_path: str, to_path: str) -> bool   // recursive copy, overwrites
pub fn temp_file(prefix: str) -> str                     // new unique temp file ("" on failure)
pub fn temp_folder(prefix: str) -> str                   // new unique temp folder ("" on failure)
pub fn read_text_limited(path: str, max_bytes: i64) -> str       // "" when over the limit
pub fn try_read_text_limited(path: str, max_bytes: i64, out: ptr str) -> bool
pub fn read_bytes_limited(path: str, max_bytes: i64) -> [u8]
pub fn walk(dir: str) -> [str]                           // recursive, relative paths
pub fn walk_dirs(dir: str) -> [str]                      // directories only
pub fn walk_files(dir: str) -> [str]                     // files only
```

### 14.5 `std.path`

Pure string path manipulation.

```mkod
pub fn join(left: str, right: str) -> str
pub fn parent(path: str) -> str
pub fn file_name(path: str) -> str
pub fn file_stem(path: str) -> str
pub fn extension(path: str) -> str                     // without the leading dot
pub fn has_extension(path: str, extension_without_dot: str) -> bool
```

```mkod
import std.fs as fs
import std.path as path

let file = path.join(fs.temp_dir(), "report.txt")
fs.write_text(file, "hello")
print_line("wrote {file}")
```

### 14.6 `std.env`

```mkod
pub fn get(name: str) -> str                   // "" when unset
pub fn has(name: str) -> bool
pub fn set(name: str, value: str) -> bool
pub fn unset(name: str) -> bool
pub fn error_text(code: i64) -> str            // Windows error code -> message
```

### 14.7 `std.args`

`all()` includes the executable path (index 0); `user_args()` excludes it.

```mkod
pub fn count() -> i32                          // includes the executable
pub fn at(index: i32) -> str
pub fn all() -> [str]
pub fn user_args() -> [str]
pub fn has_flag(flag: str) -> bool
pub fn option(name: str) -> str                // --name value / --name=value, or ""
pub fn positional() -> [str]                   // non-flag arguments
```

### 14.8 `std.system`

Windows system information and simple UI. The clipboard and message box helpers
are kept for compatibility; new programs should use `std.clipboard` and
`std.dialog`, which expose the same Win32 features with a wider API.

```mkod
pub fn os_name() -> str
pub fn os_build() -> i32
pub fn computer_name() -> str
pub fn user_name() -> str
pub fn processor_name() -> str
pub fn cpu_count() -> i32
pub fn page_size() -> i32
pub fn memory_total() -> i64                   // bytes
pub fn memory_available() -> i64
pub fn uptime_ms() -> i64
pub fn screen_width() -> i32
pub fn screen_height() -> i32
pub fn is_wow64() -> bool
pub fn cpu_arch() -> str
pub fn clipboard_get() -> str
pub fn clipboard_set(text: str) -> bool
pub fn message_box(title: str, text: str) -> bool
pub fn notify(title: str, text: str) -> bool   // balloon tip (1.0.4)
pub fn summary() -> str                        // multi-line report
```

### 14.9 `std.time`

```mkod
pub fn now_ms() -> i64                         // Unix ms (UTC)
pub fn now_s() -> i64
pub fn ticks_ms() -> i64                       // monotonic
pub fn ticks_us() -> i64
pub fn sleep_ms(milliseconds: i32) -> void
pub fn year(unix_ms: i64) -> i32
pub fn month(unix_ms: i64) -> i32
pub fn day(unix_ms: i64) -> i32
pub fn hour(unix_ms: i64) -> i32
pub fn minute(unix_ms: i64) -> i32
pub fn second(unix_ms: i64) -> i32
pub fn millisecond(unix_ms: i64) -> i32
pub fn weekday(unix_ms: i64) -> i32
pub fn day_of_year(unix_ms: i64) -> i32
pub fn make_ms(y: i32, mo: i32, d: i32, h: i32, mi: i32, s: i32) -> i64
pub fn format(unix_ms: i64, pattern: str) -> str       // strftime, local time
pub fn format_iso(unix_ms: i64) -> str                 // 2026-12-15T09:30:00.123Z
pub fn now_text() -> str                               // "%Y-%m-%d %H:%M:%S"
pub fn today() -> str
pub fn pad2(value: i32) -> str
pub fn date_text(unix_ms: i64) -> str                  // dd.mm.yyyy
pub fn time_text(unix_ms: i64) -> str                  // HH:MM:SS
pub fn elapsed_ms(start_ticks: i64) -> i64
```

### 14.10 `std.log`

```mkod
pub struct Logger:
    path: str
    echo: bool

    pub fn create(path: str) -> Logger
    pub fn create_echo(path: str) -> Logger     // also mirrors to the console
    pub fn info(self, message: str) -> void      // "<time> INFO  <message>"
    pub fn warn(self, message: str) -> void
    pub fn error(self, message: str) -> void
    pub fn clear(self) -> bool
```

### 14.11 `std.hash`

Compact digest helpers kept for compatibility; `std.crypto` (section 14.35)
provides the wider and recommended API (SHA-1/256/512, HMAC, PBKDF2).

```mkod
pub fn sha256(text: str) -> str                // lowercase hex (64 chars)
pub fn md5(text: str) -> str
pub fn file_sha256(path: str) -> str
pub fn crc32(text: str) -> i32
pub fn crc32_len(text: str, length: i64) -> i32     // binary safe
pub fn crc32_bytes(data: [u8]) -> i32
```

### 14.12 `std.thread`

A thread entry point has type `fn(argument: ptr) -> i32`.

```mkod
pub struct Thread:
    handle: ptr

    pub fn spawn(entry: fn(argument: ptr) -> i32, argument: ptr) -> Thread
    pub fn join(self) -> i32                   // returns the thread's exit code
    pub fn detach(self) -> void
    pub fn valid(self) -> bool

pub fn available() -> i32                      // logical processors
pub fn current_id() -> i64
pub fn yield() -> void
pub fn sleep_ms(milliseconds: i32) -> void

pub struct Atomic:
    handle: ptr

    pub fn create(initial: i64) -> Atomic
    pub fn add(self, delta: i64) -> i64
    pub fn load(self) -> i64
    pub fn store(self, value: i64) -> void
    pub fn compare_exchange(self, expected: i64, value: i64) -> bool
    pub fn free(self) -> void
```

```mkod
import std.thread as thread

fn worker(argument: ptr) -> i32:
    thread.sleep_ms(10)
    return 7

fn main() -> i32:
    let t = thread.Thread.spawn(worker, null)
    let code = t.join()
    print(code)
    return 0
```

### 14.13 `std.sync`

```mkod
pub struct Mutex:
    handle: ptr

    pub fn create() -> Mutex
    pub fn lock(self) -> bool
    pub fn try_lock(self) -> bool
    pub fn unlock(self) -> void
    pub fn free(self) -> void

pub struct CondVar:
    handle: ptr

    pub fn create() -> CondVar
    pub fn wait(self, mutex: Mutex) -> void        // caller must hold mutex
    pub fn wait_for(self, mutex: Mutex, milliseconds: i32) -> bool
    pub fn signal(self) -> void
    pub fn broadcast(self) -> void
    pub fn free(self) -> void
```

### 14.14 `std.json`

A `Json` value wraps a runtime document handle. Children returned by `get`,
`at` and `path` are owned by the root document; call `free()` once on the root.

```mkod
pub struct Json:
    handle: ptr

    pub fn parse(text: str) -> Json
    pub fn object() -> Json
    pub fn array() -> Json
    pub fn valid(self) -> bool
    pub fn kind(self) -> i32                    // 0 null,1 bool,2 number,3 string,4 array,5 object
    pub fn kind_name(self) -> str
    pub fn as_str(self) -> str
    pub fn as_f64(self) -> f64
    pub fn as_i32(self) -> i32
    pub fn as_i64(self) -> i64
    pub fn as_bool(self) -> bool
    pub fn count(self) -> i32                   // elements or members
    pub fn at(self, index: i32) -> Json
    pub fn key_at(self, index: i32) -> str
    pub fn get(self, key: str) -> Json
    pub fn path(self, path: str) -> Json         // "user.roles[0].name"
    pub fn has(self, key: str) -> bool
    pub fn get_str(self, key: str) -> str
    pub fn get_i32(self, key: str) -> i32
    pub fn get_f64(self, key: str) -> f64
    pub fn get_bool(self, key: str) -> bool
    pub fn to_text(self) -> str                  // compact JSON
    pub fn to_pretty(self) -> str
    pub fn to_pretty_width(self, indent: i32) -> str          // MKOD 1.0.3, custom indent
    pub fn to_ascii(self) -> str                              // MKOD 1.0.3, \uXXXX escapes
    pub fn to_pretty_ascii(self, indent: i32) -> str          // MKOD 1.0.3
    pub fn keys(self) -> [str]                                // MKOD 1.0.3, object keys
    pub fn set_str_at(self, index: i32, value: str) -> bool   // MKOD 1.0.3
    pub fn remove(self, key: str) -> bool                     // MKOD 1.0.3
    pub fn remove_at(self, index: i32) -> bool                // MKOD 1.0.3
    pub fn set_str(self, key: str, value: str) -> bool
    pub fn set_num(self, key: str, value: f64) -> bool
    pub fn set_int(self, key: str, value: i64) -> bool
    pub fn set_bool(self, key: str, value: bool) -> bool
    pub fn set_null(self, key: str) -> bool
    pub fn set_object(self, key: str) -> Json
    pub fn set_array(self, key: str) -> Json
    pub fn push_object(self) -> Json
    pub fn push_array(self) -> Json
    pub fn push_str(self, value: str) -> bool
    pub fn push_num(self, value: f64) -> bool
    pub fn push_bool(self, value: bool) -> bool
    pub fn free(self) -> void

// MKOD 1.0.3 module-level accessors for the last parse error
pub fn last_error() -> str                   // e.g. "expected value at offset 6"
pub fn error_pos() -> i32                    // byte offset of the last error, or -1
pub fn parse_error(text: str) -> str         // "" when valid, else last_error()
```

```mkod
import std.json as json

var doc = json.Json.object()
doc.set_str("name", "demo")
doc.set_int("port", 8080)
let text = doc.to_text()
doc.free()

let parsed = json.Json.parse(text)
if parsed.valid():
    print_line(parsed.get_str("name"))
parsed.free()
```

### 14.15 `std.ini`

Classic `[section]` / `key = value` format with `;` and `#` comments. The
global section (keys before the first header) is named `""`.

```mkod
pub struct Ini:
    sections: [str]
    keys: [str]
    values: [str]

    pub fn parse(text: str) -> Ini
    pub fn empty() -> Ini
    pub fn get(self, section: str, key: str) -> str
    pub fn get_or(self, section: str, key: str, fallback: str) -> str
    pub fn get_i32(self, section: str, key: str, fallback: i32) -> i32
    pub fn has(self, section: str, key: str) -> bool
    pub fn set(self, section: str, key: str, value: str) -> void
    pub fn remove(self, section: str, key: str) -> bool
    pub fn count(self) -> i32
    pub fn to_text(self) -> str
    pub fn save(self, path: str) -> bool
    pub fn load(path: str) -> Ini
```

### 14.16 `std.compress`

MSZIP (Windows Compression API) plus Base64/hex, and — since MKOD 1.0.3 — the
runtime's own DEFLATE (RFC 1951), zlib (RFC 1950) and gzip (RFC 1952). `pack`
returns Base64 text; `pack_bytes` returns raw compressed bytes (as a `str`).
Payloads are carried in `str` (byte-exact, may contain NULs); the decoders
return `""` when the data is invalid or when the result would exceed
`max_output` (0 means the 64 MiB default).

```mkod
pub fn pack(text: str) -> str                  // compressed, Base64 encoded
pub fn unpack(text: str) -> str                // "" when invalid
pub fn pack_bytes(data: [u8]) -> str           // raw compressed bytes
pub fn unpack_bytes(data: str) -> str
pub fn encode_base64(text: str) -> str
pub fn decode_base64(text: str) -> str
pub fn encode_hex(text: str) -> str
pub fn decode_hex(text: str) -> str
pub fn base64_of_bytes(data: [u8]) -> str

// MKOD 1.0.3: raw DEFLATE, zlib and gzip
pub fn deflate_raw(text: str) -> str
pub fn inflate_raw(data: str, max_output: i64) -> str
pub fn zlib_compress(text: str) -> str
pub fn zlib_decompress(data: str, max_output: i64) -> str
pub fn gzip_compress(text: str) -> str
pub fn gzip_decompress(data: str, max_output: i64) -> str
pub fn inflate_raw_default(data: str) -> str        // 64 MiB limit
pub fn zlib_decompress_default(data: str) -> str
pub fn gzip_decompress_default(data: str) -> str
```

The encoder is a greedy LZ77 matcher emitting fixed Huffman codes; the decoder
understands stored, fixed and dynamic blocks. `gzip_compress` writes a
deterministic header (mtime 0, OS 255) so output is reproducible. The zlib
trailer is the big-endian Adler-32 of the uncompressed data and the gzip
trailer is CRC-32 + ISIZE; both are verified on decode.

### 14.17 `std.db`

Embedded append-only key/value store with tombstones, compaction and
persistence. Keys and values are arbitrary UTF-8 (Base64-framed internally).

```mkod
pub struct Db:
    path: str
    key_list: [str]
    value_list: [str]

    pub fn open(path: str) -> Db
    pub fn put(self, key: str, value: str) -> bool
    pub fn get(self, key: str) -> str              // "" when absent
    pub fn get_or(self, key: str, fallback: str) -> str
    pub fn has(self, key: str) -> bool
    pub fn remove(self, key: str) -> bool
    pub fn count(self) -> i32
    pub fn keys(self) -> [str]
    pub fn values(self) -> [str]
    pub fn flush(self) -> bool                     // compact the log
    pub fn clear(self) -> bool
    pub fn close(self) -> void
```

### 14.18 `std.media`

Asynchronous WAV playback (winmm) and system sounds.

```mkod
pub fn play(path: str) -> bool
pub fn play_loop(path: str) -> bool
pub fn stop() -> void
pub fn beep() -> bool
pub fn beep_info() -> bool
pub fn beep_warning() -> bool
pub fn beep_error() -> bool
pub fn wav_duration_ms(path: str) -> i64        // -1 when unreadable
```

### 14.19 `std.net`

TCP and UDP sockets (Winsock) and DNS resolution.

```mkod
pub struct TcpStream:
    handle: ptr

    pub fn connect(host: str, port: i32, timeout_ms: i32) -> TcpStream
    pub fn valid(self) -> bool
    pub fn send(self, text: str) -> bool
    pub fn send_bytes(self, data: [u8]) -> bool
    pub fn recv(self, max_bytes: i32, timeout_ms: i32) -> str
    pub fn recv_all(self, timeout_ms: i32) -> str
    pub fn local_port(self) -> i32
    pub fn set_timeout(self, milliseconds: i32) -> bool
    pub fn set_nodelay(self, enable: bool) -> bool
    pub fn close(self) -> void

pub struct TcpListener:
    handle: ptr

    pub fn bind(address: str, port: i32) -> TcpListener
    pub fn valid(self) -> bool
    pub fn accept(self, timeout_ms: i32) -> TcpStream   // < 0 waits forever
    pub fn port(self) -> i32
    pub fn close(self) -> void

pub struct UdpSocket:
    handle: ptr

    pub fn bind(address: str, port: i32) -> UdpSocket
    pub fn port(self) -> i32
    pub fn send_to(self, host: str, port: i32, text: str) -> bool
    pub fn recv_from(self, out_host: ptr str, out_port: ptr i32, timeout_ms: i32) -> str
    pub fn close(self) -> void

pub fn init() -> bool
pub fn resolve(host: str) -> [str]
```

### 14.20 `std.browser`

WebView2/Edge discovery and chromeless Edge windows (`msedge.exe --app=<url>`).

```mkod
pub fn webview2_installed() -> bool
pub fn webview2_version() -> str               // "" when absent
pub fn edge_path() -> str                      // full msedge.exe path, or ""
pub fn edge_available() -> bool
pub fn open_external(url: str) -> bool         // default handler
pub fn is_web_url(url: str) -> bool            // http:// or https:// (1.0.4)
pub fn open_url(url: str) -> bool              // default browser, web URLs only (1.0.4)

pub struct Browser:
    handle: ptr

    pub fn launch(url: str, width: i32, height: i32) -> Browser
    pub fn launch_url(url: str) -> Browser       // 1024 x 768
    pub fn valid(self) -> bool
    pub fn running(self) -> bool
    pub fn wait(self, milliseconds: i32) -> bool
    pub fn close(self) -> void

pub fn report() -> str                         // diagnostics text
```

### 14.21 `std.http`

Real HTTP/1.1 server on Winsock and an HTTPS-capable WinHTTP client. Links
`winhttp` and `ws2_32`.

```mkod
pub struct HttpRequest:
    handle: ptr

    pub fn method(self) -> str
    pub fn path(self) -> str
    pub fn query(self) -> str
    pub fn body(self) -> str
    pub fn header(self, name: str) -> str
    pub fn header_count(self) -> i32
    pub fn header_name(self, index: i32) -> str
    pub fn header_value(self, index: i32) -> str
    pub fn headers_text(self) -> str                   // MKOD 1.0.3, all request headers
    pub fn respond(self, status: i32, content_type: str, body: str) -> bool
    pub fn respond_text(self, status: i32, body: str) -> bool
    pub fn respond_json(self, status: i32, body: str) -> bool
    pub fn respond_html(self, status: i32, body: str) -> bool
    pub fn free(self) -> void

pub struct HttpServer:
    handle: ptr

    pub fn create(address: str, port: i32) -> HttpServer   // "" -> 127.0.0.1, 0 -> any port
    pub fn valid(self) -> bool
    pub fn port(self) -> i32
    pub fn accept(self, timeout_ms: i32) -> HttpRequest    // null handle on timeout
    pub fn close(self) -> void

pub struct HttpResponse:
    status: i32
    body: str
    headers: [str]
    error: str

    pub fn ok(self) -> bool                    // 200..299
    pub fn header(self, name: str) -> str
    pub fn header_count(self) -> i32           // MKOD 1.0.3
    pub fn header_line(self, index: i32) -> str  // MKOD 1.0.3, "Name: value"
    pub fn headers_text(self) -> str           // MKOD 1.0.3, all headers CRLF separated
    pub fn text(self) -> str

pub fn request(method: str, url: str, headers: str, body: str, timeout_ms: i32) -> HttpResponse
pub fn request_ex(method: str, url: str, headers: str, body: str, timeout_ms: i32,
                  max_body: i64) -> HttpResponse           // MKOD 1.0.3, body size limit
pub fn request_full(method: str, url: str, headers: str, body: str, timeout_ms: i32,
                    max_body: i64, follow_redirects: bool) -> HttpResponse  // MKOD 1.0.3
pub fn download(url: str, path: str, timeout_ms: i32) -> HttpResponse   // MKOD 1.0.3, stream to file
pub fn download_request(method: str, url: str, headers: str, body: str, path: str,
                        timeout_ms: i32) -> HttpResponse   // MKOD 1.0.3
pub fn get(url: str) -> HttpResponse
pub fn post(url: str, content_type: str, body: str) -> HttpResponse
pub fn post_json(url: str, body: str) -> HttpResponse
pub fn put_json(url: str, body: str) -> HttpResponse
pub fn del(url: str) -> HttpResponse
pub fn serve_file(req: HttpRequest, root: str, request_path: str) -> bool
pub fn mime_type(file_path: str) -> str
pub fn url_encode(text: str) -> str
pub fn url_decode(text: str) -> str

pub struct Url:
    scheme: str
    host: str
    port: i32
    path: str
    query: str

pub fn parse_url(url: str) -> Url

pub struct Query:
    keys: [str]
    values: [str]

    pub fn parse(text: str) -> Query           // "a=1&b=2"
    pub fn get(self, name: str) -> str
    pub fn count(self) -> i32
```

A minimal server loop (see section 16.4 for a complete example):

```mkod
let server = http.HttpServer.create("127.0.0.1", 8080)
if !server.valid():
    return 1
while true:
    let req = server.accept(5000)
    if req.handle == null:
        continue
    req.respond_json(200, "{{ \"status\": \"ok\" }}")
    req.free()
```

> A single `{` in any string literal starts interpolation. To embed literal
> braces in a string that has **no** real interpolation, double them (`{{` and
> `}}`); the lexer collapses them to one brace. Do not mix doubled braces with
> `{expr}` interpolation in the same string (see 4.6). When building JSON,
> prefer `std.json` and `to_text()` rather than hand-written brace strings.

### 14.22 `std.gui`

Win32 + comctl32 + comdlg32 GUI. A window receives one event callback:

```mkod
fn(window: ptr, event: i32, a: i64, b: i64) -> i32
```

`a` / `b` carry the payload: control id, key code, packed mouse coordinates,
and so on.

Event constants (exposed by `std.gui`):

| Constant | Value | Constant | Value |
| --- | --- | --- | --- |
| `EVENT_CLICK` | 1 | `EVENT_MENU` | 8 |
| `EVENT_KEY` | 2 | `EVENT_SELECT` | 9 |
| `EVENT_MOUSE` | 3 | `EVENT_CHECK` | 10 |
| `EVENT_RESIZE` | 4 | `EVENT_TEXT_CHANGE` | 11 |
| `EVENT_CLOSE` | 5 | `EVENT_MOVE` | 12 |
| `EVENT_TIMER` | 6 | `EVENT_FOCUS` | 7 |

```mkod
pub fn init() -> void
pub fn message(title: str, text: str) -> bool

pub struct Window:
    handle: ptr

    pub fn create(title: str, width: i32, height: i32) -> Window
    pub fn create_visible(title: str, width: i32, height: i32) -> Window
    pub fn valid(self) -> bool
    pub fn on_event(self, handler: fn(window: ptr, event: i32, a: i64, b: i64) -> i32) -> void
    pub fn show(self) -> void
    pub fn hide(self) -> void
    pub fn set_title(self, title: str) -> void
    pub fn title(self) -> str
    pub fn resize(self, width: i32, height: i32) -> void
    pub fn move(self, x: i32, y: i32) -> void
    pub fn width(self) -> i32
    pub fn height(self) -> i32
    pub fn visible(self) -> bool
    pub fn closed(self) -> bool
    pub fn pump(self, timeout_ms: i32) -> i32
    pub fn close(self) -> void
    pub fn free(self) -> void
    pub fn set_timer(self, id: i32, milliseconds: i32) -> void
    pub fn kill_timer(self, id: i32) -> void

    pub fn button(self, text: str, x: i32, y: i32, w: i32, h: i32) -> i32
    pub fn label(self, text: str, x: i32, y: i32, w: i32, h: i32) -> i32
    pub fn textbox(self, text: str, x: i32, y: i32, w: i32, h: i32) -> i32
    pub fn checkbox(self, text: str, checked: bool, x: i32, y: i32, w: i32, h: i32) -> i32
    pub fn radio(self, text: str, checked: bool, x: i32, y: i32, w: i32, h: i32) -> i32
    pub fn combo(self, x: i32, y: i32, w: i32, h: i32) -> i32
    pub fn listbox(self, x: i32, y: i32, w: i32, h: i32) -> i32
    pub fn progress(self, x: i32, y: i32, w: i32, h: i32) -> i32
    pub fn panel(self, x: i32, y: i32, w: i32, h: i32) -> i32

    pub fn set_text(self, id: i32, text: str) -> void
    pub fn text_of(self, id: i32) -> str
    pub fn set_checked(self, id: i32, checked: bool) -> void
    pub fn checked(self, id: i32) -> bool
    pub fn list_add(self, id: i32, text: str) -> void
    pub fn list_clear(self, id: i32) -> void
    pub fn list_count(self, id: i32) -> i32
    pub fn list_selected(self, id: i32) -> i32
    pub fn combo_add(self, id: i32, text: str) -> void
    pub fn combo_selected(self, id: i32) -> i32
    pub fn progress_set(self, id: i32, value: i32) -> void
    pub fn click(self, id: i32) -> bool

    pub fn menu(self, title: str) -> i32
    pub fn menu_item(self, menu: i32, text: str, id: i32) -> void
    pub fn menu_separator(self, menu: i32) -> void

    pub fn open_file(self, filter: str) -> str
    pub fn save_file(self, filter: str, default_name: str) -> str
```

Event handlers must be top-level functions with the exact callback signature.
`pump(timeout_ms)` runs the Win32 message loop for up to `timeout_ms` and is how
a program stays responsive without blocking forever.

### 14.23 `std.graphics`

A software 32-bit ARGB canvas (memory order B,G,R,A - the Windows DIB layout).
Colours are packed `0xAARRGGBB` in an `i32`; build them with `rgb`/`rgba`.
Images are decoded through Windows Imaging Component (PNG/BMP/JPEG/GIF/TIFF).

```mkod
pub fn rgb(r: i32, g: i32, b: i32) -> i32
pub fn rgba(r: i32, g: i32, b: i32, a: i32) -> i32
pub fn black() -> i32
pub fn white() -> i32
pub fn transparent() -> i32
pub fn red_of(color: i32) -> i32
pub fn green_of(color: i32) -> i32
pub fn blue_of(color: i32) -> i32
pub fn alpha_of(color: i32) -> i32

pub struct Canvas:
    handle: ptr

    pub fn create(width: i32, height: i32) -> Canvas
    pub fn valid(self) -> bool
    pub fn width(self) -> i32
    pub fn height(self) -> i32
    pub fn clear(self, color: i32) -> void
    pub fn set_pixel(self, x: i32, y: i32, color: i32) -> void
    pub fn pixel(self, x: i32, y: i32) -> i32
    pub fn line(self, x0: i32, y0: i32, x1: i32, y1: i32, color: i32) -> void
    pub fn rect(self, x: i32, y: i32, w: i32, h: i32, color: i32) -> void
    pub fn fill_rect(self, x: i32, y: i32, w: i32, h: i32, color: i32) -> void
    pub fn ellipse(self, cx: i32, cy: i32, rx: i32, ry: i32, color: i32) -> void
    pub fn fill_ellipse(self, cx: i32, cy: i32, rx: i32, ry: i32, color: i32) -> void
    pub fn circle(self, cx: i32, cy: i32, radius: i32, color: i32) -> void
    pub fn fill_circle(self, cx: i32, cy: i32, radius: i32, color: i32) -> void
    pub fn triangle(self, x1: i32, y1: i32, x2: i32, y2: i32, x3: i32, y3: i32, color: i32) -> void
    pub fn text(self, x: i32, y: i32, value: str, size: i32, color: i32) -> void
    pub fn draw_canvas(self, x: i32, y: i32, source: Canvas) -> bool
    pub fn save_bmp(self, path: str) -> bool
    pub fn save_png(self, path: str) -> bool
    pub fn present(self, title: str, auto_close_ms: i32) -> bool
    pub fn close(self) -> void

pub fn load(path: str) -> Canvas            // PNG/BMP/JPEG/GIF/TIFF
pub fn save_png(canvas: Canvas, path: str) -> bool
pub fn capture_screen() -> Canvas           // whole screen copy (1.0.4)
pub fn screenshot(path: str) -> bool        // capture_screen + save_png (1.0.4)

// GPU backends (real devices / contexts, not probes)
pub fn d3d11(out_adapter: ptr str) -> bool
pub fn d3d11_render(out_adapter: ptr str, color: i32) -> bool
pub fn d3d12(out_adapter: ptr str) -> bool
pub fn opengl(out_info: ptr str) -> i32     // 1 ok, 2 context without readback, 0 none
pub fn vulkan(out_info: ptr str) -> i32     // 1 instance + device, 0 none
pub fn report() -> str
```

`present(title, auto_close_ms)` opens a real window, blits the canvas and
returns when the window closes (`0` means one second; ESC closes earlier).

### 14.24 `std.sb`

`StringBuilder` builds large strings with amortised O(1) append. The handle is
owned by the value; call `free()` when done (or let the program exit). Prefer it
to `text = text + ...` in loops.

```mkod
pub struct StringBuilder:
    handle: ptr

    pub fn create() -> StringBuilder
    pub fn valid(self) -> bool
    pub fn append(self, text: str) -> void
    pub fn append_char(self, value: char) -> void
    pub fn append_i64(self, value: i64) -> void
    pub fn append_i32(self, value: i32) -> void
    pub fn append_f64(self, value: f64) -> void
    pub fn append_bool(self, value: bool) -> void
    pub fn len(self) -> i64
    pub fn clear(self) -> void
    pub fn to_str(self) -> str
    pub fn free(self) -> void
```

```mkod
import std.sb
var b = sb.StringBuilder.create()
b.append("items:")
for i in 0..4:
    b.append(" [")
    b.append_i64(i as i64)
    b.append("]")
let text = b.to_str()
b.free()
```

### 14.25 `std.strings`

Additional string helpers on top of the built-in `str` methods (which remain
available). Parse functions return `bool` and only write `out` on success.

```mkod
pub fn trim_start(text: str) -> str
pub fn trim_end(text: str) -> str
pub fn pad_left(text: str, width: i32) -> str
pub fn pad_right(text: str, width: i32) -> str
pub fn repeat(text: str, count: i32) -> str
pub fn replace_all(text: str, source: str, target: str) -> str
pub fn split_lines(text: str) -> [str]
pub fn to_upper(text: str) -> str
pub fn to_lower(text: str) -> str
pub fn starts_with(text: str, prefix: str) -> bool
pub fn ends_with(text: str, suffix: str) -> bool
pub fn contains(text: str, needle: str) -> bool

pub fn parse_i64(text: str, out: ptr i64) -> bool
pub fn parse_f64(text: str, out: ptr f64) -> bool
pub fn parse_bool(text: str, out: ptr bool) -> bool   // true/false, 1/0, yes/no

pub fn format_f64(value: f64, digits: i32) -> str      // fixed-point
pub fn to_base(value: i64, base: i32) -> str           // 2, 8, 10, 16
pub fn to_hex(value: i64) -> str
pub fn to_bin(value: i64) -> str
pub fn to_oct(value: i64) -> str
pub fn to_dec(value: i64) -> str

pub fn utf8_len(text: str) -> i32                      // Unicode code points
pub fn is_valid_utf8(text: str) -> bool
pub fn utf8_code_points(text: str) -> [i32]            // invalid bytes -> U+FFFD
// MKOD 1.0.3
pub fn count_occurrences(text: str, needle: str) -> i32
pub fn last_index_of(text: str, needle: str) -> i32
pub fn capitalize(text: str) -> str
pub fn split_whitespace(text: str) -> [str]
pub fn truncate(text: str, max_len: i32) -> str
pub fn ellipsis(text: str, max_len: i32) -> str
pub fn strip_prefix(text: str, prefix: str) -> str
pub fn strip_suffix(text: str, suffix: str) -> str
pub fn pad_left_with(text: str, width: i32, fill: str) -> str
pub fn pad_right_with(text: str, width: i32, fill: str) -> str
pub fn is_digits(text: str) -> bool
pub fn is_blank(text: str) -> bool
```

```mkod
import std.strings
var n: i64 = 0
if parse_i64(" -42 ", &n):
    print_line("parsed={n} hex={to_hex(n)}")
print_line("padded=[{pad_left(\"42\", 5)}] upper={to_upper(\"mkod\")}")
print_line("chars={utf8_len(\"Привет\")} valid={is_valid_utf8(\"Привет\")}")
```



### 14.26 `std.collections`

Typed containers (MKOD 1.0.5 added generic functions, not generic containers)
and non-mutating array algorithms.
Maps preserve insertion order and use linear lookup. `I64Stack`/`StrStack` and
`I64Queue`/`StrQueue` are LIFO/FIFO; empty `pop` returns `0` / `""`.

```mkod
pub struct StrMap:        // keys: [str], values: [str]
    pub fn create() -> StrMap
    pub fn put(self, key: str, value: str) -> void
    pub fn get(self, key: str) -> str
    pub fn get_or(self, key: str, fallback: str) -> str
    pub fn has(self, key: str) -> bool
    pub fn remove(self, key: str) -> bool
    pub fn clear(self) -> void
    pub fn count(self) -> i32
    pub fn key_at(self, index: i32) -> str
    pub fn value_at(self, index: i32) -> str

pub struct StrI64Map:     // keys: [str], values: [i64]  (same API)
pub struct I64Map:        // keys: [i64], values: [i64]  (same API)
pub struct StrSet:        // items: [str]
    pub fn create() -> StrSet
    pub fn add(self, value: str) -> bool
    pub fn has(self, value: str) -> bool
    pub fn remove(self, value: str) -> bool
    pub fn clear(self) -> void
    pub fn count(self) -> i32
    pub fn at(self, index: i32) -> str
pub struct I64Set:        // same API with i64

pub struct I64Stack:      // push, pop, peek, len, empty, clear
pub struct StrStack:      // push, pop, peek, len, empty, clear
pub struct I64Queue:      // push, pop, peek, len, empty, clear
pub struct StrQueue:      // push, pop, peek, len, empty, clear

pub fn sort_i32(values: [i32]) -> [i32]
pub fn sort_i64(values: [i64]) -> [i64]
pub fn sort_f64(values: [f64]) -> [f64]
pub fn sort_str(values: [str]) -> [str]
pub fn reverse_i32(values: [i32]) -> [i32]
pub fn reverse_i64(values: [i64]) -> [i64]
pub fn reverse_f64(values: [f64]) -> [f64]
pub fn reverse_str(values: [str]) -> [str]
pub fn binary_search_i32(values: [i32], target: i32) -> i32
pub fn binary_search_i64(values: [i64], target: i64) -> i32
pub fn binary_search_str(values: [str], target: str) -> i32
pub fn unique_i32(values: [i32]) -> [i32]
pub fn unique_i64(values: [i64]) -> [i64]
pub fn unique_str(values: [str]) -> [str]
pub fn min_i32(values: [i32]) -> i32
pub fn max_i32(values: [i32]) -> i32
pub fn sum_i32(values: [i32]) -> i64
pub fn min_i64(values: [i64]) -> i64
pub fn max_i64(values: [i64]) -> i64
pub fn sum_i64(values: [i64]) -> i64
pub fn min_f64(values: [f64]) -> f64
pub fn max_f64(values: [f64]) -> f64
pub fn sum_f64(values: [f64]) -> f64

// MKOD 1.0.3 additions (sets also have to_array(); StrSet -> [str], I64Set -> [i64])
pub fn merge_str_map(left: StrMap, right: StrMap) -> StrMap
pub fn merge_str_i64_map(left: StrI64Map, right: StrI64Map) -> StrI64Map
pub fn merge_i64_map(left: I64Map, right: I64Map) -> I64Map
pub fn fill_i32(values: [i32], value: i32) -> [i32]
pub fn fill_i64(values: [i64], value: i64) -> [i64]
pub fn fill_str(values: [str], value: str) -> [str]
pub fn index_of_i32(values: [i32], target: i32) -> i32
pub fn index_of_i64(values: [i64], target: i64) -> i32
pub fn index_of_str(values: [str], target: str) -> i32
pub fn contains_i32(values: [i32], target: i32) -> bool
pub fn contains_i64(values: [i64], target: i64) -> bool
pub fn contains_str(values: [str], target: str) -> bool
pub fn concat_i32(left: [i32], right: [i32]) -> [i32]
pub fn concat_i64(left: [i64], right: [i64]) -> [i64]
pub fn concat_str(left: [str], right: [str]) -> [str]
pub fn slice_i32(values: [i32], start: i32, end: i32) -> [i32]
pub fn slice_i64(values: [i64], start: i32, end: i32) -> [i64]
pub fn slice_str(values: [str], start: i32, end: i32) -> [str]
```

```mkod
import std.collections
var m = collections.StrI64Map.create()
m.put("apples", 4)
print_line("apples={m.get(\"apples\")}")
var sorted = collections.sort_i32([5, 1, 3])
let found = collections.binary_search_i32(sorted, 3)
```

### 14.27 `std.random`

Deterministic xorshift64* PRNG (module-level stream after `seed()`, or an
independent `Rng`) and BCrypt-backed secure random bytes. `range(low, high)` is
inclusive; `next_f64()` is in `[0, 1)`.

```mkod
pub struct Rng:
    state: u64

    pub fn create(seed_value: i64) -> Rng
    pub fn next_u64(self) -> u64
    pub fn next_i64(self) -> i64
    pub fn range(self, low: i64, high: i64) -> i64
    pub fn next_f64(self) -> f64

pub fn seed(value: i64) -> void
pub fn next_u64() -> u64
pub fn next_i64() -> i64
pub fn range(low: i64, high: i64) -> i64
pub fn next_f64() -> f64

pub fn secure_bytes(count: i32) -> [u8]        // BCryptGenRandom, [] on failure
pub fn secure_hex(count: i32) -> str           // 2*count lowercase hex chars
pub fn secure_i64() -> i64
pub fn shuffle_i32(values: [i32]) -> [i32]     // Fisher-Yates copy
pub fn shuffle_i64(values: [i64]) -> [i64]
pub fn shuffle_str(values: [str]) -> [str]
```

```mkod
import std.random
random.seed(2026)
let roll = random.range(1, 6)
let token = random.secure_hex(8)
```

### 14.28 `std.datetime`

Calendar date/time fields, UTC/local conversion, ISO 8601 parsing/formatting,
arithmetic and differences. `utc` in conversions means "read/write the fields as
UTC" (true) or local time (false). `DateTime.to_iso()` renders the fields as
`YYYY-MM-DDTHH:MM:SS.mmmZ`.

```mkod
pub struct DateTime:
    year: i32
    month: i32
    day: i32
    hour: i32
    minute: i32
    second: i32
    millisecond: i32

    pub fn to_unix_ms(self, utc: bool) -> i64
    pub fn to_iso(self) -> str
    pub fn add_ms(self, milliseconds: i64, utc: bool) -> DateTime
    pub fn add_hours(self, hours: i64, utc: bool) -> DateTime
    pub fn add_days(self, days: i64, utc: bool) -> DateTime
    pub fn weekday(self) -> i32               // 0 = Sunday .. 6 = Saturday
    pub fn day_of_year(self) -> i32

pub fn from_unix_ms(unix_ms: i64, utc: bool) -> DateTime
pub fn local_now() -> DateTime
pub fn utc_now() -> DateTime
pub fn unix_ms_of(dt: DateTime, utc: bool) -> i64
pub fn add_days(dt: DateTime, days: i64, utc: bool) -> DateTime
pub fn add_hours(dt: DateTime, hours: i64, utc: bool) -> DateTime
pub fn add_ms(dt: DateTime, milliseconds: i64, utc: bool) -> DateTime
pub fn diff_ms(from_dt: DateTime, to_dt: DateTime, utc: bool) -> i64
pub fn diff_days(from_dt: DateTime, to_dt: DateTime, utc: bool) -> i64
pub fn weekday_of(dt: DateTime) -> i32
pub fn iso_of(dt: DateTime) -> str
pub fn now_iso() -> str
pub fn iso_from_unix_ms(unix_ms: i64) -> str
pub fn parse_iso(text: str, out: ptr DateTime) -> bool
pub fn is_leap_year(year: i32) -> bool
pub fn days_in_month(year: i32, month: i32) -> i32
```

`parse_iso` accepts `YYYY-MM-DDTHH:MM:SS[.fff][Z]` (a space instead of `T` is
also accepted) and returns false without modifying `out` on bad input.

```mkod
import std.datetime as dt
var when: dt.DateTime
if dt.parse_iso("2026-01-02T03:04:05.123Z", &when):
    let later = when.add_days(7, true)
    print_line("later={later.to_iso()}")
```



### 14.29 `std.test`

Tiny assertion framework. Counters are module-level and accumulate across
`begin()` calls until `reset()`. `finish()` prints the report and returns 0 on
success or 1 on failure; `skip(reason)` prints a skip line and returns 77 (the
MKOD test-suite SKIP exit code).

```mkod
pub fn reset() -> void
pub fn begin(name: str) -> void
pub fn passed_count() -> i32
pub fn failed_count() -> i32
pub fn total_count() -> i32
pub fn fail(message: str) -> void
pub fn assert(condition: bool, message: str) -> void
pub fn assert_true(condition: bool, message: str) -> void
pub fn assert_false(condition: bool, message: str) -> void
pub fn assert_eq_i64(actual: i64, expected: i64, message: str) -> void
pub fn assert_eq_i32(actual: i32, expected: i32, message: str) -> void
pub fn assert_eq_str(actual: str, expected: str, message: str) -> void
pub fn assert_eq_bool(actual: bool, expected: bool, message: str) -> void
pub fn assert_eq_f64(actual: f64, expected: f64, message: str) -> void   // eps 1e-9
pub fn assert_near_f64(actual: f64, expected: f64, epsilon: f64, message: str) -> void
pub fn skip(reason: str) -> i32
pub fn report() -> void
pub fn finish() -> i32
```

```mkod
import std.test as test
fn main() -> i32:
    test.begin("math")
    test.assert_eq_i64(2 + 2 as i64, 4, "sum")
    return test.finish()
```

### 14.30 `std.process`

Child processes through `cmd.exe /C <command>` (shell syntax works). `run`
inherits the parent console and returns the exit code (-1 on failure);
`run_capture` captures combined stdout+stderr into `out`; `start` launches
without waiting and returns the process id (0 on failure).

```mkod
pub fn run(command: str) -> i32
pub fn shell(command: str) -> i32
pub fn run_capture(command: str, out: ptr str) -> i32
pub fn capture(command: str) -> str
pub fn start(command: str) -> i32
pub fn available() -> bool
```

```mkod
import std.process as process
var text: str = ""
let code = process.run_capture("echo hello", &text)
print_line("exit={code} output={text.trim()}")
```

### 14.31 `std.term`

ANSI/VT terminal control. Style functions return escape strings; `print`/
`println`/`styled` emit directly through `std.io.write`.

```mkod
pub fn enable_vt() -> bool
pub fn cols() -> i32
pub fn rows() -> i32
pub fn print(text: str) -> void
pub fn println(text: str) -> void
pub fn styled(style: str, text: str) -> void
pub fn styled_line(style: str, text: str) -> void
pub fn reset() -> str    pub fn bold() -> str      pub fn dim() -> str
pub fn italic() -> str   pub fn underline() -> str pub fn blink() -> str
pub fn inverse() -> str  pub fn strike() -> str
pub fn fg(red: i32, green: i32, blue: i32) -> str
pub fn bg(red: i32, green: i32, blue: i32) -> str
pub fn fg_256(index: i32) -> str
pub fn bg_256(index: i32) -> str
pub fn move_to(column: i32, row: i32) -> str      // zero-based
pub fn move_up(count: i32) -> str   pub fn move_down(count: i32) -> str
pub fn move_right(count: i32) -> str  pub fn move_left(count: i32) -> str
pub fn clear_screen() -> str  pub fn clear_line() -> str
pub fn clear_to_end() -> str  pub fn clear_line_to_end() -> str
pub fn hide_cursor() -> str   pub fn show_cursor() -> str
pub fn save_cursor() -> str   pub fn restore_cursor() -> str
pub fn clear() -> void        pub fn home() -> void
pub fn set_cursor(column: i32, row: i32) -> void
pub fn size() -> [i32]        // [columns, rows]
```

Keyboard, mouse, window title and progress (MKOD 1.0.4):

```mkod
pub const KEY_NONE: i32 = 0
pub const KEY_UP: i32 = -1     pub const KEY_DOWN: i32 = -2
pub const KEY_LEFT: i32 = -3   pub const KEY_RIGHT: i32 = -4
pub const KEY_ENTER: i32 = -5  pub const KEY_ESCAPE: i32 = -6
pub const KEY_BACKSPACE: i32 = -7  pub const KEY_TAB: i32 = -8
pub const KEY_HOME: i32 = -9   pub const KEY_END: i32 = -10
pub const KEY_PAGE_UP: i32 = -11   pub const KEY_PAGE_DOWN: i32 = -12
pub const KEY_DELETE: i32 = -13    pub const KEY_INSERT: i32 = -14
pub const KEY_F1: i32 = -15 ... pub const KEY_F12: i32 = -26

pub const MOUSE_LEFT: i32 = 0  pub const MOUSE_RIGHT: i32 = 1
pub const MOUSE_MIDDLE: i32 = 2

pub fn read_key() -> i32                  // waits for one key, no Enter needed
pub fn key_pressed() -> bool              // a key press is already waiting
pub fn is_key_down(key: i32) -> bool      // polled: key is held down now
pub fn mouse_x() -> i32                   // cursor X in screen pixels (-1: no desktop)
pub fn mouse_y() -> i32                   // cursor Y in screen pixels (-1: no desktop)
pub fn mouse_button_down(button: i32) -> bool

pub fn set_window_title(title: str) -> bool
pub fn window_title() -> str
pub fn progress_bar(done: i64, total: i64, width: i32) -> str
pub fn progress(done: i64, total: i64, width: i32) -> void
```

`read_key()` returns the Unicode code point of a printable key (65 = 'A',
1092 = 'ф'), one of the negative `KEY_*` constants for a special key, or
`KEY_NONE` at end of input (with redirected input one byte per call). `is_key_down`
takes the same codes (ASCII letters are case-insensitive, `65` and `97` are the
same key) and is polled with `GetAsyncKeyState`, so it works without a console
and takes nothing from the input queue; an unknown code is always false.
`progress_bar` renders `[####----]  50%`-style text without a newline, `progress`
prints it to the terminal.

```mkod
import std.term as term
term.set_window_title("My tool")
while true:
    if term.is_key_down(27):       // ESC
        break
    let key = term.read_key()
    if key == term.KEY_F1:
        term.println("help")
```

### 14.32 `std.uuid`

```mkod
pub fn nil() -> str
pub fn format(data: [u8]) -> str       // 16 bytes -> canonical lowercase; "" on bad input
pub fn format_upper(data: [u8]) -> str
pub fn parse(text: str) -> [u8]        // ""/empty array on invalid text
pub fn is_valid(text: str) -> bool
pub fn version(text: str) -> i32       // 4, 7, or 0 when invalid
pub fn variant(text: str) -> i32       // 1 for RFC 4122/9562 variant, else 0
pub fn new_v4() -> str
pub fn new_v7(unix_ms: i64) -> str
pub fn timestamp_ms(text: str) -> i64  // v7 only, else 0
```

`new_v4` uses `std.random.secure_bytes`; `new_v7` writes a 48-bit big-endian
Unix millisecond timestamp followed by version 7 and variant bits.

### 14.33 `std.url`

```mkod
pub fn encode(text: str) -> str         // %XX for all but RFC 3986 unreserved
pub fn decode(text: str) -> str
pub fn encode_query(text: str) -> str   // space -> '+'
pub fn decode_query(text: str) -> str   // '+' -> space
pub struct Query { keys: [str], values: [str] }
    pub fn create() -> Query
    pub fn put(self, key: str, value: str) -> void
    pub fn get(self, key: str) -> str
    pub fn get_or(self, key: str, fallback: str) -> str
    pub fn has(self, key: str) -> bool
    pub fn remove(self, key: str) -> bool
    pub fn clear(self) -> void
    pub fn count(self) -> i32
    pub fn key_at(self, index: i32) -> str
    pub fn value_at(self, index: i32) -> str
pub fn parse_query(text: str) -> Query
pub fn build_query(query: Query) -> str
pub struct Url { scheme, host, port, path, query, fragment }
    pub fn parse(text: str) -> Url
    pub fn to_text(self) -> str
pub fn parse_url(text: str) -> Url
```

### 14.34 `std.csv`

```mkod
pub fn parse(text: str) -> [[str]]
pub fn parse_delim(text: str, delimiter: char) -> [[str]]
pub fn parse_line(line: str) -> [str]
pub fn escape_field(field: str, delimiter: char) -> str
pub fn format(rows: [[str]]) -> str
pub fn format_delim(rows: [[str]], delimiter: char) -> str
pub fn count_rows(text: str) -> i32
pub fn column_count(text: str) -> i32
pub fn cell(rows: [[str]], row: i32, column: i32, fallback: str) -> str
```

Handles quoted fields, doubled quotes (`""`), delimiters and CR/LF inside
quotes, CRLF record separators and a trailing newline.



### 14.35 `std.crypto`

```mkod
pub fn sha1(text: str) -> str
pub fn sha256(text: str) -> str
pub fn sha512(text: str) -> str
pub fn hmac_sha256(key: str, data: str) -> str
pub fn hmac_sha512(key: str, data: str) -> str
pub fn pbkdf2_sha256(password: str, salt: str, iterations: i32, length: i32) -> str
pub fn constant_time_eq(a: str, b: str) -> bool
pub fn sha256_bytes(data: [u8]) -> str
pub fn hmac_sha256_bytes(key: str, data: [u8]) -> str
pub fn random_hex(count: i32) -> str
pub fn random_bytes(count: i32) -> [u8]
pub fn is_digest(text: str, algorithm: str) -> bool   // "sha1" | "sha256" | "sha512"
```

All hashes return lowercase hex strings ("" on failure) and are backed by
BCrypt (SHA/HMAC/PBKDF2, `BCryptDeriveKeyPBKDF2`) and `std.random` for secure
random bytes.

### 14.36 `std.encoding`

```mkod
pub fn base64_encode(text: str) -> str      pub fn base64_decode(text: str) -> str
pub fn base64url_encode(text: str) -> str   pub fn base64url_decode(text: str) -> str
pub fn hex_encode(text: str) -> str         pub fn hex_decode(text: str) -> str
pub fn hex_byte(value: i32) -> str          pub fn hex_of_bytes(data: [u8]) -> str
pub fn bytes_of_hex(text: str) -> [u8]
pub fn utf8_to_utf16(text: str) -> [u16]    pub fn utf16_to_utf8(data: [u16]) -> str
pub fn cp1251_to_utf8(data: str) -> str     pub fn utf8_to_cp1251(text: str) -> str
pub fn to_hex(text: str) -> str             pub fn from_hex(text: str) -> str
pub fn is_ascii(text: str) -> bool
```

Base64/hex delegate to `std.compress`; Base64URL is unpadded on encode and
accepts missing padding on decode.

### 14.37 `std.xml`

```mkod
pub struct XmlDoc { root: ptr }
    pub fn parse(text: str) -> XmlDoc
    pub fn valid(self) -> bool
    pub fn tag(self) -> str
    pub fn text(self) -> str
    pub fn child_count(self) -> i32
    pub fn child(self, index: i32) -> XmlDoc
    pub fn attr_count(self) -> i32
    pub fn attr_name(self, index: i32) -> str
    pub fn attr_value(self, index: i32) -> str
    pub fn attr(self, name: str) -> str
    pub fn has_attr(self, name: str) -> bool
    pub fn find(self, name: str) -> XmlDoc   // first self/descendant with tag
    pub fn has_child(self, name: str) -> bool
    pub fn free(self) -> void                // release the tree (root doc only)
pub fn parse(text: str) -> XmlDoc
pub fn escape(text: str) -> str
pub fn unescape(text: str) -> str
pub fn element(tag: str, content: str) -> str
pub fn attribute(name: str, value: str) -> str
pub fn self_closing(tag: str) -> str
```

The parser supports attributes, nested elements, text, CDATA, comments,
processing instructions and predefined/numeric entities. Call `free()` once on
a document returned by `parse`/`XmlDoc.parse`.

### 14.38 `std.regex`

MKOD 1.0.3 uses its own engine (no `std::regex`). Supported syntax: literals,
character classes and ranges (`[a-z]`, `[^0-9]`), `\d \w \s` and their
negations `\D \W \S`, `\b` and `\B` word boundaries, anchors `^` and `$`,
capturing `(...)` and non-capturing `(?:...)` groups, alternation `|`, greedy
and lazy quantifiers `* + ? {m,n}`, and backreferences `\1..\9`. The matcher
uses an explicit stack (no recursion on the input) and a step limit of
1 000 000 steps by default; a pattern that exceeds it fails instead of hanging.
Remember that a MKOD string literal interpolates `{...}`: write `a{{3}}` for the
pattern `a{3}` (or build the pattern without braces).

```mkod
pub fn valid(pattern: str) -> bool
pub fn matches(pattern: str, text: str) -> bool      // full match
pub fn contains(pattern: str, text: str) -> bool     // search anywhere
pub fn find(pattern: str, text: str) -> i32          // index or -1
pub fn find_from(pattern: str, text: str, start: i32) -> i32
pub fn find_all(pattern: str, text: str) -> [str]
pub fn split(pattern: str, text: str) -> [str]
pub fn replace(pattern: str, text: str, replacement: str) -> str
pub fn replace_all(pattern: str, text: str, replacement: str) -> str
pub fn quote(text: str) -> str

// MKOD 1.0.3: compiled pattern and limits
pub struct Regex:
    pub fn create(pattern: str) -> Regex
    pub fn valid(self) -> bool
    pub fn error(self) -> str              // "" when the pattern compiled
    pub fn error_pos(self) -> i32          // -1 when valid
    pub fn group_count(self) -> i32
    pub fn find_at(self, text: str, start: i32) -> i32
    pub fn groups(self, text: str, start: i32) -> [str]   // [0] = whole match
    pub fn matches(self, text: str) -> bool
    pub fn free(self) -> void
pub fn set_step_limit(steps: i64) -> void
pub fn reset_step_limit() -> void
pub fn step_limit() -> i64
```

Replacements support `$1`/`$2` group references and `$&` for the whole match.
Invalid patterns return `false`/`-1`/empty results from the plain functions;
`Regex.create` never panics and exposes the error text and position instead.
Differences from `std::regex` (ECMAScript): no lookahead/lookbehind, no
Unicode character classes, no `\u`/`\p` escapes, and the step limit can make a
pathological pattern return "no match" instead of taking exponential time.

### 14.39 `std.zip`

```mkod
pub struct ZipWriter { handle: ptr }
    pub fn create(path: str) -> ZipWriter
    pub fn valid(self) -> bool
    pub fn add_text(self, name: str, text: str) -> bool
    pub fn add_bytes(self, name: str, data: [u8]) -> bool
    pub fn add_text_deflated(self, name: str, text: str) -> bool     // MKOD 1.0.3
    pub fn add_bytes_deflated(self, name: str, data: [u8]) -> bool   // MKOD 1.0.3
    pub fn finish(self) -> bool    // writes archive and releases handle
    pub fn free(self) -> void
pub fn create_texts(path: str, names: [str], texts: [str]) -> bool
pub fn list(path: str) -> [str]
pub fn entry_count(path: str) -> i32
pub fn contains(path: str, name: str) -> bool
pub fn read_text(path: str, name: str) -> str
pub fn read_bytes(path: str, name: str) -> [u8]
pub fn extract_file(path: str, name: str, out_path: str) -> bool
pub fn extract_all(path: str, dest_dir: str) -> bool
pub fn entry_method(path: str, name: str) -> i32        // 0 stored, 8 deflate, -1 missing
pub fn set_limits(max_entry_size: i64, max_ratio: i64) -> bool
pub fn reset_limits() -> bool
pub fn zip_folder(folder: str, zip_path: str) -> bool                  // 1.0.4, stored
pub fn zip_folder_ex(folder: str, zip_path: str, level: i32) -> bool   // 1.0.4
```

MKOD 1.0.3 reads and writes both stored (method 0) and DEFLATE (method 8)
entries. `add_text_deflated` / `add_bytes_deflated` fall back to a stored entry
when compression does not shrink the payload. Reads and extraction are guarded
against zip bombs: `set_limits` caps the uncompressed entry size (default
64 MiB) and the uncompressed/compressed ratio (default 200:1); values `<= 0`
keep the current limit and `reset_limits()` restores the defaults. Rejected
entries read as `""` / an empty array. `extract_all` rejects absolute paths and
`..` traversal. Zip64 archives are not supported.

### 14.40 `std.dialog`

```mkod
pub const FILTER_ALL: str = "All files (*.*)|*.*"
pub const FILTER_TEXT: str = "Text files (*.txt)|*.txt|All files (*.*)|*.*"
pub fn available() -> bool
pub fn info(title: str, text: str) -> bool
pub fn warning(title: str, text: str) -> bool
pub fn error(title: str, text: str) -> bool
pub fn question(title: str, text: str) -> bool
pub fn message(title: str, text: str) -> bool
pub fn confirm(title: str, text: str) -> bool
pub fn open_file_in(filter: str, initial_dir: str) -> str
pub fn open_file(filter: str) -> str
pub fn save_file_in(filter: str, default_name: str, initial_dir: str) -> str
pub fn save_file(filter: str, default_name: str) -> str
pub fn select_folder_in(title: str, initial_dir: str) -> str
pub fn select_folder(title: str) -> str
```

File filters use the Win32 pair format `"Description|pattern|..."`. Pickers
return "" when cancelled; these calls are interactive (do not use them in
non-interactive tests).

### 14.41 `std.clipboard`

```mkod
pub fn available() -> bool
pub fn has_text() -> bool
pub fn get() -> str
pub fn set(text: str) -> bool
pub fn clear() -> bool
pub fn set_if_nonempty(text: str) -> bool
pub fn append(suffix: str) -> bool
```

Uses `CF_UNICODETEXT`; `available()` lets non-interactive tests detect a
restricted session.

### 14.42 `std.registry`

```mkod
pub const HKCU: str = "HKCU"  pub const HKLM: str = "HKLM"
pub const HKCR: str = "HKCR"  pub const HKU: str = "HKU"  pub const HKCC: str = "HKCC"
pub fn read_string(root: str, subkey: str, name: str) -> str
pub fn read_string_or(root: str, subkey: str, name: str, fallback: str) -> str
pub fn read_i64(root: str, subkey: str, name: str) -> i64
pub fn read_i64_or(root: str, subkey: str, name: str, fallback: i64) -> i64
pub fn write_string(root: str, subkey: str, name: str, value: str) -> bool
pub fn write_i64(root: str, subkey: str, name: str, value: i64) -> bool
pub fn delete_value(root: str, subkey: str, name: str) -> bool
pub fn delete_key(root: str, subkey: str) -> bool
pub fn key_exists(root: str, subkey: str) -> bool
pub fn value_exists(root: str, subkey: str, name: str) -> bool
pub fn list_values(root: str, subkey: str) -> [str]
pub fn list_subkeys(root: str, subkey: str) -> [str]
pub fn read_app_string(name: str) -> str            // HKCU\Software\MKOD
pub fn write_app_string(name: str, value: str) -> bool
```

Long hive names (`HKEY_CURRENT_USER`, ...) are accepted too. String writes use
REG_SZ, integer writes REG_QWORD, and REG_DWORD/REG_QWORD/decimal REG_SZ are
read by `read_i64`.

### 14.43 `std.websocket`

MKOD 1.0.3 added a WebSocket **client** (RFC 6455) for `ws://` and `wss://`.
MKOD 1.0.3 completes the module with a **server** and a framing client:

- `ws://` connections (client and server) run on the runtime's own framing
  layer: masking (client frames are masked, server frames are not), 16/64-bit
  lengths, fragmentation (send and re-assembly), ping/pong, close frames with a
  status code and reason, UTF-8 validation of text frames, and a 16 MiB
  default message limit (rejected with close code 1009).
- `wss://` connections use WinHTTP's WebSocket API, so TLS comes from the
  operating system stack. WinHTTP performs the handshake and keepalive itself
  and does not expose raw ping frames; `ping_wait` reports whether the socket
  is still open on `wss://`.
- `WebSocketServer.listen` accepts connections and performs the server
  handshake (`Sec-WebSocket-Accept`, subprotocol selection). An existing
  `std.http.HttpServer` request or a `std.net` socket can be upgraded with
  `WebSocket.upgrade_request` / `WebSocket.upgrade_stream` instead.

```mkod
pub struct WebSocket:
    pub fn connect(url: str, protocol: str, timeout_ms: i32) -> WebSocket
    pub fn connect_ex(url: str, protocol: str, headers: str, timeout_ms: i32) -> WebSocket
    pub fn valid(self) -> bool
    pub fn is_open(self) -> bool
    pub fn protocol(self) -> str
    pub fn send_text(self, text: str) -> bool
    pub fn send_binary(self, data: [u8]) -> bool
    pub fn send_fragment(self, text: str, binary: bool, is_first: bool, is_final: bool) -> bool
    pub fn recv(self, timeout_ms: i32, out_bytes: ptr) -> str
    pub fn recv_text(self, timeout_ms: i32) -> str
    pub fn recv_binary(self, timeout_ms: i32) -> [u8]
    pub fn recv_typed(self, timeout_ms: i32, out_text: ptr, out_bytes: ptr) -> i32
    pub fn ping(self, payload: str) -> bool
    pub fn ping_wait(self, payload: str, timeout_ms: i32) -> bool
    pub fn close(self, code: i32, reason: str) -> void
    pub fn close_code(self) -> i32
    pub fn close_reason(self) -> str
    pub fn set_max_message(self, bytes: i64) -> void
    pub fn free(self) -> void
    pub fn upgrade_request(request: ptr, protocols: str, timeout_ms: i32) -> WebSocket
    pub fn upgrade_stream(stream: ptr, protocols: str, timeout_ms: i32) -> WebSocket
pub fn connect(url: str) -> WebSocket          // 15 second handshake, no subprotocol
pub fn connect_ex(url: str, headers: str) -> WebSocket   // + extra headers (1.0.4)

pub struct WebSocketServer:
    pub fn listen(address: str, port: i32) -> WebSocketServer
    pub fn valid(self) -> bool
    pub fn port(self) -> i32
    pub fn accept(self, protocols: str, timeout_ms: i32) -> WebSocket
    pub fn close(self) -> void
pub fn last_error() -> str                     // message of the last runtime error
```

`recv_typed` reports the message kind: 1 text, 2 binary, 0 close, -1 error or
timeout, -2 already closed. `send_fragment` sends one fragment of a fragmented
message (first fragment sets `is_first`, last sets `is_final`, `binary` picks
the message type). `ping_wait` sends a ping and waits for the matching pong;
messages that arrive meanwhile are queued and returned by the following receive
call. `close_code` returns the status code sent or received (1000 normal),
`close_reason` the peer's reason text. `protocols` is a comma separated list of
supported subprotocols ("" = none). `connect_ex` adds extra request headers
(CRLF separated, `ws://` only). `WebSocketServer.listen` with `address` ""
binds 127.0.0.1 and port 0 picks a free port (read it back with `port`). The
`tests/web/websocket_test.mkod` and `tests/web/websocket_server_test.mkod`
tests run echo servers in the same program on `ws://127.0.0.1`.

### 14.44 `std.devices`

MKOD 1.0.4 adds XInput gamepads (up to four, index 0-3). XInput is loaded at
run time (`xinput1_4.dll`, then `xinput1_3.dll` and `xinput9_1_0.dll`), so a
program that never touches a gamepad does not depend on the DLL and a machine
without XInput still runs: `xinput_available()` is then false and every read
reports "not connected". Raw ranges: triggers 0-255, sticks -32768..32767
(Y grows downwards), rumble motors 0-65535.

```mkod
pub const MAX_GAMEPADS: i32 = 4
pub const TRIGGER_MAX: i32 = 255
pub const STICK_MAX: i32 = 32767
pub const MOTOR_MAX: i32 = 65535
pub const STICK_DEADZONE: i32 = 7849
pub const TRIGGER_DEADZONE: i32 = 30
pub const BUTTON_DPAD_UP: i32 = 0x0001
pub const BUTTON_DPAD_DOWN: i32 = 0x0002
pub const BUTTON_DPAD_LEFT: i32 = 0x0004
pub const BUTTON_DPAD_RIGHT: i32 = 0x0008
pub const BUTTON_START: i32 = 0x0010
pub const BUTTON_BACK: i32 = 0x0020
pub const BUTTON_LEFT_THUMB: i32 = 0x0040
pub const BUTTON_RIGHT_THUMB: i32 = 0x0080
pub const BUTTON_LEFT_SHOULDER: i32 = 0x0100
pub const BUTTON_RIGHT_SHOULDER: i32 = 0x0200
pub const BUTTON_A: i32 = 0x1000
pub const BUTTON_B: i32 = 0x2000
pub const BUTTON_X: i32 = 0x4000
pub const BUTTON_Y: i32 = 0x8000
pub const BATTERY_EMPTY: i32 = 0
pub const BATTERY_LOW: i32 = 1
pub const BATTERY_MEDIUM: i32 = 2
pub const BATTERY_FULL: i32 = 3

pub struct GamepadState:
    connected: bool
    buttons: i32
    left_trigger: i32
    right_trigger: i32
    left_x: i32
    left_y: i32
    right_x: i32
    right_y: i32
    packet: i32
    pub fn pressed(self, mask: i32) -> bool
    pub fn stick_moved(self, deadzone: i32) -> bool
    pub fn trigger_pressed(self, deadzone: i32) -> bool

pub fn xinput_available() -> bool
pub fn gamepad_connected(index: i32) -> bool
pub fn gamepad_count() -> i32
pub fn gamepad_state(index: i32) -> GamepadState
pub fn gamepad_vibrate(index: i32, left: i32, right: i32) -> bool
pub fn gamepad_battery(index: i32) -> i32          // 0-3, or -1 when unreadable
pub fn gamepad_info(index: i32) -> str             // "" when not connected
pub fn apply_deadzone(value: i32, deadzone: i32) -> i32
pub fn devices_report() -> str
```

`gamepad_state` returns `connected = false` with every value 0 when the
device is absent, `index` is outside 0-3 or XInput is missing. `pressed(mask)`
is true when every button in `mask` is held; `stick_moved(deadzone)` and
`trigger_pressed(deadzone)` compare the absolute values against the given
deadzone (7849 / 30 = default). `gamepad_vibrate` clamps both motors to
0-65535 and returns false when the device is not connected. `gamepad_battery`
returns 0 empty, 1 low, 2 medium, 3 full, or -1 when it cannot be read (not
connected, or an XInput version without battery support such as
`xinput9_1_0.dll`). `gamepad_info` is one diagnostics line such as
`controller 0: connected, wired, battery full, buttons=0x1000`, or "" when not
connected. `apply_deadzone` returns 0 for values inside +-deadzone and the
value unchanged otherwise (a negative deadzone disables it). `devices_report`
is the multi-line diagnostics block for logs and about-boxes.

```mkod
import std.devices as devices

let pad = devices.gamepad_state(0)
if pad.connected && pad.pressed(devices.BUTTON_A):
    devices.gamepad_vibrate(0, 40000, 20000)
```

### 14.45 `std.file` (MKOD 1.0.5)

Streaming file access: open a file once and read or write it in parts.
`std.fs` still reads and writes whole files; `std.file` keeps a handle open.

```mkod
pub struct File:
    handle: ptr
    pub fn is_open(self) -> bool
    pub fn read_text(self, max_bytes: i64) -> str    // "" at end of file
    pub fn read_line(self) -> str                    // without the line ending
    pub fn read_all(self) -> str                     // everything that is left
    pub fn read_bytes(self, max_bytes: i64) -> [u8]
    pub fn write(self, text: str) -> i64             // bytes written
    pub fn write_line(self, text: str) -> i64        // text + "\n"
    pub fn write_bytes(self, data: [u8]) -> i64
    pub fn seek(self, offset: i64) -> i64            // absolute position or -1
    pub fn seek_from(self, offset: i64, origin: i32) -> i64  // 0 start, 1 cur, 2 end
    pub fn tell(self) -> i64
    pub fn size(self) -> i64                         // keeps the position
    pub fn flush(self) -> bool
    pub fn eof(self) -> bool
    pub fn failed(self) -> bool
    pub fn close(self) -> bool

pub fn open(path: str, mode: str) -> File            // "r", "rb", "w", "wb",
                                                     // "a", "ab", "r+", "w+", "a+"
pub fn open_read(path: str) -> File                  // "rb"
pub fn open_write(path: str) -> File                 // "wb"
pub fn open_append(path: str) -> File                // "ab"
pub fn copy_parts(source: str, target: str) -> i64   // 64 KiB chunks, -1 on error
```

```mkod
import std.file

let out = file.open_write("log.txt")
out.write_line("first")
out.write_line("second")
out.close()

let inp = file.open_read("log.txt")
if inp.is_open():
    let chunk = inp.read_text(4)
    let rest = inp.read_all()
    inp.close()
```

### 14.46 `std.webview` (MKOD 1.0.6)

A web UI inside a window of the program's own. A `WebView` is a Win32 window
(title, size, icon) that hosts a WebView2 controller - the Edge engine embedded
in the process - so the page is rendered by the WebView2 runtime that ships with
Windows 10/11 and Edge. There is no browser chrome, no `msedge.exe` started by
`std.webview` and no page server: the program talks to the page through the
engine's own message channel.

```mkod
import std.webview

let view = webview.WebView.open("https://example.com/", 1200, 800)   // any site
if !view.valid():
    io.print_line("no webview: " + view.last_error())
    return 1
while view.running():
    let event = view.next_event(200)          // pumping the window messages
    if event.kind == "title":
        io.print_line("title=" + event.text)
view.close()
```

A page of the program's own is built with `from_html` (or `hidden_html` for a
window that is not shown):

```mkod
let view = webview.WebView.from_html(webview.default_page("My app"), 900, 640)
while view.running():
    let text = view.poll(30)                  // the next message of the page
    if text == "quit":
        break
    if text.len() > 0:
        view.send("echo:" + text)
view.close()
```

The page side uses the `mkod` object of the bridge script, which `open*` and
`from_html*` add as the first initialization script:

```html
<script>
  mkod.onMessage(function (text) { document.getElementById("out").textContent = text; });
  mkod.send("page-ready");
</script>
```

```mkod
pub struct Event:
    kind: str          // navigating / navigated / title / message / newwindow /
    text: str          // script / failed / processfailed / closed

pub struct WebView:
    handle: ptr

    pub fn open(url: str, width: i32, height: i32) -> WebView        // any http/https/file URL
    pub fn open_with(url: str, title: str, profile: str, script: str, icon: str,
                     width: i32, height: i32) -> WebView
    pub fn from_html(html: str, width: i32, height: i32) -> WebView  // NavigateToString
    pub fn hidden(url: str, width: i32, height: i32) -> WebView      // window not shown
    pub fn hidden_html(html: str, width: i32, height: i32) -> WebView
    pub fn valid(self) -> bool
    pub fn running(self) -> bool
    pub fn url(self) -> str
    pub fn title(self) -> str                  // the window title
    pub fn document_title(self) -> str         // document.title of the page
    pub fn profile_dir(self) -> str            // the user data folder
    pub fn last_error(self) -> str
    pub fn navigate(self, url: str) -> bool
    pub fn show_html(self, html: str) -> bool
    pub fn add_script(self, script: str) -> bool    // runs in every document
    pub fn eval(self, script: str) -> bool          // result arrives as a "script" event
    pub fn send(self, text: str) -> bool            // to the page
    pub fn reload(self) -> bool
    pub fn open_devtools(self) -> bool              // the F12 window
    pub fn set_devtools(self, enabled: bool) -> bool
    pub fn set_title(self, title: str) -> bool
    pub fn set_icon(self, path: str) -> bool        // an .ico file
    pub fn set_bounds(self, x: i32, y: i32, width: i32, height: i32) -> bool
    pub fn pump(self, timeout_ms: i32) -> i32       // pump messages, events queued
    pub fn next_event(self, timeout_ms: i32) -> Event
    pub fn poll(self, timeout_ms: i32) -> str       // the next message of the page
    pub fn wait(self, milliseconds: i32) -> bool    // true when the window closed
    pub fn close(self) -> void

pub fn available() -> bool            // the WebView2 runtime is installed
pub fn runtime_version() -> str       // "" when it is absent
pub fn bridge_script() -> str         // the `mkod` object of the page
pub fn default_page(title: str) -> str
```

* **Own window and icon.** The window is created by the program (class
  `MKODWebView2Host`, `WS_OVERLAPPEDWINDOW`, centred): `set_title` renames it,
  `set_icon` sets an `.ico` file, and without one the window shows the program's
  own icon resource (`markk build --icon`), else the system application icon.
* **Any site.** `open("https://...")` navigates to any `https://`, `http://` or
  `file://` address; `navigate` changes the address later. A page that asks for
  a new window (`target="_blank"`, `window.open`) does not open a second window:
  the program gets a `newwindow` event with the URL and decides.
* **Script on load.** `add_script(js)` (and the `script` argument of
  `open_with`) registers a script that runs in every document *before* the
  page's own scripts (`AddScriptToExecuteOnDocumentCreated`); `eval(js)` runs a
  script in the current document and reports the JSON result as a `script`
  event.
* **F12.** The DevTools window opens on F12 and F5 reloads the page; F12 is
  handled by the host window and by the engine, `set_devtools(false)` turns both
  off and `open_devtools()` opens the window from code.
* **Profile folder.** The user data folder is
  `%LOCALAPPDATA%\MKOD\WebView2\<program name>` unless `open_with` names one;
  `profile_dir()` reports it. Windows of one program share the environment of
  their profile folder, so several windows of one program work.
* **Events.** `navigating` (URL), `navigated` (URL), `title` (document title),
  `message` (text the page sent), `newwindow` (URL), `script` (JSON result),
  `failed` (navigation error), `processfailed` (engine process kind) and
  `closed` (the window was destroyed). `poll` takes the next `message` and
  leaves the other events in the queue for `next_event`.
* **Messages.** `send(text)` posts a string to the page
  (`chrome.webview.postMessage`); the bridge script hands it to the
  `mkod.onMessage` handlers. `mkod.send(text)` in the page arrives as a
  `message` event.
* **No runtime.** `available()` is false when the WebView2 runtime is not
  installed; `open*` then returns an invalid `WebView` and `last_error()`
  explains it. `tests/std/webview_test.mkod` (`mkod_both_webview`) and
  `tests/system/webview_window_test.mkod` (`mkod_e2e_webview_window`) skip
  themselves on such a machine; `examples/webview_app.mkod` is a complete
  program: a page with a counter, two buttons and the program answering every
  click.
* The WebView2 SDK (the header and the static loader) is vendored in
  `runtime/third_party/webview2` and linked into the runtime, so a program that
  uses `std.webview` needs no `WebView2Loader.dll` next to it.
* All calls of one `WebView` belong to the thread that created it (the program's
  main thread); `poll`, `next_event`, `pump` and `wait` pump the window messages
  that deliver the engine callbacks.

### 14.x `std.gfx3d` - 3D graphics (MKOD 1.0.7)

One API, four backends. The runtime tries **Direct3D 11**, then **Direct3D 12**,
**Vulkan** and **OpenGL 3.3**; `Device.open_as("vulkan", w, h)` asks for one by
name and degrades to Direct3D 11 when it cannot start (`fallback()` is true,
`backend_name()`/`info()` report what is running). Vulkan and OpenGL are loaded
at run time (`vulkan-1.dll`, `opengl32.dll`), so no SDK is needed.

```mkod
import std.gfx3d as g3d

let device = g3d.Device.open(640, 480)          // invisible, for tests
// let device = g3d.Device.open_window(640, 480, "Cube")   // a real window
let cube = g3d.Mesh.cube(device, 2.0)
let texture = g3d.Texture.checker(device, 64, g3d.rgb(245, 245, 250), g3d.rgb(70, 110, 190))

device.begin(g3d.rgb(18, 22, 34))               // clears colour + depth
device.identity()
device.rotate_y(30.0)
device.camera(0.0, 1.6, 3.6, 0.0, 0.0, 0.0, 55.0, 0.0, 0.1, 100.0)
device.light(0.4, 0.6, -1.0, 0.25, 1.0, 1.0, 1.0, 1.0)
device.tint(1.0, 1.0, 1.0)
device.draw(cube, texture)                      // or draw_solid(cube)
device.end()

let pixel = device.read_pixel(320, 240)         // 0xAARRGGBB as i64, -1 outside
```

* **Device**: `open`, `open_as`, `open_window`, `open_window_as`, `valid`,
  `backend`/`backend_name`/`requested`/`fallback`, `info`, `last_error`,
  `width`/`height`, `resize`, `begin(color)`, `end`, `read_pixel(x, y)` (0..0xFFFFFFFF,
  -1 outside the target), `pump`/`closed` (window), `close`.
* **Scene state**: `identity`, `translate`, `rotate(axis_x, axis_y, axis_z,
  degrees)`, `rotate_x/y/z`, `scale`, `model_row(row, a, b, c, d)`, `camera(eye…,
  target…, fov_degrees, aspect, near, far)` (`aspect <= 0` uses the target's
  shape), `camera_default()`, `light(dir…, ambient, r, g, b, intensity)`,
  `light_default()`, `tint(r, g, b)`. The shader multiplies row vectors from the
  left (`mul(vector, matrix)`); the light direction is the direction the light
  travels (`(0, 0, -1)` lights a surface that faces `+Z`).
* **Mesh**: `Mesh.create(device)` + `vertex(x, y, z, nx, ny, nz, u, v)` +
  `triangle(a, b, c)` / `quad(a, b, c, d)` + `upload()`; `Mesh.cube(device,
  size)`, `Mesh.plane(device, size)`, `Mesh.load_obj(device, path)`;
  `vertex_count()`, `triangle_count()`, `valid()`, `close()`.
* **OBJ loading**: `v`, `vn`, `vt` and `f` with `v`, `v/vt`, `v//vn` and
  `v/vt/vn` corners, negative indices, polygons of any size (fan triangulated),
  normals computed from the geometry when the file has none. One vertex is kept
  per face corner (the loader does not merge corners).
* **Texture**: `Texture.solid(device, w, h, color)`,
  `Texture.checker(device, size, color_a, color_b)`, `Texture.load(device,
  path)` (PNG/BMP/JPEG/GIF/TIFF through WIC), `valid()`, `close()`.
* **Custom buffers**: `Buffer.create(device, kind)` (0 vertices, 1 indices, 2
  constants, 3 raw), `vertex(...)`, `bytes(text)`, `size()`, `upload()`,
  `update(text)`, `close()`, drawn with `device.draw_buffer(buffer, first,
  count)`.
* **Custom shaders**: `Shader.load(device, path)` loads a `.g3dpack` built by
  `tools\shader\translate_shaders.ps1 -Source my.hlsl -Out my.hpp -Pack my.g3dpack`.
  The pack carries DXBC, SPIR-V and GLSL, so one file works on every backend.
  The shader must keep the resource layout of `tools/shader/scene.hlsl`
  (`cbuffer Frame : register(b0)`, `cbuffer Object : register(b1)`,
  `Texture2D uTexture : register(t0)`, `SamplerState uSampler : register(s0)`,
  entry points `VSMain`/`PSMain`). `device.use(shader)` binds it,
  `device.use_default_shader()` goes back.
* **Drawing**: `draw(mesh, texture)`, `draw_solid(mesh)`, `draw_buffer(buffer,
  first, count)`. A texture multiplies the tint; without one the pixel is the
  tint times the light.
* **The graphics stage**: shadows (`shadows`, `shadow_size`, `shadow_box`), the
  cubemap skybox (`skybox`, `Texture.cubemap`), GPU skinning (`bones`,
  `Mesh.skin_vertex`, `add_skin_arrays`) and the HDR post chain (`post`,
  `post_setup`) live in the same `Device` - §14.ai.
* **Which GPU**: `g3d.gpu_count()`, `g3d.gpu_name(index)`, `g3d.use_gpu(index)`
  (`-1` goes back to automatic), `g3d.gpu_choice()` (`-1` when automatic). On a
  laptop with an integrated and a discrete GPU every backend renders on the
  discrete one; `use_gpu(0)` picks the integrated one, `use_gpu(1)` the discrete
  one on the usual two-GPU machine. The choice applies to the devices created
  afterwards, and the same choice can be given without touching the program
  with the environment variable `MKOD_GPU` (an adapter name or an index).
  `device.info()` reports the adapter that is really in use, for example
  `NVIDIA GeForce RTX 4050 Laptop GPU | Vulkan 1.4`. OpenGL follows the driver's
  own adapter choice.
* **Presentation**: a visible window (`open_window`, `open_window_as`) presents
  through a swap chain on Direct3D 11, Direct3D 12 and Vulkan (Vulkan uses
  `VK_KHR_win32_surface` + `VK_KHR_swapchain`, mailbox when the driver has it,
  otherwise vertical sync) and through an FBO blit on OpenGL. `read_pixel` always
  reads the off-screen target, so the tests see the same numbers on every
  backend.
* **Tests and examples**: `tests/graphics/gfx3d_test.mkod` (`mkod_gfx3d`, the
  same scene on every backend that can start, compared pixel by pixel),
  `tests/graphics/gfx3d_stage_test.mkod` (shadows, skybox, skinning and post on
  every backend, §14.ai), `examples/gfx3d_demo.mkod` (a spinning textured cube,
  `--backend vulkan` to pick a backend).
* The HLSL translators (`dxc.exe`, `dxcompiler.dll`, `spirv-cross.exe`), their
  licences, the script and the default shader `scene.hlsl` ship together in
  `tools\shader`. The script finds the tools, the HLSL and the generated header
  next to itself, so on an installed MKOD
  `<MKOD>\tools\shader\translate_shaders.ps1 -Source my.hlsl -Pack my.g3dpack`
  works with no source tree and no Windows SDK (the DXBC step uses `D3DCompile`
  in `d3dcompiler_47.dll`).

### 14.y `std.app` - a desktop-app framework on WebView2 (MKOD 1.0.7)

```mkod
import std.app as app

fn add(payload: str) -> str:
    return "echo:" + payload

var application = app.App.create("notes", "Notes", 900, 640)   // starter page
application.allow("add")                                        // permissions
application.command("add", add)
while application.run(50) == 1:                                 // pumps + serves
    let event = application.next_event(0)
    if event.kind == "saved":
        application.emit("status", "saved " + event.payload)
```

* **Page -> MKOD**: `mkod.invoke("name", payload)` returns a Promise that
  resolves with the text the `command` handler returns
  (`application.command("name", fn(payload: str) -> str)`). Commands are refused
  until `application.allow("name")` (or `allow_all()`); a refused call rejects
  with "permission denied: <name>" and never reaches the handler.
* **MKOD -> page**: `application.emit("name", payload)` runs every
  `mkod.on("name", handler)` in the page. The page's
  `mkod.emit("name", payload)` arrives in `application.next_event(timeout_ms)`
  as an `Event{kind, payload}`.
* **Settings**: a JSON file per app in `%APPDATA%\MKOD\<name>\settings.json`:
  `load()`, `save()`, `setting(key)`, `set_setting(key, value)`,
  `setting_i32(key, fallback)`, `set_setting_i32(key, value)`,
  `settings_path()`, `settings_text()`.
* **Embedded resources**: `application.add_resource("page.txt",
  include_text("page.txt"))`; the page reads it with `mkod.invoke("resource",
  "page.txt")` when `resource` is allowed.
* **Window, tray and notifications**: `set_title`, `minimise_to_tray(tooltip,
  icon_path)`, `restore_from_tray()`, `in_tray()`, `notify(title, text)`,
  `poll_tray()`, `close()`, `is_closed()`.
* **No WebView2 runtime**: `app.available()` is false and
  `app.unavailable_message()` is the sentence to print; `run` returns 0 at once
  instead of a COM failure.
* `App.create_page(name, title, html, w, h, hidden)` shows your own page
  (`hidden` keeps the window out of sight for tests); `app.bridge_script()` is
  the page-side `window.mkod`. Test: `tests/system/app_framework_test.mkod`
  (`mkod_e2e_app_framework`); example: `examples/desktop_app.mkod`.

### 14.z `std.tray` - tray icon, autostart, single instance (MKOD 1.0.7)

```mkod
import std.tray as tray

if !tray.single_instance("my_app"):
    print_line("already running")
    return 0
var icon = tray.Tray.create("My app", "")       // "" = default icon
icon.add_item(1, "Show window")
icon.add_separator()
icon.add_item(2, "Quit")
icon.notify("My app", "Running in the notification area")
while running:
    let event = icon.poll()                     // 0 = nothing happened
    if event == tray.EVENT_ACTIVATE:            // left click on the icon
        ...
    elif event >= tray.MENU_BASE:               // menu entry: event - 1000
        let id = tray.menu_id(event)
```

* `Tray.create(tooltip, icon_path)`, `valid()`, `set_tooltip`, `set_icon`,
  `add_item(id 1..999, label)`, `add_separator()`, `clear_menu()`, `notify`,
  `poll()`, `close()`. A left click reports `EVENT_ACTIVATE` (1), a click on a
  notification `EVENT_NOTIFY_CLICK` (2), a menu entry `1000 + id`.
* `autostart_enable(name, command)` / `autostart_disable(name)` /
  `autostart_enabled(name)` use
  `HKCU\Software\Microsoft\Windows\CurrentVersion\Run` (no administrator
  rights); `command` is the full command line.
* `single_instance(name)` takes a named mutex: the first copy gets true, a
  second one false; `release_instance()` releases it (the process exit does too).
* `Tray.notify` raises a Windows 10/11 notification through the tray icon.
* Test: `tests/system/tray_test.mkod` (`mkod_e2e_tray`).


### 14.47 `std.imgui` - Dear ImGui (MKOD 1.0.7)

Dear ImGui, the original C++ library (github.com/ocornut/imgui 1.93.1, MIT),
vendored in `runtime/third_party/imgui` with its licence and linked into
`mkod_rtlib.lib` and `mkod_rt.dll`: a program installs nothing, and there is no
cimgui, no .NET and no DLL of its own. The platform backend is
`imgui_impl_win32` (mouse, wheel, keyboard, text including Cyrillic, DPI, window
resize). The renderer backend is the one of the `std.gfx3d` device the interface
is attached to - Direct3D 11, Direct3D 12, Vulkan (`IMGUI_IMPL_VULKAN_NO_PROTOTYPES`,
entry points loaded at run time through `vkGetInstanceProcAddr`) or OpenGL 3 - so
the interface is one more pass of a frame the program already renders.

```mkod
import std.gfx3d as g3d
import std.imgui as ui

var device = g3d.Device.open_window(1024, 640, "MKOD ImGui")
var imgui = ui.Context.create(device)
var spinning = true
var speed: f32 = 45.0
while !device.closed():
    device.begin(g3d.rgb(18, 22, 34))
    // ... 3D draws ...
    if imgui.new_frame():
        if imgui.begin("Panel"):
            imgui.checkbox("spinning", spinning)
            imgui.slider_f32("degrees per second", speed, 0.0, 180.0)
            imgui.end()
        imgui.render()
    device.end()
    device.pump()
imgui.close()
device.close()
```

* **A frame, in this order.** `device.begin(colour)`, the 3D draws, ...
  `imgui.new_frame()`, the windows, `imgui.render()`, `device.end()`. `render`
  draws into the colour target of the device, before `end` presents it; on
  Direct3D 12 it records into the open command list and on Vulkan it draws inside
  the open render pass. With the HDR post chain on (`device.post(true)`,
  §14.ai) the draw data is captured and drawn from `device.end()` after the
  chain, into the final 8-bit target, so the interface is not tonemapped or
  blurred and the frame order stays the same.
* **Lifecycle.** `ui.Context.create(device)`, `valid()`, `last_error()`,
  `new_frame()`, `render()`, `close()`. One context per program: a second
  `create` while one is alive is refused (and says so). `close` releases the
  platform and renderer backends; closing the device without closing the context
  releases the same things. The first frame of a context only builds the font
  atlas, so the picture appears from the second frame on.
* **Values by reference.** Every widget that edits a value takes it as `ref`
  (§5.3) and returns `true` when the user changed it in this frame:
  `checkbox(label, value)` takes `value: ref bool`, `slider_f32(label, value,
  low, high)` takes `value: ref f32`, `combo(label, current, items)` takes
  `current: ref i32`. `input_text(label, text: ref str)` copies the string
  through a buffer of the context, so nothing dangles and nothing leaks.
* **The `end*` rule.** Every `begin*` returns `true` when it opened and the
  matching `end*` is called only then. `begin`, `begin_child`, `begin_table` and
  `begin_tab_bar` also close themselves when they return `false`, so a frame
  never stays unbalanced.
* **Windows and layout.** `begin(title)`, `begin_open(title, open)`,
  `begin_at(title, x, y, w, h)`, `begin_at_open(title, x, y, w, h, open)`, `end`,
  `begin_child(id, w, h)` / `end_child`, `same_line()`, `same_line_at(dx)`,
  `new_line()`, `separator()`, `separator_text(text)`, `spacing()`, `indent(w)` /
  `unindent(w)`, `columns(count)` / `columns_id(count, id)` / `next_column()` /
  `end_columns()`, `begin_table(id, count)` / `table_setup_column(label)` /
  `table_headers_row()` / `table_next_row()` / `table_next_column()` /
  `end_table()`, `begin_tab_bar(id)` / `begin_tab_item(label)` /
  `end_tab_item()` / `end_tab_bar()`, `tree_node(label)` /
  `tree_node_open(label, open)` / `tree_pop()`, `begin_menu_bar()` /
  `end_menu_bar()` / `begin_menu(label)` / `end_menu()` / `menu_item(label)` /
  `menu_item_shortcut(label, shortcut)` / `menu_item_disabled(label)` /
  `menu_toggle(label, checked)`, `open_popup(id)` / `begin_popup(id)` /
  `end_popup()`, `begin_tooltip()` / `end_tooltip()`, `selectable(label)`,
  `selectable_selected(label, selected)`.
* **Widgets.** `text`, `text_colored(r, g, b, a, text)`, `text_wrapped`,
  `bullet_text`, `label_text(label, text)`, `button`, `small_button`,
  `button_size(label, w, h)`, `checkbox`, `radio(label, value, option)`,
  `slider_i32`, `slider_f32`, `drag_i32(label, value, speed)`, `drag_f32`,
  `input_i32`, `input_f32`, `input_text`, `combo`, `listbox(label, current, items,
  height)`, `color_edit(label, r, g, b, a)`, `color_picker(...)`,
  `progress_bar(fraction, w, h, overlay)`, `image(texture, w, h)`,
  `image_uv(texture, w, h, u0, v0, u1, v1)`, `plot_lines(label, values, overlay)`,
  `plot_histogram(label, values, overlay)`.
* **Items.** `combo`, `listbox` and the plots take a `[str]` / `[f32]` array;
  float literals in an array need `as f32` (`var line: [f32] = [0.5 as f32,
  1.0 as f32]`).
* **`image`.** A `std.gfx3d.Texture` drawn by the interface - the same GPU texture
  the scene samples: its shader resource view on Direct3D 11, a descriptor of
  Dear ImGui's own heap on Direct3D 12, `ImGui_ImplVulkan_AddTexture` on Vulkan,
  the GL texture name on OpenGL. The texture must outlive the frames that draw it.
* **Style.** `style_dark()`, `style_light()`, `set_color(index, r, g, b, a)`,
  `push_color(index, r, g, b, a)` / `pop_color(count)`, `color(index, r, g, b, a)`
  to read one, `set_var`, `push_var`, `push_var2(index, x, y)` (the two-number
  ones: padding, spacing, alignment) and `pop_var(count)`. The indices are the
  `COL_*` and `VAR_*` constants of the module (`COL_TEXT`, `COL_WINDOW_BG`,
  `COL_BUTTON`, `COL_FRAME_BG`, `VAR_ALPHA`, `VAR_FRAME_PADDING`,
  `VAR_ITEM_SPACING`, ...).
* **Fonts.** `font(path, size, cyrillic) -> bool` loads a TrueType file (for
  example `"C:\\Windows\\Fonts\\segoeui.ttf"`); with `cyrillic = true` the
  Cyrillic block U+0400..U+04FF and the typographic dashes and quotes are added to
  the Latin ranges. `default_font()` goes back to the built-in font,
  `set_font_scale(scale)` / `font_scale()` scale all fonts, `font_size()` is the
  height of the current one in pixels.
* **Input and timing.** `want_capture_mouse()` and `want_capture_keyboard()` tell
  a game that the interface owns the mouse or the keyboard this frame - the
  window procedure hands the messages to Dear ImGui first, so a click on a panel
  never reaches the game; `display_width()`/`display_height()`, `delta_time()`,
  `framerate()`, `mouse_x()`/`mouse_y()`, `mouse_down(button)` (0 left, 1 right,
  2 middle), `dpi_scale()`.
* **DPI.** Creating a context for a visible device makes the process DPI aware
  and scales the style and the fonts by the monitor scale, so the window is in
  physical pixels and the text stays crisp on a 150% display.
* **No docking, no multi-viewport.** They live in the docking branch of Dear
  ImGui; the runtime vendors the release, so `ImGuiConfigFlags_DockingEnable` and
  platform windows do not exist here. Everything else of the release is available.
* **No files.** `io.IniFilename` is cleared: the layout of the windows is not
  saved between runs and nothing is written next to the program.
* **One build, four backends.** The same program runs on the native and the MSVC
  backend and with `--link=static` and `--link=dll`.
* **Tests and example.** `tests/graphics/imgui_test.mkod` (`mkod_imgui`): every
  backend that can start attaches Dear ImGui to an invisible device, draws a frame
  with every kind of widget, reads the pixels back (the interface has to paint
  over the clear colour - checked with the post chain off and on), and checks
  that values passed by reference come back unchanged; `tests/graphics/imgui_stress.mkod` renders 1000 frames under
  `markk run --memory-report` and the allocation counters have to stay flat;
  `examples/imgui_demo.mkod` is a spinning cube with a control panel
  (`--backend vulkan` picks a backend, `--frames n` stops after n frames).

### 14.aa `std.assets` - game assets (MKOD 1.0.7)

Two loaders compiled into the runtime (`mkod_rtlib.lib` / `mkod_rt.dll`), so a
program installs nothing:

* **glTF 2.0 and GLB models** - cgltf 1.15 (github.com/jkuhlmann/cgltf, MIT),
  vendored in `runtime\third_party\cgltf` with its `LICENSE`;
* **images** - stb_image 2.34 and stb_image_write 1.19
  (github.com/nothings/stb, public domain / MIT), vendored in
  `runtime\third_party\stb` with their `LICENSE`: PNG, JPEG, BMP, TGA, GIF, PSD
  and HDR, decoded to RGBA8.

```mkod
import std.assets as assets
import std.gfx3d as g3d

let image = assets.Image.load("assets\\brick.png")      // RGBA8
let model = assets.Model.load("assets\\crate.gltf")     // glTF 2.0 / GLB
let mesh = model.mesh(0).to_gfx(device)                 // std.gfx3d.Mesh
let texture = image.to_texture(device)                  // std.gfx3d.Texture
device.draw(mesh, texture)
```

Free functions and constants:

| Name | Meaning |
| --- | --- |
| `last_error() -> str` | why the last call failed (`""` after a success) |
| `SLOT_BASE_COLOR`, `SLOT_NORMAL`, `SLOT_METALLIC_ROUGHNESS`, `SLOT_EMISSIVE`, `SLOT_OCCLUSION` | the texture slots of a material |
| `ALPHA_OPAQUE`, `ALPHA_MASK`, `ALPHA_BLEND` | the alpha modes of a material |
| `JOB_LOADING`, `JOB_READY`, `JOB_FAILED` | the states of a load job |
| `PATH_TRANSLATION`, `PATH_ROTATION`, `PATH_SCALE` | what an animation track drives (0, 1, 2) |
| `INTERPOLATION_LINEAR`, `INTERPOLATION_STEP`, `INTERPOLATION_CUBIC` | how an animation track interpolates between its keys (0, 1, 2) |

`Image` - an image decoded to RGBA8 (`width * height * 4` bytes, row 0 at the
top):

| Method | Meaning |
| --- | --- |
| `Image.load(path) -> Image` | decodes a PNG/JPEG/BMP/TGA/GIF/PSD/HDR file |
| `Image.decode(bytes: [u8]) -> Image` | decodes an image held in memory |
| `valid() -> bool`, `width`, `height`, `channels() -> i32` | always 4 channels |
| `pixel(x, y) -> i64` | `0xAARRGGBB` (the packing of `gfx3d.rgb`), `-1` outside |
| `fill(color: i32)`, `save_png(path) -> bool`, `rgba() -> ptr` | edit, write, raw bytes |
| `to_texture(device: g3d.Device) -> g3d.Texture` | uploads the pixels |
| `close()` | frees the pixels |

`Model` - a loaded glTF 2.0 / GLB file. One `Mesh` per glTF primitive, so a
material never spans two draws.

| Method | Meaning |
| --- | --- |
| `Model.load(path) -> Model` | parses `.gltf` or `.glb` (buffers, data: URIs, embedded images) |
| `valid() -> bool`, `close()` | lifetime |
| `mesh_count()`, `mesh(i) -> Mesh` | the primitives |
| `material_count()`, `material(i) -> Material` | the materials |
| `node_count()`, `node(i) -> Node`, `root_count()`, `root(slot) -> i32` | the scene graph |
| `animation_count()`, `animation(i) -> Animation` | the clips |
| `player() -> Player` | an animation player for the clips of this model |
| `image_count()`, `image(i) -> ImageRef` | the images |
| `skin_count()`, `joint_count()` | skinning data |
| `generator() -> str`, `path() -> str` | what the file says, where it came from |
| `extension_count()`, `extension(i) -> str` | `extensionsUsed` |


`Mesh` (a glTF primitive):

| Method | Meaning |
| --- | --- |
| `name() -> str`, `vertex_count()`, `index_count()`, `triangle_count()` | what it is |
| `material() -> i32` | material index, `-1` when the primitive has none |
| `bounds() -> [f64]` | min x, min y, min z, max x, max y, max z |
| `skinned() -> bool`, `joints() -> ptr f32`, `weights() -> ptr f32` | JOINTS_0 / WEIGHTS_0 |
| `positions() -> ptr f32`, `normals() -> ptr f32`, `uvs() -> ptr f32`, `indices() -> ptr u32` | the arrays (normals are computed when the file has none) |
| `to_gfx(device: g3d.Device) -> g3d.Mesh` | copies the primitive into a `std.gfx3d` mesh and uploads it |

`Material` (the glTF metallic-roughness model):

| Method | Meaning |
| --- | --- |
| `name() -> str` | |
| `color() -> [f64]` | base colour r, g, b, a (0..1) |
| `metallic() -> f64`, `roughness() -> f64`, `emissive() -> [f64]` | PBR factors |
| `texture(slot) -> str` | the URI resolved against the model's folder (`""` when empty or embedded) |
| `image(slot) -> i32` | the image index, `-1` when the slot is empty |
| `alpha_mode() -> i32`, `alpha_cutoff() -> f64`, `double_sided() -> bool` | |

`Node` - one node of the scene graph; `world` is already multiplied through the
parents, in the row-vector convention of `std.gfx3d` (translation in row 3):

| Method | Meaning |
| --- | --- |
| `name() -> str`, `parent() -> i32` (`-1` for a root) | |
| `mesh() -> i32`, `primitives() -> i32` | the primitives are `mesh()` .. `mesh() + primitives() - 1` |
| `child_count()`, `child(slot) -> i32`, `skin() -> i32` | |
| `local() -> [f64]`, `world() -> [f64]` | 16 values, row-major |
| `apply(device: g3d.Device)` | loads `world()` into the device's model matrix |

`Animation` - one clip, readable key by key:

| Method | Meaning |
| --- | --- |
| `name() -> str`, `duration() -> f64` (seconds), `channels() -> i32` | what the clip is |
| `track_count() -> i32` | one track per (node, path) channel |
| `track_node(track) -> i32` | the node the track drives, `-1` outside |
| `track_path(track) -> i32` | `PATH_TRANSLATION` / `PATH_ROTATION` / `PATH_SCALE` |
| `track_interpolation(track) -> i32` | `INTERPOLATION_LINEAR` / `_STEP` / `_CUBIC` |
| `track_key_count(track) -> i32` | how many keys the track has |
| `track_key_time(track, key) -> f64` | the time of a key in seconds |
| `track_key_value(track, key) -> [f64]` | 3 values (translation, scale) or 4 (rotation quaternion x, y, z, w) |

`Player` - plays the clips of a model, one at a time, with cross-fades:

```mkod
let model = assets.Model.load("assets\\robot.gltf")
let mesh = model.mesh(0).to_gfx(device)  // once, not every frame
var player = model.player()              // borrows the model: close it first
player.play(0, 0.0)                      // clip 0 from its first frame, no fade
// ... every frame:
player.update(dt)                        // advance the time and sample the pose
player.apply(device, 0)                  // the node's pose matrix -> device
device.draw(mesh, texture)
player.play(1, 0.25)                     // cross-fade to clip 1 over 0.25 s
player.close()
mesh.close()
model.close()
```

| Method | Meaning |
| --- | --- |
| `Player.create(model) -> Player`, `model.player() -> Player` | the player of a model |
| `valid() -> bool`, `close()` | lifetime (close the player before the model) |
| `play(clip, blend) -> bool` | starts `clip` from its first frame; `blend` seconds of cross-fade from the clip that was playing (`0.0` cuts) |
| `update(dt) -> bool` | advances the clip by `dt` seconds and evaluates the pose |
| `stop(blend) -> bool` | stops the clip, fading back to the rest pose over `blend` seconds |
| `set_time(seconds) -> bool`, `set_speed(speed)`, `set_looping(on)` | seek, playback rate (1.0 by default), loop at the end (on by default) |
| `clip() -> i32`, `from_clip() -> i32` | the clip playing / the clip fading out, `-1` when there is none |
| `blending() -> bool`, `blend_left() -> f64` | a cross-fade is running / the seconds it still needs |
| `time() -> f64`, `duration() -> f64` | position and length of the playing clip |
| `node_matrix(node) -> [f64]` | the world matrix of a node for the pose of the last `update` (16 values, row-major, the layout of `Node.world`) |
| `apply(device, node)` | loads that matrix into the model matrix of `device` |

The blend mixes translations and scales linearly and rotations along the
shortest arc; a key with `INTERPOLATION_STEP` holds its value until the next
one.

`ImageRef` - `name() -> str`, `path() -> str`, `bytes() -> [u8]` (the bytes of an
embedded image), `decode() -> Image` (from the bytes when embedded, from the file
otherwise).

Asynchronous loading - `Job` runs the parse on a worker thread:

```mkod
var job = assets.Job.model_async("assets\\level.gltf")
while !job.ready() && !job.failed():
    device.pump()                    // keep the frame loop running
if job.ready():
    let level = job.take_model()     // the caller now owns the model
job.close()
```

| Method | Meaning |
| --- | --- |
| `Job.model_async(path) -> Job`, `Job.image_async(path) -> Job` | start a worker |
| `state() -> i32`, `pending()`, `ready()`, `failed()` | `JOB_LOADING` / `JOB_READY` / `JOB_FAILED` |
| `wait()` | blocks until the worker has finished |
| `error() -> str` | why it failed |
| `take_model() -> Model`, `take_image() -> Image` | the result, invalid while loading or on failure |
| `close()` | joins the worker and releases the job |

`std.assets` also drives the `std.gfx3d` fast paths added in 1.0.7:
`gfx3d.Mesh.add_arrays(positions, normals, uvs, vertex_count, indices,
index_count)` appends a whole primitive in one call, and
`gfx3d.Texture.from_rgba(device, width, height, ptr)` uploads an RGBA8 buffer.

Note: the native backend has no fixed-size arrays - `[T; N]` behaves like a
dynamic array there and indexing it panics - so `std.assets` returns the small
value sets as `[f64]` arrays built component by component.


### 14.ab `std.gfx3d` - lighting, culling, batching and particles (MKOD 1.0.7)

The lighting additions live in the same `Device` and work on all four backends
(Direct3D 11, Direct3D 12, Vulkan, OpenGL); the default shader carries both
paths and the program picks one per draw. The shadow map, skybox, skinning and
HDR post chain of the same release are in §14.ai.

**The physically based path** (`device.pbr(true)`) is Cook-Torrance with a GGX
distribution, Schlick Fresnel and Smith visibility, one directional light, up
to eight point lights, an ambient term, a metallic-roughness material and an
emissive colour:

```mkod
device.pbr(true)
device.tint(0.8, 0.15, 0.12)            // base colour
device.material(0.0, 0.6)               // metallic 0 = dielectric, roughness 0.6
device.emissive(0.0, 0.0, 0.0)          // light the surface gives off itself
device.light(0.3, -1.0, -0.4, 0.05, 1.0, 0.97, 0.9, 2.2)   // dir, ambient, rgb, intensity
device.point_light(0, 1.0, 1.2, 0.0, 6.0, 1.0, 0.55, 0.2, 6.0)  // x, y, z, radius, rgb, intensity
device.draw_solid(mesh)
```

| Method | Meaning |
| --- | --- |
| `pbr(on: bool)` | `false` (default) = the classic lambert path, `true` = PBR |
| `material(metallic, roughness)` | 0/1 metallic, 0 = mirror .. 1 = rough |
| `emissive(r, g, b)` | colour added after the lighting |
| `point_light(index, x, y, z, radius, r, g, b, intensity)` | point light 0..7, falls to zero at `radius`; true when set |
| `clear_lights()`, `point_light_count() -> i32` | drop / count the point lights |
| `visible_box(min_x, min_y, min_z, max_x, max_y, max_z) -> bool` | frustum culling: is the box at least partly inside the view volume of the current camera? |
| `draw_instanced(mesh, texture, matrices, count) -> i32` | draw `mesh` once per 16-float row-major matrix |
| `draw_instanced_solid(mesh, matrices, count) -> i32` | the same without a texture |

The point lights work in the classic path too (a lambert term with the same
falloff), so a program that does not switch to PBR still gets them. `ambient`
is the `w` of `device.light` and `intensity` its `a`, as before.

**`gfx3d.Batch`** collects instance transforms and draws them in one call:

```mkod
var tiles = gfx3d.Batch.create()
for x in 0..5:
    tiles.add(x * 1.0, -1.0, 0.0, 0.0, 1.0)     // x, y, z, yaw in degrees, scale
tiles.add_matrix(node.world())                   // or a full 16-value matrix
tiles.draw_solid(device, mesh)                   // or tiles.draw(device, mesh, texture)
```

`create()`, `add(x, y, z, yaw_degrees, scale)`, `add_matrix([f64])`,
`count() -> i32`, `clear()`, `draw(device, mesh, texture) -> i32`,
`draw_solid(device, mesh) -> i32`. The device's own model matrix is restored
after the batch, and `add_matrix` takes the same row-major layout as
`device.model_row` and `assets.Node.world()`.

**`gfx3d.Particles`** is a CPU particle system drawn through the batch path:

```mkod
var sparks = gfx3d.Particles.create(256)
sparks.set_gravity(6.0)
sparks.spawn(0.0, 1.8, 0.0, 0.5, 1.6, -0.3, 1.4, 0.05)  // pos, vel, life, half size
sparks.update(1.0 / 60.0)                                // semi-implicit Euler, drops the dead
sparks.draw(device, quad)                                // one instance per particle
```

`create(capacity)`, `set_gravity(g)`, `spawn(x, y, z, vx, vy, vz, life, size)`,
`update(dt)`, `count() -> i32`, `clear()`, `draw(device, mesh) -> i32`. Each
particle is one instance of `mesh` scaled by its size, which shrinks as the
particle ages; the colour is the device tint.

Helpers: `gfx3d.cos_deg(degrees)`, `gfx3d.sin_deg(degrees)` and
`gfx3d.translation_matrix(x, y, z) -> [f64]`.

Not in 1.0.7: shadow maps, skyboxes and post-processing passes. A shadow can be
approximated by drawing the scene a second time, but the default shader has no
depth-only pass and no shadow sampler; `std.gfx3d` also has no cubemap.


### 14.ac `std.audio` - audio engine (MKOD 1.0.7)

miniaudio (github.com/mackron/miniaudio, public domain / MIT-0) is vendored in
`runtime\third_party\miniaudio` with its `LICENSE` and compiled into
`mkod_rtlib.lib` / `mkod_rt.dll`: WAV, FLAC, MP3 and OGG Vorbis decoding, a
mixer that sums every voice, and 3D positioning. Nothing is installed and no
audio library is linked.

```mkod
import std.audio as audio

let music = audio.Sound.load("music\\theme.ogg")
music.set_loop(true)
music.play()
let shot = audio.Sound.load("sfx\\shot.wav")
shot.set_spatial(true)
shot.set_position(3.0, 1.0, 0.0)
shot.play()                       // a second voice of the same clip
audio.listener(0.0, 1.7, 0.0)     // the ear
```

Free functions:

| Name | Meaning |
| --- | --- |
| `available() -> bool` | the machine has an output device (the engine is created on first use) |
| `master_volume(volume: f64)` | the mixer's master volume, 1.0 is the default |
| `listener(x, y, z)` | places the ear for every spatial voice |
| `last_error() -> str` | why the last call failed |

`Info` - the format and the length of a file without an output device:

| Method | Meaning |
| --- | --- |
| `Info.probe(path) -> Info` | reads a WAV/FLAC/MP3/OGG header |
| `seconds`, `sample_rate`, `channels`, `valid() -> bool` | |

`Sound` - a decoded clip; `play` starts a new voice every time, so the same
clip overlaps with itself (that is the mixing):

| Method | Meaning |
| --- | --- |
| `Sound.load(path) -> Sound` | decodes the whole file into memory |
| `valid() -> bool`, `close()` | lifetime |
| `play() -> bool` | starts one more voice; false without an output device |
| `play_loop() -> bool` | the same with the loop flag on |
| `stop()` | stops every voice of the clip |
| `playing() -> bool`, `voices() -> i32` | is it sounding / how many voices are alive |
| `set_volume(v)`, `volume() -> f64` | 0.0 .. 1.0 |
| `set_pan(p)` | -1.0 left, 0.0 centre, 1.0 right (a non-spatial voice) |
| `set_pitch(p)` | 1.0 normal, 2.0 an octave up |
| `set_loop(on: bool)` | |
| `set_spatial(on: bool)`, `set_position(x, y, z)` | 3D: the voice is heard from `listener`, attenuated by distance |
| `seconds() -> f64`, `sample_rate() -> i32`, `channels() -> i32` | the clip |

The engine is created on the first call that needs it. When the machine has no
output device `available()` is false, `play()` returns false and every other
call is a no-op, so a game keeps running without sound. `std.media` (the older
`PlaySound` wrapper) is still there for one-shot system sounds.


### 14.ad `std.physics` - rigid-body physics on Jolt (MKOD 1.0.7)

The world runs on **Jolt Physics** (github.com/jrouwe/JoltPhysics, MIT),
vendored in `runtime/third_party/jolt` and compiled into the runtime library, so
a program installs nothing. What the world gives you: boxes, spheres, capsules,
convex hulls and triangle meshes; rotations (a quaternion and the Euler angles
`std.engine` uses); joints (fixed, hinge with limits, point, distance); sensor
triggers; raycasts; and a character controller built on Jolt's
`CharacterVirtual`.

```mkod
import std.physics as physics

var world = physics.World.create()                              // gravity (0, -9.81, 0)
let floor = world.add_solid(0.0, -0.5, 0.0, 20.0, 0.5, 20.0, 0.0)   // mass 0 = static
let crate = world.add_box(0.0, 3.0, 0.0, 0.5, 0.5, 0.5, 2.0, 0.1, 0.5, false)
world.step(1.0 / 60.0)
let hit = world.raycast(0.0, 5.0, 0.0, 0.0, -1.0, 0.0, 50.0)
print_line("y={world.y(crate)} rz={world.rotation_z(crate)}")
```

Free items: `last_error() -> str`, `Hit` (`body`, `distance`, `nx`, `ny`, `nz`,
`valid() -> bool`), `HIT_SOMETHING = 1`, `HIT_GROUND = 2`.

`World`:

| Method | Meaning |
| --- | --- |
| `World.create()`, `World.create_gravity(gx, gy, gz)` | a world (earth gravity / your own) |
| `valid()`, `close()` | lifetime |
| `step(dt: f64)` | one Jolt update (a fixed 1/60 step is stable) |
| `body_count() -> i32` | bodies are addressed by index 0 .. count-1 |
| `add_box(x, y, z, hx, hy, hz, mass, restitution, friction, trigger: bool) -> i32` | centre, half extents, mass in kg (0 = static), bounce, friction, trigger |
| `add_solid(x, y, z, hx, hy, hz, mass) -> i32` | the same with restitution 0.2 and friction 0.5 |
| `add_sphere(x, y, z, radius, mass, restitution, friction, trigger: bool) -> i32` | |
| `add_capsule(x, y, z, half_height, radius, mass, restitution, friction, trigger: bool) -> i32` | `half_height` is the cylinder part |
| `add_hull(points: [f64], x, y, z, mass, restitution, friction, trigger: bool) -> i32` | a convex hull of the (x, y, z) triples, at least four; the points are relative to the body |
| `add_mesh(vertices: [f64], indices: [i32], x, y, z, friction) -> i32` | a static triangle-mesh collider (level geometry); the triangles are one-sided - wind them counter-clockwise seen from the side that collides |
| `x(i)`, `y(i)`, `z(i)`, `set_position(i, x, y, z)` | the position of a body |
| `rotation_x(i)`, `rotation_y(i)`, `rotation_z(i)`, `set_rotation(i, rx, ry, rz)` | the rotation in degrees, in the order `std.engine` composes a Transform (X, then Y, then Z) |
| `quaternion(i) -> [f64]`, `set_quaternion(i, w, x, y, z)` | the same rotation as a unit quaternion |
| `velocity_x/y/z(i)`, `set_velocity(i, vx, vy, vz)` | linear velocity |
| `angular_velocity_x/y/z(i)`, `set_angular_velocity(i, wx, wy, wz)` | angular velocity in rad/s |
| `apply_impulse(i, x, y, z)`, `apply_torque_impulse(i, x, y, z)` | dv = impulse / mass, dw from the inertia tensor |
| `grounded(i) -> bool`, `is_static(i) -> bool`, `is_trigger(i) -> bool` | state right now (`grounded` is a short ray down from the centre) |
| `gravity_x()`, `gravity_y()`, `gravity_z()` | the gravity of the world |
| `raycast(ox, oy, oz, dx, dy, dz, max_distance) -> Hit` | the nearest solid body hit (triggers are skipped), `hit.body == -1` on a miss |
| `move_character(i, dx, dy, dz) -> i32` | moves the body as a Jolt `CharacterVirtual` capsule (the round part is the smaller horizontal half extent, the rest is the cylinder): it slides along walls, walks up small steps, stops on slopes; the result is a mask of `HIT_SOMETHING` and `HIT_GROUND` |
| `overlap_count(i) -> i32`, `overlap_body(i, slot) -> i32`, `overlaps_any(i) -> bool` | the bodies overlapping `i` right now (a shape query, no step needed) |
| `add_fixed_joint(a, b) -> i32` | welds two bodies at the pose they have now |
| `add_hinge_joint(a, b, px, py, pz, ax, ay, az, min_degrees, max_degrees) -> i32` | a hinge around the axis through the point; pass `min_degrees >= max_degrees` for a free hinge |
| `add_point_joint(a, b, px, py, pz) -> i32` | a ball joint |
| `add_distance_joint(a, b, px, py, pz, min_distance, max_distance) -> i32` | a rope |
| `joint_count() -> i32` | how many joints the world holds (a negative `add_*_joint` is a failure: `last_error()` says why) |

A trigger (`trigger = true`) is a Jolt sensor: it never collides and only
reports what overlaps it, which is how a game detects a player walking into a
room or a pickup zone. Two object layers exist (static/triggers and moving
bodies) with a broadphase on top; the world holds up to 4096 bodies. Jolt runs
in single precision with a process-wide temp allocator (16 MB) and a job system
of up to four threads, created with the first world. Known limits of the
binding: bodies cannot be removed once added, the character controller is a
capsule only, and there is no serialization of the world.

`examples\physics_demo.mkod` drops crates, balls, a capsule and a convex hull on
a floor, puts a box on a triangle mesh, swings a hinged pendulum and walks a
character into a wall. `tests\std\physics_test.mkod` checks the rest on native,
msvc static and msvc dll (`tests\integration\test_physics.ps1`).


### 14.ae `std.engine` - the game layer (MKOD 1.0.7)

Written in MKOD on top of `std.gfx3d`, `std.physics`, `std.devices` and
`std.json`: the pieces a game loop is made of, so a game does not repeat them.
Every line is in `std\engine.mkod`.

```mkod
import std.engine as engine

var scene = engine.Scene.create()
let floor = scene.add("floor")
scene.set_mesh(floor, cube)
scene.set_scale(floor, 12.0, 1.0, 12.0)
let crate = scene.add("crate")
scene.set_mesh(crate, cube)
scene.set_tag(crate, "crate")
scene.set_body(crate, body)          // the index in a std.physics world

var input = engine.InputMap.create()
input.bind_key("jump", 32)           // space
input.bind_mouse("fire", 0)          // left button
input.bind_gamepad("jump", 2048)     // A = 0x1000
var clock = engine.FixedStep.create(60)

while !device.closed():
    input.poll()                     // reads the gamepad, keeps the last buttons
    let steps = clock.advance(1.0 / 60.0)
    var i = 0
    while i < steps: world.step(clock.step_seconds()); i += 1
    scene.sync_from_physics(crate, world)
    walk += input.axis_x(device) * 4.0 * clock.step_seconds()
    if input.pressed(device, "jump"): ... jump ...
    camera.orbit(0.0, 0.5, 0.0, 7.5, yaw, -12.0)
    camera.apply(device)
    device.begin(g3d.rgb(10, 12, 18))
    scene.draw(device)               // returns how many objects it drew
    device.end()
    device.pump()
```

`Transform` - `create()`, fields `x y z`, `rx ry rz` (degrees, applied X then Y
then Z), `sx sy sz`; `matrix() -> [f64]` (16 row-major values, the layout
`gfx3d.Device.model_row` and `gfx3d.Batch.add_matrix` take) and
`apply(device)` which loads it into the model matrix.

`Scene` and `Object`:

| Method | Meaning |
| --- | --- |
| `Scene.create()` | an empty scene, `gravity = 9.81` |
| `add(name) -> i32` | adds an object at the origin with no mesh; returns its index |
| `count() -> i32`, `find(name) -> i32`, `find_tag(tag) -> i32` | size and lookup (-1 when missing) |
| `set_mesh(i, mesh)`, `set_texture(i, texture)` | the `std.gfx3d` handles to draw (resources stay owned by the game) |
| `set_tag(i, tag)`, `set_visible(i, visible)` | a label for gameplay ("enemy", "pickup") and visibility |
| `set_position(i, x, y, z)`, `set_rotation(i, rx, ry, rz)`, `set_scale(i, sx, sy, sz)` | the transform |
| `set_body(i, body)`, `body(i) -> i32` | the `std.physics` body index (-1 when none) |
| `position(i) -> [f64]` | `[x, y, z]` of the object |
| `set_parent(i, parent) -> bool`, `parent_of(i) -> i32`, `children_of(i) -> [i32]` | the hierarchy: a child is drawn with the matrix of its parents; `parent` is -1 for a root, object 0 always stays a root, a cycle is refused |
| `world_matrix(i) -> [f64]`, `world_position(i) -> [f64]` | the transform of the object with its ancestors applied |
| `sync_from_physics(i, world)` | copies the body position and rotation into the transform |
| `add_component(i, kind) -> i32`, `component_of(i, kind) -> i32`, `has_component(i, kind) -> bool` | components: a named bag of numbers on an object ("spin", "health") |
| `set_value(component, name, value)`, `value(component, name) -> f64` | a field of a component (added on first set, 0.0 when missing) |
| `component_count() -> i32`, `component_kind(component) -> str` | the components of the scene |
| `save_prefab(i, path) -> bool`, `spawn_prefab(path, x, y, z) -> i32` | writes the object, its children and their components as a prefab; spawns a copy at (x, y, z) and returns the index of the new root (-1 on failure) |
| `draw(device) -> i32` | draws the visible objects that have a mesh with their world matrix; returns the count |
| `save(path) -> bool` | writes the scene as JSON (names, tags, transforms, gravity, body, visibility, parent, components) |
| `Scene.load(path) -> Scene` | reads it back; a missing or broken file gives an empty scene |

`Camera` - `create()`, `look_from(ex, ey, ez, tx, ty, tz)`, `orbit(target_x,
target_y, target_z, distance, yaw_degrees, pitch_degrees)` and `apply(device) ->
bool` (sets the eye, the look-at point and the 60 degree lens with near 0.1 and
far 250).

`InputMap` - actions instead of keys: `create()`, `set_gamepad(index)`,
`bind_key(action, vk)` (Windows virtual-key code), `bind_mouse(action, button)`
(0 left, 1 right, 2 middle), `bind_gamepad(action, mask)`
(`devices.BUTTON_A` and friends), `poll()` (reads the gamepad and remembers the
last buttons, so `pressed` is an edge), `down(device, action) -> bool`,
`pressed(device, action) -> bool`, and the movement axes `axis_x(device)` (A /
left = -1, D / right = +1, plus the left stick) and `axis_y(device)` (W / up =
+1, S / down = -1, plus the left stick inverted). Both axes are clamped to
-1 .. 1 and the stick gets `devices.apply_deadzone`. The gamepad half:
`gamepad_connected() -> bool`, `axis_right_x()`, `axis_right_y()` (the right
stick, -1 .. 1), `trigger_left()`, `trigger_right()` (0.0 .. 1.0) and
`rumble(left, right) -> bool` (the two motors, 0 .. 65535).

`FixedStep` - `create(hz)`, `advance(delta_seconds) -> i32` (how many fixed
steps the frame is worth, clamped to 8 so a stalled frame does not spiral),
`step_seconds() -> f64`, `alpha() -> f64` (0 .. 1, how far the frame is into the
next step), `steps_taken() -> i32`, `reset()`.

Limits of this version: components hold numbers only (no strings or object
references) and there is no removal of objects, components or prefabs; the
scene graph is a parent chain without dirty flags (every `draw` walks the
ancestors, at most 64 deep); the input map does not read text input and the
rumble is only as good as XInput on the machine. `examples\engine_demo.mkod` is
a complete looping game (crates falling on a floor, a child marker hanging from
a crate with a `spin` component, a prefab stamped into the scene, a fixed 60 Hz
clock, WASD / arrow / stick camera, `scene.draw`, JSON save and load),
`tests\std\engine_test.mkod` checks the transforms on all four backends with the
pixels read back, the scene round-trip, the hierarchy, the components, the
prefabs, the camera, the input map and the clock.


### 14.af `std.multiplayer` - multiplayer on ENet (MKOD 1.0.7)

The transport is **ENet** 1.3.18 (github.com/lsalzman/enet, MIT), vendored in
`runtime/third_party/enet` and compiled into the runtime library (the project
now enables the C language for it): a UDP protocol with reliable channels,
fragmentation and congestion control. `std\multiplayer.mkod` puts a game
protocol on top and checks every packet before it is used.

```mkod
import std.multiplayer as mp

// server
var host = mp.Host.create_server(7777, 2)
var world = mp.NetWorld.create_server(2)
world.add(1, 0.0, 0.0, 0.0, 0.0, 1)              // id, x, y, z, yaw, owner (player 1)
while true:
    var event = host.service(5)
    while event.kind != mp.EVENT_NONE:
        world.handle(host, event)                // welcome, input, RPC, join/leave
        event = host.service(0)
    world.send_snapshot(host)                    // unreliable, every tick

// client
let found = mp.discover(1000)                    // LAN lobby: [LobbyEntry]
var host = mp.Host.create_client()
let peer = host.connect("127.0.0.1", 7777)
var world = mp.NetWorld.create_client()
world.add(1, 0.0, 0.0, 0.0, 0.0, 1)
world.handle(host, host.service(5))              // the welcome arrives here
world.bind_local()                               // the object this player drives
world.send_input(host, peer, 1, 0.1, 0.0, 0.0, 30.0)   // predicts at once
world.interpolate(0.5)                           // smooths between snapshots
```

Free items: `last_error() -> str`, `EVENT_NONE = 0`, `EVENT_CONNECT = 1`,
`EVENT_DISCONNECT = 2`, `EVENT_RECEIVE = 3`, `CHANNEL_RELIABLE = 0`,
`CHANNEL_UNRELIABLE = 1`, `CHANNELS = 2`, `MAX_PACKET = 512`,
`MSG_WELCOME/JOIN/LEAVE/INPUT/STATE/RPC` (the type letters), `LOBBY_PORT = 27400`.

`Host`:

| Method | Meaning |
| --- | --- |
| `Host.create_server(port, max_clients)`, `Host.create_client()` | a server bound to a port (0 = the system picks one) or a client host |
| `valid()`, `port()`, `close()` | lifetime and the port in use |
| `connect(address, port) -> i32` | the peer id of a pending connection (-1 on failure); `EVENT_CONNECT` arrives from `service` |
| `service(timeout_ms) -> Event` | pumps the host: `Event{kind, peer, channel, size, data}` |
| `send(peer, channel, reliable, data) -> bool`, `broadcast(channel, reliable, data) -> bool` | one packet to one peer / to every peer |
| `disconnect(peer)`, `peer_connected(peer) -> bool` | closing and asking |
| `peer_count() -> i32`, `peer_at(slot) -> i32`, `peer_rtt(peer) -> i32` | who is connected and the round trip time in ms |

The wire format is one line of text per packet: `W|player|max_players` (welcome),
`J|player` / `L|player` (join, leave), `I|seq|x|y|z|yaw` (input),
`S|id,x,y,z,ry|...` (snapshot), `R|name|args` (RPC). `encode_input`,
`decode_input`, `encode_welcome`, `decode_welcome`, `encode_state`,
`decode_state`, `encode_rpc`, `decode_rpc` are public, and **every packet goes
through `allowed(text, from_server) -> bool` first**: the size must be 1 .. 512
bytes, the type must be a known one and the sender must have the right to send
it - a client may only send its own input and RPCs, only the server may send a
welcome, a join/leave, a snapshot or an RPC. `NetWorld.handle` counts what it
refuses in `packets_rejected`, drops a damaged snapshot entry without losing the
rest and never applies a state packet that came from a client.

`NetWorld` - the replicated world:

| Method | Meaning |
| --- | --- |
| `create_server(max_players)`, `create_client()` | the two roles |
| `add(id, x, y, z, ry, owner) -> i32`, `count()`, `index_of(id) -> i32` | the replicated objects; `owner` 0 is the server, 1 .. are the players |
| `set(id, x, y, z, ry)` | moves an object (the server does this every tick) |
| `handle(host, event)` | feeds an event in: welcomes a peer, assigns it a player number, applies its input to the object it owns, applies a snapshot, queues an RPC |
| `send_snapshot(host) -> bool` | the server stamps the state to every client (unreliable) |
| `broadcast_rpc(host, name, args) -> bool`, `send_rpc(host, peer, name, args) -> bool` | reliable RPCs down / up |
| `take_rpcs() -> [Rpc]` | the RPCs that arrived since the last call (`name`, `args`, `sender`, `valid`) |
| `send_input(host, peer, seq, dx, dy, dz, yaw) -> bool` | the client sends its input and **predicts** the local object at once |
| `bind_local() -> i32` | on a client: binds the object of the welcome's player number |
| `interpolate(alpha)` | moves the view from the previous snapshot to the last one (the local object is predicted, not interpolated) |
| `remove(id) -> bool` | drops one object from the view and from both snapshots (`false` when there is no such object) |
| `remove_owned(player) -> i32` | drops every object of a player and returns how many went away |

Counters a game can read: `snapshots_sent`, `snapshots_received`,
`inputs_received`, `packets_rejected`, `corrections` (a prediction that had to
snap because it was more than a metre off). Reconciliation blends a small error
away and snaps a big one.

A player who leaves takes their objects with them: `NetWorld` calls
`remove_owned` by itself - the server when a peer disconnects, before it
broadcasts the leave, and every client when the leave packet arrives - so the
world on all sides keeps the same set of objects. Call `remove(id)` or
`remove_owned(player)` yourself to drop objects of a player who is still
connected.

`Lobby` - LAN discovery: `Lobby.create(name, port, max_players)` and
`beacon(now_ms) -> bool` (a UDP datagram on port 27400, at most every 500 ms),
`discover(milliseconds) -> [LobbyEntry]` (`address`, `name`, `players`,
`max_players`, `port`).

Limits of this version: one connection per client host, the protocol is text
(no binary packing, no delta compression, no encryption or authentication beyond
the sender-rights checks), and ids are per host slot.
`examples\multiplayer_demo.mkod` is a host and a
join role for two terminals; `tests\std\multiplayer_test.mkod` has the loopback
role plus `server`, `client`, `relay` (a UDP relay that drops `--loss` percent
and delays `--delay` ms) and `garbage` roles, and
`tests\integration\test_multiplayer.ps1` runs the loopback on native, msvc
static and msvc dll and then a real session: a dedicated server, the relay with
15 % loss and 40 ms delay, two clients behind it and a garbage sender at the
port.


### 14.ag the MKOD editor and `std.editor` (MKOD 1.0.7)

The editor is an MKOD program, not a C++ tool: `examples\editor.mkod` draws its
panels with `std.imgui` and `std\editor.mkod` is the document behind them, so the
logic is testable without a window.

```mkod
import std.editor as editor

var doc = editor.Document.create(device)     // a floor and two crates
let crate = doc.add_box("crate", 0.0, 2.0, 0.0)
doc.select(crate)
doc.move_selected(0.5, 0.0, 0.0)
doc.rotate_selected(0.0, 45.0, 0.0)
doc.attach_component("spin")
doc.parent_selected(0)
doc.play()
doc.step(1.0 / 60.0)
doc.stop()
doc.save("level.json")
doc.export_prefab(crate, "crate.prefab.json")
```

`Document` (`std.editor`):

| Method | Meaning |
| --- | --- |
| `Document.create(device) -> Document` | a document with a floor slab and two crates, the first crate selected |
| `add_box(name, x, y, z) -> i32`, `add_empty(name) -> i32` | adds an object; a box carries the tag `box` and the cube mesh |
| `count() -> i32`, `select(i)`, `selected() -> i32`, `selected_name() -> str` | the selection |
| `move_selected(dx, dy, dz)`, `rotate_selected(rx, ry, rz)`, `scale_selected(factor)` | the transform gizmo of the inspector |
| `parent_selected(parent) -> bool` | hangs the selection under another object (-1 detaches) |
| `attach_component(kind) -> i32` | adds a component of `std.engine` to the selection |
| `delete_selected() -> bool` | deletes a leaf; the floor (object 0) and an object with children stay |
| `import_model(path) -> i32` | loads a glTF / GLB model with `std.assets` and adds one object per mesh |
| `play() -> bool`, `step(dt)`, `stop()` | the play mode: a `std.physics` world of the boxes, the transforms follow their bodies, Stop puts everything back |
| `save(path) -> bool`, `load(path) -> bool` | the scene as JSON (through `std.engine`) |
| `export_prefab(index, path) -> bool` | a prefab file (through `std.engine`) |
| `close()` | releases the physics world and the cube |

`examples\editor.mkod` is the window: a 3D viewport with the scene and a three
colour gizmo (red X, green Y, blue Z) at the selection, a menu bar (File: New,
Save, Load, Import model, Export prefab, Quit; Play: Play, Stop; View: Light
theme, Shadows, Skybox, Post FX) and three panels - Hierarchy (every object,
children indented, Add box /
Add empty / Delete), Inspector (name, tag, drag fields for position, rotation
and scale, the parent combo, the components and Attach component) and Scene (the
glTF path and Import, the scene and prefab paths, Save / Load / Export prefab,
Play / Stop, the counters and the status line). W / A / S / D slide the selected
object on the floor while the viewport has the keyboard. `--frames N` closes the
editor after N frames, which is how `tests\integration\test_editor.ps1` smokes
it; `tests\std\editor_test.mkod` tests the document on native, msvc static and
msvc dll.

The viewport runs the graphics stage of 1.0.7: a cubemap skybox behind the
scene, a shadow map for the directional light (the boxes cast shadows on the
floor), a small skinned ribbon above the selection that waves on two bones
(`bones` / `Mesh.skin_vertex`), and the HDR post chain (bloom, ACES tonemapping,
FXAA). The View menu switches Shadows, Skybox and Post FX on and off, and the
Scene panel shows the effects that are on (`fx: shadows skybox post`).

Limits: the gizmo is numeric drags plus the three coloured bars, not a 3D
handle grabbed with the mouse; there is no undo stack, no multi-selection, no
material or texture editing and no keyboard shortcut table; the objects of an
imported model are added flat (the glTF node hierarchy is not rebuilt).


### 14.ah the two-player 3D game (MKOD 1.0.7)

`examples\game_two_players.mkod` is the end-to-end proof that the engine pieces
fit together: `std.engine` (Scene, Camera, FixedStep), `std.physics` (Jolt),
`std.multiplayer` (ENet), `std.imgui` (HUD) and `std.gfx3d`, in one MKOD file.

```
markk run examples\game_two_players.mkod --role host
markk run examples\game_two_players.mkod --role join
```

The host is the server and player 1 in one window: it owns the physics world
(a floor, a wall, the ball, two crates and a capsule per player), steps it at
60 Hz through `FixedStep`, applies the deltas the clients asked for with
`move_character`, writes the result into `NetWorld` and stamps a snapshot every
other frame. The join is player 2: it connects over ENet, predicts its own crate
with `send_input`, interpolates the other objects with `interpolate` and sends
its kicks as an RPC (`kick`), which the server turns into an impulse on the ball
and answers with a `kicked` RPC for both players. Both windows draw the same
arena with `scene.draw(device)` and a HUD on `std.imgui` (player number, peers,
snapshots, inputs, round trip time, corrections, who kicked last).

Both windows also run the graphics stage of 1.0.7, on every backend: a cubemap
skybox behind the arena (`Texture.cubemap` + `device.skybox`), a 1024 shadow map
for the directional light (`shadows`, `shadow_size`, `shadow_box(0, 1.5, 0, 14,
0.004, 0.7)`) so the crates and the ball cast shadows on the floor, a skinned
flag that waves over the ball (`Mesh.skin_vertex` + `device.bones`, two bones
driven by `math.sin(seconds * 3.0)`) and the HDR post chain (`post_setup(1.0,
0.9, 0.35, true, true)` + `post(true)`). The HUD stays on top of the finished
image: with post on, the ImGui draw is captured and rendered after the chain
into the final 8-bit target, so the widgets are not tonemapped or blurred.

Controls: W / A / S / D move your crate, E kicks the ball. `--port P` picks the
port, `--frames N` closes the window after N frames, `--auto 1` makes the join
walk to the right by itself (the integration test uses it).
`tests\integration\test_game.ps1` runs a host and a join and checks that the
inputs of the join reach the host, that the host stamps snapshots and that the
join receives them.

Limits: the game is an arena demo, not a finished title - no menus, no round
logic or score, no animations or sound, the camera is a fixed orbit, and the
host's own player is the server (a third client cannot join, `max_players` is 2).


### 14.ai `std.gfx3d` - the graphics stage: shadows, skybox, skinning, post (MKOD 1.0.7)

The graphics stage is the same `Device` and the same four backends - nothing new
to open and no shader to load. It is `Device.shadows` / `shadow_size` /
`shadow_box`, `Device.skybox` + `Texture.cubemap`, `Device.bones` +
`Mesh.skin_vertex` / `add_skin_arrays`, and `Device.post` / `post_setup`.

```mkod
import std.gfx3d as g3d

let device = g3d.Device.open(640, 480)
var faces: [g3d.Texture]
for _i in 0..5:                                      // +X, -X, +Y, -Y, +Z, -Z
    faces.push(g3d.Texture.solid(device, 64, 64, g3d.rgb(90, 140, 220)))
let sky = g3d.Texture.cubemap(device, faces, 64)
let cube = g3d.Mesh.cube(device, 2.0)
let texture = g3d.Texture.checker(device, 64, g3d.rgb(245, 245, 250), g3d.rgb(70, 110, 190))

device.shadow_size(1024)
device.shadow_box(0.0, 1.5, 0.0, 14.0, 0.004, 0.7)   // centre, half size, bias, darkness
device.shadows(true)
device.post_setup(1.0, 0.9, 0.35, true, true)        // exposure, threshold, strength, tonemap, fxaa
device.post(true)

device.begin(g3d.rgb(18, 22, 34))
device.camera(0.0, 1.6, 3.6, 0.0, 0.0, 0.0, 55.0, 0.0, 0.1, 100.0)
device.light(0.4, 0.6, -1.0, 0.25, 1.0, 1.0, 1.0, 1.0)
device.skybox(sky)
device.draw(cube, texture)
device.end()
```

| Method | Meaning |
| --- | --- |
| `Device.shadows(on) -> bool` | the shadow map of the directional light (off by default) |
| `Device.shadow_size(size) -> bool` | the size of the map in pixels, 256 .. 4096 (1024 by default) |
| `Device.shadow_box(x, y, z, radius, bias, strength) -> bool` | the box the map covers (centre, half size), the depth bias (0.004) and how dark the shadow gets (1.0 = black) |
| `Device.skybox(cubemap) -> bool` | fills every pixel the scene left empty; draw it before or after the meshes |
| `Texture.cubemap(device, faces, face_size) -> Texture` | six square faces - +X, -X, +Y, -Y, +Z, -Z - kept as one 3x2 atlas |
| `Device.bones(matrices: ptr f32, count) -> i32` | the bone matrices of the skinned draws that follow: `count` matrices of 16 floats (row-major, translation in row 3, the layout of `model_row`), up to 64; `bones(null, 0)` turns skinning off |
| `Mesh.skin_vertex(x, y, z, nx, ny, nz, u, v, bone0..bone3, w0..w3)` | a vertex that follows up to four bones (the weights should add up to one) |
| `Mesh.add_skin_arrays(positions, normals, uvs, bones, weights, vertex_count, indices, index_count) -> bool` | the whole-primitive form: four bone indices and four weights per vertex, the arrays of a skinned glTF primitive |
| `Mesh.skinned() -> bool` | the mesh carries bone indices and weights |
| `Device.post(on) -> bool` | the HDR chain (off by default): the scene renders into a floating point target and a bright pass, two blur passes and a composite make the final image |
| `Device.post_setup(exposure, threshold, strength, tonemap, fxaa) -> bool` | the scalars of the chain: exposure (1.0), the brightness a pixel needs to bloom (1.0), how much bloom is added (0.5), the ACES tonemap (on) and FXAA (on) |

Behaviour worth knowing:

* A shadow appears one frame after its caster: the map is filled from the light
  before the frame draws. Only the directional light is shadowed.
* The skybox is a full-screen pass that tests the depth of the scene, so it
  never paints over a mesh in front of it.
* `read_pixel` reads the off-screen target after the whole frame, so with post
  on it returns the tonemapped, bloomed and anti-aliased pixel - the same
  numbers on all four backends.
* `std.imgui` on top of the chain: with post on, `imgui.render()` captures the
  draw data and the runtime renders it from `device.end()` after the chain, into
  the final 8-bit target. The frame stays `device.begin` -> 3D ->
  `imgui.new_frame` -> widgets -> `imgui.render()` -> `device.end()`, and the
  widgets are not tonemapped or blurred.

`tests\graphics\gfx3d_stage_test.mkod` (`tests\integration\test_gfx3d_stage.ps1`,
expected output `stage_ok=true`) runs the same checks on Direct3D 11, Direct3D
12, Vulkan and OpenGL: a box over a floor darkens the floor where it blocks the
light, a cubemap fills the empty pixels and never paints over a mesh, a quad
follows its bone matrix, and tonemapping, bloom and FXAA each change the image
they should. `examples\editor.mkod` and `examples\game_two_players.mkod` run the
whole stage in a window.


## 15. Diagnostics


Every diagnostic has a stable code. The ranges:

| Range | Area |
| --- | --- |
| MK1001-MK1099 | Lexer (characters, literals, indentation) |
| MK2001-MK2099 | Parser (syntax) |
| MK3001-MK3099 | Semantics and type checking |
| MK4001-MK4099 | Modules, imports, entry point |
| MK5001-MK5099 | Code generation (reserved) |
| MK6001-MK6099 | Driver, toolchain, packaging |
| MK7001-MK7099 | Warnings |

Frequent codes:

| Code | Meaning |
| --- | --- |
| MK1002 | inconsistent indentation (does not align with a block) |
| MK1003 / MK1004 / MK1005 | unterminated string / char, or char not length 1 |
| MK1006 | tab used for indentation (warning) |
| MK2001 / MK2002 / MK2003 | expected token / expected newline / unexpected token at top level |
| MK2011 | retired in 1.0.5: `interface` / `impl` are implemented (no longer reported) |
| MK2013 | malformed declaration or lambda (parameter name, `:`, missing body) |
| MK2022 | `const` without initialiser |
| MK2037 | exclusive range `..=` (use `..`) |
| MK2041 | payload pattern needs a binding name or `_` (`case Circle(2.0):` is not supported) |
| MK3001 / MK3002 | `break` / `continue` outside a loop |
| MK3003 | unknown identifier / unknown function |
| MK3004 | unknown type |
| MK3005 | assignment to immutable binding, or mutating an array on a `let` |
| MK3006 | type mismatch (expected / found) |
| MK3007 | condition or logical operand is not `bool` |
| MK3008 / MK3009 | unknown / missing struct field |
| MK3010 | value cannot be indexed |
| MK3011 / MK3012 | wrong argument count / wrong argument type |
| MK3013 | invalid `return` |
| MK3014 | duplicate declaration / shadowing in the same scope |
| MK3016 | invalid `case` pattern |
| MK3017 | operator/operand type error (also `len` on a non-container) |
| MK3018 | type has no such method, or builtin method arity/type error |
| MK3019 | a type parameter of a generic function cannot be inferred |
| MK3020 | a generic function is used as a value (it can only be called) |
| MK3022 | invalid cast |
| MK3024 | value cannot be interpolated into a string |
| MK3025 | `for` over a float range |
| MK3026 | `match` is not exhaustive |
| MK3028 | cannot infer a binding's type (add an annotation) |
| MK3029 | expected a value, found a function/type/module |
| MK3030 | empty array literal (declare `var xs: [T]`) |
| MK3031 | `new` with constructor arguments (use `new T{...}`) |
| MK3032 | type cannot be iterated with `for ... in` |
| MK3033 | fixed-array length must be a positive constant |
| MK3034 | `self` used or declared outside a method |
| MK3035 | a struct field is initialised twice in `Type{...}` |
| MK3036 | a struct does not implement a method of the interface |
| MK3037 | the value of an enum variant is not a constant integer expression |
| MK3038 | the method signature does not match the interface |
| MK3039 | `impl X for T` names something that is not an interface |
| MK3040 | `impl X for T` names something that is not a struct |
| MK3041 | `defer` expects a simple statement (a call, an assignment or a binding) |
| MK3042 | `?` applied to something that is not an `Option` or a `Result` |
| MK3043 | `?` needs the enclosing function to return the same `Option` / `Result` family |
| MK3044 | `?` cannot propagate a different error type |
| MK3045 | wrong number of type arguments (`Option` 1, `Result` 2, other types 0) |
| MK3046 | `?` inside a loop condition or a `match` expression arm |
| MK3047 | variant arity / a variant used as a value, or a value called as a constructor |
| MK3048 | a payload pattern binds a different number of values than the variant carries |
| MK3049 | `==`, `!=`, `is` or `as` on an enum that carries data (use `match`) |
| MK3070 | `await` outside an `async fn` (or `main`) |
| MK3071 | `await` applied to an expression that returns nothing |
| MK3050 | a lambda written directly as an argument of an `extern "C"` function-pointer parameter (pass a named function) |
| MK3060 | `--strict`: the address of a local escapes the function (see 12.1) |
| MK3061 | `--strict`: use of a name after `delete` (including a second `delete`) |
| MK3062 | `--strict`: one call borrows the same variable twice (`f(x, x)` with two `ref` parameters) |
| MK3063 | `--strict`: a binding that owns an object hands out its address or a raw byte pointer, so it is never released (see 12.1) |
| MK3064 | `--strict`: the result of an indirect (closure) call is an owning value nobody owns (see 12.1) |
| MK3065 | `--strict`: a global of an owning type lives until the process ends (see 12.1) |
| MK4002 / MK4003 | module not found / cyclic import |
| MK4005 / MK4008 | missing `main` / invalid `main` signature |
| MK4006 | declaration is private to its module |
| MK6001 | reserved for commands not implemented in a future build |
| MK6002 / MK6008 | bad `new` or option / cannot write project or files; MK6008 also reports an unknown version selection or an incomplete installation |
| MK6005 / MK6006 | MSVC toolchain not found / backend failure |
| MK6007 | native backend unsupported construct (e.g. legacy extern C include/link), or no backend available in `auto` |
| MK6009 | MKOD runtime library (`mkod_rtlib.lib`, `mkod_rt.lib`, `mkod_rt.dll`) not found |
| MK6010 / MK6011 | `editors install`: the extension package (`mkod-<version>.vsix`) was not found / none of the editors named with `--editors` is installed |
| MK6012 | `editors install`: the integration files of a drop-in editor (`extensions\<editor>\`) were not found next to `markk.exe` |
| MK7001 | control may reach the end of a non-void function (warning) |

Rendered form:

```
path\to\file.mkod:12:5: error MK3003: Unknown function 'prnt'.
  Suggestion: ...
```

`check` stops after analysis; `build`/`run` continue into code generation and
MSVC. Warnings do not stop a build.

## 16. Complete examples

All examples below were checked with `markk check` (MarkK 1.0.7). They are
complete files: copy them into `<name>.mkod`, run `mkod check <name>.mkod` and
then `mkod run <name>.mkod`.

### 16.1 Hello world

```mkod
import std.io

fn main() -> i32:
    let message = "Hello, MKOD!"
    print_line(message)
    return 0
```

### 16.2 Structs, enums, `match`, arrays and interpolation

```mkod
import std.io

enum Color: i32
    Red
    Green = 5

struct Counter:
    value: i32

    pub fn bump(self, by: i32) -> i32:
        self.value += by
        return self.value

    pub fn create(start: i32) -> Counter:
        return Counter{value = start}

fn describe(color: Color) -> i32:
    match color:
        case Color.Red:
            return 1
        case Color.Green:
            return 5
    return 0

fn main() -> i32:
    var counter = Counter.create(10)
    counter.bump(5)
    print(counter.value)

    var xs = [3, 1, 2]
    xs.push(5)
    xs.sort()
    print(xs.len())
    print(xs[0])

    print(describe(Color.Green))

    var sum = 0
    for x in xs:
        sum += x
    print(sum)

    let message = "value={counter.value} sum={sum}"
    print_line(message)
    return 0
```

Expected output: `15`, `4`, `1`, `5`, `11`, `value=15 sum=11`.

### 16.3 Files, arguments, INI, JSON and SHA-256

```mkod
import std.io
import std.fs as fs
import std.path as path
import std.args as args
import std.json as json
import std.ini as ini
import std.hash as hash

fn main() -> i32:
    var out_dir = args.option("--dir")
    if out_dir.len() == 0:
        out_dir = fs.temp_dir()
    if !fs.is_dir(out_dir):
        fs.mkdir(out_dir)

    let ini_path = path.join(out_dir, "settings.ini")
    var config = ini.Ini.empty()
    config.set("app", "name", "demo")
    config.set("app", "retries", "3")
    let saved = config.save(ini_path)
    let loaded = ini.Ini.load(ini_path)
    let name = loaded.get("app", "name")
    print_line("saved={saved} name={name}")

    var doc = json.Json.object()
    doc.set_str("name", name)
    doc.set_int("retries", loaded.get_i32("app", "retries", 0) as i64)
    let text = doc.to_text()
    let digest = hash.sha256(text)
    doc.free()

    let json_path = path.join(out_dir, "settings.json")
    fs.write_text(json_path, text)
    print_line("json={text}")
    print_line("sha256={digest}")

    let parsed = json.Json.parse(fs.read_text(json_path))
    if parsed.valid():
        let parsed_name = parsed.get_str("name")
        print_line("roundtrip={parsed_name}")
    parsed.free()
    return 0
```

`markk run` does **not** forward extra program arguments. Build the executable
(`mkod build file.mkod -o demo.exe`) and run `demo.exe --dir C:\temp` yourself;
inside the program `args.option("--dir")` reads `--dir value` or `--dir=value`.

### 16.4 HTTP server and client in one process

```mkod
import std.io
import std.http as http
import std.thread as thread
import std.json as json

struct ServerJob:
    server: http.HttpServer

fn serve(job_ptr: ptr) -> i32:
    let job = job_ptr as ptr ServerJob
    var handled = 0
    while handled < 3:
        let req = job.server.accept(10000)
        if req.handle == null:
            break
        if req.path() == "/health":
            var doc = json.Json.object()
            doc.set_str("status", "ok")
            req.respond_json(200, doc.to_text())
            doc.free()
        else:
            req.respond_text(404, "not found")
        req.free()
        handled += 1
    return handled

fn main() -> i32:
    let server = http.HttpServer.create("127.0.0.1", 0)
    if !server.valid():
        print_line("cannot bind")
        return 1
    let port = server.port()
    print_line("port={port}")

    var job: ServerJob
    job.server = server
    let worker = thread.Thread.spawn(serve, &job)

    let response = http.get("http://127.0.0.1:{port}/health")
    print_line("status={response.status}")
    if response.ok():
        let doc = json.Json.parse(response.body)
        if doc.valid():
            let health = doc.get_str("status")
            print_line("health={health}")
        doc.free()

    let missing = http.get("http://127.0.0.1:{port}/nope")
    print_line("missing={missing.status}")

    let handled = worker.join()
    print_line("handled={handled}")
    server.close()
    return 0
```

This shows the important idioms: `port = 0` lets the OS choose a port, the
server runs on a worker thread (`Thread.spawn(serve, &job)` with a `ptr` cast),
requests are freed with `req.free()`, and JSON bodies are built with `std.json`.

### 16.5 Win32 GUI window

```mkod
import std.io
import std.gui as gui

var clicks: i32 = 0

fn on_event(window: ptr, event: i32, a: i64, b: i64) -> i32:
    if event == gui.EVENT_CLICK:
        clicks += 1
    return 0

fn main() -> i32:
    gui.init()
    var win = gui.Window.create("MKOD demo", 420, 200)
    if !win.valid():
        print_line("window failed")
        return 1
    win.on_event(on_event)
    let status = win.label("Press the button", 16, 16, 300, 24)
    let button = win.button("Click me", 16, 52, 120, 30)
    win.show()
    var guard = 0
    while clicks == 0 && guard < 300:
        win.pump(25)
        guard += 1
    print_line("clicks={clicks}")
    win.set_text(status, "Done")
    win.close()
    win.free()
    return 0
```

`pump(25)` processes window messages for up to 25 ms per iteration; the loop
keeps the UI responsive until a click arrives (or roughly 7.5 s pass).

### 16.6 Threads and atomics

```mkod
import std.io
import std.thread as thread

fn worker(arg: ptr) -> i32:
    thread.sleep_ms(20)
    return 42

fn main() -> i32:
    let t = thread.Thread.spawn(worker, null)
    if !t.valid():
        print_line("spawn failed")
        return 1
    let code = t.join()
    print_line("thread returned {code} cpus={thread.available()}")
    return 0
```

### 16.7 Graphics: draw a canvas and save a PNG

```mkod
import std.io
import std.fs as fs
import std.path as path
import std.graphics as gfx

fn main() -> i32:
    var canvas = gfx.Canvas.create(320, 200)
    if !canvas.valid():
        print_line("no canvas")
        return 1
    canvas.clear(gfx.rgb(18, 22, 28))
    canvas.fill_rect(20, 20, 280, 30, gfx.rgb(30, 90, 160))
    canvas.fill_circle(160, 110, 40, gfx.rgb(240, 200, 60))
    canvas.line(20, 180, 300, 180, gfx.white())
    canvas.text(24, 150, "MKOD", 24, gfx.white())

    let out_path = path.join(fs.temp_dir(), "mkod_demo.png")
    let saved = canvas.save_png(out_path)
    print_line("png={out_path} saved={saved} bytes={fs.size(out_path)}")

    let loaded = gfx.load(out_path)
    print_line("loaded={loaded.valid()} size={loaded.width()}x{loaded.height()}")
    loaded.close()
    canvas.close()
    return 0
```

`canvas.present("title", 2000)` would show the buffer in a real window for two
seconds instead of writing a file.

### 16.8 Foreign function interface

```mkod
import std.io

extern "C":
    include "stdio.h"
    fn puts(text: ptr u8) -> i32

fn main() -> i32:
    let message = "hello from C stdio"
    puts(message)
    puts("second line")
    return 0
```

## 17. AI authoring checklist and quick reference

### 17.1 Before emitting MKOD code

1. Start every file with its `import` lines (`std.io` for any `print*`).
2. Use four spaces per indentation level and a `:` after every block header.
3. Declare `fn main() -> i32:` (or `fn main():`) exactly once in the root
   file; return `0` on success.
4. Give every parameter a type; write `self` first in instance methods.
5. Use `var` for values that change or for arrays you mutate; `let` otherwise.
6. Do not write semicolons except in `for var i = 0; ...; ...:` headers.
7. Keep infix expressions on one line (or wrap in parentheses).
8. Use `0..n` for inclusive ranges; never `..=`.
9. Make `match` exhaustive with a `default`/`_` case unless every enum variant
   is listed; do not use `break` inside `match`.
10. Interpolate only numbers, `bool`, `char`, `str` (MK3024 otherwise). Literal
    braces are always `{{` and `}}` (1.0.5): `"a{{3}}"` is the text `a{3}` and
    `"{x} {{y}}"` interpolates only `x`, so a JSON snippet inside a string needs
    no separate literal.
11. Do not invent standard-library functions; use the signatures in section 14.
12. Release `Json`, `Db`, `Canvas`, `HttpRequest`, sockets, mutexes and atomics
    with their `free`/`close`/`clear` method when done.
13. Release every `new T{...}` heap value with `delete` (there is no garbage collector).
14. Remember `class` == `struct` (a value type). Overloaded functions, generic
    functions, interfaces with `impl`, lambdas and capturing closures, `defer`,
    `match` expressions, `Option<T>`/`Result<T, E>` and `ref T` parameters all
    exist (1.0.5/1.0.6); generic **structs/enums**, inheritance, operator
    overloading and constructors beyond `Type.create(...)` do not.
15. Helper modules are `.mkod` files resolved by `import` (the native backend
    compiles the program in one pass, the MSVC backend caches one object per
    module, §3); there is no separate object-file or library output to link.
16. Build large strings with `std.sb` (`StringBuilder.append`) instead of
    repeated `text = text + ...`; use `std.strings`, `std.collections`,
    `std.random`, `std.datetime`, `std.test`, `std.process` and the P2 modules
    (`std.url`, `std.csv`, `std.crypto`, `std.encoding`, `std.xml`, `std.regex`,
    `std.zip`, `std.uuid`, ...) instead of re-implementing them.
17. Use `markk doctor` to diagnose backends/runtime paths. `--backend=auto`
    uses the full native backend and falls back to MSVC only for legacy
    `extern "C": include ... link ...` C headers/libraries.

### 17.2 Quick reference card

| Need | MKOD |
| --- | --- |
| mutable binding | `var x = 0` |
| immutable binding | `let x = 0` / `const X: i32 = 0` |
| integer types | `i8 i16 i32 i64 u8 u16 u32 u64 isize usize` |
| float / bool / char | `f32 f64` / `bool` / `char` |
| string | `str` (UTF-8, `.len()` is bytes) |
| dynamic array | `var xs: [i32]` / `[1, 2, 3]` |
| fixed array | `var buf: [u8; 64]` |
| pointer / handle | `ptr T` / `ptr` |
| function value | `fn(i32) -> i32` |
| define function | `fn f(a: i32) -> i32:` |
| method | `pub fn m(self, x: i32) -> i32:` |
| struct literal | `Point{x = 1, y = 2}` |
| enum | `enum E: i32` + variants |
| condition | `if c:` / `elif` / `else:` |
| loops | `while c:` / `for x in xs:` / `for i in 0..n:` |
| match | `match v:` + `case ...:` + `default:` |
| interpolation | `"v = {value}"` |
| cast | `x as i64` |
| address / deref | `&x` / `*p` |
| heap | `let p = new T{...}` / `delete p` |
| array push | `var xs = [1]` then `xs.push(2)` |
| string split/join | `"a,b".split(",")` / `parts.join("-")` |
| console out | `print(i32)` / `print_line(str)` |
| CLI args | `import std.args` + `args.option("--x")` |
| file I/O | `fs.read_text` / `fs.write_text` |
| JSON | `json.Json.parse` / `json.Json.object()` / `.to_text()` |
| HTTP server | `http.HttpServer.create` / `.accept` / `req.respond_json` |
| HTTP client | `http.get` / `http.post_json` |
| GUI | `gui.Window.create` / `.on_event` / `.pump` |
| graphics | `gfx.Canvas.create` / `.fill_*` / `.save_png` |
| threads | `thread.Thread.spawn(entry, arg)` / `.join()` |
| checksum | `hash.sha256(text)` |

### 17.3 Canonical skeleton

```mkod
import std.io

struct App:
    name: str

    pub fn create(name: str) -> App:
        return App{name = name}

fn main() -> i32:
    let app = App.create("example")
    print_line("running {app.name}")
    return 0
```

---

*MKOD 1.0.7 - MarkK 1.0.7. This reference is shipped with the compiler as
`PROMPT_FOR_AI_MODELS.MD`; keep it in sync with `README.md` when the language or
standard library changes.*
