// Keeps the real mouse cursor inside the captured game's client area (ClipCursor) while the game is in front.
//
// The client area is the region the scaled image is made from, so the whole image stays reachable and the cursor cannot
// slide off the (smaller) game window onto the desktop. Nothing is injected and no input is sent. (Windows itself moves a
// cursor that is outside to the nearest edge when a clip is set.)
//
// Windows drops a clip when the foreground window changes, but NOT when the process that set it dies (measured: exit,
// TerminateProcess and an access violation all leave it behind). A guard process, a second copy of the host executable
// started for the time scaling runs, removes the clip when this process ends or when its heartbeat stops (kHangMs), for
// example while a crash dump is written. Without a living guard nothing is confined. Hosts opt in by calling RunGuard()
// first thing in main.
//
// Threading: Start and Stop may be called from any thread. The work happens on an own thread: WinEvent hooks for fast
// reaction, and a poll (kPollFrontMs in front, kPollBackMs otherwise) that costs a few window-manager reads. The engine
// pipeline thread never waits for the game; Stop waits for the own thread, normally well under a millisecond.
#pragma once

#include <windows.h>

#include <mutex>
#include <optional>
#include <thread>

namespace moonsr {

// The rules, kept free of side effects so they can be tested on their own.
struct ClipInput {
    bool allowed = false;        // the game is in front, visible, not being moved, no menu open
    bool tightened = false;      // we already set a clip since the game came to the front
    RECT desired{};              // the game's client area on screen
    RECT screen{};               // the whole virtual screen: what GetClipCursor reports while nothing is clipped
    RECT current{};              // what GetClipCursor reports now
    std::optional<RECT> ours;    // the clip we set, as GetClipCursor reported it
    RECT oursFor{};              // the client area `ours` was set for
};
enum class ClipAction {
    None,    // leave everything alone
    Apply,   // ClipCursor(ClipTarget())
    Release, // the clip in effect is ours: remove it
    Forget,  // ours was replaced or dropped by someone else: leave it and stop regarding it as ours
};
ClipAction DecideClip(const ClipInput& in);
// What Apply sets: the client area, or the part of it that a clip set before ours allows (never wider than that).
RECT ClipTarget(const ClipInput& in);
// `current` is the clip we set, possibly cut down by Windows after the monitors changed.
bool IsOurClip(const RECT& current, const RECT& ours, const RECT& screen);

class CursorConfine {
public:
    CursorConfine() = default;
    ~CursorConfine() { Stop(); }
    CursorConfine(const CursorConfine&) = delete;
    CursorConfine& operator=(const CursorConfine&) = delete;

    // Call first thing in main. Returns true in the guard process, which has done its work and must exit with exitCode.
    // Returns false otherwise and marks this executable as able to act as its own guard.
    static bool RunGuard(int& exitCode);

    // Starts confining to `target`. Does nothing while the client area covers all of `outputMonitor`: there is nothing
    // to slide off then, and a borderless game keeps the reach it has today.
    void Start(HWND target, HMONITOR outputMonitor);
    // Removes the clip if it is ours and ends the thread. Idempotent. A clip that cannot be removed right now (the lock
    // screen or a UAC prompt is up) is left to the guard, which keeps trying.
    void Stop();

    static constexpr DWORD kPollFrontMs = 50;
    static constexpr DWORD kPollBackMs = 250;
    // After the game comes to the front it may set its own clip first; ours is applied after that.
    static constexpr DWORD kSettleMs = 200;
    static constexpr DWORD kHangMs = 2000;     // no heartbeat for this long: the guard removes the clip
    static constexpr LONG kMinSize = 64;       // a smaller visible part is not confined to

private:
    std::mutex mutex_; // serialises Start / Stop
    std::thread thread_;
    HANDLE stop_ = nullptr;
};

} // namespace moonsr
