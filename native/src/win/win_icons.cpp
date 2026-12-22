#include "win_icons.h"

#include "win_common.h"

#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wincodec.h>

#include <cstdint>
#include <fstream>
#include <vector>

#include "base64.h"
#include "browser_pwa.h"
#include "database.h"  // seemsUwpPackageId / isWindowsAppsExecutablePath
#include "fspath.h"
#include "manifest_icons.h"

namespace wintrack::win {

namespace {

constexpr int kIconSize = 64;

// BGRA (straight alpha, top-down) -> PNG -> Base64, all in memory via WIC.
std::optional<std::string> encodeBgraAsBase64Png(const std::vector<uint8_t>& bgra, UINT width, UINT height) {
    if (width == 0 || height == 0 || bgra.size() != static_cast<size_t>(width) * height * 4) return std::nullopt;
    ensureComInitialized();

    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IWICImagingFactory, factory.putVoid())))
        return std::nullopt;

    ComPtr<IStream> stream;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, stream.put()))) return std::nullopt;

    ComPtr<IWICBitmapEncoder> encoder;
    if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.put()))) return std::nullopt;
    if (FAILED(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache))) return std::nullopt;

    ComPtr<IWICBitmapFrameEncode> frame;
    if (FAILED(encoder->CreateNewFrame(frame.put(), nullptr))) return std::nullopt;
    if (FAILED(frame->Initialize(nullptr))) return std::nullopt;
    if (FAILED(frame->SetSize(width, height))) return std::nullopt;

    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(frame->SetPixelFormat(&format)) || !IsEqualGUID(format, GUID_WICPixelFormat32bppBGRA))
        return std::nullopt;

    if (FAILED(frame->WritePixels(height, width * 4, static_cast<UINT>(bgra.size()),
                                  const_cast<BYTE*>(bgra.data()))))
        return std::nullopt;
    if (FAILED(frame->Commit()) || FAILED(encoder->Commit())) return std::nullopt;

    STATSTG stat{};
    if (FAILED(stream->Stat(&stat, STATFLAG_NONAME))) return std::nullopt;
    LARGE_INTEGER zero{};
    if (FAILED(stream->Seek(zero, STREAM_SEEK_SET, nullptr))) return std::nullopt;

    std::vector<uint8_t> png(static_cast<size_t>(stat.cbSize.QuadPart));
    ULONG read = 0;
    if (FAILED(stream->Read(png.data(), static_cast<ULONG>(png.size()), &read)) || read != png.size())
        return std::nullopt;
    return base64Encode(png);
}

BITMAPINFO makeTopDown32(int width, int height) {
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = width;
    bi.bmiHeader.biHeight = -height;  // negative = top-down rows
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    return bi;
}

// Monochrome icon mask read as 32-bit: white = transparent, otherwise opaque.
std::optional<std::vector<uint8_t>> readIconMask(HDC dc, HBITMAP mask, int width, int height) {
    if (!mask) return std::nullopt;
    BITMAPINFO bi = makeTopDown32(width, height);
    std::vector<uint8_t> px(static_cast<size_t>(width) * height * 4);
    if (GetDIBits(dc, mask, 0, static_cast<UINT>(height), px.data(), &bi, DIB_RGB_COLORS) == 0)
        return std::nullopt;
    std::vector<uint8_t> out(static_cast<size_t>(width) * height);
    for (size_t i = 0; i < out.size(); ++i) {
        bool transparent = px[i * 4] > 127 && px[i * 4 + 1] > 127 && px[i * 4 + 2] > 127;
        out[i] = transparent ? 0 : 255;
    }
    return out;
}

std::optional<std::string> encodeHiconAsBase64Png(HICON icon) {
    ICONINFO info{};
    if (!GetIconInfo(icon, &info)) return std::nullopt;
    GdiObject color(info.hbmColor), mask(info.hbmMask);  // always freed

    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return std::nullopt;
    struct DcGuard { HDC d; ~DcGuard() { DeleteDC(d); } } dcGuard{dc};

    if (!info.hbmColor) return std::nullopt;  // monochrome icon: not supported (same as Rust)

    BITMAP bm{};
    if (GetObjectW(info.hbmColor, sizeof(BITMAP), &bm) == 0) return std::nullopt;
    const int width = bm.bmWidth, height = bm.bmHeight;
    if (width <= 0 || height <= 0) return std::nullopt;

    BITMAPINFO bi = makeTopDown32(width, height);
    std::vector<uint8_t> bgra(static_cast<size_t>(width) * height * 4);
    if (GetDIBits(dc, info.hbmColor, 0, static_cast<UINT>(height), bgra.data(), &bi, DIB_RGB_COLORS) == 0)
        return std::nullopt;

    bool hasAlpha = false;
    for (size_t i = 3; i < bgra.size(); i += 4)
        if (bgra[i] != 0) { hasAlpha = true; break; }

    std::optional<std::vector<uint8_t>> maskPx;
    if (!hasAlpha) maskPx = readIconMask(dc, info.hbmMask, width, height);

    for (size_t i = 0; i < static_cast<size_t>(width) * height; ++i)
        bgra[i * 4 + 3] = hasAlpha ? bgra[i * 4 + 3] : (maskPx ? (*maskPx)[i] : 255);

    return encodeBgraAsBase64Png(bgra, static_cast<UINT>(width), static_cast<UINT>(height));
}

