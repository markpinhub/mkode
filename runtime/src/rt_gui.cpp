// rt_gui.cpp - MKOD runtime: real Win32 windows, controls and events.
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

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

using GuiHandler = int32_t (*)(void* window, int32_t event, int64_t a, int64_t b);

// Event codes shared with std/gui.mkod.
enum {
    EventClick = 1, EventKey = 2, EventMouse = 3, EventResize = 4, EventClose = 5,
    EventTimer = 6, EventFocus = 7, EventMenu = 8, EventSelect = 9, EventCheck = 10,
    EventTextChange = 11, EventMove = 12,
};

struct Window {
    HWND hwnd = nullptr;
    GuiHandler handler = nullptr;
    void* user = nullptr;
    bool closed = false;
    int32_t nextId = 1000;
    std::unordered_map<int32_t, HWND> controls;
    std::vector<HMENU> menus;
    int32_t timerId = 0;
};

std::unordered_map<HWND, Window*>& windows() {
    static std::unordered_map<HWND, Window*> map;
    return map;
}

Window* windowOf(HWND hwnd) {
    auto found = windows().find(hwnd);
    return found == windows().end() ? nullptr : found->second;
}

int32_t dispatch(Window* window, int32_t event, int64_t a, int64_t b) {
    if (window == nullptr || window->handler == nullptr) return 0;
    return window->handler(window, event, a, b);
}
LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    Window* window = windowOf(hwnd);
    switch (message) {
        case WM_COMMAND: {
            const int32_t id = LOWORD(wparam);
            const int32_t code = HIWORD(wparam);
            if (window != nullptr) {
                if (code == BN_CLICKED) dispatch(window, EventClick, id, 0);
                else if (code == EN_CHANGE) dispatch(window, EventTextChange, id, 0);
                else if (code == LBN_SELCHANGE || code == CBN_SELCHANGE)
                    dispatch(window, EventSelect, id, 0);
                else dispatch(window, EventMenu, id, code);
            }
            return 0;
        }
        case WM_KEYDOWN:
            dispatch(window, EventKey, static_cast<int64_t>(wparam), 0);
            return 0;
        case WM_CHAR:
            dispatch(window, EventKey, static_cast<int64_t>(wparam), 1);
            return 0;
        case WM_MOUSEMOVE:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_RBUTTONDOWN: {
            const int64_t x = GET_X_LPARAM(lparam);
            const int64_t y = GET_Y_LPARAM(lparam);
            const int64_t flags = message == WM_LBUTTONDOWN ? 1
                                  : message == WM_LBUTTONUP ? 2
                                  : message == WM_RBUTTONDOWN ? 4
                                                              : 0;
            dispatch(window, EventMouse, (y << 32) | (x & 0xFFFFFFFFll), flags);
            return 0;
        }
        case WM_SIZE:
            dispatch(window, EventResize, LOWORD(lparam), HIWORD(lparam));
            return 0;
        case WM_MOVE:
            dispatch(window, EventMove, LOWORD(lparam), HIWORD(lparam));
            return 0;
        case WM_SETFOCUS:
            dispatch(window, EventFocus, 1, 0);
            return 0;
        case WM_KILLFOCUS:
            dispatch(window, EventFocus, 0, 0);
            return 0;
        case WM_TIMER:
            dispatch(window, EventTimer, static_cast<int64_t>(wparam), 0);
            return 0;
        case WM_CLOSE:
            dispatch(window, EventClose, 0, 0);
            if (window != nullptr && !window->closed) {
                window->closed = true;
                DestroyWindow(hwnd);
            }
            return 0;
        case WM_DESTROY:
            if (window != nullptr) window->closed = true;
            PostQuitMessage(0);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

void ensureWindowClass() {
    static bool registered = false;
    if (registered) return;
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.style = CS_HREDRAW | CS_VREDRAW;
    cls.lpfnWndProc = windowProc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    cls.lpszClassName = L"MKODWindow";
    RegisterClassExW(&cls);
    registered = true;
}

HWND createControl(Window* window, const wchar_t* className, const char* text, int32_t x,
                   int32_t y, int32_t w, int32_t h, DWORD style) {
    const int32_t id = window->nextId++;
    HWND control = CreateWindowExW(0, className, toWide(text).c_str(),
                                   WS_CHILD | WS_VISIBLE | style, x, y, w, h, window->hwnd,
                                   reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                   GetModuleHandleW(nullptr), nullptr);
    if (control != nullptr) window->controls[id] = control;
    return control;
}

}  // namespace

