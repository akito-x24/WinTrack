// A top-level Win32 window hosting one WebView2 control that shows the React UI.
// WebView2 types are confined to host_window.cpp (pimpl), so this header is plain Win32/C++.
#pragma once
#include <functional>
#include <memory>
#include <string>

#include "win_common.h"

namespace wintrack::win {

struct HostConfig {
    bool dev = false;               // true: load http://localhost:1420 (vite dev server) + enable DevTools
    std::wstring distDir;           // folder with the built UI (index.html, assets/...)
    std::wstring userDataDir;       // WebView2 profile folder
};

struct HostWindowOptions {
    std::string label = "main";     // exposed to the UI as window.__WINTRACK__.windowLabel
    std::wstring title = L"WinTrack";
    int width = 1280, height = 820; // client area, in device-independent pixels at 96 DPI
    int minWidth = 960, minHeight = 640;
    bool center = true;
    bool visible = true;
    std::wstring pathAndQuery = L"/index.html";  // e.g. L"/index.html?softlock=1&appId=3"

    // Window style (defaults = normal resizable top-level window).
    bool decorations = true;        // false: borderless popup (soft-lock warning)
    bool resizable = true;
    bool topmost = false;           // always on top
    bool activate = true;           // bring to the foreground when shown
    // Exact outer rectangle in PHYSICAL pixels (e.g. a monitor's bounds). When set, width/height and
    // center are ignored.
    bool hasBounds = false;
    int boundsX = 0, boundsY = 0, boundsW = 0, boundsH = 0;
};

class HostWindow {
public:
    // Called on the UI thread for every message the page posts (raw UTF-8 JSON).
    using MessageHandler = std::function<void(HostWindow&, std::string rawJson)>;
    // Called on the UI thread when the window is closing. Return true to allow closing.
    using CloseHandler = std::function<bool(HostWindow&)>;
    // Called on the UI thread when the native window has been destroyed (whatever the reason,
    // including startup failures that bypass CloseHandler).
    using DestroyedHandler = std::function<void(HostWindow&)>;

    static std::unique_ptr<HostWindow> create(const HostConfig& config, const HostWindowOptions& options,
                                              MessageHandler onMessage, CloseHandler onClose = {},
                                              DestroyedHandler onDestroyed = {});
    ~HostWindow();
    HostWindow(const HostWindow&) = delete;
    HostWindow& operator=(const HostWindow&) = delete;

    HWND hwnd() const;
    const std::string& label() const;

    // ---- thread-safe -----------------------------------------------------------------------
    void postReply(std::string utf8Json);   // delivers to the page; never blocks
    void requestClose();                    // posts WM_CLOSE
    // Runs `fn` on the UI thread and waits for it (for modal dialogs). Do NOT call while
    // holding the AppState mutex.
    void runOnUiThreadSync(const std::function<void()>& fn);

    // ---- UI thread only ----------------------------------------------------------------------
    void show();
    void hide();

private:
    HostWindow();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace wintrack::win
