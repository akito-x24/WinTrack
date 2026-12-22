// Windows-only helpers shared by the Win32 modules.
#pragma once
#ifndef _WIN32
#error "win/ sources are Windows-only"
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <objbase.h>

#include <string>
#include <utility>

namespace wintrack::win {

inline std::string wideToUtf8(const wchar_t* w, int len) {
    if (!w || len <= 0) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w, len, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, len, s.data(), n, nullptr, nullptr);
    return s;
}
inline std::string wideToUtf8(const std::wstring& w) { return wideToUtf8(w.data(), static_cast<int>(w.size())); }

inline std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

// Minimal COM smart pointer (avoids a WRL/ATL dependency).
template <typename T>
class ComPtr {
public:
    ComPtr() = default;
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;
    ComPtr(ComPtr&& o) noexcept : p_(std::exchange(o.p_, nullptr)) {}
    ~ComPtr() { reset(); }
    void reset() { if (p_) { p_->Release(); p_ = nullptr; } }
    T** put() { reset(); return &p_; }
    void** putVoid() { reset(); return reinterpret_cast<void**>(&p_); }
    T* get() const { return p_; }
    T* operator->() const { return p_; }
    explicit operator bool() const { return p_ != nullptr; }
private:
    T* p_ = nullptr;
};

// Initialises COM (STA) once per calling thread; the monitor thread is a plain
// std::thread so nothing else does it for us.
inline void ensureComInitialized() {
    struct Guard {
        bool ok;
        Guard() { HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); ok = SUCCEEDED(hr); }
        ~Guard() { if (ok) CoUninitialize(); }
    };
    thread_local Guard guard;
    (void)guard;
}

// RAII GDI object holder.
struct GdiObject {
    HGDIOBJ h;
    explicit GdiObject(HGDIOBJ o) : h(o) {}
    ~GdiObject() { if (h) DeleteObject(h); }
    GdiObject(const GdiObject&) = delete;
    GdiObject& operator=(const GdiObject&) = delete;
};

}  // namespace wintrack::win
