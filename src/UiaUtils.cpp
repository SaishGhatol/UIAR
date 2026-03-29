#include "UiaUtils.h"
#include "WinHelpers.h"

#include <wrl/client.h>
#include <vector>
#include <algorithm>

using Microsoft::WRL::ComPtr;

// ---------------------------------------------------------------------------
std::wstring GetElementCurrentString(BSTR bstr) {
    if (!bstr) return L"";
    std::wstring s(bstr, SysStringLen(bstr));
    SysFreeString(bstr);
    return s;
}

std::wstring ControlTypeToString(LONG ct) {
    switch (ct) {
    case UIA_ButtonControlTypeId:       return L"Button";
    case UIA_MenuItemControlTypeId:     return L"MenuItem";
    case UIA_EditControlTypeId:         return L"Edit";
    case UIA_TreeItemControlTypeId:     return L"TreeItem";
    case UIA_ListItemControlTypeId:     return L"ListItem";
    case UIA_MenuControlTypeId:         return L"Menu";
    case UIA_WindowControlTypeId:       return L"Window";
    case UIA_DocumentControlTypeId:     return L"Document";
    case UIA_PaneControlTypeId:         return L"Pane";
    case UIA_TabItemControlTypeId:      return L"TabItem";
    case UIA_HyperlinkControlTypeId:    return L"Hyperlink";
    case UIA_CheckBoxControlTypeId:     return L"CheckBox";
    case UIA_RadioButtonControlTypeId:  return L"RadioButton";
    case UIA_ComboBoxControlTypeId:     return L"ComboBox";
    case UIA_TextControlTypeId:         return L"Text";
    case UIA_ListControlTypeId:         return L"List";
    case UIA_ToolBarControlTypeId:      return L"ToolBar";
    case UIA_StatusBarControlTypeId:    return L"StatusBar";
    case UIA_SliderControlTypeId:       return L"Slider";
    case UIA_SpinnerControlTypeId:      return L"Spinner";
    case UIA_ProgressBarControlTypeId:  return L"ProgressBar";
    case UIA_ScrollBarControlTypeId:    return L"ScrollBar";
    case UIA_DataGridControlTypeId:     return L"DataGrid";
    case UIA_DataItemControlTypeId:     return L"DataItem";
    case UIA_SplitButtonControlTypeId:  return L"SplitButton";
    case UIA_ImageControlTypeId:        return L"Image";
    case UIA_TreeControlTypeId:         return L"Tree";
    case UIA_GroupControlTypeId:        return L"Group";
    case UIA_ThumbControlTypeId:        return L"Thumb";
    case UIA_TabControlTypeId:          return L"Tab";
    case UIA_CustomControlTypeId:       return L"Custom";
    default:                            return L"";  // unknown = skip comparison
    }
}

// ---------------------------------------------------------------------------
// Internal helpers
// ---------------------------------------------------------------------------

static HWND ResolveOwningWindow(POINT pt) {
    HWND h = WindowFromPoint(pt);
    if (!h) h = GetForegroundWindow();
    if (!h) return nullptr;
    HWND root = GetAncestor(h, GA_ROOT);
    return root ? root : h;
}

// Read all identity+geometry fields from el into out.
// Each BSTR is fetched into its own scope so there is never a dangling pointer.
static void FillFromElement(const ComPtr<IUIAutomationElement>& el,
                             HWND hwnd, Locator& out) {
    out = Locator{};
    out.windowTitle = GetWindowTextString(hwnd);
    out.windowClass = GetClassNameString(hwnd);
    out.processName = GetProcessName(hwnd);
    GetWindowThreadProcessId(hwnd, &out.pid);

    { BSTR v = nullptr; if (SUCCEEDED(el->get_CurrentAutomationId(&v)))   out.automationId = GetElementCurrentString(v); }
    { BSTR v = nullptr; if (SUCCEEDED(el->get_CurrentName(&v)))            out.name         = GetElementCurrentString(v); }
    { BSTR v = nullptr; if (SUCCEEDED(el->get_CurrentClassName(&v)))       out.className    = GetElementCurrentString(v); }
    { CONTROLTYPEID ct = 0; if (SUCCEEDED(el->get_CurrentControlType(&ct))) out.controlType = ControlTypeToString(ct); }
    {
        RECT rc{};
        if (SUCCEEDED(el->get_CurrentBoundingRectangle(&rc))) {
            rc = NormalizeRect(rc);
            out.screenRect         = rc;
            out.windowRelativeRect = ToWindowRelativeRect(hwnd, rc);
        }
    }
}

