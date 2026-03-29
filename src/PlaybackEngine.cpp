#include "PlaybackEngine.h"
#include "WinHelpers.h"

#include <fstream>

namespace {

// ---------------------------------------------------------------------------
// Classify a resolution strategy string into a human-readable method label
// used in both the audit log and console output.
//   "UIA"            – primary path (UIA patterns, xPath, AutomationId)
//   "Geometry+UIA"   – window-relative rect validated by UIA
//   "Geometry"       – pure recorded-rect fallback (no UIA confirmation)
//   "OpenCV FALLBACK"– image template matching used because UIA failed
//   "LastResort"     – recorded window-relative click point
// ---------------------------------------------------------------------------
static const wchar_t* MethodLabel(const std::wstring& strategy) {
    if (strategy == L"UIA pattern")       return L"UIA";
    if (strategy == L"xPath")             return L"UIA";
    if (strategy == L"UIA identity")      return L"UIA";
    if (strategy == L"Relative rect + UIA") return L"Geometry+UIA";
    if (strategy == L"Relative rect")     return L"Geometry";
    if (strategy == L"OpenCV")            return L"OpenCV FALLBACK";
    if (strategy == L"Window-relative point") return L"LastResort";
    return L"Unknown";
}

static bool IsUiaMethod(const std::wstring& strategy) {
    return strategy == L"UIA pattern" ||
           strategy == L"xPath"       ||
           strategy == L"UIA identity";
}

void AppendAudit(const std::wstring& line) {
    const auto logsDir = JoinPath(GetExeDirectory(), L"logs");
    CreateDirectoryRecursive(logsDir);
    const auto path = JoinPath(logsDir, L"playback_audit.log");
    std::ofstream out(path, std::ios::binary | std::ios::app);
    if (!out) return;
    out << WstrToUtf8(GetTimestampString() + L" | " + line + L"\n");
}

} // namespace

PlaybackEngine::PlaybackEngine(ElementResolver& resolver, InputExecutor& input)
    : resolver_(resolver), input_(input) {
}

