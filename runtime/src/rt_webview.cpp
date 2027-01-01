// rt_webview.cpp - MKOD runtime: a real WebView2 host window.
//
// `std.webview` is a thin MKOD layer over this file. Every `WebView` owns a
// Win32 window of its own (title, size, icon) that hosts a WebView2 controller:
// the Edge engine embedded in the process, without browser chrome and without a
// helper window of our own. The functions below are the whole surface the
// standard library needs - create, navigate, execute a script, devtools,
// profile folder, messages and events.
//
// The WebView2 SDK (WebView2.h and the static loader) is vendored in
// runtime/third_party/webview2, so a program that uses `std.webview` needs
// nothing next to the executable: the loader is linked into the runtime.
#include <windows.h>
#include <objbase.h>
#include <shlobj.h>

#include <WebView2.h>

#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

extern "C" void mk_rt_set_last_error(const char* message);

namespace {

// ---------------------------------------------------------------------------
// Minimal COM callback plumbing (no WRL / ATL dependency).
// ---------------------------------------------------------------------------
template <class Interface>
class ComBase : public Interface {
public:
    ComBase() = default;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (ppv == nullptr) return E_POINTER;
        if (riid == IID_IUnknown || riid == __uuidof(Interface)) {
            *ppv = static_cast<Interface*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&refs_));
    }
    ULONG STDMETHODCALLTYPE Release() override {
        const LONG left = InterlockedDecrement(&refs_);
        if (left == 0) delete this;
        return static_cast<ULONG>(left);
    }

protected:
    virtual ~ComBase() = default;

private:
    LONG refs_ = 1;
};

struct EnvCompleted : ComBase<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler> {
    std::function<void(HRESULT, ICoreWebView2Environment*)> fn;
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT hr, ICoreWebView2Environment* env) override {
        if (fn) fn(hr, env);
        return S_OK;
    }
};

struct ControllerCompleted : ComBase<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler> {
    std::function<void(HRESULT, ICoreWebView2Controller*)> fn;
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT hr, ICoreWebView2Controller* controller) override {
        if (fn) fn(hr, controller);
        return S_OK;
    }
};

struct NavigationStartingHandler : ComBase<ICoreWebView2NavigationStartingEventHandler> {
    std::function<void(ICoreWebView2NavigationStartingEventArgs*)> fn;
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*,
                                     ICoreWebView2NavigationStartingEventArgs* args) override {
        if (fn) fn(args);
        return S_OK;
    }
};

struct NavigationCompletedHandler : ComBase<ICoreWebView2NavigationCompletedEventHandler> {
    std::function<void(ICoreWebView2NavigationCompletedEventArgs*)> fn;
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*,
                                     ICoreWebView2NavigationCompletedEventArgs* args) override {
        if (fn) fn(args);
        return S_OK;
    }
};

struct TitleChangedHandler : ComBase<ICoreWebView2DocumentTitleChangedEventHandler> {
    std::function<void()> fn;
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, IUnknown*) override {
        if (fn) fn();
        return S_OK;
    }
};

struct MessageReceivedHandler : ComBase<ICoreWebView2WebMessageReceivedEventHandler> {
    std::function<void(ICoreWebView2WebMessageReceivedEventArgs*)> fn;
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*,
                                     ICoreWebView2WebMessageReceivedEventArgs* args) override {
        if (fn) fn(args);
        return S_OK;
    }
};

struct NewWindowHandler : ComBase<ICoreWebView2NewWindowRequestedEventHandler> {
    std::function<void(ICoreWebView2NewWindowRequestedEventArgs*)> fn;
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*,
                                     ICoreWebView2NewWindowRequestedEventArgs* args) override {
        if (fn) fn(args);
        return S_OK;
    }
};

struct ProcessFailedHandler : ComBase<ICoreWebView2ProcessFailedEventHandler> {
    std::function<void(ICoreWebView2ProcessFailedEventArgs*)> fn;
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*,
                                     ICoreWebView2ProcessFailedEventArgs* args) override {
        if (fn) fn(args);
        return S_OK;
    }
};

struct ScriptCompletedHandler : ComBase<ICoreWebView2ExecuteScriptCompletedHandler> {
    std::function<void(HRESULT, const wchar_t*)> fn;
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT hr, LPCWSTR json) override {
        if (fn) fn(hr, json);
        return S_OK;
    }
};

