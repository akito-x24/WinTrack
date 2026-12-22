#include "friendly_name.h"

#include <cstdlib>
#include <vector>

#include "browser_pwa.h"
#include "fspath.h"
#include "startmenu.h"
#include "strutil.h"

namespace fs = std::filesystem;

namespace wintrack {

namespace {

std::string replaceAll(std::string s, const std::string& from, const std::string& to) {
    if (from.empty()) return s;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

std::optional<std::string> recurse(const fs::path& dir, const std::string& exeName) {
    std::error_code ec;
    fs::directory_iterator it(dir, ec), end;
    if (ec) return std::nullopt;
    for (; it != end; it.increment(ec)) {
        if (ec) break;
        const fs::path p = it->path();
        std::error_code e2;
        if (fs::is_directory(p, e2)) {
            if (auto found = recurse(p, exeName)) return found;
        }
        if (toLowerAscii(pathToUtf8(p.extension())) == ".lnk") {
            std::string stem = pathToUtf8(p.stem());
            std::string normalized = toLowerAscii(replaceAll(stem, " ", ""));
            std::string exeNormalized = toLowerAscii(replaceAll(exeName, ".exe", ""));
            // NOTE: same (loose) containment test as the Rust build: a short exe name
            // such as "a.exe" matches any shortcut whose name contains "a".
            if (containsStr(normalized, exeNormalized) || containsStr(exeNormalized, normalized)) return stem;
        }
    }
    return std::nullopt;
}

}  // namespace

std::optional<std::string> scanStartMenuFolder(const fs::path& folder, const std::string& exeNameLower) {
    return recurse(folder, exeNameLower);
}

std::optional<std::string> getFriendlyName(const std::string& executablePath,
                                           const FileDescriptionFn& fileDescription) {
    if (pwa::isPwaIdentifier(executablePath)) return pwa::displayNameForIdentifier(executablePath);

    size_t cut = executablePath.find_last_of("\\/");
    std::string fileName = cut == std::string::npos ? executablePath : executablePath.substr(cut + 1);
    if (fileName.empty()) return std::nullopt;
    const std::string exeName = toLowerAscii(fileName);

    for (const auto& folder : startMenuRoots())
        if (auto name = scanStartMenuFolder(folder, exeName)) return name;

    return fileDescription ? fileDescription(executablePath) : std::nullopt;
}

}  // namespace wintrack
