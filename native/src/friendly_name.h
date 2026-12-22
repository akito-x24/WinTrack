// Port of get_friendly_name / scan_start_menu_folder (database/mod.rs).
#pragma once
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace wintrack {

using FileDescriptionFn = std::function<std::optional<std::string>(const std::string& exePath)>;

// exeNameLower must already be lower-cased (e.g. "code.exe").
std::optional<std::string> scanStartMenuFolder(const std::filesystem::path& folder,
                                               const std::string& exeNameLower);

// PWA display name -> Start Menu .lnk match -> file description (injected, Windows version info).
std::optional<std::string> getFriendlyName(const std::string& executablePath,
                                           const FileDescriptionFn& fileDescription);

}  // namespace wintrack