struct AddScriptCompletedHandler
    : ComBase<ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler> {
    std::function<void(HRESULT)> fn;
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT hr, LPCWSTR) override {
        if (fn) fn(hr);
        return S_OK;
    }
};


// ---------------------------------------------------------------------------
// Text helpers
// ---------------------------------------------------------------------------
std::wstring widen(const std::string& text) {
    if (text.empty()) return std::wstring();
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                           nullptr, 0);
    if (length <= 0) return std::wstring();
    std::wstring wide(static_cast<size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), length);
    return wide;
}

std::string narrow(const std::wstring& text) {
    if (text.empty()) return std::string();
    const int length = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                           nullptr, 0, nullptr, nullptr);
    if (length <= 0) return std::string();
    std::string utf8(static_cast<size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), utf8.data(), length,
                        nullptr, nullptr);
    return utf8;
}

std::string narrowAlloc(LPCWSTR text) {
    if (text == nullptr) return std::string();
    return narrow(std::wstring(text));
}

std::wstring readEnv(const wchar_t* name) {
    wchar_t buffer[1024];
    const DWORD length = GetEnvironmentVariableW(name, buffer, 1024);
    if (length == 0 || length >= 1024) return std::wstring();
    return std::wstring(buffer, length);
}

// The profile folder used when the program does not name one:
// %LOCALAPPDATA%\MKOD\WebView2\<program name>.
std::wstring defaultProfileDir() {
    std::wstring exeName = L"mkod";
    wchar_t exePath[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) != 0) {
        std::wstring full(exePath);
        const size_t slash = full.find_last_of(L"\\/");
        exeName = slash == std::wstring::npos ? full : full.substr(slash + 1);
        const size_t dot = exeName.find_last_of(L'.');
        if (dot != std::wstring::npos && dot > 0) exeName = exeName.substr(0, dot);
    }
    const std::wstring localAppData = readEnv(L"LOCALAPPDATA");
    if (localAppData.empty()) return L"MKODWebView2Profile";
    return localAppData + L"\\MKOD\\WebView2\\" + exeName;
}

// ---------------------------------------------------------------------------
// One webview host
// ---------------------------------------------------------------------------
struct Event {
    std::string kind;
    std::string text;
};

struct Host {
    HWND hwnd = nullptr;
    ICoreWebView2Controller* controller = nullptr;
    ICoreWebView2* webview = nullptr;
    std::wstring profileDir;
    std::wstring iconPath;
    std::string lastError;
    std::deque<Event> events;
    std::string currentUrl;
    std::string currentTitle;
    bool ready = false;      // the controller exists
    bool closed = false;     // the window was destroyed
    bool devtools = true;
    bool hidden = false;
    // Requests made before the controller was ready.
    std::deque<std::string> pendingScripts;
    std::deque<std::string> pendingMessages;
    std::string pendingUrl;
    std::string pendingHtml;
    bool pendingHtmlSet = false;
    // The initial request of `mk_wv_create`.
    std::string startUrl;
    std::string startScript;
    int width = 1024;
    int height = 768;
};

const wchar_t* kWindowClass = L"MKODWebView2Host";
bool g_classRegistered = false;

// MKOD 1.0.6: WebView2 allows one environment per user data folder in a
// process, and several controllers can share it. Environments are cached by
// profile folder so that a program may open more than one window.
struct CachedEnvironment {
    std::wstring profileDir;
    ICoreWebView2Environment* environment = nullptr;
};
std::deque<CachedEnvironment> g_environments;

ICoreWebView2Environment* cachedEnvironment(const std::wstring& profileDir) {
    for (const CachedEnvironment& entry : g_environments) {
        if (entry.profileDir == profileDir) return entry.environment;
    }
    return nullptr;
}

void rememberEnvironment(const std::wstring& profileDir, ICoreWebView2Environment* environment) {
    if (environment == nullptr || cachedEnvironment(profileDir) != nullptr) return;
    environment->AddRef();
    g_environments.push_back(CachedEnvironment{profileDir, environment});
}

