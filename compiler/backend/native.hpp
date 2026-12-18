// native.hpp - MKOD 1.0.1 native x64 backend.
//
// The native backend lowers a scalar subset of MKOD directly to x64 machine
// code and writes a PE32+ executable without invoking a C++ compiler. Programs
// using unsupported language features report `unsupported` with a reason so
// the driver can fall back to MSVC (auto) or emit MK6007.
#pragma once

#include "../ast/ast.hpp"
#include "../sema/sema.hpp"

#include <string>

namespace mkod {

struct NativeResult {
    bool ok = false;
    bool unsupported = false;   // program needs features outside the native backend (legacy C headers)
    std::string message;        // unsupported reason or error text
};

// Compiles `sema.rootModule` (and non-std helper modules) to a PE32+ x64
// executable at `outputExe`. The produced executable imports its output
// helpers from mkod_rt.dll and ExitProcess from kernel32.dll.
NativeResult compileNative(const Program& program, const SemaResult& sema,
                           const std::string& outputExe);

}  // namespace mkod
