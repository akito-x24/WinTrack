// Port of the icon extraction pipeline in database/mod.rs. Everything stays in memory:
// HICON/HBITMAP -> BGRA -> PNG (WIC) -> Base64. No files are written.
#pragma once
#include <optional>
#include <string>

namespace wintrack::win {

// Dispatches by identifier type exactly like extract_icon_base64 in Rust:
// PWA identifier -> UWP AUMID -> WindowsApps manifest -> executable icon.
std::optional<std::string> extractIconBase64(const std::string& exePathUtf8);

std::optional<std::string> extractExecutableIconBase64(const std::string& pathUtf8);
std::optional<std::string> extractAppUserModelIdIconBase64(const std::string& aumid);
std::optional<std::string> extractWindowsAppsManifestIconBase64(const std::string& exePathUtf8);

// Version-info "FileDescription" (English/Unicode block 040904B0), used as friendly-name fallback.
std::optional<std::string> getFileDescription(const std::string& exePathUtf8);

}  // namespace wintrack::win
