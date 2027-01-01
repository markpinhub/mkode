// rt_tray.cpp - MKOD runtime: tray icon with a menu, autostart and the
// single-instance lock (MKOD 1.0.7).
//
// std/tray.mkod declares these with `extern "C"` and wraps them for programs.
//
//   * the tray icon owns a hidden window that receives the shell callbacks
//     (WM_APP + 1); a left click reports "activated" and a right click pops up
//     the registered menu, so a program drives the tray from its own loop with
//     `mk_tray_poll`;
//   * `mk_tray_notify` raises a Windows 10/11 notification through the tray
//     icon (NIF_INFO), so the toast carries the program's own icon;
//   * autostart writes `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`;
//   * the single-instance lock is a named mutex in the local session: the
//     first instance gets 1, a second one gets 0 and can bring the first one's
//     window to the front (see std/tray.mkod).
#include <windows.h>
#include <shellapi.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

extern "C" void mk_rt_set_last_error(const char* message);

namespace {

const UINT kTrayCallback = WM_APP + 1;
const wchar_t* const kTrayClassName = L"MKODTrayWindow";

struct TrayState {
    HWND hwnd = nullptr;
    NOTIFYICONDATAW icon{};
    bool added = false;
    std::wstring tooltip;
    std::wstring iconPath;
    std::vector<std::pair<int32_t, std::wstring>> menu;  // id 0 = separator
    int32_t event = 0;
    HANDLE instanceMutex = nullptr;
};

TrayState g_tray;

std::wstring widen(const char* utf8) {
    if (utf8 == nullptr || utf8[0] == '\0') return std::wstring();
    const int length = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
    if (length <= 1) return std::wstring();
    std::wstring wide(static_cast<size_t>(length - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, wide.data(), length);
    return wide;
}

HICON loadTrayIcon(const std::wstring& path) {
    if (!path.empty()) {
        HICON icon = static_cast<HICON>(LoadImageW(nullptr, path.c_str(), IMAGE_ICON,
                                                   GetSystemMetrics(SM_CXSMICON),
                                                   GetSystemMetrics(SM_CYSMICON), LR_LOADFROMFILE));
        if (icon != nullptr) return icon;
    }
    return LoadIconW(nullptr, IDI_APPLICATION);
}

void showMenu() {
    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) return;
    for (const auto& item : g_tray.menu) {
        if (item.first == 0) {
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        } else {
            AppendMenuW(menu, MF_STRING, static_cast<UINT_PTR>(item.first), item.second.c_str());
        }
    }
    if (g_tray.hwnd != nullptr) SetForegroundWindow(g_tray.hwnd);
    POINT cursor{};
    GetCursorPos(&cursor);
    const int picked = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
                                      cursor.x, cursor.y, 0, g_tray.hwnd, nullptr);
    DestroyMenu(menu);
    if (picked > 0) g_tray.event = 1000 + picked;
}