extern "C" {
void mk_gui_init() {
    ensureWindowClass();
    INITCOMMONCONTROLSEX controls{};
    controls.dwSize = sizeof(controls);
    controls.dwICC = ICC_STANDARD_CLASSES | ICC_PROGRESS_CLASS | ICC_BAR_CLASSES;
    InitCommonControlsEx(&controls);
}

void* mk_gui_window_create(const char* title, int32_t width, int32_t height, int32_t visible) {
    ensureWindowClass();
    auto* window = new Window();
    RECT rect{0, 0, width <= 0 ? 640 : width, height <= 0 ? 480 : height};
    AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);
    HWND hwnd = CreateWindowExW(0, L"MKODWindow", toWide(title == nullptr ? "MKOD" : title).c_str(),
                                WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                                rect.right - rect.left, rect.bottom - rect.top, nullptr, nullptr,
                                GetModuleHandleW(nullptr), nullptr);
    if (hwnd == nullptr) {
        delete window;
        mk_rt_set_last_error("CreateWindowEx failed");
        return nullptr;
    }
    window->hwnd = hwnd;
    windows()[hwnd] = window;
    if (visible != 0) ShowWindow(hwnd, SW_SHOW);
    return window;
}

int32_t mk_gui_window_valid(void* handle) {
    auto* window = static_cast<Window*>(handle);
    return window != nullptr && window->hwnd != nullptr && !window->closed ? 1 : 0;
}

void mk_gui_window_set_handler(void* handle, int32_t (*handler)(void*, int32_t, int64_t, int64_t)) {
    auto* window = static_cast<Window*>(handle);
    if (window != nullptr) window->handler = handler;
}

void mk_gui_window_show(void* handle) {
    auto* window = static_cast<Window*>(handle);
    if (window == nullptr) return;
    ShowWindow(window->hwnd, SW_SHOW);
    UpdateWindow(window->hwnd);
}

void mk_gui_window_hide(void* handle) {
    auto* window = static_cast<Window*>(handle);
    if (window != nullptr) ShowWindow(window->hwnd, SW_HIDE);
}

void mk_gui_window_set_title(void* handle, const char* title) {
    auto* window = static_cast<Window*>(handle);
    if (window != nullptr) SetWindowTextW(window->hwnd, toWide(title).c_str());
}

void mk_gui_window_get_title(void* handle, void* out) {
    if (out == nullptr) return;
    auto* window = static_cast<Window*>(handle);
    std::string text;
    if (window != nullptr) {
        const int length = GetWindowTextLengthW(window->hwnd);
        std::wstring wide(static_cast<size_t>(length) + 1, L'\0');
        GetWindowTextW(window->hwnd, wide.data(), length + 1);
        wide.resize(static_cast<size_t>(length));
        text = toUtf8(wide);
    }
    *static_cast<std::string*>(out) = text;
}

void mk_gui_window_resize(void* handle, int32_t width, int32_t height) {
    auto* window = static_cast<Window*>(handle);
    if (window == nullptr) return;
    RECT rect{0, 0, width, height};
    AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);
    SetWindowPos(window->hwnd, nullptr, 0, 0, rect.right - rect.left, rect.bottom - rect.top,
                 SWP_NOMOVE | SWP_NOZORDER);
}

void mk_gui_window_move(void* handle, int32_t x, int32_t y) {
    auto* window = static_cast<Window*>(handle);
    if (window != nullptr)
        SetWindowPos(window->hwnd, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
}

int32_t mk_gui_window_width(void* handle) {
    auto* window = static_cast<Window*>(handle);
    if (window == nullptr) return 0;
    RECT rect{};
    GetClientRect(window->hwnd, &rect);
    return rect.right - rect.left;
}

int32_t mk_gui_window_height(void* handle) {
    auto* window = static_cast<Window*>(handle);
    if (window == nullptr) return 0;
    RECT rect{};
    GetClientRect(window->hwnd, &rect);
    return rect.bottom - rect.top;
}

int32_t mk_gui_window_visible(void* handle) {
    auto* window = static_cast<Window*>(handle);
    return window != nullptr && IsWindowVisible(window->hwnd) ? 1 : 0;
}

int32_t mk_gui_window_closed(void* handle) {
    auto* window = static_cast<Window*>(handle);
    return window == nullptr || window->closed ? 1 : 0;
}

int32_t mk_gui_window_pump(void* handle, int32_t timeout_ms) {
    auto* window = static_cast<Window*>(handle);
    if (window == nullptr) return 0;
    if (timeout_ms > 0) {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, static_cast<DWORD>(timeout_ms), QS_ALLINPUT);
    }
    int32_t count = 0;
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        if (message.message == WM_QUIT) {
            window->closed = true;
            ++count;
            continue;
        }
        TranslateMessage(&message);
        DispatchMessageW(&message);
        ++count;
    }
    return count;
}

