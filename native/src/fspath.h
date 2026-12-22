// UTF-8 <-> std::filesystem::path conversion.
// On Windows, constructing a path from a plain std::string uses the ANSI code
// page, which corrupts non-ASCII user names. All paths in WinTrack are UTF-8
// strings internally (SQLite, JSON, the UI), so convert explicitly.
#pragma once
#include <filesystem>
#include <string>

namespace wintrack {

inline std::filesystem::path pathFromUtf8(const std::string& s) {
    return std::filesystem::path(
        std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}
inline std::string pathToUtf8(const std::filesystem::path& p) {
    auto u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

}  // namespace wintrack