// The window icon: an .ico file when the program names one, else the program's
// own icon resource (`markk build --icon`), else the plain application icon.
HICON loadIconFor(const std::wstring& path) {
    if (!path.empty()) {
        HICON fromFile = static_cast<HICON>(
            LoadImageW(nullptr, path.c_str(), IMAGE_ICON, 0, 0, LR_LOADFROMFILE | LR_DEFAULTSIZE));
        if (fromFile != nullptr) return fromFile;
    }
    HICON own = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1),
                                              IMAGE_ICON, 0, 0, LR_DEFAULTSIZE));
    if (own != nullptr) return own;
    return static_cast<HICON>(
        LoadImageW(nullptr, IDI_APPLICATION, IMAGE_ICON, 0, 0, LR_SHARED | LR_DEFAULTSIZE));
}

void applyIcon(Host* host, const std::wstring& path) {
    if (host == nullptr || host->hwnd == nullptr) return;
    HICON icon = loadIconFor(path);
    if (icon == nullptr) return;
    SendMessageW(host->hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
    SendMessageW(host->hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));
}

void pushEvent(Host* host, const std::string& kind, const std::string& text) {
    if (host == nullptr) return;
    host->events.push_back(Event{kind, text});
}

void applyBounds(Host* host) {
    if (host == nullptr || host->controller == nullptr || host->hwnd == nullptr) return;
    RECT bounds;
    GetClientRect(host->hwnd, &bounds);
    host->controller->put_Bounds(bounds);
}

// Pumps the message queue once; `milliseconds` is the longest wait for a message
// when none is pending. WebView2 delivers its callbacks on this loop.
void pumpMessages(int milliseconds) {
    MSG msg;
    bool pumped = false;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
        pumped = true;
    }
    if (!pumped && milliseconds > 0) {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, static_cast<DWORD>(milliseconds), QS_ALLINPUT);
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
}


LRESULT CALLBACK hostWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    Host* host = reinterpret_cast<Host*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (message) {
        case WM_NCCREATE: {
            auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                              reinterpret_cast<LONG_PTR>(create->lpCreateParams));
            return TRUE;
        }
        case WM_SIZE: {
            if (host != nullptr && host->controller != nullptr) {
                RECT bounds;
                GetClientRect(hwnd, &bounds);
                host->controller->put_Bounds(bounds);
            }
            return 0;
        }
        case WM_SETFOCUS: {
            if (host != nullptr && host->controller != nullptr) {
                host->controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
            }
            return 0;
        }
        case WM_KEYDOWN: {
            // F12 opens the DevTools window while devtools are enabled.
            if (wParam == VK_F12 && host != nullptr && host->webview != nullptr && host->devtools) {
                host->webview->OpenDevToolsWindow();
                return 0;
            }
            if (wParam == VK_F5 && host != nullptr && host->webview != nullptr) {
                host->webview->Reload();
                return 0;
            }
            break;
        }
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY: {
            if (host != nullptr) {
                host->closed = true;
                pushEvent(host, "closed", "");
            }
            return 0;
        }
        default:
            break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

void registerWindowClass() {
    if (g_classRegistered) return;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = hostWindowProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = kWindowClass;
    wc.hIcon = loadIconFor(std::wstring());
    wc.hIconSm = wc.hIcon;
    RegisterClassExW(&wc);
    g_classRegistered = true;
}


// Runs the requests a program made before the engine was ready.
void flushPending(Host* host) {
    if (host == nullptr || host->webview == nullptr) return;
    while (!host->pendingScripts.empty()) {
        const std::string script = host->pendingScripts.front();
        host->pendingScripts.pop_front();
        const std::wstring wide = widen(script);
        auto* handler = new AddScriptCompletedHandler();
        handler->fn = [](HRESULT) {};
        host->webview->AddScriptToExecuteOnDocumentCreated(wide.c_str(), handler);
        handler->Release();
    }
    if (host->pendingHtmlSet) {
        host->pendingHtmlSet = false;
        const std::wstring html = widen(host->pendingHtml);
        host->webview->NavigateToString(html.c_str());
        host->pendingHtml.clear();
    } else if (!host->pendingUrl.empty()) {
        const std::wstring url = widen(host->pendingUrl);
        host->pendingUrl.clear();
        host->webview->Navigate(url.c_str());
    }
    while (!host->pendingMessages.empty()) {
        const std::string text = host->pendingMessages.front();
        host->pendingMessages.pop_front();
        const std::wstring wide = widen(text);
        host->webview->PostWebMessageAsString(wide.c_str());
    }
}

