#define NOMINMAX
#include "ElementResolver.h"
#include "WinHelpers.h"
#include "UiaUtils.h"

#include <uiautomation.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <sstream>

using Microsoft::WRL::ComPtr;

// ---------------------------------------------------------------------------
// ELEMENT_IMAGE_PAD
// Pixels added on each side when the element close-up screenshot is saved
// during recording.  The same value is subtracted during OpenCV replay to
// recover the element's own top-left corner before applying clickOffset.
//
// 20 px gives enough surrounding context for reliable matching while
// remaining well within typical element boundaries.
// Must match the value used in RecorderEngine::SaveImagesForStep.
// ---------------------------------------------------------------------------
static constexpr int ELEMENT_IMAGE_PAD = 20;


namespace {

bool IEquals(const std::wstring& a, const std::wstring& b) {
    return _wcsicmp(a.c_str(), b.c_str()) == 0;
}

std::wstring ToLowerCopy(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), ::towlower);
    return s;
}

bool ContainsI(const std::wstring& haystack, const std::wstring& needle) {
    if (haystack.empty() || needle.empty()) return false;
    return ToLowerCopy(haystack).find(ToLowerCopy(needle)) != std::wstring::npos;
}

std::wstring GetCurrentPropString(const ComPtr<IUIAutomationElement>& el, PROPERTYID pid) {
    if (!el) return L"";
    BSTR b = nullptr;
    HRESULT hr = E_FAIL;
    switch (pid) {
    case UIA_AutomationIdPropertyId: hr = el->get_CurrentAutomationId(&b); break;
    case UIA_NamePropertyId:         hr = el->get_CurrentName(&b); break;
    case UIA_ClassNamePropertyId:    hr = el->get_CurrentClassName(&b); break;
    default: return L"";
    }
    if (FAILED(hr) || !b) return L"";
    std::wstring v(b, SysStringLen(b));
    SysFreeString(b);
    return v;
}

std::vector<std::wstring> BuildParentChainForCandidate(UiaContext& ctx,
                                                       const ComPtr<IUIAutomationElement>& el,
                                                       int depthLimit = 6) {
    std::vector<std::wstring> chain;
    if (!ctx.Get() || !el) return chain;

    ComPtr<IUIAutomationTreeWalker> walker;
    if (FAILED(ctx.Get()->get_ControlViewWalker(walker.GetAddressOf())) || !walker)
        return chain;

    ComPtr<IUIAutomationElement> current = el;
    for (int d = 0; d < depthLimit; ++d) {
        ComPtr<IUIAutomationElement> parent;
        if (FAILED(walker->GetParentElement(current.Get(), parent.GetAddressOf())) || !parent)
            break;
        const auto name = GetCurrentPropString(parent, UIA_NamePropertyId);
        if (!name.empty()) chain.push_back(name);
        CONTROLTYPEID ct = 0;
        parent->get_CurrentControlType(&ct);
        if (ct == UIA_WindowControlTypeId) break;
        current = parent;
    }
    return chain;
}

double RectIoU(const RECT& aIn, const RECT& bIn) {
    RECT a = NormalizeRect(aIn), b = NormalizeRect(bIn);
    const LONG interL = std::max(a.left, b.left);
    const LONG interT = std::max(a.top, b.top);
    const LONG interR = std::min(a.right, b.right);
    const LONG interB = std::min(a.bottom, b.bottom);
    const LONG interW = std::max<LONG>(0, interR - interL);
    const LONG interH = std::max<LONG>(0, interB - interT);
    const double inter = static_cast<double>(interW) * interH;
    const double areaA = static_cast<double>(std::max<LONG>(0, a.right - a.left)) * std::max<LONG>(0, a.bottom - a.top);
    const double areaB = static_cast<double>(std::max<LONG>(0, b.right - b.left)) * std::max<LONG>(0, b.bottom - b.top);
    const double uni = areaA + areaB - inter;
    return uni > 0.0 ? inter / uni : 0.0;
}

