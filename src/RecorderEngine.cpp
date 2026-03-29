#include "RecorderEngine.h"
#include "UiaUtils.h"
#include "WinHelpers.h"

#include <windows.h>
#include <cmath>

namespace {

double Clamp01(double v) {
    return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
}

RECT GetVirtualScreenRect() {
    RECT rc{};
    rc.left   = GetSystemMetrics(SM_XVIRTUALSCREEN);
    rc.top    = GetSystemMetrics(SM_YVIRTUALSCREEN);
    rc.right  = rc.left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
    rc.bottom = rc.top  + GetSystemMetrics(SM_CYVIRTUALSCREEN);
    return rc;
}

RECT ClampRect(const RECT& rc, const RECT& bounds) {
    RECT o = rc;
    o.left   = max(bounds.left,  o.left);
    o.top    = max(bounds.top,   o.top);
    o.right  = min(bounds.right, o.right);
    o.bottom = min(bounds.bottom,o.bottom);
    return o;
}

RECT RawClickRect(POINT pt, int half) {
    RECT rc{ pt.x-half, pt.y-half, pt.x+half, pt.y+half };
    return ClampRect(rc, GetVirtualScreenRect());
}

RECT ExpandRect(const RECT& rc, int pad) {
    RECT e = NormalizeRect(rc);
    e.left -= pad; e.top -= pad; e.right += pad; e.bottom += pad;
    return ClampRect(e, GetVirtualScreenRect());
}

bool HasArea(const RECT& rc) {
    return (rc.right > rc.left) && (rc.bottom > rc.top);
}

bool HasStrongIdentity(const Locator& loc) {
    return !loc.xPath.empty() || !loc.automationId.empty() || !loc.name.empty();
}

int RectAreaPx(const RECT& rc) {
    const RECT n = NormalizeRect(rc);
    return std::max<LONG>(0, n.right - n.left) * std::max<LONG>(0, n.bottom - n.top);
}

} // namespace

RecorderEngine* RecorderEngine::instance_  = nullptr;
HHOOK           RecorderEngine::mouseHook_ = nullptr;

RecorderEngine::RecorderEngine(UiaContext& uia) : uia_(uia) {}
RecorderEngine::~RecorderEngine() { Stop(); }

bool RecorderEngine::Start() {
    if (recording_) return true;
    steps_.clear();
    imageCounter_  = 0;
    startTick_     = GetTickCount64();
    hasHoverPt_    = false;
    lastHoverTick_ = 0;
    workerRunning_.store(true);
    activeClicks_.store(0);
    workerThread_ = std::thread([this]{ WorkerLoop(); });
    instance_  = this;
    mouseHook_ = SetWindowsHookExW(WH_MOUSE_LL, MouseProc, nullptr, 0);
    recording_ = (mouseHook_ != nullptr);
    if (!recording_) {
        workerRunning_.store(false);
        queueCv_.notify_all();
        if (workerThread_.joinable()) workerThread_.join();
    }
    return recording_;
}

void RecorderEngine::Stop() {
    if (!recording_) return;
    if (mouseHook_) { UnhookWindowsHookEx(mouseHook_); mouseHook_ = nullptr; }
    instance_  = nullptr;
    recording_ = false;
    workerRunning_.store(false);
    queueCv_.notify_all();
    if (workerThread_.joinable()) workerThread_.join();
}

// ---------------------------------------------------------------------------
// Hook callbacks — ZERO COM/UIA calls.  Only Win32 calls allowed here.
// ---------------------------------------------------------------------------
void RecorderEngine::OnMouseMove(POINT pt) {
    const ULONGLONG now = GetTickCount64();
    if (hasHoverPt_ &&
        std::abs(pt.x - lastHoverPt_.x) < 4 &&
        std::abs(pt.y - lastHoverPt_.y) < 4 &&
        (now - lastHoverTick_) < 60) return;
    lastHoverPt_   = pt;
    hasHoverPt_    = true;
    lastHoverTick_ = now;
}

