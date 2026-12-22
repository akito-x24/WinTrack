#include "browser_pwa.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <nlohmann/json.hpp>
#include <set>
#include <sstream>

#include "base64.h"
#include "fspath.h"
#include "startmenu.h"
#include "strutil.h"

namespace fs = std::filesystem;

namespace wintrack::pwa {

namespace {

constexpr const char* kScheme = "wintrack-pwa://";
constexpr uintmax_t kMaxShortcutBytes = 256 * 1024;

const char* slug(BrowserKind b) {
    switch (b) {
        case BrowserKind::Chrome: return "chrome";
        case BrowserKind::Edge: return "edge";
        case BrowserKind::Brave: return "brave";
    }
    return "";
}

const char* processName(BrowserKind b) {
    switch (b) {
        case BrowserKind::Chrome: return "chrome.exe";
        case BrowserKind::Edge: return "msedge.exe";
        case BrowserKind::Brave: return "brave.exe";
    }
    return "";
}

std::optional<BrowserKind> fromSlug(const std::string& s) {
    if (s == "chrome") return BrowserKind::Chrome;
    if (s == "edge") return BrowserKind::Edge;
    if (s == "brave") return BrowserKind::Brave;
    return std::nullopt;
}

std::optional<fs::path> userDataRoot(BrowserKind b) {
    const char* lad = std::getenv("LOCALAPPDATA");
    if (!lad) return std::nullopt;
    fs::path base = pathFromUtf8(lad);
    switch (b) {
        case BrowserKind::Chrome: return base / "Google" / "Chrome" / "User Data";
        case BrowserKind::Edge: return base / "Microsoft" / "Edge" / "User Data";
        case BrowserKind::Brave: return base / "BraveSoftware" / "Brave-Browser" / "User Data";
    }
    return std::nullopt;
}

bool hasExt(const fs::path& p, const char* ext) {
    return equalsIgnoreCase(pathToUtf8(p.extension()), std::string(".") + ext);
}

bool isDir(const fs::path& p) {
    std::error_code ec;
    return fs::is_directory(p, ec);
}
bool existsPath(const fs::path& p) {
    std::error_code ec;
    return fs::exists(p, ec);
}

// Directory entries (errors -> empty), mirrors `read_dir(..).flatten()`.
std::vector<fs::path> listDir(const fs::path& dir) {
    std::vector<fs::path> out;
    std::error_code ec;
    fs::directory_iterator it(dir, ec), end;
    if (ec) return out;
    for (; it != end; it.increment(ec)) {
        if (ec) break;
        out.push_back(it->path());
    }
    return out;
}

bool isAsciiAlnum(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 && static_cast<unsigned char>(c) < 128; }

// --- candidate collection --------------------------------------------------

std::optional<PwaCandidate> parseShortcutCandidate(BrowserKind browser, const fs::path& path) {
    std::error_code ec;
    auto size = fs::file_size(path, ec);
    if (ec || size > kMaxShortcutBytes) return std::nullopt;

    std::ifstream f(path, std::ios::binary);
    if (!f) return std::nullopt;
    std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());

    auto strings = extractShortcutStrings(bytes);
    std::string combined;
    for (size_t i = 0; i < strings.size(); ++i) {
        if (i) combined += '\n';
        combined += strings[i];
    }
    const std::string lower = toLowerAscii(combined);
    if (!containsStr(lower, processName(browser)) && !containsStr(lower, slug(browser))) return std::nullopt;

    auto appId = extractAppId(combined);
    if (!appId) return std::nullopt;
    auto profile = extractFlagValue(combined, "--profile-directory=");

    std::optional<std::string> aumid;
    for (const auto& v : strings)
        if (containsStr(toLowerAscii(v), "appusermodel")) { aumid = v; break; }
    if (!aumid) {
        for (const auto& v : strings)
            if (containsStr(v, *appId) && containsStr(toLowerAscii(v), "userdata")) { aumid = v; break; }
    }

