// Console smoke test for capture/window_size_fix: real windows on their own thread. Needs an interactive desktop.
#include "capture/window_size_fix.h"
#include "gpu/dpi_scope.h"

#include <atomic>
#include <cstdio>
#include <thread>

using namespace moonsr;

namespace {
enum class Kind { Normal, Refuses, Reverts, Hung };
Kind g_kind;
std::atomic<HWND> g_hwnd{nullptr};
std::atomic<bool> g_locked{false};
int g_fail = 0;

void Check(bool ok, const char* what) {
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_fail;
}

LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_WINDOWPOSCHANGING && g_locked && g_kind == Kind::Refuses)
        reinterpret_cast<WINDOWPOS*>(l)->flags |= SWP_NOSIZE;
    if (m == WM_SIZE && g_locked && g_kind == Kind::Reverts && HIWORD(l) == 720) SetTimer(h, 1, 15, nullptr);
    if (m == WM_TIMER) {
        KillTimer(h, 1);
        RECT r;
        GetWindowRect(h, &r);
        SetWindowPos(h, nullptr, 0, 0, r.right - r.left, r.bottom - r.top - 11,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    if (m == WM_DESTROY) PostQuitMessage(0);
    return DefWindowProcW(h, m, w, l);
}

struct Outcome {
    ClientSizeResult result;
    RECT client{};
    LONG dx = 0, dy = 0;
    ULONGLONG ms = 0;
};

Outcome Run(Kind kind, DWORD style, int cw, int ch, bool resize) {
    g_kind = kind;
    g_hwnd = nullptr;
    g_locked = false;
    std::atomic<bool> release{false};
    std::thread t([&] {
        ScopedPerMonitorDpi dpi;
        RECT r{0, 0, cw, ch};
        AdjustWindowRectExForDpi(&r, style, FALSE, WS_EX_NOACTIVATE, GetDpiForSystem());
        HWND h = CreateWindowExW(WS_EX_NOACTIVATE, L"MsrSizeSmoke", L"MoonSR window size test", style, 40, 40,
                                 r.right - r.left, r.bottom - r.top, nullptr, nullptr, GetModuleHandleW(nullptr),
                                 nullptr);
        ShowWindow(h, SW_SHOWNOACTIVATE);
        g_locked = true;
        g_hwnd = h;
        while (kind == Kind::Hung && !release) Sleep(5);
        MSG m;
        while (GetMessageW(&m, nullptr, 0, 0) > 0) DispatchMessageW(&m);
    });
    while (!g_hwnd) Sleep(1);
    HWND h = g_hwnd;
    ScopedPerMonitorDpi dpi;
    RECT before{}, after{};
    GetWindowRect(h, &before);
    Outcome o;
    const ULONGLONG start = GetTickCount64();
    o.result = CheckClientSize(h, resize);
    o.ms = GetTickCount64() - start;
    GetClientRect(h, &o.client);
    GetWindowRect(h, &after);
    o.dx = after.left - before.left;
    o.dy = after.top - before.top;
    release = true;
    PostMessageW(h, WM_CLOSE, 0, 0);
    t.join();
    return o;
}
} // namespace

int main() {
    struct {
        Size in, out;
    } cases[] = {{{1280, 709}, {1280, 720}}, {{1280, 720}, {}}, {{1280, 679}, {}},           {{1280, 721}, {}},
                 {{1280, 768}, {}},          {{1279, 709}, {}}, {{1920, 1041}, {1920, 1080}}, {{0, 0}, {}}};
    for (const auto& c : cases) {
        const Size s = SuggestedClientSize(c.in);
        char t[96];
        sprintf_s(t, "suggest %ux%u -> %ux%u", c.in.width, c.in.height, s.width, s.height);
        Check(s.width == c.out.width && s.height == c.out.height, t);
    }
    WNDCLASSW wc{};
    wc.lpfnWndProc = Proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"MsrSizeSmoke";
    RegisterClassW(&wc);

    constexpr DWORD caption = WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    Outcome o = Run(Kind::Normal, caption, 1280, 709, true);
    Check(o.result.state == ClientSizeFix::Fixed && o.client.right == 1280 && o.client.bottom == 720 && !o.dx && !o.dy,
          "short window fixed, position kept");
    o = Run(Kind::Normal, caption | WS_THICKFRAME, 1280, 709, true);
    Check(o.result.state == ClientSizeFix::Fixed && o.client.bottom == 720, "resizable short window fixed");
    o = Run(Kind::Normal, caption, 1280, 709, false);
    Check(o.result.state == ClientSizeFix::Detected && o.client.bottom == 709, "report only does not resize");
    o = Run(Kind::Normal, caption, 1280, 720, true);
    Check(o.result.state == ClientSizeFix::NotNeeded && o.client.bottom == 720, "correct window untouched");
    o = Run(Kind::Normal, WS_POPUP, 1280, 709, true);
    Check(o.result.state == ClientSizeFix::NotNeeded && o.client.bottom == 709, "borderless window untouched");
    o = Run(Kind::Refuses, caption, 1280, 709, true);
    Check(o.result.state == ClientSizeFix::Refused && o.client.bottom == 709, "refusing window reported");
    o = Run(Kind::Reverts, caption, 1280, 709, true);
    Check(o.result.state == ClientSizeFix::Refused && o.ms < 1500, "reverting window reported");
    o = Run(Kind::Hung, caption, 1280, 709, true);
    Check(o.result.state == ClientSizeFix::Refused && o.ms < 1500, "hung window does not block");
    Check(CheckClientSize(nullptr, true).state == ClientSizeFix::NotNeeded, "null window ignored");
    printf("%d failure(s)\n", g_fail);
    return g_fail ? 1 : 0;
}
