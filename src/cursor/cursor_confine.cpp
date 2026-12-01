// CursorConfine implementation. See the header for the rules and the threading model.
#include "cursor/cursor_confine.h"

#include "core/log.h"
#include "gpu/dpi_scope.h"

#include <dwmapi.h>
#include <shellapi.h>

#include <atomic>
#include <format>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

namespace moonsr {

namespace {

constexpr wchar_t kGuardArgument[] = L"--cursor-guard";
std::atomic<bool> g_canGuard{false};

bool Equal(const RECT& a, const RECT& b) { return EqualRect(&a, &b) != FALSE; }
bool Contains(const RECT& outer, const RECT& inner) {
    return inner.left >= outer.left && inner.top >= outer.top && inner.right <= outer.right && inner.bottom <= outer.bottom;
}
RECT Intersect(const RECT& a, const RECT& b) {
    RECT r{};
    IntersectRect(&r, &a, &b);
    return r;
}
RECT VirtualScreen() {
    const int x = GetSystemMetrics(SM_XVIRTUALSCREEN), y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    return {x, y, x + GetSystemMetrics(SM_CXVIRTUALSCREEN), y + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
}

struct HandleCloser {
    void operator()(HANDLE h) const {
        if (h) CloseHandle(h);
    }
};
using UniqueHandle = std::unique_ptr<void, HandleCloser>;

// Shared with the guard. Written only by the watcher thread; the guard reads it after this process has ended. While a
// new clip is being set both the old and the new one are listed, so a crash at any point leaves the right one behind.
struct GuardState {
    LONG beat; // changes with every check of the watcher
    LONG count;
    RECT clips[2];
};

class Guard {
public:
    ~Guard() {
        if (quit_) SetEvent(quit_.get());
        if (state_) UnmapViewOfFile(state_);
    }

    bool Start() {
        wchar_t exe[1024];
        const DWORD n = GetModuleFileNameW(nullptr, exe, ARRAYSIZE(exe));
        if (n == 0 || n >= ARRAYSIZE(exe)) return Fail(L"GetModuleFileName");
        SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
        quit_.reset(CreateEventW(&inherit, TRUE, FALSE, nullptr));
        map_.reset(CreateFileMappingW(INVALID_HANDLE_VALUE, &inherit, PAGE_READWRITE, 0, sizeof(GuardState), nullptr));
        if (!quit_ || !map_) return Fail(L"CreateEvent / CreateFileMapping");
        state_ = static_cast<GuardState*>(MapViewOfFile(map_.get(), FILE_MAP_WRITE, 0, 0, sizeof(GuardState)));
        if (!state_) return Fail(L"MapViewOfFile");
        HANDLE self = nullptr;
        if (!DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &self, SYNCHRONIZE, TRUE, 0))
            return Fail(L"DuplicateHandle");
        const UniqueHandle parent(self);

        // Only these three handles are inherited.
        HANDLE handles[3] = {parent.get(), quit_.get(), map_.get()};
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        std::vector<unsigned char> buffer(size);
        const auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buffer.data());
        if (!InitializeProcThreadAttributeList(list, 1, 0, &size)) return Fail(L"InitializeProcThreadAttributeList");
        const std::unique_ptr<void, void (*)(void*)> listOwner(
            list, [](void* p) { DeleteProcThreadAttributeList(static_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(p)); });
        if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, sizeof(handles), nullptr, nullptr))
            return Fail(L"UpdateProcThreadAttribute");

        std::wstring command = std::format(L"\"{}\" {} {} {} {}", exe, kGuardArgument, reinterpret_cast<uintptr_t>(handles[0]),
                                           reinterpret_cast<uintptr_t>(handles[1]), reinterpret_cast<uintptr_t>(handles[2]));
        STARTUPINFOEXW si{};
        si.StartupInfo.cb = sizeof(si);
        si.StartupInfo.dwFlags = STARTF_FORCEOFFFEEDBACK; // no "starting" cursor over the game
        si.lpAttributeList = list;
        PROCESS_INFORMATION pi{};
        // Out of a job that would end the guard together with us, where the job allows that.
        constexpr DWORD kFlags = CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT;
        if (!CreateProcessW(exe, command.data(), nullptr, nullptr, TRUE, kFlags | CREATE_BREAKAWAY_FROM_JOB, nullptr, nullptr,
                            &si.StartupInfo, &pi) &&
            !CreateProcessW(exe, command.data(), nullptr, nullptr, TRUE, kFlags, nullptr, nullptr, &si.StartupInfo, &pi))
            return Fail(L"CreateProcess");
        for (HANDLE h : handles) SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0);
        CloseHandle(pi.hThread);
        process_.reset(pi.hProcess);
        return true;
    }

    HANDLE Process() const { return process_.get(); }

    void Beat() { InterlockedIncrement(&state_->beat); }

    void Record(const std::optional<RECT>& current, const std::optional<RECT>& next) {
        LONG n = 0;
        // The order matters if we die in between: an entry is complete before it is counted.
        if (current) state_->clips[n++] = *current;
        if (next) state_->clips[n++] = *next;
        InterlockedExchange(&state_->count, n);
    }