    std::optional<fs::path> icon;
    for (const auto& v : strings) {
        auto c = iconPathFromString(v);
        if (c && existsPath(*c)) { icon = *c; break; }
    }

    PwaCandidate cand;
    cand.displayName = pathToUtf8(path.stem());
    cand.appId = *appId;
    cand.profile = profile;
    cand.iconPath = icon;
    cand.appUserModelId = aumid;
    return cand;
}

void collectShortcutsFromDir(BrowserKind browser, const fs::path& dir,
                             std::vector<PwaCandidate>& out, size_t depth) {
    if (depth > 8) return;
    for (const auto& p : listDir(dir)) {
        if (isDir(p)) { collectShortcutsFromDir(browser, p, out, depth + 1); continue; }
        if (!hasExt(p, "lnk")) continue;
        if (auto c = parseShortcutCandidate(browser, p)) out.push_back(std::move(*c));
    }
}

std::vector<PwaCandidate> collectStartMenuCandidates(BrowserKind browser) {
    std::vector<PwaCandidate> out;
    for (const auto& r : startMenuRoots()) collectShortcutsFromDir(browser, r, out, 0);
    return out;
}

std::optional<fs::path> bestManifestIconPath(const fs::path& manifestPath, const nlohmann::json& j) {
    auto it = j.find("icons");
    if (it == j.end() || !it->is_array()) return std::nullopt;
    fs::path dir = manifestPath.parent_path();

    std::optional<std::pair<unsigned, fs::path>> best;
    for (const auto& icon : *it) {
        auto s = icon.find("src");
        if (s == icon.end() || !s->is_string()) continue;
        fs::path p = dir / pathFromUtf8(s->get<std::string>());
        if (!existsPath(p)) continue;
        unsigned size = 0;
        if (auto sz = icon.find("sizes"); sz != icon.end() && sz->is_string())
            size = largestSizeHint(sz->get<std::string>()).value_or(0);
        // Rust max_by_key keeps the LAST maximum element.
        if (!best || size >= best->first) best = std::make_pair(size, p);
    }
    if (!best) return std::nullopt;
    return best->second;
}

void collectIconFiles(const fs::path& dir, std::optional<std::pair<uintmax_t, fs::path>>& best, size_t depth) {
    if (depth > 4) return;
    for (const auto& p : listDir(dir)) {
        if (isDir(p)) { collectIconFiles(p, best, depth + 1); continue; }
        if (!hasExt(p, "png") && !hasExt(p, "ico")) continue;
        std::error_code ec;
        auto size = fs::file_size(p, ec);
        if (ec) size = 0;
        if (!best || size > best->first) best = std::make_pair(size, p);
    }
}

std::optional<fs::path> iconPathNearManifest(const fs::path& manifestPath) {
    std::optional<std::pair<uintmax_t, fs::path>> best;
    collectIconFiles(manifestPath.parent_path(), best, 0);
    if (!best) return std::nullopt;
    return best->second;
}

std::optional<PwaCandidate> parseManifestCandidate(const fs::path& path, const std::string& profile) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return std::nullopt;
    std::stringstream ss;
    ss << f.rdbuf();
    nlohmann::json j = nlohmann::json::parse(ss.str(), nullptr, /*allow_exceptions=*/false);
    if (j.is_discarded() || !j.is_object()) return std::nullopt;

    auto str = [&](const char* key) -> std::optional<std::string> {
        auto it = j.find(key);
        if (it != j.end() && it->is_string()) return it->get<std::string>();
        return std::nullopt;
    };

    std::optional<std::string> appId;
    std::optional<std::string> raw = str("app_id");
    if (!raw) raw = str("id");
    if (raw) appId = extractAppId(*raw);
    if (!appId) appId = appIdFromPath(path);
    if (!appId) return std::nullopt;