// Subscribes to the page events the standard library reports to the program.
void attachEvents(Host* host) {
    ICoreWebView2* webview = host->webview;
    EventRegistrationToken token{};
    {
        auto* handler = new NavigationStartingHandler();
        handler->fn = [host](ICoreWebView2NavigationStartingEventArgs* args) {
            LPWSTR uri = nullptr;
            if (SUCCEEDED(args->get_Uri(&uri)) && uri != nullptr) {
                host->currentUrl = narrowAlloc(uri);
                CoTaskMemFree(uri);
            }
            pushEvent(host, "navigating", host->currentUrl);
        };
        webview->add_NavigationStarting(handler, &token);
        handler->Release();
    }
    {
        auto* handler = new NavigationCompletedHandler();
        handler->fn = [host](ICoreWebView2NavigationCompletedEventArgs* args) {
            BOOL ok = FALSE;
            args->get_IsSuccess(&ok);
            if (ok) {
                pushEvent(host, "navigated", host->currentUrl);
            } else {
                COREWEBVIEW2_WEB_ERROR_STATUS status = COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;
                args->get_WebErrorStatus(&status);
                pushEvent(host, "failed",
                          "navigation error " + std::to_string(static_cast<int>(status)));
            }
        };
        webview->add_NavigationCompleted(handler, &token);
        handler->Release();
    }
    {
        auto* handler = new TitleChangedHandler();
        handler->fn = [host]() {
            LPWSTR title = nullptr;
            if (host->webview != nullptr && SUCCEEDED(host->webview->get_DocumentTitle(&title)) &&
                title != nullptr) {
                host->currentTitle = narrowAlloc(title);
                CoTaskMemFree(title);
                pushEvent(host, "title", host->currentTitle);
            }
        };
        webview->add_DocumentTitleChanged(handler, &token);
        handler->Release();
    }
    {
        auto* handler = new MessageReceivedHandler();
        handler->fn = [host](ICoreWebView2WebMessageReceivedEventArgs* args) {
            LPWSTR text = nullptr;
            if (SUCCEEDED(args->TryGetWebMessageAsString(&text)) && text != nullptr) {
                pushEvent(host, "message", narrowAlloc(text));
                CoTaskMemFree(text);
                return;
            }
            LPWSTR json = nullptr;
            if (SUCCEEDED(args->get_WebMessageAsJson(&json)) && json != nullptr) {
                pushEvent(host, "message", narrowAlloc(json));
                CoTaskMemFree(json);
            }
        };
        webview->add_WebMessageReceived(handler, &token);
        handler->Release();
    }
    {
        auto* handler = new NewWindowHandler();
        handler->fn = [host](ICoreWebView2NewWindowRequestedEventArgs* args) {
            LPWSTR uri = nullptr;
            std::string url;
            if (SUCCEEDED(args->get_Uri(&uri)) && uri != nullptr) {
                url = narrowAlloc(uri);
                CoTaskMemFree(uri);
            }
            pushEvent(host, "newwindow", url);
            // A webview owns one window: the program decides whether to
            // navigate to the URL (`navigate`) or to open it elsewhere.
            args->put_Handled(TRUE);
        };
        webview->add_NewWindowRequested(handler, &token);
        handler->Release();
    }
    {
        auto* handler = new ProcessFailedHandler();
        handler->fn = [host](ICoreWebView2ProcessFailedEventArgs* args) {
            COREWEBVIEW2_PROCESS_FAILED_KIND kind =
                COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED;
            args->get_ProcessFailedKind(&kind);
            pushEvent(host, "processfailed", std::to_string(static_cast<int>(kind)));
        };
        webview->add_ProcessFailed(handler, &token);
        handler->Release();
    }
}

void destroyHost(Host* host) {
    if (host == nullptr) return;
    if (host->controller != nullptr) {
        host->controller->Close();
        host->controller->Release();
        host->controller = nullptr;
    }
    if (host->webview != nullptr) {
        host->webview->Release();
        host->webview = nullptr;
    }
    if (host->hwnd != nullptr) {
        SetWindowLongPtrW(host->hwnd, GWLP_USERDATA, 0);
        DestroyWindow(host->hwnd);
        host->hwnd = nullptr;
    }
    host->ready = false;
    host->closed = true;
}


}  // namespace

