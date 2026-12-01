// Console smoke test for src/cursor/cursor_confine and its use by the engine. Checks the real GetClipCursor result.
// Opens moonsr_testpattern windows, brings them to the front and confines the real cursor for about a minute; needs an
// interactive desktop nobody is using meanwhile. --rules runs only the side-effect-free rule tests;
// --windows, --crash, --engine run one of the other parts, --fail-fast ends at the first failure.
#include "cursor/cursor_confine.h"
#include "engine/engine.h"
#include "gpu/dpi_scope.h"

#include <tlhelp32.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>

using namespace moonsr;

namespace {
int g_fail = 0;
bool g_failFast = false;
std::vector<HANDLE> g_children; // taken down when a run ends early (a frozen one would stay)

void Check(bool ok, const char* what) {
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    fflush(stdout);
    if (ok) return;
    ++g_fail;
    if (!g_failFast) return;
    ClipCursor(nullptr);
    for (HANDLE h : g_children) TerminateProcess(h, 1);
    Sleep(800); // guards end
    ExitProcess(1);
}
bool Eq(const RECT& a, const RECT& b) { return EqualRect(&a, &b) != FALSE; }
RECT Screen() {
    const int x = GetSystemMetrics(SM_XVIRTUALSCREEN), y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    return {x, y, x + GetSystemMetrics(SM_CXVIRTUALSCREEN), y + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
}
RECT Clip() {
    RECT r{};
    GetClipCursor(&r);
    return r;
}
bool Free() { return Eq(Clip(), Screen()); }
RECT Client(HWND h) {
    RECT r{};
    POINT o{0, 0};
    GetClientRect(h, &r);
    ClientToScreen(h, &o);
    OffsetRect(&r, o.x, o.y);
    const RECT s = Screen();
    RECT on{};
    IntersectRect(&on, &r, &s);
    return on;
}
void Pump() {
    MSG m;
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
}
bool Until(const std::function<bool()>& f, DWORD ms = 1500) {
    const ULONGLONG end = GetTickCount64() + ms;
    while (GetTickCount64() < end) {
        Pump();
        if (f()) return true;
        Sleep(2);
    }
    return f();
}
// f holds all the time (the watcher had several polls to change it).
bool Stays(const std::function<bool()>& f, DWORD ms = 400) {
    return !Until([&] { return !f(); }, ms);
}
bool Front(HWND h) {
    for (int i = 0; i < 20 && GetForegroundWindow() != h; ++i) {
        const DWORD fg = GetWindowThreadProcessId(GetForegroundWindow(), nullptr), self = GetCurrentThreadId();
        const bool attached = fg && fg != self && AttachThreadInput(self, fg, TRUE);
        BringWindowToTop(h);
        SetForegroundWindow(h);
        if (attached) AttachThreadInput(self, fg, FALSE);
        Until([&] { return GetForegroundWindow() == h; }, 100);
    }
    return GetForegroundWindow() == h;
}

std::wstring g_dir;

struct Process {
    PROCESS_INFORMATION pi{};
    Process(const std::wstring& exe, const std::wstring& args) {
        std::wstring cmd = L"\"" + exe + L"\" " + args;
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_FORCEOFFFEEDBACK;
        CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
        g_children.push_back(pi.hProcess);
    }
    ~Process() {
        Kill();
        std::erase(g_children, pi.hProcess);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    void Kill() {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 3000);
    }
    bool Alive() const { return WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT; }
};

struct Game : Process { // a moonsr_testpattern window at a known place
    HWND hwnd = nullptr;
    explicit Game(const wchar_t* args = L"--width 640 --height 360 --x 300 --y 200 --fps 60 --seconds 120")
        : Process(g_dir + L"moonsr_testpattern.exe", args) {
        Until([&] {
            HWND h = nullptr;
            while ((h = FindWindowExW(nullptr, h, L"MoonSRTestPattern", nullptr)) != nullptr) {
                DWORD pid = 0;
                GetWindowThreadProcessId(h, &pid);
                if (pid == pi.dwProcessId && IsWindowVisible(h)) hwnd = h;
            }
            return hwnd != nullptr;
        }, 5000);
        Sleep(100);
        Check(hwnd && Front(hwnd), "(test pattern window is in front)");
    }
    HMONITOR Monitor() const { return MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST); }
    bool Confined() const { return Eq(Clip(), Client(hwnd)); }
};

std::vector<DWORD> ChildrenOf(DWORD pid, const wchar_t* exe) {
    std::vector<DWORD> found;
    const HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W e{};
    e.dwSize = sizeof(e);
    for (BOOL ok = Process32FirstW(s, &e); ok; ok = Process32NextW(s, &e))
        if (e.th32ParentProcessID == pid && _wcsicmp(e.szExeFile, exe) == 0) found.push_back(e.th32ProcessID);
    CloseHandle(s);
    return found;
}
std::vector<HANDLE> Suspend(DWORD pid) {
    std::vector<HANDLE> threads;
    const HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 e{};
    e.dwSize = sizeof(e);
    for (BOOL ok = Thread32First(s, &e); ok; ok = Thread32Next(s, &e)) {
        if (e.th32OwnerProcessID != pid) continue;
        const HANDLE t = OpenThread(THREAD_SUSPEND_RESUME, FALSE, e.th32ThreadID);
        if (!t) continue;
        SuspendThread(t);
        threads.push_back(t);
    }
    CloseHandle(s);
    return threads;
}
constexpr wchar_t kSelf[] = L"moonsr_cursor_confine_smoke.exe";

void Rules() {
    // Negative coordinates throughout: a monitor left of and above the primary one.
    const RECT screen{-2560, -1440, 1920, 1080}, game{-2000, -1000, -720, -280}, inner{-1500, -800, -1400, -700};
    const RECT wide{-2100, -1100, -700, -200}, across{-1500, -800, 100, 100};
    ClipInput in;
    in.screen = in.current = screen;
    in.desired = game;
    const auto D = [&](bool allowed, const RECT& cur, std::optional<RECT> ours, bool tightened = false) {
        in.allowed = allowed;
        in.current = cur;
        in.ours = ours;
        in.oursFor = ours ? *ours : RECT{};
        in.tightened = tightened;
        return DecideClip(in);
    };
    Check(D(true, screen, {}) == ClipAction::Apply, "rule: nothing clipped, game in front -> apply");
    Check(D(true, screen, {}, true) == ClipAction::Apply, "rule: clip dropped earlier -> apply again");
    Check(D(false, screen, {}) == ClipAction::None, "rule: game not in front -> nothing");
    Check(D(false, inner, {}) == ClipAction::None, "rule: not in front, foreign clip -> left alone");
    Check(D(true, game, game) == ClipAction::None, "rule: ours in effect -> nothing");
    Check(D(true, wide, wide) == ClipAction::Apply, "rule: ours, window moved -> follow");
    Check(D(false, game, game) == ClipAction::Release, "rule: ours, no longer allowed -> release");
    Check(D(true, inner, game, true) == ClipAction::Forget, "rule: replaced by a smaller one -> not ours any more");
    Check(D(true, wide, game, true) == ClipAction::Forget, "rule: replaced by a wider one -> not ours any more");
    Check(D(false, inner, game, true) == ClipAction::Forget, "rule: replaced, not allowed -> never released for the other");
    Check(D(true, inner, {}) == ClipAction::None, "rule: smaller foreign clip -> left alone");
    Check(D(true, game, {}) == ClipAction::None, "rule: equal foreign clip -> left alone");
    Check(D(true, wide, {}) == ClipAction::Apply, "rule: wider clip from before ours -> tightened");
    Check(D(true, across, {}) == ClipAction::Apply, "rule: overlapping clip from before ours -> tightened");
    Check(Eq(ClipTarget(in), RECT{-1500, -800, -720, -280}), "rule: ... to the common part, never wider than it was");
    D(true, wide, {});
    Check(Eq(ClipTarget(in), game), "rule: wider clip -> the client area");
    D(true, screen, {});
    Check(Eq(ClipTarget(in), game), "rule: nothing clipped -> the client area");
    Check(D(true, RECT{100, 100, 300, 300}, {}) == ClipAction::None, "rule: clip elsewhere -> left alone");
    Check(D(true, RECT{-2100, -1100, -1990, -990}, {}) == ClipAction::None, "rule: hardly overlapping clip -> left alone");
    const RECT cut{-2000, -1000, -1800, -280};
    in.screen = RECT{-2560, -1440, -1800, 1080}; // a monitor went away and Windows cut our clip down
    Check(D(false, cut, game) == ClipAction::Release, "rule: ours cut down by a monitor change -> still released");
    in.screen = screen;
    D(true, across, {});
    in.ours = ClipTarget(in);
    in.oursFor = game;
    in.current = *in.ours;
    Check(DecideClip(in) == ClipAction::None, "rule: tightened clip is not widened again");
    Check(D(true, wide, {}, true) == ClipAction::None, "rule: wider clip set after ours -> left alone");
}

void WindowTests() {
    CursorConfine confine;
    {
        Game g;
        confine.Start(g.hwnd, g.Monitor());
        Check(Until([&] { return g.Confined(); }), "applied: clip equals the client area");
        Check(Stays([&] { return g.Confined(); }, 4500), "and stays, also past the guard's time limit");

        SetWindowPos(g.hwnd, nullptr, 420, 310, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        Check(Until([&] { return g.Confined(); }), "follows a move");
        SetWindowPos(g.hwnd, nullptr, 0, 0, 900, 500, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        Check(Until([&] { return g.Confined(); }), "follows a resize");
        const RECT s = Screen();
        SetWindowPos(g.hwnd, nullptr, s.left - 200, 200, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        Check(Until([&] { return g.Confined() && Clip().left == s.left; }), "partly off screen: clipped to the visible part");
        struct Ctx { std::vector<RECT> r; } ctx;
        EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR, HDC, LPRECT r, LPARAM p) -> BOOL {
            reinterpret_cast<Ctx*>(p)->r.push_back(*r);
            return TRUE;
        }, reinterpret_cast<LPARAM>(&ctx));
        SetWindowPos(g.hwnd, nullptr, s.left - 880, 200, 900, 500, SWP_NOZORDER | SWP_NOACTIVATE);
        Sleep(150);
        Check(Client(g.hwnd).right - Client(g.hwnd).left < 64 && Until(Free) && Stays(Free), "only a sliver on screen: released");
        for (LONG x = s.left; x < s.right; x += 20) { // a spot of the virtual screen that no monitor shows, if there is one
            const RECT spot{x, s.bottom - 200, x + 700, s.bottom};
            if (MonitorFromRect(&spot, MONITOR_DEFAULTTONULL)) continue;
            SetWindowPos(g.hwnd, nullptr, x + 8, s.bottom - 200, 900, 500, SWP_NOZORDER | SWP_NOACTIVATE);
            Sleep(150);
            Check(Until(Free) && Stays(Free), "where no monitor is: not confined");
            break;
        }
        for (const RECT& m : ctx.r) {
            SetWindowPos(g.hwnd, nullptr, m.left + 60, m.top + 60, 700, 450, SWP_NOZORDER | SWP_NOACTIVATE);
            Sleep(100);
            char text[128];
            sprintf_s(text, "on the monitor at %ld,%ld (%u dpi)", m.left, m.top, GetDpiForWindow(g.hwnd));
            Check(Until([&] { return g.Confined(); }), text);
        }
        SetWindowPos(g.hwnd, nullptr, 300, 200, 700, 450, SWP_NOZORDER | SWP_NOACTIVATE);
        Until([&] { return g.Confined(); });

        // Focus loss and return.
        {
            const HWND other = CreateWindowExW(0, L"STATIC", L"MoonSR other window", WS_POPUP | WS_VISIBLE, 100, 700, 300, 100,
                                               nullptr, nullptr, nullptr, nullptr);
            Check(Front(other) && Until(Free, 100), "focus loss: released within 100 ms");
            Check(Stays(Free, 600), "and not applied while another window is in front");
            Check(Front(g.hwnd) && Until([&] { return g.Confined(); }), "focus back: applied again");
            DestroyWindow(other);
        }

        // Minimise, hide.
        ShowWindowAsync(g.hwnd, SW_MINIMIZE);
        Check(Until([&] { return IsIconic(g.hwnd) && Free(); }, 500) && Stays(Free), "minimise: released");
        ShowWindowAsync(g.hwnd, SW_RESTORE);
        Until([&] { return !IsIconic(g.hwnd); });
        Check(Front(g.hwnd) && Until([&] { return g.Confined(); }), "restored: applied again");
        ShowWindowAsync(g.hwnd, SW_HIDE);
        Check(Until([&] { return !IsWindowVisible(g.hwnd) && Free(); }, 500) && Stays(Free), "hidden: released");
        ShowWindowAsync(g.hwnd, SW_SHOW);
        Until([&] { return IsWindowVisible(g.hwnd) != FALSE; });
        Check(Front(g.hwnd) && Until([&] { return g.Confined(); }), "shown: applied again");

        // Window menu and move loop (the window's own modal loops; the window stays in front).
        const auto modal = [&](WPARAM command, LPARAM key, DWORD flag, const char* in, const char* out) {
            PostMessageW(g.hwnd, WM_SYSCOMMAND, command, key);
            const auto inMode = [&] {
                GUITHREADINFO t{};
                t.cbSize = sizeof(t);
                return GetGUIThreadInfo(g.pi.dwThreadId, &t) && (t.flags & flag);
            };
            const bool entered = Until(inMode);
            Check(entered && Until(Free, 100) && Stays([&] { return Free() && inMode(); }), in);
            PostMessageW(g.hwnd, WM_CANCELMODE, 0, 0);
            Check(Until([&] { return g.Confined(); }), out);
        };
        modal(SC_MOVE, 0, GUI_INMOVESIZE, "moved by its border: released within 100 ms", "move ended: applied again");
        modal(SC_KEYMENU, ' ', GUI_INMENUMODE | GUI_SYSTEMMENUMODE | GUI_POPUPMENUMODE, "window menu open: released within 100 ms",
              "menu closed: applied again");

        // Clips set by others.
        ClipCursor(nullptr);
        Check(Until([&] { return g.Confined(); }), "dropped by someone: applied again");
        const RECT c = Client(g.hwnd), inner{c.left + 50, c.top + 50, c.left + 200, c.top + 150};
        const RECT wide{c.left - 40, c.top - 40, c.right + 40, c.bottom + 40};
        ClipCursor(&inner);
        Check(Stays([&] { return Eq(Clip(), inner); }, 600), "the game's smaller clip is left alone");
        ClipCursor(&wide);
        Check(Stays([&] { return Eq(Clip(), wide); }, 600), "the game's wider clip, set after ours, is left alone");
        ClipCursor(&inner);
        Sleep(150);
        confine.Stop();
        Check(Eq(Clip(), inner), "stop: the game's clip is left alone");
        ClipCursor(&wide);
        confine.Start(g.hwnd, g.Monitor());
        Check(Until([&] { return g.Confined(); }), "a wider clip from before ours is tightened");
        confine.Stop();
        Check(Eq(Clip(), wide), "stop: and put back");
        ClipCursor(nullptr);

        confine.Start(g.hwnd, g.Monitor());
        Until([&] { return g.Confined(); });
        Check(ChildrenOf(GetCurrentProcessId(), kSelf).size() == 1, "one guard process while running");
        confine.Stop();
        Check(GetForegroundWindow() == g.hwnd && Free(), "stop: released at once, game still in front");
        Check(Stays(Free), "and stays released");
        Check(Until([] { return ChildrenOf(GetCurrentProcessId(), kSelf).empty(); }), "stop: the guard process has ended");

        confine.Start(g.hwnd, g.Monitor());
        Until([&] { return g.Confined(); });
        PostMessageW(g.hwnd, WM_CLOSE, 0, 0);
        Check(Until([&] { return !IsWindow(g.hwnd) && Free(); }) && Stays(Free), "game closed: released");
        confine.Stop();
    }
    {
        // Covers its whole monitor: nothing may change compared with today.
        Game g;
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        GetMonitorInfoW(g.Monitor(), &mi);
        SetWindowLongPtrW(g.hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(g.hwnd, nullptr, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOZORDER | SWP_FRAMECHANGED);
        Check(Eq(Client(g.hwnd), mi.rcMonitor), "(window covers its monitor)");
        Front(g.hwnd);
        confine.Start(g.hwnd, g.Monitor());
        Check(Stays(Free, 700) && GetForegroundWindow() == g.hwnd, "game covering the output monitor: not confined");
        SetWindowPos(g.hwnd, nullptr, 0, 0, 700, 450, SWP_NOMOVE | SWP_NOZORDER);
        Check(Until([&] { return g.Confined(); }), "the same window, smaller: confined");
        confine.Stop();
    }
}

// The process holding the clip ends without any clean-up, while the game stays in front (so Windows does not clear it).
void CrashTests() {
    const std::wstring self = g_dir + kSelf;
    Game g;
    const std::wstring hwnd = std::to_wstring(reinterpret_cast<uintptr_t>(g.hwnd));
    for (const wchar_t* how : {L"kill", L"av", L"exit"}) {
        Process victim(self, L"--victim " + hwnd + L" " + how);
        char text[128];
        sprintf_s(text, "%ls: the victim confined the cursor", how);
        Check(Until([&] { return g.Confined(); }), text);
        if (!wcscmp(how, L"kill")) victim.Kill();
        else PostThreadMessageW(victim.pi.dwThreadId, WM_APP, 0, 0);
        WaitForSingleObject(victim.pi.hProcess, 5000);
        sprintf_s(text, "%ls: no clip left behind, game still in front", how);
        Check(Until(Free, 1000) && GetForegroundWindow() == g.hwnd, text);
        ClipCursor(nullptr);
    }
    {
        // Frozen while the clip is set, so that the clip is still on record when the victim dies.
        Process victim(self, L"--victim " + hwnd + L" kill");
        Check(Until([&] { return g.Confined(); }), "frozen: the victim confined the cursor");
        const std::vector<HANDLE> threads = Suspend(victim.pi.dwProcessId);
        const RECT c = Client(g.hwnd), inner{c.left + 50, c.top + 50, c.left + 200, c.top + 150};
        ClipCursor(&inner);
        victim.Kill();
        for (HANDLE t : threads) CloseHandle(t);
        Check(Stays([&] { return Eq(Clip(), inner); }), "crash: the game's own clip is left alone");
        ClipCursor(nullptr);
    }
    {
        Process victim(self, L"--victim " + hwnd + L" kill");
        Until([&] { return g.Confined(); });
        const auto guards = ChildrenOf(victim.pi.dwProcessId, kSelf);
        Check(guards.size() == 1, "one guard process");
        for (DWORD pid : guards) {
            const HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
            TerminateProcess(h, 1);
            CloseHandle(h);
        }
        Check(Until(Free, 500) && victim.Alive() && Stays(Free), "guard gone: the cursor is released and stays free");
    }
    {
        // Alive but not running, as while a crash dump is written or a driver hangs.
        Process victim(self, L"--victim " + hwnd + L" kill");
        Check(Until([&] { return g.Confined(); }), "hang: the victim confined the cursor");
        const std::vector<HANDLE> threads = Suspend(victim.pi.dwProcessId);
        Check(Until(Free, 4000) && victim.Alive() && GetForegroundWindow() == g.hwnd, "hang: the guard frees the cursor");
        for (HANDLE t : threads) ResumeThread(t), CloseHandle(t);
        Check(Until([&] { return g.Confined(); }), "hang over: applied again");
    }
    {
        Process victim(self, L"--victim-noguard " + hwnd + L" kill");
        Check(Stays(Free, 900) && victim.Alive() && GetForegroundWindow() == g.hwnd, "an executable without a guard never confines");
    }
}

void EngineTests() {
    Game g;
    EngineConfig cfg;
    cfg.targetWindow = g.hwnd;
    cfg.scale.scaler = ScalerKind::Bilinear;
    std::wstring error;
    Engine engine;
    if (!engine.Start(cfg, error)) {
        printf("engine: %ls\n", error.c_str());
        Check(false, "engine starts");
        return;
    }
    Check(Front(g.hwnd) && Until([&] { return g.Confined(); }), "engine: confined while scaling");
    Check(Stays([&] { return g.Confined(); }, 800), "engine: and stays so with the output window shown");
    // The release must not wait for the pipeline to wind down.
    std::atomic<long long> freeAt{0};
    std::thread watch([&] {
        ScopedPerMonitorDpi dpi;
        const ULONGLONG end = GetTickCount64() + 5000;
        while (!Free() && GetTickCount64() < end) Sleep(1);
        freeAt = static_cast<long long>(GetTickCount64());
    });
    const long long t0 = static_cast<long long>(GetTickCount64());
    engine.Stop();
    const bool front = GetForegroundWindow() == g.hwnd;
    const long long t1 = static_cast<long long>(GetTickCount64());
    watch.join();
    printf("      stop: cursor free after %lld ms, engine stopped after %lld ms\n", freeAt - t0, t1 - t0);
    Check(front && Free() && freeAt - t0 < 200, "engine: stop releases at once, game still in front");

    cfg.confineCursor = false;
    Check(engine.Start(cfg, error) && Front(g.hwnd) && Stays(Free, 800), "engine: setting off -> never confined");
    engine.Stop();

    cfg.confineCursor = true;
    cfg.cursor = CursorMode::None;
    Check(engine.Start(cfg, error) && Front(g.hwnd) && Until([&] { return g.Confined(); }), "engine: also without drawn cursor");
    PostMessageW(g.hwnd, WM_CLOSE, 0, 0);
    Check(Until([&] { return !engine.IsRunning() && Free(); }, 4000) && Stays(Free), "engine: game closed -> stopped and released");
    engine.Stop();

    cfg.targetWindow = nullptr;
    Check(!engine.Start(cfg, error) && Free(), "engine: start without a window fails and confines nothing");
}

int Victim(int argc, char** argv) {
    if (argc < 4) return 2;
    const HWND h = reinterpret_cast<HWND>(static_cast<uintptr_t>(_strtoui64(argv[2], nullptr, 10)));
    CursorConfine confine;
    confine.Start(h, MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST));
    SetTimer(nullptr, 0, 20000, nullptr); // never outlive the test for long
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0)
        if (m.message == WM_APP || m.message == WM_TIMER) break;
    if (!strcmp(argv[3], "av")) {
        SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
        *reinterpret_cast<volatile int*>(GetModuleHandleW(nullptr)) = 1; // read-only image header
    }
    ExitProcess(3); // no destructors
}
} // namespace