double ScoreElementCandidate(UiaContext& ctx,
                             const Locator& loc,
                             HWND hwnd,
                             const ComPtr<IUIAutomationElement>& el) {
    if (!el) return -1.0;

    double score = 0.0;

    const auto aid = GetCurrentPropString(el, UIA_AutomationIdPropertyId);
    const auto nm  = GetCurrentPropString(el, UIA_NamePropertyId);
    const auto cls = GetCurrentPropString(el, UIA_ClassNamePropertyId);

    CONTROLTYPEID ct = 0;
    el->get_CurrentControlType(&ct);
    const auto ctl = ControlTypeToString(ct);

    if (!loc.automationId.empty()) {
        if (IEquals(aid, loc.automationId)) score += 9.0;
        else if (ContainsI(aid, loc.automationId) || ContainsI(loc.automationId, aid)) score += 4.0;
        else score -= 6.0;
    }
    if (!loc.name.empty()) {
        if (IEquals(nm, loc.name)) score += 6.0;
        else if (ContainsI(nm, loc.name) || ContainsI(loc.name, nm)) score += 2.5;
        else score -= 3.0;
    }
    if (!loc.className.empty()) {
        if (IEquals(cls, loc.className)) score += 2.0;
        else if (!cls.empty()) score -= 1.0;
    }
    if (!loc.controlType.empty()) {
        if (IEquals(ctl, loc.controlType)) score += 2.5;
        else if (!ctl.empty()) score -= 1.5;
    }

    RECT rc{};
    if (SUCCEEDED(el->get_CurrentBoundingRectangle(&rc)) && rc.right > rc.left && rc.bottom > rc.top) {
        const RECT live = NormalizeRect(rc);
        if (loc.windowRelativeRect.right > loc.windowRelativeRect.left &&
            loc.windowRelativeRect.bottom > loc.windowRelativeRect.top) {
            RECT wr{};
            if (GetWindowRect(hwnd, &wr)) {
                RECT expected{wr.left + loc.windowRelativeRect.left, wr.top + loc.windowRelativeRect.top,
                              wr.left + loc.windowRelativeRect.right, wr.top + loc.windowRelativeRect.bottom};
                const double iou = RectIoU(live, expected);
                score += iou * 5.0;
            }
        }
        if (loc.screenRect.right > loc.screenRect.left && loc.screenRect.bottom > loc.screenRect.top) {
            const int rw = std::max<LONG>(1, loc.screenRect.right - loc.screenRect.left);
            const int rh = std::max<LONG>(1, loc.screenRect.bottom - loc.screenRect.top);
            const int lw = std::max<LONG>(1, live.right - live.left);
            const int lh = std::max<LONG>(1, live.bottom - live.top);
            const double sizeDx = std::abs((double)lw / rw - 1.0);
            const double sizeDy = std::abs((double)lh / rh - 1.0);
            score += std::max(0.0, 2.0 - (sizeDx + sizeDy) * 2.0);
        }
    }

    if (!loc.parentChain.empty()) {
        const auto candChain = BuildParentChainForCandidate(ctx, el);
        size_t matches = 0;
        const size_t lim = std::min(loc.parentChain.size(), candChain.size());
        for (size_t i = 0; i < lim; ++i) {
            if (IEquals(loc.parentChain[i], candChain[i])) ++matches;
        }
        score += static_cast<double>(matches) * 1.25;
    }

    if (aid.empty() && nm.empty() && cls.empty()) score -= 0.75;
    return score;
}

ComPtr<IUIAutomationElement> FindBestDescendant(UiaContext& ctx,
                                                HWND hwnd,
                                                const Locator& loc,
                                                const ComPtr<IUIAutomationElement>& root) {
    if (!ctx.Get() || !root) return nullptr;

    ComPtr<IUIAutomationCondition> trueCond;
    if (FAILED(ctx.Get()->CreateTrueCondition(trueCond.GetAddressOf())) || !trueCond)
        return nullptr;

    ComPtr<IUIAutomationElementArray> all;
    if (FAILED(root->FindAll(TreeScope_Descendants, trueCond.Get(), all.GetAddressOf())) || !all)
        return nullptr;

    int count = 0;
    all->get_Length(&count);
    double bestScore = -1e9;
    ComPtr<IUIAutomationElement> best;

    for (int i = 0; i < count; ++i) {
        ComPtr<IUIAutomationElement> cand;
        if (FAILED(all->GetElement(i, cand.GetAddressOf())) || !cand) continue;
        const double s = ScoreElementCandidate(ctx, loc, hwnd, cand);
        if (s > bestScore) {
            bestScore = s;
            best = cand;
        }
    }

    // Require at least one meaningful identity/geometry agreement.
    return bestScore >= 3.0 ? best : nullptr;
}

} // namespace

