// codegen.hpp - MKOD -> C++20 backend (MarkK 1.0)
//
// Translates a type-checked program into a single C++20 translation unit. Every
// MKOD declaration is emitted under a mangled name derived from its module, so
// two modules may declare the same name without colliding.
#pragma once

#include "../sema/sema.hpp"
#include "../modules/program.hpp"

#include <string>

namespace mkod {

struct CodegenOptions {
    std::string sourceName;   // for the header comment (e.g. "hello.mkod")
};

struct CodegenResult {
    bool ok = false;
    std::string cpp;          // the generated translation unit
};

CodegenResult generateCpp(const Program& program, const SemaResult& sema,
                          const CodegenOptions& options = {});

// MKOD 1.0.5 stage 7: the translation unit of one module. It carries the shared
// declarations (types, prototypes, global declarations) of the whole program
// plus the *definitions* of that module's own functions, methods, lambdas and
// globals, so that each module can be compiled to its own object file and the
// object reused until the module (or one of its imports) changes. The interface
// dispatchers and the entry point live in the root module's unit; a monomorphized
// generic instance lives in the unit of the module that declares it.
CodegenResult generateCppUnit(const Program& program, const SemaResult& sema,
                              const CodegenOptions& options, const std::string& moduleName);

} // namespace mkod