void RecorderEngine::OnLeftClick(POINT pt) {
    if (GetTickCount64() - startTick_ < 200) return;

    PendingClick ev{};
    ev.clickPt = pt;

    const ULONGLONG now = GetTickCount64();
    if (hasHoverPt_ && (now - lastHoverTick_ <= 1500)) {
        ev.hoverPt    = lastHoverPt_;
        ev.hasHoverPt = true;
    } else {
        ev.hoverPt    = pt;
        ev.hasHoverPt = false;
    }

    // Capture HWND and window rect NOW, on the hook thread.
    // By the time the worker runs the click may already have changed the UI.
    // WindowFromPoint and GetWindowRect are pure Win32 — safe here.
    HWND h = WindowFromPoint(pt);
    if (h) h = GetAncestor(h, GA_ROOT);
    ev.hwndAtClick = h;
    if (h) {
        GetWindowRect(h, &ev.windowRectAtClick);
        GetWindowThreadProcessId(h, &ev.pidAtClick);
    }

    activeClicks_.fetch_add(1);
    { std::lock_guard<std::mutex> lk(queueMtx_); clickQueue_.push(ev); }
    queueCv_.notify_one();
}

// ---------------------------------------------------------------------------
// Worker thread — COM initialised as MTA; creates its own UIA instance.
// ---------------------------------------------------------------------------
void RecorderEngine::WorkerLoop() {
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    UiaContext workerUia;
    workerUia.Init();

    while (true) {
        PendingClick ev{};
        bool hasWork = false;
        {
            std::unique_lock<std::mutex> lk(queueMtx_);
            queueCv_.wait(lk, [this]{ return !clickQueue_.empty() || !workerRunning_.load(); });
            if (!clickQueue_.empty()) { ev = clickQueue_.front(); clickQueue_.pop(); hasWork = true; }
            else if (!workerRunning_.load()) break;
        }
        if (hasWork) { ProcessClick(workerUia, ev); activeClicks_.fetch_sub(1); }
    }
    if (SUCCEEDED(hr)) CoUninitialize();
}

// ---------------------------------------------------------------------------
void RecorderEngine::ProcessClick(UiaContext& workerUia, const PendingClick& ev) {
    const POINT clickPt   = ev.clickPt;
    const HWND  owningWnd = ev.hwndAtClick;

    Step s{};
    s.type = ActionType::LeftClick;

    // Try UIA element lookup at the recorded click position.
    // Prefer the click point; if that fails, try the hover point.
    Locator resolved{};
    bool gotUia = BuildLocatorFromPoint(workerUia, clickPt, resolved);

    // Mouse-down often lands on a tiny text/run fragment. Prefer a hover locator
    // when it provides stronger identity metadata or a more usable bounding box.
    if (ev.hasHoverPt && (ev.hoverPt.x != clickPt.x || ev.hoverPt.y != clickPt.y)) {
        Locator hoverResolved{};
        if (BuildLocatorFromPoint(workerUia, ev.hoverPt, hoverResolved)) {
            const bool preferHover = !gotUia ||
                                     (!HasStrongIdentity(resolved) && HasStrongIdentity(hoverResolved)) ||
                                     (RectAreaPx(hoverResolved.screenRect) > RectAreaPx(resolved.screenRect) * 2);
            if (preferHover) {
                resolved = hoverResolved;
                gotUia = true;
            }
        }
    }

    if (gotUia) {
        s.target = resolved;
    } else {
        // Pure-Win32 fallback: fill from the HWND captured at click time.
        RECT raw = RawClickRect(clickPt, 20);
        s.target.screenRect = raw;
        if (owningWnd) {
            s.target.windowTitle        = GetWindowTextString(owningWnd);
            s.target.windowClass        = GetClassNameString(owningWnd);
            s.target.processName        = GetProcessName(owningWnd);
            s.target.pid                = ev.pidAtClick;
            s.target.windowRelativeRect = ToWindowRelativeRect(owningWnd, raw);
        }
    }

    // Fill click-position metadata.
    s.target.clickPointScreen = clickPt;
    s.target.pid              = (s.target.pid == 0) ? ev.pidAtClick : s.target.pid;

    if (owningWnd && HasArea(ev.windowRectAtClick)) {
        s.target.clickPointWindow.x = clickPt.x - ev.windowRectAtClick.left;
        s.target.clickPointWindow.y = clickPt.y - ev.windowRectAtClick.top;
    }

    RECT rc     = NormalizeRect(s.target.screenRect);
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w > 0 && h > 0) {
        s.target.clickOffset.x = clickPt.x - rc.left;
        s.target.clickOffset.y = clickPt.y - rc.top;
        s.target.clickAnchorX  = Clamp01(static_cast<double>(s.target.clickOffset.x) / w);
        s.target.clickAnchorY  = Clamp01(static_cast<double>(s.target.clickOffset.y) / h);
    } else {
        s.target.clickOffset  = POINT{ 0, 0 };
        s.target.clickAnchorX = 0.5;
        s.target.clickAnchorY = 0.5;
    }

    RECT fallbackRect = RawClickRect(clickPt, 40);
    if (ev.hasHoverPt) fallbackRect = RawClickRect(ev.hoverPt, 40);

    SaveImagesForStep(s, clickPt, owningWnd, fallbackRect);
    steps_.push_back(s);
}

