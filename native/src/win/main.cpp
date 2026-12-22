// WinTrack entry point: tracker + monitor thread + command router + WebView2 windows + tray.
//
// Behaviour (matches the original WinTrack v2.4.0):
//  * The window is hidden at startup when settings.start_minimized is true (the default). The
//    `--hidden` flag that autostart passes is accepted but NOT used: the original never read it either.
//  * Closing the main window hides it to the tray; "Exit" in the tray menu really quits.
//  * Tray: left-click opens; menu = Open WinTrack / Pause Tracking / Resume Tracking / Exit.
//  * Limit + reminder notifications are shown as Windows toast notifications (tray balloon API).
//  * Soft lock: borderless, always-on-top window covering the monitor the app was running on.
//
// Command line (all optional):
//   --dev              load the Vite dev server (http://localhost:1420) and enable DevTools
//   --db <path>        use another database file (handy for testing against a COPY of your data)
//   --dist <dir>       folder containing the built UI (default: <exe dir>\dist)
#include "win_common.h"

#include <shellapi.h>

#include <atomic>
#include <memory>
#include <string>

#include "app_state.h"
#include "commands.h"
#include "foreground.h"
#include "host_window.h"
#include "ipc.h"
#include "monitor_loop.h"
#include "shell_services.h"
#include "shell_window.h"
#include "soft_lock.h"
#include "tracker.h"
#include "win_hooks.h"

using namespace wintrack;
using namespace wintrack::win;

