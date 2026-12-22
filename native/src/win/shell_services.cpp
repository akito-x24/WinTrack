#include "shell_services.h"

#include <shlobj.h>
#include <shobjidl.h>

#include <stdexcept>
#include <vector>

namespace wintrack::win {

namespace {
constexpr const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const wchar_t* kRunValueName = L"WinTrack";
}  // namespace

std::wstring currentExePath() {
    std::wstring buf(MAX_PATH, L'\0');
    while (true) {
        DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) return {};
        if (n < buf.size()) { buf.resize(n); return buf; }
        buf.resize(buf.size() * 2);
    }
}

std::wstring currentExeDirectory() {
    std::wstring p = currentExePath();
    size_t cut = p.find_last_of(L"\\/");
    return cut == std::wstring::npos ? L"." : p.substr(0, cut);
}

std::wstring localAppDataDir() {
    wchar_t buf[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return buf;
    return L".";
}

void closeWindowTargeted(uint64_t windowHandle, uint32_t pid, bool terminateIfStillRunning, unsigned graceMs) {
    HWND hwnd = reinterpret_cast<HWND>(static_cast<uintptr_t>(windowHandle));
    if (!hwnd || pid == 0 || pid == GetCurrentProcessId() || !IsWindow(hwnd)) return;

    DWORD owner = 0;
    GetWindowThreadProcessId(hwnd, &owner);
    if (owner != pid) return;  // the handle now belongs to another process, or the app is gone

    // Pin the process identity BEFORE asking it to close: while we hold this handle the PID cannot be
    // reused by another process, so a later terminate can only ever hit the process we meant.
    HANDLE process = nullptr;
    if (terminateIfStillRunning) {
        process = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pid);
        if (!process) return;
    }

    PostMessageW(hwnd, WM_CLOSE, 0, 0);

    if (process) {
        if (WaitForSingleObject(process, graceMs) == WAIT_TIMEOUT) TerminateProcess(process, 1);
        CloseHandle(process);
    }
}

void setAutostart(bool enabled) {
    if (enabled) {
        std::wstring value = L"\"" + currentExePath() + L"\" --hidden";
        LSTATUS rc = RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunValueName, REG_SZ, value.c_str(),
                                     static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
        if (rc != ERROR_SUCCESS) throw std::runtime_error("Failed to enable autostart");
    } else {
        LSTATUS rc = RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunValueName);
        if (rc != ERROR_SUCCESS && rc != ERROR_FILE_NOT_FOUND) throw std::runtime_error("Failed to disable autostart");
    }
}

bool isAutostartEnabled() {
    DWORD size = 0;
    return RegGetValueW(HKEY_CURRENT_USER, kRunKey, kRunValueName, RRF_RT_REG_SZ, nullptr, nullptr, &size) == ERROR_SUCCESS;
}

namespace {

std::optional<std::string> resultPath(IFileDialog* dlg) {
    ComPtr<IShellItem> item;
    if (FAILED(dlg->GetResult(item.put()))) return std::nullopt;
    PWSTR path = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) || !path) return std::nullopt;
    std::string out = wideToUtf8(path, static_cast<int>(wcslen(path)));
    CoTaskMemFree(path);
    return out;
}

}  // namespace

std::optional<std::string> pickSavePath(HWND owner, const std::string& format) {
    ensureComInitialized();
    ComPtr<IFileSaveDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_IFileSaveDialog, dlg.putVoid())))
        return std::nullopt;

    const bool csv = format == "csv";
    dlg->SetTitle(L"Save export file");
    dlg->SetFileName(csv ? L"wintrack-export.csv" : L"wintrack-export.json");
    dlg->SetDefaultExtension(csv ? L"csv" : L"json");
    COMDLG_FILTERSPEC filter = csv ? COMDLG_FILTERSPEC{L"CSV", L"*.csv"} : COMDLG_FILTERSPEC{L"JSON", L"*.json"};
    dlg->SetFileTypes(1, &filter);
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_OVERWRITEPROMPT | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);

    if (FAILED(dlg->Show(owner))) return std::nullopt;  // includes user cancel
    return resultPath(dlg.get());
}

std::optional<std::string> pickFolder(HWND owner, const std::string& titleUtf8) {
    ensureComInitialized();
    ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_IFileOpenDialog, dlg.putVoid())))
        return std::nullopt;

    std::wstring title = utf8ToWide(titleUtf8);
    if (!title.empty()) dlg->SetTitle(title.c_str());
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);

    if (FAILED(dlg->Show(owner))) return std::nullopt;
    return resultPath(dlg.get());
}

}  // namespace wintrack::win
