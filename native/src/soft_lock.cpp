#include "soft_lock.h"

#include "browser_pwa.h"  // pwa::urlEncode
#include "strutil.h"

namespace wintrack {

std::string buildSoftLockPath(const SoftLockRequest& r) {
    return "/index.html?softlock=1&appId=" + std::to_string(r.appId) + "&app=" + pwa::urlEncode(r.displayName) +
           "&process=" + pwa::urlEncode(r.processName) + "&currentUsage=" + std::to_string(r.currentUsageSeconds) +
           "&dailyLimit=" + std::to_string(r.dailyLimitSeconds);
}

CloseStrategy chooseCloseStrategy(const SoftLockRequest& t) {
    if (t.targetIsPwa) return CloseStrategy::CloseWindowOnly;
    const std::string name = toLowerAscii(t.processName);
    static const char* const kShared[] = {
        // browsers: one process hosts many windows/tabs
        "chrome.exe", "msedge.exe", "brave.exe", "firefox.exe", "opera.exe", "vivaldi.exe",
        // UWP hosts: one process hosts every Store app window
        "applicationframehost.exe", "runtimebroker.exe", "wwahost.exe"};
    for (const char* n : kShared)
        if (name == n) return CloseStrategy::CloseWindowOnly;
    return CloseStrategy::CloseWindowThenTerminate;
}

SoftLockCoordinator::SoftLockCoordinator(AppState& state, std::mutex& mutex, PostToUi post, OpenWindow openWindow)
    : state_(state), mutex_(mutex), post_(std::move(post)), openWindow_(std::move(openWindow)) {}

bool SoftLockCoordinator::open(const SoftLockRequest& request) {
    bool expected = false;
    if (!exists_.compare_exchange_strong(expected, true)) return false;

    {
        std::lock_guard<std::mutex> lock(targetMutex_);
        target_ = request;
    }

    bool posted = post_([this, request] {
        bool ok = false;
        try {
            ok = openWindow_(request);
        } catch (...) {
        }
        if (!ok) {
            exists_ = false;
            {
                std::lock_guard<std::mutex> lock(targetMutex_);
                target_.reset();
            }
            std::lock_guard<std::mutex> lock(mutex_);
            state_.clearSoftLockActive(request.appId);
        }
    });
    if (!posted) {
        exists_ = false;
        std::lock_guard<std::mutex> lock(targetMutex_);
        target_.reset();
        return false;
    }
    return true;
}

void SoftLockCoordinator::onWindowDestroyed() {
    exists_ = false;
    {
        std::lock_guard<std::mutex> lock(targetMutex_);
        target_.reset();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    state_.activeSoftLockAppIds.clear();
}

bool SoftLockCoordinator::closeTarget(const std::string& processName,
                                      const std::function<void(const SoftLockRequest&, CloseStrategy)>& doClose) {
    std::optional<SoftLockRequest> target;
    {
        std::lock_guard<std::mutex> lock(targetMutex_);
        if (!target_ || !equalsIgnoreCase(target_->processName, processName)) return false;
        target = target_;
    }
    if (doClose) doClose(*target, chooseCloseStrategy(*target));
    return true;
}

void applyTrayAction(TrayAction action, AppState& state, std::mutex& mutex,
                     const std::function<void()>& openMainWindow, const std::function<void()>& requestExit) {
    switch (action) {
        case TrayAction::Open:
            if (openMainWindow) openMainWindow();
            break;
        case TrayAction::Pause: {
            std::lock_guard<std::mutex> lock(mutex);
            state.paused = true;
            break;
        }
        case TrayAction::Resume: {
            std::lock_guard<std::mutex> lock(mutex);
            state.paused = false;
            break;
        }
        case TrayAction::Exit:
            if (requestExit) requestExit();
            break;
    }
}

}  // namespace wintrack