ElementResolver::ElementResolver(UiaContext& uia) : uia_(uia) {}

// ---------------------------------------------------------------------------
bool ElementResolver::MatchWindow(const Locator& loc, HWND hwnd) const {
    if (!IsWindow(hwnd) || !IsWindowVisible(hwnd)) return false;

    if (loc.pid != 0) {
        DWORD wnPid = 0;
        GetWindowThreadProcessId(hwnd, &wnPid);
        if (wnPid != loc.pid) return false;
    }

    if (!loc.processName.empty()) {
        if (_wcsicmp(GetProcessName(hwnd).c_str(), loc.processName.c_str()) != 0)
            return false;
    }

    // Case-insensitive window class comparison.
    if (!loc.windowClass.empty() &&
        _wcsicmp(GetClassNameString(hwnd).c_str(), loc.windowClass.c_str()) != 0)
        return false;

    // Window title matching.
    // If the recorded title is empty we already matched on processName/class above.
    if (!loc.windowTitle.empty()) {
        auto lc = [](std::wstring s) {
            std::transform(s.begin(), s.end(), s.begin(), ::towlower);
            return s;
            };

        // Strip everything up to and including the last " - " so that
        // "D:\file.html - Notepad++"  and  "new 1 - Notepad++"
        // both reduce to "notepad++" and match each other.
        auto appSuffix = [&](const std::wstring& title) -> std::wstring {
            const auto pos = title.rfind(L" - ");
            return lc(pos != std::wstring::npos ? title.substr(pos + 3) : title);
            };

        const auto lt = lc(GetWindowTextString(hwnd));
        const auto ll = lc(loc.windowTitle);

        // 1. Exact or substring match.
        bool matched = (lt == ll ||
            lt.find(ll) != std::wstring::npos ||
            ll.find(lt) != std::wstring::npos);

        // 2. App-suffix match: "anything - AppName" == "anything else - AppName".
        if (!matched)
            matched = (appSuffix(lt) == appSuffix(ll));

        // 3. If processName is known and its base name appears in the live title,
        //    accept the match (handles "notepad++" appearing in any title variant).
        if (!matched && !loc.processName.empty()) {
            std::wstring base = lc(loc.processName);
            const auto dot = base.rfind(L'.');
            if (dot != std::wstring::npos) base = base.substr(0, dot);
            if (!base.empty() && lt.find(base) != std::wstring::npos)
                matched = true;
        }

        if (!matched) return false;
    }
    return true;
}

bool ElementResolver::FindWindow(const Locator& loc, HWND& outHwnd) const {
    struct Ctx { const ElementResolver* self; const Locator* loc; HWND found{}; };
    Ctx ctx{ this, &loc };
    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<Ctx*>(lp);
        if (c->self->MatchWindow(*c->loc, hwnd)) { c->found = hwnd; return FALSE; }
        return TRUE;
        }, reinterpret_cast<LPARAM>(&ctx));
    outHwnd = ctx.found;
    return outHwnd != nullptr;
}

POINT ElementResolver::BuildAnchorPoint(const RECT& rc, const Locator& loc) const {
    RECT n = NormalizeRect(rc);
    const int w = n.right - n.left;
    const int h = n.bottom - n.top;
    if (w <= 0 || h <= 0) return RectCenter(n);
    const double ax = std::max(0.0, std::min(1.0, loc.clickAnchorX));
    const double ay = std::max(0.0, std::min(1.0, loc.clickAnchorY));
    return POINT{
        n.left + static_cast<LONG>(w * ax),
        n.top + static_cast<LONG>(h * ay)
    };
}

