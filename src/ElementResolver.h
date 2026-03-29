#pragma once
#include "Model.h"
#include "UiaContext.h"
#include "OpenCvMatcher.h"
#include <windows.h>
#include <wrl/client.h>
#include <uiautomation.h>

struct ResolutionResult {
    bool         ok = false;
    POINT        point{};
    RECT         resolvedRect{};
    std::wstring strategy;
    std::wstring detail;
    double       confidence = 0.0;
};

class ElementResolver {
public:
    explicit ElementResolver(UiaContext& uia);

    bool FindWindow(const Locator& loc, HWND& outHwnd) const;

    bool ResolveClickPoint(const Locator& loc, POINT& outPt,
                           HWND hwndHint = nullptr) const;
    ResolutionResult ResolveClickPointDetailed(const Locator& loc,
                                               HWND hwndHint = nullptr) const;

    bool TryActivate(const Locator& loc, HWND hwnd) const;

private:
    bool MatchWindow(const Locator& loc, HWND hwnd) const;

    bool ResolveByXPath(const Locator& loc, HWND hwnd, ResolutionResult& out) const;
    bool ResolveByUia(const Locator& loc, HWND hwnd, ResolutionResult& out) const;
    bool ResolveByRelativeRect(const Locator& loc, HWND hwnd, ResolutionResult& out) const;
    bool ResolveByOpenCv(const Locator& loc, HWND hwnd, ResolutionResult& out,
                         const RECT* hintScreenRect = nullptr) const;
    bool ResolveByClickPointWindow(const Locator& loc, HWND hwnd, ResolutionResult& out) const;

    POINT BuildAnchorPoint(const RECT& rc, const Locator& loc) const;

    Microsoft::WRL::ComPtr<IUIAutomationElement>
    FindElementByIdentity(HWND hwnd, const Locator& loc) const;

    Microsoft::WRL::ComPtr<IUIAutomationElement>
    NavigateXPath(HWND hwnd, const std::wstring& xPath) const;

    UiaContext&   uia_;
    OpenCvMatcher matcher_;
};