void mk_gui_window_close(void* handle) {
    auto* window = static_cast<Window*>(handle);
    if (window == nullptr || window->closed) return;
    window->closed = true;
    DestroyWindow(window->hwnd);
}

void mk_gui_window_free(void* handle) {
    auto* window = static_cast<Window*>(handle);
    if (window == nullptr) return;
    if (window->hwnd != nullptr) windows().erase(window->hwnd);
    delete window;
}

void mk_gui_set_timer(void* handle, int32_t id, int32_t milliseconds) {
    auto* window = static_cast<Window*>(handle);
    if (window == nullptr) return;
    SetTimer(window->hwnd, static_cast<UINT_PTR>(id), static_cast<UINT>(milliseconds), nullptr);
    window->timerId = id;
}

void mk_gui_kill_timer(void* handle, int32_t id) {
    auto* window = static_cast<Window*>(handle);
    if (window != nullptr) KillTimer(window->hwnd, static_cast<UINT_PTR>(id));
}

static HWND control(Window* window, int32_t id) {
    if (window == nullptr) return nullptr;
    auto found = window->controls.find(id);
    return found == window->controls.end() ? nullptr : found->second;
}

int32_t mk_gui_button(void* handle, const char* text, int32_t x, int32_t y, int32_t w, int32_t h) {
    auto* window = static_cast<Window*>(handle);
    if (window == nullptr) return 0;
    const int32_t id = window->nextId;
    createControl(window, L"BUTTON", text, x, y, w, h, BS_PUSHBUTTON);
    return id;
}

int32_t mk_gui_label(void* handle, const char* text, int32_t x, int32_t y, int32_t w, int32_t h) {
    auto* window = static_cast<Window*>(handle);
    if (window == nullptr) return 0;
    const int32_t id = window->nextId;
    createControl(window, L"STATIC", text, x, y, w, h, SS_LEFT);
    return id;
}

int32_t mk_gui_textbox(void* handle, const char* text, int32_t x, int32_t y, int32_t w, int32_t h) {
    auto* window = static_cast<Window*>(handle);
    if (window == nullptr) return 0;
    const int32_t id = window->nextId;
    createControl(window, L"EDIT", text, x, y, w, h,
                  WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL | ES_LEFT);
    return id;
}

int32_t mk_gui_checkbox(void* handle, const char* text, int32_t checked, int32_t x, int32_t y,
                        int32_t w, int32_t h) {
    auto* window = static_cast<Window*>(handle);
    if (window == nullptr) return 0;
    const int32_t id = window->nextId;
    createControl(window, L"BUTTON", text, x, y, w, h, BS_AUTOCHECKBOX | WS_TABSTOP);
    SendMessageW(control(window, id), BM_SETCHECK, checked != 0 ? BST_CHECKED : BST_UNCHECKED, 0);
    return id;
}

int32_t mk_gui_radiobutton(void* handle, const char* text, int32_t checked, int32_t x, int32_t y,
                           int32_t w, int32_t h) {
    auto* window = static_cast<Window*>(handle);
    if (window == nullptr) return 0;
    const int32_t id = window->nextId;
    createControl(window, L"BUTTON", text, x, y, w, h, BS_AUTORADIOBUTTON | WS_TABSTOP);
    SendMessageW(control(window, id), BM_SETCHECK, checked != 0 ? BST_CHECKED : BST_UNCHECKED, 0);
    return id;
}

