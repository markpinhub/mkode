// toolchain.hpp - MSVC backend invocation (MarkK 1.0)
//
// The MarkK backend turns the generated C++20 translation unit into a native
// Windows executable by shelling out to cl.exe inside a Visual Studio developer
// environment (VsDevCmd.bat). Everything here is Windows specific; on other
// platforms the driver reports MK6005.
#pragma once

#include "../diagnostics/diagnostics.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace mkod {

struct ToolchainPaths {
    std::string vsDevCmd;        // VsDevCmd.bat, empty when not found
    std::string runtimeInclude;  // directory containing mkod/runtime.hpp
};

// Locates the Visual Studio developer prompt and the MKOD runtime headers.
// The MKOD_VSDEVCMD / MKOD_RUNTIME_INCLUDE environment variables win over the
// paths baked in at configure time.
ToolchainPaths locateToolchain();

struct ProcessResult {
    int exitCode = -1;
    std::string output;
    bool launchFailed = false;
    unsigned int win32Error = 0;
    std::string launchError;
};

// Runs a command through cmd.exe inside the VS developer environment.
ProcessResult runInVsEnvironment(const std::string& command, const ToolchainPaths& toolchain,
                                 size_t maxOutputBytes = 64 * 1024);

struct CompileRequest {
    std::string cppFile;
    std::string objectFile;
    std::string outputExe;
    std::vector<std::string> includeDirs;
    std::vector<std::string> libraries;    // "user32" -> user32.lib
    std::vector<std::string> linkInputs;   // verbatim, e.g. a path to mkod_rtlib.lib
    bool debug = false;
};

// Compiles `cppFile` into `outputExe`. `commandLine` receives the cl.exe
// invocation for diagnostics / verbose output.
ProcessResult compileWithMsvc(const CompileRequest& request, const ToolchainPaths& toolchain,
                              std::string& commandLine);

// MKOD 1.0.5 stage 7: separate compilation. One module translation unit is
// compiled to an object file with `cl /c`, and the objects are linked in a
// second step, so an unchanged module object can be reused from the build cache.
struct ObjectRequest {
    std::string cppFile;
    std::string objectFile;
    std::vector<std::string> includeDirs;
    bool debug = false;
};

ProcessResult compileObjectWithMsvc(const ObjectRequest& request, const ToolchainPaths& toolchain,
                                    std::string& commandLine);

struct LinkRequest {
    std::vector<std::string> objectFiles;
    std::string outputExe;
    std::vector<std::string> libraries;    // "user32" -> user32.lib
    std::vector<std::string> linkInputs;   // verbatim, e.g. mkod_rtlib.lib
    bool debug = false;
};

ProcessResult linkObjectsWithMsvc(const LinkRequest& request, const ToolchainPaths& toolchain,
                                  std::string& commandLine);

// Runs a produced executable and captures its combined output.
ProcessResult runProgram(const std::string& exePath, const std::vector<std::string>& args,
                         size_t maxOutputBytes = 1024 * 1024);

// Result of `markk run`: a launch failure is different from a program exit
// code that happens to be negative (for example an NTSTATUS crash code).
struct RunResult {
    bool launched = false;
    int exitCode = 1;
    unsigned int win32Error = 0;
    std::string launchError;
};

// Runs a produced executable with the parent console and standard handles
// attached, so output streams live and interactive input works (`markk run`).
RunResult runProgramAttached(const std::string& exePath, const std::vector<std::string>& args);

// Runs a produced executable with a timeout, capturing its combined output.
ProcessResult runProgramWithTimeout(const std::string& exePath,
                                    const std::vector<std::string>& args, int timeoutMs,
                                    size_t maxOutputBytes = 1024 * 1024);

// MKOD 1.0.6: runs a command line that is already quoted for cmd.exe and
// captures its combined output (`markk editors` drives the `.cmd` launchers of
// the VS Code family).
ProcessResult runCommandLine(const std::string& commandLine, int timeoutMs,
                             size_t maxOutputBytes = 64 * 1024);

// True when the host platform can build native executables.
bool backendAvailable(const ToolchainPaths& toolchain);

} // namespace mkod