// ---------------------------------------------------------------------------
ComPtr<IUIAutomationElement>
ElementResolver::NavigateXPath(HWND hwnd, const std::wstring& xPath) const {
    if (!uia_.Get() || xPath.empty()) return nullptr;

    ComPtr<IUIAutomationElement> root;
    if (FAILED(uia_.Get()->ElementFromHandle(hwnd, root.GetAddressOf())) || !root)
        return nullptr;

    std::vector<std::array<std::wstring, 3>> steps;
    std::wistringstream ss(xPath);
    std::wstring node;
    while (std::getline(ss, node, L'|')) {
        std::array<std::wstring, 3> parts{ L"", L"", L"" };
        size_t t1 = node.find(L'\t');
        if (t1 != std::wstring::npos) {
            parts[0] = node.substr(0, t1);
            size_t t2 = node.find(L'\t', t1 + 1);
            if (t2 != std::wstring::npos) {
                parts[1] = node.substr(t1 + 1, t2 - t1 - 1);
                parts[2] = node.substr(t2 + 1);
            }
            else {
                parts[1] = node.substr(t1 + 1);
            }
        }
        else {
            parts[0] = node;
        }
        steps.push_back(parts);
    }
    if (steps.empty()) return nullptr;

    size_t startIdx = 0;
    if (!steps.empty() && steps[0][0] == L"Window") startIdx = 1;
    ComPtr<IUIAutomationElement> current = root;

    auto MakeCond = [&](PROPERTYID pid,
        const std::wstring& val) -> ComPtr<IUIAutomationCondition> {
            VARIANT v{};
            v.vt = VT_BSTR;
            v.bstrVal = SysAllocString(val.c_str());
            ComPtr<IUIAutomationCondition> c;
            uia_.Get()->CreatePropertyCondition(pid, v, c.GetAddressOf());
            VariantClear(&v);
            return c;
        };

    for (size_t i = startIdx; i < steps.size(); ++i) {
        const auto& ct = steps[i][0];
        const auto& aid = steps[i][1];
        const auto& nm = steps[i][2];

        ComPtr<IUIAutomationCondition> cond;
        if (!aid.empty()) cond = MakeCond(UIA_AutomationIdPropertyId, aid);
        else if (!nm.empty()) cond = MakeCond(UIA_NamePropertyId, nm);

        if (!cond) {
            if (!ct.empty()) {
                ComPtr<IUIAutomationCondition> trueCond;
                uia_.Get()->CreateTrueCondition(trueCond.GetAddressOf());
                if (trueCond) {
                    ComPtr<IUIAutomationElementArray> children;
                    if (SUCCEEDED(current->FindAll(TreeScope_Children, trueCond.Get(),
                        children.GetAddressOf())) && children) {
                        int count = 0; children->get_Length(&count);
                        for (int k = 0; k < count; ++k) {
                            ComPtr<IUIAutomationElement> child;
                            if (FAILED(children->GetElement(k, child.GetAddressOf()))) continue;
                            CONTROLTYPEID ctid = 0;
                            child->get_CurrentControlType(&ctid);
                            if (ControlTypeToString(ctid) == ct) {
                                current = child;
                                goto next_step;
                            }
                        }
                    }
                }
            }
            return nullptr;
        }

        {
            ComPtr<IUIAutomationElement> found;
            if (FAILED(current->FindFirst(TreeScope_Descendants, cond.Get(),
                found.GetAddressOf())) || !found)
                return nullptr;
            current = found;
        }
    next_step:;
    }

    return current;
}