private:
    static bool Fail(const wchar_t* what) {
        MSR_LOG_WARN(L"Cursor confinement: {} for the guard process failed ({})", what,
                     HrToString(HRESULT_FROM_WIN32(GetLastError())));
        return false;
    }

    UniqueHandle quit_, map_, process_;
    GuardState* state_ = nullptr;
};

// One scaling session, living on the watcher thread.
class Watcher {
public:
    Watcher(HWND target, HMONITOR outputMonitor, HANDLE stop)
        : target_(GetAncestor(target, GA_ROOT)), client_(target), monitor_(outputMonitor), stop_(stop) {
        thread_ = GetWindowThreadProcessId(target_, &process_);
    }
    ~Watcher() {
        for (HWINEVENTHOOK h : hooks_)
            if (h) UnhookWinEvent(h);
    }

    void Run() {
        if (!target_ || !guard_.Start()) {
            MSR_LOG_WARN(L"Cursor confinement is off for this session");
            return;
        }
        InstallHooks();
        const HANDLE waits[2] = {stop_, guard_.Process()};
        for (;;) {
            guard_.Beat();
            const bool front = Check();
            const DWORD r = MsgWaitForMultipleObjectsEx(2, waits, front ? CursorConfine::kPollFrontMs : CursorConfine::kPollBackMs,
                                                        QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (r == WAIT_OBJECT_0 || r == WAIT_FAILED) break;
            if (r == WAIT_OBJECT_0 + 1) {
                MSR_LOG_WARN(L"Cursor confinement: the guard process ended; the cursor is no longer confined");
                break;
            }
            MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m); // delivers the WinEvents
        }
        Release(true);
    }

    // Also the last line of defence when something throws.
    void Release(bool restorePrior) {
        if (!ours_) return;
        RECT now{};
        const bool known = GetClipCursor(&now) != FALSE;
        const RECT screen = VirtualScreen();
        if (!known || IsOurClip(now, *ours_, screen)) {
            // A wider clip the game had set before ours is put back only if the game is still in front and did not move.
            const auto unchanged = [&] {
                const std::optional<RECT> area = Allowed(screen);
                return area && Equal(*area, oursFor_);
            };
            const bool back = restorePrior && prior_ && unchanged();
            // Failure (lock screen, UAC prompt): tried again at the next check, or by the guard after the last one.
            if (!ClipCursor(back ? &*prior_ : nullptr)) return;
            if (back && !unchanged()) ClipCursor(nullptr); // the focus moved in between
            MSR_LOG_INFO(L"Cursor confinement: released");
        }
        ours_.reset();
        prior_.reset();
        guard_.Record({}, {});
    }

private:
    static void CALLBACK OnEvent(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD) {} // its arrival wakes the loop

