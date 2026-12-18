// lsp.hpp - MKOD language server (MarkK 1.0.1).
#pragma once

#include <string>

namespace mkod {

// Runs a JSON-RPC Language Server Protocol loop on stdin/stdout until the
// client sends "exit" (or the input stream closes). Returns the process exit
// code recommended by the LSP specification (0 after shutdown, 1 otherwise).
int runLanguageServer(const std::string& stdDir, bool verbose);

}  // namespace mkod