ValidationResult PlaybackEngine::Execute(const Step& step) const {
    ValidationResult vr{};

    if (step.type != ActionType::LeftClick) {
        vr.message = L"Unsupported step type";
        AppendAudit(L"FAIL | method=N/A | Unsupported step type");
        return vr;
    }

    static const DWORD kDelays[] = { 0, 600, 600 };
    // OpenCV FindOnWindow threshold is 0.75, so OpenCV results always arrive
    // with confidence >= 0.75.  Pure-geometry and last-resort results have
    // confidence 0.60-0.70 and are still allowed through (they are only
    // reached after both UIA and OpenCV have failed).
    static constexpr double kConfidenceThreshold = 0.58;

    HWND cachedHwnd{};
    RECT expectedWindowRect{};

    for (int attempt = 0; attempt < 3; ++attempt) {
        if (kDelays[attempt]) SleepMs(kDelays[attempt]);

        if (!cachedHwnd || !IsWindow(cachedHwnd)) {
            if (!resolver_.FindWindow(step.target, cachedHwnd)) {
                vr.message = L"Window not found: " + step.target.windowTitle;
                AppendAudit(L"FAIL | method=UIA | window not found | title=" +
                            step.target.windowTitle);
                continue;
            }
            GetWindowRect(cachedHwnd, &expectedWindowRect);
        }

        if (!BringWindowToFront(cachedHwnd)) {
            vr.message = L"Could not bring window to front";
            AppendAudit(L"FAIL | method=UIA | could not bring window to front");
            continue;
        }

        WaitForStableRect(cachedHwnd, expectedWindowRect, 150, 8);
        SleepMs(120);

        // ---------------------------------------------------------------
        // PRIMARY PATH: UIA action patterns (Invoke / Toggle / Select /
        // ExpandCollapse).  No coordinate math — the most reliable path.
        // ---------------------------------------------------------------
        if (resolver_.TryActivate(step.target, cachedHwnd)) {
            vr.ok         = true;
            vr.strategy   = L"UIA pattern";
            vr.confidence = 0.99;
            vr.message    = L"[UIA] Activated via UIA pattern [attempt " +
                            std::to_wstring(attempt + 1) + L"]";
            AppendAudit(L"PASS | method=UIA | strategy=UIA pattern | confidence=0.99");
            return vr;
        }

        // ---------------------------------------------------------------
        // SECONDARY PATH: Coordinate resolution cascade.
        //   UIA → xPath → UIA identity → Geometry+UIA → OpenCV → LastResort
        // ---------------------------------------------------------------
        auto rr = resolver_.ResolveClickPointDetailed(step.target, cachedHwnd);
        if (!rr.ok) {
            vr.message    = L"Resolution failed [attempt " +
                            std::to_wstring(attempt + 1) + L"]";
            vr.strategy   = rr.strategy;
            vr.confidence = rr.confidence;
            AppendAudit(L"FAIL | method=" + std::wstring(MethodLabel(rr.strategy)) +
                        L" | resolution failed | detail=" + rr.detail);
            continue;
        }

        vr.strategy   = rr.strategy;
        vr.confidence = rr.confidence;

        RECT currentWindowRect{};
        if (!GetWindowRect(cachedHwnd, &currentWindowRect)) {
            vr.message = L"Could not re-read target window rectangle";
            AppendAudit(L"FAIL | method=" + std::wstring(MethodLabel(rr.strategy)) +
                        L" | could not read window rect");
            continue;
        }

        if (!IsPointInsideRect(currentWindowRect, rr.point)) {
            vr.message = L"Resolved point is outside the target window";
            AppendAudit(L"FAIL | method=" + std::wstring(MethodLabel(rr.strategy)) +
                        L" | point outside window | strategy=" + rr.strategy);
            continue;
        }

        if (rr.resolvedRect.right > rr.resolvedRect.left &&
            rr.resolvedRect.bottom > rr.resolvedRect.top) {
            WaitForStableRect(cachedHwnd, currentWindowRect, 120, 8);
        }

        if (!IsTopLevelWindowAtPoint(cachedHwnd, rr.point)) {
            vr.message = L"Target point is occluded by another window";
            AppendAudit(L"FAIL | method=" + std::wstring(MethodLabel(rr.strategy)) +
                        L" | occluded | strategy=" + rr.strategy);
            continue;
        }

        if (rr.confidence < kConfidenceThreshold) {
            vr.message = L"Resolution confidence too low: " +
                         DoubleToWstr(rr.confidence) +
                         L" (threshold=" + DoubleToWstr(kConfidenceThreshold) + L")";
            AppendAudit(L"FAIL | method=" + std::wstring(MethodLabel(rr.strategy)) +
                        L" | confidence too low | strategy=" + rr.strategy +
                        L" | confidence=" + DoubleToWstr(rr.confidence));
            continue;
        }

        if (input_.LeftClickAt(rr.point, cachedHwnd)) {
            SleepMs(60);
            const wchar_t* method = MethodLabel(rr.strategy);
            vr.ok      = true;
            vr.message = std::wstring(L"[") + method + L"] Click at (" +
                         std::to_wstring(rr.point.x) + L"," +
                         std::to_wstring(rr.point.y) + L") via " + rr.strategy +
                         L" [attempt " + std::to_wstring(attempt + 1) + L"]";

            AppendAudit(std::wstring(L"PASS | method=") + method +
                        L" | strategy=" + rr.strategy +
                        L" | confidence=" + DoubleToWstr(rr.confidence) +
                        L" | point=" + std::to_wstring(rr.point.x) +
                        L"," + std::to_wstring(rr.point.y));
            return vr;
        }

        vr.message = L"Click injection failed [attempt " +
                     std::to_wstring(attempt + 1) + L"]";
        AppendAudit(L"FAIL | method=" + std::wstring(MethodLabel(rr.strategy)) +
                    L" | click injection failed | strategy=" + rr.strategy);
    }

    vr.ok = false;
    return vr;
}

std::vector<ValidationResult>
PlaybackEngine::ExecuteAll(const std::vector<Step>& steps) const {
    std::vector<ValidationResult> results;
    results.reserve(steps.size());
    for (size_t i = 0; i < steps.size(); ++i) {
        AppendAudit(L"--- Step " + std::to_wstring(i + 1) +
                    L" of " + std::to_wstring(steps.size()) + L" ---");
        results.push_back(Execute(steps[i]));
        SleepMs(300);
    }
    return results;
}

