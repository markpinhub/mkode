# MKOD — the Mark Kod programming language (MarkK 1.0 compiler)

MKOD is a statically typed, indentation based systems language that compiles to
native Windows x64 code. The compiler, **MarkK**, is written in C++20 and
lowers MKOD source through its own front-end (lexer → parser → AST) and a
C++ back-end that is handed to MSVC, so a MKOD program becomes a real native
executable with no virtual machine and no interpreter.

```
 MKOD source (.mkod)  →  lexer  →  parser  →  AST  →  C++  →  MSVC  →  .exe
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
| MSVC back-end (MK6xxx) | done |
| `markk check` / `tokens` / `ast` | done |
| `markk build` / `run` / `emit-cpp` / `new` / `test` / `clean` | done |
| Standard library: `core`, `io`, `math`, `fs`, `path`, `env`, `args`, `system`, `time`, `process`, `log`, `hash`, `thread`, `sync`, `net`, `http`, `json`, `gui`, `graphics`, `browser`, `compress`, `db`, `ini`, `media` | done |
| Native runtime (`runtime/src/rt_*.cpp`) | done |
| Formatter / language server | planned |

MKOD 1.0 is now usable end to end: a program is lexed, parsed, type checked,
translated to a single C++20 translation unit and compiled by MSVC into a native
Windows executable.

## What ships in the box

| Area | Module | Highlights |
| --- | --- | --- |
| 2D graphics | `std.graphics` | software ARGB canvas, line/rect/ellipse/triangle/circle, GDI text, blit, BMP + PNG writers, PNG/JPEG/GIF/BMP/TIFF loading (WIC), window presentation |
| GPU backends | `std.graphics` | Direct3D 11 clear + GPU read-back, Direct3D 12 device, OpenGL context + read-back, Vulkan loader/instance probe (SEH-guarded) |
| Embedded browser | `std.browser` | WebView2 runtime detection, Edge `--app` windows (track/wait/close), `open_external` |
| Compression | `std.compress` | MSZIP (Windows Compression API), Base64, hex |
| Data | `std.db`, `std.ini` | embedded key/value database with persistence + compaction, INI parser/serialiser |
| Media | `std.media` | asynchronous WAV playback, RIFF duration, system sounds |
| Platform | `std.fs`, `std.net`, `std.http`, `std.json`, `std.gui`, `std.thread`, `std.sync`, `std.hash`, `std.log`, `std.time`, `std.process` | files, TCP/UDP/DNS, HTTP server + client, JSON, Win32 GUI, threads, hashing, logging, clocks, child processes |

## AI model reference

AI coding assistants should read [`PROMPT_FOR_AI_MODELS.MD`](PROMPT_FOR_AI_MODELS.MD)
before generating MKOD code. It is the complete MKOD 1.0 reference: lexical and
syntactic rules, the type system, the built-in array/string methods, the foreign
function interface, every standard-library module and its public API, the
diagnostic codes, idioms/pitfalls and complete working examples. The file ships
in the installer payload (installed next to `README.md`) and in the source
release archive.

## Requirements

* Windows 10/11 x64
* Visual Studio 2022 or 2026 (the *Desktop development with C++* workload)
* CMake ≥ 3.20 (bundled with Visual Studio)
* Ninja (bundled with Visual Studio)

## Install

The release ships a console installer, `MKOD-1.0-Setup.exe`, built from
`installer/`. It installs a ready-to-use MKOD 1.0 tree into
`%LOCALAPPDATA%\mkod\1.0` and can add that folder to the per-user `PATH`, so
`mkod` (and `markk`) work from `cmd.exe`, PowerShell and other shells:

```bat
MKOD-1.0-Setup.exe               :: interactive: confirm the folder and PATH
MKOD-1.0-Setup.exe --yes         :: unattended: install and add to PATH
MKOD-1.0-Setup.exe --yes --no-path
MKOD-1.0-Setup.exe --yes --no-extensions   :: skip the VS Code extension
MKOD-1.0-Setup.exe --extensions            :: install the VS Code extension silently
MKOD-1.0-Setup.exe --dir D:\tools\mkod\1.0 --yes
MKOD-1.0-Setup.exe --uninstall   :: remove the files, PATH entry and extensions
```

Options: `--dir <path>`, `--yes` (`-y`), `--path` (add to PATH without asking),
`--no-path`, `--extensions`, `--no-extensions`, `--uninstall`, `--help`. The
installer copies only the release payload; the compiler still needs the Visual
Studio C++ workload described below to build programs.

When Visual Studio Code is detected, setup also offers to install the bundled
MKOD language extension (accept the prompt, pass `--extensions`, or `--yes` for
an unattended install). `--no-extensions` leaves the editor untouched, and
`--uninstall` offers to remove the extension again.

`mkod.cmd` / `markk.cmd` set `MKOD_STD`, `MKOD_RUNTIME_INCLUDE` and
`MKOD_RUNTIME_LIB` relative to their own location, so the installed folder (and
the portable `dist\mkod-1.0\` copy) can be moved anywhere. A new terminal is
needed before the updated `PATH` is visible:

```bat
mkod --version
mkod new hello
mkod run examples\hello.mkod
```

## Editor support

The MKOD language extension ships inside the installer payload and can be
installed directly from `MKOD-1.0-Setup.exe`:

* **Visual Studio Code** (`mkod.mkod` 1.0.0) - TextMate syntax highlighting for
  `.mkod`, auto-closing brackets and quotes, line comments, string
  interpolation, numbers, functions, types and keywords, a snippet library for
  the core constructs, `.mkod` file association, a **Get Started with MKOD**
  walkthrough on the Welcome/Get Started page and the commands **MKOD: Build
  Current File**, **MKOD: Build and Run Current File**, **MKOD: Check Current
  File** and **MKOD: New Project**. *New Project* is available from the
  Command Palette, the Explorer title bar button and the folder context menu:
  it runs `mkod new`, opens `src/main.mkod` and can build and run the fresh
  project right away. The build/run/check commands quote paths for the active
  terminal (cmd.exe, Windows PowerShell / pwsh and Git Bash) so they work in
  every shell. If `mkod` is not on `PATH` the extension falls back to the
  default install folder `%LOCALAPPDATA%\mkod\1.0`; set `mkod.executablePath`
  for custom locations.

The installer detects Visual Studio Code, asks before installing the extension
and asks again before removing it on `--uninstall`. The source lives under
`extensions/vscode` and is packed into `dist\mkod-1.0\extensions\` by
`extensions/build_extensions.ps1`.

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

The compiler executable is written to `build\bin\markk.exe`.

## Test

```bat
ctest --test-dir build --output-on-failure
```

The suite contains unit tests for the lexer, the parser, semantic analysis and
the code generator, CLI integration tests that drive the real `markk.exe`, and
end-to-end tests that compile and run MKOD programs with MSVC.

`markk` can also build and execute the programs under `tests/` itself:

```bat
build\bin\markk.exe test --suite all --report MKOD_TEST_REPORT.md
build\bin\markk.exe test --suite web --timeout 120000
```

Exit code 0 means PASS, 77 means SKIP and 124 means the timeout expired.

## Command line

```
markk <command> [options] <file.mkod>

  check <file>      Lex, parse and type-check a file
  tokens <file>     Print the token stream produced by the lexer
  ast <file>        Parse a file and summarise the syntax tree
  build <file>      Compile a file to a native executable
  run <file>        Build and run a file
  emit-cpp <file>   Write the generated C++ and stop
  new <name>        Create a new project
  test [dir]        Build and run every .mkod file in a directory
  clean             Remove the build cache

