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

} // namespace mkod
