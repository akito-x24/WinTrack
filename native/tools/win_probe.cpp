// Manual verification tool for the Windows-only code (Phase 2). Build target: win_probe.
//
//   win_probe fg [seconds]      Print the foreground app once per second (default 15 s).
//                               Switch between Win32 / UWP / PWA windows while it runs.
//   win_probe icon <path|AUMID> [out.png]
//                               Extract the icon exactly like the tracker does and write
//                               the decoded PNG so you can open it. Accepts an .exe path,
//                               a UWP AUMID ("Pkg_xxx!App"), a WindowsApps exe, or a
//                               wintrack-pwa:// identifier.
//   win_probe name <path>       Show the friendly name the tracker would store.
//   win_probe idle              Print seconds since last input (move the mouse and rerun).
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>

#include "foreground.h"
#include "friendly_name.h"
#include "win_icons.h"

using namespace wintrack;

static std::string b64decode(const std::string& in) {
    static const std::string T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    int val = 0, bits = -8;
    for (unsigned char c : in) {
        if (c == '=') break;
        size_t p = T.find(static_cast<char>(c));
        if (p == std::string::npos) continue;
        val = (val << 6) + static_cast<int>(p);
        bits += 6;
        if (bits >= 0) { out.push_back(static_cast<char>((val >> bits) & 0xFF)); bits -= 8; }
    }
    return out;
}

int main(int argc, char** argv) {
    if (argc < 2) { std::puts("usage: win_probe fg|icon|name|idle ..."); return 2; }
    std::string cmd = argv[1];

    if (cmd == "fg") {
        int secs = argc > 2 ? std::atoi(argv[2]) : 15;
        for (int i = 0; i < secs; ++i) {
            auto fg = win::getForegroundApp();
            if (!fg) std::puts("(no foreground app)");
            else
                std::printf("name=\"%s\"\n  id=\"%s\"\n  title=\"%s\"\n  process=%s  monitor=%s\n",
                            fg->appName.c_str(), fg->executablePath.c_str(), fg->windowTitle.c_str(),
                            fg->processName.c_str(), fg->monitorBounds ? "yes" : "no");
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
        return 0;
    }
    if (cmd == "icon" && argc > 2) {
        auto b64 = win::extractIconBase64(argv[2]);
        if (!b64) { std::puts("NO ICON (extraction returned nothing)"); return 1; }
        std::string png = b64decode(*b64);
        std::string out = argc > 3 ? argv[3] : "icon.png";
        std::ofstream(out, std::ios::binary) << png;
        bool isPng = png.size() > 8 && png.compare(1, 3, "PNG") == 0;
        std::printf("wrote %s (%zu bytes, PNG signature %s)\n", out.c_str(), png.size(), isPng ? "ok" : "MISSING");
        return isPng ? 0 : 1;
    }
    if (cmd == "name" && argc > 2) {
        auto n = getFriendlyName(argv[2], win::getFileDescription);
        std::printf("%s\n", n ? n->c_str() : "(none)");
        return 0;
    }
    if (cmd == "idle") {
        std::printf("%llu s idle\n", static_cast<unsigned long long>(win::getIdleSeconds()));
        return 0;
    }
    std::puts("bad arguments");
    return 2;
}