Options:
  -o, --output <exe>    Output executable (build/run)
  --cache-dir <dir>     Build cache directory (default .mkod-cache)
  --std <dir>           Location of the MKOD standard library
  -I, --lib <dir>       Additional module search directory
  --emit-cpp            Keep the generated C++ (build)
  -f, --force           Rebuild even when nothing changed
  -g, --debug           Build with debug information
  -v, --verbose         Print the backend command lines
  --dump-tokens, --dump-ast, -q/--quiet, -V/--version, -h/--help
```

Examples:

```bat
build\bin\markk.exe check examples\hello.mkod
build\bin\markk.exe build examples\hello.mkod -o hello.exe
build\bin\markk.exe run examples\fibonacci.mkod
build\bin\markk.exe emit-cpp examples\hello.mkod
build\bin\markk.exe new demo
build\bin\markk.exe test examples --suite all
build\bin\markk.exe clean
```

`examples/` holds ten complete programs — console, files, graphics, browser,
database, compression, media, HTTP/JSON and a system report —
and [`examples/build_all.ps1`](examples/build_all.ps1) builds them all into a
clean `dist\examples\` folder (`-Run` also executes every one and checks its exit
code):

```bat
powershell -File examples\build_all.ps1 -Clean -Run
```

`markk build` keeps its intermediates in `.mkod-cache\` (the generated
`<name>.gen.cpp`, the object file and a content hash). When neither the program
nor the flags changed, the next build reports `<name>.exe up to date` instead of
re-running MSVC.

The backend locates `VsDevCmd.bat` automatically; set `MKOD_VSDEVCMD` to point at
a different installation. `MKOD_STD` and `MKOD_RUNTIME_INCLUDE` override the
standard library and runtime header locations.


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

class Counter:                     // reference type
    value: i32

    fn bump(self):
        self.value += 1

enum Color:
    Red
    Green = 5

extern "C":                        // direct C interoperability
    include "stdio.h"
    link "user32"
    fn puts(text: ptr u8) -> i32

fn add(a: i32, b: i32) -> i32:
    return a + b

fn main() -> i32:
    let origin = Point{x = 0, y = 0}
    let message = "length = {origin}"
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
* Ranges are inclusive: `1..10` covers 1 through 10. Exclusive ranges (`..=`)
  are rejected with MK2037 in MKOD 1.0.
* Expressions support `and`, `or`, `not`, `is`, arithmetic and bitwise
  operators, postfix chains (`a.b(1)[2]`), casts (`x as i32`), object creation
  (`new Point{x = 1, y = 2}`) and struct initialisers (`Point{x = 1, y = 2}`).
  MKOD 1.0 types have no constructors: every field of a struct must be given.
* String interpolation uses braces: `"total = {total}"`. Only numbers, booleans,
  characters and `str` values can be interpolated (MK3024 otherwise).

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
| MK6001 | command not implemented (`fmt`, `lsp`) |
| MK6005 / MK6006 | MSVC toolchain not found / backend failure |
| MK7001 | control may reach the end of a non-void function |

Rendering style:

```
tests\integration\bad_syntax.mkod:8:1: error MK2003: Unexpected token 'x' at
  top level; expected a declaration (import, fn, struct, enum, const, var, extern).