// Build an xPath string for el, walking up to the window root.
// Format: each node = "ControlType\tAutomationId\tName", nodes separated by '|'.
// Direction: root-first (index 0 = closest to window root).
static std::wstring BuildXPath(UiaContext& ctx,
                                const ComPtr<IUIAutomationElement>& el) {
    if (!ctx.Get() || !el) return L"";

    ComPtr<IUIAutomationTreeWalker> walker;
    if (FAILED(ctx.Get()->get_ControlViewWalker(walker.GetAddressOf())) || !walker)
        return L"";

    // Walk upward and collect nodes (element-first = deepest first).
    std::vector<std::wstring> nodes;
    nodes.reserve(16);

    auto makeNode = [](const ComPtr<IUIAutomationElement>& e) -> std::wstring {
        std::wstring ct, aid, nm;
        CONTROLTYPEID ctid = 0;
        if (SUCCEEDED(e->get_CurrentControlType(&ctid))) ct = ControlTypeToString(ctid);
        { BSTR b = nullptr; if (SUCCEEDED(e->get_CurrentAutomationId(&b))) aid = GetElementCurrentString(b); }
        { BSTR b = nullptr; if (SUCCEEDED(e->get_CurrentName(&b)))          nm  = GetElementCurrentString(b); }
        return ct + L"\t" + aid + L"\t" + nm;
    };

    // Push the target element itself first.
    nodes.push_back(makeNode(el));

    ComPtr<IUIAutomationElement> current = el;
    for (int depth = 0; depth < 20; ++depth) {
        ComPtr<IUIAutomationElement> parent;
        if (FAILED(walker->GetParentElement(current.Get(), parent.GetAddressOf())) || !parent)
            break;

        // Stop when we reach the desktop root (parent of top-level windows).
        CONTROLTYPEID pct = 0;
        parent->get_CurrentControlType(&pct);

        nodes.push_back(makeNode(parent));

        if (pct == UIA_WindowControlTypeId) break;  // reached the window node
        current = parent;
    }

    // Reverse so path is root-first.
    std::reverse(nodes.begin(), nodes.end());

    std::wstring result;
    for (size_t i = 0; i < nodes.size(); ++i) {
        if (i) result += L"|";
        result += nodes[i];
    }
    return result;
}

static void FillParentChain(UiaContext& ctx,
                             const ComPtr<IUIAutomationElement>& el,
                             Locator& out) {
    out.parentChain.clear();
    if (!ctx.Get() || !el) return;
    ComPtr<IUIAutomationTreeWalker> walker;
    if (FAILED(ctx.Get()->get_ControlViewWalker(walker.GetAddressOf())) || !walker) return;

    ComPtr<IUIAutomationElement> current = el;
    for (int d = 0; d < 6; ++d) {
        ComPtr<IUIAutomationElement> parent;
        if (FAILED(walker->GetParentElement(current.Get(), parent.GetAddressOf())) || !parent) break;
        BSTR nm = nullptr;
        if (SUCCEEDED(parent->get_CurrentName(&nm))) {
            const auto v = GetElementCurrentString(nm);
            if (!v.empty()) out.parentChain.push_back(v);
        }
        current = parent;
    }
}

