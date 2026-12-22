// Port of the AppxManifest icon discovery in database/mod.rs (portable part).
// The final "encode this candidate as PNG" step needs Windows (non-PNG files go
// through icon extraction) and lives in win/win_icons.cpp.
#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace wintrack {

std::vector<std::string> extractXmlAttributeValues(const std::string& xml, const std::string& attribute);
std::vector<std::filesystem::path> expandManifestIconValue(const std::filesystem::path& packageDir,
                                                           const std::string& value);
std::vector<std::filesystem::path> collectManifestIconCandidates(const std::filesystem::path& packageDir,
                                                                 const std::string& manifest);
// Candidates for a WindowsApps executable, sorted by file size ASCENDING with
// consecutive duplicates removed (callers iterate in reverse = largest first).
std::vector<std::filesystem::path> windowsAppsManifestIconCandidates(const std::string& exePath);

}  // namespace wintrack
