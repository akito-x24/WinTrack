// Soft-lock window lifecycle + tray actions (portable logic, no Win32).
// The Win32 pieces (creating the window, the tray icon) call into this.
#pragma once
#include <atomic>
#include <functional>
#include <mutex>
#include <string>

#include "app_state.h"
#include "tracker.h"

namespace wintrack {

// "/index.html?softlock=1&appId=3&app=<enc>&process=<enc>&currentUsage=900&dailyLimit=900"
// Same parameters the React SoftLockPage reads (percent-encoding like the Rust urlencoding crate).
std::string buildSoftLockPath(const SoftLockRequest& request);

// How "Close App" ends the application whose limit was hit.
//  * CloseWindowOnly: ask only that window to close (WM_CLOSE) and never terminate a process. Used for
//    browser PWAs and browsers (the process hosts other windows/tabs) and for UWP host processes
//    (ApplicationFrameHost etc. host every Store app).
//  * CloseWindowThenTerminate: ask the window to close; if the app is still there after a short grace
//    period, terminate THAT process only (never "every process with this image name").
enum class CloseStrategy { CloseWindowOnly, CloseWindowThenTerminate };
CloseStrategy chooseCloseStrategy(const SoftLockRequest& target);

// Owns the "is a soft-lock window open?" state shared between the monitor thread and the UI thread.
//
// Threading rules (they prevent a UI <-> monitor deadlock):
//  * open() is called by the Tracker WHILE IT HOLDS the AppState mutex. It never locks the mutex and
//    never waits on the UI thread: it only flips an atomic flag and posts a task.
//  * The posted task and onWindowDestroyed() run on the UI thread and may lock the mutex.
class SoftLockCoordinator {
public:
    using PostToUi = std::function<bool(std::function<void()>)>;       // false = could not post
    using OpenWindow = std::function<bool(const SoftLockRequest&)>;    // runs on the UI thread

    SoftLockCoordinator(AppState& state, std::mutex& mutex, PostToUi post, OpenWindow openWindow);

    bool exists() const { return exists_.load(); }
    // Returns false if a soft-lock window already exists/is pending or the task could not be posted.
    bool open(const SoftLockRequest& request);
    // UI thread, when the soft-lock window is destroyed. Clears every active soft-lock flag
    // (same as the original CloseRequested/Destroyed handlers).
    void onWindowDestroyed();

    // "Close App": if `processName` is the process of the window the current soft lock was triggered
    // for, calls doClose(target, strategy) for that window ONLY. Returns false (and does nothing)
    // when there is no active soft lock or the name does not match. Never kills by image name.
    // Safe from any thread; doClose runs without any lock held.
    bool closeTarget(const std::string& processName,
                     const std::function<void(const SoftLockRequest&, CloseStrategy)>& doClose);

private:
    AppState& state_;
    std::mutex& mutex_;
    PostToUi post_;
    OpenWindow openWindow_;
    std::atomic<bool> exists_{false};

    std::mutex targetMutex_;  // leaf lock (never held while taking another lock)
    std::optional<SoftLockRequest> target_;
};

enum class TrayAction { Open, Pause, Resume, Exit };

// Port of tray::handle_tray_event. Pause/Resume only flip the flag (the monitor loop reacts on its
// next tick, exactly like the Rust build). Runs on the UI thread.
void applyTrayAction(TrayAction action, AppState& state, std::mutex& mutex,
                     const std::function<void()>& openMainWindow, const std::function<void()>& requestExit);

}  // namespace wintrack
