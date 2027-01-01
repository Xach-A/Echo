// Is Echo's window hidden behind other windows (a game, say)? Windows only
// tells an app when it is minimized or the screen is off, so Echo looks at the
// windows in front of its own.
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dwmapi.h>

#include <vector>

namespace echo {

// True when `front` together leave nothing of `window` to see.
inline bool hiddenBehind(const RECT& window, const std::vector<RECT>& front) {
    HRGN left = CreateRectRgnIndirect(&window), part = CreateRectRgn(0, 0, 0, 0);
    int kind = SIMPLEREGION;
    for (const RECT& r : front) {
        SetRectRgn(part, r.left, r.top, r.right, r.bottom);
        kind = CombineRgn(left, left, part, RGN_DIFF);
        if (kind == NULLREGION) break;
    }
    DeleteObject(left);
    DeleteObject(part);
    return kind == NULLREGION;
}

// The windows in front of `hwnd` that hide what is behind them. Overlays and
// other see-through windows don't count, nor do windows on another desktop.
inline std::vector<RECT> windowsInFront(HWND hwnd) {
    std::vector<RECT> out;
    int seen = 0;
    for (HWND w = GetWindow(hwnd, GW_HWNDPREV); w && seen < 1000; w = GetWindow(w, GW_HWNDPREV), ++seen) {
        if (!IsWindowVisible(w) || IsIconic(w)) continue;
        if (GetWindowLongPtrW(w, GWL_EXSTYLE) & (WS_EX_LAYERED | WS_EX_TRANSPARENT)) continue;
        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) continue;
        RECT r{}, box{};
        if (GetWindowRgnBox(w, &box) != ERROR) continue; // an unusual shape
        if (SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r))) && !IsRectEmpty(&r)) out.push_back(r);
    }
    return out;
}

inline bool coveredByOthers(HWND hwnd) {
    RECT r{};
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r)))) return false;
    // Only the part that is on a screen.
    const RECT screens{GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN),
                       GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN),
                       GetSystemMetrics(SM_YVIRTUALSCREEN) + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
    RECT seen{};
    return IntersectRect(&seen, &r, &screens) && hiddenBehind(seen, windowsInFront(hwnd));
}

} // namespace echo
