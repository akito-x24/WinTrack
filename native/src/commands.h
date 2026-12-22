// The 27 backend commands (port of the #[tauri::command] functions in lib.rs).
// Portable: no Win32 here. OS actions are injected through CommandServices.
#pragma once
#include <functional>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>

#include "app_state.h"

namespace wintrack {

// Thrown for any command failure; what() is the string the UI receives.
struct CommandError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct CommandServices {
    // close_process: closes only the window the active soft lock was triggered for (see main.cpp /
    // SoftLockCoordinator::closeTarget); never kills by image name.
    std::function<void(const std::string& processName)> closeProcess;
    // Local date "%Y-%m-%d" (grant_app_more_time). Defaults to the system clock.
    std::function<std::string()> localDate;
};

class CommandRouter {
public:
    CommandRouter(AppState& state, std::mutex& mutex, CommandServices services = {});

    bool hasCommand(const std::string& cmd) const { return handlers_.count(cmd) > 0; }
    // Returns the JSON result (null for unit results). Throws CommandError.
    json invoke(const std::string& cmd, const json& args);

private:
    using Handler = std::function<json(const json& args)>;
    void registerAll();

    AppState& state_;
    std::mutex& mutex_;
    CommandServices services_;
    std::unordered_map<std::string, Handler> handlers_;
};

}  // namespace wintrack
