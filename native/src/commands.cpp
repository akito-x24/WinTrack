#include "commands.h"

#include <limits>

#include "export.h"
#include "tracker.h"

namespace wintrack {

namespace {

const char* jsonTypeName(const json& v) {
    if (v.is_null()) return "null";
    if (v.is_boolean()) return "boolean";
    if (v.is_number_float()) return "floating point";
    if (v.is_number()) return "integer";
    if (v.is_string()) return "string";
    if (v.is_array()) return "sequence";
    return "map";
}

// Error text modelled on Tauri's argument errors so UI-side logging looks the same.
[[noreturn]] void missingKey(const std::string& cmd, const char* key) {
    throw CommandError(std::string("invalid args `") + key + "` for command `" + cmd + "`: command " + cmd +
                       " missing required key " + key);
}
[[noreturn]] void badType(const std::string& cmd, const char* key, const json& v, const char* expected) {
    throw CommandError(std::string("invalid args `") + key + "` for command `" + cmd + "`: invalid type: " +
                       jsonTypeName(v) + ", expected " + expected);
}

const json* findKey(const json& args, const char* key) {
    if (!args.is_object()) return nullptr;
    auto it = args.find(key);
    return it == args.end() ? nullptr : &*it;
}

int64_t reqI64(const std::string& cmd, const json& args, const char* key) {
    const json* v = findKey(args, key);
    if (!v) missingKey(cmd, key);
    if (!v->is_number_integer()) badType(cmd, key, *v, "i64");
    if (v->is_number_unsigned() && v->get<uint64_t>() > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()))
        badType(cmd, key, *v, "i64");
    return v->get<int64_t>();
}

std::optional<int64_t> optI64(const std::string& cmd, const json& args, const char* key) {
    const json* v = findKey(args, key);
    if (!v || v->is_null()) return std::nullopt;
    if (!v->is_number_integer()) badType(cmd, key, *v, "i64");
    return v->get<int64_t>();
}

int32_t reqI32(const std::string& cmd, const json& args, const char* key) {
    int64_t v = reqI64(cmd, args, key);
    if (v < std::numeric_limits<int32_t>::min() || v > std::numeric_limits<int32_t>::max())
        badType(cmd, key, json(v), "i32");
    return static_cast<int32_t>(v);
}

uint32_t reqU32(const std::string& cmd, const json& args, const char* key) {
    int64_t v = reqI64(cmd, args, key);
    if (v < 0 || v > std::numeric_limits<uint32_t>::max()) badType(cmd, key, json(v), "u32");
    return static_cast<uint32_t>(v);
}

bool reqBool(const std::string& cmd, const json& args, const char* key) {
    const json* v = findKey(args, key);
    if (!v) missingKey(cmd, key);
    if (!v->is_boolean()) badType(cmd, key, *v, "a boolean");
    return v->get<bool>();
}

std::string reqStr(const std::string& cmd, const json& args, const char* key) {
    const json* v = findKey(args, key);
    if (!v) missingKey(cmd, key);
    if (!v->is_string()) badType(cmd, key, *v, "a string");
    return v->get<std::string>();
}

const json& reqAny(const std::string& cmd, const json& args, const char* key) {
    const json* v = findKey(args, key);
    if (!v) missingKey(cmd, key);
    return *v;
}

// Runs a database operation and converts DbError to CommandError (message preserved).
template <typename F>
auto guarded(F&& f) -> decltype(f()) {
    try {
        return f();
    } catch (const CommandError&) {
        throw;
    } catch (const std::exception& e) {
        throw CommandError(e.what());
    }
}

}  // namespace

CommandRouter::CommandRouter(AppState& state, std::mutex& mutex, CommandServices services)
    : state_(state), mutex_(mutex), services_(std::move(services)) {
    if (!services_.localDate) services_.localDate = [] { return TrackerClock::system().localDate(); };
    registerAll();
}

json CommandRouter::invoke(const std::string& cmd, const json& args) {
    auto it = handlers_.find(cmd);
    if (it == handlers_.end()) throw CommandError("Command " + cmd + " not found");
    return it->second(args);
}