namespace {

struct Args {
    bool dev = false;
    std::optional<std::string> db;
    std::optional<std::wstring> dist;
};

Args parseArgs() {
    Args a;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return a;
    for (int i = 1; i < argc; ++i) {
        std::wstring s = argv[i];
        if (s == L"--dev") {
            a.dev = true;
        } else if (s == L"--db" && i + 1 < argc) {
            ++i;
            a.db = wideToUtf8(argv[i], static_cast<int>(wcslen(argv[i])));
        } else if (s == L"--dist" && i + 1 < argc) {
            ++i;
            a.dist = std::wstring(argv[i]);
        }
        // "--hidden" and anything else: ignored (see header comment)
    }
    LocalFree(argv);
    return a;
}

void enablePerMonitorDpi() {
    using Fn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
    auto fn = reinterpret_cast<Fn>(reinterpret_cast<void*>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext")));
    if (fn) fn(reinterpret_cast<DPI_AWARENESS_CONTEXT>(-4) /* PER_MONITOR_AWARE_V2 */);
}

void fatal(const std::wstring& message) {
    MessageBoxW(nullptr, message.c_str(), L"WinTrack", MB_OK | MB_ICONERROR);
}

// One open window + the dispatcher that answers its messages. Shared with in-flight worker jobs so
// a window that closes while a reply is pending cannot be freed underneath them.
struct WindowContext {
    std::unique_ptr<HostWindow> window;
    std::unique_ptr<IpcDispatcher> dispatcher;
};

class App : public IMonitorHost {
public:
    int run();

    // ---- IMonitorHost: called by the Tracker on the monitor thread WITH the AppState mutex held,
    // so they only post messages / flip flags and never wait for the UI thread. -------------------
    void showNotification(const std::string& title, const std::string& body) override {
        if (shell_) shell_->notify(title, body);
    }
    bool softLockWindowExists() override { return softLock_ && softLock_->exists(); }
    bool openSoftLockWindow(const SoftLockRequest& request) override {
        return softLock_ && softLock_->open(request);
    }

private:
    std::shared_ptr<WindowContext> makeWindow(const HostWindowOptions& options, HostWindow::CloseHandler onClose,
                                              HostWindow::DestroyedHandler onDestroyed);
    json nativeCommand(WindowContext& ctx, const std::string& cmd, const json& args);
    bool openSoftLockUi(const SoftLockRequest& request);  // UI thread
    void requestExit();

    Args args_;
    HostConfig config_;
    std::unique_ptr<AppState> state_;
    std::mutex mutex_;
    std::atomic<bool> quitting_{false};

    std::unique_ptr<ShellWindow> shell_;
    std::unique_ptr<SoftLockCoordinator> softLock_;
    std::unique_ptr<CommandRouter> router_;
    std::unique_ptr<WorkQueue> queue_;
    std::unique_ptr<Tracker> tracker_;
    std::shared_ptr<WindowContext> mainCtx_;
    std::shared_ptr<WindowContext> softLockCtx_;  // UI thread only
};

std::shared_ptr<WindowContext> App::makeWindow(const HostWindowOptions& options, HostWindow::CloseHandler onClose,
                                               HostWindow::DestroyedHandler onDestroyed) {
    auto ctx = std::make_shared<WindowContext>();
    std::weak_ptr<WindowContext> weak = ctx;  // weak: the dispatcher lives inside ctx

    ctx->dispatcher = std::make_unique<IpcDispatcher>(*router_, [this, weak](const std::string& cmd, const json& a) {
        auto c = weak.lock();
        if (!c || !c->window) throw CommandError("Window is closed");
        return nativeCommand(*c, cmd, a);
    });

    ctx->window = HostWindow::create(
        config_, options,
        [this, weak](HostWindow&, std::string raw) {
            auto c = weak.lock();
            if (!c) return;
            // Keep the UI thread free: execute on the worker, answer with a posted message.
            queue_->post([c, raw = std::move(raw)] {
                std::string reply = c->dispatcher->process(raw);
                if (!reply.empty() && c->window) c->window->postReply(std::move(reply));
            });
        },
        std::move(onClose), std::move(onDestroyed));
    if (!ctx->window) return nullptr;
    return ctx;
}

json App::nativeCommand(WindowContext& ctx, const std::string& cmd, const json& a) {
    auto str = [&](const char* key, const char* fallback) -> std::string {
        auto it = a.find(key);
        return (it != a.end() && it->is_string()) ? it->get<std::string>() : std::string(fallback);
    };

    if (cmd == "native_close_window") {
        ctx.window->requestClose();
        return nullptr;
    }
    if (cmd == "native_set_autostart") {
        auto it = a.find("enabled");
        if (it == a.end() || !it->is_boolean())
            throw CommandError("invalid args `enabled` for command `native_set_autostart`: expected a boolean");
        setAutostart(it->get<bool>());
        return nullptr;
    }
    if (cmd == "native_notify") {
        auto title = a.find("title"), body = a.find("body");
        if (title == a.end() || !title->is_string())
            throw CommandError("invalid args `title` for command `native_notify`: expected a string");
        shell_->notify(title->get<std::string>(), body != a.end() && body->is_string() ? body->get<std::string>() : "");
        return nullptr;
    }
    if (cmd == "native_pick_save_path") {
        std::string format = str("format", "csv");
        std::optional<std::string> path;
        ctx.window->runOnUiThreadSync([&] { path = pickSavePath(ctx.window->hwnd(), format); });
        return path ? json(*path) : json(nullptr);
    }
    if (cmd == "native_pick_folder") {
        std::string title = str("title", "");
        std::optional<std::string> path;
        ctx.window->runOnUiThreadSync([&] { path = pickFolder(ctx.window->hwnd(), title); });
        return path ? json(*path) : json(nullptr);
    }
    throw CommandError("Command " + cmd + " not found");
}

bool App::openSoftLockUi(const SoftLockRequest& request) {
    HostWindowOptions o;
    o.label = "soft-lock";
    o.title = L"WinTrack Soft Lock";
    o.decorations = false;
    o.resizable = false;
    o.topmost = true;
    o.minWidth = o.minHeight = 0;
    o.pathAndQuery = utf8ToWide(buildSoftLockPath(request));

    // Cover the monitor the app was running on (fallback: the primary monitor), like a fullscreen
    // window positioned at the monitor bounds.
    RECT r{0, 0, 0, 0};
    if (request.monitorBounds && request.monitorBounds->width > 0 && request.monitorBounds->height > 0) {
        r.left = request.monitorBounds->x;
        r.top = request.monitorBounds->y;
        r.right = r.left + request.monitorBounds->width;
        r.bottom = r.top + request.monitorBounds->height;
    } else {
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi)) r = mi.rcMonitor;
    }
    if (r.right > r.left && r.bottom > r.top) {
        o.hasBounds = true;
        o.boundsX = r.left;
        o.boundsY = r.top;
        o.boundsW = r.right - r.left;
        o.boundsH = r.bottom - r.top;
    }

    auto ctx = makeWindow(
        o, /*onClose=*/{},
        [this](HostWindow&) {
            // Window gone (button, Alt+F4, anything): release the "soft lock active" flags, then free
            // the context once this window procedure has unwound.
            softLock_->onWindowDestroyed();
            shell_->postTask([this] { softLockCtx_.reset(); });
        });
    if (!ctx) return false;
    softLockCtx_ = ctx;
    return true;
}

void App::requestExit() {
    quitting_ = true;
    if (mainCtx_ && mainCtx_->window) mainCtx_->window->requestClose();
    else PostQuitMessage(0);
}

