// Phase 3 tests: the 27 backend commands, the JSON IPC protocol and the work queue.
#include <atomic>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <sstream>

#include "ipc.h"
#include "tracker.h"

using namespace wintrack;
namespace fs = std::filesystem;

static int g_pass = 0, g_fail = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (cond) { ++g_pass; }                                                       \
        else { ++g_fail; std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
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
    fs::path p = fs::temp_directory_path() / ("wintrack_p3_" + std::to_string(std::rand()));
    std::error_code ec;
    fs::remove_all(p, ec);
    fs::create_directories(p);
    return TempDir(std::move(p));
}

// Returns the error message, or "" if the call succeeded.
static std::string errorOf(CommandRouter& r, const std::string& cmd, const json& args) {
    try { r.invoke(cmd, args); return ""; } catch (const CommandError& e) { return e.what(); }
}

static std::string realLocalDate() { return TrackerClock::system().localDate(); }

struct Fixture {
    TempDir dir = tmpDir();   // first member = destroyed last, after the database closed
    AppState state{(dir / "t.db").string()};
    std::mutex mtx;
    std::vector<std::string> closed;
    bool closeThrows = false;
    CommandRouter router{state, mtx, CommandServices{
        [this](const std::string& n) { if (closeThrows) throw std::runtime_error("taskkill failed"); closed.push_back(n); },
        [] { return std::string("2026-10-31"); }}};
};

static void testAllCommandsExist() {
    std::puts("router: all 27 commands registered");
    Fixture f;
    const char* names[] = {
        "get_today_stats", "get_daily_usage", "get_weekly_usage", "get_monthly_usage", "get_app_list",
        "update_app_category", "update_app_display_name", "set_app_ignored", "update_app_daily_limit",
        "update_app_reminder_interval", "set_app_soft_lock_enabled", "get_hourly_heatmap", "get_settings",
        "update_settings", "pause_tracking", "resume_tracking", "is_tracking_paused", "export_data",
        "get_30_day_average", "get_timeline", "close_process", "grant_app_more_time",
        "finish_soft_lock_warning", "get_soft_lock_app_details", "get_current_session",
        "reset_tracking_data", "factory_reset"};
    int n = 0;
    for (const char* c : names) { CHECK(f.router.hasCommand(c)); ++n; }
    CHECK(n == 27);
    CHECK(errorOf(f.router, "nope", json::object()) == "Command nope not found");
}

