#include "monitor_loop.h"

#include <algorithm>
#include <chrono>

namespace wintrack {

MonitorLoop::MonitorLoop(AppState& state, std::mutex& mutex, Tracker& tracker, MonitorProviders providers)
    : state_(state), mutex_(mutex), tracker_(tracker), providers_(std::move(providers)) {}

MonitorLoop::~MonitorLoop() { stop(); }

void MonitorLoop::start() {
    if (thread_.joinable()) return;
    stop_ = false;
    thread_ = std::thread([this] { run(); });
}

void MonitorLoop::stop() {
    {
        std::lock_guard<std::mutex> lock(stopMutex_);
        stop_ = true;
    }
    stopCv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void MonitorLoop::run() {
    while (true) {
        int64_t pollMs, idleThresholdSecs;
        bool paused;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            pollMs = std::max<int64_t>(state_.db.getPollingInterval(), 1000);
            idleThresholdSecs = state_.db.getIdleThreshold() * 60;
            paused = state_.paused;
        }

        {
            std::unique_lock<std::mutex> lock(stopMutex_);
            if (stopCv_.wait_for(lock, std::chrono::milliseconds(pollMs), [this] { return stop_; })) return;
        }

        uint64_t idle = providers_.idleSeconds ? providers_.idleSeconds() : 0;
        std::optional<ForegroundApp> fg;
        if (!paused && providers_.foreground) fg = providers_.foreground();
        tracker_.tick(paused, idleThresholdSecs, idle, std::move(fg));
    }
}

}  // namespace wintrack