ComPtr<IUIAutomationElement>
ElementResolver::FindElementByIdentity(HWND hwnd, const Locator& loc) const {
    if (!uia_.Get()) return nullptr;
    if (loc.automationId.empty() && loc.name.empty() && loc.className.empty()) return nullptr;

    ComPtr<IUIAutomationElement> root;
    if (FAILED(uia_.Get()->ElementFromHandle(hwnd, root.GetAddressOf())) || !root)
        return nullptr;

    // First, try a targeted property query when we have a strong primary key.
    auto MakeCond = [&](PROPERTYID pid, const std::wstring& val) -> ComPtr<IUIAutomationCondition> {
        VARIANT v{};
        v.vt = VT_BSTR;
        v.bstrVal = SysAllocString(val.c_str());
        ComPtr<IUIAutomationCondition> c;
        uia_.Get()->CreatePropertyCondition(pid, v, c.GetAddressOf());
        VariantClear(&v);
        return c;
    };

    std::vector<ComPtr<IUIAutomationElement>> candidates;
    auto CollectSingle = [&](PROPERTYID pid, const std::wstring& val) {
        if (val.empty()) return;
        auto cond = MakeCond(pid, val);
        if (!cond) return;
        ComPtr<IUIAutomationElementArray> hits;
        if (SUCCEEDED(root->FindAll(TreeScope_Descendants, cond.Get(), hits.GetAddressOf())) && hits) {
            int count = 0; hits->get_Length(&count);
            for (int i = 0; i < count; ++i) {
                ComPtr<IUIAutomationElement> el;
                if (SUCCEEDED(hits->GetElement(i, el.GetAddressOf())) && el) candidates.push_back(el);
            }
        }
    };

    CollectSingle(UIA_AutomationIdPropertyId, loc.automationId);
    CollectSingle(UIA_NamePropertyId, loc.name);

    double bestScore = -1e9;
    ComPtr<IUIAutomationElement> best;
    for (const auto& cand : candidates) {
        const double s = ScoreElementCandidate(uia_, loc, hwnd, cand);
        if (s > bestScore) { bestScore = s; best = cand; }
    }
    if (best && bestScore >= 3.0) return best;

    // Fall back to a full descendant scan scored by identity + geometry + parent chain.
    return FindBestDescendant(uia_, hwnd, loc, root);
}

// ---------------------------------------------------------------------------
// UIA resolution strategies
// ---------------------------------------------------------------------------
bool ElementResolver::ResolveByXPath(const Locator& loc, HWND hwnd, ResolutionResult& out) const {
    if (loc.xPath.empty()) return false;
    auto el = NavigateXPath(hwnd, loc.xPath);
    if (!el) return false;
    RECT rc{};
    if (FAILED(el->get_CurrentBoundingRectangle(&rc))) return false;
    if (rc.right <= rc.left || rc.bottom <= rc.top) return false;

    out.ok = true;
    out.point = BuildAnchorPoint(rc, loc);
    out.resolvedRect = NormalizeRect(rc);
    out.strategy = L"xPath";
    out.detail = L"Resolved via recorded UIA xPath";
    out.confidence = 0.98;
    return true;
}

bool ElementResolver::ResolveByUia(const Locator& loc, HWND hwnd, ResolutionResult& out) const {
    auto el = FindElementByIdentity(hwnd, loc);
    if (!el) return false;
    RECT rc{};
    if (FAILED(el->get_CurrentBoundingRectangle(&rc))) return false;
    if (rc.right <= rc.left || rc.bottom <= rc.top) return false;

    out.ok = true;
    out.point = BuildAnchorPoint(rc, loc);
    out.resolvedRect = NormalizeRect(rc);
    out.strategy = L"UIA identity";
    out.detail = L"Resolved via AutomationId/Name";
    out.confidence = loc.automationId.empty() ? 0.90 : 0.95;
    return true;
}

