// module_loader.hpp - resolves `import` declarations to source files (MarkK 1.0)
//
// MKOD modules are addressed by a dotted path (`import std.io`), which maps onto
// a source file (`std/io.mkod`). The loader searches, in order:
//
//   1. the MKOD standard library directory for the `std` root,
//   2. every directory passed on the command line (-I / --lib / --search),
//   3. the directory of the importing file (relative imports).
//
// The loader performs a depth-first walk so that dependencies are loaded before
// their dependents, and reports MK4xxx diagnostics for missing or cyclic
// imports.
#pragma once

#include "program.hpp"
#include "../diagnostics/diagnostics.hpp"

#include <string>
#include <unordered_map>
#include <vector>

namespace mkod {

struct ModuleSearchPaths {
    std::vector<std::string> paths;  // extra search roots (directories)
    std::string stdDir;              // root of the MKOD standard library
};

class ModuleLoader {
public:
    ModuleLoader(Diagnostics& diags, ModuleSearchPaths search);

    // Parses the root file and, transitively, every module it imports.
    // Returns false when a diagnostic prevented the program from being loaded.
    bool load(const std::string& rootPath, const std::string& rootModuleName, Program& program);

    // MKOD 1.0.2: loads a module whose source is already in memory (the editor
    // buffer of an unsaved file) plus every module it imports from disk. Used
    // by the language server so semantic diagnostics reflect unsaved edits.
    bool loadFromText(const std::string& text, const std::string& displayPath,
                      const std::string& rootModuleName, Program& program);

private:
    // Loads (if not already loaded) the module addressed by `path` and appends
    // it to the program after its own dependencies.
    bool loadModule(const std::string& resolvedPath, const std::string& moduleName,
                    int importLine, Program& program);

    bool parseFile(const std::string& path, const std::string& moduleName,
                   std::unique_ptr<Module>& out);

    // Resolves a dotted import path to an existing file, or returns an empty
    // string when nothing was found (searched locations go to `tried`).
    std::string resolveImport(const std::vector<std::string>& path,
                              const std::string& importingFile,
                              std::vector<std::string>& tried);

    Diagnostics& diags_;
    ModuleSearchPaths search_;
    std::unordered_map<std::string, size_t> loaded_;  // normalized path -> module index
    std::vector<std::string> inProgress_;             // normalized paths on the DFS stack
    std::vector<std::string> inProgressNames_;
};

} // namespace mkod
