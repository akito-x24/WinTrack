// WebView2 host window. This is the ONLY file that uses the WebView2 SDK.
//
// Threading model: everything here runs on the UI thread except postReply(), requestClose() and
// runOnUiThreadSync(), which are safe to call from worker threads (they use window messages).
#include "host_window.h"

#include <WebView2.h>

#include <atomic>
#include <string>
#include <vector>

#include "shell_services.h"

namespace wintrack::win {

namespace {

constexpr UINT WM_APP_REPLY = WM_APP + 1;  // lParam: std::wstring* (owned by the receiver)
constexpr UINT WM_APP_RUN = WM_APP + 2;    // lParam: const std::function<void()>*
constexpr UINT WM_APP_FORCE_CLOSE = WM_APP + 3;  // destroy without consulting CloseHandler
constexpr const wchar_t* kClassName = L"WinTrackHostWindow";
constexpr const wchar_t* kVirtualHost = L"wintrack.app";
constexpr const wchar_t* kDevOrigin = L"http://localhost:1420";

// ---- minimal COM callback adapter (no WRL needed) ----------------------------------------------
// Wraps a std::function as an implementation of a WebView2 "...Handler" interface whose only
// method is Invoke(Args...). The returned object starts with refcount 1; callers Release() it
// after handing it to WebView2 (which AddRefs what it keeps).
template <typename Iface, typename... Args>
class ComCallback final : public Iface {
public:
    using Fn = std::function<HRESULT(Args...)>;
    explicit ComCallback(Fn fn) : fn_(std::move(fn)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(riid, __uuidof(Iface)) || IsEqualIID(riid, IID_IUnknown)) {
            *ppv = static_cast<Iface*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE Invoke(Args... args) override { return fn_(args...); }

private:
    ~ComCallback() = default;
    std::atomic<ULONG> ref_{1};
    Fn fn_;
};

template <typename Iface, typename... Args, typename F>
Iface* makeCallback(F&& f) {
    return new ComCallback<Iface, Args...>(std::function<HRESULT(Args...)>(std::forward<F>(f)));
}

bool startsWithW(const std::wstring& s, const std::wstring& prefix) {
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

// Only our own content may talk to the backend or be navigated to.
bool isAllowedUri(const HostConfig& cfg, const std::wstring& uri) {
    if (cfg.dev) return startsWithW(uri, kDevOrigin);
    return startsWithW(uri, std::wstring(L"https://") + kVirtualHost + L"/") ||
           startsWithW(uri, std::wstring(L"https://") + kVirtualHost + L"?") ||
           uri == std::wstring(L"https://") + kVirtualHost;
}

UINT dpiForWindow(HWND hwnd) {
    using Fn = UINT(WINAPI*)(HWND);
    static const Fn fn = reinterpret_cast<Fn>(reinterpret_cast<void*>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow")));
    if (fn) {
        UINT d = fn(hwnd);
        if (d) return d;
    }
    return 96;
}

}  // namespace

// ---------------------------------------------------------------------------------------------
struct HostWindow::Impl {
    HostConfig config;
    HostWindowOptions options;
    MessageHandler onMessage;
    CloseHandler onClose;
    DestroyedHandler onDestroyed;

    HostWindow* owner = nullptr;
    HWND hwnd = nullptr;
    DWORD uiThreadId = 0;

    ICoreWebView2Environment* env = nullptr;
    ICoreWebView2Controller* controller = nullptr;
    ICoreWebView2* webview = nullptr;

    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT handle(UINT msg, WPARAM wp, LPARAM lp);

    void startWebView();
    void onControllerReady(ICoreWebView2Controller* c);
    void resizeWebView();
    void teardown();
};

LRESULT CALLBACK HostWindow::Impl::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Impl* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<Impl*>(cs->lpCreateParams);
        self->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
    return self->handle(msg, wp, lp);
}

LRESULT HostWindow::Impl::handle(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_GETMINMAXINFO: {
            if (options.minWidth <= 0 && options.minHeight <= 0) return DefWindowProcW(hwnd, msg, wp, lp);
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
            UINT dpi = dpiForWindow(hwnd);
            RECT rc{0, 0, MulDiv(options.minWidth, dpi, 96), MulDiv(options.minHeight, dpi, 96)};
            AdjustWindowRectEx(&rc, static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE)), FALSE,
                               static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_EXSTYLE)));
            mmi->ptMinTrackSize.x = rc.right - rc.left;
            mmi->ptMinTrackSize.y = rc.bottom - rc.top;
            return 0;
        }
        case WM_SIZE:
            resizeWebView();
            return 0;
        case WM_SETFOCUS:
            if (controller) controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
            return 0;
        case WM_DPICHANGED: {
            const RECT* r = reinterpret_cast<const RECT*>(lp);
            SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_APP_REPLY: {
            std::unique_ptr<std::wstring> text(reinterpret_cast<std::wstring*>(lp));
            if (webview) webview->PostWebMessageAsString(text->c_str());
            return 0;
        }
        case WM_APP_RUN: {
            (*reinterpret_cast<const std::function<void()>*>(lp))();
            return 0;
        }
        case WM_CLOSE:
            if (onClose && !onClose(*owner)) return 0;  // handler vetoed (e.g. hide to tray)
            DestroyWindow(hwnd);
            return 0;
        case WM_APP_FORCE_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            teardown();
            if (onDestroyed) onDestroyed(*owner);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

void HostWindow::Impl::resizeWebView() {
    if (!controller) return;
    RECT rc;
    GetClientRect(hwnd, &rc);
    controller->put_Bounds(rc);
}

void HostWindow::Impl::teardown() {
    if (controller) controller->Close();
    if (webview) { webview->Release(); webview = nullptr; }
    if (controller) { controller->Release(); controller = nullptr; }
    if (env) { env->Release(); env = nullptr; }
}

void HostWindow::Impl::startWebView() {
    auto* envCb = makeCallback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler, HRESULT,
                               ICoreWebView2Environment*>(
        [this](HRESULT hr, ICoreWebView2Environment* e) -> HRESULT {
            if (FAILED(hr) || !e) {
                MessageBoxW(hwnd,
                            L"WinTrack could not start its user interface because the Microsoft Edge "
                            L"WebView2 Runtime is missing or failed to start.\n\n"
                            L"Install it from https://developer.microsoft.com/microsoft-edge/webview2/ "
                            L"and start WinTrack again.",
                            L"WinTrack", MB_OK | MB_ICONERROR);
                PostMessageW(hwnd, WM_APP_FORCE_CLOSE, 0, 0);
                return S_OK;
            }
            env = e;
            env->AddRef();

            auto* ctrlCb = makeCallback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, HRESULT,
                                        ICoreWebView2Controller*>(
                [this](HRESULT hr2, ICoreWebView2Controller* c) -> HRESULT {
                    if (FAILED(hr2) || !c) {
                        PostMessageW(hwnd, WM_APP_FORCE_CLOSE, 0, 0);
                        return S_OK;
                    }
                    onControllerReady(c);
                    return S_OK;
                });
            env->CreateCoreWebView2Controller(hwnd, ctrlCb);
            ctrlCb->Release();
            return S_OK;
        });

    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(nullptr, config.userDataDir.c_str(), nullptr, envCb);
    envCb->Release();
    if (FAILED(hr)) {
        MessageBoxW(hwnd,
                    L"WinTrack could not start the Microsoft Edge WebView2 Runtime.\n\n"
                    L"Install it from https://developer.microsoft.com/microsoft-edge/webview2/ "
                    L"and start WinTrack again.",
                    L"WinTrack", MB_OK | MB_ICONERROR);
        PostMessageW(hwnd, WM_APP_FORCE_CLOSE, 0, 0);
    }
}

void HostWindow::Impl::onControllerReady(ICoreWebView2Controller* c) {
    controller = c;
    controller->AddRef();
    controller->get_CoreWebView2(&webview);  // adds a reference for us
    if (!webview) {
        PostMessageW(hwnd, WM_APP_FORCE_CLOSE, 0, 0);
        return;
    }

    ICoreWebView2Settings* settings = nullptr;
    if (SUCCEEDED(webview->get_Settings(&settings)) && settings) {
        settings->put_IsScriptEnabled(TRUE);
        settings->put_IsWebMessageEnabled(TRUE);
        settings->put_AreDefaultContextMenusEnabled(config.dev ? TRUE : FALSE);
        settings->put_AreDevToolsEnabled(config.dev ? TRUE : FALSE);
        settings->put_IsStatusBarEnabled(FALSE);
        settings->put_IsZoomControlEnabled(FALSE);
        settings->Release();
    }
    resizeWebView();
    controller->put_IsVisible(TRUE);

    // Messages from the page -> backend. Only our own origin is accepted.
    EventRegistrationToken token{};
    auto* msgCb = makeCallback<ICoreWebView2WebMessageReceivedEventHandler, ICoreWebView2*,
                               ICoreWebView2WebMessageReceivedEventArgs*>(
        [this](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
            LPWSTR source = nullptr;
            if (FAILED(args->get_Source(&source)) || !source) return S_OK;
            bool ok = isAllowedUri(config, source);
            CoTaskMemFree(source);
            if (!ok) return S_OK;

            LPWSTR raw = nullptr;
            if (FAILED(args->TryGetWebMessageAsString(&raw)) || !raw) return S_OK;  // not a string message
            std::string utf8 = wideToUtf8(raw, static_cast<int>(wcslen(raw)));
            CoTaskMemFree(raw);
            if (onMessage) onMessage(*owner, std::move(utf8));
            return S_OK;
        });
    webview->add_WebMessageReceived(msgCb, &token);
    msgCb->Release();

    // Never navigate away from the app, never open extra windows.
    auto* navCb = makeCallback<ICoreWebView2NavigationStartingEventHandler, ICoreWebView2*,
                               ICoreWebView2NavigationStartingEventArgs*>(
        [this](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
            LPWSTR uri = nullptr;
            if (SUCCEEDED(args->get_Uri(&uri)) && uri) {
                if (!isAllowedUri(config, uri)) args->put_Cancel(TRUE);
                CoTaskMemFree(uri);
            }
            return S_OK;
        });
    webview->add_NavigationStarting(navCb, &token);
    navCb->Release();

    auto* newWinCb = makeCallback<ICoreWebView2NewWindowRequestedEventHandler, ICoreWebView2*,
                                  ICoreWebView2NewWindowRequestedEventArgs*>(
        [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
            args->put_Handled(TRUE);
            return S_OK;
        });
    webview->add_NewWindowRequested(newWinCb, &token);
    newWinCb->Release();

    // Serve the built UI from disk on a virtual https origin (production only).
    if (!config.dev) {
        ICoreWebView2_3* wv3 = nullptr;
        if (SUCCEEDED(webview->QueryInterface(__uuidof(ICoreWebView2_3), reinterpret_cast<void**>(&wv3))) && wv3) {
            wv3->SetVirtualHostNameToFolderMapping(kVirtualHost, config.distDir.c_str(),
                                                   COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);
            wv3->Release();
        }
    }

    // Tell the page which window it lives in BEFORE any page script runs, then navigate.
    std::wstring script = L"window.__WINTRACK__ = { windowLabel: \"" + utf8ToWide(options.label) + L"\" };";
    auto* scriptCb = makeCallback<ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler, HRESULT, PCWSTR>(
        [this](HRESULT, PCWSTR) -> HRESULT {
            std::wstring url = (config.dev ? std::wstring(kDevOrigin) : std::wstring(L"https://") + kVirtualHost) +
                               options.pathAndQuery;
            webview->Navigate(url.c_str());
            return S_OK;
        });
    webview->AddScriptToExecuteOnDocumentCreated(script.c_str(), scriptCb);
    scriptCb->Release();
}

// ---------------------------------------------------------------------------------------------

HostWindow::HostWindow() : impl_(std::make_unique<Impl>()) { impl_->owner = this; }

HostWindow::~HostWindow() {
    if (impl_ && impl_->hwnd && IsWindow(impl_->hwnd)) {
        SetWindowLongPtrW(impl_->hwnd, GWLP_USERDATA, 0);  // no more callbacks into a dying object
        DestroyWindow(impl_->hwnd);
    }
    if (impl_) impl_->teardown();
}

std::unique_ptr<HostWindow> HostWindow::create(const HostConfig& config, const HostWindowOptions& options,
                                               MessageHandler onMessage, CloseHandler onClose,
                                               DestroyedHandler onDestroyed) {
    static const bool registered = [] {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &HostWindow::Impl::wndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = CreateSolidBrush(RGB(0x0d, 0x0f, 0x14));  // matches the UI background while loading
        wc.lpszClassName = kClassName;
        wc.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));  // app icon resource, if any
        if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        wc.hIconSm = wc.hIcon;
        return RegisterClassExW(&wc) != 0;
    }();
    if (!registered) return nullptr;

    std::unique_ptr<HostWindow> w(new HostWindow());
    Impl& d = *w->impl_;
    d.config = config;
    d.options = options;
    d.onMessage = std::move(onMessage);
    d.onClose = std::move(onClose);
    d.onDestroyed = std::move(onDestroyed);
    d.uiThreadId = GetCurrentThreadId();

    DWORD style = WS_OVERLAPPEDWINDOW;
    if (!options.decorations) style = WS_POPUP;
    else if (!options.resizable) style &= ~static_cast<DWORD>(WS_THICKFRAME | WS_MAXIMIZEBOX);
    const DWORD exStyle = options.topmost ? WS_EX_TOPMOST : 0;
    HWND hwnd = CreateWindowExW(exStyle, kClassName, options.title.c_str(), style, CW_USEDEFAULT, CW_USEDEFAULT,
                                CW_USEDEFAULT, CW_USEDEFAULT, nullptr, nullptr, GetModuleHandleW(nullptr), &d);
    if (!hwnd) return nullptr;

    const HWND insertAfter = options.topmost ? HWND_TOPMOST : nullptr;
    const UINT zFlag = options.topmost ? 0 : SWP_NOZORDER;
    if (options.hasBounds) {
        // Exact rectangle (e.g. cover a whole monitor).
        SetWindowPos(hwnd, insertAfter, options.boundsX, options.boundsY, options.boundsW, options.boundsH,
                     zFlag | SWP_NOACTIVATE);
    } else {
        // Size the CLIENT area to the requested size at the window's DPI, then centre on the work area.
        UINT dpi = dpiForWindow(hwnd);
        RECT rc{0, 0, MulDiv(options.width, dpi, 96), MulDiv(options.height, dpi, 96)};
        AdjustWindowRectEx(&rc, style, FALSE, exStyle);
        int winW = rc.right - rc.left, winH = rc.bottom - rc.top;
        int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
        if (options.center) {
            POINT cursor{};
            GetCursorPos(&cursor);
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            if (GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST), &mi)) {
                x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - winW) / 2;
                y = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - winH) / 2;
            }
        }
        SetWindowPos(hwnd, insertAfter, x == CW_USEDEFAULT ? 0 : x, y == CW_USEDEFAULT ? 0 : y, winW, winH,
                     zFlag | SWP_NOACTIVATE | (x == CW_USEDEFAULT ? SWP_NOMOVE : 0));
    }

    d.startWebView();
    if (options.visible) {
        ShowWindow(hwnd, SW_SHOWNORMAL);
        if (options.activate) {
            BringWindowToTop(hwnd);
            SetForegroundWindow(hwnd);  // may be refused by Windows; topmost still keeps it in front
        }
    }
    return w;
}

