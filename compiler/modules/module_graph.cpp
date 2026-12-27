// module_graph.cpp - module dependency graph and per-module fingerprints
// (MKOD 1.0.5 stage 7).
#include "module_graph.hpp"

#include <fstream>
#include <sstream>
#include <unordered_map>

namespace mkod {
namespace {

bool readWholeFile(const std::string& path, std::string& out) {
    if (path.empty()) return false;
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream buffer;
    buffer << in.rdbuf();
    out = buffer.str();
    return true;
}

}  // namespace

std::string moduleGraphHash(const std::string& text) {
    unsigned long long hash = 1469598103934665603ull;
    for (unsigned char c : text) {
        hash ^= c;
        hash *= 1099511628211ull;
    }
    std::ostringstream ss;
    ss << std::hex << hash;
    return ss.str();
}

const ModuleNode* ModuleGraph::find(const std::string& name) const {
    for (const ModuleNode& node : nodes) {
        if (node.name == name) return &node;
    }
    return nullptr;
}

ModuleGraph buildModuleGraph(const Program& program, const std::string& context) {
    ModuleGraph graph;
    std::unordered_map<std::string, size_t> indexOf;

    for (const auto& module : program.modules) {
        if (!module) continue;
        ModuleNode node;
        node.name = module->name;
        node.file = module->file;
        std::string text;
        if (readWholeFile(module->file, text)) {
            node.fromFile = true;
            node.sourceHash = moduleGraphHash(text);
        } else {
            // A module without a readable file (the editor buffer of an
            // unsaved file) hashes its name; it never hits the disk cache
            // anyway because its fingerprint is built from the context.
            node.sourceHash = moduleGraphHash("no-file:" + module->name);
        }
        for (const ImportDecl& import : module->imports) {
            std::string dep;
            for (const std::string& part : import.path) {
                if (!dep.empty()) dep += ".";
                dep += part;
            }
            if (!dep.empty()) node.imports.push_back(dep);
        }
        indexOf[node.name] = graph.nodes.size();
        graph.nodes.push_back(std::move(node));
    }

    // The loader stores modules in dependency order, so a module's imports are
    // already fingerprinted when the module itself is reached. A second pass
    // catches the (impossible in a loaded program) forward reference by simply
    // leaving it out - the context still ties the build together.
    for (ModuleNode& node : graph.nodes) {
        std::string material = "mod|" + context + "|" + node.name + "|" + node.sourceHash;
        for (const std::string& dep : node.imports) {
            auto it = indexOf.find(dep);
            if (it == indexOf.end()) continue;
            const ModuleNode& depNode = graph.nodes[it->second];
            if (&depNode == &node) continue;
            material += "|" + dep + ":" + depNode.fingerprint;
        }
        node.fingerprint = moduleGraphHash(material);
    }

    if (program.root != nullptr) graph.root = program.root->name;
    std::string programMaterial = "prog|" + context;
    for (const ModuleNode& node : graph.nodes) {
        programMaterial += "|" + node.name + ":" + node.fingerprint;
    }
    graph.programKey = moduleGraphHash(programMaterial);
    return graph;
}

}  // namespace mkod