bool ElementResolver::ResolveByRelativeRect(const Locator& loc, HWND hwnd, ResolutionResult& out) const {
    RECT wr{};
    if (!GetWindowRect(hwnd, &wr)) return false;

    RECT rr = loc.windowRelativeRect;
    if (rr.right <= rr.left || rr.bottom <= rr.top) return false;

    RECT resolved{};
    resolved.left = wr.left + rr.left;
    resolved.top = wr.top + rr.top;
    resolved.right = wr.left + rr.right;
    resolved.bottom = wr.top + rr.bottom;

    const POINT guess = BuildAnchorPoint(resolved, loc);
    const bool hasId = !loc.automationId.empty() || !loc.name.empty();

    if (!uia_.Get()) {
        if (!hasId) {
            out.ok = true;
            out.point = guess;
            out.resolvedRect = NormalizeRect(resolved);
            out.strategy = L"Relative rect";
            out.detail = L"Resolved by window-relative rectangle (no UIA)";
            out.confidence = 0.70;
            return true;
        }
        return false;
    }

    ComPtr<IUIAutomationElement> el;
    const bool gotEl = SUCCEEDED(uia_.Get()->ElementFromPoint(guess, el.GetAddressOf())) && el;
    if (!gotEl) {
        if (!hasId) {
            out.ok = true;
            out.point = guess;
            out.resolvedRect = NormalizeRect(resolved);
            out.strategy = L"Relative rect";
            out.detail = L"Resolved by rectangle without UIA validation";
            out.confidence = 0.68;
            return true;
        }
        return false;
    }

    bool ok = true;
    if (!loc.name.empty()) {
        BSTR b = nullptr; std::wstring cur;
        if (SUCCEEDED(el->get_CurrentName(&b)) && b) { cur.assign(b, SysStringLen(b)); SysFreeString(b); }
        if (!cur.empty() && cur != loc.name) ok = false;
    }
    if (ok && !loc.automationId.empty()) {
        BSTR b = nullptr; std::wstring cur;
        if (SUCCEEDED(el->get_CurrentAutomationId(&b)) && b) { cur.assign(b, SysStringLen(b)); SysFreeString(b); }
        if (!cur.empty() && cur != loc.automationId) ok = false;
    }
    if (ok && !loc.controlType.empty()) {
        CONTROLTYPEID ct = 0;
        el->get_CurrentControlType(&ct);
        const auto cur = ControlTypeToString(ct);
        if (!cur.empty() && cur != loc.controlType) ok = false;
    }
    if (!ok) return false;

    RECT rc{};
    if (SUCCEEDED(el->get_CurrentBoundingRectangle(&rc)) &&
        rc.right > rc.left && rc.bottom > rc.top) {
        out.ok = true;
        out.point = BuildAnchorPoint(rc, loc);
        out.resolvedRect = NormalizeRect(rc);
        out.strategy = L"Relative rect + UIA";
        out.detail = L"Resolved by geometry and validated via UIA";
        out.confidence = 0.86;
        return true;
    }

    out.ok = true;
    out.point = guess;
    out.resolvedRect = NormalizeRect(resolved);
    out.strategy = L"Relative rect + UIA";
    out.detail = L"Geometry resolved; UIA identity confirmed";
    out.confidence = 0.82;
    return true;
}

// ---------------------------------------------------------------------------
// ResolveByOpenCv
// OpenCV template matching fallback.  Only called when ALL UIA methods have
// failed.  Passes the recorded window-relative rect as a positional hint so
// FindOnWindow can do a fast ROI search before scanning the full window.
// ---------------------------------------------------------------------------
bool ElementResolver::ResolveByOpenCv(const Locator& loc, HWND hwnd,
    ResolutionResult& out,
    const RECT* hintScreenRect) const {
    // Template priority: element close-up > click image > window image.
    // Element/click images include ELEMENT_IMAGE_PAD pixels of padding on
    // every side — this padding is subtracted below to reach the element's
    // actual top-left before applying clickOffset.
    const std::wstring* tplPath = nullptr;
    bool isElementTemplate = false;

    if (!loc.elementImagePath.empty()) {
        tplPath = &loc.elementImagePath;
        isElementTemplate = true;
    }
    else if (!loc.clickImagePath.empty()) {
        tplPath = &loc.clickImagePath;
        isElementTemplate = true;
    }
    else if (!loc.windowImagePath.empty()) {
        tplPath = &loc.windowImagePath;
        isElementTemplate = false;
    }

    if (!tplPath || tplPath->empty()) return false;

    POINT  topLeft{};
    double matchScore = 0.0;

    // Threshold 0.75: conservative enough to reject false positives while
    // allowing for minor visual differences (font rendering, DPI scaling).
    // The multi-scale CLAHE pipeline in FindOnWindow handles larger changes.
    if (!matcher_.FindOnWindow(hwnd, *tplPath, topLeft, matchScore,
        0.75, hintScreenRect))
        return false;

    out.ok = true;

    if (isElementTemplate) {
        // Template has ELEMENT_IMAGE_PAD pixels of padding on all sides.
        // Subtract it to get the element's screen top-left, then add the
        // recorded intra-element click offset for sub-element precision.
        out.point.x = topLeft.x + ELEMENT_IMAGE_PAD + loc.clickOffset.x;
        out.point.y = topLeft.y + ELEMENT_IMAGE_PAD + loc.clickOffset.y;
    }
    else {
        // Window-level template: derive click point from anchor fractions.
        const int rw = loc.screenRect.right - loc.screenRect.left;
        const int rh = loc.screenRect.bottom - loc.screenRect.top;
        out.point.x = topLeft.x + static_cast<LONG>(rw * loc.clickAnchorX);
        out.point.y = topLeft.y + static_cast<LONG>(rh * loc.clickAnchorY);
    }

    out.resolvedRect = RECT{
        topLeft.x,
        topLeft.y,
        topLeft.x + (loc.screenRect.right - loc.screenRect.left),
        topLeft.y + (loc.screenRect.bottom - loc.screenRect.top)
    };
    out.strategy = L"OpenCV";
    out.detail = L"Resolved by OpenCV template matching (score=" +
        DoubleToWstr(matchScore) + L", threshold=0.75)";
    out.confidence = matchScore;  // Always >= 0.75 (FindOnWindow threshold)
    return true;
}