    void InstallHooks() {
        constexpr DWORD kFlags = WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS;
        hooks_[0] = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, OnEvent, 0, 0,
                                    WINEVENT_OUTOFCONTEXT); // including our own windows
        DWORD pid = 0;
        GetWindowThreadProcessId(target_, &pid);
        if (!pid) return;
        hooks_[1] = SetWinEventHook(EVENT_SYSTEM_MENUSTART, EVENT_SYSTEM_MENUPOPUPEND, nullptr, OnEvent, pid, 0, kFlags);
        hooks_[2] = SetWinEventHook(EVENT_SYSTEM_MOVESIZESTART, EVENT_SYSTEM_MOVESIZEEND, nullptr, OnEvent, pid, 0, kFlags);
        hooks_[3] = SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND, nullptr, OnEvent, pid, 0, kFlags);
        hooks_[4] = SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_HIDE, nullptr, OnEvent, pid, 0, kFlags);
    }

    // The client area on screen, if the cursor may be confined to it right now.
    std::optional<RECT> Allowed(const RECT& screen) const {
        if (GetForegroundWindow() != target_ || !IsWindowVisible(target_) || IsIconic(target_)) return {};
        DWORD process = 0; // a window handle can be reused after the game closed; a hung game must not hold the cursor
        if (GetWindowThreadProcessId(target_, &process) != thread_ || process != process_ || IsHungAppWindow(target_)) return {};
        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(target_, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return {};
        GUITHREADINFO gui{};
        gui.cbSize = sizeof(gui);
        if (GetGUIThreadInfo(GetWindowThreadProcessId(target_, nullptr), &gui) &&
            (gui.flags & (GUI_INMOVESIZE | GUI_INMENUMODE | GUI_SYSTEMMENUMODE | GUI_POPUPMENUMODE)))
            return {};
        RECT rc{};
        POINT origin{0, 0};
        if (!GetClientRect(client_, &rc) || !ClientToScreen(client_, &origin)) return {};
        OffsetRect(&rc, origin.x, origin.y);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (!GetMonitorInfoW(monitor_, &mi) || Contains(rc, mi.rcMonitor)) return {};
        const RECT onScreen = Intersect(rc, screen); // what Windows makes of it
        // Never into a sliver, or into a corner of the virtual screen that no monitor shows.
        const HMONITOR on = MonitorFromRect(&onScreen, MONITOR_DEFAULTTONULL); // the one showing most of it
        if (!on || !GetMonitorInfoW(on, &mi)) return {};
        const RECT visible = Intersect(onScreen, mi.rcMonitor);
        if (visible.right - visible.left < CursorConfine::kMinSize || visible.bottom - visible.top < CursorConfine::kMinSize)
            return {};
        return onScreen;
    }

    // Returns true while the game is in front (the caller polls faster then).
    bool Check() {
        const bool front = GetForegroundWindow() == target_;
        const ULONGLONG now = GetTickCount64();
        if (!front) {
            frontSince_ = 0;
        } else if (!frontSince_) {
            frontSince_ = now;
            tightened_ = false;
        }

        ClipInput in;
        in.screen = VirtualScreen();
        const std::optional<RECT> area = Allowed(in.screen);
        in.allowed = area.has_value() && front && (ours_ || now - frontSince_ >= CursorConfine::kSettleMs);
        if (area) in.desired = *area;
        in.ours = ours_;
        in.oursFor = oursFor_;
        in.tightened = tightened_;
        if (!GetClipCursor(&in.current)) return front; // e.g. the secure desktop is active; tried again at the next check

        switch (DecideClip(in)) {
        case ClipAction::None:
            break;
        case ClipAction::Apply:
            Apply(in);
            break;
        case ClipAction::Release:
            Release(false);
            break;
        case ClipAction::Forget:
            ours_.reset();
            prior_.reset();
            guard_.Record({}, {});
            break;
        }
        return front;
    }

    void Apply(const ClipInput& in) {
        const bool moving = in.ours.has_value();
        const RECT target = ClipTarget(in);
        guard_.Record(ours_, target);
        if (!ClipCursor(&target)) {
            guard_.Record(ours_, {});
            if (!applyFailLogged_) {
                applyFailLogged_ = true;
                MSR_LOG_WARN(L"Cursor confinement: ClipCursor failed ({})", HrToString(HRESULT_FROM_WIN32(GetLastError())));
            }
            return;
        }
        ours_ = target;
        oursFor_ = in.desired;
        tightened_ = true;
        // Windows cuts the clip down to the virtual screen, which may have changed since it was read.
        RECT got{};
        const RECT screenNow = VirtualScreen();
        if (GetClipCursor(&got) && IsOurClip(got, target, screenNow)) ours_ = got;
        guard_.Record(ours_, {});
        // The foreground may have changed after it was read. Windows' own clearing would then have come too early.
        if (GetForegroundWindow() != target_) return Release(false);
        prior_.reset();
        if (!moving && !Contains(in.current, in.screen)) prior_ = in.current;
        if (!Equal(logged_, in.desired)) {
            logged_ = in.desired;
            MSR_LOG_INFO(L"Cursor confinement: [{},{})x[{},{})", in.desired.left, in.desired.right, in.desired.top,
                         in.desired.bottom);
        }
    }

    const HWND target_, client_;
    const HMONITOR monitor_;
    const HANDLE stop_;
    Guard guard_;
    HWINEVENTHOOK hooks_[5]{};
    DWORD process_ = 0, thread_ = 0; // the game's
    std::optional<RECT> ours_;  // the clip we set
    RECT oursFor_{};            // the client area it was set for
    std::optional<RECT> prior_; // the game's own wider clip that ours replaced
    ULONGLONG frontSince_ = 0;  // 0: the game is not in front
    bool tightened_ = false;
    RECT logged_{};
    bool applyFailLogged_ = false;
};

} // namespace