static void testStatsAndApps() {
    std::puts("router: stats + per-app commands");
    Fixture f;
    auto [id, ig] = f.state.db.upsertApp("code.exe", "C:\\code.exe");
    (void)ig;
    std::string today = realLocalDate();
    f.state.db.insertSession(id, "w", today + "T10:00:00", today + "T10:30:00", 1800, false);

    auto today_ = f.router.invoke("get_today_stats", json::object());
    CHECK(today_["total_active_seconds"] == 1800 && today_["date"] == today);
    CHECK(f.router.invoke("get_daily_usage", {{"date", today}})["apps"].size() == 1);
    CHECK(f.router.invoke("get_weekly_usage", {{"startDate", today}})["days"].size() == 1);
    CHECK(f.router.invoke("get_monthly_usage", {{"year", 2026}, {"month", 10}})["month"] == 10);
    CHECK(f.router.invoke("get_hourly_heatmap", {{"date", today}})["hours"].size() == 24);
    CHECK(f.router.invoke("get_hourly_heatmap", {{"date", today}})["hours"][10] == 1800);
    CHECK(f.router.invoke("get_timeline", {{"date", today}})["sessions"].size() == 1);
    CHECK(f.router.invoke("get_30_day_average", json::object()).is_number_integer());

    auto apps = f.router.invoke("get_app_list", json::object());
    CHECK(apps.size() == 1 && apps[0]["id"] == id && apps[0]["today_seconds"] == 1800);

    CHECK(f.router.invoke("update_app_category", {{"appId", id}, {"category", "Study"}}).is_null());
    CHECK(f.router.invoke("get_app_list", json::object())[0]["category"] == "Study");
    CHECK(f.router.invoke("update_app_display_name", {{"appId", id}, {"displayName", " Editor "}}).is_null());
    CHECK(f.router.invoke("get_app_list", json::object())[0]["display_name"] == "Editor");
    CHECK(errorOf(f.router, "update_app_display_name", {{"appId", id}, {"displayName", "  "}}) == "Display name cannot be empty");
    f.router.invoke("set_app_ignored", {{"appId", id}, {"ignored", true}});
    CHECK(f.router.invoke("get_app_list", json::object())[0]["is_ignored"] == true);
    CHECK(f.router.invoke("get_daily_usage", {{"date", today}})["apps"].empty());
    f.router.invoke("set_app_ignored", {{"appId", id}, {"ignored", false}});

    f.router.invoke("update_app_daily_limit", {{"appId", id}, {"limitMinutes", 60}});
    CHECK(f.router.invoke("get_app_list", json::object())[0]["daily_limit_minutes"] == 60);
    f.router.invoke("update_app_daily_limit", {{"appId", id}, {"limitMinutes", nullptr}});   // null clears
    CHECK(f.router.invoke("get_app_list", json::object())[0]["daily_limit_minutes"].is_null());
    f.router.invoke("update_app_daily_limit", {{"appId", id}, {"limitMinutes", 30}});
    f.router.invoke("update_app_daily_limit", {{"appId", id}});                              // missing == None
    CHECK(f.router.invoke("get_app_list", json::object())[0]["daily_limit_minutes"].is_null());
    CHECK(errorOf(f.router, "update_app_daily_limit", {{"appId", id}, {"limitMinutes", 7}}).find("15-minute increment") != std::string::npos);

    f.router.invoke("update_app_reminder_interval", {{"appId", id}, {"intervalMinutes", 30}});
    CHECK(f.router.invoke("get_app_list", json::object())[0]["reminder_interval_minutes"] == 30);
    f.router.invoke("update_app_reminder_interval", {{"appId", id}, {"intervalMinutes", 0}});   // "Off"
    CHECK(f.router.invoke("get_app_list", json::object())[0]["reminder_interval_minutes"] == 0);
    CHECK(errorOf(f.router, "update_app_reminder_interval", {{"appId", id}, {"intervalMinutes", -5}}).find("between 1 and 1440") != std::string::npos);
    CHECK(errorOf(f.router, "update_app_reminder_interval", {{"appId", id}, {"intervalMinutes", 5000}}).find("between 1 and 1440") != std::string::npos);
    CHECK(f.router.invoke("get_app_list", json::object())[0]["reminder_interval_minutes"] == 0);
    f.router.invoke("set_app_soft_lock_enabled", {{"appId", id}, {"enabled", true}});
    CHECK(f.router.invoke("get_app_list", json::object())[0]["soft_lock_enabled"] == true);
}

static void testSettingsAndState() {
    std::puts("router: settings, pause/resume, session, soft lock");
    Fixture f;
    CHECK(f.router.invoke("get_settings", json::object())["polling_interval_ms"] == 1000);
    f.router.invoke("update_settings", {{"settings", {{"polling_interval_ms", 2500}, {"notification_enabled", false}}}});
    auto s = f.router.invoke("get_settings", json::object());
    CHECK(s["polling_interval_ms"] == 2500 && s["notification_enabled"] == false);

    CHECK(f.router.invoke("is_tracking_paused", json::object()) == false);
    f.router.invoke("pause_tracking", json::object());
    CHECK(f.router.invoke("is_tracking_paused", json::object()) == true && f.state.paused);
    f.router.invoke("resume_tracking", json::object());
    CHECK(f.router.invoke("is_tracking_paused", json::object()) == false);

    auto cur = f.router.invoke("get_current_session", json::object());
    CHECK(cur["current_app"].is_null() && cur["session_start"].is_null() && cur["is_idle"] == false);
    f.state.currentApp = "x.exe"; f.state.sessionStart = "2026-10-31T10:00:00"; f.state.isIdle = true;
    cur = f.router.invoke("get_current_session", json::object());
    CHECK(cur["current_app"] == "x.exe" && cur["session_start"] == "2026-10-31T10:00:00" && cur["is_idle"] == true);

    // soft lock: grant adds 300 s for "today" (injected clock), prunes old days, clears the active flag
    auto [id, ig] = f.state.db.upsertApp("game.exe", "C:\\game.exe");
    (void)ig;
    f.state.softLockExtensions[{id, "2000-01-01"}] = 5;
    f.state.markSoftLockActive(id);
    f.router.invoke("grant_app_more_time", {{"appId", id}});
    CHECK(f.state.softLockExtensionSeconds(id, "2026-10-31") == 300);
    CHECK(f.state.softLockExtensions.count({id, "2000-01-01"}) == 0);
    CHECK(!f.state.hasActiveSoftLock(id));
    f.router.invoke("grant_app_more_time", {{"appId", id}});
    CHECK(f.state.softLockExtensionSeconds(id, "2026-10-31") == 600);

    f.state.markSoftLockActive(id);
    f.router.invoke("finish_soft_lock_warning", {{"appId", id}});
    CHECK(!f.state.hasActiveSoftLock(id));

    auto det = f.router.invoke("get_soft_lock_app_details", {{"appId", id}});
    CHECK(det["display_name"] == "game" && det["icon_data"].is_null());
    CHECK(!errorOf(f.router, "get_soft_lock_app_details", {{"appId", 9999}}).empty());
}

