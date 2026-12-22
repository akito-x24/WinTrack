// Port of src-tauri/src/browser_pwa.rs. Portable (std::filesystem + env vars);
// the Windows-specific inputs (LOCALAPPDATA/APPDATA) are plain environment lookups.
#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace wintrack::pwa {

enum class BrowserKind { Chrome, Edge, Brave };

struct BrowserPwa {
    std::string displayName;
    std::string stableIdentifier;  // "wintrack-pwa://<browser>/<profile>/<appid>"
};

struct PwaCandidate {
    std::string displayName;
    std::string appId;
    std::optional<std::string> profile;
    std::optional<std::filesystem::path> iconPath;
    std::optional<std::string> appUserModelId;
};

std::optional<BrowserKind> browserFromProcessName(const std::string& processName);

std::optional<BrowserPwa> resolveBrowserPwa(BrowserKind browser,
                                            const std::string& browserExecutablePath,
                                            const std::optional<std::string>& appUserModelId,
                                            const std::string& windowTitle);

bool isPwaIdentifier(const std::string& identifier);
std::optional<std::string> displayNameForIdentifier(const std::string& identifier);
std::optional<std::filesystem::path> iconPathForIdentifier(const std::string& identifier);
// Base64 of the file's bytes if (and only if) it has a .png extension.
std::optional<std::string> encodePngIcon(const std::filesystem::path& path);

// ---- pure helpers, exposed for tests -------------------------------------
std::string makePwaIdentifier(BrowserKind browser, const std::string& profile, const std::string& appId);
struct ParsedPwaIdentifier { BrowserKind browser; std::string profile; std::string appId; };
std::optional<ParsedPwaIdentifier> parsePwaIdentifier(const std::string& identifier);
std::optional<std::string> extractAppId(const std::string& text);
std::optional<std::string> extractFlagValue(const std::string& text, const std::string& flag);
std::optional<std::string> profileFromAppUserModelId(const std::string& aumid, const std::string& appId);
std::optional<std::string> appIdFromPath(const std::filesystem::path& path);
std::optional<std::filesystem::path> iconPathFromString(const std::string& value);
std::optional<unsigned> largestSizeHint(const std::string& value);
bool isChromiumAppId(const std::string& value);
bool titleMatchesPwa(const std::string& windowTitle, const std::string& displayName);
std::string normalizeTitle(const std::string& value);
std::string cleanDisplayName(const std::string& value);
std::vector<std::string> extractShortcutStrings(const std::vector<unsigned char>& bytes);
std::string urlEncode(const std::string& s);
std::optional<std::string> urlDecode(const std::string& s);

}  // namespace wintrack::pwa