```

## Project layout

```
CMakeLists.txt          top level build (C++20, MSVC, Ninja)
compiler/
  ast/ast.hpp           syntax tree nodes (expressions, statements, decls)
  diagnostics/          diagnostic engine and renderer
  lexer/                token definitions and lexer
  parser/               recursive descent parser producing the AST
  modules/              import resolution and program loading (MK4xxx)
  sema/                 type system, symbol tables, type checking (MK3xxx)
  codegen/              C++20 translation unit emitter (MK5xxx)
  backend/              MSVC / VsDevCmd invocation (MK6xxx)
  driver/main.cpp       the markk command line driver
runtime/include/mkod/   runtime headers used by generated C++
std/                    MKOD standard library sources
examples/               example MKOD programs (10)
installer/              console installer sources (MKOD-1.0-Setup.exe)
extensions/             VS Code language extension
tests/                  unit tests, CLI fixtures and end-to-end tests
```

## Language limitations (MKOD 1.0)

The current implementation is deliberately small. Not yet supported:

* generics, interfaces, `impl` blocks, inheritance, closures (function values
  are supported and used by `std.gui` callbacks);
* empty array literals: declare `var xs: [T]` instead of `var xs = []`;
* multi-line expressions: an operator at the end of a line does not continue it;
* `str` parameters in `extern "C"` blocks: use `ptr u8` (MKOD inserts `.c_str()`);
* overloading (every module has one function per name);
* constructors and destructors - use `new T{...}` and `delete`;
* `match` as an expression (it is a statement; use `return` inside cases);
* shadowing inside the same block (MK3014) and uninitialised `let` bindings;
* separate compilation: the whole program is emitted as one translation unit.

`fmt` and `lsp` are recognised by the driver but report MK6001.

## License

MIT - see `LICENSE`.
