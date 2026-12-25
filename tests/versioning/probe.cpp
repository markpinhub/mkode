// probe.cpp - test double for a versioned markk.exe.
//
// Prints the version from VERSION.txt next to this executable, the MKOD_*
// environment variables set by the dispatcher and every argument it received.
// The dispatcher/installer tests copy this binary into fake version folders.
#include <windows.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

std::string toUtf8(const std::wstring& text) {
    if (text.empty()) return std::string();
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
    if (size <= 0) return std::string();
    std::string result(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), result.data(), size,
                        nullptr, nullptr);
    return result;
}

std::wstring environment(const wchar_t* name) {
    const DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
    if (size == 0) return std::wstring();
    std::wstring value(size, L'\0');
    const DWORD written = GetEnvironmentVariableW(name, value.data(), size);
    if (written == 0 || written >= size) return std::wstring();
    value.resize(written);
    return value;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    std::wstring self;
    std::vector<wchar_t> buffer(MAX_PATH);
    for (;;) {
        const DWORD length =
            GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) break;
        if (length < buffer.size() - 1) {
            self.assign(buffer.data(), length);
            break;
        }
        buffer.resize(buffer.size() * 2);
    }
    std::string version;
    if (!self.empty()) {
        std::ifstream file(fs::path(self).parent_path() / L"VERSION.txt");
        std::string line;
        if (std::getline(file, line)) {
            if (line.rfind("MKOD ", 0) == 0) line = line.substr(5);
            const size_t space = line.find_first_of(" \t\r\n");
            version = line.substr(0, space);
        }
    }

    std::string output = "fake-version=" + version + "\n";
    output += "fake-std=" + toUtf8(environment(L"MKOD_STD")) + "\n";
    output += "fake-import-lib=" + toUtf8(environment(L"MKOD_RUNTIME_IMPORT_LIB")) + "\n";
    output += "fake-dll=" + toUtf8(environment(L"MKOD_RUNTIME_DLL")) + "\n";
    output += "fake-source=" + toUtf8(environment(L"MKOD_ACTIVE_VERSION_SOURCE")) + "\n";
    output += "argc=" + std::to_string(argc > 0 ? argc - 1 : 0) + "\n";
    for (int i = 1; i < argc; ++i) {
        output += "arg" + std::to_string(i) + "=" + toUtf8(argv[i]) + "\n";
    }
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), output.data(), static_cast<DWORD>(output.size()),
              &written, nullptr);
    return 0;
}