static bool TryElementFromPoint(UiaContext& ctx, POINT pt,
                                 ComPtr<IUIAutomationElement>& outEl) {
    if (!ctx.Get()) return false;
    if (SUCCEEDED(ctx.Get()->ElementFromPoint(pt, outEl.GetAddressOf())) && outEl) return true;
    SleepMs(30);
    return SUCCEEDED(ctx.Get()->ElementFromPoint(pt, outEl.ReleaseAndGetAddressOf())) && outEl;
}

static bool TryElementFromPointFast(UiaContext& ctx, POINT pt,
                                     ComPtr<IUIAutomationElement>& outEl) {
    if (!ctx.Get()) return false;
    return SUCCEEDED(ctx.Get()->ElementFromPoint(pt, outEl.GetAddressOf())) && outEl;
}

// ---------------------------------------------------------------------------
// BuildLocatorFromPoint — worker-thread only
// ---------------------------------------------------------------------------
bool BuildLocatorFromPoint(UiaContext& ctx, POINT pt, Locator& out) {
    out = Locator{};
    if (!ctx.Get()) return false;

    ComPtr<IUIAutomationElement> el;
    if (!TryElementFromPoint(ctx, pt, el)) return false;

    HWND hwnd = ResolveOwningWindow(pt);
    if (!hwnd) return false;

    FillFromElement(el, hwnd, out);
    FillParentChain(ctx, el, out);

    // Build xPath — the most reliable playback locator.
    out.xPath = BuildXPath(ctx, el);

    // Fallback rect when UIA returns no bounding rect.
    if (out.screenRect.right <= out.screenRect.left ||
        out.screenRect.bottom <= out.screenRect.top) {
        constexpr int half = 20;
        RECT rc{ pt.x-half, pt.y-half, pt.x+half, pt.y+half };
        out.screenRect         = rc;
        out.windowRelativeRect = ToWindowRelativeRect(hwnd, rc);
    }
    return true;
}

// ---------------------------------------------------------------------------
// BuildHoverLocatorFromPoint — hook-thread safe (no sleep, no xPath walk)
// ---------------------------------------------------------------------------
static bool IsBetterType(const std::wstring& t) {
    return t == L"Button"  || t == L"MenuItem" || t == L"ListItem" ||
           t == L"TreeItem"|| t == L"TabItem"  || t == L"Hyperlink"||
           t == L"CheckBox"|| t == L"RadioButton";
}
static bool RectUsable(const RECT& rc) { return rc.right > rc.left && rc.bottom > rc.top; }

bool BuildHoverLocatorFromPoint(UiaContext& ctx, POINT pt, Locator& out) {
    out = Locator{};
    if (!ctx.Get()) return false;

    ComPtr<IUIAutomationElement> el;
    if (!TryElementFromPointFast(ctx, pt, el)) return false;

    HWND hwnd = ResolveOwningWindow(pt);
    if (!hwnd) return false;

    FillFromElement(el, hwnd, out);  // no xPath, no parentChain on hook thread

    if (!RectUsable(out.screenRect) || !IsBetterType(out.controlType)) {
        ComPtr<IUIAutomationTreeWalker> walker;
        if (FAILED(ctx.Get()->get_ControlViewWalker(walker.GetAddressOf())) || !walker)
            return RectUsable(out.screenRect);

        ComPtr<IUIAutomationElement> best = el;
        Locator bestLoc = out;
        ComPtr<IUIAutomationElement> cur = el;

        for (int i = 0; i < 6; ++i) {
            ComPtr<IUIAutomationElement> parent;
            if (FAILED(walker->GetParentElement(cur.Get(), parent.GetAddressOf())) || !parent) break;
            Locator ploc{};
            FillFromElement(parent, hwnd, ploc);
            if (RectUsable(ploc.screenRect)) {
                best = parent; bestLoc = ploc;
                if (IsBetterType(ploc.controlType)) break;
            }
            cur = parent;
        }
        out = bestLoc;
    }
    return RectUsable(out.screenRect);
}
