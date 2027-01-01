// native.hpp - MKOD 1.0.2 native x64 backend.
//
// The native backend lowers the complete MKOD language directly to x64 machine
// code and writes a PE32+ executable without invoking a C++ compiler. Programs
// that need a feature outside the native subset report `unsupported` with a
// reason so the driver can fall back to MSVC (auto) or emit MK6007.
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

// Extra PE options for the native backend (MKOD 1.0.2). Every executable gets
// a VS_VERSIONINFO resource and an embedded manifest; these fields customise
// them. `subsystem` is "console" (default) or "windows".
struct NativeOptions {
    std::string subsystem = "console";  // console | windows
    std::string icon;                   // path to a .ico file (empty: no icon)
    std::string manifest;               // path to a manifest file (empty: built-in)
    std::string productName;            // default: "MKOD"
    std::string company;                // default: "MKOD"
    std::string description;            // default: productName
    std::string fileVersion;            // a.b.c.d, default: compiler version
    bool debug = false;                 // -g: emit debug map file next to the exe
};

// Compiles `sema.rootModule` (and non-std helper modules) to a PE32+ x64
// executable at `outputExe`. The produced executable imports its output
// helpers from mkod_rt.dll and ExitProcess from kernel32.dll.
NativeResult compileNative(const Program& program, const SemaResult& sema,
                           const std::string& outputExe,
                           const NativeOptions& options = NativeOptions());

}  // namespace mkod