extern "C" {

// 1 when the WebView2 Evergreen runtime is installed.
int32_t mk_wv_available(void) {
    LPWSTR version = nullptr;
    if (FAILED(GetAvailableCoreWebView2BrowserVersionString(nullptr, &version))) return 0;
    const bool present = version != nullptr && *version != L'\0';
    if (version != nullptr) CoTaskMemFree(version);
    return present ? 1 : 0;
}

// The version of the installed WebView2 runtime, or "" when it is absent.
int32_t mk_wv_version(void* out) {
    LPWSTR version = nullptr;
    std::string text;
    if (SUCCEEDED(GetAvailableCoreWebView2BrowserVersionString(nullptr, &version)) &&
        version != nullptr) {
        text = narrowAlloc(version);
        CoTaskMemFree(version);
    }
    if (out != nullptr) *static_cast<std::string*>(out) = text;
    return text.empty() ? 0 : 1;
}


// Creates the host window and its WebView2 controller. `url` is opened as soon
// as the controller is ready; an empty `url` starts at `about:blank`. The call
// pumps messages until the engine answered (or 20 s passed) and returns a
// handle, or null with `mk_wv_last_error` set.
//
// flags: bit 0 = start with a hidden window, bit 1 = devtools disabled.
void* mk_wv_create(const char* url, const char* title, const char* profile, const char* script,
                   const char* icon, int32_t width, int32_t height, int32_t flags) {
    if (mk_wv_available() == 0) {
        mk_rt_set_last_error("WebView2 runtime is not installed");
        return nullptr;
    }
    registerWindowClass();
    auto* host = new Host();
    host->devtools = (flags & 2) == 0;
    host->hidden = (flags & 1) != 0;
    host->width = width > 0 ? width : 1024;
    host->height = height > 0 ? height : 768;
    host->startUrl = url != nullptr ? url : "";
    host->startScript = script != nullptr ? script : "";
    host->profileDir =
        (profile != nullptr && *profile != '\0') ? widen(profile) : defaultProfileDir();
    host->iconPath = icon != nullptr ? widen(icon) : std::wstring();

    std::wstring titleText = title != nullptr ? widen(title) : std::wstring(L"MKOD WebView");
    if (titleText.empty()) titleText = L"MKOD WebView";

    // The user data folder is created before the engine looks at it.
    SHCreateDirectoryExW(nullptr, host->profileDir.c_str(), nullptr);

    const DWORD style = WS_OVERLAPPEDWINDOW;
    RECT rect{0, 0, host->width, host->height};
    AdjustWindowRectEx(&rect, style, FALSE, 0);
    const int screenWidth = GetSystemMetrics(SM_CXSCREEN);
    const int screenHeight = GetSystemMetrics(SM_CYSCREEN);
    const int w = rect.right - rect.left;
    const int h = rect.bottom - rect.top;
    const int x = (screenWidth - w) / 2 > 0 ? (screenWidth - w) / 2 : 0;
    const int y = (screenHeight - h) / 2 > 0 ? (screenHeight - h) / 2 : 0;
    host->hwnd = CreateWindowExW(0, kWindowClass, titleText.c_str(), style, x, y, w, h, nullptr,
                                 nullptr, GetModuleHandleW(nullptr), host);
    if (host->hwnd == nullptr) {
        mk_rt_set_last_error("cannot create the WebView2 host window");
        delete host;
        return nullptr;
    }
    applyIcon(host, host->iconPath);
    if (!host->hidden) {
        ShowWindow(host->hwnd, SW_SHOW);
        UpdateWindow(host->hwnd);
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    // Creates the controller of `target` on an environment that is ready.
    auto beginController = [](Host* target, ICoreWebView2Environment* environment) {
        auto* controllerHandler = new ControllerCompleted();
        controllerHandler->fn = [target](HRESULT controllerHr, ICoreWebView2Controller* controller) {
            if (FAILED(controllerHr) || controller == nullptr) {
                target->lastError = "WebView2 controller creation failed";
                return;
            }
            target->controller = controller;
            target->controller->AddRef();
            target->controller->get_CoreWebView2(&target->webview);
            if (target->webview == nullptr) {
                target->lastError = "WebView2 view is not available";
                return;
            }
            ICoreWebView2Settings* settings = nullptr;
            if (SUCCEEDED(target->webview->get_Settings(&settings)) && settings != nullptr) {
                settings->put_AreDevToolsEnabled(target->devtools ? TRUE : FALSE);
                settings->put_AreDefaultContextMenusEnabled(TRUE);
                settings->put_IsStatusBarEnabled(FALSE);
                settings->put_IsZoomControlEnabled(TRUE);
                settings->Release();
            }
            attachEvents(target);
            applyBounds(target);
            target->controller->put_IsVisible(TRUE);
            target->ready = true;
            if (!target->startScript.empty()) target->pendingScripts.push_back(target->startScript);
            if (!target->startUrl.empty()) target->pendingUrl = target->startUrl;
            flushPending(target);
        };
        environment->CreateCoreWebView2Controller(target->hwnd, controllerHandler);
        controllerHandler->Release();
    };
    ICoreWebView2Environment* existing = cachedEnvironment(host->profileDir);
    if (existing != nullptr) {
        beginController(host, existing);
    } else {
        auto* envHandler = new EnvCompleted();
        envHandler->fn = [host, beginController](HRESULT hr, ICoreWebView2Environment* environment) {
            if (FAILED(hr) || environment == nullptr) {
                host->lastError = "WebView2 environment creation failed";
                return;
            }
            rememberEnvironment(host->profileDir, environment);
            beginController(host, environment);
        };
        const HRESULT started = CreateCoreWebView2EnvironmentWithOptions(
            nullptr, host->profileDir.c_str(), nullptr, envHandler);
        envHandler->Release();
        if (FAILED(started)) {
            host->lastError = "WebView2 environment creation failed";
            mk_rt_set_last_error(host->lastError.c_str());
            destroyHost(host);
            return host;
        }
    }
    // Wait for the controller: the engine answers on this thread's message loop.
    const ULONGLONG begin = GetTickCount64();
    while (!host->ready && !host->closed && host->lastError.empty() &&
           GetTickCount64() - begin < 20000) {
        pumpMessages(5);
    }
    if (!host->ready) {
        if (host->lastError.empty()) host->lastError = "WebView2 did not answer in time";
        mk_rt_set_last_error(host->lastError.c_str());
    }
    return host;
}


int32_t mk_wv_valid(void* handle) {
    auto* host = static_cast<Host*>(handle);
    if (host == nullptr) return 0;
    return host->ready && !host->closed ? 1 : 0;
}

int32_t mk_wv_running(void* handle) {
    auto* host = static_cast<Host*>(handle);
    if (host == nullptr) return 0;
    return host->hwnd != nullptr && !host->closed ? 1 : 0;
}

// MKOD 1.0.7: hides or shows the window without destroying the controller -
// this is what "minimise to the tray" needs.
int32_t mk_wv_set_visible(void* handle, int32_t visible) {
    auto* host = static_cast<Host*>(handle);
    if (host == nullptr || host->hwnd == nullptr) return 0;
    if (visible != 0) {
        ShowWindow(host->hwnd, SW_SHOW);
        SetForegroundWindow(host->hwnd);
    } else {
        ShowWindow(host->hwnd, SW_HIDE);
    }
    return 1;
}

int32_t mk_wv_visible(void* handle) {
    auto* host = static_cast<Host*>(handle);
    if (host == nullptr || host->hwnd == nullptr) return 0;
    return IsWindowVisible(host->hwnd) ? 1 : 0;
}

// Pumps messages for up to `milliseconds`; returns the number of events queued.
int32_t mk_wv_pump(void* handle, int32_t milliseconds) {
    auto* host = static_cast<Host*>(handle);
    if (host == nullptr) return 0;
    const ULONGLONG begin = GetTickCount64();
    do {
        pumpMessages(milliseconds > 0 ? 5 : 0);
        if (!host->events.empty()) break;
        if (milliseconds <= 0) break;
    } while (GetTickCount64() - begin < static_cast<ULONGLONG>(milliseconds));
    return static_cast<int32_t>(host->events.size());
}

// Waits up to `milliseconds` for the window to be closed; 1 when it is closed.
int32_t mk_wv_wait(void* handle, int32_t milliseconds) {
    auto* host = static_cast<Host*>(handle);
    if (host == nullptr) return 1;
    const ULONGLONG begin = GetTickCount64();
    while (!host->closed) {
        pumpMessages(milliseconds > 0 ? 10 : 0);
        if (milliseconds <= 0) break;
        if (GetTickCount64() - begin >= static_cast<ULONGLONG>(milliseconds)) break;
    }
    return host->closed ? 1 : 0;
}

// Takes the next "message" event of the queue, skipping the other events (they
// stay in the queue for `mk_wv_next_event`). 1 when a message was returned.
int32_t mk_wv_take_message(void* handle, void* out) {
    auto* host = static_cast<Host*>(handle);
    if (host == nullptr) {
        if (out != nullptr) *static_cast<std::string*>(out) = "";
        return 0;
    }
    for (auto it = host->events.begin(); it != host->events.end(); ++it) {
        if (it->kind != "message") continue;
        const std::string text = it->text;
        host->events.erase(it);
        if (out != nullptr) *static_cast<std::string*>(out) = text;
        return 1;
    }
    if (out != nullptr) *static_cast<std::string*>(out) = "";
    return 0;
}

// Takes the next event; 1 when one was returned, 0 when the queue is empty.
int32_t mk_wv_next_event(void* handle, void* kindOut, void* textOut) {
    auto* host = static_cast<Host*>(handle);
    if (host == nullptr || host->events.empty()) {
        if (kindOut != nullptr) *static_cast<std::string*>(kindOut) = "";
        if (textOut != nullptr) *static_cast<std::string*>(textOut) = "";
        return 0;
    }
    const Event event = host->events.front();
    host->events.pop_front();
    if (kindOut != nullptr) *static_cast<std::string*>(kindOut) = event.kind;
    if (textOut != nullptr) *static_cast<std::string*>(textOut) = event.text;
    return 1;
}

int32_t mk_wv_navigate(void* handle, const char* url) {
    auto* host = static_cast<Host*>(handle);
    if (host == nullptr || url == nullptr) return 0;
    if (host->webview == nullptr) {
        host->pendingUrl = url;
        return 1;
    }
    const std::wstring wide = widen(url);
    return SUCCEEDED(host->webview->Navigate(wide.c_str())) ? 1 : 0;
}

int32_t mk_wv_set_html(void* handle, const char* html) {
    auto* host = static_cast<Host*>(handle);
    if (host == nullptr || html == nullptr) return 0;
    if (host->webview == nullptr) {
        host->pendingHtml = html;
        host->pendingHtmlSet = true;
        return 1;
    }
    const std::wstring wide = widen(html);
    return SUCCEEDED(host->webview->NavigateToString(wide.c_str())) ? 1 : 0;
}

// Adds a script that runs in every document before the page's own scripts.
int32_t mk_wv_add_script(void* handle, const char* script) {
    auto* host = static_cast<Host*>(handle);
    if (host == nullptr || script == nullptr) return 0;
    if (host->webview == nullptr) {
        host->pendingScripts.push_back(script);
        return 1;
    }
    const std::wstring wide = widen(script);
    auto* handler = new AddScriptCompletedHandler();
    handler->fn = [](HRESULT) {};
    const HRESULT hr = host->webview->AddScriptToExecuteOnDocumentCreated(wide.c_str(), handler);
    handler->Release();
    return SUCCEEDED(hr) ? 1 : 0;
}

// Runs a script in the page; the result arrives as a "script" event (JSON).
int32_t mk_wv_eval(void* handle, const char* script) {
    auto* host = static_cast<Host*>(handle);
    if (host == nullptr || script == nullptr || host->webview == nullptr) return 0;
    const std::wstring wide = widen(script);
    auto* handler = new ScriptCompletedHandler();
    handler->fn = [host](HRESULT hr, const wchar_t* json) {
        if (FAILED(hr)) {
            pushEvent(host, "script", "error");
            return;
        }
        pushEvent(host, "script", json != nullptr ? narrowAlloc(json) : std::string("null"));
    };
    const HRESULT result = host->webview->ExecuteScript(wide.c_str(), handler);
    handler->Release();
    return SUCCEEDED(result) ? 1 : 0;
}

// Sends a text message to the page (`chrome.webview` message event).
int32_t mk_wv_post(void* handle, const char* text) {
    auto* host = static_cast<Host*>(handle);
    if (host == nullptr || text == nullptr) return 0;
    if (host->webview == nullptr) {
        host->pendingMessages.push_back(text);
        return 1;
    }
    const std::wstring wide = widen(text);
    return SUCCEEDED(host->webview->PostWebMessageAsString(wide.c_str())) ? 1 : 0;
}


int32_t mk_wv_open_devtools(void* handle) {
    auto* host = static_cast<Host*>(handle);
    if (host == nullptr || host->webview == nullptr) return 0;
    return SUCCEEDED(host->webview->OpenDevToolsWindow()) ? 1 : 0;
}

int32_t mk_wv_set_devtools(void* handle, int32_t enabled) {
    auto* host = static_cast<Host*>(handle);
    if (host == nullptr) return 0;
    host->devtools = enabled != 0;
    if (host->webview == nullptr) return 1;
    ICoreWebView2Settings* settings = nullptr;
    if (FAILED(host->webview->get_Settings(&settings)) || settings == nullptr) return 0;
    const HRESULT hr = settings->put_AreDevToolsEnabled(host->devtools ? TRUE : FALSE);
    settings->Release();
    return SUCCEEDED(hr) ? 1 : 0;
}

int32_t mk_wv_set_title(void* handle, const char* title) {
    auto* host = static_cast<Host*>(handle);
    if (host == nullptr || host->hwnd == nullptr) return 0;
    SetWindowTextW(host->hwnd, widen(title != nullptr ? title : "").c_str());
    return 1;
}

int32_t mk_wv_set_icon(void* handle, const char* iconPath) {
    auto* host = static_cast<Host*>(handle);
    if (host == nullptr) return 0;
    host->iconPath = iconPath != nullptr ? widen(iconPath) : std::wstring();
    applyIcon(host, host->iconPath);
    return 1;
}

int32_t mk_wv_set_bounds(void* handle, int32_t x, int32_t y, int32_t width, int32_t height) {
    auto* host = static_cast<Host*>(handle);
    if (host == nullptr || host->hwnd == nullptr) return 0;
    MoveWindow(host->hwnd, x, y, width, height, TRUE);
    applyBounds(host);
    return 1;
}

int32_t mk_wv_reload(void* handle) {
    auto* host = static_cast<Host*>(handle);
    if (host == nullptr || host->webview == nullptr) return 0;
    return SUCCEEDED(host->webview->Reload()) ? 1 : 0;
}

int32_t mk_wv_last_error(void* handle, void* out) {
    auto* host = static_cast<Host*>(handle);
    const std::string text = host != nullptr ? host->lastError : std::string();
    if (out != nullptr) *static_cast<std::string*>(out) = text;
    return text.empty() ? 0 : 1;
}

// The title of the document the page set (`document.title`), as of the last
// "title" event.
int32_t mk_wv_document_title(void* handle, void* out) {
    auto* host = static_cast<Host*>(handle);
    const std::string text = host != nullptr ? host->currentTitle : std::string();
    if (out != nullptr) *static_cast<std::string*>(out) = text;
    return text.empty() ? 0 : 1;
}

int32_t mk_wv_title(void* handle, void* out) {
    auto* host = static_cast<Host*>(handle);
    std::string text;
    if (host != nullptr && host->hwnd != nullptr) {
        wchar_t buffer[512];
        const int length = GetWindowTextW(host->hwnd, buffer, 512);
        if (length > 0) text = narrow(std::wstring(buffer, static_cast<size_t>(length)));
    }
    if (out != nullptr) *static_cast<std::string*>(out) = text;
    return text.empty() ? 0 : 1;
}

int32_t mk_wv_url(void* handle, void* out) {
    auto* host = static_cast<Host*>(handle);
    std::string text;
    if (host != nullptr && host->webview != nullptr) {
        LPWSTR uri = nullptr;
        if (SUCCEEDED(host->webview->get_Source(&uri)) && uri != nullptr) {
            text = narrowAlloc(uri);
            CoTaskMemFree(uri);
        }
    } else if (host != nullptr) {
        text = host->currentUrl;
    }
    if (out != nullptr) *static_cast<std::string*>(out) = text;
    return text.empty() ? 0 : 1;
}

int32_t mk_wv_profile(void* handle, void* out) {
    auto* host = static_cast<Host*>(handle);
    const std::string text = host != nullptr ? narrow(host->profileDir) : std::string();
    if (out != nullptr) *static_cast<std::string*>(out) = text;
    return text.empty() ? 0 : 1;
}

// Closes the window and releases the engine; the handle stays valid until
// `mk_wv_free`.
void mk_wv_close(void* handle) {
    auto* host = static_cast<Host*>(handle);
    if (host == nullptr) return;
    destroyHost(host);
}

void mk_wv_free(void* handle) {
    auto* host = static_cast<Host*>(handle);
    if (host == nullptr) return;
    destroyHost(host);
    delete host;
}

}  // extern "C"

