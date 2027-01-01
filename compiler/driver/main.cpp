// main.cpp - MarkK 1.0 command line driver
//
//   markk check  <file>   lex, parse and type-check a program
//   markk tokens <file>   dump the token stream
//   markk ast    <file>   dump a summary of the syntax tree
//   markk build  <file>   compile to a native Windows executable
//   markk run    <file>   build and run
//   markk emit-cpp <file> write the generated C++ and stop
//   markk clean           remove the build cache
//   markk new    <name>   scaffold a new project
//   markk test   [dir]    build and run every .mkod file in a directory
#include "lexer/lexer.hpp"
#include "lexer/source_text.hpp"
#include "lexer/token.hpp"
#include "parser/parser.hpp"
#include "ast/ast.hpp"
#include "diagnostics/diagnostics.hpp"
#include "modules/module_loader.hpp"
#include "modules/module_graph.hpp"
#include "sema/sema.hpp"
#include "codegen/codegen.hpp"
#include "backend/toolchain.hpp"
#include "backend/native.hpp"
#include "format.hpp"
#include "lsp.hpp"
#include "project.hpp"
#include "editors.hpp"

// Version selection note: in an installed multi-version layout the `markk`
// name on PATH is the MKOD version dispatcher (bin\markk.exe), not this file.
// When an installed markk.exe is invoked directly with `--use <version>` it
// re-executes the selected sibling version itself, so selection also works
// without the dispatcher.
#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <streambuf>
#include <string>
#include <vector>
#include <windows.h>

#ifndef MKOD_VERSION
#define MKOD_VERSION "1.0.7"
#endif
#ifndef MKOD_STD_DIR
#define MKOD_STD_DIR ""
#endif

using namespace mkod;
namespace fs = std::filesystem;

namespace {

// ---------------------------------------------------------------------------
// Command line
// ---------------------------------------------------------------------------
struct Options {
    std::string command;
    std::string input;
    std::string output;
    std::string cacheDir;
    std::string stdDir;
    std::string suite;
    std::string reportPath;
    std::vector<std::string> searchPaths;
    bool quiet = false;
    bool emitCpp = false;
    bool codeOnly = false;
    bool force = false;
    bool debug = false;
    bool verbose = false;
    bool dumpTokens = false;
    bool dumpAst = false;
    int timeoutMs = 120000;
    std::string backend = "auto";     // auto | native | msvc
    std::string linkMode = "static";  // static | dll (MSVC backend)
    std::vector<std::string> programArgs;  // markk run <file> [args...]
    bool formatCheck = false;              // fmt --check
    // PE resources and build metadata (MKOD 1.0.2, applies to the native backend;
    // the MSVC backend receives the same metadata where a switch exists).
    std::string subsystem = "console";     // console | windows
    std::string icon;                      // --icon <file.ico>
    std::string manifest;                  // --manifest <file>
    std::string productName;               // --product-name <text>
    std::string company;                   // --company <text>
    std::string description;               // --description <text>
    std::string fileVersion;               // --file-version <a.b.c.d>
    // MKOD 1.0.2: how diagnostics are rendered. "text" is the canonical
    // multi-line MarkK style; "msvc" prints one `file(line,col): severity
    // CODE: message` line per diagnostic so editors (the VS Code problem
    // matcher) can parse them without emulating the block layout.
    std::string diagnosticsFormat = "text";
    // MKOD 1.0.3: `--warnings-as-errors` turns MK7xxx warnings into errors,
    // `--template <name>` picks the `markk new` scaffold, and the `*Set` flags
    // remember which build options came from the command line so mkod.json
    // only fills the gaps (explicit arguments always win).
    bool warningsAsErrors = false;
    // MKOD 1.0.5 stage 6: `--strict` turns on the ownership / borrow checks.
    bool strict = false;
    // MKOD 1.0.6: `run --memory-report` prints the native runtime's allocation
    // statistics (allocations, peak, unfreed) after the program exits.
    bool memoryReport = false;
    // MKOD 1.0.6 stage 5: `markk editors list|install|remove` works on the
    // editors named by `--editors` (default: every editor that is installed) and
    // installs the package given by `--vsix` (default: the one next to markk.exe).
    std::vector<std::string> editors;
    bool editorsSet = false;
    std::string vsixPath;
    std::string templateName = "console";
    bool backendSet = false;
    bool linkSet = false;
    bool subsystemSet = false;
    bool outputSet = false;
    bool iconSet = false;
};

std::string exeDir;

// ---------------------------------------------------------------------------
// UTF-8 aware console output
//
// MarkK always speaks UTF-8. Real consoles receive the text through
// WriteConsoleW (independent of the active code page); when stdout/stderr is
// redirected (pipes, Windows PowerShell 5.1 capturing native output, files)
// the text is converted to the console code page unless that code page
// already is UTF-8, which is what shells expect from native tools.
// ---------------------------------------------------------------------------
void writeUtf8ToHandle(HANDLE handle, const char* data, size_t size) {
    if (handle == nullptr || handle == INVALID_HANDLE_VALUE || size == 0) return;
    // Compiler output is UTF-8, but paths coming from narrow argv are encoded
    // in the active ANSI code page (CP_ACP). Try strict UTF-8 first and fall
    // back to CP_ACP so Cyrillic/non-ASCII paths are shown instead of '?????'.
    auto decode = [&](UINT codePage, DWORD flags, std::wstring& wide) -> bool {
        const int length =
            MultiByteToWideChar(codePage, flags, data, static_cast<int>(size), nullptr, 0);
        if (length <= 0) return false;
        wide.resize(static_cast<size_t>(length));
        return MultiByteToWideChar(codePage, flags, data, static_cast<int>(size), wide.data(),
                                   length) > 0;
    };
    std::wstring wide;
    if (!decode(CP_UTF8, MB_ERR_INVALID_CHARS, wide) && !decode(CP_ACP, 0, wide)) {
        DWORD written = 0;
        WriteFile(handle, data, static_cast<DWORD>(size), &written, nullptr);
        return;
    }
    DWORD mode = 0;
    if (GetConsoleMode(handle, &mode) != 0) {
        size_t offset = 0;
        while (offset < wide.size()) {
            const DWORD chunk = static_cast<DWORD>(std::min<size_t>(wide.size() - offset, 16384));
            DWORD written = 0;
            if (WriteConsoleW(handle, wide.data() + offset, chunk, &written, nullptr) == 0 ||
                written == 0) {
                break;
            }
            offset += written;
        }
        return;
    }
    const UINT consoleCodePage = GetConsoleOutputCP();
    const UINT codePage = consoleCodePage == 0 ? CP_UTF8 : consoleCodePage;
    const int converted = WideCharToMultiByte(codePage, 0, wide.data(),
                                              static_cast<int>(wide.size()), nullptr, 0, nullptr,
                                              nullptr);
    if (converted > 0) {
        std::string encoded(static_cast<size_t>(converted), '\0');
        WideCharToMultiByte(codePage, 0, wide.data(), static_cast<int>(wide.size()),
                            encoded.data(), converted, nullptr, nullptr);
        DWORD written = 0;
        WriteFile(handle, encoded.data(), static_cast<DWORD>(encoded.size()), &written, nullptr);
        return;
    }
    DWORD written = 0;
    WriteFile(handle, data, static_cast<DWORD>(size), &written, nullptr);
}

class ConsoleStreamBuf : public std::streambuf {
public:
    ConsoleStreamBuf(HANDLE handle, std::streambuf* fallback)
        : handle_(handle), fallback_(fallback) {}

protected:
    int_type overflow(int_type ch) override {
        if (traits_type::eq_int_type(ch, traits_type::eof())) return traits_type::not_eof(ch);
        const char c = static_cast<char>(ch);
        write(&c, 1);
        return ch;
    }

    std::streamsize xsputn(const char* text, std::streamsize count) override {
        if (count > 0) write(text, static_cast<size_t>(count));
        return count;
    }

    int sync() override {
        flushPending();
        return 0;
    }

private:
    void write(const char* data, size_t size) {
        pending_.append(data, size);
        // Hold back a trailing incomplete UTF-8 sequence so a character split
        // across two writes is not corrupted.
        size_t keep = 0;
        for (size_t back = 1; back <= 3 && back <= pending_.size(); ++back) {
            const unsigned char c = static_cast<unsigned char>(pending_[pending_.size() - back]);
            if ((c & 0xC0) == 0x80) continue;  // continuation byte
            if ((c & 0xE0) == 0xC0) {
                if (back < 2) keep = back;
            } else if ((c & 0xF0) == 0xE0) {
                if (back < 3) keep = back;
            } else if ((c & 0xF8) == 0xF0) {
                if (back < 4) keep = back;
            }
            break;
        }
        if (keep < pending_.size()) {
            const size_t readySize = pending_.size() - keep;
            emit(pending_.data(), readySize);
            pending_.erase(0, readySize);
        }
    }

    void flushPending() {
        if (pending_.empty()) return;
        emit(pending_.data(), pending_.size());
        pending_.clear();
    }

    void emit(const char* data, size_t size) {
        if (handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE) {
            writeUtf8ToHandle(handle_, data, size);
        } else if (fallback_ != nullptr) {
            fallback_->sputn(data, static_cast<std::streamsize>(size));
        }
    }