    std::optional<std::string> nameRaw = str("name");
    if (!nameRaw) nameRaw = str("short_name");
    std::string displayName = *appId;
    if (nameRaw) {
        std::string cleaned = cleanDisplayName(*nameRaw);
        if (!cleaned.empty()) displayName = cleaned;
    }

    auto icon = bestManifestIconPath(path, j);
    if (!icon) icon = iconPathNearManifest(path);

    PwaCandidate cand;
    cand.displayName = displayName;
    cand.appId = *appId;
    cand.profile = profile;
    cand.iconPath = icon;
    return cand;
}

void collectManifestCandidates(const fs::path& dir, const std::string& profile,
                               std::vector<PwaCandidate>& out, size_t depth) {
    if (depth > 8) return;
    for (const auto& p : listDir(dir)) {
        if (isDir(p)) { collectManifestCandidates(p, profile, out, depth + 1); continue; }
        if (!hasExt(p, "json")) continue;
        if (auto c = parseManifestCandidate(p, profile)) out.push_back(std::move(*c));
    }
}

bool looksLikeChromiumProfile(const fs::path& path) {
    if (existsPath(path / "Preferences")) return true;
    std::string name = pathToUtf8(path.filename());
    return name == "Default" || startsWith(name, "Profile ");
}

std::vector<PwaCandidate> collectBrowserRegistrations(BrowserKind browser) {
    std::vector<PwaCandidate> out;
    auto root = userDataRoot(browser);
    if (!root) return out;
    for (const auto& profilePath : listDir(*root)) {
        if (!isDir(profilePath) || !looksLikeChromiumProfile(profilePath)) continue;
        std::string profile = pathToUtf8(profilePath.filename());
        collectManifestCandidates(profilePath / "Web Applications", profile, out, 0);
    }
    return out;
}

std::optional<PwaCandidate> findBrowserRegistration(BrowserKind browser, const std::string& appId) {
    for (auto& c : collectBrowserRegistrations(browser))
        if (equalsIgnoreCase(c.appId, appId)) return c;
    return std::nullopt;
}

std::optional<PwaCandidate> findPwaMetadataForProfile(BrowserKind browser, const std::string& profile,
                                                      const std::string& appId) {
    auto profileMatches = [&](const PwaCandidate& c) {
        return c.profile && equalsIgnoreCase(*c.profile, profile);
    };

    auto candidates = collectStartMenuCandidates(browser);
    for (auto& c : candidates)
        if (equalsIgnoreCase(c.appId, appId) && profileMatches(c)) return c;
    for (auto& c : candidates)
        if (equalsIgnoreCase(c.appId, appId)) return c;

    auto regs = collectBrowserRegistrations(browser);
    for (auto& c : regs)
        if (equalsIgnoreCase(c.appId, appId) && profileMatches(c)) return c;
    for (auto& c : regs)
        if (equalsIgnoreCase(c.appId, appId)) return c;
    return std::nullopt;
}

std::optional<PwaCandidate> resolveFromAppUserModelId(BrowserKind browser, const std::string& aumid) {
    auto appId = extractAppId(aumid);
    if (!appId) return std::nullopt;
    PwaCandidate cand;
    if (auto reg = findBrowserRegistration(browser, *appId)) {
        cand = *reg;
    } else {
        cand.displayName = *appId;
        cand.appId = *appId;
        cand.profile = profileFromAppUserModelId(aumid, *appId);
    }
    if (!cand.profile) cand.profile = profileFromAppUserModelId(aumid, *appId);
    cand.appUserModelId = aumid;
    return cand;
}

BrowserPwa finalizeCandidate(BrowserKind browser, const PwaCandidate& c) {
    std::string profile = c.profile.value_or("Default");
    return BrowserPwa{cleanDisplayName(c.displayName), makePwaIdentifier(browser, profile, c.appId)};
}

}  // namespace

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