int main(int argc, char** argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (argc > 1 && !strcmp(argv[1], "--victim-noguard")) return Victim(argc, argv);
    if (int code = 0; Engine::RunHelperProcess(code)) return code;
    if (argc > 1 && !strcmp(argv[1], "--victim")) return Victim(argc, argv);

    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    g_dir = path;
    g_dir.resize(g_dir.find_last_of(L'\\') + 1);

    std::string only;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--fail-fast")) g_failFast = true;
        else only = argv[i];
    }
    CoInitializeEx(nullptr, COINIT_MULTITHREADED); // like MoonSR.exe: cached WinRT factories must outlive a pipeline thread
    Rules();
    if (only == "--rules") return g_fail ? 1 : 0;
    const HWND before = GetForegroundWindow();
    POINT cursor{};
    GetCursorPos(&cursor);
    if (!Free()) {
        printf("The cursor is already clipped by something else; not testing.\n");
        return 2;
    }
    if (only.empty() || only == "--windows") WindowTests();
    ClipCursor(nullptr);
    if (only.empty() || only == "--crash") CrashTests();
    ClipCursor(nullptr);
    if (only.empty() || only == "--engine") EngineTests();
    ClipCursor(nullptr);
    SetCursorPos(cursor.x, cursor.y);
    if (IsWindow(before)) Front(before);
    printf("%d failure(s)\n", g_fail);
    return g_fail ? 1 : 0;
}
