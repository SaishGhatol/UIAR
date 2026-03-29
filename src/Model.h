#pragma once
#include <string>
#include <vector>
#include <windows.h>

enum class ActionType {
    LeftClick
};

struct Locator {
    // ---- Window identity -------------------------------------------------
    std::wstring windowTitle;
    std::wstring windowClass;
    std::wstring processName;
    DWORD        pid = 0;          // process ID — faster than string match

    // ---- Element identity -----------------------------------------------
    std::wstring automationId;
    std::wstring name;
    std::wstring className;
    std::wstring controlType;

    // xPath: '|'-delimited steps from window root down to this element.
    // Each step = "ControlType\tAutomationId\tName"  (tab-separated, may be empty).
    std::wstring xPath;

    // ---- Geometry --------------------------------------------------------
    RECT screenRect{};
    RECT windowRelativeRect{};

    // ---- Parent-chain disambiguation (names only) -----------------------
    std::vector<std::wstring> parentChain;

    // ---- Screenshot paths -----------------------------------------------
    std::wstring clickImagePath;
    std::wstring fullScreenImagePath;
    std::wstring elementImagePath;
    std::wstring windowImagePath;

    // ---- Exact click position -------------------------------------------
    POINT clickPointScreen{};   // absolute screen coords at record time
    POINT clickPointWindow{};   // relative to window top-left — reliable fallback

    // ---- Click-within-element position ----------------------------------
    POINT  clickOffset{};        // pixels from element top-left
    double clickAnchorX = 0.5;  // 0..1 fraction across element width
    double clickAnchorY = 0.5;  // 0..1 fraction across element height
};

struct Step {
    ActionType type = ActionType::LeftClick;
    Locator    target;
};

struct ValidationResult {
    bool         ok = false;
    std::wstring message;
    std::wstring strategy;
    double       confidence = 0.0;
};