std::optional<std::string> encodeHbitmapAsBase64Png(HBITMAP bitmap) {
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return std::nullopt;
    struct DcGuard { HDC d; ~DcGuard() { DeleteDC(d); } } dcGuard{dc};

    BITMAP bm{};
    if (GetObjectW(bitmap, sizeof(BITMAP), &bm) == 0) return std::nullopt;
    const int width = bm.bmWidth, height = bm.bmHeight;
    if (width <= 0 || height <= 0) return std::nullopt;

    BITMAPINFO bi = makeTopDown32(width, height);
    std::vector<uint8_t> bgra(static_cast<size_t>(width) * height * 4);
    if (GetDIBits(dc, bitmap, 0, static_cast<UINT>(height), bgra.data(), &bi, DIB_RGB_COLORS) == 0)
        return std::nullopt;
    return encodeBgraAsBase64Png(bgra, static_cast<UINT>(width), static_cast<UINT>(height));
}

std::optional<std::string> encodeIconFileBase64(const std::filesystem::path& path) {
    std::string ext = pathToUtf8(path.extension());
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (ext == ".png") {
        std::ifstream f(path, std::ios::binary);
        if (!f) return std::nullopt;
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        return base64Encode(bytes);
    }
    return extractExecutableIconBase64(pathToUtf8(path));
}

}  // namespace

std::optional<std::string> extractExecutableIconBase64(const std::string& pathUtf8) {
    std::wstring wide = utf8ToWide(pathUtf8);
    HICON icon = nullptr;

    if (wide.size() < MAX_PATH) {
        wchar_t buffer[MAX_PATH] = {};
        wide.copy(buffer, wide.size());
        HICON icons[1] = {nullptr};
        UINT count = PrivateExtractIconsW(buffer, 0, kIconSize, kIconSize, icons, nullptr, 1, 0);
        if (count > 0 && count != 0xFFFFFFFFu && icons[0]) icon = icons[0];
    }

    // ExtractIconExW is the compatibility fallback when no high-resolution icon is exposed.
    if (!icon) {
        HICON large = nullptr;
        UINT count = ExtractIconExW(wide.c_str(), 0, &large, nullptr, 1);
        if (count == 0 || !large) return std::nullopt;
        icon = large;
    }

    auto result = encodeHiconAsBase64Png(icon);
    DestroyIcon(icon);
    return result;
}

std::optional<std::string> extractAppUserModelIdIconBase64(const std::string& aumid) {
    ensureComInitialized();
    std::wstring shellPath = L"shell:AppsFolder\\" + utf8ToWide(aumid);

    ComPtr<IShellItem> item;
    if (FAILED(SHCreateItemFromParsingName(shellPath.c_str(), nullptr, IID_IShellItem, item.putVoid())))
        return std::nullopt;
    ComPtr<IShellItemImageFactory> factory;
    if (FAILED(item->QueryInterface(IID_IShellItemImageFactory, factory.putVoid()))) return std::nullopt;

    HBITMAP bitmap = nullptr;
    SIZE size{kIconSize, kIconSize};
    if (FAILED(factory->GetImage(size, SIIGBF_RESIZETOFIT, &bitmap)) || !bitmap) return std::nullopt;

    auto result = encodeHbitmapAsBase64Png(bitmap);
    DeleteObject(bitmap);
    return result;
}

std::optional<std::string> extractWindowsAppsManifestIconBase64(const std::string& exePathUtf8) {
    auto candidates = windowsAppsManifestIconCandidates(exePathUtf8);
    for (auto it = candidates.rbegin(); it != candidates.rend(); ++it)  // largest file first
        if (auto b64 = encodeIconFileBase64(*it)) return b64;
    return std::nullopt;
}

std::optional<std::string> getFileDescription(const std::string& exePathUtf8) {
    std::wstring wide = utf8ToWide(exePathUtf8);
    DWORD handle = 0;
    DWORD size = GetFileVersionInfoSizeW(wide.c_str(), &handle);
    if (size == 0) return std::nullopt;

    std::vector<uint8_t> buffer(size);
    if (!GetFileVersionInfoW(wide.c_str(), 0, size, buffer.data())) return std::nullopt;

    void* ptr = nullptr;
    UINT len = 0;
    if (!VerQueryValueW(buffer.data(), L"\\StringFileInfo\\040904B0\\FileDescription", &ptr, &len))
        return std::nullopt;
    if (!ptr || len == 0) return std::nullopt;

    std::wstring text(static_cast<const wchar_t*>(ptr), len);
    while (!text.empty() && text.back() == L'\0') text.pop_back();
    std::string utf8 = wideToUtf8(text);
    // trim ASCII whitespace
    size_t b = 0, e = utf8.size();
    while (b < e && std::isspace(static_cast<unsigned char>(utf8[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(utf8[e - 1]))) --e;
    utf8 = utf8.substr(b, e - b);
    if (utf8.empty()) return std::nullopt;
    return utf8;
}

std::optional<std::string> extractIconBase64(const std::string& exePath) {
    if (pwa::isPwaIdentifier(exePath)) {
        auto iconPath = pwa::iconPathForIdentifier(exePath);
        if (!iconPath) return std::nullopt;
        if (auto png = pwa::encodePngIcon(*iconPath)) return png;
        return extractExecutableIconBase64(pathToUtf8(*iconPath));
    }
    if (seemsUwpPackageId(exePath)) return extractAppUserModelIdIconBase64(exePath);
    if (isWindowsAppsExecutablePath(exePath)) {
        if (auto b = extractWindowsAppsManifestIconBase64(exePath)) return b;
        return extractExecutableIconBase64(exePath);
    }
    return extractExecutableIconBase64(exePath);
}

}  // namespace wintrack::win
