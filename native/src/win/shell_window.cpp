#include "shell_window.h"

#include <shellapi.h>

#include <cwchar>

namespace wintrack::win {

namespace {
constexpr UINT WM_APP_TRAY = WM_APP + 10;    // tray icon callback (lParam = mouse message)
constexpr UINT WM_APP_TASK = WM_APP + 11;    // lParam: std::function<void()>* (owned by receiver)
constexpr UINT WM_APP_NOTIFY = WM_APP + 12;  // lParam: NotifyPayload* (owned by receiver)
constexpr UINT WM_APP_ACTIVATE = WM_APP + 13;
constexpr UINT_PTR kRetryTimer = 1;
constexpr const wchar_t* kClassName = L"WinTrackShellWindow";
constexpr UINT kTrayId = 1;

enum MenuId : UINT { kMenuOpen = 1, kMenuPause = 2, kMenuResume = 3, kMenuExit = 4 };

struct NotifyPayload {
    std::wstring title, body;
};

void copyTruncated(wchar_t* dst, size_t capacity, const std::wstring& src) {
    size_t n = src.size() < capacity - 1 ? src.size() : capacity - 1;
    wmemcpy(dst, src.c_str(), n);
    dst[n] = L'\0';
}
}  // namespace

struct ShellWindow::Impl {
    Callbacks callbacks;
    HWND hwnd = nullptr;
    HICON icon = nullptr;
    UINT taskbarCreated = 0;
    bool iconAdded = false;
    int retries = 0;

    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT handle(UINT msg, WPARAM wp, LPARAM lp);

    NOTIFYICONDATAW baseData() const {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd;
        nid.uID = kTrayId;
        return nid;
    }
    bool addIcon();
    void removeIcon();
    void showMenu();
    void showBalloon(const std::wstring& title, const std::wstring& body);
};

bool ShellWindow::Impl::addIcon() {
    NOTIFYICONDATAW nid = baseData();
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_APP_TRAY;
    nid.hIcon = icon;
    copyTruncated(nid.szTip, ARRAYSIZE(nid.szTip), L"WinTrack");
    iconAdded = Shell_NotifyIconW(NIM_ADD, &nid) != FALSE;
    return iconAdded;
}

void ShellWindow::Impl::removeIcon() {
    if (!iconAdded) return;
    NOTIFYICONDATAW nid = baseData();
    Shell_NotifyIconW(NIM_DELETE, &nid);
    iconAdded = false;
}

void ShellWindow::Impl::showMenu() {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, kMenuOpen, L"Open WinTrack");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuPause, L"Pause Tracking");
    AppendMenuW(menu, MF_STRING, kMenuResume, L"Resume Tracking");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuExit, L"Exit");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);  // required, or the menu will not close when clicking elsewhere
    UINT cmd = static_cast<UINT>(TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
                                                pt.x, pt.y, 0, hwnd, nullptr));
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);

    switch (cmd) {
        case kMenuOpen: if (callbacks.onOpen) callbacks.onOpen(); break;
        case kMenuPause: if (callbacks.onPause) callbacks.onPause(); break;
        case kMenuResume: if (callbacks.onResume) callbacks.onResume(); break;
        case kMenuExit: if (callbacks.onExit) callbacks.onExit(); break;
        default: break;
    }
}