int32_t mk_gui_combobox(void* handle, int32_t x, int32_t y, int32_t w, int32_t h) {
    auto* window = static_cast<Window*>(handle);
    if (window == nullptr) return 0;
    const int32_t id = window->nextId;
    createControl(window, L"COMBOBOX", "", x, y, w, h,
                  CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP);
    return id;
}

int32_t mk_gui_listbox(void* handle, int32_t x, int32_t y, int32_t w, int32_t h) {
    auto* window = static_cast<Window*>(handle);
    if (window == nullptr) return 0;
    const int32_t id = window->nextId;
    createControl(window, L"LISTBOX", "", x, y, w, h,
                  WS_BORDER | WS_VSCROLL | WS_TABSTOP | LBS_NOTIFY);
    return id;
}

int32_t mk_gui_progressbar(void* handle, int32_t x, int32_t y, int32_t w, int32_t h) {
    auto* window = static_cast<Window*>(handle);
    if (window == nullptr) return 0;
    const int32_t id = window->nextId;
    createControl(window, PROGRESS_CLASSW, "", x, y, w, h, PBS_SMOOTH);
    SendMessageW(control(window, id), PBM_SETRANGE, 0, MAKELPARAM(0, 100));
    return id;
}

int32_t mk_gui_panel(void* handle, int32_t x, int32_t y, int32_t w, int32_t h) {
    auto* window = static_cast<Window*>(handle);
    if (window == nullptr) return 0;
    const int32_t id = window->nextId;
    createControl(window, L"STATIC", "", x, y, w, h, WS_BORDER | SS_LEFT);
    return id;
}

void mk_gui_set_text(void* handle, int32_t id, const char* text) {
    HWND target = control(static_cast<Window*>(handle), id);
    if (target != nullptr) SetWindowTextW(target, toWide(text).c_str());
}

void mk_gui_get_text(void* handle, int32_t id, void* out) {
    if (out == nullptr) return;
    std::string text;
    HWND target = control(static_cast<Window*>(handle), id);
    if (target != nullptr) {
        const int length = GetWindowTextLengthW(target);
        std::wstring wide(static_cast<size_t>(length) + 1, L'\0');
        GetWindowTextW(target, wide.data(), length + 1);
        wide.resize(static_cast<size_t>(length));
        text = toUtf8(wide);
    }
    *static_cast<std::string*>(out) = text;
}

void mk_gui_set_checked(void* handle, int32_t id, int32_t checked) {
    HWND target = control(static_cast<Window*>(handle), id);
    if (target != nullptr)
        SendMessageW(target, BM_SETCHECK, checked != 0 ? BST_CHECKED : BST_UNCHECKED, 0);
}

int32_t mk_gui_get_checked(void* handle, int32_t id) {
    HWND target = control(static_cast<Window*>(handle), id);
    return target != nullptr && SendMessageW(target, BM_GETCHECK, 0, 0) == BST_CHECKED ? 1 : 0;
}

void mk_gui_list_add(void* handle, int32_t id, const char* text) {
    HWND target = control(static_cast<Window*>(handle), id);
    if (target != nullptr)
        SendMessageW(target, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(toWide(text).c_str()));
}

void mk_gui_list_clear(void* handle, int32_t id) {
    HWND target = control(static_cast<Window*>(handle), id);
    if (target != nullptr) SendMessageW(target, LB_RESETCONTENT, 0, 0);
}

int32_t mk_gui_list_count(void* handle, int32_t id) {
    HWND target = control(static_cast<Window*>(handle), id);
    return target == nullptr ? 0 : static_cast<int32_t>(SendMessageW(target, LB_GETCOUNT, 0, 0));
}

int32_t mk_gui_list_selected(void* handle, int32_t id) {
    HWND target = control(static_cast<Window*>(handle), id);
    return target == nullptr ? -1 : static_cast<int32_t>(SendMessageW(target, LB_GETCURSEL, 0, 0));
}

void mk_gui_combo_add(void* handle, int32_t id, const char* text) {
    HWND target = control(static_cast<Window*>(handle), id);
    if (target != nullptr)
        SendMessageW(target, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(toWide(text).c_str()));
}

int32_t mk_gui_combo_selected(void* handle, int32_t id) {
    HWND target = control(static_cast<Window*>(handle), id);
    return target == nullptr ? -1 : static_cast<int32_t>(SendMessageW(target, CB_GETCURSEL, 0, 0));
}