static void testExportAndResets() {
    std::puts("router: export, reset, factory reset, close_process");
    Fixture f;
    auto [id, ig] = f.state.db.upsertApp("code.exe", "C:\\code.exe");
    (void)ig;
    f.state.db.insertSession(id, "t", "2026-10-30T10:00:00", "2026-10-30T10:01:00", 60, false);
    std::string out = (f.dir / "out" / "e.csv").string();
    auto r = f.router.invoke("export_data", {{"format", "csv"}, {"startDate", "2026-10-30"}, {"endDate", "2026-10-30"}, {"outputPath", out}});
    CHECK(r == out && fs::exists(out));
    CHECK(errorOf(f.router, "export_data", {{"format", "xml"}, {"startDate", "a"}, {"endDate", "b"}, {"outputPath", out}}) == "Unsupported format: xml");

    f.router.invoke("update_settings", {{"settings", {{"polling_interval_ms", 3000}}}});
    f.router.invoke("reset_tracking_data", json::object());
    CHECK(f.router.invoke("get_app_list", json::object()).empty());
    CHECK(f.router.invoke("get_settings", json::object())["polling_interval_ms"] == 3000);
    f.router.invoke("factory_reset", json::object());
    CHECK(f.router.invoke("get_settings", json::object())["polling_interval_ms"] == 1000);

    CHECK(f.router.invoke("close_process", {{"processName", "notepad.exe"}}).is_null());
    CHECK(f.closed.size() == 1 && f.closed[0] == "notepad.exe");
    f.closeThrows = true;
    CHECK(errorOf(f.router, "close_process", {{"processName", "x.exe"}}) == "taskkill failed");
}

static void testArgumentValidation() {
    std::puts("router: argument validation");
    Fixture f;
    CHECK(errorOf(f.router, "get_daily_usage", json::object()) ==
          "invalid args `date` for command `get_daily_usage`: command get_daily_usage missing required key date");
    CHECK(errorOf(f.router, "get_daily_usage", {{"date", 5}}).find("invalid type: integer, expected a string") != std::string::npos);
    CHECK(errorOf(f.router, "update_app_category", {{"appId", "1"}, {"category", "x"}}).find("expected i64") != std::string::npos);
    CHECK(errorOf(f.router, "update_app_category", {{"appId", 1.5}, {"category", "x"}}).find("floating point") != std::string::npos);
    CHECK(errorOf(f.router, "set_app_ignored", {{"appId", 1}, {"ignored", 1}}).find("expected a boolean") != std::string::npos);
    CHECK(errorOf(f.router, "get_monthly_usage", {{"year", 2026}, {"month", -1}}).find("expected u32") != std::string::npos);
    CHECK(errorOf(f.router, "update_settings", json::object()).find("missing required key settings") != std::string::npos);
    CHECK(errorOf(f.router, "get_today_stats", json(nullptr)).empty());   // no-arg commands ignore args
}