void ShellWindow::Impl::showBalloon(const std::wstring& title, const std::wstring& body) {
    if (!iconAdded && !addIcon()) return;
    NOTIFYICONDATAW nid = baseData();
    nid.uFlags = NIF_INFO;
    copyTruncated(nid.szInfoTitle, ARRAYSIZE(nid.szInfoTitle), title);  // max 63 chars
    copyTruncated(nid.szInfo, ARRAYSIZE(nid.szInfo), body);             // max 255 chars
    nid.dwInfoFlags = NIIF_USER | NIIF_LARGE_ICON;
    nid.hBalloonIcon = icon;
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

LRESULT CALLBACK ShellWindow::Impl::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Impl* self = nullptr;
    if (msg == WM_NCCREATE) {
        self = static_cast<Impl*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        self->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
    return self->handle(msg, wp, lp);
}

LRESULT ShellWindow::Impl::handle(UINT msg, WPARAM wp, LPARAM lp) {
    if (taskbarCreated != 0 && msg == taskbarCreated) {  // Explorer restarted / became ready
        iconAdded = false;
        addIcon();
        return 0;
    }
    switch (msg) {
        case WM_QUERYENDSESSION:
            return TRUE;  // never block shutdown/logoff
        case WM_ENDSESSION:
            if (wp && callbacks.onSessionEnd) callbacks.onSessionEnd();
            return 0;
        case WM_POWERBROADCAST:
            if (wp == PBT_APMSUSPEND && callbacks.onSuspend) callbacks.onSuspend();
            return TRUE;
        case WM_APP_ACTIVATE:
            if (callbacks.onOpen) callbacks.onOpen();
            return 0;
        case WM_APP_TRAY:
            if (lp == WM_LBUTTONUP) { if (callbacks.onOpen) callbacks.onOpen(); }
            else if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) showMenu();
            return 0;
        case WM_APP_TASK: {
            std::unique_ptr<std::function<void()>> task(reinterpret_cast<std::function<void()>*>(lp));
            if (*task) (*task)();
            return 0;
        }
        case WM_APP_NOTIFY: {
            std::unique_ptr<NotifyPayload> p(reinterpret_cast<NotifyPayload*>(lp));
            showBalloon(p->title, p->body);
            return 0;
        }
        case WM_TIMER:  // the shell may not be ready yet right after login: retry adding the icon
            if (wp == kRetryTimer) {
                if (iconAdded || addIcon() || ++retries >= 30) KillTimer(hwnd, kRetryTimer);
            }
            return 0;
        case WM_DESTROY:
            KillTimer(hwnd, kRetryTimer);
            removeIcon();
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

// ---------------------------------------------------------------------------------------------

ShellWindow::ShellWindow() : impl_(std::make_unique<Impl>()) {}

ShellWindow::~ShellWindow() {
    if (impl_ && impl_->hwnd && IsWindow(impl_->hwnd)) {
        SetWindowLongPtrW(impl_->hwnd, GWLP_USERDATA, 0);
        impl_->removeIcon();
        DestroyWindow(impl_->hwnd);
    }
}

std::unique_ptr<ShellWindow> ShellWindow::create(Callbacks callbacks) {
    static const bool registered = [] {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &ShellWindow::Impl::wndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = kClassName;
        return RegisterClassExW(&wc) != 0;
    }();
    if (!registered) return nullptr;

    std::unique_ptr<ShellWindow> w(new ShellWindow());
    Impl& d = *w->impl_;
    d.callbacks = std::move(callbacks);
    d.taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    HINSTANCE inst = GetModuleHandleW(nullptr);
    d.icon = static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                           GetSystemMetrics(SM_CYSMICON), LR_SHARED));  // app icon resource, if present
    if (!d.icon) d.icon = LoadIconW(nullptr, IDI_APPLICATION);

    // A real (never shown) top-level window, not HWND_MESSAGE: message-only windows do not receive
    // the broadcast "TaskbarCreated" message.
    HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, kClassName, L"WinTrack Shell", WS_POPUP, 0, 0, 0, 0, nullptr,
                                nullptr, inst, &d);
    if (!hwnd) return nullptr;
    if (!d.addIcon()) SetTimer(hwnd, kRetryTimer, 2000, nullptr);
    return w;
}

HWND ShellWindow::hwnd() const { return impl_->hwnd; }

bool ShellWindow::postTask(std::function<void()> task) {
    auto* p = new std::function<void()>(std::move(task));
    if (!impl_->hwnd || !PostMessageW(impl_->hwnd, WM_APP_TASK, 0, reinterpret_cast<LPARAM>(p))) {
        delete p;
        return false;
    }
    return true;
}

void ShellWindow::notify(const std::string& title, const std::string& body) {
    auto* p = new NotifyPayload{utf8ToWide(title), utf8ToWide(body)};
    if (!impl_->hwnd || !PostMessageW(impl_->hwnd, WM_APP_NOTIFY, 0, reinterpret_cast<LPARAM>(p))) delete p;
}

}  // namespace wintrack::win
