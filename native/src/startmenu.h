// Start Menu "Programs" folders that are scanned for shortcuts (per-user and machine-wide).
// The machine-wide location comes from the standard ProgramData environment variable (falling back to
// C:\ProgramData), which also lets the tests point it at an empty folder.
#pragma once
#include <cstdlib>
#include <filesystem>
#include <vector>

#include "fspath.h"

namespace wintrack {

inline std::vector<std::filesystem::path> startMenuRoots() {
    std::vector<std::filesystem::path> roots;
    if (const char* appdata = std::getenv("APPDATA"))
        roots.push_back(pathFromUtf8(appdata) / "Microsoft" / "Windows" / "Start Menu" / "Programs");
    const char* programData = std::getenv("PROGRAMDATA");
    std::filesystem::path pd = programData ? pathFromUtf8(programData) : std::filesystem::path("C:\\ProgramData");
    roots.push_back(pd / "Microsoft" / "Windows" / "Start Menu" / "Programs");
    return roots;
}

}  // namespace wintrack
