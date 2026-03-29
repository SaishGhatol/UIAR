#include "InputExecutor.h"
#include <cmath>   // std::abs

bool InputExecutor::LeftClickAt(POINT pt, HWND hwndFallback) const {
    const int vsx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vsy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vsw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int vsh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vsw <= 1 || vsh <= 1) return false;

    // Normalise to the 0..65535 range required for MOUSEEVENTF_ABSOLUTE.
    const LONG dx = MulDiv(pt.x - vsx, 65535, vsw - 1);
    const LONG dy = MulDiv(pt.y - vsy, 65535, vsh - 1);

    INPUT inputs[3]{};
    // All three events carry the absolute position so there is no window
    // between MOVE and LEFTDOWN where another thread could move the cursor.
    inputs[0].type = INPUT_MOUSE; inputs[0].mi.dx = dx; inputs[0].mi.dy = dy;
    inputs[0].mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    inputs[1].type = INPUT_MOUSE; inputs[1].mi.dx = dx; inputs[1].mi.dy = dy;
    inputs[1].mi.dwFlags = MOUSEEVENTF_LEFTDOWN | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    inputs[2].type = INPUT_MOUSE; inputs[2].mi.dx = dx; inputs[2].mi.dy = dy;
    inputs[2].mi.dwFlags = MOUSEEVENTF_LEFTUP | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;

    const UINT sent = SendInput(3, inputs, sizeof(INPUT));

    if (sent == 3) {
        // Verify the cursor actually moved to pt.
        // If UIPI (User Interface Privilege Isolation) blocks the events,
        // SendInput still returns 3 but the cursor won't have moved.
        Sleep(20);
        POINT cur{};
        GetCursorPos(&cur);
        const bool cursorMoved = (std::abs(cur.x - pt.x) <= 4 &&
                                  std::abs(cur.y - pt.y) <= 4);
        if (cursorMoved) return true;
    }

    // ---- UIPI fallback: PostMessage ----------------------------------------
    // SendInput is blocked when the target runs at a higher integrity level.
    // PostMessage bypasses UIPI for WM_LBUTTONDOWN/UP; it is less precise
    // (no screen-coord hit-testing) but works when SendInput is silently dropped.
    if (!hwndFallback || !IsWindow(hwndFallback)) return false;

    // Convert screen pt to client coordinates.
    POINT clientPt = pt;
    if (!ScreenToClient(hwndFallback, &clientPt)) return false;

    // Find the child window under the client coordinates for precise delivery.
    HWND target = ChildWindowFromPointEx(hwndFallback, clientPt,
                                          CWP_SKIPINVISIBLE | CWP_SKIPTRANSPARENT);
    if (!target) target = hwndFallback;

    // Re-compute client coords for the actual target child.
    POINT childPt = pt;
    if (!ScreenToClient(target, &childPt)) childPt = clientPt;

    const LPARAM lParam = MAKELPARAM(static_cast<WORD>(childPt.x),
                                      static_cast<WORD>(childPt.y));

    PostMessage(target, WM_LBUTTONDOWN, MK_LBUTTON, lParam);
    Sleep(30);
    PostMessage(target, WM_LBUTTONUP,   0,           lParam);
    return true;  // best-effort
}
