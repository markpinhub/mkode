// module_loader.cpp - resolves `import` declarations to source files (MarkK 1.0)
#include "module_loader.hpp"

#include "../lexer/lexer.hpp"
#include "../lexer/source_text.hpp"
#include "../parser/parser.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>

namespace mkod {

namespace fs = std::filesystem;

namespace {

std::string joinPath(const std::vector<std::string>& parts, size_t from) {
    std::string out;
    for (size_t i = from; i < parts.size(); ++i) {
        if (!out.empty()) out += "/";
        out += parts[i];
    }
    return out;
}

std::string dottedName(const std::vector<std::string>& parts) {
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) out += ".";
        out += parts[i];
    }
    return out;
}

bool readWholeFile(const std::string& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

std::string normalize(const std::string& path) {
    std::error_code ec;
    fs::path p = fs::weakly_canonical(fs::path(path), ec);
    std::string s = ec ? fs::path(path).lexically_normal().string() : p.string();
    for (char& c : s) {
        if (c == '\\') c = '/';
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

}  // namespace

bool ModuleLoader::loadModule(const std::string& resolvedPath, const std::string& moduleName,
                              int importLine, Program& program) {
    const std::string key = normalize(resolvedPath);
    auto found = loaded_.find(key);
    if (found != loaded_.end()) return true;  // already part of the program

    for (size_t i = 0; i < inProgress_.size(); ++i) {
        if (inProgress_[i] == key) {
            std::string chain;
            for (size_t j = i; j < inProgressNames_.size(); ++j) chain += inProgressNames_[j] + " -> ";
            chain += moduleName;
            diags_.error(SourceLoc{resolvedPath, importLine, 0}, "MK4003",
                         "Cyclic import detected: " + chain + ".",
                         "Remove the import that closes the cycle (MKOD 1.0 has no forward "
                         "declarations across modules).");
            return false;
        }
    }

    std::unique_ptr<Module> mod;
    if (!parseFile(resolvedPath, moduleName, mod)) return false;

    // Reserve the slot before recursing so that module indices stay stable.
    const size_t index = program.modules.size();
    program.modules.push_back(nullptr);
    loaded_[key] = index;

    inProgress_.push_back(key);
    inProgressNames_.push_back(moduleName);
    bool ok = true;
    for (const ImportDecl& imp : mod->imports) {
        std::vector<std::string> tried;
        std::string target = resolveImport(imp.path, resolvedPath, tried);
        if (target.empty()) {
            std::string where;
            for (const std::string& t : tried) {
                if (!where.empty()) where += ", ";
                where += t;
            }
            diags_.error(imp.loc, "MK4002",
                         "Cannot find module '" + dottedName(imp.path) + "'.",
                         where.empty() ? std::string() : ("Searched: " + where));
            ok = false;
            continue;
        }
        if (!loadModule(target, dottedName(imp.path), imp.loc.line, program)) ok = false;
    }
    inProgress_.pop_back();
    inProgressNames_.pop_back();

    if (!ok) {
        program.modules.pop_back();
        loaded_.erase(key);
        return false;
    }
    program.modules[index] = std::move(mod);
    return true;
}

bool ModuleLoader::load(const std::string& rootPath, const std::string& rootModuleName,
                        Program& program) {
    std::error_code ec;
    if (!fs::is_regular_file(fs::path(rootPath), ec)) {
        diags_.error(SourceLoc{rootPath, 0, 0}, "MK6003",
                     "Cannot open input file '" + rootPath + "'.");
        return false;
    }
    const size_t rootIndex = program.modules.size();
    if (!loadModule(rootPath, rootModuleName, 0, program)) return false;
    program.root = program.modules[rootIndex].get();
    return true;
}

// MKOD 1.0.2: parses `text` as the root module and loads its imports from disk.
bool ModuleLoader::loadFromText(const std::string& text, const std::string& displayPath,
                                const std::string& rootModuleName, Program& program) {
    const std::string source = decodeSourceText(text);
    const int before = diags_.errorCount();
    Lexer lexer(source, displayPath, diags_);
    std::vector<Token> tokens = lexer.run();
    if (diags_.errorCount() != before) return false;
    Parser parser(std::move(tokens), rootModuleName, diags_);
    auto root = std::make_unique<Module>(parser.parseModule());
    if (diags_.errorCount() != before) return false;

    // Reserve the root slot last so dependencies precede it, like load().
    const size_t rootIndex = program.modules.size();
    program.modules.push_back(nullptr);
    bool ok = true;
    for (const ImportDecl& imp : root->imports) {
        std::string dotted;
        for (size_t i = 0; i < imp.path.size(); ++i) {
            if (i) dotted += ".";
            dotted += imp.path[i];
        }
        std::vector<std::string> tried;
        std::string target = resolveImport(imp.path, displayPath, tried);
        if (target.empty()) {
            std::string where;
            for (const std::string& t : tried) {
                if (!where.empty()) where += ", ";
                where += t;
            }
            diags_.error(imp.loc, "MK4002", "Cannot find module '" + dotted + "'.",
                         where.empty() ? std::string() : ("Searched: " + where));
            ok = false;
            continue;
        }
        if (!loadModule(target, dotted, imp.loc.line, program)) ok = false;
    }
    if (!ok) {
        program.modules.pop_back();
        return false;
    }
    program.modules[rootIndex] = std::move(root);
    program.root = program.modules[rootIndex].get();
    return true;
}

ModuleLoader::ModuleLoader(Diagnostics& diags, ModuleSearchPaths search)
    : diags_(diags), search_(std::move(search)) {}

std::string ModuleLoader::resolveImport(const std::vector<std::string>& path,
                                        const std::string& importingFile,
                                        std::vector<std::string>& tried) {
    if (path.empty()) return std::string();
    auto tryCandidate = [&](const fs::path& candidate) -> std::string {
        tried.push_back(candidate.string());
        std::error_code ec;
        if (fs::is_regular_file(candidate, ec)) return candidate.string();
        return std::string();
    };

    // 1. `import std.x` maps onto <stdDir>/x.mkod.
    if (path[0] == "std" && !search_.stdDir.empty()) {
        fs::path cand = fs::path(search_.stdDir) / (joinPath(path, 1) + ".mkod");
        std::string hit = tryCandidate(cand);
        if (!hit.empty()) return hit;
    }

    // 2. Extra search roots / the project root.
    for (const std::string& root : search_.paths) {
        fs::path cand = fs::path(root) / (joinPath(path, 0) + ".mkod");
        std::string hit = tryCandidate(cand);
        if (!hit.empty()) return hit;
    }

    // 3. Relative to the importing file (a sibling file or a sibling folder).
    if (!importingFile.empty()) {
        fs::path dir = fs::path(importingFile).parent_path();
        std::string hit = tryCandidate(dir / (joinPath(path, path.size() - 1) + ".mkod"));
        if (!hit.empty()) return hit;
        hit = tryCandidate(dir / (joinPath(path, 0) + ".mkod"));
        if (!hit.empty()) return hit;
    }
    return std::string();
}

bool ModuleLoader::parseFile(const std::string& path, const std::string& moduleName,
                             std::unique_ptr<Module>& out) {
    std::string source;
    if (!readWholeFile(path, source)) {
        diags_.error(SourceLoc{path, 0, 0}, "MK4002",
                     "Cannot open module file '" + path + "'.");
        return false;
    }
    source = decodeSourceText(source);
    int before = diags_.errorCount();
    Lexer lexer(source, path, diags_);
    std::vector<Token> tokens = lexer.run();
    if (diags_.errorCount() != before) return false;

    Parser parser(std::move(tokens), moduleName, diags_);
    auto mod = std::make_unique<Module>(parser.parseModule());
    if (diags_.errorCount() != before) return false;
    out = std::move(mod);
    return true;
}

} // namespace mkod
