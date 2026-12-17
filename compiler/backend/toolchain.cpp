// toolchain.cpp - MSVC backend invocation (MarkK 1.0)
#include "toolchain.hpp"

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <sstream>

#ifndef MKOD_VSDEVCMD_PATH
#define MKOD_VSDEVCMD_PATH ""
#endif
#ifndef MKOD_RUNTIME_INCLUDE_DIR
#define MKOD_RUNTIME_INCLUDE_DIR ""
#endif

namespace mkod {

namespace fs = std::filesystem;

namespace {

std::string fromEnv(const char* name) {
    const char* value = std::getenv(name);
    return value ? std::string(value) : std::string();
}

std::string quoted(const std::string& text) { return "\"" + text + "\""; }

bool fileExists(const std::string& path) {
    std::error_code ec;
    return !path.empty() && fs::is_regular_file(fs::path(path), ec);
}

bool dirExists(const std::string& path) {
    std::error_code ec;
    return !path.empty() && fs::is_directory(fs::path(path), ec);
}

// Reads a child process to completion, capturing stdout+stderr.
ProcessResult runCaptured(const std::string& command, size_t maxOutputBytes) {
    ProcessResult result;
#if defined(_WIN32)
    FILE* pipe = _popen(command.c_str(), "r");
    if (pipe == nullptr) {
        result.exitCode = -1;
        return result;
    }
    char buffer[4096];
    size_t total = 0;
    while (std::fgets(buffer, sizeof(buffer), pipe) != nullptr) {
        total += std::strlen(buffer);
        if (result.output.size() < maxOutputBytes) result.output += buffer;
    }
    result.exitCode = _pclose(pipe);
#else
    (void)command;
    (void)maxOutputBytes;
    result.exitCode = -1;
#endif
    return result;
}

}  // namespace

ToolchainPaths locateToolchain() {
    ToolchainPaths paths;
    paths.vsDevCmd = fromEnv("MKOD_VSDEVCMD");
    if (paths.vsDevCmd.empty()) paths.vsDevCmd = MKOD_VSDEVCMD_PATH;
    if (!fileExists(paths.vsDevCmd)) {
        static const char* candidates[] = {
            "C:/Program Files/Microsoft Visual Studio/18/Community/Common7/Tools/VsDevCmd.bat",
            "C:/Program Files/Microsoft Visual Studio/18/Professional/Common7/Tools/VsDevCmd.bat",
            "C:/Program Files/Microsoft Visual Studio/18/Enterprise/Common7/Tools/VsDevCmd.bat",
            "C:/Program Files/Microsoft Visual Studio/18/BuildTools/Common7/Tools/VsDevCmd.bat",
            "C:/Program Files/Microsoft Visual Studio/2022/Community/Common7/Tools/VsDevCmd.bat",
            "C:/Program Files/Microsoft Visual Studio/2022/Professional/Common7/Tools/VsDevCmd.bat",
            "C:/Program Files/Microsoft Visual Studio/2022/Enterprise/Common7/Tools/VsDevCmd.bat",
            "C:/Program Files/Microsoft Visual Studio/2022/BuildTools/Common7/Tools/VsDevCmd.bat",
        };
        paths.vsDevCmd.clear();
        for (const char* candidate : candidates) {
            if (fileExists(candidate)) {
                paths.vsDevCmd = candidate;
                break;
            }
        }
    }

    paths.runtimeInclude = fromEnv("MKOD_RUNTIME_INCLUDE");
    if (paths.runtimeInclude.empty()) paths.runtimeInclude = MKOD_RUNTIME_INCLUDE_DIR;
    if (!dirExists(paths.runtimeInclude)) {
        // Fall back to a copy staged next to the compiler binary.
        paths.runtimeInclude.clear();
        static const char* candidates[] = {
            "runtime/include",
            "../runtime/include",
            "../../runtime/include",
        };
        for (const char* candidate : candidates) {
            if (dirExists(candidate)) {
                paths.runtimeInclude = candidate;
                break;
            }
        }
    }
    return paths;
}

bool backendAvailable(const ToolchainPaths& toolchain) {
    return !toolchain.vsDevCmd.empty();
}

ProcessResult runInVsEnvironment(const std::string& command, const ToolchainPaths& toolchain,
                                 size_t maxOutputBytes) {
    if (toolchain.vsDevCmd.empty()) {
        ProcessResult result;
        result.exitCode = -1;
        result.output = "VsDevCmd.bat not found";
        return result;
    }
    std::string full = "cmd.exe /C \"\"" + toolchain.vsDevCmd +
                       "\" -arch=x64 -host_arch=x64 >NUL && " + command + "\"";
    return runCaptured(full, maxOutputBytes);
}

ProcessResult compileWithMsvc(const CompileRequest& request, const ToolchainPaths& toolchain,
                              std::string& commandLine) {
    std::ostringstream cl;
    cl << "cl.exe /nologo /std:c++20 /EHsc /utf-8 /W3 /permissive-";
    if (request.debug) cl << " /Zi /Od";
    else cl << " /O2";
    cl << " /Fo" << quoted(request.objectFile);
    for (const std::string& dir : request.includeDirs) {
        if (!dir.empty()) cl << " /I" << quoted(dir);
    }
    cl << " " << quoted(request.cppFile);
    cl << " /Fe" << quoted(request.outputExe);
    cl << " /link";
    if (request.debug) cl << " /DEBUG";
    cl << " /INCREMENTAL:NO";
    for (const std::string& lib : request.libraries) {
        if (!lib.empty()) cl << " " << lib << ".lib";
    }
    for (const std::string& input : request.linkInputs) {
        if (!input.empty()) cl << " \"" << input << "\"";
    }
    commandLine = cl.str();
    return runInVsEnvironment(commandLine, toolchain);
}

ProcessResult runProgram(const std::string& exePath, const std::vector<std::string>& args,
                         size_t maxOutputBytes) {
    std::string command = quoted(exePath);
    for (const std::string& arg : args) command += " " + quoted(arg);
    return runCaptured(command, maxOutputBytes);
}

int runProgramAttached(const std::string& exePath, const std::vector<std::string>& args) {
#if defined(_WIN32)
    std::error_code ec;
    fs::path absolute = fs::absolute(fs::path(exePath), ec);
    const std::string resolved = ec ? exePath : absolute.string();
    std::string command = quoted(resolved);
    for (const std::string& arg : args) command += " " + quoted(arg);
    const int wideLength = MultiByteToWideChar(CP_UTF8, 0, command.c_str(), -1, nullptr, 0);
    if (wideLength <= 1) return -1;
    std::vector<wchar_t> wide(static_cast<size_t>(wideLength), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, command.c_str(), -1, wide.data(), wideLength);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (CreateProcessW(nullptr, wide.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup,
                       &process) == 0) {
        return -1;
    }
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD exitCode = 1;
    GetExitCodeProcess(process.hProcess, &exitCode);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return static_cast<int>(exitCode);
#else
    (void)exePath;
    (void)args;
    return -1;
#endif
}

// ---------------------------------------------------------------------------
// Timeout aware runner (used by `markk test` so a hanging program cannot block
// the test run).
// ---------------------------------------------------------------------------
ProcessResult runProgramWithTimeout(const std::string& exePath,
                                    const std::vector<std::string>& args, int timeoutMs,
                                    size_t maxOutputBytes) {
    ProcessResult result;
    std::string command = quoted(exePath);
    for (const std::string& arg : args) command += " " + quoted(arg);

    const int wideLength = MultiByteToWideChar(CP_UTF8, 0, command.c_str(), -1, nullptr, 0);
    if (wideLength <= 1) {
        result.exitCode = -1;
        return result;
    }
    std::wstring wide(static_cast<size_t>(wideLength - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, command.c_str(), -1, wide.data(), wideLength);

    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = sizeof(attributes);
    attributes.bInheritHandle = TRUE;
    HANDLE readPipe = nullptr;
    HANDLE writePipe = nullptr;
    if (!CreatePipe(&readPipe, &writePipe, &attributes, 0)) {
        result.exitCode = -1;
        return result;
    }
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = writePipe;
    startup.hStdError = writePipe;
    startup.hStdInput = nullptr;
    PROCESS_INFORMATION process{};
    const BOOL started = CreateProcessW(nullptr, wide.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
    CloseHandle(writePipe);
    if (!started) {
        CloseHandle(readPipe);
        result.exitCode = -1;
        return result;
    }

    const ULONGLONG begin = GetTickCount64();
    char buffer[4096];
    bool timedOut = false;
    for (;;) {
        DWORD available = 0;
        if (PeekNamedPipe(readPipe, nullptr, 0, nullptr, &available, nullptr) && available > 0) {
            DWORD got = 0;
            const DWORD want = available < sizeof(buffer) ? available : sizeof(buffer);
            if (ReadFile(readPipe, buffer, want, &got, nullptr) && got != 0) {
                if (result.output.size() < maxOutputBytes) result.output.append(buffer, got);
                continue;
            }
        }
        if (WaitForSingleObject(process.hProcess, 20) == WAIT_OBJECT_0) {
            for (;;) {
                DWORD left = 0;
                if (!PeekNamedPipe(readPipe, nullptr, 0, nullptr, &left, nullptr) || left == 0) {
                    break;
                }
                DWORD got = 0;
                const DWORD want = left < sizeof(buffer) ? left : sizeof(buffer);
                if (!ReadFile(readPipe, buffer, want, &got, nullptr) || got == 0) break;
                if (result.output.size() < maxOutputBytes) result.output.append(buffer, got);
            }
            break;
        }
        if (timeoutMs > 0 && GetTickCount64() - begin > static_cast<ULONGLONG>(timeoutMs)) {
            TerminateProcess(process.hProcess, 124);
            WaitForSingleObject(process.hProcess, 2000);
            timedOut = true;
            break;
        }
    }

    DWORD code = 0;
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    CloseHandle(readPipe);
    result.exitCode = timedOut ? 124 : static_cast<int>(code);
    if (timedOut) result.output += "\n[markk test] timed out\n";
    return result;
}

} // namespace mkod
