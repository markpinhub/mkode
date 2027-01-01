// program.hpp - a fully loaded MKOD program (MarkK 1.0)
#pragma once

#include "../ast/ast.hpp"

#include <memory>
#include <string>
#include <vector>

namespace mkod {

// The root module plus every module it transitively imports. Modules are
// ordered so that a dependency always precedes the modules that import it; the
// root module is last.
struct Program {
    std::vector<std::unique_ptr<Module>> modules;
    const Module* root = nullptr;

    const Module* findModule(const std::string& name) const {
        for (const auto& m : modules) {
            if (m->name == name) return m.get();
        }
        return nullptr;
    }
};

} // namespace mkod
