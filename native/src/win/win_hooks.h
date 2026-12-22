// Wires the Windows services into the portable database layer.
#pragma once
#include "database.h"

namespace wintrack::win {

PlatformHooks makeWindowsHooks();

}  // namespace wintrack::win
