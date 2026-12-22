#include "manifest_icons.h"

#include <algorithm>
#include <fstream>
#include <set>
#include <sstream>

#include "fspath.h"
#include "strutil.h"

namespace fs = std::filesystem;

namespace wintrack {

namespace {
bool isSupportedIconFile(const fs::path& p) {
    std::string ext = toLowerAscii(pathToUtf8(p.extension()));
    return ext == ".png" || ext == ".ico";
}
bool existsPath(const fs::path& p) {
    std::error_code ec;
    return fs::exists(p, ec);
}
uintmax_t fileSize(const fs::path& p) {
    std::error_code ec;
    auto s = fs::file_size(p, ec);
    return ec ? 0 : s;
}
}  // namespace

std::vector<std::string> extractXmlAttributeValues(const std::string& xml, const std::string& attribute) {
    std::vector<std::string> values;
    for (char quote : {'"', '\''}) {
        const std::string needle = attribute + "=" + quote;
        size_t from = 0;
        while (true) {
            size_t idx = xml.find(needle, from);
            if (idx == std::string::npos) break;
            size_t valueStart = idx + needle.size();
            size_t valueEnd = xml.find(quote, valueStart);
            if (valueEnd == std::string::npos) break;
            values.push_back(xml.substr(valueStart, valueEnd - valueStart));
            from = valueEnd + 1;
        }
    }
    return values;
}

std::vector<fs::path> expandManifestIconValue(const fs::path& packageDir, const std::string& value) {
    // Manifests use either separator; '/' is accepted on Windows too, so normalise to it
    // (also makes the logic testable off-Windows).
    std::string normalized = value;
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    fs::path exact = packageDir / pathFromUtf8(normalized);
    std::vector<fs::path> candidates{exact};

    fs::path parent = exact.parent_path();
    std::string stem = toLowerAscii(pathToUtf8(exact.stem()));
    std::error_code ec;
    fs::directory_iterator it(parent, ec), end;
    if (ec) return candidates;
    for (; it != end; it.increment(ec)) {
        if (ec) break;
        const fs::path& p = it->path();
        if (!isSupportedIconFile(p)) continue;
        if (startsWith(toLowerAscii(pathToUtf8(p.stem())), stem)) candidates.push_back(p);
    }
    return candidates;
}

std::vector<fs::path> collectManifestIconCandidates(const fs::path& packageDir, const std::string& manifest) {
    std::vector<std::string> values;
    for (const char* attr : {"Square44x44Logo", "Square150x150Logo", "Logo"}) {
        auto v = extractXmlAttributeValues(manifest, attr);
        values.insert(values.end(), v.begin(), v.end());
    }

    std::set<fs::path> seen;
    std::vector<fs::path> out;
    for (const auto& value : values)
        for (const auto& cand : expandManifestIconValue(packageDir, value))
            if (existsPath(cand) && seen.insert(cand).second) out.push_back(cand);
    return out;
}

std::vector<fs::path> windowsAppsManifestIconCandidates(const std::string& exePath) {
    fs::path packageDir = pathFromUtf8(exePath).parent_path();
    std::ifstream f(packageDir / "AppxManifest.xml", std::ios::binary);
    if (!f) return {};
    std::stringstream ss;
    ss << f.rdbuf();

    auto cands = collectManifestIconCandidates(packageDir, ss.str());
    std::stable_sort(cands.begin(), cands.end(),
                     [](const fs::path& a, const fs::path& b) { return fileSize(a) < fileSize(b); });
    cands.erase(std::unique(cands.begin(), cands.end()), cands.end());
    return cands;
}

}  // namespace wintrack
