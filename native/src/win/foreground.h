// Port of get_foreground_app / get_idle_seconds (monitoring/mod.rs, Windows branch).
#pragma once
#include <cstdint>
#include <optional>

#include "tracker.h"

namespace wintrack::win {

std::optional<ForegroundApp> getForegroundApp();
uint64_t getIdleSeconds();

}  // namespace wintrack::win