static void testIpc() {
    std::puts("ipc dispatcher");
    Fixture f;
    IpcDispatcher d(f.router, [](const std::string& cmd, const json& args) -> json {
        if (cmd == "native_echo") return args;
        if (cmd == "native_fail") throw std::runtime_error("dialog failed");
        throw CommandError("Command " + cmd + " not found");
    });

    auto reply = [&](const std::string& raw) { return json::parse(d.process(raw)); };

    auto r = reply(R"({"id":7,"cmd":"is_tracking_paused","args":{}})");
    CHECK(r["id"] == 7 && r["ok"] == true && r["result"] == false);
    r = reply(R"({"id":8,"cmd":"is_tracking_paused"})");                      // args omitted
    CHECK(r["ok"] == true);
    r = reply(R"({"id":9,"cmd":"get_daily_usage","args":{}})");
    CHECK(r["id"] == 9 && r["ok"] == false && r["error"].get<std::string>().find("missing required key date") != std::string::npos);
    r = reply(R"({"id":10,"cmd":"unknown_cmd","args":{}})");
    CHECK(r["ok"] == false && r["error"] == "Command unknown_cmd not found");
    r = reply(R"({"id":11,"cmd":"native_echo","args":{"a":[1,2]}})");
    CHECK(r["ok"] == true && r["result"]["a"].size() == 2);
    r = reply(R"({"id":12,"cmd":"native_fail"})");
    CHECK(r["ok"] == false && r["error"] == "dialog failed");
    r = reply(R"({"id":13,"cmd":"native_other"})");
    CHECK(r["ok"] == false && r["error"] == "Command native_other not found");
    r = reply(R"({"id":14,"args":{}})");
    CHECK(r["ok"] == false && r["error"] == "Missing command name");

    // malformed input: nothing to answer
    CHECK(d.process("not json").empty());
    CHECK(d.process("[1,2]").empty());
    CHECK(d.process(R"({"cmd":"x"})").empty());
    CHECK(d.process(R"({"id":"abc","cmd":"x"})").empty());

    // native messages without a native handler
    IpcDispatcher noNative(f.router);
    auto nn = json::parse(noNative.process(R"({"id":1,"cmd":"native_close_window"})"));
    CHECK(nn["ok"] == false);

    // invalid UTF-8 from the OS (window titles) must not break serialisation
    auto [id, ig] = f.state.db.upsertApp("bad.exe", "C:\\bad.exe");
    (void)ig;
    f.state.db.insertSession(id, std::string("bad\xff\xfe title"), "2026-10-30T10:00:00", "2026-10-30T10:01:00", 60, false);
    r = reply(R"({"id":20,"cmd":"get_timeline","args":{"date":"2026-10-30"}})");
    CHECK(r["ok"] == true && r["result"]["sessions"].size() == 1);
}

static void testWorkQueue() {
    std::puts("work queue");
    std::vector<int> order;
    std::mutex m;
    {
        WorkQueue q;
        for (int i = 0; i < 50; ++i) q.post([&, i] { std::lock_guard<std::mutex> l(m); order.push_back(i); });
        q.post([] { throw std::runtime_error("job failures must not kill the worker"); });
        q.post([&] { std::lock_guard<std::mutex> l(m); order.push_back(999); });
    }  // destructor drains then joins
    CHECK(order.size() == 51 && order.front() == 0 && order[49] == 49 && order.back() == 999);

    // concurrent commands from the queue while another thread holds the state mutex briefly
    Fixture f;
    IpcDispatcher d(f.router);
    std::promise<std::string> done;
    {
        WorkQueue q;
        std::atomic<int> n{0};
        for (int i = 0; i < 20; ++i)
            q.post([&] { auto s = d.process(R"({"id":1,"cmd":"get_app_list","args":{}})"); if (!s.empty()) ++n; });
        q.post([&] { done.set_value(std::to_string(n.load())); });
        CHECK(done.get_future().get() == "20");
    }
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::srand(static_cast<unsigned>(std::time(nullptr)));
    RUN(testAllCommandsExist);
    RUN(testStatsAndApps);
    RUN(testSettingsAndState);
    RUN(testExportAndResets);
    RUN(testArgumentValidation);
    RUN(testIpc);
    RUN(testWorkQueue);
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
