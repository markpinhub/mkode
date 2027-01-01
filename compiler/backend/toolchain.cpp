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

// Paths and arguments arrive through the narrow `main(int, char**)` entry
// point, so they use the active ANSI code page (CP_ACP), not UTF-8. Converting
// them with CP_UTF8 breaks Cyrillic/non-ASCII paths and made `markk run` fail
// with MK6007 even though the executable had been built successfully.
std::wstring widenAnsi(const std::string& text) {
    if (text.empty()) return std::wstring();
    const int length = MultiByteToWideChar(CP_ACP, 0, text.data(), static_cast<int>(text.size()),
                                           nullptr, 0);
    if (length <= 0) return std::wstring();
    std::wstring wide(static_cast<size_t>(length), L'\0');
    MultiByteToWideChar(CP_ACP, 0, text.data(), static_cast<int>(text.size()), wide.data(),
                        length);
    return wide;
}

std::wstring quoteWideArgument(const std::wstring& argument) {
    std::wstring quoted = L"\"";
    size_t backslashes = 0;
    for (const wchar_t ch : argument) {
        if (ch == L'\\') {
            ++backslashes;
            continue;
        }
        if (ch == L'"') {
            quoted.append(backslashes * 2 + 1, L'\\');
            quoted.push_back(L'"');
            backslashes = 0;
            continue;
        }
        quoted.append(backslashes, L'\\');
        backslashes = 0;
        quoted.push_back(ch);
    }
    quoted.append(backslashes * 2, L'\\');
    quoted.push_back(L'"');
    return quoted;
}

std::wstring buildWideCommandLine(const std::string& exePath,
                                  const std::vector<std::string>& args) {
    std::error_code ec;
    fs::path absolute = fs::absolute(fs::path(exePath), ec);
    const fs::path executable = ec ? fs::path(exePath) : absolute;
    std::wstring command = quoteWideArgument(executable.wstring());
    for (const std::string& arg : args) {
        command.push_back(L' ');
        command += quoteWideArgument(widenAnsi(arg));
    }
    return command;
}

std::string formatWin32Error(unsigned long code) {
    char* buffer = nullptr;
    const DWORD length = FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
            FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, static_cast<DWORD>(code), MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<LPSTR>(&buffer), 0, nullptr);
    std::string message;
    if (length != 0 && buffer != nullptr) {
        message.assign(buffer, length);
        while (!message.empty() &&
               (message.back() == '\r' || message.back() == '\n' || message.back() == ' ')) {
            message.pop_back();
        }
    }
    if (buffer != nullptr) LocalFree(buffer);
    std::ostringstream result;
    result << "Win32 error " << code;
    if (!message.empty()) result << ": " << message;
    return result.str();
}

