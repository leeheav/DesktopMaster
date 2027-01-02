#pragma once

#include <windows.h>

namespace deskmaster::host {

// Only complete pairs of nearby primary-button clicks on the desktop count.
// Use unsigned time differences because GetMessageTime wraps around.
class DesktopClickTracker {
public:
    bool OnButton(bool down, bool blank, POINT pt, DWORD time) noexcept {
        if (!blank) {
            Reset();
            return false;
        }
        if (down) {
            if (pressed || !Near(pt) || time - firstTime > GetDoubleClickTime()) {
                waiting = false;
            }
            pressed = true;
            firstTime = time;
            origin = pt;
            return false;
        }
        if (!pressed || !Near(pt) || time - firstTime > GetDoubleClickTime()) {
            Reset();
            return false;
        }
        pressed = false;
        waiting = !waiting;
        return !waiting;
    }

    void Reset() noexcept { pressed = waiting = false; }

private:
    bool Near(POINT pt) const noexcept {
        const LONG dx = GetSystemMetrics(SM_CXDOUBLECLK) / 2;
        const LONG dy = GetSystemMetrics(SM_CYDOUBLECLK) / 2;
        return pt.x >= origin.x - dx && pt.x <= origin.x + dx &&
               pt.y >= origin.y - dy && pt.y <= origin.y + dy;
    }

    POINT origin{};
    DWORD firstTime = 0;
    bool pressed = false;
    bool waiting = false;
};

}  // namespace deskmaster::host