std::optional<BrowserKind> browserFromProcessName(const std::string& name) {
    std::string l = toLowerAscii(name);
    if (l == "chrome.exe") return BrowserKind::Chrome;
    if (l == "msedge.exe") return BrowserKind::Edge;
    if (l == "brave.exe") return BrowserKind::Brave;
    return std::nullopt;
}

std::optional<BrowserPwa> resolveBrowserPwa(BrowserKind browser, const std::string& /*browserExePath*/,
                                            const std::optional<std::string>& aumid,
                                            const std::string& windowTitle) {
    auto candidates = collectStartMenuCandidates(browser);

    if (aumid) {
        for (const auto& c : candidates)
            if (c.appUserModelId && equalsIgnoreCase(*c.appUserModelId, *aumid))
                return finalizeCandidate(browser, c);

        if (auto appId = extractAppId(*aumid)) {
            for (const auto& c : candidates)
                if (equalsIgnoreCase(c.appId, *appId)) return finalizeCandidate(browser, c);
            if (auto reg = resolveFromAppUserModelId(browser, *aumid))
                return finalizeCandidate(browser, *reg);
        }
    }

    for (const auto& c : candidates)
        if (titleMatchesPwa(windowTitle, c.displayName)) return finalizeCandidate(browser, c);

    std::set<std::string> seen;
    for (const auto& c : candidates) seen.insert(toLowerAscii(c.appId));
    for (const auto& reg : collectBrowserRegistrations(browser)) {
        if (!seen.insert(toLowerAscii(reg.appId)).second) continue;
        if (titleMatchesPwa(windowTitle, reg.displayName)) return finalizeCandidate(browser, reg);
    }
    return std::nullopt;
}

bool isPwaIdentifier(const std::string& id) { return parsePwaIdentifier(id).has_value(); }

std::optional<std::string> displayNameForIdentifier(const std::string& id) {
    auto parsed = parsePwaIdentifier(id);
    if (!parsed) return std::nullopt;
    auto c = findPwaMetadataForProfile(parsed->browser, parsed->profile, parsed->appId);
    if (!c || trimAscii(c->displayName).empty()) return std::nullopt;
    return c->displayName;
}

std::optional<fs::path> iconPathForIdentifier(const std::string& id) {
    auto parsed = parsePwaIdentifier(id);
    if (!parsed) return std::nullopt;
    auto c = findPwaMetadataForProfile(parsed->browser, parsed->profile, parsed->appId);
    if (!c) return std::nullopt;
    return c->iconPath;
}

std::optional<std::string> encodePngIcon(const fs::path& path) {
    if (!hasExt(path, "png")) return std::nullopt;
    std::ifstream f(path, std::ios::binary);
    if (!f) return std::nullopt;
    std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return base64Encode(bytes);
}

// ---------------------------------------------------------------------------
// Pure helpers
// ---------------------------------------------------------------------------

std::string urlEncode(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            out += '%'; out += hex[c >> 4]; out += hex[c & 15];
        }
    }
    return out;
}

static bool validUtf8(const std::string& s) {
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        int extra;
        if (c < 0x80) extra = 0;
        else if ((c >> 5) == 0x6) extra = 1;
        else if ((c >> 4) == 0xE) extra = 2;
        else if ((c >> 3) == 0x1E) extra = 3;
        else return false;
        if (extra > 0 && i + extra >= s.size()) return false;
        for (int k = 1; k <= extra; ++k)
            if ((static_cast<unsigned char>(s[i + k]) >> 6) != 0x2) return false;
        i += extra + 1;
    }
    return true;
}

