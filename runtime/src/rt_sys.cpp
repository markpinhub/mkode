// rt_sys.cpp - MKOD runtime: system information, processes, hashing,
// clipboard and message boxes.
#include <windows.h>
#include <bcrypt.h>
#include <psapi.h>
#include <tlhelp32.h>

#include <cstdint>
#include <cstring>
#include <cstdio>
#include <string>
#include <vector>

extern "C" void mk_rt_set_last_error(const char* message);

namespace {

struct RtlOsVersionInfo {
    ULONG size;
    ULONG major;
    ULONG minor;
    ULONG build;
    ULONG platform;
    wchar_t servicePack[128];
};

using RtlGetVersionFn = LONG(WINAPI*)(RtlOsVersionInfo*);

std::string toUtf8(const std::wstring& wide) {
    if (wide.empty()) return std::string();
    const int length =
        WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (length <= 1) return std::string();
    std::string utf8(static_cast<size_t>(length - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, utf8.data(), length, nullptr, nullptr);
    return utf8;
}

std::wstring toWide(const char* utf8) {
    if (utf8 == nullptr) return std::wstring();
    const int length = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
    if (length <= 1) return std::wstring();
    std::wstring wide(static_cast<size_t>(length - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, wide.data(), length);
    return wide;
}

RtlOsVersionInfo osVersion() {
    RtlOsVersionInfo info{};
    info.size = sizeof(info);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll != nullptr) {
        auto getVersion = reinterpret_cast<RtlGetVersionFn>(
            reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlGetVersion")));
        if (getVersion != nullptr) getVersion(&info);
    }
    return info;
}

}  // namespace

extern "C" {

void mk_sys_os_name(void* out) {
    if (out == nullptr) return;
    const RtlOsVersionInfo info = osVersion();
    std::string name = "Windows";
    if (info.major == 10 && info.build >= 22000) {
        name = "Windows 11";
    } else if (info.major == 10) {
        name = "Windows 10";
    } else if (info.major != 0) {
        name = "Windows " + std::to_string(info.major) + "." + std::to_string(info.minor);
    }
    name += (sizeof(void*) == 8) ? " x64" : " x86";
    *static_cast<std::string*>(out) = name;
}

int32_t mk_sys_os_major() { return static_cast<int32_t>(osVersion().major); }

int32_t mk_sys_os_build() { return static_cast<int32_t>(osVersion().build); }

void mk_sys_computer_name(void* out) {
    if (out == nullptr) return;
    wchar_t buffer[256];
    DWORD size = 256;
    std::string value;
    if (GetComputerNameW(buffer, &size)) value = toUtf8(std::wstring(buffer, size));
    *static_cast<std::string*>(out) = value;
}

void mk_sys_user_name(void* out) {
    if (out == nullptr) return;
    wchar_t buffer[256];
    DWORD size = 256;
    std::string value;
    if (GetUserNameW(buffer, &size)) value = toUtf8(std::wstring(buffer, size));
    *static_cast<std::string*>(out) = value;
}

void mk_sys_processor_name(void* out) {
    if (out == nullptr) return;
    std::string value = "unknown";
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", 0, KEY_READ,
                      &key) == ERROR_SUCCESS) {
        wchar_t buffer[512];
        DWORD bytes = sizeof(buffer);
        DWORD type = 0;
        if (RegQueryValueExW(key, L"ProcessorNameString", nullptr, &type,
                             reinterpret_cast<LPBYTE>(buffer), &bytes) == ERROR_SUCCESS &&
            type == REG_SZ) {
            value = toUtf8(std::wstring(buffer, bytes / sizeof(wchar_t)));
        }
        RegCloseKey(key);
    }
    *static_cast<std::string*>(out) = value;
}

int32_t mk_sys_cpu_count() {
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    return static_cast<int32_t>(info.dwNumberOfProcessors);
}

int32_t mk_sys_page_size() {
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    return static_cast<int32_t>(info.dwPageSize);
}

int64_t mk_sys_memory_total() {
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    if (!GlobalMemoryStatusEx(&status)) return -1;
    return static_cast<int64_t>(status.ullTotalPhys);
}

int64_t mk_sys_memory_available() {
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    if (!GlobalMemoryStatusEx(&status)) return -1;
    return static_cast<int64_t>(status.ullAvailPhys);
}

int64_t mk_sys_uptime_ms() { return static_cast<int64_t>(GetTickCount64()); }

int32_t mk_sys_screen_width() { return GetSystemMetrics(SM_CXSCREEN); }

int32_t mk_sys_screen_height() { return GetSystemMetrics(SM_CYSCREEN); }

int32_t mk_sys_is_wow64() {
    BOOL wow = FALSE;
    return IsWow64Process(GetCurrentProcess(), &wow) && wow ? 1 : 0;
}

int32_t mk_sys_cpu_arch(void* out) {
    if (out == nullptr) return 0;
    SYSTEM_INFO info{};
    GetNativeSystemInfo(&info);
    std::string name = "unknown";
    switch (info.wProcessorArchitecture) {
        case PROCESSOR_ARCHITECTURE_AMD64: name = "x86_64"; break;
        case PROCESSOR_ARCHITECTURE_ARM64: name = "arm64"; break;
        case PROCESSOR_ARCHITECTURE_INTEL: name = "x86"; break;
        default: break;
    }
    *static_cast<std::string*>(out) = name;
    return 1;
}

// ---------------------------------------------------------------------------
// Processes
// ---------------------------------------------------------------------------
int32_t mk_proc_run(const char* exe, const char* args, const char* cwd, int32_t timeout_ms,
                    void* out_stdout, int32_t* out_code) {
    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = sizeof(attributes);
    attributes.bInheritHandle = TRUE;
    HANDLE readPipe = nullptr;
    HANDLE writePipe = nullptr;
    if (!CreatePipe(&readPipe, &writePipe, &attributes, 0)) {
        mk_rt_set_last_error("CreatePipe failed");
        return 0;
    }
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    startup.hStdOutput = writePipe;
    startup.hStdError = writePipe;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    PROCESS_INFORMATION process{};
    std::wstring command = toWide(exe);
    if (args != nullptr && *args != '\0') {
        command += L' ';
        command += toWide(args);
    }
    std::wstring directory = toWide(cwd);
    const BOOL started = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW, nullptr,
                                        directory.empty() ? nullptr : directory.c_str(), &startup,
                                        &process);
    CloseHandle(writePipe);
    if (!started) {
        CloseHandle(readPipe);
        mk_rt_set_last_error("CreateProcess failed");
        return 0;
    }