ClipAction DecideClip(const ClipInput& in) {
    const bool isOurs = in.ours && IsOurClip(in.current, *in.ours, in.screen);
    if (in.ours && !isOurs) return ClipAction::Forget; // decided afresh at the next check
    if (!in.allowed) return isOurs ? ClipAction::Release : ClipAction::None;
    if (isOurs) return Equal(in.oursFor, in.desired) ? ClipAction::None : ClipAction::Apply;
    if (Contains(in.current, in.screen)) return ClipAction::Apply; // nothing is clipped
    // The game (or something else) has its own clip. Inside ours: theirs is good. Wider and set before ours: tighten it.
    // Set after ours: it is theirs to keep.
    if (Contains(in.desired, in.current) || in.tightened) return ClipAction::None;
    const RECT common = Intersect(in.desired, in.current);
    const bool usable = common.right - common.left >= CursorConfine::kMinSize &&
                        common.bottom - common.top >= CursorConfine::kMinSize;
    return usable ? ClipAction::Apply : ClipAction::None;
}

RECT ClipTarget(const ClipInput& in) {
    const bool isOurs = in.ours && IsOurClip(in.current, *in.ours, in.screen);
    return isOurs || Contains(in.current, in.screen) ? in.desired : Intersect(in.desired, in.current);
}

bool IsOurClip(const RECT& current, const RECT& ours, const RECT& screen) {
    return Equal(current, ours) || Equal(current, Intersect(ours, screen));
}

bool CursorConfine::RunGuard(int& exitCode) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const bool isGuard = argv && argc == 5 && wcscmp(argv[1], kGuardArgument) == 0;
    if (!isGuard) {
        if (argv) LocalFree(argv);
        g_canGuard = true;
        return false;
    }
    exitCode = 1;
    const auto handle = [&](int i) { return reinterpret_cast<HANDLE>(static_cast<uintptr_t>(wcstoull(argv[i], nullptr, 10))); };
    const HANDLE parent = handle(2), quit = handle(3), map = handle(4);
    LocalFree(argv);
    const auto* state = static_cast<const GuardState*>(MapViewOfFile(map, FILE_MAP_READ, 0, 0, sizeof(GuardState)));
    if (!state) return true;
    ScopedPerMonitorDpi dpi;
    // Removes a recorded clip if it is still in effect. False: not possible right now (lock screen, UAC prompt).
    const auto clear = [&] {
        const LONG count = state->count;
        if (count == 0) return true;
        RECT now{};
        if (!GetClipCursor(&now)) return false;
        const RECT screen = VirtualScreen();
        for (LONG i = 0; i < count && i < 2; ++i)
            if (IsOurClip(now, state->clips[i], screen)) return ClipCursor(nullptr) != FALSE;
        return true;
    };
    const HANDLE waits[2] = {quit, parent};
    constexpr DWORD kBeatMs = 500;
    LONG beat = state->beat;
    for (DWORD silent = 0; WaitForMultipleObjects(2, waits, FALSE, kBeatMs) == WAIT_TIMEOUT;) {
        // Counted in own waits, so time asleep (suspend) does not count. If the host comes back it applies its clip again.
        silent = state->beat == beat ? silent + kBeatMs : 0;
        beat = state->beat;
        if (silent >= CursorConfine::kHangMs) clear();
    }
    // After an orderly stop nothing is recorded, unless the last release was not possible. Bounded: about an hour.
    for (int i = 0; i < 4800 && !clear(); ++i) Sleep(i < 1200 ? 100 : 1000);
    exitCode = 0;
    return true;
}

void CursorConfine::Start(HWND target, HMONITOR outputMonitor) {
    Stop();
    std::lock_guard lock(mutex_);
    if (!g_canGuard) return; // the host executable cannot act as a guard (tools): never confine
    stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stop_) return;
    try {
        thread_ = std::thread([target, outputMonitor, stop = stop_] {
            SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2); // physical pixels everywhere
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
            Watcher watcher(target, outputMonitor, stop);
            try {
                watcher.Run();
            } catch (...) {
                watcher.Release(false);
                MSR_LOG_ERROR(L"Cursor confinement: unexpected error; the cursor is no longer confined");
            }
        });
    } catch (const std::system_error&) {
        MSR_LOG_WARN(L"Cursor confinement: could not create its thread");
        CloseHandle(stop_);
        stop_ = nullptr;
    }
}

void CursorConfine::Stop() {
    std::lock_guard lock(mutex_);
    if (!stop_) return;
    SetEvent(stop_);
    if (thread_.joinable()) thread_.join();
    CloseHandle(stop_);
    stop_ = nullptr;
}

} // namespace moonsr