bool ElementResolver::ResolveByClickPointWindow(const Locator& loc, HWND hwnd,
    ResolutionResult& out) const {
    if (loc.clickPointWindow.x == 0 && loc.clickPointWindow.y == 0) return false;

    RECT wr{};
    if (!GetWindowRect(hwnd, &wr)) return false;

    POINT pt{};
    pt.x = wr.left + loc.clickPointWindow.x;
    pt.y = wr.top + loc.clickPointWindow.y;
    if (pt.x < wr.left || pt.x >= wr.right || pt.y < wr.top || pt.y >= wr.bottom)
        return false;

    out.ok = true;
    out.point = pt;
    out.resolvedRect = NormalizeRect(wr);
    out.strategy = L"Window-relative point";
    out.detail = L"Resolved by recorded click point relative to window origin";
    out.confidence = 0.60;
    return true;
}

// ---------------------------------------------------------------------------
// ResolveClickPointDetailed
// ─────────────────────────────────────────────────────────────────────────
// STRICT cascade:
//
//  Pass 1 — UIA only (xPath → AutomationId/Name → geometry+UIA-validated)
//            Return immediately on first success.
//
//  Pass 2 — OpenCV FALLBACK (only reached when ALL UIA methods above fail)
//            Runs up to 2 attempts with a pause between them.
//            Passes a hint rect so the matcher searches near the expected
//            element location before scanning the whole window.
//
//  Pass 3 — Last resorts (pure geometry / recorded click point)
//            These have no UIA backing and low confidence.
// ---------------------------------------------------------------------------
ResolutionResult ElementResolver::ResolveClickPointDetailed(const Locator& loc,
    HWND hwndHint) const {
    ResolutionResult result{};
    HWND hwnd = hwndHint;
    if (!hwnd || !IsWindow(hwnd)) {
        if (!FindWindow(loc, hwnd)) {
            result.detail = L"Window not found";
            return result;
        }
    }

    // ── PASS 1: UIA methods ──────────────────────────────────────────────
    if (ResolveByXPath(loc, hwnd, result)) return result;
    if (ResolveByUia(loc, hwnd, result))   return result;

    // Geometry + UIA: only accept if UIA actually validates the element at
    // the computed position (strategy contains "+ UIA").
    {
        ResolutionResult geom{};
        if (ResolveByRelativeRect(loc, hwnd, geom)) {
            if (geom.strategy == L"Relative rect + UIA") {
                // UIA confirmed the element — this counts as a UIA result.
                return geom;
            }
            // Pure geometry (no UIA backing) — save it for Pass 3, continue
            // to OpenCV first.
        }
    }

    // ── PASS 2: OpenCV FALLBACK ───────────────────────────────────────────
    // Build a screen-space hint from the recorded window-relative rect so
    // FindOnWindow can search a tight ROI before scanning the full window.
    RECT hintRect{};
    bool hasHint = false;
    {
        RECT wr{};
        if (GetWindowRect(hwnd, &wr) &&
            loc.windowRelativeRect.right > loc.windowRelativeRect.left &&
            loc.windowRelativeRect.bottom > loc.windowRelativeRect.top) {
            hintRect.left = wr.left + loc.windowRelativeRect.left;
            hintRect.top = wr.top + loc.windowRelativeRect.top;
            hintRect.right = wr.left + loc.windowRelativeRect.right;
            hintRect.bottom = wr.top + loc.windowRelativeRect.bottom;
            hasHint = true;
        }
    }

    // Attempt 1 — immediate
    if (ResolveByOpenCv(loc, hwnd, result, hasHint ? &hintRect : nullptr))
        return result;

    // Attempt 2 — after a short pause (UI may still be animating / loading)
    SleepMs(350);
    if (ResolveByOpenCv(loc, hwnd, result, hasHint ? &hintRect : nullptr))
        return result;

    // ── PASS 3: last resorts (low confidence, no UIA backing) ────────────
    // These should rarely be reached.  Pure geometry runs before the
    // recorded click point because it at least knows the element size.
    {
        ResolutionResult geom{};
        if (ResolveByRelativeRect(loc, hwnd, geom)) return geom;
    }
    if (ResolveByClickPointWindow(loc, hwnd, result)) return result;

    result.detail = L"All resolution strategies failed";
    return result;
}