    std::string output;
    char buffer[8192];
    const ULONGLONG begin = GetTickCount64();
    for (;;) {
        DWORD available = 0;
        if (PeekNamedPipe(readPipe, nullptr, 0, nullptr, &available, nullptr) && available > 0) {
            DWORD got = 0;
            const DWORD want = available < sizeof(buffer) ? available : sizeof(buffer);
            if (ReadFile(readPipe, buffer, want, &got, nullptr) && got != 0) {
                output.append(buffer, got);
                continue;
            }
        }
        if (WaitForSingleObject(process.hProcess, 25) == WAIT_OBJECT_0) {
            for (;;) {
                DWORD left = 0;
                if (!PeekNamedPipe(readPipe, nullptr, 0, nullptr, &left, nullptr) || left == 0) break;
                DWORD got = 0;
                const DWORD want = left < sizeof(buffer) ? left : sizeof(buffer);
                if (!ReadFile(readPipe, buffer, want, &got, nullptr) || got == 0) break;
                output.append(buffer, got);
            }
            break;
        }
        if (timeout_ms > 0 && GetTickCount64() - begin > static_cast<ULONGLONG>(timeout_ms)) {
            TerminateProcess(process.hProcess, 124);
            WaitForSingleObject(process.hProcess, 2000);
            break;
        }
    }

    DWORD code = 0;
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    CloseHandle(readPipe);
    if (out_stdout != nullptr) *static_cast<std::string*>(out_stdout) = std::move(output);
    if (out_code != nullptr) *out_code = static_cast<int32_t>(code);
    return 1;
}

