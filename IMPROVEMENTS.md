# Left-Click Recording & Playback — Improvements

## Recording fixes

### 1. Hook callback no longer blocks (most critical fix)
**File:** `RecorderEngine.cpp / .h`

Windows kills `WH_MOUSE_LL` hooks that take longer than ~300 ms. The original
code ran UIA lookups and BMP screenshot capture **inside** the hook callback,
plus a `SleepMs(20)` at the end. This caused dropped/missed clicks on slower
machines or complex UIs.

**Fix:** The hook callback now only takes a lightweight snapshot of the hover
state and pushes a `PendingClick` event onto a queue (< 1 µs). A dedicated
background worker thread does all heavy work: UIA `ElementFromPoint`, parent-
chain traversal, and BMP file I/O.

### 2. Worker thread uses its own COM apartment
The worker initialises COM as MTA (`COINIT_MULTITHREADED`). `IUIAutomation`
(ThreadingModel=Both / free-threaded) is safely callable from any thread.

---

## Playback fixes

### 3. `ResolveByRelativeRect` no longer swallows all failures
**File:** `ElementResolver.cpp`

Previously the function **always** returned `true` — even when the element at
the projected point had a different `Name`/`AutomationId`/`ControlType` from
the recording. This prevented the OpenCV fallback from ever running.

**Fix:** Returns `false` when identity validation fails → caller falls through
to OpenCV template matching.

### 4. OpenCV click-offset math corrected
**File:** `OpenCvMatcher.cpp / .h`, `ElementResolver.cpp`

`FindOnWindow` previously returned the **centre** of the matched area, but
`ResolveByOpenCv` then tried to back-calculate the top-left using the recorded
element width — introducing an error whenever the template was scaled.

**Fix:** `FindOnWindow` now returns the **top-left** of the match directly.
`ResolveByOpenCv` computes the click target as:
```
outPt = matchTopLeft + ELEMENT_IMAGE_PAD + clickOffset
```
`ELEMENT_IMAGE_PAD = 6` matches the padding used in `RecorderEngine::
SaveImagesForStep` (`ExpandRect(targetRect, 6)`).

### 5. `InputExecutor` uses absolute `SendInput` (no more `SetCursorPos` race)
**File:** `InputExecutor.cpp`

The old code called `SetCursorPos` then fired relative `MOUSEEVENTF_LEFTDOWN/UP`
with no position in the INPUT struct. Another thread or the user moving the
mouse between `SetCursorPos` and `SendInput` caused mis-clicks.

**Fix:** All three INPUT events (MOVE + DOWN + UP) carry `MOUSEEVENTF_ABSOLUTE
| MOUSEEVENTF_VIRTUALDESK` with the normalised (0..65535) coordinates. The
click is atomic with respect to the cursor position.

### 6. New resolution strategy: direct UIA tree search
**File:** `ElementResolver.cpp`

A new `ResolveByUia` strategy searches the element tree under the target window
for a matching `AutomationId` or `Name` with `IUIAutomation::FindFirst`. This
is the most accurate strategy for stable elements (buttons with fixed IDs).

Resolution order is now:
1. `ResolveByUia` (direct tree search)
2. `ResolveByRelativeRect` (geometry + UIA validation)
3. `ResolveByOpenCv` (template matching)

### 7. Retry loop in `ResolveClickPoint` and `PlaybackEngine::Execute`
**File:** `ElementResolver.cpp`, `PlaybackEngine.cpp`

Both layers retry up to 3 times (delays: 0 / 500 ms / 1000 ms in the resolver;
0 / 700 ms / 1400 ms at the step level). This lets slow apps finish rendering
before giving up.

### 8. UIA `InvokePattern` tried before mouse click
**File:** `PlaybackEngine.cpp`, `ElementResolver.cpp`

`TryInvoke` finds the element by identity and calls
`IUIAutomationInvokePattern::Invoke()`. This is more reliable than a
synthesised mouse click for buttons and menu items, and works even if the
element is partially off-screen or behind another window.

### 9. Fuzzy / case-insensitive window title matching
**File:** `ElementResolver.cpp`

The old code required an exact Unicode match for the window title. Apps that
include the current document name in their title (e.g. "report.txt — Notepad")
would fail to match when the document changed.

