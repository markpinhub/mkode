// rt_browser.cpp - MKOD runtime: WebView2 runtime detection and Edge app windows.
//
// Two genuinely different services live here:
//   * WebView2 discovery - reads the Edge Update client key that the WebView2
//     installer writes (`pv` = runtime version) from HKLM/HKCU, 32- and 64-bit
//     views, so a program can report whether the embedded engine is installed.
//   * Edge app windows   - launches `msedge.exe --app=<url>` as a real child
//     process, which gives a chromeless browser window on any machine that has
//     Edge, and can be tracked, waited for and closed.
#include <windows.h>
#include <shellapi.h>

#include <cstdint>
#include <cwchar>
#include <string>

extern "C" void mk_rt_set_last_error(const char* message);

namespace {

std::wstring toWide(const char* utf8) {
    if (utf8 == nullptr) return std::wstring();
    const int length = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
    if (length <= 1) return std::wstring();
    std::wstring wide(static_cast<size_t>(length - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, wide.data(), length);
    return wide;
}

std::string toUtf8(const std::wstring& wide) {
    if (wide.empty()) return std::string();
    const int length =
        WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (length <= 1) return std::string();
    std::string utf8(static_cast<size_t>(length - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, utf8.data(), length, nullptr, nullptr);
    return utf8;
}

std::wstring readRegistryString(HKEY root, const wchar_t* subkey, const wchar_t* name,
                                REGSAM view) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ | view, &key) != ERROR_SUCCESS) {
        return std::wstring();
    }
    wchar_t buffer[2048];
    DWORD size = sizeof(buffer);
    DWORD type = 0;
    std::wstring result;
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<LPBYTE>(buffer), &size) ==
            ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ) && size >= sizeof(wchar_t)) {
        buffer[(size / sizeof(wchar_t)) - 1] = L'\0';
        result.assign(buffer);
    }
    RegCloseKey(key);
    return result;
}

// The WebView2 Evergreen runtime registers itself under this Edge Update client
// id; `pv` holds the version of the installed runtime.
const wchar_t* webViewKey =
    L"SOFTWARE\\Microsoft\\EdgeUpdate\\Clients\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}";

std::wstring webViewVersion() {
    const REGSAM views[] = {KEY_WOW64_32KEY, KEY_WOW64_64KEY};
    for (const HKEY root : {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER}) {
        for (const REGSAM view : views) {
            std::wstring version = readRegistryString(root, webViewKey, L"pv", view);
            if (!version.empty()) return version;
        }
        std::wstring version = readRegistryString(root, webViewKey, L"pv", 0);
        if (!version.empty()) return version;
    }
    return std::wstring();
}

// Compares dotted version names numerically ("159.0.4402.55" > "159.0.999.1").
int compareVersions(const std::wstring& left, const std::wstring& right) {
    size_t li = 0;
    size_t ri = 0;
    while (li < left.size() || ri < right.size()) {
        unsigned long lv = 0;
        unsigned long rv = 0;
        while (li < left.size() && left[li] != L'.') {
            if (left[li] >= L'0' && left[li] <= L'9') lv = lv * 10 + (left[li] - L'0');
            ++li;
        }
        while (ri < right.size() && right[ri] != L'.') {
            if (right[ri] >= L'0' && right[ri] <= L'9') rv = rv * 10 + (right[ri] - L'0');
            ++ri;
        }
        if (lv != rv) return lv < rv ? -1 : 1;
        if (li < left.size()) ++li;
        if (ri < right.size()) ++ri;
    }
    return 0;
}

