#include "database.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>

#include "fspath.h"

namespace wintrack {

namespace {

// ---------------------------------------------------------------------------
// Small string / time helpers
// ---------------------------------------------------------------------------

std::string asciiLower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

bool containsStr(const std::string& s, const char* needle) {
    return s.find(needle) != std::string::npos;
}

bool matchesAny(const std::string& s, std::initializer_list<const char*> patterns) {
    for (const char* p : patterns)
        if (containsStr(s, p)) return true;
    return false;
}

std::string localDate() {
    std::time_t t = std::time(nullptr);
    std::tm tmv{};
#ifdef _WIN32
    localtime_s(&tmv, &t);
#else
    localtime_r(&t, &tmv);
#endif
    char buf[16];
    std::strftime(buf, sizeof buf, "%Y-%m-%d", &tmv);
    return buf;
}

// Days since 1970-01-01 for a proleptic Gregorian date (Howard Hinnant).
int64_t daysFromCivil(int64_t y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

bool isLeap(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

// Parses exactly "%Y-%m-%dT%H:%M:%S" (chrono::NaiveDateTime::parse_from_str
// semantics: whole string must match, ranges validated). Returns naive epoch
// seconds (no timezone), or nullopt.
std::optional<int64_t> parseNaive(const std::string& s) {
    int Y, M, D, h, m, sec, n = 0;
    if (std::sscanf(s.c_str(), "%4d-%2d-%2dT%2d:%2d:%2d%n", &Y, &M, &D, &h, &m, &sec, &n) != 6)
        return std::nullopt;
    if (static_cast<size_t>(n) != s.size()) return std::nullopt;
    static const int dim[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (M < 1 || M > 12 || D < 1) return std::nullopt;
    int maxd = dim[M - 1] + ((M == 2 && isLeap(Y)) ? 1 : 0);
    if (D > maxd || h < 0 || h > 23 || m < 0 || m > 59 || sec < 0 || sec > 59) return std::nullopt;
    return daysFromCivil(Y, static_cast<unsigned>(M), static_cast<unsigned>(D)) * 86400 +
           h * 3600 + m * 60 + sec;
}

// ---------------------------------------------------------------------------
// Statement wrapper with rusqlite-like strict column typing
// ---------------------------------------------------------------------------

// Thrown when a column has an unexpected type/NULL. In list queries the row
// is skipped (Rust: `.filter_map(|r| r.ok())`); in single-row queries it is
// reported as an error.
struct RowError {};

class Stmt {
public:
    Stmt(sqlite3* db, const std::string& sql) : db_(db) {
        if (sqlite3_prepare_v2(db, sql.c_str(), -1, &s_, nullptr) != SQLITE_OK)
            throw DbError(sqlite3_errmsg(db));
    }
    ~Stmt() { sqlite3_finalize(s_); }
    Stmt(const Stmt&) = delete;
    Stmt& operator=(const Stmt&) = delete;

    Stmt& i(int idx, int64_t v) { sqlite3_bind_int64(s_, idx, v); return *this; }
    Stmt& t(int idx, const std::string& v) {
        sqlite3_bind_text(s_, idx, v.c_str(), static_cast<int>(v.size()), SQLITE_TRANSIENT);
        return *this;
    }
    Stmt& oi(int idx, std::optional<int64_t> v) {
        if (v) sqlite3_bind_int64(s_, idx, *v); else sqlite3_bind_null(s_, idx);
        return *this;
    }
    Stmt& ot(int idx, const std::optional<std::string>& v) {
        if (v) t(idx, *v); else sqlite3_bind_null(s_, idx);
        return *this;
    }

    bool step() {
        int rc = sqlite3_step(s_);
        if (rc == SQLITE_ROW) return true;
        if (rc == SQLITE_DONE) return false;
        throw DbError(sqlite3_errmsg(db_));
    }
    void run() { step(); }

    int type(int c) const { return sqlite3_column_type(s_, c); }
    bool isNull(int c) const { return type(c) == SQLITE_NULL; }

    int64_t geti(int c) const {
        if (type(c) != SQLITE_INTEGER) throw RowError{};
        return sqlite3_column_int64(s_, c);
    }
    bool getb(int c) const { return geti(c) != 0; }
    std::string gets(int c) const {
        if (type(c) != SQLITE_TEXT) throw RowError{};
        const unsigned char* p = sqlite3_column_text(s_, c);
        return std::string(reinterpret_cast<const char*>(p), sqlite3_column_bytes(s_, c));
    }
    std::optional<std::string> getos(int c) const {
        if (isNull(c)) return std::nullopt;
        return gets(c);
    }
    std::optional<int64_t> getoi(int c) const {
        if (isNull(c)) return std::nullopt;
        return geti(c);
    }
    double getd(int c) const {
        int ty = type(c);
        if (ty != SQLITE_INTEGER && ty != SQLITE_FLOAT) throw RowError{};
        return sqlite3_column_double(s_, c);
    }

private:
    sqlite3* db_;
    sqlite3_stmt* s_ = nullptr;
};

json jOptStr(const std::optional<std::string>& v) { return v ? json(*v) : json(nullptr); }
json jOptInt(const std::optional<int64_t>& v) { return v ? json(*v) : json(nullptr); }

// Runs `fn(stmt)` for each row; rows that throw RowError are skipped.
template <typename F>
std::vector<json> collectRows(Stmt& st, F&& fn) {
    std::vector<json> out;
    while (st.step()) {
        try {
            out.push_back(fn(st));
        } catch (const RowError&) {
        }
    }
    return out;
}

// Single-row query helper: first column as int64; throws DbError if no row
// or wrong type (Rust: query_row(..)? -> Err).
int64_t queryOneInt(Stmt& st) {
    if (!st.step()) throw DbError("Query returned no rows");
    try { return st.geti(0); } catch (const RowError&) { throw DbError("Invalid column type"); }
}

}  // namespace

// ---------------------------------------------------------------------------
// Pure helpers
// ---------------------------------------------------------------------------

const char* autoCategorize(const std::string& appName, const std::string& exePath) {
    const std::string lower = asciiLower(appName);
    const std::string pathLower = asciiLower(exePath);

    if (matchesAny(lower, {"code", "visual studio", "intellij", "pycharm", "rider", "webstorm",
                           "clion", "goland", "datagrip", "eclipse", "netbeans", "vim", "neovim",
                           "emacs", "sublime", "notepad++", "cursor", "windsurf", "zed"}) ||
        matchesAny(pathLower, {"\\code\\", "\\vscode\\", "jetbrains", "\\git\\", "terminal",
                               "cmd.exe", "powershell"})) {
        return "Development";
    }
    if (matchesAny(lower, {"7-zip", "7zip", "calculator", "control panel", "disk cleanup",
                           "everything", "explorer", "file explorer", "powertoys",
                           "process explorer", "process monitor", "regedit", "registry editor",
                           "resource monitor", "settings", "snip", "task manager", "winrar",
                           "windows security"}) ||
        matchesAny(pathLower, {"\\7-zip\\", "\\everything\\", "\\powertoys\\", "\\winrar\\",
                               "calculator", "controlpanel", "explorer.exe", "ms-settings",
                               "regedit.exe", "taskmgr.exe"})) {
        return "Tools";
    }
    if (matchesAny(lower, {"word", "excel", "powerpoint", "outlook", "onenote", "notion",
                           "obsidian", "teams", "zoom", "meet", "slack", "trello", "asana",
                           "jira", "confluence", "office", "libreoffice", "thunderbird",
                           "calendar"})) {
        return "Productive";
    }
    if (matchesAny(lower, {"youtube", "netflix", "spotify", "vlc", "mpv", "plex", "kodi",
                           "prime video", "disney", "twitch", "winamp", "foobar"})) {
        return "Entertainment";
    }
    if (matchesAny(lower, {"steam", "epic games", "battle.net", "origin", "uplay", "gog",
                           "minecraft", "fortnite", "valorant", "league of legends", "game"}) ||
        containsStr(pathLower, "games") || containsStr(pathLower, "steam")) {
        return "Gaming";
    }
    if (matchesAny(lower, {"discord", "telegram", "whatsapp", "signal", "messenger", "twitter",
                           "reddit", "instagram", "facebook", "linkedin"})) {
        return "Social";
    }
    if (matchesAny(lower, {"chrome", "firefox", "edge", "opera", "brave", "safari", "vivaldi"})) {
        return "Productive";
    }
    return "Other";
}

bool autoIgnoreApp(const std::string& appName, const std::string& exePath) {
    const std::string lower = asciiLower(appName);
    const std::string pathLower = asciiLower(exePath);
    return matchesAny(lower, {"explorer.exe", "searchhost.exe", "searchapp.exe", "shellhost.exe",
                          "textinputhost.exe", "widgets.exe", "lockapp.exe", "credentialuibroker.exe",
                          "shellexperiencehost.exe", "runtimebroker.exe", "openwith.exe", "un.exe",
                          "startmenuexperiencehost.exe", "applicationframehost.exe",
                          "dwm.exe"}) ||
       containsStr(pathLower, "\\windows\\systemapps\\");
}

std::optional<int64_t> normalizeDailyLimit(std::optional<int64_t> limitMinutes) {
    if (!limitMinutes || *limitMinutes == 0) return std::nullopt;
    int64_t m = *limitMinutes;
    if (m >= 15 && m <= 1440 && m % 15 == 0) return m;
    throw DbError("Daily limit must be 0 or a 15-minute increment from 15 to 1440");
}

int64_t normalizeReminderInterval(int64_t intervalMinutes) {
    if (intervalMinutes < 0 || intervalMinutes > 1440)
        throw DbError("Reminder interval must be 0 (off) or between 1 and 1440 minutes");
    return intervalMinutes;
}

bool seemsUwpPackageId(const std::string& exePath) {
    return exePath.find('!') != std::string::npos && exePath.find('\\') == std::string::npos &&
           exePath.find('/') == std::string::npos;
}

bool isWindowsAppsExecutablePath(const std::string& exePath) {
    return containsStr(asciiLower(exePath), "\\program files\\windowsapps\\");
}

namespace {
bool hasCachedIcon(const std::optional<std::string>& icon) {
    return icon && !trim(*icon).empty();
}
}  // namespace

// ---------------------------------------------------------------------------
// Lifecycle + migrations
// ---------------------------------------------------------------------------

Database::Database(const std::string& dbPath, PlatformHooks hooks)
    : path_(dbPath), hooks_(std::move(hooks)) {
    std::filesystem::path p = pathFromUtf8(dbPath);
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path());

    if (sqlite3_open(dbPath.c_str(), &db_) != SQLITE_OK) {
        std::string msg = db_ ? sqlite3_errmsg(db_) : "out of memory";
        sqlite3_close(db_);
        db_ = nullptr;
        throw DbError("Failed to open database at " + dbPath + ": " + msg);
    }
    exec(
        "PRAGMA journal_mode=WAL;"
        "PRAGMA synchronous=NORMAL;"
        "PRAGMA cache_size=-32000;"
        "PRAGMA temp_store=MEMORY;"
        "PRAGMA mmap_size=268435456;");
    migrate();
}

Database::~Database() {
    if (db_) sqlite3_close(db_);
}

void Database::exec(const std::string& sql) {
    char* err = nullptr;
    if (sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &err) != SQLITE_OK) {
        std::string msg = err ? err : "sqlite error";
        sqlite3_free(err);
        throw DbError(msg);
    }
}

bool Database::hasColumn(const std::string& table, const std::string& column) {
    // Table names here are internal constants, never user input.
    Stmt st(db_, "SELECT COUNT(*) FROM pragma_table_info('" + table + "') WHERE name=?1");
    st.t(1, column);
    try {
        return queryOneInt(st) > 0;
    } catch (const DbError&) {
        return false;  // Rust: unwrap_or(0) > 0
    }
}

void Database::migrate() {
    exec(R"SQL(
        CREATE TABLE IF NOT EXISTS apps (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            app_name TEXT NOT NULL,
            executable_path TEXT NOT NULL UNIQUE,
            category TEXT NOT NULL DEFAULT 'Other',
            icon_data TEXT,
            first_seen TEXT NOT NULL DEFAULT (datetime('now')),
            UNIQUE(executable_path)
        );

        CREATE TABLE IF NOT EXISTS usage_sessions (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            app_id INTEGER NOT NULL,
            window_title TEXT,
            start_time TEXT NOT NULL,
            end_time TEXT,
            duration_seconds INTEGER NOT NULL DEFAULT 0,
            was_idle INTEGER NOT NULL DEFAULT 0,
            FOREIGN KEY (app_id) REFERENCES apps(id)
        );

        CREATE INDEX IF NOT EXISTS idx_sessions_start ON usage_sessions(start_time);
        CREATE INDEX IF NOT EXISTS idx_sessions_app_id ON usage_sessions(app_id);
        CREATE INDEX IF NOT EXISTS idx_sessions_start_date ON usage_sessions(date(start_time));

        CREATE TABLE IF NOT EXISTS settings (
            id INTEGER PRIMARY KEY DEFAULT 1,
            polling_interval_ms INTEGER NOT NULL DEFAULT 1000,
            idle_threshold_minutes INTEGER NOT NULL DEFAULT 5,
            launch_on_startup INTEGER NOT NULL DEFAULT 1,
            start_minimized INTEGER NOT NULL DEFAULT 1,
            notification_enabled INTEGER NOT NULL DEFAULT 1,
            daily_goal_minutes INTEGER NOT NULL DEFAULT 480
        );

        INSERT OR IGNORE INTO settings (id) VALUES (1);
    )SQL");

    // Old databases may lack settings.start_minimized; failure (column exists) is expected.
    try {
        exec("ALTER TABLE settings ADD COLUMN start_minimized INTEGER NOT NULL DEFAULT 1");
    } catch (const DbError&) {
    }

    if (!hasColumn("apps", "display_name")) exec("ALTER TABLE apps ADD COLUMN display_name TEXT;");

    if (hasColumn("apps", "icon_path")) exec("ALTER TABLE apps DROP COLUMN icon_path;");

    exec(R"SQL(
        CREATE TABLE IF NOT EXISTS migrations (
            name TEXT PRIMARY KEY,
            applied_at TEXT NOT NULL DEFAULT (datetime('now'))
        );
    )SQL");
    exec("INSERT OR IGNORE INTO migrations (name) VALUES ('refresh_icons_v2')");
    if (sqlite3_changes(db_) > 0) exec("UPDATE apps SET icon_data = NULL");

    exec(R"SQL(
        UPDATE apps
            SET display_name =
            CASE
                WHEN LOWER(app_name) LIKE '%.exe'
                THEN SUBSTR(app_name, 1, LENGTH(app_name) - 4)
                ELSE app_name
            END
        WHERE display_name IS NULL;
    )SQL");

    if (!hasColumn("apps", "is_ignored"))
        exec("ALTER TABLE apps ADD COLUMN is_ignored INTEGER NOT NULL DEFAULT 0;");
    if (!hasColumn("apps", "daily_limit_minutes"))
        exec("ALTER TABLE apps ADD COLUMN daily_limit_minutes INTEGER;");
    if (!hasColumn("apps", "reminder_interval_minutes"))
        exec("ALTER TABLE apps ADD COLUMN reminder_interval_minutes INTEGER NOT NULL DEFAULT 15;");
    if (!hasColumn("apps", "soft_lock_enabled"))
        exec("ALTER TABLE apps ADD COLUMN soft_lock_enabled INTEGER NOT NULL DEFAULT 0;");
    if (!hasColumn("apps", "soft_lock_reminder_count"))
        exec("ALTER TABLE apps ADD COLUMN soft_lock_reminder_count INTEGER NOT NULL DEFAULT 0;");
    if (!hasColumn("apps", "limit_notification_sent"))
        exec("ALTER TABLE apps ADD COLUMN limit_notification_sent INTEGER NOT NULL DEFAULT 0;");
    if (!hasColumn("apps", "last_limit_notification_date"))
        exec("ALTER TABLE apps ADD COLUMN last_limit_notification_date TEXT;");

    // Mark known system processes as ignored (errors ignored, like the Rust build).
    try {
        exec(R"SQL(
            UPDATE apps SET is_ignored = 1
            WHERE LOWER(app_name) IN (
                'explorer.exe', 'searchhost.exe', 'searchapp.exe', 'textinputhost.exe',
                'widgets.exe', 'lockapp.exe', 'shellexperiencehost.exe', 'runtimebroker.exe',
                'startmenuexperiencehost.exe', 'applicationframehost.exe', 'dwm.exe'
            )
        )SQL");
    } catch (const DbError&) {
    }

    if (!hasColumn("apps", "last_reminder_notification_date"))
        exec("ALTER TABLE apps ADD COLUMN last_reminder_notification_date TEXT;");
    if (!hasColumn("apps", "last_reminder_usage_seconds"))
        exec("ALTER TABLE apps ADD COLUMN last_reminder_usage_seconds INTEGER NOT NULL DEFAULT 0;");
}

// ---------------------------------------------------------------------------
// Apps
// ---------------------------------------------------------------------------

std::pair<int64_t, bool> Database::upsertApp(const std::string& appName,
                                             const std::string& executablePath) {
    const std::string category = autoCategorize(appName, executablePath);
    const bool autoIgnored = autoIgnoreApp(appName, executablePath);

    std::string displayName;
    if (auto fn = hooks_.friendlyName(executablePath)) {
        displayName = *fn;
    } else {
        displayName = appName;
        if (displayName.size() >= 4 && displayName.compare(displayName.size() - 4, 4, ".exe") == 0)
            displayName.erase(displayName.size() - 4);
    }

    std::optional<std::string> existingIcon;
    {
        Stmt st(db_, "SELECT icon_data FROM apps WHERE executable_path = ?1");
        st.t(1, executablePath);
        if (st.step()) {
            try { existingIcon = st.getos(0); } catch (const RowError&) {}
        }
    }

    const bool isPwa = hooks_.isPwaIdentifier(executablePath);
    const bool shouldRefresh = !hasCachedIcon(existingIcon) || isPwa ||
                               seemsUwpPackageId(executablePath) ||
                               isWindowsAppsExecutablePath(executablePath);
    const bool forceIconReplace = isPwa;

    std::optional<std::string> iconData;
    if (shouldRefresh) {
        iconData = hooks_.extractIconBase64(executablePath);
    } else if (existingIcon && !trim(*existingIcon).empty()) {
        iconData = existingIcon;
    }

    {
        Stmt st(db_,
                "INSERT INTO apps (app_name, display_name, executable_path, icon_data, category, is_ignored) "
                "VALUES (?1, ?2, ?3, ?4, ?5, ?6) "
                "ON CONFLICT(executable_path) DO UPDATE SET "
                "  app_name = apps.app_name, "
                "  icon_data = CASE "
                "    WHEN ?7 = 1 THEN excluded.icon_data "
                "    WHEN excluded.icon_data IS NOT NULL "
                "      AND (?8 = 1 OR apps.icon_data IS NULL OR TRIM(apps.icon_data) = '') "
                "    THEN excluded.icon_data "
                "    ELSE apps.icon_data "
                "  END");
        st.t(1, appName).t(2, displayName).t(3, executablePath).ot(4, iconData).t(5, category)
            .i(6, autoIgnored).i(7, forceIconReplace).i(8, shouldRefresh);
        st.run();
    }

    Stmt st(db_, "SELECT id, is_ignored FROM apps WHERE executable_path = ?1");
    st.t(1, executablePath);
    if (!st.step()) throw DbError("Query returned no rows");
    try {
        return {st.geti(0), st.getb(1)};
    } catch (const RowError&) {
        throw DbError("Invalid column type");
    }
}

void Database::updateAppDailyLimit(int64_t appId, std::optional<int64_t> limitMinutes) {
    auto normalized = normalizeDailyLimit(limitMinutes);
    Stmt st(db_, "UPDATE apps SET daily_limit_minutes = ?1 WHERE id = ?2");
    st.oi(1, normalized).i(2, appId);
    st.run();
}

void Database::updateAppReminderInterval(int64_t appId, int64_t intervalMinutes) {
    intervalMinutes = normalizeReminderInterval(intervalMinutes);
    Stmt st(db_, "UPDATE apps SET reminder_interval_minutes = ?1 WHERE id = ?2");
    st.i(1, intervalMinutes).i(2, appId);
    st.run();
}

int64_t Database::getAppReminderInterval(int64_t appId) {
    Stmt st(db_, "SELECT reminder_interval_minutes FROM apps WHERE id = ?1");
    st.i(1, appId);
    return queryOneInt(st);
}

void Database::setAppSoftLockEnabled(int64_t appId, bool enabled) {
    Stmt st(db_, "UPDATE apps SET soft_lock_enabled = ?1 WHERE id = ?2");
    st.i(1, enabled).i(2, appId);
    st.run();
}

bool Database::isSoftLockEnabled(int64_t appId) {
    Stmt st(db_, "SELECT soft_lock_enabled FROM apps WHERE id = ?1");
    st.i(1, appId);
    return queryOneInt(st) != 0;
}

void Database::updateAppCategory(int64_t appId, const std::string& category) {
    Stmt st(db_, "UPDATE apps SET category = ?1 WHERE id = ?2");
    st.t(1, category).i(2, appId);
    st.run();
}

void Database::updateAppDisplayName(int64_t appId, const std::string& displayName) {
    const std::string trimmed = trim(displayName);
    if (trimmed.empty()) throw DbError("Display name cannot be empty");
    Stmt st(db_, "UPDATE apps SET display_name = ?1 WHERE id = ?2");
    st.t(1, trimmed).i(2, appId);
    st.run();
}

void Database::setAppIgnored(int64_t appId, bool ignored) {
    Stmt st(db_, "UPDATE apps SET is_ignored = ?1 WHERE id = ?2");
    st.i(1, ignored).i(2, appId);
    st.run();
}

bool Database::isAppIgnored(const std::string& executablePath) {
    try {
        Stmt st(db_, "SELECT is_ignored FROM apps WHERE executable_path = ?1");
        st.t(1, executablePath);
        if (!st.step()) return false;
        return st.getb(0);
    } catch (...) {
        return false;  // Rust: unwrap_or(false)
    }
}

std::string Database::getAppDisplayName(int64_t appId) {
    Stmt st(db_, "SELECT COALESCE(display_name, app_name) FROM apps WHERE id = ?1");
    st.i(1, appId);
    if (!st.step()) throw DbError("Query returned no rows");
    try { return st.gets(0); } catch (const RowError&) { throw DbError("Invalid column type"); }
}

std::pair<std::string, std::optional<std::string>> Database::getAppSoftLockDetails(int64_t appId) {
    Stmt st(db_, "SELECT COALESCE(display_name, app_name), icon_data FROM apps WHERE id = ?1");
    st.i(1, appId);
    if (!st.step()) throw DbError("Query returned no rows");
    try { return {st.gets(0), st.getos(1)}; } catch (const RowError&) { throw DbError("Invalid column type"); }
}

json Database::getAllApps() {
    Stmt st(db_,
            "SELECT id, "
            "       COALESCE(display_name, app_name) as display_name, "
            "       app_name, executable_path, icon_data, category, is_ignored, "
            "       daily_limit_minutes, reminder_interval_minutes, soft_lock_enabled, "
            "       COALESCE((SELECT SUM(duration_seconds) FROM usage_sessions "
            "                 WHERE app_id = apps.id), 0) as total_seconds, "
            "       COALESCE((SELECT SUM(duration_seconds) FROM usage_sessions "
            "                 WHERE app_id = apps.id "
            "                   AND DATE(start_time) = DATE('now','localtime')), 0) as today_seconds "
            "FROM apps ORDER BY total_seconds DESC");
    auto rows = collectRows(st, [](Stmt& s) {
        return json{{"id", s.geti(0)},
                    {"display_name", s.gets(1)},
                    {"app_name", s.gets(2)},
                    {"executable_path", s.gets(3)},
                    {"icon_data", jOptStr(s.getos(4))},
                    {"category", s.gets(5)},
                    {"is_ignored", s.getb(6)},
                    {"daily_limit_minutes", jOptInt(s.getoi(7))},
                    {"reminder_interval_minutes", s.geti(8)},
                    {"soft_lock_enabled", s.getb(9)},
                    {"total_seconds", s.geti(10)},
                    {"today_seconds", s.geti(11)}};
    });
    return json(rows);
}

// ---------------------------------------------------------------------------
// Limits / notifications
// ---------------------------------------------------------------------------

std::optional<std::pair<int64_t, int64_t>> Database::getAppLimitStatus(int64_t appId) {
    int64_t todayUsage;
    {
        Stmt st(db_,
                "SELECT COALESCE(SUM(duration_seconds), 0) FROM usage_sessions "
                "WHERE app_id = ?1 AND DATE(start_time) = DATE('now','localtime')");
        st.i(1, appId);
        todayUsage = queryOneInt(st);
    }
    Stmt st(db_, "SELECT daily_limit_minutes FROM apps WHERE id = ?1");
    st.i(1, appId);
    if (!st.step()) throw DbError("Query returned no rows");
    std::optional<int64_t> limit;
    try { limit = st.getoi(0); } catch (const RowError&) { throw DbError("Invalid column type"); }
    if (!limit) return std::nullopt;
    return std::make_pair(todayUsage, *limit);
}

bool Database::shouldSendLimitNotification(int64_t appId, const std::string& today) {
    try {
        Stmt st(db_,
                "SELECT limit_notification_sent, COALESCE(last_limit_notification_date, '') "
                "FROM apps WHERE id = ?1");
        st.i(1, appId);
        if (!st.step()) return true;
        bool sent = st.getb(0);
        std::string last = st.gets(1);
        return !sent || last != today;
    } catch (...) {
        return true;  // Rust: Err(_) => Ok(true)
    }
}

void Database::markLimitNotificationSent(int64_t appId, const std::string& today) {
    Stmt st(db_,
            "UPDATE apps SET limit_notification_sent = 1, last_limit_notification_date = ?1 "
            "WHERE id = ?2");
    st.t(1, today).i(2, appId);
    st.run();
}

bool Database::shouldSendReminder(int64_t appId, int64_t todayUsage, int64_t reminderIntervalMinutes) {
    Stmt st(db_, "SELECT last_reminder_usage_seconds FROM apps WHERE id = ?1");
    st.i(1, appId);
    int64_t lastUsage = queryOneInt(st);
    return todayUsage - lastUsage >= reminderIntervalMinutes * 60;
}

void Database::markReminderSent(int64_t appId, int64_t todayUsage) {
    Stmt st(db_, "UPDATE apps SET last_reminder_usage_seconds = ?1 WHERE id = ?2");
    st.i(1, todayUsage).i(2, appId);
    st.run();
}

void Database::incrementSoftLockCounter(int64_t appId) {
    Stmt st(db_, "UPDATE apps SET soft_lock_reminder_count = soft_lock_reminder_count + 1 WHERE id = ?1");
    st.i(1, appId);
    st.run();
}

int64_t Database::getSoftLockCounter(int64_t appId) {
    Stmt st(db_, "SELECT soft_lock_reminder_count FROM apps WHERE id = ?1");
    st.i(1, appId);
    return queryOneInt(st);
}

void Database::resetSoftLockCounter(int64_t appId) {
    Stmt st(db_, "UPDATE apps SET soft_lock_reminder_count = 0 WHERE id = ?1");
    st.i(1, appId);
    st.run();
}

// ---------------------------------------------------------------------------
// Sessions
// ---------------------------------------------------------------------------

int64_t Database::insertSession(int64_t appId, const std::string& windowTitle,
                                const std::string& startTime, const std::string& endTime,
                                int64_t durationSeconds, bool wasIdle) {
    Stmt st(db_,
            "INSERT INTO usage_sessions (app_id, window_title, start_time, end_time, duration_seconds, was_idle) "
            "VALUES (?1, ?2, ?3, ?4, ?5, ?6)");
    st.i(1, appId).t(2, windowTitle).t(3, startTime).t(4, endTime).i(5, durationSeconds).i(6, wasIdle);
    st.run();
    return sqlite3_last_insert_rowid(db_);
}

// ---------------------------------------------------------------------------
// Stats
// ---------------------------------------------------------------------------

json Database::getTodayStats() { return getDailyUsage(localDate()); }

int64_t Database::get30DayAverage() {
    Stmt st(db_,
            "SELECT COALESCE(AVG(day_total), 0) FROM ("
            "  SELECT DATE(start_time) as day, SUM(duration_seconds) as day_total "
            "  FROM usage_sessions "
            "  WHERE DATE(start_time) >= DATE('now', '-30 day') AND was_idle = 0 "
            "  GROUP BY DATE(start_time))");
    if (!st.step()) throw DbError("Query returned no rows");
    double avg;
    try { avg = st.getd(0); } catch (const RowError&) { throw DbError("Invalid column type"); }
    return static_cast<int64_t>(std::llround(avg));  // f64::round (half away from zero)
}

json Database::getDailyUsage(const std::string& date) {
    Stmt appStmt(db_,
                 "SELECT COALESCE(a.display_name, a.app_name), a.executable_path, a.category, a.icon_data, "
                 "       SUM(s.duration_seconds) as total, COUNT(*) as sessions "
                 "FROM usage_sessions s JOIN apps a ON s.app_id = a.id "
                 "WHERE date(s.start_time) = ?1 AND s.was_idle = 0 AND a.is_ignored = 0 "
                 "GROUP BY a.id ORDER BY total DESC LIMIT 20");
    appStmt.t(1, date);
    auto apps = collectRows(appStmt, [](Stmt& s) {
        return json{{"app_name", s.gets(0)},
                    {"executable_path", s.gets(1)},
                    {"category", s.gets(2)},
                    {"icon_data", jOptStr(s.getos(3))},
                    {"duration_seconds", s.geti(4)},
                    {"sessions", s.geti(5)}};
    });

    int64_t active = 0, idle = 0;
    try {
        Stmt st(db_,
                "SELECT "
                "COALESCE(SUM(CASE WHEN s.was_idle = 0 THEN s.duration_seconds ELSE 0 END), 0), "
                "COALESCE(SUM(CASE WHEN s.was_idle = 1 THEN s.duration_seconds ELSE 0 END), 0), "
                "COALESCE(SUM(CASE WHEN s.was_idle = 0 AND a.category IN ('Productive','Development','Study') "
                "                  THEN s.duration_seconds ELSE 0 END), 0) "
                "FROM usage_sessions s JOIN apps a ON s.app_id = a.id "
                "WHERE date(s.start_time) = ?1 AND a.is_ignored = 0");
        st.t(1, date);
        if (st.step()) {
            active = st.geti(0);
            idle = st.geti(1);
            (void)st.geti(2);
        }
    } catch (...) {
        active = idle = 0;  // Rust: unwrap_or((0,0,0))
    }

    Stmt catStmt(db_,
                 "SELECT a.category, SUM(s.duration_seconds) as total "
                 "FROM usage_sessions s JOIN apps a ON s.app_id = a.id "
                 "WHERE date(s.start_time) = ?1 AND s.was_idle = 0 AND a.is_ignored = 0 "
                 "GROUP BY a.category ORDER BY total DESC");
    catStmt.t(1, date);
    auto categories = collectRows(catStmt, [](Stmt& s) {
        return json{{"category", s.gets(0)}, {"duration_seconds", s.geti(1)}};
    });

    return json{{"date", date},
                {"total_active_seconds", active},
                {"total_idle_seconds", idle},
                {"apps", apps},
                {"categories", categories}};
}

json Database::getWeeklyUsage(const std::string& startDate) {
    Stmt st(db_,
            "SELECT date(s.start_time) as day, "
            "       SUM(CASE WHEN s.was_idle = 0 THEN s.duration_seconds ELSE 0 END) as active, "
            "       SUM(CASE WHEN s.was_idle = 1 THEN s.duration_seconds ELSE 0 END) as idle "
            "FROM usage_sessions s JOIN apps a ON s.app_id = a.id "
            "WHERE date(s.start_time) >= ?1 AND date(s.start_time) <= date(?1, '+6 days') "
            "  AND a.is_ignored = 0 "
            "GROUP BY day ORDER BY day");
    st.t(1, startDate);
    auto days = collectRows(st, [](Stmt& s) {
        return json{{"date", s.gets(0)}, {"active_seconds", s.geti(1)}, {"idle_seconds", s.geti(2)}};
    });

    Stmt appStmt(db_,
                 "SELECT COALESCE(a.display_name, a.app_name), a.executable_path, a.category, a.icon_data, "
                 "       SUM(s.duration_seconds) as total "
                 "FROM usage_sessions s JOIN apps a ON s.app_id = a.id "
                 "WHERE date(s.start_time) >= ?1 AND date(s.start_time) <= date(?1, '+6 days') "
                 "  AND s.was_idle = 0 AND a.is_ignored = 0 "
                 "GROUP BY a.id ORDER BY total DESC LIMIT 10");
    appStmt.t(1, startDate);
    auto topApps = collectRows(appStmt, [](Stmt& s) {
        return json{{"app_name", s.gets(0)},
                    {"executable_path", s.gets(1)},
                    {"category", s.gets(2)},
                    {"icon_data", jOptStr(s.getos(3))},
                    {"duration_seconds", s.geti(4)},
                    {"sessions", 0}};
    });

    return json{{"start_date", startDate}, {"days", days}, {"top_apps", topApps}};
}

json Database::getMonthlyUsage(int year, int month) {
    char startBuf[32], endBuf[32];
    std::snprintf(startBuf, sizeof startBuf, "%04d-%02d-01", year, month);
    std::snprintf(endBuf, sizeof endBuf, "%04d-%02d-%02d", month == 12 ? year + 1 : year,
                  month == 12 ? 1 : month + 1, 1);

    Stmt st(db_,
            "SELECT date(s.start_time) as day, "
            "       SUM(CASE WHEN s.was_idle = 0 THEN s.duration_seconds ELSE 0 END) as active "
            "FROM usage_sessions s JOIN apps a ON s.app_id = a.id "
            "WHERE date(s.start_time) >= ?1 AND date(s.start_time) < ?2 AND a.is_ignored = 0 "
            "GROUP BY day ORDER BY day");
    st.t(1, startBuf).t(2, endBuf);
    auto days = collectRows(st, [](Stmt& s) {
        return json{{"date", s.gets(0)}, {"active_seconds", s.geti(1)}};
    });
    return json{{"year", year}, {"month", month}, {"days", days}};
}

json Database::getHourlyHeatmap(const std::string& date) {
    Stmt st(db_,
            "SELECT s.start_time, s.end_time FROM usage_sessions s JOIN apps a ON s.app_id = a.id "
            "WHERE date(s.start_time) = ?1 AND s.was_idle = 0 AND a.is_ignored = 0");
    st.t(1, date);

    std::vector<int64_t> heatmap(24, 0);
    while (st.step()) {
        std::string startStr, endStr;
        try {
            startStr = st.gets(0);
            endStr = st.gets(1);  // NULL end_time -> row skipped, like Rust
        } catch (const RowError&) {
            continue;
        }
        auto startOpt = parseNaive(startStr);
        auto endOpt = parseNaive(endStr);
        if (!startOpt || !endOpt) continue;

        int64_t current = *startOpt;
        const int64_t end = *endOpt;
        while (current < end) {
            int64_t secOfDay = ((current % 86400) + 86400) % 86400;
            size_t hour = static_cast<size_t>(secOfDay / 3600);
            int64_t nextHour = current - (((current % 3600) + 3600) % 3600) + 3600;
            int64_t segmentEnd = end < nextHour ? end : nextHour;
            heatmap[hour] += segmentEnd - current;
            current = segmentEnd;
        }
    }
    return json{{"date", date}, {"hours", heatmap}};
}

json Database::getTimeline(const std::string& date) {
    Stmt st(db_,
            "SELECT COALESCE(a.display_name, a.app_name), a.executable_path, a.category, a.icon_data, "
            "       s.window_title, s.start_time, s.end_time, s.duration_seconds, s.was_idle "
            "FROM usage_sessions s JOIN apps a ON s.app_id = a.id "
            "WHERE date(s.start_time) = ?1 AND a.is_ignored = 0 "
            "ORDER BY s.start_time ASC");
    st.t(1, date);
    auto sessions = collectRows(st, [](Stmt& s) {
        return json{{"app_name", s.gets(0)},
                    {"executable_path", s.gets(1)},
                    {"category", s.gets(2)},
                    {"icon_data", jOptStr(s.getos(3))},
                    {"window_title", jOptStr(s.getos(4))},
                    {"start_time", s.gets(5)},
                    {"end_time", jOptStr(s.getos(6))},
                    {"duration_seconds", s.geti(7)},
                    {"was_idle", s.getb(8)}};
    });
    return json{{"date", date}, {"sessions", sessions}};
}

std::vector<json> Database::getSessionsRange(const std::string& start, const std::string& end) {
    Stmt st(db_,
            "SELECT COALESCE(a.display_name, a.app_name), a.executable_path, a.category, "
            "       s.window_title, s.start_time, s.end_time, s.duration_seconds, s.was_idle "
            "FROM usage_sessions s JOIN apps a ON s.app_id = a.id "
            "WHERE date(s.start_time) >= ?1 AND date(s.start_time) <= ?2 AND a.is_ignored = 0 "
            "ORDER BY s.start_time ASC");
    st.t(1, start).t(2, end);
    return collectRows(st, [](Stmt& s) {
        return json{{"app_name", s.gets(0)},
                    {"executable_path", s.gets(1)},
                    {"category", s.gets(2)},
                    {"window_title", jOptStr(s.getos(3))},
                    {"start_time", s.gets(4)},
                    {"end_time", jOptStr(s.getos(5))},
                    {"duration_seconds", s.geti(6)},
                    {"was_idle", s.getb(7)}};
    });
}

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------

json Database::getSettings() {
    Stmt st(db_,
            "SELECT polling_interval_ms, idle_threshold_minutes, launch_on_startup, start_minimized, "
            "       notification_enabled, daily_goal_minutes FROM settings WHERE id = 1");
    if (!st.step()) throw DbError("Query returned no rows");
    try {
        return json{{"polling_interval_ms", st.geti(0)},
                    {"idle_threshold_minutes", st.geti(1)},
                    {"launch_on_startup", st.getb(2)},
                    {"start_minimized", st.getb(3)},
                    {"notification_enabled", st.getb(4)},
                    {"daily_goal_minutes", st.geti(5)}};
    } catch (const RowError&) {
        throw DbError("Invalid column type");
    }
}

void Database::updateSettings(const json& settings) {
    // Fallback values for malformed fields intentionally mirror the Rust build
    // (e.g. polling -> 500, idle -> 1, start_minimized -> false).
    auto asInt = [&](const char* key, int64_t fallback) -> int64_t {
        const json& v = settings.at(key);
        return v.is_number_integer() ? v.get<int64_t>() : fallback;
    };
    auto asBool = [&](const char* key, bool fallback) -> bool {
        const json& v = settings.at(key);
        return v.is_boolean() ? v.get<bool>() : fallback;
    };
    auto setInt = [&](const char* col, int64_t value) {
        Stmt st(db_, std::string("UPDATE settings SET ") + col + " = ?1 WHERE id = 1");
        st.i(1, value);
        st.run();
    };

    if (!settings.is_object()) return;
    if (settings.contains("polling_interval_ms")) setInt("polling_interval_ms", asInt("polling_interval_ms", 500));
    if (settings.contains("idle_threshold_minutes")) setInt("idle_threshold_minutes", asInt("idle_threshold_minutes", 1));
    if (settings.contains("launch_on_startup")) setInt("launch_on_startup", asBool("launch_on_startup", true));
    if (settings.contains("start_minimized")) setInt("start_minimized", asBool("start_minimized", false));
    if (settings.contains("notification_enabled")) setInt("notification_enabled", asBool("notification_enabled", true));
    if (settings.contains("daily_goal_minutes")) setInt("daily_goal_minutes", asInt("daily_goal_minutes", 480));
}

bool Database::isNotificationEnabled() {
    try {
        Stmt st(db_, "SELECT notification_enabled FROM settings WHERE id = 1");
        return queryOneInt(st) != 0;
    } catch (...) {
        return true;
    }
}

int64_t Database::getPollingInterval() {
    try {
        Stmt st(db_, "SELECT polling_interval_ms FROM settings WHERE id = 1");
        return queryOneInt(st);
    } catch (...) {
        return 1000;
    }
}

int64_t Database::getIdleThreshold() {
    try {
        Stmt st(db_, "SELECT idle_threshold_minutes FROM settings WHERE id = 1");
        return queryOneInt(st);
    } catch (...) {
        return 5;
    }
}

// ---------------------------------------------------------------------------
// Reset
// ---------------------------------------------------------------------------

void Database::resetTrackingData() {
    exec("DELETE FROM usage_sessions");
    exec("DELETE FROM apps");
}

void Database::factoryReset() {
    resetTrackingData();
    exec("DELETE FROM settings");
    exec("INSERT OR IGNORE INTO settings (id) VALUES (1)");
}

}  // namespace wintrack