int32_t mk_proc_spawn(const char* exe, const char* args, const char* cwd, int32_t* out_pid) {
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    std::wstring command = toWide(exe);
    if (args != nullptr && *args != '\0') {
        command += L' ';
        command += toWide(args);
    }
    std::wstring directory = toWide(cwd);
    const BOOL started = CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0,
                                        nullptr, directory.empty() ? nullptr : directory.c_str(),
                                        &startup, &process);
    if (!started) {
        mk_rt_set_last_error("CreateProcess failed");
        return 0;
    }
    const DWORD pid = process.dwProcessId;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    if (out_pid != nullptr) *out_pid = static_cast<int32_t>(pid);
    return 1;
}

int32_t mk_proc_self_id() { return static_cast<int32_t>(GetCurrentProcessId()); }

int32_t mk_proc_exists(int32_t pid) {
    HANDLE process =
        OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (process == nullptr) return 0;
    DWORD code = 0;
    const int32_t alive = GetExitCodeProcess(process, &code) && code == STILL_ACTIVE ? 1 : 0;
    CloseHandle(process);
    return alive;
}

int32_t mk_proc_kill(int32_t pid) {
    HANDLE process = OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid));
    if (process == nullptr) return 0;
    const BOOL ok = TerminateProcess(process, 1);
    CloseHandle(process);
    return ok ? 1 : 0;
}

int32_t mk_proc_wait(int32_t pid, int32_t timeout_ms, int32_t* out_code) {
    HANDLE process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                 static_cast<DWORD>(pid));
    if (process == nullptr) return 0;
    const DWORD wait = WaitForSingleObject(
        process, timeout_ms < 0 ? INFINITE : static_cast<DWORD>(timeout_ms));
    int32_t result = 0;
    if (wait == WAIT_OBJECT_0) {
        DWORD code = 0;
        GetExitCodeProcess(process, &code);
        if (out_code != nullptr) *out_code = static_cast<int32_t>(code);
        result = 1;
    }
    CloseHandle(process);
    return result;
}

int32_t mk_proc_list(void* names, void* pids) {
    if (names == nullptr || pids == nullptr) return 0;
    auto& outNames = *static_cast<std::vector<std::string>*>(names);
    auto& outPids = *static_cast<std::vector<std::int32_t>*>(pids);
    outNames.clear();
    outPids.clear();
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            outNames.push_back(toUtf8(entry.szExeFile));
            outPids.push_back(static_cast<std::int32_t>(entry.th32ProcessID));
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return static_cast<int32_t>(outNames.size());
}

// ---------------------------------------------------------------------------
// Hashing (BCrypt)
// ---------------------------------------------------------------------------
namespace {

extern "C++" {

std::string hexBytes(const unsigned char* bytes, size_t count) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(count * 2);
    for (size_t i = 0; i < count; ++i) {
        out.push_back(digits[bytes[i] >> 4]);
        out.push_back(digits[bytes[i] & 0x0F]);
    }
    return out;
}

bool bcryptDigest(LPCWSTR algorithmName, const void* data, size_t size, std::string& outHex) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, algorithmName, nullptr, 0) < 0) return false;
    // The digest length differs per algorithm (MD5 16, SHA-256 32), so ask BCrypt
    // instead of assuming 32 bytes: BCryptFinishHash rejects a mismatched buffer.
    DWORD digestLength = 0;
    DWORD written = 0;
    if (BCryptGetProperty(algorithm, BCRYPT_HASH_LENGTH,
                          reinterpret_cast<PUCHAR>(&digestLength), sizeof(digestLength), &written,
                          0) < 0 ||
        digestLength == 0 || digestLength > 64) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
        return false;
    }
    BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok = false;
    if (BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) >= 0) {
        unsigned char result[64];
        if (BCryptHashData(hash, static_cast<PUCHAR>(const_cast<void*>(data)),
                           static_cast<ULONG>(size), 0) >= 0 &&
            BCryptFinishHash(hash, result, digestLength, 0) >= 0) {
            outHex = hexBytes(result, digestLength);
            ok = true;
        }
        BCryptDestroyHash(hash);
    }
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return ok;
}

}  // extern "C++"

}  // namespace