// Split Edge installs keep the browser payload in Microsoft\EdgeCore\<version>\
// msedge.exe instead of Microsoft\Edge\Application. Picks the newest version.
std::wstring newestEdgeCoreExecutable(const std::wstring& base) {
    const std::wstring pattern = base + L"\\Microsoft\\EdgeCore\\*";
    WIN32_FIND_DATAW data{};
    HANDLE search = FindFirstFileW(pattern.c_str(), &data);
    if (search == INVALID_HANDLE_VALUE) return std::wstring();
    std::wstring bestPath;
    std::wstring bestVersion;
    do {
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
        const std::wstring version = data.cFileName;
        if (version == L"." || version == L"..") continue;
        const std::wstring candidate =
            base + L"\\Microsoft\\EdgeCore\\" + version + L"\\msedge.exe";
        if (GetFileAttributesW(candidate.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        if (bestPath.empty() || compareVersions(version, bestVersion) > 0) {
            bestPath = candidate;
            bestVersion = version;
        }
    } while (FindNextFileW(search, &data) != 0);
    FindClose(search);
    return bestPath;
}

std::wstring edgeExecutable() {
    for (const HKEY root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        std::wstring path = readRegistryString(
            root, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\msedge.exe", L"", 0);
        if (!path.empty() && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
            return path;
        }
    }
    const wchar_t* variables[] = {L"ProgramFiles(x86)", L"ProgramFiles", L"LOCALAPPDATA"};
    for (const wchar_t* variable : variables) {
        wchar_t base[1024];
        const DWORD length = GetEnvironmentVariableW(variable, base, 1024);
        if (length == 0 || length >= 1024) continue;
        std::wstring candidate(base);
        candidate += L"\\Microsoft\\Edge\\Application\\msedge.exe";
        if (GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES) return candidate;
        // Split installs keep the browser payload in EdgeCore\<version>\msedge.exe.
        std::wstring core = newestEdgeCoreExecutable(std::wstring(base));
        if (!core.empty()) return core;
    }
    return std::wstring();
}

struct BrowserProcess {
    PROCESS_INFORMATION info{};
};

std::wstring quote(const std::wstring& value) { return L"\"" + value + L"\""; }

}  // namespace

extern "C" {

// Returns the installed WebView2 runtime version, or 0 when it is absent.
int32_t mk_browser_webview_version(void* out) {
    const std::wstring version = webViewVersion();
    if (out != nullptr) *static_cast<std::string*>(out) = toUtf8(version);
    return version.empty() ? 0 : 1;
}

int32_t mk_browser_edge_path(void* out) {
    const std::wstring path = edgeExecutable();
    if (out != nullptr) *static_cast<std::string*>(out) = toUtf8(path);
    return path.empty() ? 0 : 1;
}

// Launches a chromeless Edge window (`msedge.exe --app=<url>`). Returns a handle
// that `mk_browser_running/wait/close/free` operate on.
void* mk_browser_launch(const char* url, int32_t width, int32_t height) {
    const std::wstring exe = edgeExecutable();
    if (exe.empty()) {
        mk_rt_set_last_error("Microsoft Edge not found");
        return nullptr;
    }
    const std::wstring target =
        (url != nullptr && *url != '\0') ? toWide(url) : std::wstring(L"about:blank");
    std::wstring command = quote(exe) + L" --app=" + quote(target);
    if (width > 0 && height > 0) {
        command += L" --window-size=";
        command += std::to_wstring(width);
        command += L",";
        command += std::to_wstring(height);
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                       &startup, &info) == 0) {
        mk_rt_set_last_error("CreateProcess for Edge failed");
        return nullptr;
    }
    CloseHandle(info.hThread);
    auto* browser = new BrowserProcess();
    browser->info = info;
    return browser;
}

int32_t mk_browser_running(void* handle) {
    auto* browser = static_cast<BrowserProcess*>(handle);
    if (browser == nullptr || browser->info.hProcess == nullptr) return 0;
    return WaitForSingleObject(browser->info.hProcess, 0) == WAIT_TIMEOUT ? 1 : 0;
}

// Waits up to `milliseconds` for the browser process to exit; returns 1 when it
// has exited, 0 on timeout.
int32_t mk_browser_wait(void* handle, int32_t milliseconds) {
    auto* browser = static_cast<BrowserProcess*>(handle);
    if (browser == nullptr || browser->info.hProcess == nullptr) return 1;
    const DWORD budget = milliseconds < 0 ? 0 : static_cast<DWORD>(milliseconds);
    return WaitForSingleObject(browser->info.hProcess, budget) == WAIT_OBJECT_0 ? 1 : 0;
}

void mk_browser_close(void* handle) {
    auto* browser = static_cast<BrowserProcess*>(handle);
    if (browser == nullptr || browser->info.hProcess == nullptr) return;
    TerminateProcess(browser->info.hProcess, 0);
    WaitForSingleObject(browser->info.hProcess, 2000);
}

void mk_browser_free(void* handle) {
    auto* browser = static_cast<BrowserProcess*>(handle);
    if (browser == nullptr) return;
    if (browser->info.hProcess != nullptr) CloseHandle(browser->info.hProcess);
    if (browser->info.hThread != nullptr) CloseHandle(browser->info.hThread);
    delete browser;
}

// Opens a URL or file with the user's default handler.
int32_t mk_browser_open_external(const char* url) {
    if (url == nullptr || *url == '\0') return 0;
    const std::wstring wide = toWide(url);
    const HINSTANCE result = ShellExecuteW(nullptr, L"open", wide.c_str(), nullptr, nullptr,
                                           SW_SHOWNORMAL);
    const auto code = reinterpret_cast<intptr_t>(result);
    if (code <= 32) {
        mk_rt_set_last_error("ShellExecute failed");
        return 0;
    }
    return 1;
}

}  // extern "C"