bool ElementResolver::ResolveClickPoint(const Locator& loc, POINT& outPt,
    HWND hwndHint) const {
    auto rr = ResolveClickPointDetailed(loc, hwndHint);
    if (!rr.ok) return false;
    outPt = rr.point;
    return true;
}

// ---------------------------------------------------------------------------
bool ElementResolver::TryActivate(const Locator& loc, HWND hwnd) const {
    ComPtr<IUIAutomationElement> el = NavigateXPath(hwnd, loc.xPath);
    if (!el) el = FindElementByIdentity(hwnd, loc);
    if (!el) return false;

    {
        ComPtr<IUnknown> unk;
        if (SUCCEEDED(el->GetCurrentPattern(UIA_InvokePatternId, unk.GetAddressOf())) && unk) {
            ComPtr<IUIAutomationInvokePattern> p;
            if (SUCCEEDED(unk.As(&p)) && p && SUCCEEDED(p->Invoke())) return true;
        }
    }
    {
        ComPtr<IUnknown> unk;
        if (SUCCEEDED(el->GetCurrentPattern(UIA_TogglePatternId, unk.GetAddressOf())) && unk) {
            ComPtr<IUIAutomationTogglePattern> p;
            if (SUCCEEDED(unk.As(&p)) && p && SUCCEEDED(p->Toggle())) return true;
        }
    }
    {
        ComPtr<IUnknown> unk;
        if (SUCCEEDED(el->GetCurrentPattern(UIA_SelectionItemPatternId, unk.GetAddressOf())) && unk) {
            ComPtr<IUIAutomationSelectionItemPattern> p;
            if (SUCCEEDED(unk.As(&p)) && p && SUCCEEDED(p->Select())) return true;
        }
    }
    {
        ComPtr<IUnknown> unk;
        if (SUCCEEDED(el->GetCurrentPattern(UIA_ExpandCollapsePatternId, unk.GetAddressOf())) && unk) {
            ComPtr<IUIAutomationExpandCollapsePattern> p;
            if (SUCCEEDED(unk.As(&p)) && p) {
                ExpandCollapseState state = ExpandCollapseState_Collapsed;
                p->get_CurrentExpandCollapseState(&state);
                if (state == ExpandCollapseState_Collapsed && SUCCEEDED(p->Expand()))   return true;
                if (state == ExpandCollapseState_Expanded && SUCCEEDED(p->Collapse())) return true;
            }
        }
    }
    return false;
}