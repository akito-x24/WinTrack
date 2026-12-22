// WinTrack C++ backend: database layer.
// Behavior-compatible port of src-tauri/src/database/mod.rs (v2.4.0).
//
// Threading: a Database owns ONE sqlite3 connection and is NOT internally
// synchronised. Callers must hold the AppState mutex (same model as the
// Rust build: Arc<Mutex<AppState>>).
#pragma once

#include <sqlite3.h>

#include <cstdint>
#include <functional>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace wintrack {

using json = nlohmann::json;

// Error type surfaced to the UI as a plain string (matches `e.to_string()`).
struct DbError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// Windows-specific services that the database layer needs during upsert_app.
// The real implementations (Start Menu / version-info lookup, GDI icon
// extraction, PWA detection) live in the Windows-only modules; the portable
// core and the test harness use the defaults below.
struct PlatformHooks {
    std::function<bool(const std::string&)> isPwaIdentifier =
        [](const std::string&) { return false; };
    std::function<std::optional<std::string>(const std::string&)> friendlyName =
        [](const std::string&) { return std::nullopt; };
    std::function<std::optional<std::string>(const std::string&)> extractIconBase64 =
        [](const std::string&) { return std::nullopt; };
};

class Database {
public:
    explicit Database(const std::string& dbPath, PlatformHooks hooks = {});
    ~Database();
    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;

    const std::string& path() const { return path_; }

    // ---- apps -----------------------------------------------------------
    // Returns (app id, is_ignored).
    std::pair<int64_t, bool> upsertApp(const std::string& appName,
                                       const std::string& executablePath);
    void updateAppDailyLimit(int64_t appId, std::optional<int64_t> limitMinutes);
    void updateAppReminderInterval(int64_t appId, int64_t intervalMinutes);
    int64_t getAppReminderInterval(int64_t appId);
    void setAppSoftLockEnabled(int64_t appId, bool enabled);
    bool isSoftLockEnabled(int64_t appId);
    void updateAppCategory(int64_t appId, const std::string& category);
    void updateAppDisplayName(int64_t appId, const std::string& displayName);
    void setAppIgnored(int64_t appId, bool ignored);
    bool isAppIgnored(const std::string& executablePath);
    std::string getAppDisplayName(int64_t appId);
    // (display_name, icon_data)
    std::pair<std::string, std::optional<std::string>> getAppSoftLockDetails(int64_t appId);
    json getAllApps();

    // ---- limits / notifications ----------------------------------------
    // nullopt = no limit; otherwise (today_usage_seconds, limit_minutes).
    std::optional<std::pair<int64_t, int64_t>> getAppLimitStatus(int64_t appId);
    bool shouldSendLimitNotification(int64_t appId, const std::string& today);
    void markLimitNotificationSent(int64_t appId, const std::string& today);
    bool shouldSendReminder(int64_t appId, int64_t todayUsage, int64_t reminderIntervalMinutes);
    void markReminderSent(int64_t appId, int64_t todayUsage);
    void incrementSoftLockCounter(int64_t appId);
    int64_t getSoftLockCounter(int64_t appId);
    void resetSoftLockCounter(int64_t appId);

    // ---- sessions -------------------------------------------------------
    int64_t insertSession(int64_t appId, const std::string& windowTitle,
                          const std::string& startTime, const std::string& endTime,
                          int64_t durationSeconds, bool wasIdle);

    // ---- stats ----------------------------------------------------------
    json getTodayStats();
    json getDailyUsage(const std::string& date);
    json getWeeklyUsage(const std::string& startDate);
    json getMonthlyUsage(int year, int month);
    json getHourlyHeatmap(const std::string& date);
    json getTimeline(const std::string& date);
    int64_t get30DayAverage();
    std::vector<json> getSessionsRange(const std::string& start, const std::string& end);

    // ---- settings -------------------------------------------------------
    json getSettings();
    void updateSettings(const json& settings);
    bool isNotificationEnabled();  // settings.notification_enabled (true if it cannot be read)
    int64_t getPollingInterval();
    int64_t getIdleThreshold();

    // ---- reset ----------------------------------------------------------
    void resetTrackingData();
    void factoryReset();

private:
    void migrate();
    void exec(const std::string& sql);
    bool hasColumn(const std::string& table, const std::string& column);

    sqlite3* db_ = nullptr;
    std::string path_;
    PlatformHooks hooks_;
};

// ---- pure helpers (exposed for tests) -----------------------------------
const char* autoCategorize(const std::string& appName, const std::string& exePath);
bool autoIgnoreApp(const std::string& appName, const std::string& exePath);
// Throws DbError when invalid. nullopt result == "no limit".
std::optional<int64_t> normalizeDailyLimit(std::optional<int64_t> limitMinutes);
// Reminder interval in minutes: 0 = reminders off, otherwise 1..1440. Throws DbError when invalid.
int64_t normalizeReminderInterval(int64_t intervalMinutes);
bool seemsUwpPackageId(const std::string& exePath);
bool isWindowsAppsExecutablePath(const std::string& exePath);

}  // namespace wintrack
