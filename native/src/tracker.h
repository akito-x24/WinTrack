// Session / limit / reminder / soft-lock decision logic of the monitoring loop.
// `Tracker::tick` is a pure function of its inputs plus the AppState, so it can be unit
// tested without Windows. The thread that calls it lives in monitor_loop.h.
#pragma once
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>

#include "app_state.h"

namespace wintrack {

struct MonitorBounds { int x = 0, y = 0, width = 0, height = 0; };

struct ForegroundApp {
    std::string appName;
    std::string executablePath;  // real exe path, UWP AUMID, or wintrack-pwa:// identifier
    std::string windowTitle;
    std::string processName;     // host process image name (e.g. chrome.exe)
    std::optional<MonitorBounds> monitorBounds;
    uint64_t windowHandle = 0;   // HWND of the foreground window (0 when unknown)
    uint32_t processId = 0;      // owner process of that window
};

struct SoftLockRequest {
    int64_t appId = 0;
    std::string displayName;
    std::string processName;
    int64_t currentUsageSeconds = 0;
    int64_t dailyLimitSeconds = 0;
    std::optional<MonitorBounds> monitorBounds;
    // The window the limit was hit in, so "Close App" can close exactly that window instead of
    // every process with the same image name.
    uint64_t windowHandle = 0;
    uint32_t processId = 0;
    bool targetIsPwa = false;
};

// Services the tracker needs from the shell. IMPORTANT: the tracker calls these while
// holding the AppState mutex, so implementations MUST NOT block waiting on the UI thread
// (use PostMessage / queued dispatch, never SendMessage or a synchronous marshal), or a
// UI command that is waiting for the mutex would deadlock with the monitor thread.
struct IMonitorHost {
    virtual ~IMonitorHost() = default;
    virtual void showNotification(const std::string& title, const std::string& body) = 0;
    virtual bool softLockWindowExists() = 0;
    // Returns false if the window could not be created.
    virtual bool openSoftLockWindow(const SoftLockRequest& request) = 0;
};

struct TrackerClock {
    std::function<std::chrono::steady_clock::time_point()> steadyNow;
    std::function<std::string()> localDateTime;  // "%Y-%m-%dT%H:%M:%S"
    std::function<std::string()> localDate;      // "%Y-%m-%d"
    static TrackerClock system();
};

class Tracker {
public:
    Tracker(AppState& state, std::mutex& mutex, IMonitorHost& host,
            TrackerClock clock = TrackerClock::system());

    // One iteration of the loop body (after the sleep).
    //  paused / idleThresholdSecs: values read BEFORE the sleep, like the Rust loop.
    //  idleSecs: seconds since last input. foreground: result of get_foreground_app().
    void tick(bool paused, int64_t idleThresholdSecs, uint64_t idleSecs,
              std::optional<ForegroundApp> foreground);

    // Thread-safe (may be called from the UI thread on exit / suspend / shutdown): writes the open
    // session (if >= 1 s) to the database and clears it.
    void flushSession();

private:
    void flushImpl();   // caller holds tickMutex_
    void clearSession();
    void checkLimits(const ForegroundApp& app);

    AppState& state_;
    std::mutex& mutex_;
    IMonitorHost& host_;
    TrackerClock clock_;

    std::optional<ForegroundApp> currentApp_;
    std::optional<std::chrono::steady_clock::time_point> sessionStart_;
    std::optional<std::string> sessionStartStr_;

    // Serialises tick() and flushSession(). Lock order: tickMutex_ -> AppState mutex.
    std::mutex tickMutex_;
};

}  // namespace wintrack
