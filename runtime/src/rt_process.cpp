// rt_process.cpp - MKOD runtime: child processes (CreateProcessW).
#include <windows.h>

#include <cstdint>
#include <string>

namespace {

std::wstring utf8ToWide(const char* text) {
    if (text == nullptr) return std::wstring();
    const int length = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
    if (length <= 0) return std::wstring();
    std::wstring wide(static_cast<size_t>(length - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text, -1, wide.data(), length);
    return wide;
}

std::string wideToUtf8(const std::wstring& wide) {
    if (wide.empty()) return std::string();
    const int length = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                           nullptr, 0, nullptr, nullptr);
    if (length <= 0) return std::string();
    std::string text(static_cast<size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), text.data(), length,
                        nullptr, nullptr);
    return text;
}

std::wstring commandLineFor(const std::wstring& command) {
    return L"cmd.exe /C " + command;
}

}  // namespace

extern "C" {

int32_t mk_process_run(const char* command) {
    if (command == nullptr) return -1;
    std::wstring commandLine = commandLineFor(utf8ToWide(command));
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr,
                       &startup, &process) == 0) {
        return -1;
    }
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return static_cast<int32_t>(code);
}

int32_t mk_process_capture(const char* command, void* out) {
    if (command == nullptr) return -1;
    wchar_t tempPath[MAX_PATH];
    const DWORD pathLength = GetTempPathW(MAX_PATH, tempPath);
    if (pathLength == 0 || pathLength >= MAX_PATH) return -1;
    wchar_t tempName[MAX_PATH];
    if (GetTempFileNameW(tempPath, L"mkd", 0, tempName) == 0) return -1;

    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = sizeof(attributes);
    attributes.bInheritHandle = TRUE;
    HANDLE file = CreateFileW(tempName, GENERIC_READ | GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, &attributes, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        DeleteFileW(tempName);
        return -1;
    }

    std::wstring commandLine = commandLineFor(utf8ToWide(command));
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = file;
    startup.hStdError = file;
    startup.hStdInput = nullptr;
    PROCESS_INFORMATION process{};
    const BOOL created = CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
    if (created == 0) {
        CloseHandle(file);
        DeleteFileW(tempName);
        return -1;
    }
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);

    std::string text;
    SetFilePointer(file, 0, nullptr, FILE_BEGIN);
    char buffer[4096];
    DWORD read = 0;
    while (ReadFile(file, buffer, sizeof(buffer), &read, nullptr) != 0 && read != 0) {
        text.append(buffer, read);
    }
    CloseHandle(file);
    DeleteFileW(tempName);
    if (out != nullptr) *static_cast<std::string*>(out) = text;
    return static_cast<int32_t>(code);
}

int32_t mk_process_start(const char* command) {
    if (command == nullptr) return 0;
    std::wstring commandLine = commandLineFor(utf8ToWide(command));
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, FALSE, DETACHED_PROCESS,
                       nullptr, nullptr, &startup, &process) == 0) {
        return 0;
    }
    const int32_t pid = static_cast<int32_t>(process.dwProcessId);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return pid;
}

}  // extern "C"
