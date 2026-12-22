// Background thread that drives Tracker::tick. Windows-specific inputs are injected.
#pragma once
#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>

#include "tracker.h"

namespace wintrack {

struct MonitorProviders {
    std::function<std::optional<ForegroundApp>()> foreground;  // get_foreground_app()
    std::function<uint64_t()> idleSeconds;                     // get_idle_seconds()
};

class MonitorLoop {
public:
    MonitorLoop(AppState& state, std::mutex& mutex, Tracker& tracker, MonitorProviders providers);
    ~MonitorLoop();
    void start();
    void stop();  // does NOT flush the open session (parity with Rust; see audit)

private:
    void run();

    AppState& state_;
    std::mutex& mutex_;
    Tracker& tracker_;
    MonitorProviders providers_;

    std::thread thread_;
    std::mutex stopMutex_;
    std::condition_variable stopCv_;
    bool stop_ = false;
};

}  // namespace wintrack
