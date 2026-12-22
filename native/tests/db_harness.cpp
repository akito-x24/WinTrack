// Phase 1 test harness for the portable core (database + export).
// Each check encodes behaviour read directly from the Rust v2.4.0 code.
#include <sqlite3.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>

#include "database.h"
#include "export.h"

using namespace wintrack;
namespace fs = std::filesystem;

static int g_pass = 0, g_fail = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (cond) { ++g_pass; }                                                  \
        else { ++g_fail; std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
    } while (0)

#define CHECK_THROWS(expr)                                                       \
    do {                                                                         \
        bool threw = false;                                                      \
        try { expr; } catch (const DbError&) { threw = true; }                   \
        CHECK(threw);                                                            \
    } while (0)


// Run one test group; an exception is reported as a failure with its message (instead of aborting).
#define RUN(fn)                                                                        \
    do {                                                                               \
        try { fn(); }                                                                  \
        catch (const std::exception& e) { ++g_fail; std::printf("  EXCEPTION in %s: %s\n", #fn, e.what()); } \
        catch (...) { ++g_fail; std::printf("  EXCEPTION in %s: unknown\n", #fn); }    \
    } while (0)

// Temporary folder that deletes itself when it goes out of scope. It is declared BEFORE the databases
// that live inside it, so those are destroyed (closed) first: Windows refuses to delete a file that is
// still open, which used to make the tests abort there.
struct TempDir : fs::path {
    explicit TempDir(fs::path p) : fs::path(std::move(p)) {}
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    ~TempDir() { std::error_code ec; fs::remove_all(*this, ec); }
};

static TempDir tmpDir() {
    fs::path p = fs::temp_directory_path() / ("wintrack_test_" + std::to_string(std::rand()));
    std::error_code ec;
    fs::remove_all(p, ec);
    fs::create_directories(p);
    return TempDir(std::move(p));
}

static void rawExec(const std::string& path, const std::string& sql) {
    sqlite3* db = nullptr;
    sqlite3_open(path.c_str(), &db);
    char* err = nullptr;
    sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &err);
    if (err) { std::printf("  rawExec error: %s\n", err); sqlite3_free(err); }
    sqlite3_close(db);
}

static int64_t rawInt(const std::string& path, const std::string& sql) {
    sqlite3* db = nullptr;
    sqlite3_open(path.c_str(), &db);
    sqlite3_stmt* st = nullptr;
    sqlite3_prepare_v2(db, sql.c_str(), -1, &st, nullptr);
    int64_t v = -1;
    if (sqlite3_step(st) == SQLITE_ROW) v = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    sqlite3_close(db);
    return v;
}

static std::string slurp(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// ---------------------------------------------------------------------------

static void testPureHelpers() {
    std::puts("pure helpers");
    CHECK(std::string(autoCategorize("Code.exe", "C:\\x\\Code.exe")) == "Development");
    CHECK(std::string(autoCategorize("Notepad", "C:\\Windows\\cmd.exe")) == "Development");  // path rule
    CHECK(std::string(autoCategorize("Calculator", "")) == "Tools");
    CHECK(std::string(autoCategorize("Slack", "")) == "Productive");
    CHECK(std::string(autoCategorize("Spotify.exe", "")) == "Entertainment");
    CHECK(std::string(autoCategorize("Steam", "")) == "Gaming");
    CHECK(std::string(autoCategorize("Discord", "")) == "Social");
    CHECK(std::string(autoCategorize("Google Chrome", "")) == "Productive");
    CHECK(std::string(autoCategorize("Totally Unknown", "")) == "Other");

    CHECK(autoIgnoreApp("explorer.exe", ""));
    CHECK(autoIgnoreApp("ApplicationFrameHost.exe", ""));
    CHECK(autoIgnoreApp("X", "C:\\Windows\\SystemApps\\Foo\\a.exe"));
    CHECK(!autoIgnoreApp("chrome.exe", "C:\\chrome.exe"));

    CHECK(!normalizeDailyLimit(std::nullopt).has_value());
    CHECK(!normalizeDailyLimit(0).has_value());
    CHECK(*normalizeDailyLimit(15) == 15);
    CHECK(*normalizeDailyLimit(1440) == 1440);
    CHECK_THROWS(normalizeDailyLimit(10));
    CHECK_THROWS(normalizeDailyLimit(20));
    CHECK_THROWS(normalizeDailyLimit(1455));
    CHECK_THROWS(normalizeDailyLimit(-15));

    CHECK(normalizeReminderInterval(0) == 0);
    CHECK(normalizeReminderInterval(1) == 1);
    CHECK(normalizeReminderInterval(1440) == 1440);
    CHECK_THROWS(normalizeReminderInterval(-1));
    CHECK_THROWS(normalizeReminderInterval(1441));

    CHECK(seemsUwpPackageId("Microsoft.WindowsCalculator_8wekyb3d8bbwe!App"));
    CHECK(!seemsUwpPackageId("C:\\a!b\\c.exe"));
    CHECK(isWindowsAppsExecutablePath("C:\\Program Files\\WindowsApps\\X\\x.exe"));
}

static void testMigrationFresh() {
    std::puts("migration: fresh db + idempotent reopen");
    auto d = tmpDir();
    auto path = (d / "sub" / "wintrack.db").string();  // parent dir must be auto-created
    { Database db(path); }
    { Database db(path); }  // second open must not fail
    CHECK(rawInt(path, "SELECT COUNT(*) FROM pragma_table_info('apps') WHERE name='soft_lock_enabled'") == 1);
    CHECK(rawInt(path, "SELECT COUNT(*) FROM pragma_table_info('apps') WHERE name='last_reminder_usage_seconds'") == 1);
    CHECK(rawInt(path, "SELECT COUNT(*) FROM settings") == 1);
    CHECK(rawInt(path, "SELECT COUNT(*) FROM migrations WHERE name='refresh_icons_v2'") == 1);
}

static void testMigrationLegacy() {
    std::puts("migration: legacy schema upgrade");
    auto d = tmpDir();
    auto path = (d / "old.db").string();
    // Old schema: has icon_path, no display_name / limits / ignore flags; settings without start_minimized.
    rawExec(path, R"SQL(
        CREATE TABLE apps (id INTEGER PRIMARY KEY AUTOINCREMENT, app_name TEXT NOT NULL,
            executable_path TEXT NOT NULL UNIQUE, category TEXT NOT NULL DEFAULT 'Other',
            icon_path TEXT, icon_data TEXT, first_seen TEXT NOT NULL DEFAULT (datetime('now')));
        CREATE TABLE usage_sessions (id INTEGER PRIMARY KEY AUTOINCREMENT, app_id INTEGER NOT NULL,
            window_title TEXT, start_time TEXT NOT NULL, end_time TEXT,
            duration_seconds INTEGER NOT NULL DEFAULT 0, was_idle INTEGER NOT NULL DEFAULT 0);
        CREATE TABLE settings (id INTEGER PRIMARY KEY DEFAULT 1,
            polling_interval_ms INTEGER NOT NULL DEFAULT 1000,
            idle_threshold_minutes INTEGER NOT NULL DEFAULT 5,
            launch_on_startup INTEGER NOT NULL DEFAULT 1,
            notification_enabled INTEGER NOT NULL DEFAULT 1,
            daily_goal_minutes INTEGER NOT NULL DEFAULT 480);
        INSERT INTO settings (id) VALUES (1);
        INSERT INTO apps (app_name, executable_path, icon_path, icon_data) VALUES
            ('Notepad.exe', 'C:\n\notepad.exe', 'x.png', 'AAAA'),
            ('explorer.exe', 'C:\Windows\explorer.exe', NULL, NULL),
            ('Tool', 'C:\t\tool', NULL, NULL);
    )SQL");
    {
        Database db(path);
        auto apps = db.getAllApps();
        CHECK(apps.size() == 3);
        for (auto& a : apps) {
            if (a["app_name"] == "Notepad.exe") {
                CHECK(a["display_name"] == "Notepad");           // .exe stripped
                CHECK(a["icon_data"].is_null());                  // refresh_icons_v2 cleared icons
                CHECK(a["reminder_interval_minutes"] == 15);
                CHECK(a["is_ignored"] == false);
            }
            if (a["app_name"] == "explorer.exe") CHECK(a["is_ignored"] == true);  // seeded ignore list
            if (a["app_name"] == "Tool") CHECK(a["display_name"] == "Tool");
        }
        CHECK(db.getSettings()["start_minimized"] == true);
    }
    CHECK(rawInt(path, "SELECT COUNT(*) FROM pragma_table_info('apps') WHERE name='icon_path'") == 0);
}

static void testAppsAndLimits() {
    std::puts("apps, limits, notifications");
    auto d = tmpDir();
    PlatformHooks hooks;
    hooks.friendlyName = [](const std::string& p) -> std::optional<std::string> {
        if (p == "C:\\apps\\code.exe") return std::string("Visual Studio Code");
        return std::nullopt;
    };
    int iconCalls = 0;
    hooks.extractIconBase64 = [&](const std::string&) -> std::optional<std::string> {
        ++iconCalls;
        return std::string("ICON");
    };
    Database db((d / "t.db").string(), hooks);

    auto [id1, ign1] = db.upsertApp("code.exe", "C:\\apps\\code.exe");
    auto [id1b, ign1b] = db.upsertApp("code.exe", "C:\\apps\\code.exe");
    CHECK(id1 == id1b);
    CHECK(!ign1 && !ign1b);
    CHECK(iconCalls == 1);  // second upsert: icon cached, no re-extract
    CHECK(db.getAppDisplayName(id1) == "Visual Studio Code");

    auto [id2, ign2] = db.upsertApp("explorer.exe", "C:\\Windows\\explorer.exe");
    CHECK(ign2);
    CHECK(db.isAppIgnored("C:\\Windows\\explorer.exe"));
    CHECK(!db.isAppIgnored("C:\\does\\not\\exist.exe"));
    (void)id2;

    // display name without friendly name: ".exe" stripped
    auto [id3, ign3] = db.upsertApp("foo.exe", "C:\\foo.exe");
    CHECK(db.getAppDisplayName(id3) == "foo");
    (void)ign3;

    // rename
    db.updateAppDisplayName(id1, "  My Editor  ");
    CHECK(db.getAppDisplayName(id1) == "My Editor");
    CHECK_THROWS(db.updateAppDisplayName(id1, "   "));

    // limits
    CHECK(!db.getAppLimitStatus(id1).has_value());
    db.updateAppDailyLimit(id1, 60);
    auto ls = db.getAppLimitStatus(id1);
    CHECK(ls.has_value() && ls->first == 0 && ls->second == 60);
    CHECK_THROWS(db.updateAppDailyLimit(id1, 7));
    db.updateAppDailyLimit(id1, 0);
    CHECK(!db.getAppLimitStatus(id1).has_value());

    // reminder interval: 0 = off, otherwise 1..1440 minutes; negative / too large rejected
    CHECK(db.getAppReminderInterval(id1) == 15);
    db.updateAppReminderInterval(id1, 30);
    CHECK(db.getAppReminderInterval(id1) == 30);
    db.updateAppReminderInterval(id1, 0);
    CHECK(db.getAppReminderInterval(id1) == 0);
    db.updateAppReminderInterval(id1, 1440);
    CHECK(db.getAppReminderInterval(id1) == 1440);
    CHECK_THROWS(db.updateAppReminderInterval(id1, -5));
    CHECK_THROWS(db.updateAppReminderInterval(id1, -1));
    CHECK_THROWS(db.updateAppReminderInterval(id1, 1441));
    CHECK(db.getAppReminderInterval(id1) == 1440);   // rejected values leave the old value untouched
    db.updateAppReminderInterval(id1, 30);

    // notification gating
    CHECK(db.shouldSendLimitNotification(id1, "2026-10-31"));
    db.markLimitNotificationSent(id1, "2026-10-31");
    CHECK(!db.shouldSendLimitNotification(id1, "2026-10-31"));
    CHECK(db.shouldSendLimitNotification(id1, "2026-11-01"));
    CHECK(db.shouldSendLimitNotification(99999, "x"));  // unknown id -> true (Rust Err branch)

    CHECK(db.shouldSendReminder(id1, 1800, 30));
    db.markReminderSent(id1, 1800);
    CHECK(!db.shouldSendReminder(id1, 1800 + 29 * 60, 30));
    CHECK(db.shouldSendReminder(id1, 1800 + 30 * 60, 30));

    // soft lock flags/counter
    CHECK(!db.isSoftLockEnabled(id1));
    db.setAppSoftLockEnabled(id1, true);
    CHECK(db.isSoftLockEnabled(id1));
    db.incrementSoftLockCounter(id1);
    db.incrementSoftLockCounter(id1);
    CHECK(db.getSoftLockCounter(id1) == 2);
    db.resetSoftLockCounter(id1);
    CHECK(db.getSoftLockCounter(id1) == 0);

    auto details = db.getAppSoftLockDetails(id1);
    CHECK(details.first == "My Editor" && details.second == std::string("ICON"));

    db.updateAppCategory(id1, "Study");
    db.setAppIgnored(id3, true);
    auto all = db.getAllApps();
    for (auto& a : all)
        if (a["id"] == id1) {
            CHECK(a["category"] == "Study");
            CHECK(a["soft_lock_enabled"] == true);
            CHECK(a["daily_limit_minutes"].is_null());
        }
}

static void testStats() {
    std::puts("stats queries");
    auto d = tmpDir();
    Database db((d / "t.db").string());
    auto [a, ia] = db.upsertApp("code.exe", "C:\\code.exe");
    auto [b, ib] = db.upsertApp("spotify.exe", "C:\\spotify.exe");
    auto [c, ic] = db.upsertApp("explorer.exe", "C:\\Windows\\explorer.exe");  // ignored
    (void)ia; (void)ib; (void)ic;

    db.insertSession(a, "main.cpp", "2026-10-30T10:00:00", "2026-10-30T10:30:00", 1800, false);
    db.insertSession(a, "x.cpp", "2026-10-30T11:00:00", "2026-10-30T11:10:00", 600, false);
    db.insertSession(b, "song", "2026-10-30T12:00:00", "2026-10-30T12:20:00", 1200, false);
    db.insertSession(c, "shell", "2026-10-30T13:00:00", "2026-10-30T13:50:00", 3000, false);  // ignored app
    db.insertSession(a, "idle", "2026-10-30T14:00:00", "2026-10-30T14:05:00", 300, true);
    db.insertSession(a, "next", "2026-10-31T09:00:00", "2026-10-31T09:10:00", 600, false);
    db.insertSession(a, "dec", "2026-12-15T09:00:00", "2026-12-15T09:10:00", 600, false);

    auto day = db.getDailyUsage("2026-10-30");
    CHECK(day["date"] == "2026-10-30");
    CHECK(day["total_active_seconds"] == 3600);
    CHECK(day["total_idle_seconds"] == 300);
    CHECK(day["apps"].size() == 2);
    CHECK(day["apps"][0]["app_name"] == "code");       // sorted by total desc, display_name used
    CHECK(day["apps"][0]["duration_seconds"] == 2400);
    CHECK(day["apps"][0]["sessions"] == 2);
    CHECK(day["categories"].size() == 2);
    CHECK(day["categories"][0]["category"] == "Development");

    auto week = db.getWeeklyUsage("2026-10-26");
    CHECK(week["start_date"] == "2026-10-26");
    CHECK(week["days"].size() == 2);
    CHECK(week["days"][0]["date"] == "2026-10-30");
    CHECK(week["days"][0]["active_seconds"] == 3600);
    CHECK(week["days"][0]["idle_seconds"] == 300);
    CHECK(week["top_apps"][0]["sessions"] == 0);

    auto oct = db.getMonthlyUsage(2026, 10);
    CHECK(oct["days"].size() == 2 && oct["year"] == 2026 && oct["month"] == 10);
    auto dec = db.getMonthlyUsage(2026, 12);  // Dec -> Jan rollover branch
    CHECK(dec["days"].size() == 1);

    auto tl = db.getTimeline("2026-10-30");
    CHECK(tl["sessions"].size() == 4);  // includes idle session, excludes ignored app
    CHECK(tl["sessions"][0]["start_time"] == "2026-10-30T10:00:00");
    CHECK(tl["sessions"][3]["was_idle"] == true);

    auto range = db.getSessionsRange("2026-10-30", "2026-10-31");
    CHECK(range.size() == 5);

    CHECK(db.get30DayAverage() >= 0);

    // heatmap crossing hour boundaries: 10:50:00 -> 12:10:00
    db.insertSession(b, "long", "2026-11-02T10:50:00", "2026-11-02T12:10:00", 4800, false);
    auto hm = db.getHourlyHeatmap("2026-11-02");
    CHECK(hm["hours"].size() == 24);
    CHECK(hm["hours"][10] == 600);
    CHECK(hm["hours"][11] == 3600);
    CHECK(hm["hours"][12] == 600);
    CHECK(hm["hours"][9] == 0);

    // corrupt/NULL end_time rows are skipped, not fatal
    {
        sqlite3* raw = nullptr;
        sqlite3_open((d / "t.db").string().c_str(), &raw);
        sqlite3_exec(raw,
                     "INSERT INTO usage_sessions (app_id, window_title, start_time, end_time, duration_seconds) "
                     "VALUES (1, 'bad', '2026-11-03T10:00:00', NULL, 5)",
                     nullptr, nullptr, nullptr);
        sqlite3_exec(raw,
                     "INSERT INTO usage_sessions (app_id, window_title, start_time, end_time, duration_seconds) "
                     "VALUES (1, 'bad2', '2026-11-03T11:00:00', 'garbage', 5)",
                     nullptr, nullptr, nullptr);
        sqlite3_close(raw);
    }
    auto hm2 = db.getHourlyHeatmap("2026-11-03");
    int64_t sum = 0;
    for (auto& h : hm2["hours"]) sum += h.get<int64_t>();
    CHECK(sum == 0);
    CHECK(db.getTimeline("2026-11-03")["sessions"].size() == 2);  // NULL end_time is legal here
}

static void testSettings() {
    std::puts("settings");
    auto d = tmpDir();
    Database db((d / "t.db").string());
    auto s = db.getSettings();
    CHECK(s["polling_interval_ms"] == 1000);
    CHECK(s["idle_threshold_minutes"] == 5);
    CHECK(s["launch_on_startup"] == true);
    CHECK(s["start_minimized"] == true);
    CHECK(s["notification_enabled"] == true);
    CHECK(s["daily_goal_minutes"] == 480);

    db.updateSettings(json{{"polling_interval_ms", 2000}, {"start_minimized", false}});
    s = db.getSettings();
    CHECK(s["polling_interval_ms"] == 2000);
    CHECK(s["start_minimized"] == false);
    CHECK(s["idle_threshold_minutes"] == 5);  // untouched

    // malformed values fall back exactly like the Rust build
    db.updateSettings(json{{"polling_interval_ms", "oops"}, {"idle_threshold_minutes", 1.5},
                           {"start_minimized", "yes"}, {"launch_on_startup", 3}});
    s = db.getSettings();
    CHECK(s["polling_interval_ms"] == 500);
    CHECK(s["idle_threshold_minutes"] == 1);
    CHECK(s["start_minimized"] == false);
    CHECK(s["launch_on_startup"] == true);

    CHECK(db.isNotificationEnabled());                                   // default on
    db.updateSettings(json{{"notification_enabled", false}});
    CHECK(!db.isNotificationEnabled());
    db.updateSettings(json{{"notification_enabled", true}});
    CHECK(db.isNotificationEnabled());

    CHECK(db.getPollingInterval() == 500);
    CHECK(db.getIdleThreshold() == 1);
}

static void testReset() {
    std::puts("reset");
    auto d = tmpDir();
    Database db((d / "t.db").string());
    auto [a, ig] = db.upsertApp("code.exe", "C:\\code.exe");
    (void)ig;
    db.insertSession(a, "t", "2026-10-30T10:00:00", "2026-10-30T10:01:00", 60, false);
    db.updateAppDailyLimit(a, 30);
    db.updateSettings(json{{"polling_interval_ms", 3000}});

    db.resetTrackingData();
    CHECK(db.getAllApps().empty());            // apps wiped too (audit item, preserved)
    CHECK(db.getSettings()["polling_interval_ms"] == 3000);

    db.factoryReset();
    CHECK(db.getSettings()["polling_interval_ms"] == 1000);
}

static void testExport() {
    std::puts("export");
    auto d = tmpDir();
    Database db((d / "t.db").string());
    auto [a, ig] = db.upsertApp("code.exe", "C:\\code.exe");
    (void)ig;
    db.insertSession(a, "say \"hi\", world", "2026-10-30T10:00:00", "2026-10-30T10:01:00", 60, false);
    db.insertSession(a, "line1\nline2", "2026-10-30T11:00:00", "2026-10-30T11:01:00", 60, true);

    CHECK(csvField("plain") == "plain");
    CHECK(csvField("a,b") == "\"a,b\"");
    CHECK(csvField("a\"b") == "\"a\"\"b\"");

    auto csvPath = (d / "out" / "e.csv").string();  // parent auto-created
    CHECK(exportData(db, "csv", "2026-10-30", "2026-10-30", csvPath) == csvPath);
    std::string csv = slurp(csvPath);
    CHECK(csv.rfind("app_name,executable_path,category,window_title,start_time,end_time,duration_seconds,was_idle\n", 0) == 0);
    CHECK(csv.find("\"say \"\"hi\"\", world\"") != std::string::npos);
    CHECK(csv.find("\"line1\nline2\"") != std::string::npos);
    CHECK(csv.find(",60,false\n") != std::string::npos);
    CHECK(csv.find(",60,true\n") != std::string::npos);

    auto jsonPath = (d / "e.json").string();
    exportData(db, "json", "2026-10-30", "2026-10-30", jsonPath);
    auto parsed = json::parse(slurp(jsonPath));
    CHECK(parsed.is_array() && parsed.size() == 2);
    CHECK(parsed[0]["window_title"] == "say \"hi\", world");

    auto emptyPath = (d / "empty.json").string();
    exportData(db, "json", "2000-01-01", "2000-01-02", emptyPath);
    CHECK(slurp(emptyPath) == "[]");

    CHECK_THROWS(exportData(db, "xml", "2026-10-30", "2026-10-30", (d / "x.xml").string()));
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    RUN(testPureHelpers);
    RUN(testMigrationFresh);
    RUN(testMigrationLegacy);
    RUN(testAppsAndLimits);
    RUN(testStats);
    RUN(testSettings);
    RUN(testReset);
    RUN(testExport);
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