void mk_gui_progress_set(void* handle, int32_t id, int32_t value) {
    HWND target = control(static_cast<Window*>(handle), id);
    if (target != nullptr) SendMessageW(target, PBM_SETPOS, static_cast<WPARAM>(value), 0);
}

// Simulates a button press: generates a real WM_COMMAND/BN_CLICKED notification.
int32_t mk_gui_click(void* handle, int32_t id) {
    HWND target = control(static_cast<Window*>(handle), id);
    if (target == nullptr) return 0;
    SendMessageW(target, BM_CLICK, 0, 0);
    return 1;
}

int32_t mk_gui_menu_create(void* handle, const char* title) {
    auto* window = static_cast<Window*>(handle);
    if (window == nullptr) return -1;
    if (window->menus.empty()) {
        HMENU bar = CreateMenu();
        window->menus.push_back(bar);
        SetMenu(window->hwnd, bar);
    }
    HMENU popup = CreatePopupMenu();
    AppendMenuW(window->menus[0], MF_POPUP, reinterpret_cast<UINT_PTR>(popup),
                toWide(title).c_str());
    window->menus.push_back(popup);
    return static_cast<int32_t>(window->menus.size()) - 2;
}

void mk_gui_menu_item(void* handle, int32_t menu, const char* text, int32_t id) {
    auto* window = static_cast<Window*>(handle);
    if (window == nullptr || menu < 0) return;
    const size_t index = static_cast<size_t>(menu) + 1;
    if (index >= window->menus.size()) return;
    AppendMenuW(window->menus[index], MF_STRING, static_cast<UINT_PTR>(id), toWide(text).c_str());
}

void mk_gui_menu_separator(void* handle, int32_t menu) {
    auto* window = static_cast<Window*>(handle);
    if (window == nullptr || menu < 0) return;
    const size_t index = static_cast<size_t>(menu) + 1;
    if (index >= window->menus.size()) return;
    AppendMenuW(window->menus[index], MF_SEPARATOR, 0, nullptr);
}

// Native open/save dialogs; return 1 when the user picked a file.
int32_t mk_gui_open_file(void* handle, const char* filter, void* out) {
    if (out == nullptr) return 0;
    auto* window = static_cast<Window*>(handle);
    wchar_t path[MAX_PATH] = {0};
    std::wstring filterText = toWide(filter == nullptr ? "All files\0*.*\0" : filter);
    for (wchar_t& c : filterText) {
        if (c == L'|') c = L'\0';
    }
    filterText.push_back(L'\0');
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = window == nullptr ? nullptr : window->hwnd;
    ofn.lpstrFilter = filterText.c_str();
    ofn.lpstrFile = path;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_EXPLORER;
    if (!GetOpenFileNameW(&ofn)) return 0;
    *static_cast<std::string*>(out) = toUtf8(path);
    return 1;
}

int32_t mk_gui_save_file(void* handle, const char* filter, const char* defaultName, void* out) {
    if (out == nullptr) return 0;
    auto* window = static_cast<Window*>(handle);
    wchar_t path[MAX_PATH] = {0};
    const std::wstring initial = toWide(defaultName == nullptr ? "" : defaultName);
    if (!initial.empty() && initial.size() < MAX_PATH) {
        std::memcpy(path, initial.c_str(), (initial.size() + 1) * sizeof(wchar_t));
    }
    std::wstring filterText = toWide(filter == nullptr ? "All files\0*.*\0" : filter);
    for (wchar_t& c : filterText) {
        if (c == L'|') c = L'\0';
    }
    filterText.push_back(L'\0');
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = window == nullptr ? nullptr : window->hwnd;
    ofn.lpstrFilter = filterText.c_str();
    ofn.lpstrFile = path;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_OVERWRITEPROMPT | OFN_EXPLORER;
    if (!GetSaveFileNameW(&ofn)) return 0;
    *static_cast<std::string*>(out) = toUtf8(path);
    return 1;
}

int32_t mk_gui_message(const char* title, const char* text, int32_t yes_no) {
    const UINT flags = yes_no != 0 ? MB_YESNO | MB_ICONQUESTION : MB_OK | MB_ICONINFORMATION;
    const int result = MessageBoxW(nullptr, toWide(text).c_str(), toWide(title).c_str(), flags);
    return result == IDYES || result == IDOK ? 1 : 0;
}

}  // extern "C"