// MKOD 1.0.6: runs a ready-made wide command line with a timeout and captures
// its combined output. Shared by `runProgramWithTimeout` (an executable plus
// arguments, quoted by `buildWideCommandLine`) and `runCommandLine` (a line the
// caller has already quoted for cmd.exe, which `markk editors` needs: cmd.exe
// does not understand the backslash escapes of the C runtime).
ProcessResult runWideCommandLine(std::wstring command, int timeoutMs, size_t maxOutputBytes) {
    ProcessResult result;
    std::vector<wchar_t> wide(command.begin(), command.end());
    wide.push_back(L'\0');

    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = sizeof(attributes);
    attributes.bInheritHandle = TRUE;
    HANDLE readPipe = nullptr;
    HANDLE writePipe = nullptr;
    if (!CreatePipe(&readPipe, &writePipe, &attributes, 0)) {
        result.exitCode = -1;
        result.launchFailed = true;
        result.win32Error = GetLastError();
        result.launchError = formatWin32Error(result.win32Error);
        result.output = "cannot create output pipe: " + result.launchError + "\n";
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
        result.launchFailed = true;
        result.win32Error = GetLastError();
        result.launchError = formatWin32Error(result.win32Error);
        result.output = "cannot start program: " + result.launchError + "\n";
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
    // Always link the static CRT (/MT) so generated programs never depend on
    // vcruntime140*.dll / msvcp140*.dll (MKOD 1.0.1, level 1 toolchain rule).
    if (request.debug) cl << " /Zi /Od /MTd";
    else cl << " /O2 /MT";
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

ProcessResult compileObjectWithMsvc(const ObjectRequest& request, const ToolchainPaths& toolchain,
                                    std::string& commandLine) {
    std::ostringstream cl;
    cl << "cl.exe /nologo /std:c++20 /EHsc /utf-8 /W3 /permissive-";
    if (request.debug) cl << " /Zi /Od /MTd";
    else cl << " /O2 /MT";
    cl << " /c /Fo" << quoted(request.objectFile);
    for (const std::string& dir : request.includeDirs) {
        if (!dir.empty()) cl << " /I" << quoted(dir);
    }
    cl << " " << quoted(request.cppFile);
    commandLine = cl.str();
    return runInVsEnvironment(commandLine, toolchain);
}

ProcessResult linkObjectsWithMsvc(const LinkRequest& request, const ToolchainPaths& toolchain,
                                  std::string& commandLine) {
    std::ostringstream link;
    link << "link.exe /NOLOGO /INCREMENTAL:NO";
    if (request.debug) link << " /DEBUG";
    link << " /OUT:" << quoted(request.outputExe);
    for (const std::string& object : request.objectFiles) {
        if (!object.empty()) link << " " << quoted(object);
    }
    for (const std::string& lib : request.libraries) {
        if (!lib.empty()) link << " " << lib << ".lib";
    }
    for (const std::string& input : request.linkInputs) {
        if (!input.empty()) link << " " << quoted(input);
    }
    commandLine = link.str();
    return runInVsEnvironment(commandLine, toolchain);
}

ProcessResult runProgram(const std::string& exePath, const std::vector<std::string>& args,
                         size_t maxOutputBytes) {
    std::string command = quoted(exePath);
    for (const std::string& arg : args) command += " " + quoted(arg);
    return runCaptured(command, maxOutputBytes);
}

RunResult runProgramAttached(const std::string& exePath,
                             const std::vector<std::string>& args) {
    RunResult result;
#if defined(_WIN32)
    std::wstring command = buildWideCommandLine(exePath, args);
    if (command.empty()) {
        result.win32Error = ERROR_INVALID_PARAMETER;
        result.launchError = formatWin32Error(result.win32Error);
        return result;
    }
    std::vector<wchar_t> wide(command.begin(), command.end());
    wide.push_back(L'\0');
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (CreateProcessW(nullptr, wide.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup,
                       &process) == 0) {
        result.win32Error = GetLastError();
        result.launchError = formatWin32Error(result.win32Error);
        return result;
    }
    result.launched = true;
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD exitCode = 1;
    GetExitCodeProcess(process.hProcess, &exitCode);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    result.exitCode = static_cast<int>(exitCode);
    return result;
#else
    (void)exePath;
    (void)args;
    result.launchError = "process creation is only supported on Windows";
    return result;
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
    std::wstring command = buildWideCommandLine(exePath, args);
    if (command.empty()) {
        result.exitCode = -1;
        result.launchFailed = true;
        result.win32Error = ERROR_INVALID_PARAMETER;
        result.launchError = formatWin32Error(result.win32Error);
        result.output = "cannot start program: " + result.launchError + "\n";
        return result;
    }
    return runWideCommandLine(command, timeoutMs, maxOutputBytes);
}

// MKOD 1.0.6: runs a command line that is already quoted for cmd.exe
// (`markk editors` drives the `.cmd` launchers of the VS Code family).
ProcessResult runCommandLine(const std::string& commandLine, int timeoutMs,
                             size_t maxOutputBytes) {
    ProcessResult result;
    std::wstring wide = widenAnsi(commandLine);
    if (wide.empty()) {
        result.exitCode = -1;
        result.launchFailed = true;
        result.win32Error = ERROR_INVALID_PARAMETER;
        result.launchError = formatWin32Error(result.win32Error);
        result.output = "cannot start program: " + result.launchError + "\n";
        return result;
    }
    return runWideCommandLine(wide, timeoutMs, maxOutputBytes);
}

} // namespace mkod
