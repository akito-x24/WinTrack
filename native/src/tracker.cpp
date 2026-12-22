#include "tracker.h"

#include <ctime>

#include "browser_pwa.h"
#include "strutil.h"

namespace wintrack {

namespace {
const char* kSelfExe = "wintrack.exe";

std::string formatLocal(const char* fmt) {
    std::time_t t = std::time(nullptr);
    std::tm tmv{};
#ifdef _WIN32
    localtime_s(&tmv, &t);
#else
    localtime_r(&t, &tmv);
#endif
    char buf[32];
    std::strftime(buf, sizeof buf, fmt, &tmv);
    return buf;
}
}  // namespace

TrackerClock TrackerClock::system() {
    return TrackerClock{
        [] { return std::chrono::steady_clock::now(); },
        [] { return formatLocal("%Y-%m-%dT%H:%M:%S"); },
        [] { return formatLocal("%Y-%m-%d"); },
    };
}

Tracker::Tracker(AppState& state, std::mutex& mutex, IMonitorHost& host, TrackerClock clock)
    : state_(state), mutex_(mutex), host_(host), clock_(std::move(clock)) {}

void Tracker::clearSession() {
    currentApp_.reset();
    sessionStart_.reset();
    sessionStartStr_.reset();
}

void Tracker::flushSession() {
    std::lock_guard<std::mutex> guard(tickMutex_);
    flushImpl();
    clearSession();
    std::lock_guard<std::mutex> lock(mutex_);
    state_.currentApp.reset();
    state_.sessionStart.reset();
}

void Tracker::flushImpl() {
    if (!currentApp_ || !sessionStart_ || !sessionStartStr_) return;
    int64_t duration = std::chrono::duration_cast<std::chrono::seconds>(clock_.steadyNow() - *sessionStart_).count();
    if (duration < 1) return;  // NOTE: Rust returns here without clearing; the caller clears.

    std::string endStr = clock_.localDateTime();
    std::lock_guard<std::mutex> lock(mutex_);
    try {
        auto [appId, ignored] = state_.db.upsertApp(currentApp_->appName, currentApp_->executablePath);
        if (!ignored) {
            state_.db.insertSession(appId, currentApp_->windowTitle, *sessionStartStr_, endStr, duration, false);
        }
    } catch (...) {
        // Rust logs "Failed to upsert app" and continues.
    }
}

void Tracker::tick(bool paused, int64_t idleThresholdSecs, uint64_t idleSecs,
                   std::optional<ForegroundApp> foreground) {
    std::lock_guard<std::mutex> guard(tickMutex_);
    if (paused) {
        if (currentApp_) {
            flushImpl();
            clearSession();
        }
        return;
    }

    const bool isIdle = idleThresholdSecs == 0 ? false : idleSecs >= static_cast<uint64_t>(idleThresholdSecs);

    // Never track our own process.
    if (foreground && toLowerAscii(foreground->appName) == kSelfExe) foreground.reset();

    // Ignored apps are treated as "no foreground app".
    if (foreground) {
        bool ignored;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ignored = state_.db.isAppIgnored(foreground->executablePath);
        }
        if (ignored) foreground.reset();
    }

    bool shouldFlush = false;
    if (currentApp_ && foreground) shouldFlush = currentApp_->executablePath != foreground->executablePath || isIdle;
    else if (currentApp_ && !foreground) shouldFlush = true;

    if (shouldFlush) {
        flushImpl();
        clearSession();
    }

    if (!isIdle && foreground && !currentApp_) {
        sessionStart_ = clock_.steadyNow();
        sessionStartStr_ = clock_.localDateTime();
        currentApp_ = foreground;
    }

    if (!isIdle && currentApp_ && sessionStart_) checkLimits(*currentApp_);

    {
        std::lock_guard<std::mutex> lock(mutex_);
        state_.currentApp = currentApp_ ? std::optional<std::string>(currentApp_->appName) : std::nullopt;
        state_.sessionStart = sessionStartStr_;
        state_.isIdle = isIdle;
    }
}

void Tracker::checkLimits(const ForegroundApp& app) {
    std::lock_guard<std::mutex> lock(mutex_);
    Database& db = state_.db;

    int64_t appId;
    bool isIgnored;
    try {
        auto r = db.upsertApp(app.appName, app.executablePath);
        appId = r.first;
        isIgnored = r.second;
    } catch (...) {
        return;
    }
    if (isIgnored) return;

    std::optional<std::pair<int64_t, int64_t>> status;
    try {
        status = db.getAppLimitStatus(appId);
    } catch (...) {
        return;
    }
    if (!status) return;

    const int64_t currentSessionSeconds =
        std::chrono::duration_cast<std::chrono::seconds>(clock_.steadyNow() - *sessionStart_).count();
    const int64_t totalUsage = status->first + currentSessionSeconds;
    const std::string today = clock_.localDate();
    state_.retainSoftLockDay(today);

    const int64_t limitSeconds = status->second * 60;
    const int64_t effectiveLimitSeconds = limitSeconds + state_.softLockExtensionSeconds(appId, today);
    if (totalUsage < limitSeconds) return;

    std::string displayName = app.appName;
    try { displayName = db.getAppSoftLockDetails(appId).first; } catch (...) {}

    // Notifications honour settings.notification_enabled. When off, nothing is shown and nothing is
    // marked as sent, so turning it back on later the same day still delivers them. Soft lock is
    // unaffected by this setting.
    const bool notifyEnabled = db.isNotificationEnabled();
    bool sendLimit = false;
    try { sendLimit = db.shouldSendLimitNotification(appId, today); } catch (...) {}
    if (sendLimit && notifyEnabled) {
        host_.showNotification("Daily Limit Reached", displayName + " has reached its daily limit.");
        try { db.markLimitNotificationSent(appId, today); } catch (...) {}
        try { db.markReminderSent(appId, totalUsage); } catch (...) {}
    }

    int64_t reminderInterval = 0;
    try { reminderInterval = db.getAppReminderInterval(appId); } catch (...) {}
    bool sendReminder = false;
    if (reminderInterval > 0) {
        try { sendReminder = db.shouldSendReminder(appId, totalUsage, reminderInterval); } catch (...) {}
    }
    if (sendReminder && notifyEnabled) {
        host_.showNotification("Reminder", "You're still using " + displayName + " after exceeding its limit.");
        try { db.markReminderSent(appId, totalUsage); } catch (...) {}
    }

    bool softLockEnabled = false;
    try { softLockEnabled = db.isSoftLockEnabled(appId); } catch (...) {}
    if (totalUsage >= effectiveLimitSeconds && softLockEnabled && !state_.hasActiveSoftLock(appId) &&
        !host_.softLockWindowExists() && state_.markSoftLockActive(appId)) {
        SoftLockRequest req;
        req.appId = appId;
        req.displayName = displayName;
        req.processName = app.processName;
        req.currentUsageSeconds = totalUsage;
        req.dailyLimitSeconds = limitSeconds;
        req.monitorBounds = app.monitorBounds;
        req.windowHandle = app.windowHandle;
        req.processId = app.processId;
        req.targetIsPwa = pwa::isPwaIdentifier(app.executablePath);
        if (!host_.openSoftLockWindow(req)) {
            state_.clearSoftLockActive(appId);
        } else {
            try { db.resetSoftLockCounter(appId); } catch (...) {}
        }
    }
}

}  // namespace wintrack
