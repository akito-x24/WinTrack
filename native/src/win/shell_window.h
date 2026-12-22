// Hidden UI-thread window that owns: the system tray icon (+ context menu), balloon/toast
// notifications, and a thread-safe "run this on the UI thread" mailbox.
#pragma once
#include <functional>
#include <memory>
#include <string>

#include "win_common.h"

namespace wintrack::win {

class ShellWindow {
public:
    struct Callbacks {  // all invoked on the UI thread
        std::function<void()> onOpen;    // left click on the tray icon / "Open WinTrack"
        std::function<void()> onPause;   // "Pause Tracking"
        std::function<void()> onResume;  // "Resume Tracking"
        std::function<void()> onExit;    // "Exit"
        std::function<void()> onSuspend;     // the PC is going to sleep: save the open session now
        std::function<void()> onSessionEnd;  // Windows is shutting down / logging off: save it now
    };

    static std::unique_ptr<ShellWindow> create(Callbacks callbacks);  // call on the UI thread
    ~ShellWindow();
    ShellWindow(const ShellWindow&) = delete;
    ShellWindow& operator=(const ShellWindow&) = delete;

    // ---- thread-safe, non-blocking (safe while holding the AppState mutex) -------------------
    bool postTask(std::function<void()> task);                         // run on the UI thread
    void notify(const std::string& title, const std::string& body);    // tray balloon -> Windows toast

    HWND hwnd() const;

private:
    ShellWindow();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace wintrack::win