std::optional<std::string> urlDecode(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && std::isxdigit(static_cast<unsigned char>(s[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
            out += static_cast<char>(std::stoi(s.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else {
            out += s[i];  // invalid sequences are left as-is (urlencoding crate behavior)
        }
    }
    if (!validUtf8(out)) return std::nullopt;
    return out;
}

std::string makePwaIdentifier(BrowserKind browser, const std::string& profile, const std::string& appId) {
    return std::string(kScheme) + slug(browser) + "/" + urlEncode(profile) + "/" + toLowerAscii(appId);
}

std::optional<ParsedPwaIdentifier> parsePwaIdentifier(const std::string& identifier) {
    if (!startsWith(identifier, kScheme)) return std::nullopt;
    std::string rest = identifier.substr(std::string(kScheme).size());

    std::vector<std::string> parts;
    size_t pos = 0;
    while (true) {
        size_t slash = rest.find('/', pos);
        if (slash == std::string::npos) { parts.push_back(rest.substr(pos)); break; }
        parts.push_back(rest.substr(pos, slash - pos));
        pos = slash + 1;
    }
    if (parts.size() < 3) return std::nullopt;

    auto browser = fromSlug(parts[0]);
    if (!browser) return std::nullopt;
    auto profile = urlDecode(parts[1]);
    if (!profile) return std::nullopt;
    std::string appId = parts[2].substr(0, parts[2].find('?'));
    appId = toLowerAscii(appId);
    if (!isChromiumAppId(appId)) return std::nullopt;
    return ParsedPwaIdentifier{*browser, *profile, appId};
}

bool isChromiumAppId(const std::string& v) {
    if (v.size() != 32) return false;
    return std::all_of(v.begin(), v.end(), [](char c) { return c >= 'a' && c <= 'p'; });
}

std::optional<std::string> extractFlagValue(const std::string& text, const std::string& flag) {
    size_t at = text.find(flag);
    if (at == std::string::npos) return std::nullopt;
    std::string rest = text.substr(at + flag.size());

    std::string value;
    if (!rest.empty() && rest[0] == '"') {
        std::string stripped = rest.substr(1);
        value = stripped.substr(0, stripped.find('"'));
    } else {
        size_t end = rest.find_first_of(std::string(" \t\r\n\f\v\0\"'", 10));
        value = rest.substr(0, end);
    }
    // trim_matches quotes / NUL
    size_t b = 0, e = value.size();
    auto isTrim = [](char c) { return c == '"' || c == '\'' || c == '\0'; };
    while (b < e && isTrim(value[b])) ++b;
    while (e > b && isTrim(value[e - 1])) --e;
    std::string cleaned = value.substr(b, e - b);
    if (cleaned.empty()) return std::nullopt;
    return cleaned;
}

std::optional<std::string> extractAppId(const std::string& text) {
    std::string lower = toLowerAscii(text);
    if (auto v = extractFlagValue(lower, "--app-id=")) return v;

    std::string token;
    auto flush = [&]() -> std::optional<std::string> {
        if (isChromiumAppId(token)) return token;
        token.clear();
        return std::nullopt;
    };
    for (char c : lower) {
        if (isAsciiAlnum(c)) { token += c; }
        else if (auto r = flush()) return r;
        else token.clear();
    }
    if (auto r = flush()) return r;
    return std::nullopt;
}

std::optional<std::string> profileFromAppUserModelId(const std::string& aumid, const std::string& appId) {
    std::string lower = toLowerAscii(aumid);
    size_t appPos = lower.find(toLowerAscii(appId));
    if (appPos == std::string::npos) return std::nullopt;
    std::string before = aumid.substr(0, appPos);
    while (!before.empty() && (before.back() == '.' || before.back() == '_')) before.pop_back();

    const std::string marker = ".UserData.";
    size_t m = before.find(marker);
    if (m != std::string::npos) {
        std::string profile = before.substr(m + marker.size());
        size_t b = 0, e = profile.size();
        while (b < e && profile[b] == '.') ++b;
        while (e > b && profile[e - 1] == '.') --e;
        profile = profile.substr(b, e - b);
        if (!profile.empty()) return profile;
    }
    return std::nullopt;
}

std::optional<std::string> appIdFromPath(const fs::path& path) {
    std::vector<std::string> comps;
    for (const auto& c : path) comps.push_back(toLowerAscii(pathToUtf8(c)));
    for (auto it = comps.rbegin(); it != comps.rend(); ++it) {
        std::string text = *it;
        if (startsWith(text, "_crx_")) text = text.substr(5);
        if (isChromiumAppId(text)) return text;
    }
    return std::nullopt;
}

std::optional<fs::path> iconPathFromString(const std::string& value) {
    std::string lower = toLowerAscii(value);
    size_t idx = lower.find(".ico");
    if (idx == std::string::npos) idx = lower.find(".png");
    if (idx == std::string::npos) return std::nullopt;
    size_t end = idx + 4;
    std::string before = value.substr(0, end);
    size_t q = before.find_last_of(std::string("\"\0", 2));
    size_t start = q == std::string::npos ? 0 : q + 1;
    std::string cand = trimAscii(before.substr(start));
    if (cand.empty()) return std::nullopt;
    return pathFromUtf8(cand);
}

std::optional<unsigned> largestSizeHint(const std::string& value) {
    std::istringstream is(value);
    std::string tok;
    std::optional<unsigned> best;
    while (is >> tok) {
        size_t x = tok.find('x');
        if (x == std::string::npos) continue;
        auto parse = [](const std::string& s) -> std::optional<unsigned> {
            if (s.empty() || !std::all_of(s.begin(), s.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); }))
                return std::nullopt;
            try { return static_cast<unsigned>(std::stoul(s)); } catch (...) { return std::nullopt; }
        };
        auto w = parse(tok.substr(0, x)), h = parse(tok.substr(x + 1));
        if (!w || !h) continue;
        unsigned m = std::max(*w, *h);
        if (!best || m > *best) best = m;
    }
    return best;
}

std::string normalizeTitle(const std::string& value) {
    std::string cleaned = toLowerAscii(trimAscii(value));
    for (const char* suffix : {" - google chrome", " - microsoft edge", " - brave", " - brave browser"}) {
        if (endsWith(cleaned, suffix)) cleaned = trimAscii(cleaned.substr(0, cleaned.size() - std::string(suffix).size()));
    }
    return cleaned;
}

bool titleMatchesPwa(const std::string& windowTitle, const std::string& displayName) {
    std::string title = normalizeTitle(windowTitle);
    std::string display = normalizeTitle(displayName);
    if (title.empty() || display.size() < 3) return false;
    return title == display || startsWith(title, display + " - ") || endsWith(title, " - " + display);
}

std::string cleanDisplayName(const std::string& value) {
    std::string s = trimAscii(value);
    auto stripAll = [&](const std::string& suffix) {
        while (endsWith(s, suffix)) s.erase(s.size() - suffix.size());
    };
    stripAll(".lnk");
    stripAll(".exe");
    return trimAscii(s);
}

std::vector<std::string> extractShortcutStrings(const std::vector<unsigned char>& bytes) {
    std::vector<std::string> result;

    // ASCII runs (0x20..0x7e), min length 4
    std::string cur;
    for (unsigned char b : bytes) {
        if (b >= 0x20 && b <= 0x7e) cur += static_cast<char>(b);
        else { if (cur.size() >= 4) result.push_back(cur); cur.clear(); }
    }
    if (cur.size() >= 4) result.push_back(cur);

    // UTF-16LE runs (0x20..0x7e), aligned chunks from offset 0, min length 4
    cur.clear();
    for (size_t i = 0; i + 1 < bytes.size(); i += 2) {
        unsigned v = bytes[i] | (bytes[i + 1] << 8);
        if (v >= 0x20 && v <= 0x7e) cur += static_cast<char>(v);
        else { if (cur.size() >= 4) result.push_back(cur); cur.clear(); }
    }
    if (cur.size() >= 4) result.push_back(cur);
    return result;
}

}  // namespace wintrack::pwa