void RecorderEngine::SaveImagesForStep(Step& step, POINT clickPoint,
                                        HWND owningWnd,
                                        const RECT& fallbackRect) {
    const auto exeDir         = GetExeDirectory();
    const auto screenshotsDir = JoinPath(exeDir, L"screenshots");
    const auto windowDir      = JoinPath(screenshotsDir, L"window");
    const auto elementDir     = JoinPath(screenshotsDir, L"element");

    CreateDirectoryRecursive(screenshotsDir);
    CreateDirectoryRecursive(windowDir);
    CreateDirectoryRecursive(elementDir);

    const int idx = ++imageCounter_;

    // Full window screenshot.
    RECT windowRect{};
    if (owningWnd) GetWindowRect(owningWnd, &windowRect);
    if (!HasArea(windowRect)) windowRect = GetVirtualScreenRect();

    const auto windowPath = JoinPath(windowDir, BuildStepImageName(L"window_step", idx));
    if (SaveRectAsBmp(windowPath, windowRect, owningWnd)) {
        step.target.windowImagePath     = windowPath;
        step.target.fullScreenImagePath = windowPath;
    }

    // Element close-up (20 px padding = ELEMENT_IMAGE_PAD in ElementResolver.cpp).
    // 20 px gives the template matcher enough surrounding context to distinguish
    // this element from visually similar neighbours, while still being small
    // enough that rescaling across DPI differences stays within the matcher's
    // 0.60-1.60 scale sweep range.
    RECT targetRect = step.target.screenRect;
    if (!HasArea(targetRect)) targetRect = fallbackRect;
    const RECT normTarget = NormalizeRect(targetRect);
    const int tw = normTarget.right - normTarget.left;
    const int th = normTarget.bottom - normTarget.top;
    const int dynamicPad = (tw < 24 || th < 24) ? 32 : 20;
    targetRect = ExpandRect(targetRect, dynamicPad);

    const auto elementPath = JoinPath(elementDir, BuildStepImageName(L"element_step", idx));
    if (SaveRectAsBmp(elementPath, targetRect, owningWnd)) {
        step.target.elementImagePath = elementPath;
        step.target.clickImagePath   = elementPath;
    }
}

std::wstring RecorderEngine::BuildStepImageName(const std::wstring& prefix, int idx) const {
    return prefix + L"_" + std::to_wstring(idx) + L".bmp";
}

LRESULT CALLBACK RecorderEngine::MouseProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && instance_) {
        auto* m = reinterpret_cast<MSLLHOOKSTRUCT*>(lParam);
        if      (wParam == WM_MOUSEMOVE)   instance_->OnMouseMove(m->pt);
        else if (wParam == WM_LBUTTONDOWN) instance_->OnLeftClick(m->pt);
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}