int App::run() {
    enablePerMonitorDpi();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    args_ = parseArgs();

    config_.dev = args_.dev;
    config_.distDir = args_.dist.value_or(currentExeDirectory() + L"\\dist");
    config_.userDataDir = localAppDataDir() + L"\\WinTrack\\WebView2";

    if (!config_.dev && GetFileAttributesW((config_.distDir + L"\\index.html").c_str()) == INVALID_FILE_ATTRIBUTES) {
        fatal(L"The WinTrack user interface files were not found:\n\n" + config_.distDir +
              L"\\index.html\n\nBuild the frontend (npm run build) and copy the 'dist' folder next to WinTrack.exe.");
        return 1;
    }

    try {
        state_ = std::make_unique<AppState>(args_.db.value_or(defaultDbPath()), makeWindowsHooks());
    } catch (const std::exception& e) {
        fatal(L"WinTrack could not open its database:\n\n" + utf8ToWide(e.what()));
        return 1;
    }

    // Tray + UI-thread mailbox.
    ShellWindow::Callbacks cb;
    cb.onOpen = [this] { if (mainCtx_ && mainCtx_->window) mainCtx_->window->show(); };
    cb.onPause = [this] { applyTrayAction(TrayAction::Pause, *state_, mutex_, nullptr, nullptr); };
    cb.onResume = [this] { applyTrayAction(TrayAction::Resume, *state_, mutex_, nullptr, nullptr); };
    cb.onExit = [this] { requestExit(); };
    // Save the open session when the PC sleeps or Windows shuts down / logs off (previously lost).
    cb.onSuspend = [this] { if (tracker_) tracker_->flushSession(); };
    cb.onSessionEnd = [this] { if (tracker_) tracker_->flushSession(); };
    shell_ = ShellWindow::create(std::move(cb));
    if (!shell_) {
        fatal(L"WinTrack could not create its tray window.");
        return 1;
    }

    softLock_ = std::make_unique<SoftLockCoordinator>(
        *state_, mutex_, [this](std::function<void()> task) { return shell_->postTask(std::move(task)); },
        [this](const SoftLockRequest& r) { return openSoftLockUi(r); });

    CommandServices services;
    // "Close App" closes only the window the soft lock was triggered for (never every process with
    // the same image name). If no soft lock matches the name, nothing is closed.
    services.closeProcess = [this](const std::string& name) {
        softLock_->closeTarget(name, [](const SoftLockRequest& t, CloseStrategy s) {
            closeWindowTargeted(t.windowHandle, t.processId, s == CloseStrategy::CloseWindowThenTerminate);
        });
    };
    router_ = std::make_unique<CommandRouter>(*state_, mutex_, services);
    queue_ = std::make_unique<WorkQueue>();

    tracker_ = std::make_unique<Tracker>(*state_, mutex_, *this);
    MonitorLoop monitor(*state_, mutex_, *tracker_, MonitorProviders{getForegroundApp, getIdleSeconds});

    // Start hidden when "start_minimized" is on (default). Read BEFORE the window exists: no flash.
    bool startMinimized = false;
    try {
        std::lock_guard<std::mutex> lock(mutex_);
        startMinimized = state_->db.getSettings().value("start_minimized", false);
    } catch (...) {
    }

    HostWindowOptions mainOptions;  // label "main", 1280x820, min 960x640, centred (as in the original config)
    mainOptions.visible = !startMinimized;
    mainCtx_ = makeWindow(
        mainOptions,
        [this](HostWindow& w) {
            if (quitting_) return true;  // real exit requested from the tray
            w.hide();                    // normal close button: keep running in the tray
            return false;
        },
        [](HostWindow&) { PostQuitMessage(0); });
    if (!mainCtx_) {
        fatal(L"WinTrack could not create its window.");
        return 1;
    }

    monitor.start();

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    // Shutdown order: stop producing work, drain the worker (its jobs post replies to windows that
    // must still exist), then release windows, then the tray/mailbox window.
    // The session that is still open is saved before exiting.
    monitor.stop();
    tracker_->flushSession();
    queue_.reset();
    softLockCtx_.reset();
    mainCtx_.reset();
    softLock_.reset();
    shell_.reset();
    tracker_.reset();
    CoUninitialize();
    return 0;
}

}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    HANDLE mutex = CreateMutexW(
        nullptr,
        TRUE,
        L"Local\\WinTrack.SingleInstance.A2D5B8C1-7E34-4F91"
    );

    if (!mutex) {
        MessageBoxW(
            nullptr,
            L"WinTrack could not check whether another instance is running.",
            L"WinTrack",
            MB_OK | MB_ICONERROR
        );
        return 1;
    }

    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existingWindow = nullptr;

        // Give the first instance time to create its shell window.
        for (int i = 0; i < 30 && !existingWindow; ++i) {
            existingWindow = FindWindowW(
                L"WinTrackShellWindow",
                L"WinTrack Shell"
            );

            if (!existingWindow) Sleep(100);
        }

        if (existingWindow) {
            PostMessageW(existingWindow, WM_APP + 13, 0, 0);
        }

        CloseHandle(mutex);
        return 0;
    }

    App app;
    int result = app.run();

    CloseHandle(mutex);
    return result;
}