LRESULT CALLBACK trayWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == kTrayCallback) {
        switch (static_cast<UINT>(lParam)) {
            case WM_LBUTTONUP:
            case WM_LBUTTONDBLCLK:
                g_tray.event = 1;  // the icon was activated
                return 0;
            case WM_RBUTTONUP:
            case WM_CONTEXTMENU:
                showMenu();
                return 0;
            case NIN_BALLOONUSERCLICK:
                g_tray.event = 2;  // the notification was clicked
                return 0;
            default:
                break;
        }
        return 0;
    }
    if (message == WM_COMMAND) {
        const int32_t id = static_cast<int32_t>(LOWORD(wParam));
        if (id > 0) g_tray.event = 1000 + id;
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

bool ensureWindow() {
    if (g_tray.hwnd != nullptr) return true;
    static bool registered = false;
    if (!registered) {
        WNDCLASSW cls{};
        cls.lpfnWndProc = trayWindowProc;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = kTrayClassName;
        RegisterClassW(&cls);
        registered = true;
    }
    g_tray.hwnd = CreateWindowExW(0, kTrayClassName, L"MKOD tray", WS_OVERLAPPED, 0, 0, 0, 0,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    return g_tray.hwnd != nullptr;
}

void fillIconData(const HICON icon) {
    g_tray.icon = NOTIFYICONDATAW{};
    g_tray.icon.cbSize = sizeof(NOTIFYICONDATAW);
    g_tray.icon.hWnd = g_tray.hwnd;
    g_tray.icon.uID = 1;
    g_tray.icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_tray.icon.uCallbackMessage = kTrayCallback;
    g_tray.icon.hIcon = icon;
    wcsncpy_s(g_tray.icon.szTip, g_tray.tooltip.c_str(), _TRUNCATE);
}

void destroyTray() {
    if (g_tray.added) {
        Shell_NotifyIconW(NIM_DELETE, &g_tray.icon);
        g_tray.added = false;
    }
    if (g_tray.icon.hIcon != nullptr) {
        // Only icons loaded from a file are ours to destroy; the shared
        // IDI_APPLICATION icon must not be released.
        if (!g_tray.iconPath.empty()) DestroyIcon(g_tray.icon.hIcon);
        g_tray.icon.hIcon = nullptr;
    }
    if (g_tray.hwnd != nullptr) {
        DestroyWindow(g_tray.hwnd);
        g_tray.hwnd = nullptr;
    }
    g_tray.menu.clear();
    g_tray.event = 0;
}

}  // namespace

extern "C" {

// Creates the tray icon (and its hidden window). 1 on success.
int32_t mk_tray_create(const char* tooltip, const char* icon_path) {
    if (!ensureWindow()) {
        mk_rt_set_last_error("the tray window could not be created");
        return 0;
    }
    if (g_tray.added) destroyTray();
    if (!ensureWindow()) return 0;
    g_tray.tooltip = widen(tooltip);
    g_tray.iconPath = widen(icon_path);
    fillIconData(loadTrayIcon(g_tray.iconPath));
    if (!Shell_NotifyIconW(NIM_ADD, &g_tray.icon)) {
        mk_rt_set_last_error("the notification area refused the icon");
        destroyTray();
        return 0;
    }
    g_tray.added = true;
    return 1;
}

int32_t mk_tray_valid() { return g_tray.added ? 1 : 0; }

void mk_tray_destroy() { destroyTray(); }

int32_t mk_tray_set_tooltip(const char* tooltip) {
    if (!g_tray.added) return 0;
    g_tray.tooltip = widen(tooltip);
    wcsncpy_s(g_tray.icon.szTip, g_tray.tooltip.c_str(), _TRUNCATE);
    g_tray.icon.uFlags = NIF_TIP;
    return Shell_NotifyIconW(NIM_MODIFY, &g_tray.icon) ? 1 : 0;
}

int32_t mk_tray_set_icon(const char* icon_path) {
    if (!g_tray.added) return 0;
    const HICON icon = loadTrayIcon(widen(icon_path));
    if (icon == nullptr) return 0;
    if (!g_tray.iconPath.empty() && g_tray.icon.hIcon != nullptr) DestroyIcon(g_tray.icon.hIcon);
    g_tray.iconPath = widen(icon_path);
    g_tray.icon.hIcon = icon;
    g_tray.icon.uFlags = NIF_ICON;
    return Shell_NotifyIconW(NIM_MODIFY, &g_tray.icon) ? 1 : 0;
}

// Menu entries are shown on a right click. `id` is 1..999; 0 is a separator.
int32_t mk_tray_menu_reset() {
    g_tray.menu.clear();
    return 1;
}

int32_t mk_tray_menu_add(int32_t id, const char* label) {
    if (id < 1 || id > 999) return 0;
    g_tray.menu.emplace_back(id, widen(label));
    return 1;
}

int32_t mk_tray_menu_separator() {
    g_tray.menu.emplace_back(0, std::wstring());
    return 1;
}

// Pumps the tray messages and returns the next event:
//   0        nothing happened
//   1        the icon was activated (left click)
//   2        the notification was clicked
//   1000 + n menu entry n was chosen
int32_t mk_tray_poll() {
    if (g_tray.hwnd != nullptr) {
        MSG message{};
        while (PeekMessageW(&message, g_tray.hwnd, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    const int32_t event = g_tray.event;
    g_tray.event = 0;
    return event;
}

// A Windows 10/11 notification raised through the tray icon.
int32_t mk_tray_notify(const char* title, const char* text) {
    if (!g_tray.added) return 0;
    NOTIFYICONDATAW data = g_tray.icon;
    data.uFlags = NIF_INFO;
    wcsncpy_s(data.szInfoTitle, widen(title).c_str(), _TRUNCATE);
    wcsncpy_s(data.szInfo, widen(text).c_str(), _TRUNCATE);
    data.dwInfoFlags = NIIF_INFO | NIIF_RESPECT_QUIET_TIME;
    return Shell_NotifyIconW(NIM_MODIFY, &data) ? 1 : 0;
}

// --- autostart -------------------------------------------------------------

namespace {

const wchar_t* const kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

}  // namespace

int32_t mk_autostart_enable(const char* name, const char* command) {
    if (name == nullptr || name[0] == '\0' || command == nullptr || command[0] == '\0') return 0;
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key,
                        nullptr) != ERROR_SUCCESS) {
        mk_rt_set_last_error("the Run key could not be opened");
        return 0;
    }
    const std::wstring value = widen(command);
    const LSTATUS status =
        RegSetValueExW(key, widen(name).c_str(), 0, REG_SZ,
                       reinterpret_cast<const BYTE*>(value.c_str()),
                       static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    return status == ERROR_SUCCESS ? 1 : 0;
}

int32_t mk_autostart_disable(const char* name) {
    if (name == nullptr || name[0] == '\0') return 0;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) return 1;
    const LSTATUS status = RegDeleteValueW(key, widen(name).c_str());
    RegCloseKey(key);
    return status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND ? 1 : 0;
}

int32_t mk_autostart_enabled(const char* name) {
    if (name == nullptr || name[0] == '\0') return 0;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) return 0;
    const LSTATUS status = RegQueryValueExW(key, widen(name).c_str(), nullptr, nullptr, nullptr,
                                            nullptr);
    RegCloseKey(key);
    return status == ERROR_SUCCESS ? 1 : 0;
}

// --- single instance -------------------------------------------------------

// 1 when this process is the only instance for `name`, 0 when another one is
// already running (the mutex is released when the process exits).
int32_t mk_instance_acquire(const char* name) {
    if (name == nullptr || name[0] == '\0') return 0;
    if (g_tray.instanceMutex != nullptr) return 1;
    const std::wstring mutexName = L"Local\\MKOD_instance_" + widen(name);
    HANDLE mutex = CreateMutexW(nullptr, TRUE, mutexName.c_str());
    if (mutex == nullptr) return 0;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mutex);
        return 0;
    }
    g_tray.instanceMutex = mutex;
    return 1;
}

void mk_instance_release() {
    if (g_tray.instanceMutex != nullptr) {
        ReleaseMutex(g_tray.instanceMutex);
        CloseHandle(g_tray.instanceMutex);
        g_tray.instanceMutex = nullptr;
    }
}

}  // extern "C"
