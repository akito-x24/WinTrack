#include "foreground.h"

#include "win_common.h"

#include <propsys.h>
#include <shobjidl.h>

#include <filesystem>

#include "browser_pwa.h"
#include "fspath.h"
#include "strutil.h"

namespace wintrack::win {

namespace {

// System.AppUserModel.ID = {9F4C2855-9F79-4B39-A8D0-E1D42DE1D5F3}, pid 5 (PKEY_AppUserModel_ID).
const PROPERTYKEY kAppUserModelId = {
    {0x9F4C2855, 0x9F79, 0x4B39, {0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3}}, 5};

std::optional<std::string> getWindowAppUserModelId(HWND hwnd) {
    ensureComInitialized();
    // Resolved dynamically: some toolchains' headers (e.g. MinGW) don't declare it.
    using GetStoreFn = HRESULT(WINAPI*)(HWND, REFIID, void**);
    static const GetStoreFn getStore = reinterpret_cast<GetStoreFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"shell32.dll"), "SHGetPropertyStoreForWindow")));
    if (!getStore) return std::nullopt;

    ComPtr<IPropertyStore> store;
    if (FAILED(getStore(hwnd, IID_IPropertyStore, store.putVoid()))) return std::nullopt;

    PROPVARIANT pv;
    PropVariantInit(&pv);
    if (FAILED(store->GetValue(kAppUserModelId, &pv))) return std::nullopt;

    std::optional<std::string> result;
    if (pv.vt == VT_LPWSTR && pv.pwszVal) {
        result = wideToUtf8(pv.pwszVal, static_cast<int>(wcsnlen(pv.pwszVal, 511)));
    } else if (pv.vt == VT_BSTR && pv.bstrVal) {
        result = wideToUtf8(pv.bstrVal, static_cast<int>(SysStringLen(pv.bstrVal)));
    }
    PropVariantClear(&pv);

    if (result && trimAscii(*result).empty()) result.reset();
    return result;
}

std::optional<MonitorBounds> getWindowMonitorBounds(HWND hwnd) {
    HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    if (!monitor) return std::nullopt;
    MONITORINFO info{};
    info.cbSize = sizeof(MONITORINFO);
    if (!GetMonitorInfoW(monitor, &info)) return std::nullopt;
    MonitorBounds b;
    b.x = info.rcMonitor.left;
    b.y = info.rcMonitor.top;
    b.width = info.rcMonitor.right - info.rcMonitor.left;
    b.height = info.rcMonitor.bottom - info.rcMonitor.top;
    return b;
}

bool isUwpHostProcess(const std::string& exeName) {
    std::string l = toLowerAscii(exeName);
    return l == "applicationframehost.exe" || l == "runtimebroker.exe" || l == "wwahost.exe";
}

bool isWindowsAppsPath(const std::string& path) {
    return containsStr(toLowerAscii(path), "\\program files\\windowsapps\\");
}

bool isPackagedAppUserModelId(const std::string& id) {
    return id.find('!') != std::string::npos && id.find('\\') == std::string::npos &&
           id.find('/') == std::string::npos;
}

std::optional<std::pair<std::string, std::string>> resolveUwpForegroundApp(
    const std::optional<std::string>& aumidOpt, const std::string& windowTitle) {
    if (!aumidOpt) return std::nullopt;
    std::string aumid = trimAscii(*aumidOpt);
    if (!isPackagedAppUserModelId(aumid)) return std::nullopt;
    std::string appName = !trimAscii(windowTitle).empty() ? windowTitle : aumid;
    return std::make_pair(appName, aumid);
}

}  // namespace

std::optional<ForegroundApp> getForegroundApp() {
    HWND hwnd = GetForegroundWindow();
    if (!hwnd) return std::nullopt;

    wchar_t titleBuf[512] = {};
    int titleLen = GetWindowTextW(hwnd, titleBuf, 512);
    std::string windowTitle = titleLen > 0 ? wideToUtf8(titleBuf, titleLen) : std::string();

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0) return std::nullopt;

    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return std::nullopt;
    wchar_t pathBuf[1024] = {};
    DWORD pathLen = 1024;
    BOOL ok = QueryFullProcessImageNameW(process, 0 /*PROCESS_NAME_WIN32*/, pathBuf, &pathLen);
    CloseHandle(process);
    if (!ok || pathLen == 0) return std::nullopt;

    std::string executablePath = wideToUtf8(pathBuf, static_cast<int>(pathLen));
    std::string exeName = pathToUtf8(pathFromUtf8(executablePath).filename());
    if (exeName.empty()) exeName = executablePath;

    auto aumid = getWindowAppUserModelId(hwnd);
    auto bounds = getWindowMonitorBounds(hwnd);

    if (auto browser = pwa::browserFromProcessName(exeName)) {
        if (auto resolved = pwa::resolveBrowserPwa(*browser, executablePath, aumid, windowTitle)) {
            ForegroundApp app;
            app.appName = resolved->displayName;
            app.executablePath = resolved->stableIdentifier;
            app.windowTitle = windowTitle;
            app.processName = exeName;
            app.monitorBounds = bounds;
            app.windowHandle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hwnd));
            app.processId = pid;
            return app;
        }
    }

    std::string appName = exeName, appPath = executablePath;
    if (isUwpHostProcess(exeName) || isWindowsAppsPath(executablePath)) {
        if (auto uwp = resolveUwpForegroundApp(aumid, windowTitle)) {
            appName = uwp->first;
            appPath = uwp->second;
        }
    }

    ForegroundApp app;
    app.appName = appName;
    app.executablePath = appPath;
    app.windowTitle = windowTitle;
    app.processName = exeName;
    app.monitorBounds = bounds;
            app.windowHandle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hwnd));
            app.processId = pid;
    return app;
}

uint64_t getIdleSeconds() {
    LASTINPUTINFO info{};
    info.cbSize = sizeof(LASTINPUTINFO);
    if (!GetLastInputInfo(&info)) return 0;
    DWORD now = GetTickCount();
    DWORD idleMs = now >= info.dwTime ? now - info.dwTime : 0;  // saturating, like Rust
    return idleMs / 1000;
}

}  // namespace wintrack::win