**Fix:** Title matching is now case-insensitive and accepts if either string
is a substring of the other (e.g. recorded "Notepad" matches "report.txt —
Notepad").

---

## WinHelpers, UiaUtils, main.cpp improvements (round 2)

### 10. SaveRectAsBmp uses PrintWindow for hardware-accelerated windows (WinHelpers.cpp)
**Bug:** `BitBlt` on a DWM/DXGI/Direct2D window captures a **black frame** because the
pixel data lives on the GPU, not in the GDI surface.

**Fix:** `SaveRectAsBmp` now accepts an optional `hwndHint` parameter. When provided, it
first tries `PrintWindow(hwnd, memdc, PW_RENDERFULLCONTENT)` (the correct API for
hardware-accelerated windows), then falls back to `PrintWindow(..., 0)`, then to `BitBlt`
as a last resort. `RecorderEngine::SaveImagesForStep` passes the owning HWND for the
window screenshot so the correct path is taken automatically.

### 11. BringWindowToFront now reliably steals focus (WinHelpers.cpp)
**Bug:** `SetForegroundWindow` is silently ignored by Windows unless the caller's process
currently owns the foreground or has received `AllowSetForegroundWindow` permission.
Recordings involving a second application would replay but the target window would stay
behind, causing the click to hit the wrong control.

**Fix:** Attach to the foreground thread's input queue via `AttachThreadInput` before
calling `SetForegroundWindow + BringWindowToTop`, then detach. If focus was still not
obtained (e.g. a system modal dialog), a synthetic extended-key press (VK_MENU) grants
the process the right to steal foreground and the call is retried.

### 12. GetProcessName uses QueryFullProcessImageNameW (WinHelpers.cpp)
**Bug:** `OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ)` is denied for
processes running at a higher integrity level, returning an empty process name that
breaks window matching.

**Fix:** Uses `PROCESS_QUERY_LIMITED_INFORMATION` + `QueryFullProcessImageNameW`, which
succeeds for elevated / protected processes. The legacy approach is kept as a fallback
if the new API is not available.

### 13. GetExeDirectory no longer uses deprecated PathRemoveFileSpecW (WinHelpers.cpp)
Replaced with a portable `rfind(L'\\\\')` approach — no Shlwapi dependency.

### 14. GetTimestampString helper added (WinHelpers.h / .cpp)
New `GetTimestampString()` returns a sortable local timestamp ("2024-03-19 14:05:02").
Used in log headers and console output so runs can be distinguished.

### 15. FillLocatorFromElement BSTR dangling-pointer bug fixed (UiaUtils.cpp)
**Bug:** A single shared `BSTR val = nullptr` variable was reused across four
`get_Current*()` calls. `GetElementCurrentString()` calls `SysFreeString()` but does NOT
reset the caller's pointer to nullptr. If a subsequent `get_Current*()` call failed and
left `val` unchanged, `GetElementCurrentString()` would read from freed memory (UB).

**Fix:** Every BSTR property is now fetched into its own block-scoped `BSTR val = nullptr`
variable, ensuring each call always starts from a known nullptr state.

### 16. BuildHoverLocatorFromPoint no longer calls SleepMs (UiaUtils.cpp)
`TryElementFromPoint` had a 30 ms `SleepMs` retry. `BuildHoverLocatorFromPoint` runs on
the hook thread and called it — potentially adding 30 ms to every mouse-move event.

**Fix:** Split into two helpers:
- `TryElementFromPoint` (worker-thread only, 30 ms retry on failure)
- `TryElementFromPointFast` (hook-thread safe, single call, no sleep)

`BuildHoverLocatorFromPoint` now uses the fast variant. `BuildLocatorFromPoint` (called
from the worker thread) still uses the retry variant.

### 17. ControlTypeToString returns empty string for unknown types (UiaUtils.cpp)
Returning `L"Unknown"` for unregistered control type IDs caused spurious identity
mismatches in `ResolveByRelativeRect` when the live element had an unusual type.

**Fix:** Returns `L""` for unknown types. Callers treat empty string as "no type info
available" and skip the comparison rather than treating it as a literal type name mismatch.
20+ additional known control types were also added (List, ToolBar, Slider, DataGrid, etc.).

### 18. F8 keypress no longer silently dropped during recording (main.cpp)
**Bug:** `GetAsyncKeyState(VK_F8) & 1` clears the "was pressed since last call" bit.
If F8 was pressed while a click was still being processed on the worker thread, the
`IsProcessingClick()` check prevented stopping — and on the next loop iteration the
bit was already cleared, so the stop was permanently lost.

**Fix:** A boolean `stopRequested` flag latches when F8 is first seen. The actual
`recorder.Stop()` call is deferred only until `IsProcessingClick()` is false.

### 19. New `verify` command (main.cpp)
`UiControlRecorder.exe verify <script>` does a full dry-run: loads the script, attempts
to resolve every click point through all three strategies, and prints PASS/FAIL for each
step — without actually injecting any clicks. Useful for debugging scripts after a UI
change without risk of side effects.

### 20. Timestamped log entries and live step counter (main.cpp)
Log file entries now include the run timestamp and script path so multiple runs can be
correlated. The recording loop prints a live step count that updates in-place on the same
console line using `\\r`.
