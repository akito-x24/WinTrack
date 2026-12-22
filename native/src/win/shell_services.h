// Win32 shell services used by the host: process closing, autostart, file dialogs, paths.
#pragma once
#include <cstdint>
#include <optional>
#include <string>

#include "win_common.h"

namespace wintrack::win {

// "Close App" for a soft lock. Closes exactly ONE application window, never "every process with this
// name" (the old taskkill /IM behaviour closed a whole browser when a single PWA hit its limit).
//  * Does nothing if the window no longer exists or no longer belongs to `pid` (handle reuse, app
//    already closed) and never touches WinTrack itself.
//  * Posts WM_CLOSE to the window (a graceful close).
//  * If terminateIfStillRunning: waits up to graceMs for that process to exit and then terminates
//    THAT process only. Use false for browsers/PWAs/UWP hosts, which share one process between many
//    windows. Blocks up to graceMs, so call it from a worker thread, not the UI thread.
void closeWindowTargeted(uint64_t windowHandle, uint32_t pid, bool terminateIfStillRunning,
                         unsigned graceMs = 3000);

// HKCU\Software\Microsoft\Windows\CurrentVersion\Run, value "WinTrack" = "\"<exe>\" --hidden"
// (same registration the Tauri autostart plugin made).
void setAutostart(bool enabled);
bool isAutostartEnabled();

// Modal dialogs. Must be called on the UI thread. nullopt = cancelled.
std::optional<std::string> pickSavePath(HWND owner, const std::string& format /* "csv" | "json" */);
std::optional<std::string> pickFolder(HWND owner, const std::string& titleUtf8);

std::wstring currentExePath();
std::wstring currentExeDirectory();
std::wstring localAppDataDir();  // %LOCALAPPDATA%

}  // namespace wintrack::win
