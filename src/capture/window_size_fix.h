// Restores the client area of a windowed game that is a few rows short of a standard resolution (for example 1280x709
// instead of 1280x720). Windows squeezes the game's full-size frame into the short client area before it can be
// captured, which blurs it. Works from outside the game through SetWindowPos; nothing is injected.
//
// Threading: stateless; call from any thread that does not own the target window. Never waits for the target's message
// loop.
#pragma once

#include "core/types.h"

#include <windows.h>

namespace moonsr {

// The full size a client area is probably meant to have, or an empty Size when it is fine or unknown.
Size SuggestedClientSize(Size client);

enum class ClientSizeFix { NotNeeded, Detected, Fixed, Refused };

struct ClientSizeResult {
    ClientSizeFix state = ClientSizeFix::NotNeeded;
    Size before{};
    Size wanted{};
};

// Looks at a captioned, non-maximised window. With resize = false it only reports. With resize = true it enlarges the
// window and waits up to timeoutMs for the client area to reach the wanted size; the position is kept.
ClientSizeResult CheckClientSize(HWND window, bool resize, DWORD timeoutMs = 500);

} // namespace moonsr
