#pragma once
#include <windows.h>

class InputExecutor {
public:
    // Inject a left click at pt (absolute screen coordinates).
    // hwndFallback: when provided, used for PostMessage fallback if SendInput
    // is blocked by UIPI (User Interface Privilege Isolation).
    bool LeftClickAt(POINT pt, HWND hwndFallback = nullptr) const;
};
