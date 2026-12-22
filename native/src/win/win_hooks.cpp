#include "win_hooks.h"

#include "browser_pwa.h"
#include "friendly_name.h"
#include "win_icons.h"

namespace wintrack::win {

PlatformHooks makeWindowsHooks() {
    PlatformHooks hooks;
    hooks.isPwaIdentifier = [](const std::string& id) { return pwa::isPwaIdentifier(id); };
    hooks.friendlyName = [](const std::string& path) { return getFriendlyName(path, getFileDescription); };
    hooks.extractIconBase64 = [](const std::string& path) { return extractIconBase64(path); };
    return hooks;
}

}  // namespace wintrack::win
