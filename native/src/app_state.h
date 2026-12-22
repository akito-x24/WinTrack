// Port of services::AppState. Protected by a single external mutex (same model as
// Arc<Mutex<AppState>> in the Rust build).
#pragma once
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>

#include "database.h"

namespace wintrack {

struct AppState {
    AppState(const std::string& dbPath, PlatformHooks hooks = {}) : db(dbPath, std::move(hooks)) {}

    Database db;
    bool paused = false;
    std::optional<std::string> currentApp;
    std::optional<std::string> sessionStart;
    bool isIdle = false;
    std::map<std::pair<int64_t, std::string>, int64_t> softLockExtensions;  // (appId, date) -> seconds
    std::set<int64_t> activeSoftLockAppIds;

    void retainSoftLockDay(const std::string& today) {
        for (auto it = softLockExtensions.begin(); it != softLockExtensions.end();)
            it = (it->first.second == today) ? std::next(it) : softLockExtensions.erase(it);
    }
    int64_t softLockExtensionSeconds(int64_t appId, const std::string& today) const {
        auto it = softLockExtensions.find({appId, today});
        return it == softLockExtensions.end() ? 0 : it->second;
    }
    void grantSoftLockExtension(int64_t appId, const std::string& today, int64_t seconds) {
        softLockExtensions[{appId, today}] += seconds;
        clearSoftLockActive(appId);
    }
    bool markSoftLockActive(int64_t appId) { return activeSoftLockAppIds.insert(appId).second; }
    void clearSoftLockActive(int64_t appId) { activeSoftLockAppIds.erase(appId); }
    bool hasActiveSoftLock(int64_t appId) const { return activeSoftLockAppIds.count(appId) > 0; }
};

inline std::string defaultDbPath() { return "C:\\ProgramData\\WinTrack\\Database\\wintrack.db"; }

}  // namespace wintrack