    HANDLE handle_;
    std::streambuf* fallback_;
    std::string pending_;
};

void printVersion() {
    std::cout << "MarkK " << MKOD_VERSION << " (MKOD)\n";
    std::cout << "Target: Windows 10/11 x64 (native backend + MSVC fallback)\n";
}

void usage() {
    std::cout <<
        "MKOD compiler (MarkK " MKOD_VERSION ")\n"
        "\n"
        "Usage:\n"
        "  markk <command> [options] <file.mkod>\n"
        "\n"
        "Commands:\n"
        "  check <file>      Lex, parse and type-check a file\n"
        "  tokens <file>     Print the token stream produced by the lexer\n"
        "  ast <file>        Parse a file and summarise the syntax tree\n"
        "  build <file>      Compile a file to a native executable\n"
        "  run <file>        Build and run a file (extra arguments are passed to the program)\n"
        "  emit-cpp <file>   Write the generated C++ and stop\n"
        "  fmt <file|dir>    Format a source file (or every .mkod under a folder) in place\n"
        "                    (--check verifies only)\n"
        "  lsp               Run the MKOD language server on stdin/stdout\n"
        "  new <name>        Create a new project (--template console|gui|http|lib)\n"
        "  test [dir|file]   Build and run every .mkod test program under a directory\n"
        "                    (or a single .mkod test file)\n"
        "  clean             Remove the build cache\n"
        "  doctor            Show available backends, toolchain and runtime paths\n"
        "  editors <action>  Install, remove or list the MKOD language support:\n"
        "                    list (default), install, remove. The VS Code family\n"
        "                    (vscode, insiders, cursor, codium, windsurf) gets the\n"
        "                    VSIX package; jetbrains, neovim, vim, sublime,\n"
        "                    notepadpp, kate, zed, helix and emacs get drop-in\n"
        "                    configuration files that start 'markk lsp'; Visual\n"
        "                    Studio (visualstudio) is VSIX-only: install the\n"
        "                    MKOD.VisualStudio package with VSIXInstaller.exe\n"
        "                    (--editors <list> narrows the editors, --vsix <path>\n"
        "                    points at a package that is not next to markk.exe)\n"
        "\n"
        "Options:\n"
        "  --backend <mode>      Backend: auto (default), native, msvc\n"
        "  --link <mode>         MSVC runtime linking: static (default) or dll\n"
        "  --suite <name>        Test suite to run (applications, web, system, graphics, browser, all)\n"
        "  --report <file>       Write a Markdown report of the test run\n"
        "  --timeout <ms>        Per-test run timeout (default 120000)\n"
        "  -o, --output <exe>    Output executable (build/run)\n"
        "  --cache-dir <dir>     Build cache directory (default .mkod-cache)\n"
        "  --std <dir>           Location of the MKOD standard library\n"
        "  -I, --lib <dir>       Additional module search directory\n"
        "  --emit-cpp            Keep the generated C++ (build)\n"
        "  --check               fmt: check formatting without modifying the file\n"
        "  --warnings-as-errors  Treat MK7xxx warnings as errors\n"
        "  --strict              Ownership and borrow checks (MK3060-MK3065)\n"
        "  --memory-report       run: print the native runtime memory report\n"
        "  --template <name>     new: project template console (default), gui, http or lib\n"
        "  --editors <list>      editors: vscode, insiders, cursor, codium, windsurf,\n"
        "                        jetbrains, visualstudio, neovim, vim, sublime,\n"
        "                        notepadpp, kate, zed, helix, emacs, all or none\n"
        "  --vsix <file>         editors install: the VS Code family package to install\n"
        "  -f, --force           Rebuild even when nothing changed\n"
        "  -g, --debug           Build with debug information\n"
        "  --subsystem <name>    PE subsystem: console (default) or windows (native/GUI)\n"
        "  --icon <file.ico>     Embed an application icon in the executable\n"
        "  --manifest <file>     Replace the built-in application manifest\n"
        "  --product-name <text> Version resource: ProductName\n"
        "  --company <text>      Version resource: CompanyName\n"
        "  --description <text>  Version resource: FileDescription\n"
        "  --file-version <v>    Version resource: a.b.c.d (default: compiler version)\n"
        "  --diagnostics-format <text|colon>  Diagnostic layout: text (default) or\n"
        "                        one `file:line:col: error MK####: message` line\n"
        "  -v, --verbose         Print the backend command lines\n"
        "  --dump-tokens         Print the token stream\n"
        "  --dump-ast            Print a summary of the syntax tree\n"
        "  -q, --quiet           Suppress the success message\n"
        "  -V, --version         Print version information and exit\n"
        "  -h, --help            Print this message and exit\n";
}

bool isCommand(const std::string& name) {
    return name == "check" || name == "tokens" || name == "ast" || name == "build" ||
           name == "run" || name == "emit-cpp" || name == "cgen" || name == "new" ||
           name == "test" || name == "clean" || name == "fmt" || name == "lsp" ||
           name == "format" || name == "doctor" || name == "editors";
}

int fail(const std::string& code, const std::string& message,
         const std::string& hint = std::string()) {
    std::cerr << "error " << code << ": " << message << "\n";
    if (!hint.empty()) std::cerr << "  Suggestion: " << hint << "\n";
    return 2;
}

// MKOD 1.0.2: `--diagnostics-format colon` prints one line per diagnostic in
// the `file:line:col: error MK3001: message` shape that the VS Code problem
// matcher `$mkod` in extensions/vscode/package.json understands. `text` keeps
// the canonical multi-line MarkK layout. `msvc` is accepted as an alias.
void renderDiagnostics(const Options& opts, const Diagnostics& diags,
                       std::ostream& os = std::cerr) {
    if (opts.diagnosticsFormat == "text") {
        diags.render(os);
        return;
    }
    for (const Diagnostic& d : diags.all()) {
        if (d.loc.file.empty()) {
            os << severityName(d.severity) << " " << d.code << ": " << d.message << "\n";
            continue;
        }
        os << d.loc.file << ":" << (d.loc.line > 0 ? d.loc.line : 1) << ":"
           << (d.loc.column > 0 ? d.loc.column : 1) << ": " << severityName(d.severity) << " "
           << d.code << ": " << d.message;
        if (!d.hint.empty()) os << " Suggestion: " << d.hint;
        os << "\n";
    }
}


// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------
bool readFile(const std::string& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

bool writeFile(const std::string& path, const std::string& contents) {
    std::error_code ec;
    fs::path target(path);
    if (target.has_parent_path()) fs::create_directories(target.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out << contents;
    return static_cast<bool>(out);
}

std::string baseName(const std::string& path) {
    size_t slash = path.find_last_of("/\\");
    std::string name = (slash == std::string::npos) ? path : path.substr(slash + 1);
    size_t dot = name.find_last_of('.');
    return (dot == std::string::npos) ? name : name.substr(0, dot);
}

// MKOD 1.0.5 stage 7: a module name is a dotted path (`std.io`). The cache file
// name of a module unit keeps letters, digits and `_` and turns the rest into
// `_`, so the file name is safe on every file system.
std::string moduleFileStem(const std::string& moduleName) {
    std::string out;
    for (char c : moduleName) {
        if (std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_') out.push_back(c);
        else out.push_back('_');
    }
    if (out.empty()) out = "module";
    return out;
}

// Drops the cached units of earlier fingerprints of this program's modules, so
// `.mkod-cache/mods` keeps one .cpp/.obj pair per module instead of growing with
// every edit. Units of other programs that share the cache directory are left
// alone.
void pruneModuleCache(const std::string& modsDir, const std::vector<std::string>& liveStems,
                      const std::vector<std::string>& modulePrefixes) {
    std::error_code ec;
    fs::directory_iterator it(fs::path(modsDir), ec);
    if (ec) return;
    std::vector<std::string> doomed;
    for (const fs::directory_entry& entry : it) {
        std::string path = entry.path().string();
        const size_t dot = path.find_last_of('.');
        if (dot == std::string::npos) continue;
        const std::string ext = path.substr(dot);
        if (ext != ".cpp" && ext != ".obj") continue;
        const std::string stem = path.substr(0, dot);
        const std::string fileName = fs::path(stem).filename().string();
        bool live = false;
        for (const std::string& kept : liveStems) {
            if (fs::path(kept).filename().string() == fileName) { live = true; break; }
        }
        if (live) continue;
        bool mine = false;
        for (const std::string& prefix : modulePrefixes) {
            if (fileName.rfind(prefix, 0) == 0) { mine = true; break; }
        }
        if (mine) doomed.push_back(path);
    }
    for (const std::string& path : doomed) {
        std::error_code removeError;
        fs::remove(fs::path(path), removeError);
    }
}

std::string hashText(const std::string& text) {
    unsigned long long hash = 1469598103934665603ull;
    for (unsigned char c : text) {
        hash ^= c;
        hash *= 1099511628211ull;
    }
    std::ostringstream ss;
    ss << std::hex << hash;
    return ss.str();
}

std::string describeToken(const Token& t) {
    switch (t.type) {
        case Tok::IntLit: return std::to_string(t.intValue);
        case Tok::FloatLit: return std::to_string(t.floatValue);
        case Tok::StringLit: return "\"" + t.text + "\"";
        case Tok::CharLit: return std::to_string(t.intValue);
        case Tok::End: return "<eof>";
        default: return t.text.empty() ? tokName(t.type) : t.text;
    }
}

void dumpTokens(const std::vector<Token>& toks) {
    std::cout << "tokens\t\t" << toks.size() << "\n";
    for (const Token& t : toks) {
        std::cout << t.line << ":" << t.column << "\t" << tokName(t.type) << "\t"
                  << describeToken(t) << "\n";
    }
}

void dumpStmtSummary(const StmtPtr& s, int depth);

void dumpBlockSummary(const BlockPtr& b, int depth) {
    if (!b) return;
    for (const StmtPtr& s : b->stmts) dumpStmtSummary(s, depth);
}

void dumpStmtSummary(const StmtPtr& s, int depth) {
    if (!s) return;
    std::string pad(static_cast<size_t>(depth) * 2, ' ');
    switch (s->kind) {
        case StmtKind::Let: {
            auto l = std::static_pointer_cast<LetStmt>(s);
            std::cout << pad << (l->isConst ? "const " : l->isVar ? "var " : "let ") << l->name
                      << "\n";
            return;
        }
        case StmtKind::Assign:
            std::cout << pad << "assign " << tokName(std::static_pointer_cast<AssignStmt>(s)->op)
                      << "\n";
            return;
        case StmtKind::ExprStmt:
            std::cout << pad << "expr\n";
            return;
        case StmtKind::Return:
            std::cout << pad << "return\n";
            return;
        case StmtKind::Break:
            std::cout << pad << "break\n";
            return;
        case StmtKind::Continue:
            std::cout << pad << "continue\n";
            return;
        case StmtKind::Defer: {
            auto d = std::static_pointer_cast<DeferStmt>(s);
            std::cout << pad << "defer"
                      << (d->stmt && d->stmt->kind == StmtKind::Assign ? " (assign)" : " (call)")
                      << "\n";
            return;
        }
        case StmtKind::If: {
            auto i = std::static_pointer_cast<IfStmt>(s);
            std::cout << pad << "if (elif: " << i->elifs.size()
                      << ", else: " << (i->elseBlock ? "yes" : "no") << ")\n";
            dumpBlockSummary(i->thenBlock, depth + 1);
            for (auto& e : i->elifs) dumpBlockSummary(e.second, depth + 1);
            dumpBlockSummary(i->elseBlock, depth + 1);
            return;
        }
        case StmtKind::While: {
            auto w = std::static_pointer_cast<WhileStmt>(s);
            std::cout << pad << "while\n";
            dumpBlockSummary(w->body, depth + 1);
            return;
        }
        case StmtKind::For: {
            auto f = std::static_pointer_cast<ForStmt>(s);
            std::cout << pad << "for (init: " << (f->init ? "yes" : "no")
                      << ", cond: " << (f->cond ? "yes" : "no")
                      << ", step: " << (f->step ? "yes" : "no") << ")\n";
            dumpBlockSummary(f->body, depth + 1);
            return;
        }
        case StmtKind::ForIn: {
            auto f = std::static_pointer_cast<ForInStmt>(s);
            std::cout << pad << "for " << f->varName << " in ...\n";
            dumpBlockSummary(f->body, depth + 1);
            return;
        }
        case StmtKind::Match: {
            auto m = std::static_pointer_cast<MatchStmt>(s);
            std::cout << pad << "match (cases: " << m->cases.size()
                      << ", default: " << (m->defaultBlock ? "yes" : "no") << ")\n";
            for (auto& c : m->cases) dumpBlockSummary(c.body, depth + 1);
            dumpBlockSummary(m->defaultBlock, depth + 1);
            return;
        }
        default:
            std::cout << pad << "stmt\n";
            return;
    }
}


void dumpModuleSummary(const Module& mod) {
    std::cout << "module\t\t" << mod.name << "\n";
    std::cout << "imports\t\t" << mod.imports.size() << "\n";
    for (const ImportDecl& imp : mod.imports) {
        std::cout << "  import\t";
        for (size_t i = 0; i < imp.path.size(); ++i) {
            if (i) std::cout << ".";
            std::cout << imp.path[i];
        }
        if (!imp.alias.empty()) std::cout << " as " << imp.alias;
        std::cout << "\n";
    }
    std::cout << "structs\t\t" << mod.structs.size() << "\n";
    for (const StructDeclPtr& sd : mod.structs) {
        std::cout << "  " << (sd->isClass ? "class " : "struct ") << sd->name
                  << " (fields: " << sd->fields.size() << ", methods: " << sd->methods.size()
                  << ")\n";
    }
    std::cout << "enums\t\t" << mod.enums.size() << "\n";
    for (const EnumDeclPtr& ed : mod.enums)
        std::cout << "  enum " << ed->name << " (variants: " << ed->variants.size() << ")\n";
    std::cout << "globals\t\t" << mod.globals.size() << "\n";
    for (const auto& g : mod.globals) std::cout << "  global\t" << g->name << "\n";
    std::cout << "externs\t\t" << mod.externs.size() << "\n";
    std::cout << "functions\t" << mod.funcs.size() << "\n";
    for (const FuncDeclPtr& fd : mod.funcs) {
        std::cout << "  fn " << fd->name << " (params: " << fd->params.size()
                  << ", body: " << (fd->body ? "yes" : "no") << ")\n";
        dumpBlockSummary(fd->body, 2);
    }
}

// ---------------------------------------------------------------------------
// Front-end pipeline (modules -> semantics)
// ---------------------------------------------------------------------------
struct FrontEnd {
    bool ok = false;
    Program program;
    SemaResult sema;
};

std::string resolveStdDir(const Options& opts) {
    if (!opts.stdDir.empty()) return opts.stdDir;
    const char* env = std::getenv("MKOD_STD");
    if (env != nullptr && *env != '\0') return env;
    std::error_code ec;
    if (std::string(MKOD_STD_DIR).size() > 0 && fs::is_directory(MKOD_STD_DIR, ec)) {
        return MKOD_STD_DIR;
    }
    if (!exeDir.empty()) {
        for (const char* suffix : {"/std", "/../std", "/../../std"}) {
            fs::path staged = fs::path(exeDir + suffix);
            if (fs::is_directory(staged, ec)) return staged.string();
        }
    }
    if (fs::is_directory("std", ec)) return "std";
    return std::string();
}

// Locates the prebuilt MKOD runtime library (mkod_rtlib.lib). The environment
// variable MKOD_RUNTIME_LIB wins; otherwise the build tree and the installed
// layout are searched relative to the driver executable.
std::string locateRuntimeLib() {
    const char* env = std::getenv("MKOD_RUNTIME_LIB");
    if (env != nullptr && *env != '\0') return env;
    std::error_code ec;
    if (!exeDir.empty()) {
        for (const char* suffix :
             {"/mkod_rtlib.lib", "/../lib/mkod_rtlib.lib", "/../runtime/lib/mkod_rtlib.lib",
              "/runtime/lib/mkod_rtlib.lib"}) {
            fs::path candidate = fs::path(exeDir + suffix);
            if (fs::is_regular_file(candidate, ec)) return candidate.string();
        }
    }
    for (const char* candidate : {"build/lib/mkod_rtlib.lib", "out/runtime/lib/mkod_rtlib.lib"}) {
        if (fs::is_regular_file(candidate, ec)) return std::string(candidate);
    }
    return std::string();
}

// Locates the import library for the own runtime DLL (mkod_rt.lib).
std::string locateRuntimeImportLib() {
    const char* env = std::getenv("MKOD_RUNTIME_IMPORT_LIB");
    if (env != nullptr && *env != '\0') return env;
    std::error_code ec;
    if (!exeDir.empty()) {
        for (const char* suffix :
             {"/mkod_rt.lib", "/../lib/mkod_rt.lib", "/../runtime/lib/mkod_rt.lib",
              "/runtime/lib/mkod_rt.lib"}) {
            fs::path candidate = fs::path(exeDir + suffix);
            if (fs::is_regular_file(candidate, ec)) return candidate.string();
        }
    }
    for (const char* candidate : {"build/lib/mkod_rt.lib", "build/runtime/lib/mkod_rt.lib"}) {
        if (fs::is_regular_file(candidate, ec)) return std::string(candidate);
    }
    return std::string();
}

// Locates the vendored WebView2 static loader (MKOD 1.0.6). The runtime library
// refers to the engine loader for `std.webview`; it is staged next to
// mkod_rtlib.lib so that a program needs no WebView2Loader.dll.
std::string locateWebView2Loader() {
    const char* env = std::getenv("MKOD_WEBVIEW2_LIB");
    if (env != nullptr && *env != '\0') return env;
    std::error_code ec;
    if (!exeDir.empty()) {
        for (const char* suffix :
             {"/WebView2LoaderStatic.lib", "/../lib/WebView2LoaderStatic.lib",
              "/../runtime/lib/WebView2LoaderStatic.lib", "/runtime/lib/WebView2LoaderStatic.lib"}) {
            fs::path candidate = fs::path(exeDir + suffix);
            if (fs::is_regular_file(candidate, ec)) return candidate.string();
        }
    }
    return std::string();
}

// Locates the runtime DLL. It can be placed next to markk.exe (installer
// layout), under runtime/ in a build tree, or pointed to by MKOD_RUNTIME_DLL.
std::string locateRuntimeDll() {
    const char* env = std::getenv("MKOD_RUNTIME_DLL");
    if (env != nullptr && *env != '\0') return env;
    std::error_code ec;
    if (!exeDir.empty()) {
        for (const char* suffix :
             {"/mkod_rt.dll", "/../mkod_rt.dll", "/../runtime/mkod_rt.dll",
              "/runtime/mkod_rt.dll"}) {
            fs::path candidate = fs::path(exeDir + suffix);
            if (fs::is_regular_file(candidate, ec)) return candidate.string();
        }
    }
    for (const char* candidate :
         {"build/bin/mkod_rt.dll", "build/runtime/mkod_rt.dll", "runtime/mkod_rt.dll"}) {
        if (fs::is_regular_file(candidate, ec)) return std::string(candidate);
    }
    return std::string();
}

// MKOD 1.0.5 stage 7: the standard library modules are byte-identical for every
// program (their fingerprint does not depend on the program either), so their
// object files live in one shared cache instead of being recompiled into every
// project's `.mkod-cache`. `MKOD_CACHE_DIR` overrides the location; the default
// is `%LOCALAPPDATA%\mkod\cache`. An empty result means "use the project cache".
std::string sharedStdCacheDir() {
    const char* env = std::getenv("MKOD_CACHE_DIR");
    if (env != nullptr && *env != '\0') return std::string(env) + "/mods";
    const char* local = std::getenv("LOCALAPPDATA");
    if (local != nullptr && *local != '\0') return std::string(local) + "\\mkod\\cache\\mods";
    return std::string();
}

bool copyRuntimeDllNextTo(const std::string& exePath, std::string& errorText) {
    const std::string dllPath = locateRuntimeDll();
    if (dllPath.empty()) {
        errorText = "mkod_rt.dll was not found";
        return false;
    }
    std::error_code copyError;
    fs::path targetDir = fs::path(exePath).parent_path();
    if (targetDir.empty()) targetDir = ".";
    fs::create_directories(targetDir, copyError);
    const fs::path targetDll = targetDir / "mkod_rt.dll";
    std::error_code sameError;
    if (fs::exists(targetDll, sameError)) {
        std::error_code equivError;
        if (fs::equivalent(fs::path(dllPath), targetDll, equivError) && !equivError) return true;
    }
    fs::copy_file(fs::path(dllPath), targetDll, fs::copy_options::overwrite_existing, copyError);
    if (copyError) {
        errorText = copyError.message();
        return false;
    }
    return true;
}

ModuleSearchPaths searchPathsFor(const Options& opts) {
    ModuleSearchPaths search;
    search.stdDir = resolveStdDir(opts);
    for (const std::string& path : opts.searchPaths) search.paths.push_back(path);
    if (fs::is_directory(".")) search.paths.push_back(".");
    return search;
}

FrontEnd runFrontEnd(const Options& opts, Diagnostics& diags, bool requireMain) {
    FrontEnd result;
    ModuleLoader loader(diags, searchPathsFor(opts));
    if (!loader.load(opts.input, baseName(opts.input), result.program)) return result;
    SemaOptions semaOptions;
    semaOptions.requireMain = requireMain;
    semaOptions.strict = opts.strict;
    result.sema = analyzeProgram(result.program, diags, semaOptions);
    // MKOD 1.0.3: `--warnings-as-errors` escalates MK7xxx warnings so the build
    // and check paths fail on them like any other error.
    if (opts.warningsAsErrors) diags.escalateWarnings();
    result.ok = result.sema.ok && !diags.hasErrors();
    return result;
}


// ---------------------------------------------------------------------------
// markk build / markk run
// ---------------------------------------------------------------------------
// MKOD 1.0.3: `markk build` / `markk run` without an input file use mkod.json
// from the current directory (or its parents). Explicit command line options
// always win: only the values that were not given on the command line are
// taken from the project file.
bool applyProjectFile(Options& opts, int& exitCode) {
    if (!opts.input.empty()) return true;
    std::string projectPath;
    std::error_code ec;
    if (!findProjectFile(fs::current_path(ec).string(), projectPath)) return true;
    ProjectConfig project;
    std::string error;
    if (!loadProjectConfig(projectPath, project, error)) {
        exitCode = fail("MK6009", error, "fix mkod.json or pass the file on the command line.");
        return false;
    }
    opts.input = joinProjectPath(project.dir, project.entry);
    if (!opts.outputSet && !project.output.empty()) {
        opts.output = joinProjectPath(project.dir, project.output);
    }
    if (!opts.backendSet && !project.backend.empty()) opts.backend = project.backend;
    if (!opts.linkSet && !project.link.empty()) opts.linkMode = project.link;
    if (!opts.subsystemSet && !project.subsystem.empty()) opts.subsystem = project.subsystem;
    // MKOD 1.0.5 stage 6: the project file can turn the ownership checks on;
    // the command line `--strict` is additive (there is no way to switch them
    // off from the command line once the project enables them).
    if (project.strict) opts.strict = true;
    if (!opts.iconSet && !project.icon.empty()) {
        opts.icon = joinProjectPath(project.dir, project.icon);
    }
    for (const std::string& folder : project.include) {
        opts.searchPaths.push_back(joinProjectPath(project.dir, folder));
    }
    // A project builds in its own cache folder so the working directory stays
    // clean and two projects never share generated files.
    if (opts.cacheDir == ".mkod-cache") {
        opts.cacheDir = (fs::path(project.dir) / ".mkod-cache").string();
    }
    if (opts.verbose) std::cout << "project " << project.path << "\n";
    return true;
}

struct BuildOutcome {
    bool ok = false;
    int exitCode = 0;
    std::string exePath;
    bool nativeBackend = false;   // MKOD 1.0.6: --memory-report covers the native runtime
};

BuildOutcome buildProgram(const Options& opts, Diagnostics& diags) {
    BuildOutcome outcome;
    std::error_code ec;
    if (!fs::is_regular_file(fs::path(opts.input), ec)) {
        std::cerr << "error MK6003: cannot open input file '" << opts.input << "'.\n";
        outcome.exitCode = 2;
        return outcome;
    }

    FrontEnd frontEnd = runFrontEnd(opts, diags, true);
    if (!frontEnd.ok) {
        renderDiagnostics(opts, diags);
        outcome.exitCode = 1;
        return outcome;
    }
    if (diags.warningCount() > 0) renderDiagnostics(opts, diags);

    const std::string name = baseName(opts.input);
    const std::string cacheDir = opts.cacheDir;
    const std::string cppPath = cacheDir + "/" + name + ".gen.cpp";
    const std::string hashPath = cacheDir + "/" + name + ".hash";
    outcome.exePath = opts.output.empty() ? (name + ".exe") : opts.output;

    // MKOD 1.0.2: PE options shared by both build paths.
    NativeOptions nativeOptions;
    nativeOptions.subsystem = opts.subsystem;
    nativeOptions.icon = opts.icon;
    nativeOptions.manifest = opts.manifest;
    nativeOptions.productName = opts.productName;
    nativeOptions.company = opts.company;
    nativeOptions.description = opts.description;
    nativeOptions.fileVersion = opts.fileVersion;
    nativeOptions.debug = opts.debug;

    std::string nativeReason;
    // MKOD 1.0.5 stage 7: the module dependency graph. Every module carries a
    // fingerprint of its own source plus the dependency closure, so both the
    // whole-program cache (native) and the per-module object cache (MSVC) key on
    // the modules that actually changed.
    const std::string buildContext = std::string("mkod") + MKOD_VERSION + "|" +
                                     (opts.debug ? "debug" : "release");
    const ModuleGraph graph = buildModuleGraph(frontEnd.program, buildContext);
    if (opts.verbose) {
        std::string line = "modules:";
        for (const ModuleNode& node : graph.nodes) line += " " + node.name + "@" + node.fingerprint;
        std::cout << line << "\n";
    }
    if (!opts.codeOnly && !opts.emitCpp && opts.backend != "msvc") {
        // 1.0.2 cache key: sources, standard library, options, compiler version
        // and the mkod_rt.dll hash, so any input change forces a rebuild.
        // 1.0.5 stage 7: the source part is the module graph's program key.
        std::string nativeKey = std::string("native|") + MKOD_VERSION + "|" +
                                (opts.debug ? "debug|" : "release|") + opts.linkMode + "|" +
                                opts.subsystem + "|" + opts.icon + "|" + opts.manifest + "|" +
                                opts.productName + "|" + opts.company + "|" + opts.description +
                                "|" + opts.fileVersion + "|" + graph.programKey;
        for (const ModuleNode& node : graph.nodes) {
            nativeKey += "|" + node.name + ":" + node.fingerprint;
        }
        std::string runtimeDllBytes;
        if (readFile(locateRuntimeDll(), runtimeDllBytes)) {
            nativeKey += "|rt:" + hashText(runtimeDllBytes);
        }
        const std::string nativeHash = hashText(nativeKey);
        std::string previous;
        const bool haveHash = readFile(hashPath, previous);
        const bool exeExists = fs::is_regular_file(fs::path(outcome.exePath), ec);
        if (!opts.force && haveHash && exeExists && previous == nativeHash) {
            if (!opts.quiet) std::cout << outcome.exePath << " up to date\n";
            outcome.ok = true;
            outcome.nativeBackend = true;
            return outcome;
        }
        NativeResult nativeResult =
            compileNative(frontEnd.program, frontEnd.sema, outcome.exePath, nativeOptions);
        if (nativeResult.ok) {
            std::string copyError;
            if (!copyRuntimeDllNextTo(outcome.exePath, copyError)) {
                std::cerr << "error MK6009: native backend needs mkod_rt.dll next to the executable: "
                          << copyError << "\n";
                outcome.exitCode = 2;
                return outcome;
            }
            writeFile(hashPath, nativeHash);
            if (!opts.quiet) std::cout << "built " << outcome.exePath << "\n";
            outcome.ok = true;
            outcome.nativeBackend = true;
            return outcome;
        }
        if (opts.backend == "native") {
            std::cerr << "error MK6007: " << nativeResult.message << "\n"
                      << "  Suggestion: remove the unsupported construct, or use --backend=msvc\n"
                      << "  (if Visual Studio is installed) / --backend=auto. Run 'markk doctor'.\n";
            outcome.exitCode = 2;
            return outcome;
        }
        if (!nativeResult.unsupported) {
            std::cerr << "error MK6007: native backend failed: " << nativeResult.message << "\n";
            outcome.exitCode = 2;
            return outcome;
        }
        nativeReason = nativeResult.message;
    }

    CodegenOptions codegenOptions;
    codegenOptions.sourceName = opts.input;
    if (opts.emitCpp || opts.codeOnly) {
        CodegenResult code = generateCpp(frontEnd.program, frontEnd.sema, codegenOptions);
        if (!writeFile(cppPath, code.cpp)) {
            std::cerr << "error MK6008: cannot write '" << cppPath << "'.\n";
            outcome.exitCode = 2;
            return outcome;
        }
        if (opts.emitCpp) std::cout << cppPath << "\n";
        if (opts.codeOnly) {
            outcome.ok = true;
            return outcome;
        }
    }

    ToolchainPaths toolchain = locateToolchain();
    if (toolchain.runtimeInclude.empty() && !exeDir.empty()) {
        std::error_code searchError;
        for (const char* suffix : {"/runtime/include", "/../runtime/include"}) {
            fs::path candidate = fs::path(exeDir + suffix);
            if (fs::is_directory(candidate, searchError)) {
                toolchain.runtimeInclude = candidate.string();
                break;
            }
        }
    }
    if (!backendAvailable(toolchain)) {
        if (opts.backend == "auto" && !nativeReason.empty()) {
            std::cerr << "error MK6007: the native backend cannot compile this program and no\n"
                      << "  MSVC backend is available.\n"
                      << "  Reason: " << nativeReason << "\n"
                      << "  Suggestion: use extern \"<dll>\": for DLL imports, install the Visual\n"
                      << "  Studio Build Tools (Desktop development with C++), or set MKOD_VSDEVCMD.\n"
                      << "  Run 'markk doctor'.\n";
            outcome.exitCode = 2;
            return outcome;
        }
        std::cerr << "error MK6005: cannot locate the MSVC toolchain (VsDevCmd.bat).\n"
                  << "  Suggestion: use --backend=native for the native subset, install the\n"
                  << "  Visual Studio Build Tools (Desktop development with C++), or set\n"
                  << "  MKOD_VSDEVCMD; run 'markk doctor' for a full diagnosis.\n";
        outcome.exitCode = 2;
        return outcome;
    }

    const bool linkDll = opts.linkMode == "dll";
    std::string runtimeInput;
    if (linkDll) {
        runtimeInput = locateRuntimeImportLib();
        if (runtimeInput.empty()) {
            std::cerr << "error MK6009: the runtime import library (mkod_rt.lib) was not found.\n"
                      << "  Suggestion: rebuild with 'cmake --build build --target mkod_rt' or set\n"
                      << "  MKOD_RUNTIME_IMPORT_LIB.\n";
            outcome.exitCode = 2;
            return outcome;
        }
        if (locateRuntimeDll().empty()) {
            std::cerr << "error MK6009: the runtime DLL (mkod_rt.dll) was not found.\n"
                      << "  Suggestion: rebuild with 'cmake --build build --target mkod_rt' or set\n"
                      << "  MKOD_RUNTIME_DLL.\n";
            outcome.exitCode = 2;
            return outcome;
        }
    } else {
        runtimeInput = locateRuntimeLib();
    }
    if (runtimeInput.empty()) {
        // The standard library declares its platform services as `mk_*` extern
        // functions implemented by mkod_rtlib.lib; fail with a precise message
        // instead of a wall of unresolved externals.
        bool needsRuntime = false;
        for (const ModuleInfo* mod : frontEnd.sema.modules) {
            for (const auto& entry : mod->funcs) {
                if (entry.second->isExtern && entry.second->emitName.rfind("mk_", 0) == 0) {
                    needsRuntime = true;
                    break;
                }
            }
            if (needsRuntime) break;
        }
        if (needsRuntime) {
            std::cerr << "error MK6009: the MKOD runtime library (mkod_rtlib.lib) was not found.\n"
                      << "  Suggestion: build it with 'cmake --build build --target mkod_rtlib',\n"
                      << "  or point MKOD_RUNTIME_LIB at its full path.\n";
            outcome.exitCode = 2;
            return outcome;
        }
    }

    // MKOD 1.0.5 stage 7: separate compilation with a cache. Every module of the
    // dependency graph becomes its own translation unit and object file, named
    // after the module fingerprint; an unchanged module keeps its object and only
    // the changed modules go through cl.exe again. The link step joins the
    // objects. The whole-program cache string is still checked first so an
    // untouched program builds nothing at all.
    const std::string incrementalKey = hashText(std::string("msvc|") + MKOD_VERSION + "|" +
                                                (opts.debug ? "debug|" : "release|") +
                                                opts.backend + "|" + opts.linkMode + "|" +
                                                graph.programKey);
    std::string previous;
    const bool haveHash = readFile(hashPath, previous);
    const bool exeExists = fs::is_regular_file(fs::path(outcome.exePath), ec);
    if (!opts.force && haveHash && exeExists && previous == incrementalKey) {
        if (!opts.quiet) std::cout << outcome.exePath << " up to date\n";
        outcome.ok = true;
        return outcome;
    }

    const std::string modsDir = cacheDir + "/mods";
    const std::string stdModsDir = sharedStdCacheDir();
    {
        std::error_code dirError;
        fs::create_directories(fs::path(modsDir), dirError);
        if (!stdModsDir.empty()) fs::create_directories(fs::path(stdModsDir), dirError);
    }

    std::vector<std::string> objects;
    size_t compiledUnits = 0;
    size_t reusedUnits = 0;
    std::vector<std::string> liveStems;
    std::vector<std::string> modulePrefixes;
    for (const ModuleNode& node : graph.nodes) {
        const std::string prefix = moduleFileStem(node.name) + "@";
        modulePrefixes.push_back(prefix);
        // The standard library modules share one cache across all programs;
        // a project module lives in the project's own cache.
        const bool stdModule = node.name.rfind("std.", 0) == 0 && !stdModsDir.empty();
        const std::string unitDir = stdModule ? stdModsDir : modsDir;
        const std::string stem = unitDir + "/" + prefix + node.fingerprint.substr(0, 16);
        const std::string unitCpp = stem + ".cpp";
        const std::string unitObj = stem + ".obj";
        if (!stdModule) liveStems.push_back(stem);
        objects.push_back(unitObj);
        std::error_code objectError;
        // `--force` recompiles the program's own modules; a standard library
        // object is keyed by its fingerprint (which already carries the
        // compiler version and the build mode), so it is still reusable.
        if ((!opts.force || stdModule) && fs::is_regular_file(fs::path(unitObj), objectError)) {
            ++reusedUnits;
            continue;
        }
        CodegenResult unit =
            generateCppUnit(frontEnd.program, frontEnd.sema, codegenOptions, node.name);
        if (!writeFile(unitCpp, unit.cpp)) {
            std::cerr << "error MK6008: cannot write '" << unitCpp << "'.\n";
            outcome.exitCode = 2;
            return outcome;
        }
        ObjectRequest objectRequest;
        objectRequest.cppFile = unitCpp;
        objectRequest.objectFile = unitObj;
        objectRequest.debug = opts.debug;
        if (!toolchain.runtimeInclude.empty())
            objectRequest.includeDirs.push_back(toolchain.runtimeInclude);
        std::string objectCommand;
        ProcessResult compile = compileObjectWithMsvc(objectRequest, toolchain, objectCommand);
        if (opts.verbose) std::cout << objectCommand << "\n";
        if (compile.exitCode != 0) {
            std::cerr << compile.output;
            std::cerr << "error MK6006: the C++ backend failed to compile module '" << node.name
                      << "' (cl.exe exit code " << compile.exitCode << ").\n";
            outcome.exitCode = 2;
            return outcome;
        }
        ++compiledUnits;
    }
    if (opts.verbose) {
        std::cout << "incremental: compiled " << compiledUnits << " of " << graph.nodes.size()
                  << " module unit(s), reused " << reusedUnits << " cached object(s)\n";
    }

    LinkRequest linkRequest;
    linkRequest.outputExe = outcome.exePath;
    linkRequest.objectFiles = objects;
    linkRequest.debug = opts.debug;
    for (const std::string& lib : frontEnd.sema.libraries) linkRequest.libraries.push_back(lib);
    if (!runtimeInput.empty()) linkRequest.linkInputs.push_back(runtimeInput);
    if (!linkDll) {
        // MKOD 1.0.6: the runtime library refers to the WebView2 loader for
        // `std.webview`; the static loader is linked next to it.
        const std::string webviewLib = locateWebView2Loader();
        if (!webviewLib.empty()) linkRequest.linkInputs.push_back(webviewLib);
    }
    std::string linkCommand;
    ProcessResult link = linkObjectsWithMsvc(linkRequest, toolchain, linkCommand);
    if (opts.verbose) std::cout << linkCommand << "\n";
    if (link.exitCode != 0) {
        std::cerr << link.output;
        std::cerr << "error MK6006: the C++ backend failed to link (link.exe exit code "
                  << link.exitCode << ").\n";
        outcome.exitCode = 2;
        return outcome;
    }
    pruneModuleCache(modsDir, liveStems, modulePrefixes);
    if (linkDll) {
        const std::string dllPath = locateRuntimeDll();
        std::error_code copyError;
        fs::path targetDir = fs::path(outcome.exePath).parent_path();
        if (targetDir.empty()) targetDir = ".";
        fs::create_directories(targetDir, copyError);
        const fs::path targetDll = targetDir / "mkod_rt.dll";
        fs::copy_file(fs::path(dllPath), targetDll, fs::copy_options::overwrite_existing,
                      copyError);
        if (copyError) {
            std::cerr << "warning: built against mkod_rt.dll but could not copy it next to '"
                      << outcome.exePath << "': " << copyError.message() << "\n";
        }
    }
    writeFile(hashPath, incrementalKey);
    if (!opts.quiet) std::cout << "built " << outcome.exePath << "\n";
    outcome.ok = true;
    return outcome;
}

int commandBuild(const Options& opts, bool runAfter) {
    if (opts.input.empty()) return fail("MK6002", "no input file given.");
    Diagnostics diags;
    BuildOutcome outcome = buildProgram(opts, diags);
    if (!outcome.ok) return outcome.exitCode;
    if (runAfter) {
        // Run the program with the console attached: output streams live and
        // programs that read from stdin keep working.
        std::cout.flush();
        std::cerr.flush();
        // MKOD 1.0.6: the native runtime prints its memory report when this
        // variable is set; the program itself is not recompiled for the flag.
        if (opts.memoryReport) SetEnvironmentVariableW(L"MKOD_MEMORY_REPORT", L"1");
        RunResult run = runProgramAttached(outcome.exePath, opts.programArgs);
        if (opts.memoryReport) {
            SetEnvironmentVariableW(L"MKOD_MEMORY_REPORT", nullptr);
            if (!outcome.nativeBackend) {
                std::cerr << "MKOD memory report: the MSVC backend uses C++ value types\n"
                          << "  (std::string / std::vector, destroyed automatically); the allocation\n"
                          << "  statistics come from the native backend runtime.\n";
            }
        }
        if (!run.launched) {
            std::cerr << "error MK6007: cannot run '" << outcome.exePath << "'";
            if (!run.launchError.empty()) std::cerr << ": " << run.launchError;
            std::cerr << "\n";
            return 2;
        }
        return run.exitCode;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// markk check / tokens / ast
// ---------------------------------------------------------------------------
int commandCheck(const Options& opts) {
    if (opts.input.empty()) return fail("MK6002", "no input file given.");
    Diagnostics diags;
    FrontEnd frontEnd = runFrontEnd(opts, diags, false);
    if (diags.hasErrors()) {
        renderDiagnostics(opts, diags);
        return 1;
    }
    if (!frontEnd.ok) return 1;
    if (diags.warningCount() > 0) renderDiagnostics(opts, diags);
    if (!opts.quiet) std::cout << opts.input << ": OK\n";
    return 0;
}

int commandTokens(const Options& opts) {
    if (opts.input.empty()) return fail("MK6002", "no input file given.");
    std::string source;
    if (!readFile(opts.input, source)) {
        return fail("MK6003", "cannot open input file '" + opts.input + "'.");
    }
    source = decodeSourceText(source);
    Diagnostics diags;
    Lexer lexer(source, opts.input, diags);
    std::vector<Token> tokens = lexer.run();
    dumpTokens(tokens);
    if (diags.hasErrors()) {
        renderDiagnostics(opts, diags);
        return 1;
    }
    return 0;
}

int commandAst(const Options& opts) {
    if (opts.input.empty()) return fail("MK6002", "no input file given.");
    std::string source;
    if (!readFile(opts.input, source)) {
        return fail("MK6003", "cannot open input file '" + opts.input + "'.");
    }
    source = decodeSourceText(source);
    Diagnostics diags;
    Lexer lexer(source, opts.input, diags);
    std::vector<Token> tokens = lexer.run();
    if (diags.hasErrors()) {
        renderDiagnostics(opts, diags);
        return 1;
    }
    Parser parser(std::move(tokens), baseName(opts.input), diags);
    Module mod = parser.parseModule();
    dumpModuleSummary(mod);
    if (diags.hasErrors()) {
        renderDiagnostics(opts, diags);
        return 1;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// markk clean / new / test
// ---------------------------------------------------------------------------
int commandClean(const Options& opts) {
    std::error_code ec;
    fs::path cache = fs::path(opts.cacheDir);
    if (!fs::exists(cache, ec)) {
        if (!opts.quiet) std::cout << opts.cacheDir << " is already clean\n";
        return 0;
    }
    const std::uintmax_t removed = fs::remove_all(cache, ec);
    if (ec) {
        return fail("MK6008", "cannot remove '" + opts.cacheDir + "': " + ec.message());
    }
    if (!opts.quiet) std::cout << "removed " << opts.cacheDir << " (" << removed << " entries)\n";
    return 0;
}

// MKOD 1.0.3: project templates for `markk new <name> --template <t>`. Every
// template writes `mkod.json` + `src/main.mkod` so `markk build` / `markk run`
// without arguments work in the new folder.
struct ProjectTemplate {
    std::string name;
    std::string summary;
    std::string main;  // src/main.mkod; `{{name}}` is replaced by the project name
    std::string backend;
    std::string subsystem;
};

std::string templateSource(const ProjectTemplate& t, const std::string& project) {
    std::string source = t.main;
    for (size_t at = source.find("{{name}}"); at != std::string::npos;
         at = source.find("{{name}}", at + project.size())) {
        source.replace(at, 8, project);
    }
    return source;
}

bool findTemplate(const std::string& name, ProjectTemplate& out) {
    static const ProjectTemplate templates[] = {
        {"console",
         "console program",
         "// {{name}}/src/main.mkod - created by 'markk new --template console'.\n"
         "\n"
         "import std.io\n"
         "\n"
         "fn main() -> i32:\n"
         "    print_line(\"Hello from {{name}}!\")\n"
         "    return 0\n",
         "auto", "console"},
        {"gui",
         "Win32 window",
         "// {{name}}/src/main.mkod - created by 'markk new --template gui'.\n"
         "\n"
         "import std.io\n"
         "import std.gui\n"
         "\n"
         "fn main() -> i32:\n"
         "    gui.init()\n"
         "    let window = gui.Window.create(\"{{name}}\", 640, 400)\n"
         "    if !window.valid():\n"
         "        print_line(\"window=false\")\n"
         "        return 1\n"
         "    print_line(\"window=true\")\n"
         "    window.free()\n"
         "    return 0\n",
         "auto", "console"},
        {"http",
         "HTTP/1.1 service",
         "// {{name}}/src/main.mkod - created by 'markk new --template http'.\n"
         "\n"
         "import std.io\n"
         "import std.http as http\n"
         "\n"
         "fn main() -> i32:\n"
         "    let server = http.HttpServer.create(\"127.0.0.1\", 0)\n"
         "    if !server.valid():\n"
         "        print_line(\"status=0\")\n"
         "        return 1\n"
         "    let port = server.port()\n"
         "    print_line(\"listening on http://127.0.0.1:{port}\")\n"
         "    let request = server.accept(100)\n"
         "    if request.handle != null:\n"
         "        request.respond_text(200, \"Hello from {{name}}!\")\n"
         "        request.free()\n"
         "    print_line(\"status=200\")\n"
         "    server.close()\n"
         "    return 0\n",
         "auto", "console"},
        {"lib",
         "library module plus console runner",
         "// {{name}}/src/main.mkod - created by 'markk new --template lib'.\n"
         "\n"
         "import std.io\n"
         "\n"
         "pub fn greet(who: str) -> str:\n"
         "    return \"Hello, \" + who + \"!\"\n"
         "\n"
         "fn main() -> i32:\n"
         "    print_line(greet(\"{{name}}\"))\n"
         "    return 0\n",
         "auto", "console"},
    };
    for (const ProjectTemplate& entry : templates) {
        if (entry.name == name) {
            out = entry;
            return true;
        }
    }
    return false;
}

std::string projectFileJson(const std::string& name, const ProjectTemplate& t) {
    return "{\n"
           "  \"name\": \"" + name + "\",\n"
           "  \"entry\": \"src/main.mkod\",\n"
           "  \"output\": \"" + name + ".exe\",\n"
           "  \"include\": [],\n"
           "  \"backend\": \"" + t.backend + "\",\n"
           "  \"link\": \"static\",\n"
           "  \"subsystem\": \"" + t.subsystem + "\"\n"
           "}\n";
}

int commandNew(const Options& opts) {
    if (opts.input.empty()) {
        return fail("MK6002", "no project name given.", "markk new hello");
    }
    const std::string name = opts.input;
    ProjectTemplate tmpl;
    if (!findTemplate(opts.templateName, tmpl)) {
        return fail("MK6002", "unknown template '" + opts.templateName +
                                  "' (expected console, gui, http or lib).",
                    "markk new hello --template console");
    }
    std::error_code ec;
    if (fs::exists(fs::path(name), ec)) {
        return fail("MK6008", "the directory '" + name + "' already exists.");
    }
    if (!fs::create_directories(fs::path(name) / "src", ec) && ec) {
        return fail("MK6008", "cannot create '" + name + "': " + ec.message());
    }

    const std::string program = templateSource(tmpl, name);
    const std::string project = projectFileJson(name, tmpl);
    const std::string readme =
        "# " + name + "\n"
        "\n"
        "An MKOD project generated by the MarkK compiler (" + tmpl.summary + ").\n"
        "\n"
        "The checked-in `.mkod-version` file selects the compiler version for this\n"
        "project and `mkod.json` describes how it is built; keep both in version\n"
        "control.\n"
        "\n"
        "```\n"
        "markk build\n"
        "markk run\n"
        "```\n"
        "\n"
        "Explicit command line options (`-o`, `--backend`, `--subsystem`, ...) win\n"
        "over the project file.\n";
    const std::string ignore = "/.mkod-cache/\n*.exe\n*.obj\n";
    const std::string versionFile = std::string(MKOD_VERSION) + "\n";

    if (!writeFile(name + "/src/main.mkod", program) ||
        !writeFile(name + "/mkod.json", project) || !writeFile(name + "/README.md", readme) ||
        !writeFile(name + "/.gitignore", ignore) ||
        !writeFile(name + "/.mkod-version", versionFile)) {
        return fail("MK6008", "cannot write the project files in '" + name + "'.");
    }
    if (!opts.quiet) {
        std::cout << "created project " << name << " (" << tmpl.name << " template)\n";
        std::cout << "  " << name << "/src/main.mkod\n";
        std::cout << "  " << name << "/mkod.json\n";
        std::cout << "  " << name << "/.mkod-version (" << MKOD_VERSION << ")\n";
        std::cout << "next: markk run (inside " << name << ")\n";
    }
    return 0;
}

// ---------------------------------------------------------------------------
// markk test : build and run every test program under tests/<suite>
// ---------------------------------------------------------------------------
struct TestRecord {
    std::string suite;
    std::string name;
    std::string file;
    std::string status;    // PASS, FAIL, SKIP
    std::string detail;
    std::string output;
    long long buildMs = 0;
    long long runMs = 0;
    int exitCode = 0;
};

std::string suiteOf(const std::string& root, const std::string& file) {
    std::error_code ec;
    fs::path relative = fs::relative(fs::path(file), fs::path(root), ec);
    if (ec) return "unknown";
    auto it = relative.begin();
    if (it == relative.end()) return "unknown";
    return it->string();
}

// Directory of the test relative to the root, always with '/' separators, so
// `--suite applications/gui` and `--suite gui` both work.
std::string relativeDirOf(const std::string& root, const std::string& file) {
    std::error_code ec;
    fs::path relative = fs::relative(fs::path(file), fs::path(root), ec);
    if (ec) return "";
    return relative.parent_path().generic_string();
}

bool suiteMatches(const std::string& relativeDir, const std::string& wanted) {
    if (wanted == "all") return true;
    if (relativeDir == wanted) return true;
    if (relativeDir.rfind(wanted + "/", 0) == 0) return true;
    // Match a nested segment as well: "gui" finds "applications/gui".
    std::string current;
    for (const char c : relativeDir) {
        if (c == '/') {
            if (current == wanted) return true;
            current.clear();
        } else {
            current += c;
        }
    }
    return current == wanted;
}

std::string cacheKeyOf(const std::string& relativeDir) {
    std::string key = relativeDir;
    std::replace(key.begin(), key.end(), '/', '-');
    return key.empty() ? std::string("root") : key;
}

int commandTest(const Options& opts) {
    const std::string requested = opts.input.empty() ? std::string("tests") : opts.input;
    std::error_code ec;
    if (!fs::is_directory(fs::path(requested), ec) &&
        !fs::is_regular_file(fs::path(requested), ec)) {
        return fail("MK6008", "the test directory '" + requested + "' does not exist.",
                    "markk test tests");
    }

    // MKOD 1.0.2: a single .mkod file is a one-program test run, so editors
    // (the VS Code Test Explorer) can run one test item at a time.
    const bool singleFile = fs::is_regular_file(fs::path(requested), ec);
    const std::string root =
        singleFile ? fs::path(requested).parent_path().string() : requested;

    std::vector<std::string> files;
    if (singleFile) {
        files.push_back(requested);
    } else {
        for (const fs::directory_entry& entry : fs::recursive_directory_iterator(fs::path(root), ec)) {
            if (!entry.is_regular_file()) continue;
            if (entry.path().extension() != ".mkod") continue;
            files.push_back(entry.path().string());
        }
        std::sort(files.begin(), files.end());
    }

    const std::string wanted = opts.suite.empty() ? std::string("all") : opts.suite;
    std::vector<TestRecord> records;
    for (const std::string& file : files) {
        const std::string suite = singleFile ? std::string("test") : suiteOf(root, file);
        const std::string relativeDir = singleFile ? std::string() : relativeDirOf(root, file);
        // `fixtures` holds deliberate compile errors used by the compiler test
        // suite; they are not runnable programs.
        if (suite == "fixtures" && wanted != "fixtures") continue;
        if (!suiteMatches(relativeDir, wanted)) continue;
        TestRecord record;
        record.suite = suite;
        record.name = baseName(file);
        record.file = file;
        const std::string cacheKey = cacheKeyOf(relativeDir);

        Options one = opts;
        one.input = file;
        one.quiet = true;
        one.output = fs::path(opts.cacheDir).string() + "/tests/" + cacheKey + "/" + record.name +
                     ".test.exe";
        one.cacheDir = fs::path(opts.cacheDir).string() + "/tests/" + cacheKey;

        Diagnostics diags;
        const auto buildStart = std::chrono::steady_clock::now();
        BuildOutcome outcome = buildProgram(one, diags);
        record.buildMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - buildStart)
                             .count();
        if (!outcome.ok) {
            record.status = "FAIL";
            record.detail = "build failed";
            std::ostringstream ss;
            diags.render(ss);
            record.output = ss.str();
            records.push_back(std::move(record));
            continue;
        }

        const auto runStart = std::chrono::steady_clock::now();
        ProcessResult run = runProgramWithTimeout(outcome.exePath, {}, opts.timeoutMs);
        record.runMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - runStart)
                           .count();
        record.exitCode = run.exitCode;
        record.output = run.output;
        if (run.exitCode == 0) {
            record.status = "PASS";
        } else if (run.exitCode == 77) {
            record.status = "SKIP";
            record.detail = run.output.empty() ? "environment not available" : run.output;
        } else {
            record.status = "FAIL";
            record.detail = run.launchFailed
                                ? ("cannot run: " + run.launchError)
                                : (run.exitCode == 124
                                       ? "timed out"
                                       : ("exit code " + std::to_string(run.exitCode)));
        }
        records.push_back(std::move(record));
    }

    if (records.empty()) {
        return fail("MK6008", "no .mkod test programs found for suite '" + wanted + "' under '" +
                                  root + "'.");
    }
    int passed = 0;
    int failed = 0;
    int skipped = 0;
    for (const TestRecord& record : records) {
        std::cout << record.status << "\t" << record.suite << "/" << record.name << "\t"
                  << record.runMs << " ms";
        if (!record.detail.empty()) std::cout << "\t" << record.detail;
        std::cout << "\n";
        if (record.status == "PASS") ++passed;
        else if (record.status == "SKIP") ++skipped;
        else ++failed;
        if (record.status == "FAIL" && !record.output.empty() && !opts.quiet) {
            std::cout << "  ---- output ----\n";
            std::istringstream lines(record.output);
            std::string line;
            int shown = 0;
            while (std::getline(lines, line) && shown < 20) {
                std::cout << "  " << line << "\n";
                ++shown;
            }
        }
    }

    std::cout << "\n" << passed << " passed, " << failed << " failed, " << skipped
              << " skipped (suite: " << wanted << ")\n";

    if (!opts.reportPath.empty()) {
        std::ostringstream report;
        report << "# MKOD test report\n\n";
        report << "Suite: `" << wanted << "`\n\n";
        report << "| Suite | Test | Status | Build ms | Run ms | Exit |\n";
        report << "|---|---|---|---|---|---|\n";
        for (const TestRecord& record : records) {
            report << "| " << record.suite << " | `" << record.name << "` | " << record.status
                   << " | " << record.buildMs << " | " << record.runMs << " | " << record.exitCode
                   << " |\n";
        }
        report << "\n" << passed << " passed, " << failed << " failed, " << skipped
               << " skipped.\n";
        if (failed > 0) {
            report << "\n## Failures\n\n";
            for (const TestRecord& record : records) {
                if (record.status != "FAIL") continue;
                report << "### " << record.suite << "/" << record.name << "\n\n";
                report << "- file: `" << record.file << "`\n";
                report << "- reason: " << record.detail << "\n\n";
                report << "```\n" << record.output << "\n```\n\n";
            }
        }
        if (!writeFile(opts.reportPath, report.str())) {
            std::cerr << "warning: cannot write the report to '" << opts.reportPath << "'.\n";
        } else if (!opts.quiet) {
            std::cout << "report written to " << opts.reportPath << "\n";
        }
    }
    return failed == 0 ? 0 : 1;
}

// ---------------------------------------------------------------------------
// markk doctor : diagnose backends, toolchain and runtime paths
// ---------------------------------------------------------------------------
int commandDoctor(const Options& opts) {
    ToolchainPaths toolchain = locateToolchain();
    if (toolchain.runtimeInclude.empty() && !exeDir.empty()) {
        std::error_code searchError;
        for (const char* suffix : {"/runtime/include", "/../runtime/include"}) {
            fs::path candidate = fs::path(exeDir + suffix);
            if (fs::is_directory(candidate, searchError)) {
                toolchain.runtimeInclude = candidate.string();
                break;
            }
        }
    }
    const std::string stdDir = resolveStdDir(opts);
    const std::string staticLib = locateRuntimeLib();
    const std::string importLib = locateRuntimeImportLib();
    const std::string runtimeDll = locateRuntimeDll();

    std::error_code ec;
    const bool msvcOk = backendAvailable(toolchain);
    const bool stdOk = !stdDir.empty() && fs::is_directory(fs::path(stdDir), ec);
    const bool includeOk = !toolchain.runtimeInclude.empty() &&
                           fs::is_directory(fs::path(toolchain.runtimeInclude), ec);
    const bool staticOk = !staticLib.empty();
    const bool dllOk = !importLib.empty() && !runtimeDll.empty();

    std::cout << "MarkK " << MKOD_VERSION << " (MKOD) doctor\n";
    std::cout << "  version       : " << MKOD_VERSION << "\n";
    std::cout << "  target        : Windows x64\n";
    std::cout << "  backend msvc  : " << (msvcOk ? "available" : "missing") << "\n";
    if (msvcOk) {
        std::cout << "    VsDevCmd    : " << toolchain.vsDevCmd << "\n";
    } else {
        std::cout << "    hint        : install VS Build Tools (C++ workload), set MKOD_VSDEVCMD,\n"
                  << "                  or use --backend=native for supported programs\n";
    }
    const bool nativeOk = true;   // compiled into this driver
    std::cout << "  backend native: " << (nativeOk ? "available (full language and standard library)" : "missing")
              << "\n";
    std::cout << "  std library   : " << (stdOk ? stdDir : "missing") << "\n";
    std::cout << "  runtime inc   : " << (includeOk ? toolchain.runtimeInclude : "missing") << "\n";
    std::cout << "  runtime static: " << (staticOk ? staticLib : "missing") << "\n";
    std::cout << "  runtime dll   : " << (runtimeDll.empty() ? "missing" : runtimeDll) << "\n";
    std::cout << "  runtime implib: " << (importLib.empty() ? "missing" : importLib) << "\n";
    std::cout << "  link=static   : " << (staticOk ? "ready" : "not ready") << "\n";
    std::cout << "  link=dll      : " << (dllOk ? "ready" : "not ready") << "\n";

    // Version switching context provided by the `mkod` dispatcher (absent when
    // markk.exe is started directly).
    const char* activeVersion = std::getenv("MKOD_ACTIVE_VERSION");
    if (activeVersion != nullptr && *activeVersion != '\0') {
        const char* activeSource = std::getenv("MKOD_ACTIVE_VERSION_SOURCE");
        const char* activeDir = std::getenv("MKOD_VERSION_DIR");
        std::cout << "  active version: " << activeVersion;
        if (activeSource != nullptr && *activeSource != '\0') {
            std::cout << " (selected by " << activeSource << ")";
        }
        std::cout << "\n";
        if (activeDir != nullptr && *activeDir != '\0') {
            std::cout << "  active folder : " << activeDir << "\n";
        }
    } else {
        std::cout << "  active version: (direct markk.exe, no dispatcher)\n";
    }

    const bool ready = stdOk && includeOk &&
                       ((nativeOk && !runtimeDll.empty()) || (msvcOk && staticOk));
    std::cout << "  result        : " << (ready ? "ready" : "incomplete") << "\n";
    return ready ? 0 : 1;
}

// ---------------------------------------------------------------------------
// markk fmt / markk lsp
// ---------------------------------------------------------------------------
// MKOD 1.0.3: `markk fmt <folder>` formats every `.mkod` under the folder
// (recursively) and reports how many files changed. `--check` never writes and
// exits 1 when any file needs formatting.
int formatFolder(const Options& opts, const std::string& folder) {
    std::error_code ec;
    std::vector<fs::path> files;
    for (fs::recursive_directory_iterator it(fs::path(folder), fs::directory_options::skip_permission_denied, ec), end;
         it != end && !ec; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        if (it->path().extension() != ".mkod") continue;
        files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());
    int formatted = 0;
    int unchanged = 0;
    int needsFormatting = 0;
    for (const fs::path& file : files) {
        std::string source;
        if (!readFile(file.string(), source)) {
            return fail("MK6003", "cannot open input file '" + file.string() + "'.");
        }
        const std::string result = formatMkodSource(source);
        if (result == source) {
            ++unchanged;
            continue;
        }
        if (opts.formatCheck) {
            std::cerr << file.string() << ": needs formatting\n";
            ++needsFormatting;
            continue;
        }
        if (!writeFile(file.string(), result)) {
            return fail("MK6008", "cannot write '" + file.string() + "'.");
        }
        ++formatted;
    }
    if (opts.formatCheck) {
        if (needsFormatting > 0) return 1;
        if (!opts.quiet) {
            std::cout << "0 formatted, " << unchanged << " already formatted in " << folder << "\n";
        }
        return 0;
    }
    if (!opts.quiet) {
        std::cout << formatted << " formatted, " << unchanged << " unchanged in " << folder << "\n";
    }
    return 0;
}

// ---------------------------------------------------------------------------
// MKOD 1.0.6 stage 5: `markk editors list|install|remove`
//
// The installer configures the editors it finds on the machine. This command
// does the same for a compiler that is already installed: `list` shows every
// supported editor and whether the MKOD support is present; `install` installs
// the VSIX package for the VS Code family (vscode, insiders, cursor, codium,
// windsurf) and copies/merges the drop-in configuration files that start
// `markk lsp` for the other editors (jetbrains, neovim, vim, sublime,
// notepadpp, kate, zed, helix, emacs); `remove` undoes it. Visual Studio
// (visualstudio) is VSIX-only: MKOD writes no configuration file for it, so
// install and remove only delete the obsolete `mkod-lsp.json` descriptor an
// earlier 1.0.6 build wrote; the MKOD.VisualStudio package is installed with
// VSIXInstaller.exe.
// `--editors <list>` narrows the editors and `--vsix <path>` names a package
// that is not next to markk.exe.
// ---------------------------------------------------------------------------
int commandEditors(const Options& opts) {
    const std::string action = opts.input.empty() ? std::string("list") : opts.input;
    if (action != "list" && action != "install" && action != "remove") {
        return fail("MK6004", "unknown editors action '" + action + "'.",
                    "Use 'markk editors list|install|remove'.");
    }
    bool wantNone = false;
    for (const std::string& id : opts.editors) {
        if (id == "none") wantNone = true;
    }
    if (wantNone) {
        if (!opts.quiet) std::cout << "MKOD editors (MarkK " << MKOD_VERSION << ")\n  no editor selected (--editors none)\n";
        return 0;
    }
    auto selected = [&](const std::string& id) {
        if (opts.editors.empty()) return true;
        for (const std::string& wanted : opts.editors) {
            if (wanted == id) return true;
        }
        return false;
    };
    const std::string extensionsDir =
        exeDir.empty() ? std::string() : exeDir + "\\extensions";
    std::string vsix;
    // MKOD 1.0.6: detect first. A machine without an editor has nothing to
    // install, so the package is only looked up when a VS Code family editor
    // is there; the drop-in editors need the files under extensions\<editor>.
    // Visual Studio (`package`) is VSIX-only and needs neither.
    std::vector<EditorInfo> candidates;
    size_t detected = 0;
    bool needVsix = false;
    for (const std::string& id : supportedEditorIds()) {
        if (!selected(id)) continue;
        EditorInfo info = findEditor(id);
        if (info.found) {
            ++detected;
            if (!info.files && !info.package) needVsix = true;
        }
        candidates.push_back(info);
    }
    if (action == "install" && needVsix) {
        vsix = findVsixPackage(opts.vsixPath, exeDir);
        if (vsix.empty()) {
            return fail("MK6010",
                        "the MKOD extension package (mkod-" MKOD_VERSION ".vsix) was not found.",
                        opts.vsixPath.empty()
                            ? "Install the package next to markk.exe (extensions/vscode) or pass --vsix <file>."
                            : "Check the path given with --vsix.");
        }
    }
    if (action == "install") {
        for (const EditorInfo& info : candidates) {
            if (!info.found) continue;
            if (!editorHasSources(info, extensionsDir)) {
                return fail("MK6012",
                            "the MKOD integration files for " + info.label + " (extensions\\" +
                                info.id + ") were not found.",
                            "Install the editor files next to markk.exe (extensions\\<editor>) or reinstall MKOD.");
            }
        }
    }
    if (!opts.quiet) {
        std::cout << "MKOD editors (MarkK " << MKOD_VERSION << ")\n";
        if (action == "install" && !vsix.empty()) std::cout << "  package: " << vsix << "\n";
    }
    bool failure = false;
    for (const EditorInfo& info : candidates) {
        if (!info.found) {
            if (!opts.quiet) std::cout << "  " << info.id << "  " << info.label << ": not installed\n";
            continue;
        }
        const std::string version = info.version.empty() ? std::string() : " " + info.version;
        if (action == "list") {
            if (info.package) {
                // Visual Studio is VSIX-only: the MKOD.VisualStudio package is
                // installed with VSIXInstaller.exe and MKOD writes no file into
                // the profile, so only an obsolete descriptor can be reported.
                std::cout << "  " << info.id << "  " << info.label << version << ": "
                          << info.launcher
                          << ", MKOD extension (VSIX package, no configuration files)";
                if (editorHasObsoleteDescriptor(info)) {
                    std::cout << ", obsolete mkod-lsp.json found";
                }
                std::cout << "\n";
                continue;
            }
            const bool installed = editorHasExtension(info, extensionsDir);
            if (info.files) {
                std::cout << "  " << info.id << "  " << info.label << version << ": "
                          << info.launcher
                          << (installed ? ", MKOD LSP installed" : ", MKOD LSP not installed")
                          << "\n";
            } else {
                std::cout << "  " << info.id << "  " << info.label << version << ": "
                          << info.launcher
                          << (installed ? ", MKOD extension installed"
                                        : ", MKOD extension not installed")
                          << "\n";
            }
            continue;
        }
        int exitCode = 1;
        std::string output;
        const bool ok = action == "install"
                            ? installEditorExtension(info, vsix, extensionsDir, exitCode, output)
                            : uninstallEditorExtension(info, extensionsDir, exitCode, output);
        const std::string what =
            info.package ? "MKOD extension (VSIX package)"
                         : (info.files ? "MKOD LSP configuration" : "MKOD extension");
        if (ok) {
            if (info.package) {
                // Visual Studio: MKOD writes nothing; install and remove only
                // delete the obsolete mkod-lsp.json descriptor.
                const std::string tail =
                    action == "install"
                        ? std::string("no configuration file written; install "
                                      "extensions\\visualstudio\\mkod-visualstudio-" MKOD_VERSION
                                      ".vsix with VSIXInstaller.exe")
                        : std::string("no configuration file to remove");
                std::cout << "  " << info.id << "  " << info.label << version << ": VSIX-only, "
                          << tail << "\n";
            } else {
                std::cout << "  " << info.id << "  " << info.label << version << ": "
                          << (action == "install" ? "installed the " : "removed the ") << what
                          << "\n";
            }
            if (info.files || info.package) {
                std::istringstream lines(output);
                std::string line;
                while (std::getline(lines, line)) {
                    if (!line.empty()) std::cout << "    " << line << "\n";
                }
            }
        } else if (info.files || info.package) {
            std::cout << "  " << info.id << "  " << info.label << version << ": the " << what
                      << " could not be "
                      << (action == "install" ? "installed" : "removed") << ": " << output;
            failure = true;
        } else {
            std::cout << "  " << info.id << "  " << info.label << version
                      << ": the MKOD extension could not be "
                      << (action == "install" ? "installed" : "removed") << " (exit code "
                      << exitCode << ")\n";
            failure = true;
        }
    }
    if (detected == 0) {
        // Naming an editor that is not installed is an error; the default
        // selection simply has nothing to do on a machine without an editor.
        if (!opts.editors.empty()) {
            std::cerr << "error MK6011: none of the selected editors is installed.\n";
            return 1;
        }
        if (!opts.quiet) std::cout << "  no supported editor was found\n";
        return 0;
    }
    return failure ? 1 : 0;
}

int commandFmt(const Options& opts) {
    if (opts.input.empty()) {
        return fail("MK6002", "no input file given.", "markk fmt <file|dir>");
    }
    std::error_code ec;
    if (fs::is_directory(fs::path(opts.input), ec)) {
        return formatFolder(opts, opts.input);
    }
    std::string source;
    if (!readFile(opts.input, source)) {
        return fail("MK6003", "cannot open input file '" + opts.input + "'.");
    }
    const std::string formatted = formatMkodSource(source);
    if (opts.formatCheck) {
        if (formatted == source) {
            if (!opts.quiet) std::cout << opts.input << ": formatted\n";
            return 0;
        }
        std::cerr << opts.input << ": needs formatting\n";
        return 1;
    }
    const std::string target = opts.output.empty() ? opts.input : opts.output;
    if (formatted == source) {
        if (!opts.quiet) std::cout << target << " unchanged\n";
        return 0;
    }
    if (!writeFile(target, formatted)) {
        return fail("MK6008", "cannot write '" + target + "'.");
    }
    if (!opts.quiet) std::cout << "formatted " << target << "\n";
    return 0;
}

int commandLsp(const Options& opts) {
    return runLanguageServer(resolveStdDir(opts), opts.verbose);
}

// ---------------------------------------------------------------------------
// Argument parsing
// ---------------------------------------------------------------------------
// MKOD 1.0.6 stage 5: `--editors <list>` selects the editors `markk editors`
// works on. The names are the same as the installer's `--editors` option, plus
// `all` (every installed editor, the default) and `none` (no editor at all).
bool applyEditorList(const std::string& text, Options& opts, int& exitCode) {
    opts.editorsSet = true;
    size_t start = 0;
    while (start <= text.size()) {
        const size_t comma = text.find(',', start);
        std::string item =
            text.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        const size_t first = item.find_first_not_of(" \t");
        const size_t last = item.find_last_not_of(" \t");
        item = first == std::string::npos ? std::string() : item.substr(first, last - first + 1);
        for (char& c : item) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (item.empty()) {
            exitCode = fail("MK6002",
                            "--editors expects a list (vscode,insiders,cursor,codium,windsurf,"
                            "jetbrains,visualstudio,neovim,vim,sublime,notepadpp,kate,zed,helix,"
                            "emacs,none).");
            return false;
        }
        if (item == "all") {
            opts.editors.clear();
        } else if (item == "none") {
            opts.editors.push_back("none");
        } else if (isSupportedEditor(item)) {
            opts.editors.push_back(item);
        } else {
            exitCode = fail("MK6002",
                            "unknown editor '" + item +
                                "' (expected vscode, insiders, cursor, codium, windsurf, "
                                "jetbrains, visualstudio, neovim, vim, sublime, notepadpp, kate, "
                                "zed, helix, emacs, all or none).");
            return false;
        }
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return true;
}

bool parseArgs(const std::vector<std::string>& args, Options& opts, int& exitCode) {
    opts.command = args.empty() ? std::string("help") : args[0];
    for (size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto value = [&](const char* what) -> std::string {
            if (i + 1 >= args.size()) {
                exitCode = fail("MK6002", std::string("missing value for ") + what + ".");
                return std::string();
            }
            return args[++i];
        };
        if (a == "-o" || a == "--output") {
            opts.output = value("--output");
            opts.outputSet = true;
        } else if (a == "--cache-dir") {
            opts.cacheDir = value("--cache-dir");
        } else if (a == "--suite") {
            opts.suite = value("--suite");
        } else if (a == "--report") {
            opts.reportPath = value("--report");
        } else if (a == "--timeout") {
            const std::string text = value("--timeout");
            opts.timeoutMs = std::atoi(text.c_str());
            if (opts.timeoutMs <= 0) opts.timeoutMs = 120000;
        } else if (a == "--std") {
            opts.stdDir = value("--std");
        } else if (a == "--backend") {
            opts.backend = value("--backend");
            opts.backendSet = true;
            if (opts.backend != "auto" && opts.backend != "native" && opts.backend != "msvc") {
                exitCode = fail("MK6002", "unknown backend '" + opts.backend +
                                               "' (expected auto, native or msvc).");
                return false;
            }
        } else if (a.rfind("--backend=", 0) == 0) {
            opts.backend = a.substr(10);
            opts.backendSet = true;
            if (opts.backend != "auto" && opts.backend != "native" && opts.backend != "msvc") {
                exitCode = fail("MK6002", "unknown backend '" + opts.backend +
                                               "' (expected auto, native or msvc).");
                return false;
            }
        } else if (a == "--link") {
            opts.linkMode = value("--link");
            opts.linkSet = true;
            if (opts.linkMode != "static" && opts.linkMode != "dll") {
                exitCode = fail("MK6002", "unknown link mode '" + opts.linkMode +
                                               "' (expected static or dll).");
                return false;
            }
        } else if (a == "--diagnostics-format") {
            opts.diagnosticsFormat = value("--diagnostics-format");
            if (opts.diagnosticsFormat == "msvc") opts.diagnosticsFormat = "colon";
            if (opts.diagnosticsFormat != "text" && opts.diagnosticsFormat != "colon") {
                exitCode = fail("MK6002", "unknown diagnostics format '" + opts.diagnosticsFormat +
                                               "' (expected text or colon).");
                return false;
            }
        } else if (a.rfind("--diagnostics-format=", 0) == 0) {
            opts.diagnosticsFormat = a.substr(21);
            if (opts.diagnosticsFormat == "msvc") opts.diagnosticsFormat = "colon";
            if (opts.diagnosticsFormat != "text" && opts.diagnosticsFormat != "colon") {
                exitCode = fail("MK6002", "unknown diagnostics format '" + opts.diagnosticsFormat +
                                               "' (expected text or colon).");
                return false;
            }
        } else if (a.rfind("--link=", 0) == 0) {
            opts.linkMode = a.substr(7);
            opts.linkSet = true;
            if (opts.linkMode != "static" && opts.linkMode != "dll") {
                exitCode = fail("MK6002", "unknown link mode '" + opts.linkMode +
                                               "' (expected static or dll).");
                return false;
            }
        } else if (a == "-I" || a == "--lib" || a == "--search") {
            opts.searchPaths.push_back(value("-I"));
        } else if (a == "--subsystem") {
            opts.subsystem = value("--subsystem");
            opts.subsystemSet = true;
            if (opts.subsystem != "console" && opts.subsystem != "windows") {
                exitCode = fail("MK6002", "unknown subsystem '" + opts.subsystem +
                                               "' (expected console or windows).");
                return false;
            }
        } else if (a.rfind("--subsystem=", 0) == 0) {
            opts.subsystem = a.substr(12);
            opts.subsystemSet = true;
            if (opts.subsystem != "console" && opts.subsystem != "windows") {
                exitCode = fail("MK6002", "unknown subsystem '" + opts.subsystem +
                                               "' (expected console or windows).");
                return false;
            }
        } else if (a == "--icon") {
            opts.icon = value("--icon");
            opts.iconSet = true;
        } else if (a.rfind("--icon=", 0) == 0) {
            opts.icon = a.substr(7);
            opts.iconSet = true;
        } else if (a == "--manifest") {
            opts.manifest = value("--manifest");
        } else if (a.rfind("--manifest=", 0) == 0) {
            opts.manifest = a.substr(11);
        } else if (a == "--product-name") {
            opts.productName = value("--product-name");
        } else if (a.rfind("--product-name=", 0) == 0) {
            opts.productName = a.substr(15);
        } else if (a == "--company") {
            opts.company = value("--company");
        } else if (a.rfind("--company=", 0) == 0) {
            opts.company = a.substr(10);
        } else if (a == "--description") {
            opts.description = value("--description");
        } else if (a.rfind("--description=", 0) == 0) {
            opts.description = a.substr(14);
        } else if (a == "--file-version") {
            opts.fileVersion = value("--file-version");
        } else if (a.rfind("--file-version=", 0) == 0) {
            opts.fileVersion = a.substr(15);
        } else if (a == "--emit-cpp") {
            opts.emitCpp = true;
        } else if (a == "--warnings-as-errors") {
            opts.warningsAsErrors = true;
        } else if (a == "--strict") {
            opts.strict = true;
        } else if (a == "--memory-report") {
            opts.memoryReport = true;
        } else if (a == "--template") {
            opts.templateName = value("--template");
        } else if (a.rfind("--template=", 0) == 0) {
            opts.templateName = a.substr(11);
        } else if (a == "--editors") {
            if (!applyEditorList(value("--editors"), opts, exitCode)) return false;
        } else if (a.rfind("--editors=", 0) == 0) {
            if (!applyEditorList(a.substr(10), opts, exitCode)) return false;
        } else if (a == "--vsix") {
            opts.vsixPath = value("--vsix");
        } else if (a.rfind("--vsix=", 0) == 0) {
            opts.vsixPath = a.substr(7);
        } else if (a == "--check") {
            opts.formatCheck = true;
        } else if (a == "-f" || a == "--force") {
            opts.force = true;
        } else if (a == "-g" || a == "--debug") {
            opts.debug = true;
        } else if (a == "-v" || a == "--verbose") {
            opts.verbose = true;
        } else if (a == "--dump-tokens") {
            opts.dumpTokens = true;
        } else if (a == "--dump-ast") {
            opts.dumpAst = true;
        } else if (a == "-q" || a == "--quiet") {
            opts.quiet = true;
        } else if (a == "-h" || a == "--help") {
            opts.command = "help";
        } else if (a == "-V" || a == "--version") {
            opts.command = "version";
        } else if (a == "--") {
            for (size_t j = i + 1; j < args.size(); ++j) {
                if (opts.command == "run" && !opts.input.empty()) opts.programArgs.push_back(args[j]);
                else if (opts.input.empty()) opts.input = args[j];
                else {
                    exitCode = fail("MK6004", "unexpected argument '" + args[j] + "'.");
                    return false;
                }
            }
            break;
        } else if (!a.empty() && a[0] == '-' && a != "-") {
            if (opts.command == "run" && !opts.input.empty()) {
                opts.programArgs.push_back(a);
                continue;
            }
            exitCode = fail("MK6004", "unknown option '" + a + "'.");
            return false;
        } else if (opts.input.empty() || opts.command == "test") {
            opts.input = a;
        } else if (opts.command == "run") {
            opts.programArgs.push_back(a);
        } else {
            exitCode = fail("MK6004", "unexpected argument '" + a + "'.");
            return false;
        }
        if (exitCode != 0) return false;
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    std::cout.rdbuf(new ConsoleStreamBuf(GetStdHandle(STD_OUTPUT_HANDLE), std::cout.rdbuf()));
    std::cerr.rdbuf(new ConsoleStreamBuf(GetStdHandle(STD_ERROR_HANDLE), std::cerr.rdbuf()));

    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);

    if (argc > 0 && argv[0] != nullptr) {
        std::error_code ec;
        fs::path self = fs::weakly_canonical(fs::path(argv[0]), ec);
        exeDir = ec ? fs::path(argv[0]).parent_path().string() : self.parent_path().string();
    }

    if (args.empty()) {
        usage();
        return 1;
    }

    const std::string command = args[0];
    if (command == "--help" || command == "-h" || command == "help") {
        usage();
        return 0;
    }
    if (command == "--version" || command == "-V" || command == "version") {
        printVersion();
        return 0;
    }

    Options opts;
    opts.cacheDir = ".mkod-cache";
    int exitCode = 0;
    if (!parseArgs(args, opts, exitCode)) return exitCode;

    if (opts.command == "help") {
        usage();
        return 0;
    }
    if (opts.command == "version") {
        printVersion();
        return 0;
    }
    if (!isCommand(command)) {
        return fail("MK6000", "unknown command '" + command + "'.",
                    "Run 'markk --help' for the list of commands.");
    }
    if (command == "doctor") return commandDoctor(opts);
    if (command == "editors") return commandEditors(opts);
    if (command == "fmt" || command == "format") return commandFmt(opts);
    if (command == "lsp") return commandLsp(opts);

    if (command == "build") {
        if (!applyProjectFile(opts, exitCode)) return exitCode;
        return commandBuild(opts, false);
    }
    if (command == "run") {
        if (!applyProjectFile(opts, exitCode)) return exitCode;
        return commandBuild(opts, true);
    }
    if (command == "emit-cpp" || command == "cgen") {
        if (!applyProjectFile(opts, exitCode)) return exitCode;
        opts.codeOnly = true;
        opts.emitCpp = true;
        opts.quiet = true;
        return commandBuild(opts, false);
    }
    if (command == "check") {
        if (!applyProjectFile(opts, exitCode)) return exitCode;
        return commandCheck(opts);
    }
    if (command == "tokens") return commandTokens(opts);
    if (command == "ast") return commandAst(opts);
    if (command == "clean") return commandClean(opts);
    if (command == "new") return commandNew(opts);
    if (command == "test") return commandTest(opts);
    return fail("MK6000", "unknown command '" + command + "'.");
}
