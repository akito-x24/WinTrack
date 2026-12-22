#include "export.h"

#include <filesystem>
#include <fstream>

#include "fspath.h"

namespace wintrack {

std::string csvField(const std::string& v) {
    bool needsQuotes = v.find_first_of(",\"\r\n") != std::string::npos;
    if (!needsQuotes) return v;
    std::string out = "\"";
    for (char c : v) {
        if (c == '"') out += "\"\"";
        else out += c;
    }
    out += '"';
    return out;
}

namespace {

std::string str(const json& s, const char* key) {
    auto it = s.find(key);
    return (it != s.end() && it->is_string()) ? it->get<std::string>() : "";
}

std::string exportCsv(const std::vector<json>& sessions, const std::string& outputPath) {
    std::ofstream f(pathFromUtf8(outputPath), std::ios::binary | std::ios::trunc);
    if (!f) throw DbError("Cannot write to " + outputPath);

    f << "app_name,executable_path,category,window_title,start_time,end_time,duration_seconds,was_idle\n";
    for (const auto& s : sessions) {
        int64_t dur = 0;
        if (auto it = s.find("duration_seconds"); it != s.end() && it->is_number_integer())
            dur = it->get<int64_t>();
        bool idle = false;
        if (auto it = s.find("was_idle"); it != s.end() && it->is_boolean()) idle = it->get<bool>();

        f << csvField(str(s, "app_name")) << ',' << csvField(str(s, "executable_path")) << ','
          << csvField(str(s, "category")) << ',' << csvField(str(s, "window_title")) << ','
          << csvField(str(s, "start_time")) << ',' << csvField(str(s, "end_time")) << ','
          << dur << ',' << (idle ? "true" : "false") << '\n';
    }
    f.flush();
    if (!f) throw DbError("Cannot write to " + outputPath);
    return outputPath;
}

std::string exportJson(const std::vector<json>& sessions, const std::string& outputPath) {
    std::ofstream f(pathFromUtf8(outputPath), std::ios::binary | std::ios::trunc);
    if (!f) throw DbError("Cannot write to " + outputPath);
    f << json(sessions).dump(2);  // same layout as serde_json::to_string_pretty
    f.flush();
    if (!f) throw DbError("Cannot write to " + outputPath);
    return outputPath;
}

}  // namespace

std::string exportData(Database& db, const std::string& format, const std::string& startDate,
                       const std::string& endDate, const std::string& outputPath) {
    std::filesystem::path p = pathFromUtf8(outputPath);
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path());

    auto sessions = db.getSessionsRange(startDate, endDate);
    if (format == "csv") return exportCsv(sessions, outputPath);
    if (format == "json") return exportJson(sessions, outputPath);
    throw DbError("Unsupported format: " + format);
}

}  // namespace wintrack
