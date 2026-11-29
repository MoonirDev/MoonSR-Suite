#include "capture/window_size_fix.h"

#include "core/log.h"
#include "gpu/dpi_scope.h"

namespace moonsr {

namespace {

constexpr Size kStandard[] = {
    {640, 360},   {800, 600},   {854, 480},   {960, 540},   {1024, 576},  {1024, 768},  {1152, 648},  {1152, 864},
    {1280, 720},  {1280, 768},  {1280, 800},  {1280, 960},  {1280, 1024}, {1360, 768},  {1366, 768},  {1440, 900},
    {1600, 900},  {1600, 1024}, {1600, 1200}, {1680, 1050}, {1768, 992},  {1920, 1080}, {1920, 1200}, {2560, 1080},
    {2560, 1440}, {2560, 1600}, {3440, 1440}, {3840, 2160}};
constexpr uint32_t kMaxShortRows = 40; // about one title bar

bool ClientSizeOf(HWND window, Size& out) {
    RECT rc{};
    if (!GetClientRect(window, &rc) || rc.right <= 0 || rc.bottom <= 0) return false;
    out = {static_cast<uint32_t>(rc.right), static_cast<uint32_t>(rc.bottom)};
    return true;
}

} // namespace

Size SuggestedClientSize(Size client) {
    Size best{};
    for (const Size& s : kStandard) {
        if (s.width != client.width) continue;
        if (s.height == client.height) return {};
        if (s.height > client.height && s.height - client.height <= kMaxShortRows &&
            (best.Empty() || s.height < best.height))
            best = s;
    }
    return best;
}

ClientSizeResult CheckClientSize(HWND window, bool resize, DWORD timeoutMs) {
    ScopedPerMonitorDpi dpi;
    ClientSizeResult r;
    const LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
    if ((style & WS_CAPTION) != WS_CAPTION || IsZoomed(window) || IsIconic(window)) return r;
    if (!ClientSizeOf(window, r.before)) return r;
    r.wanted = SuggestedClientSize(r.before);
    if (r.wanted.Empty()) return r;
    r.state = ClientSizeFix::Detected;
    if (!resize) return r;

    r.state = ClientSizeFix::Refused;
    RECT outer{};
    if (!GetWindowRect(window, &outer)) return r;
    const int height = outer.bottom - outer.top + static_cast<int>(r.wanted.height - r.before.height);
    // Asynchronous, so a game that is not processing messages cannot block this thread.
    if (!SetWindowPos(window, nullptr, 0, 0, outer.right - outer.left, height,
                      SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_ASYNCWINDOWPOS)) {
        MSR_LOG_WARN(L"Window size fix: SetWindowPos failed: {}", HrToString(HRESULT_FROM_WIN32(GetLastError())));
        return r;
    }
    const auto reached = [&] {
        Size now{};
        return ClientSizeOf(window, now) && now.width == r.wanted.width && now.height == r.wanted.height;
    };
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    while (GetTickCount64() < deadline) {
        Sleep(10);
        if (!reached()) continue;
        // Let the target react, then confirm that it did not put its old size back.
        Sleep(100);
        if (reached()) {
            r.state = ClientSizeFix::Fixed;
            return r;
        }
    }
    MSR_LOG_WARN(L"Window size fix: window kept its {}x{} client area, wanted {}x{}", r.before.width, r.before.height,
                 r.wanted.width, r.wanted.height);
    return r;
}

} // namespace moonsr
