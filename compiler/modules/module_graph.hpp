// module_graph.hpp - the module dependency graph of a program (MKOD 1.0.5 stage 7)
//
// Every module of a program gets a *fingerprint*: a hash of its own source text
// plus the fingerprints of every module it imports (a Merkle hash over the
// dependency closure). A module's generated code depends only on its own text
// and on the modules it imports, so an unchanged fingerprint means the cached
// compilation unit of that module can be reused by the next build.
//
// `context` folds the things that are not part of any source file into every
// fingerprint: the compiler version, the backend, the build flags and the
// runtime library the program is linked against.
#pragma once

#include "program.hpp"

#include <string>
#include <vector>

namespace mkod {

struct ModuleNode {
    std::string name;                  // module name, e.g. "std.io"
    std::string file;                  // source path (empty when there is none)
    std::string sourceHash;            // hash of the module's own source
    std::vector<std::string> imports;  // direct dependencies, by module name
    std::string fingerprint;           // hash of source + dependency closure + context
    bool fromFile = false;             // false: the text was not available
};

struct ModuleGraph {
    std::vector<ModuleNode> nodes;  // dependency order (root last)
    std::string root;               // name of the root module
    std::string programKey;         // hash over every node fingerprint + context

    const ModuleNode* find(const std::string& name) const;
};

// Builds the graph of a loaded program. `context` is mixed into every
// fingerprint so a different compiler version or backend never reuses a cached
// unit.
ModuleGraph buildModuleGraph(const Program& program, const std::string& context);

// FNV-1a over a string, printed as hex. Used for module fingerprints and as the
// cache key of the build cache.
std::string moduleGraphHash(const std::string& text);

}  // namespace mkod