int32_t mk_hash_sha256(const char* data, int64_t length, void* outHex) {
    if (outHex == nullptr) return 0;
    const size_t size = length < 0 ? std::strlen(data) : static_cast<size_t>(length);
    std::string value;
    if (!bcryptDigest(BCRYPT_SHA256_ALGORITHM, data, size, value)) return 0;
    *static_cast<std::string*>(outHex) = value;
    return 1;
}

int32_t mk_hash_md5(const char* data, int64_t length, void* outHex) {
    if (outHex == nullptr) return 0;
    const size_t size = length < 0 ? std::strlen(data) : static_cast<size_t>(length);
    std::string value;
    if (!bcryptDigest(BCRYPT_MD5_ALGORITHM, data, size, value)) return 0;
    value.resize(32);
    *static_cast<std::string*>(outHex) = value;
    return 1;
}

int32_t mk_hash_file_sha256(const char* path, void* outHex) {
    if (outHex == nullptr) return 0;
    HANDLE file = CreateFileW(toWide(path).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return 0;
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::string value;
    std::vector<unsigned char> buffer(1u << 16);
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0 &&
        BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) >= 0) {
        DWORD got = 0;
        bool ok = true;
        while (ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &got, nullptr) &&
               got != 0) {
            if (BCryptHashData(hash, buffer.data(), got, 0) < 0) {
                ok = false;
                break;
            }
        }
        unsigned char result[32];
        if (ok && BCryptFinishHash(hash, result, sizeof(result), 0) >= 0) {
            value = hexBytes(result, sizeof(result));
        }
        BCryptDestroyHash(hash);
    }
    if (algorithm != nullptr) BCryptCloseAlgorithmProvider(algorithm, 0);
    CloseHandle(file);
    if (value.empty()) return 0;
    *static_cast<std::string*>(outHex) = value;
    return 1;
}

int32_t mk_hash_crc32(const char* data, int64_t length) {
    const size_t size = length < 0 ? std::strlen(data) : static_cast<size_t>(length);
    std::uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; ++i) {
        crc ^= static_cast<unsigned char>(data[i]);
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return static_cast<int32_t>(~crc);
}

int32_t mk_sys_clipboard_get(void* out) {
    if (out == nullptr) return 0;
    if (!OpenClipboard(nullptr)) return 0;
    int32_t ok = 0;
    HANDLE handle = GetClipboardData(CF_UNICODETEXT);
    if (handle != nullptr) {
        const wchar_t* text = static_cast<const wchar_t*>(GlobalLock(handle));
        if (text != nullptr) {
            *static_cast<std::string*>(out) = toUtf8(text);
            GlobalUnlock(handle);
            ok = 1;
        }
    }
    CloseClipboard();
    return ok;
}

int32_t mk_sys_clipboard_set(const char* text) {
    const std::wstring wide = toWide(text);
    if (!OpenClipboard(nullptr)) return 0;
    EmptyClipboard();
    const size_t bytes = (wide.size() + 1) * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (memory == nullptr) {
        CloseClipboard();
        return 0;
    }
    void* target = GlobalLock(memory);
    std::memcpy(target, wide.c_str(), bytes);
    GlobalUnlock(memory);
    const int32_t ok = SetClipboardData(CF_UNICODETEXT, memory) != nullptr ? 1 : 0;
    CloseClipboard();
    return ok;
}

int32_t mk_sys_message_box(const char* title, const char* text) {
    return MessageBoxW(nullptr, toWide(text).c_str(), toWide(title).c_str(), MB_OK) == IDOK ? 1
                                                                                           : 0;
}

int32_t mk_log_append(const char* path, const char* line) {
    HANDLE file = CreateFileW(toWide(path).c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                              OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return 0;
    SYSTEMTIME now{};
    GetLocalTime(&now);
    char prefix[64];
    const int length = std::snprintf(prefix, sizeof(prefix), "%04u-%02u-%02u %02u:%02u:%02u ",
                                     now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute,
                                     now.wSecond);
    DWORD written = 0;
    WriteFile(file, prefix, static_cast<DWORD>(length), &written, nullptr);
    WriteFile(file, line, static_cast<DWORD>(std::strlen(line)), &written, nullptr);
    WriteFile(file, "\r\n", 2, &written, nullptr);
    CloseHandle(file);
    return 1;
}

}  // extern "C"