void CommandRouter::registerAll() {
    // Every database-backed command holds the AppState mutex for its whole body (as in Rust).
    auto withDb = [this](const std::string& name, std::function<json(Database&, AppState&, const json&)> fn) {
        handlers_[name] = [this, name, fn](const json& args) -> json {
            std::lock_guard<std::mutex> lock(mutex_);
            return guarded([&] { return fn(state_.db, state_, args); });
        };
    };

    // ---- stats ----------------------------------------------------------
    withDb("get_today_stats", [](Database& db, AppState&, const json&) { return db.getTodayStats(); });
    withDb("get_daily_usage", [](Database& db, AppState&, const json& a) {
        return db.getDailyUsage(reqStr("get_daily_usage", a, "date"));
    });
    withDb("get_weekly_usage", [](Database& db, AppState&, const json& a) {
        return db.getWeeklyUsage(reqStr("get_weekly_usage", a, "startDate"));
    });
    withDb("get_monthly_usage", [](Database& db, AppState&, const json& a) {
        int32_t year = reqI32("get_monthly_usage", a, "year");
        uint32_t month = reqU32("get_monthly_usage", a, "month");
        return db.getMonthlyUsage(year, static_cast<int>(month));
    });
    withDb("get_app_list", [](Database& db, AppState&, const json&) { return db.getAllApps(); });
    withDb("get_30_day_average", [](Database& db, AppState&, const json&) { return json(db.get30DayAverage()); });
    withDb("get_hourly_heatmap", [](Database& db, AppState&, const json& a) {
        return db.getHourlyHeatmap(reqStr("get_hourly_heatmap", a, "date"));
    });
    withDb("get_timeline", [](Database& db, AppState&, const json& a) {
        return db.getTimeline(reqStr("get_timeline", a, "date"));
    });

    // ---- per-app settings -----------------------------------------------
    withDb("update_app_category", [](Database& db, AppState&, const json& a) {
        int64_t id = reqI64("update_app_category", a, "appId");
        db.updateAppCategory(id, reqStr("update_app_category", a, "category"));
        return json(nullptr);
    });
    withDb("update_app_display_name", [](Database& db, AppState&, const json& a) {
        int64_t id = reqI64("update_app_display_name", a, "appId");
        db.updateAppDisplayName(id, reqStr("update_app_display_name", a, "displayName"));
        return json(nullptr);
    });
    withDb("set_app_ignored", [](Database& db, AppState&, const json& a) {
        int64_t id = reqI64("set_app_ignored", a, "appId");
        db.setAppIgnored(id, reqBool("set_app_ignored", a, "ignored"));
        return json(nullptr);
    });
    withDb("update_app_daily_limit", [](Database& db, AppState&, const json& a) {
        int64_t id = reqI64("update_app_daily_limit", a, "appId");
        db.updateAppDailyLimit(id, optI64("update_app_daily_limit", a, "limitMinutes"));
        return json(nullptr);
    });
    withDb("update_app_reminder_interval", [](Database& db, AppState&, const json& a) {
        int64_t id = reqI64("update_app_reminder_interval", a, "appId");
        db.updateAppReminderInterval(id, reqI64("update_app_reminder_interval", a, "intervalMinutes"));
        return json(nullptr);
    });
    withDb("set_app_soft_lock_enabled", [](Database& db, AppState&, const json& a) {
        int64_t id = reqI64("set_app_soft_lock_enabled", a, "appId");
        db.setAppSoftLockEnabled(id, reqBool("set_app_soft_lock_enabled", a, "enabled"));
        return json(nullptr);
    });

    // ---- settings --------------------------------------------------------
    withDb("get_settings", [](Database& db, AppState&, const json&) { return db.getSettings(); });
    withDb("update_settings", [](Database& db, AppState&, const json& a) {
        db.updateSettings(reqAny("update_settings", a, "settings"));
        return json(nullptr);
    });

    // ---- tracking state --------------------------------------------------
    withDb("pause_tracking", [](Database&, AppState& s, const json&) { s.paused = true; return json(nullptr); });
    withDb("resume_tracking", [](Database&, AppState& s, const json&) { s.paused = false; return json(nullptr); });
    withDb("is_tracking_paused", [](Database&, AppState& s, const json&) { return json(s.paused); });
    withDb("get_current_session", [](Database&, AppState& s, const json&) {
        return json{{"current_app", s.currentApp ? json(*s.currentApp) : json(nullptr)},
                    {"session_start", s.sessionStart ? json(*s.sessionStart) : json(nullptr)},
                    {"is_idle", s.isIdle}};
    });

    // ---- export ----------------------------------------------------------
    withDb("export_data", [](Database& db, AppState&, const json& a) {
        std::string format = reqStr("export_data", a, "format");
        std::string start = reqStr("export_data", a, "startDate");
        std::string end = reqStr("export_data", a, "endDate");
        std::string out = reqStr("export_data", a, "outputPath");
        return json(exportData(db, format, start, end, out));
    });

    // ---- soft lock -------------------------------------------------------
    withDb("grant_app_more_time", [this](Database&, AppState& s, const json& a) {
        int64_t id = reqI64("grant_app_more_time", a, "appId");
        std::string today = services_.localDate();
        s.retainSoftLockDay(today);
        s.grantSoftLockExtension(id, today, 5 * 60);
        return json(nullptr);
    });
    withDb("finish_soft_lock_warning", [](Database&, AppState& s, const json& a) {
        s.clearSoftLockActive(reqI64("finish_soft_lock_warning", a, "appId"));
        return json(nullptr);
    });
    withDb("get_soft_lock_app_details", [](Database& db, AppState&, const json& a) {
        auto d = db.getAppSoftLockDetails(reqI64("get_soft_lock_app_details", a, "appId"));
        return json{{"display_name", d.first}, {"icon_data", d.second ? json(*d.second) : json(nullptr)}};
    });

    // ---- resets ----------------------------------------------------------
    withDb("reset_tracking_data", [](Database& db, AppState&, const json&) {
        db.resetTrackingData();
        return json(nullptr);
    });
    withDb("factory_reset", [](Database& db, AppState&, const json&) {
        db.factoryReset();
        return json(nullptr);
    });

    // ---- close_process: no database access, no lock ------------------------
    handlers_["close_process"] = [this](const json& a) -> json {
        std::string name = reqStr("close_process", a, "processName");
        if (!services_.closeProcess) throw CommandError("close_process is not available");
        guarded([&] { services_.closeProcess(name); return 0; });
        return json(nullptr);
    };
}

}  // namespace wintrack
