# UiControlRecorder

A Visual Studio 2022 C++ project for recording and replaying **left-clicks** on native Windows apps.
Uses **Windows UI Automation (UIA) as the primary replay method** and **OpenCV template matching as the automatic fallback**.

---

## What it records

| Data | Purpose |
|---|---|
| Window title / class / process name | Find the target window at replay time |
| UIA AutomationId, Name, ControlType | Identify the exact element |
| UIA xPath (tree path from window root) | Robust structural navigation |
| Window-relative element rect | Geometry fallback |
| Window-relative click point | Last-resort coordinate fallback |
| `screenshots/element/element_step_N.bmp` | OpenCV template (6 px padding) |
| `screenshots/window/window_step_N.bmp`  | Full-window capture for context |

---

## Replay strategy (in order, per step)

```
[UIA]             1. UIA InvokePattern / Toggle / SelectionItem / ExpandCollapse
[UIA]             2. UIA xPath tree navigation
[UIA]             3. UIA AutomationId / Name identity search
[Geometry+UIA]    4. Window-relative rect + UIA identity validation
[OpenCV FALLBACK] 5. OpenCV template matching on recorded screenshots
[LastResort]      6. Recorded window-relative click point
```

**UIA is always tried first.** OpenCV only runs when every UIA and geometry attempt
has failed for a step. Both the console output and `logs/playback_audit.log` label
each step with its actual method (`[UIA]`, `[OpenCV FALLBACK]`, etc.).

---

## Sample console output

```
[INFO] Playback started at 2026-03-28 10:01:00
[INFO] UIA is the primary method; OpenCV is the automatic fallback.

  Step   1: PASS - [UIA] Activated via UIA pattern [attempt 1] [confidence=0.99]
  Step   2: PASS - [UIA] Click at (450,320) via xPath [attempt 1] [confidence=0.98]
  Step   3: PASS - [OpenCV FALLBACK] Click at (512,410) via OpenCV [attempt 2] [confidence=0.93]

[SUMMARY] 3/3 steps passed
```

---

## Build

Open `UiControlRecorder.sln` in **Visual Studio 2022** and build **x64 Debug** or **x64 Release**.

### Required — Windows pieces (always needed)
- Windows SDK 10.0+
- Visual Studio *Desktop Development with C++* workload

### Required — OpenCV (for the fallback)

The project has `USE_OPENCV_FALLBACK` defined in both Debug and Release configurations.
OpenCV is consumed via **vcpkg**.

```bat
REM 1. Install vcpkg if you don't have it
git clone https://github.com/microsoft/vcpkg
cd vcpkg
bootstrap-vcpkg.bat

REM 2. Install OpenCV (core and imgproc are default features, only imgcodecs needs listing)
vcpkg install opencv4[imgcodecs]:x64-windows
```

Then open **`OpenCVConfig.props`** (it sits next to the `.vcxproj`) and set `OpenCVDir`
to your vcpkg `x64-windows` folder — that's the only edit you need:

```xml
<OpenCVDir>C:\Users\VICTUS\vcpkg\installed\x64-windows</OpenCVDir>
```

No `vcpkg integrate install`, no `VCPKG_ROOT` environment variable, no restarting Visual Studio.
The `.vcxproj` reads paths directly from `OpenCVConfig.props`.

#### Lib names used

| Configuration | Library |
|---|---|
| Debug   | `opencv_world4d.lib` |
| Release | `opencv_world4.lib`  |

> **Note:** If your vcpkg build produces individual module libs instead of the world lib,
> open Project Properties → Linker → Input → Additional Dependencies and replace
> `opencv_world4[d].lib` with `opencv_core4.lib;opencv_imgcodecs4.lib;opencv_imgproc4.lib`.

---

## Run

**Record:**
```bat
UiControlRecorder.exe record scripts\sample.uir
```
Perform your left-click steps, then press **F8** (or Ctrl+C) to stop.

**Replay:**
```bat
UiControlRecorder.exe play scripts\sample.uir
```

**Verify (dry-run — no clicks):**
```bat
UiControlRecorder.exe verify scripts\sample.uir
```

---

## Output folders

| Folder / File | Contents |
|---|---|
| `scripts/` | Recorded `.uir` scripts |
| `screenshots/window/` | Full-window BMP captured at record time |
| `screenshots/element/` | Element close-up BMP (6 px padded) used for OpenCV matching |
| `logs/playback_audit.log` | Detailed per-attempt audit trail with method labels |
| `logs/playback_results.txt` | Pass/fail summary per run |

---

## How the OpenCV fallback works

1. **Recording:** `RecorderEngine::SaveImagesForStep` captures two BMPs per step:
   - `screenshots/element/element_step_N.bmp` — the element rect expanded by 6 px on each side
   - `screenshots/window/window_step_N.bmp`   — the full window for context
   These paths are serialised into the `.uir` script.

2. **Replay (only when UIA fails):** `ElementResolver::ResolveByOpenCv` is called:
   - Loads the element BMP as the template.
   - Captures a fresh screenshot of the live window via `PrintWindow` (preferred) or `BitBlt`.
   - Runs `cv::matchTemplate` (`TM_CCOEFF_NORMED`) at 7 scales (0.85–1.15) to tolerate DPI changes.
   - If best match score >= 0.82: converts match position to screen coords, derives click point.
   - Returns `confidence = actual match score` (always >= 0.82, above the 0.75 rejection threshold).

3. **Logging:** Every step audit line includes `method=OpenCV FALLBACK` so it is
   unambiguous when the image-based path was used.

---

## Important runtime note

If the target app runs as **Administrator**, run this tool as Administrator too.
`SendInput`, low-level mouse hooks, and UIA access are all subject to Windows integrity-level restrictions.