HWND HostWindow::hwnd() const { return impl_->hwnd; }
const std::string& HostWindow::label() const { return impl_->options.label; }

void HostWindow::postReply(std::string utf8Json) {
    auto* text = new std::wstring(utf8ToWide(utf8Json));
    if (!impl_->hwnd || !PostMessageW(impl_->hwnd, WM_APP_REPLY, 0, reinterpret_cast<LPARAM>(text))) delete text;
}

void HostWindow::requestClose() {
    if (impl_->hwnd) PostMessageW(impl_->hwnd, WM_CLOSE, 0, 0);
}

void HostWindow::runOnUiThreadSync(const std::function<void()>& fn) {
    if (GetCurrentThreadId() == impl_->uiThreadId) {
        fn();
        return;
    }
    if (impl_->hwnd) SendMessageW(impl_->hwnd, WM_APP_RUN, 0, reinterpret_cast<LPARAM>(&fn));
}

void HostWindow::show() {
    if (!impl_->hwnd) return;
    if (IsIconic(impl_->hwnd)) ShowWindow(impl_->hwnd, SW_RESTORE);
    else ShowWindow(impl_->hwnd, SW_SHOW);
    SetForegroundWindow(impl_->hwnd);
}

void HostWindow::hide() {
    if (impl_->hwnd) ShowWindow(impl_->hwnd, SW_HIDE);
}

}  // namespace wintrack::win
