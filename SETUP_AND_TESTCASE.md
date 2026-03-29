# Complete Setup, Build & Test Guide
## UiControlRecorder — UIA-first with OpenCV Fallback

---

## Part 1 — Prerequisites

Install these **in order** before opening Visual Studio.

### 1. Visual Studio 2022 (Community is free)
Download: https://visualstudio.microsoft.com/vs/community/

During install, select this workload:
```
☑  Desktop development with C++
```
This gives you:
- MSVC v143 compiler (C++17)
- Windows 10/11 SDK
- MSBuild

### 2. vcpkg (C++ package manager)
```bat
cd C:\Users\VICTUS
git clone https://github.com/microsoft/vcpkg
cd vcpkg
bootstrap-vcpkg.bat
```

### 3. OpenCV 4 via vcpkg
```bat
C:\Users\VICTUS\vcpkg\vcpkg install opencv4[imgcodecs]:x64-windows
```
- `core` and `imgproc` are default features — they install automatically
- `imgcodecs` is the only one you need to name explicitly
- This takes 5–15 minutes the first time (it compiles from source)

### 4. Notepad++ (for the test case)
Download: https://notepad-plus-plus.org/downloads/
Install the **64-bit** version to `C:\Program Files\Notepad++\`

---

## Part 2 — Project Setup

### Step 1 — Extract the ZIP
Extract `UiControlRecorder_with_opencv_fallback.zip` to any folder, e.g.:
```
C:\dev\UiControlRecorder\
```
You should see:
```
C:\dev\UiControlRecorder\
  UiControlRecorder.sln
  UiControlRecorder.vcxproj
  OpenCVConfig.props          ← you will edit this
  src\
  scripts\
  screenshots\    (created automatically at runtime)
  logs\           (created automatically at runtime)
```

### Step 2 — Edit OpenCVConfig.props
Open `OpenCVConfig.props` in Notepad and change **one line**:
```xml
<OpenCVDir>C:\Users\VICTUS\vcpkg\installed\x64-windows</OpenCVDir>
```
Save and close.

Verify the folder actually exists:
```bat
dir C:\Users\VICTUS\vcpkg\installed\x64-windows\include\opencv2\core.hpp
```
If that file is listed, you have the right path.

### Step 3 — Open solution in Visual Studio
- Double-click `UiControlRecorder.sln`
- Switch configuration to **x64 | Debug** (top toolbar)

### Step 4 — Build
- Menu: **Build → Build Solution** (or press `Ctrl+Shift+B`)
- Expected output (no errors):
```
========== Build: 1 succeeded, 0 failed ==========
```
- EXE location: `bin\Debug\UiControlRecorder.exe`

---

## Part 3 — How to Run (Commands)

Open a **Developer Command Prompt for VS 2022** (Start Menu → search "Developer Command Prompt").

Navigate to your project:
```bat
cd C:\dev\UiControlRecorder
```

### Record a script:
```bat
bin\Debug\UiControlRecorder.exe record scripts\test_notepad.uir
```

### Replay a script:
```bat
bin\Debug\UiControlRecorder.exe play scripts\test_notepad.uir
```

### Verify (dry-run, no actual clicks):
```bat
bin\Debug\UiControlRecorder.exe verify scripts\test_notepad.uir
```

### Copy the OpenCV DLL next to the EXE (needed at runtime):
```bat
copy C:\Users\VICTUS\vcpkg\installed\x64-windows\debug\bin\opencv_world4d.dll bin\Debug\
```
Without this the EXE will crash with "DLL not found" at runtime.

---

## Part 4 — Notepad++ Test Case
### Goal: Force the OpenCV fallback to activate during replay

The trick is to **clear the AutomationId and xPath** from the recorded steps before replaying.
This simulates what happens with custom-drawn controls (CATIA, legacy MFC apps) that have
no UIA metadata — forcing the replay engine to fall through to OpenCV.

### 4.1 — Record the script

1. **Start recording:**
```bat
bin\Debug\UiControlRecorder.exe record scripts\notepad_test.uir
```

2. **Open Notepad++** (if not already open):
   - Start → Notepad++

3. **Perform these clicks in order** (you have a 1-second warmup):

| Step | Where to click | What it does |
|------|----------------|--------------|
| 1 | **File** menu (top-left) | Opens the File menu |
| 2 | **New** (first item in File menu) | Creates a new tab |
| 3 | Click inside the **editor area** | Focuses the text area |
| 4 | **Format** menu | Opens Format menu |
| 5 | **Word wrap** | Toggles word wrap |
| 6 | **×** (close tab button) on the new tab | Closes the new file tab |
| 7 | **Don't Save** button on the dialog | Dismisses save dialog |

4. **Stop recording** — press `F8`

You should see: `[INFO] Stopped. 7 step(s) captured.`

5. **Check screenshots were saved:**
```bat
dir screenshots\element\
dir screenshots\window\
```
You should see `element_step_1.bmp` through `element_step_7.bmp`.

---

### 4.2 — Strip UIA metadata to force OpenCV fallback

Open `scripts\notepad_test.uir` in Notepad++.
Find any step where you want to **force the OpenCV path**.
For example, for Step 1 (File menu click), find the block:

```
[STEP]
type=LeftClick
windowTitle=...
automationId=...          ← clear this
name=File                 ← clear this
xPath=...                 ← clear this
...
[/STEP]
```

**Edit it** so those three fields are empty:
```
[STEP]
type=LeftClick
windowTitle=new 1 - Notepad++
windowClass=Notepad++
processName=notepad++.exe
automationId=
name=
xPath=
...
[/STEP]
```

Save the file.  With no AutomationId, Name, or xPath, the replay engine
**cannot use UIA** and will go directly to OpenCV for that step.

> **Tip:** Strip UIA data from steps 1, 4, 5 (menu items).
> Leave steps 6 and 7 intact — dialogs are easy for UIA and make the
> test show a clear mix of UIA-passing and OpenCV-passing steps.

---

### 4.3 — Replay and observe the fallback

1. Open Notepad++ fresh (close and re-open it so it is in a clean state).

2. Run replay:
```bat
bin\Debug\UiControlRecorder.exe play scripts\notepad_test.uir
```

3. Watch the console. You will see output like:
```
[INFO] Playback started at 2026-03-29 10:01:00
[INFO] UIA is the primary method; OpenCV is the automatic fallback.

  Step   1: PASS - [OpenCV FALLBACK] Click at (45,28) via OpenCV [attempt 1] [confidence=0.91]
  Step   2: PASS - [UIA] Activated via UIA pattern [attempt 1] [confidence=0.99]
  Step   3: PASS - [UIA] Click at (620,400) via xPath [attempt 1] [confidence=0.98]
  Step   4: PASS - [OpenCV FALLBACK] Click at (88,28) via OpenCV [attempt 1] [confidence=0.87]
  Step   5: PASS - [OpenCV FALLBACK] Click at (103,68) via OpenCV [attempt 1] [confidence=0.89]
  Step   6: PASS - [UIA] Activated via UIA pattern [attempt 1] [confidence=0.99]
  Step   7: PASS - [UIA] Activated via UIA pattern [attempt 1] [confidence=0.99]

[SUMMARY] 7/7 steps passed
```

Steps 1, 4, 5 show `[OpenCV FALLBACK]` because you removed their UIA data.
Steps 2, 3, 6, 7 show `[UIA]` because their UIA data was intact.

---

### 4.4 — Check the audit log

```bat
type logs\playback_audit.log
```

Each line shows exactly which method was used:
```
2026-03-29 10:01:01 | --- Step 1 of 7 ---
2026-03-29 10:01:02 | PASS | method=OpenCV FALLBACK | strategy=OpenCV | confidence=0.91 | point=45,28
2026-03-29 10:01:03 | --- Step 2 of 7 ---
2026-03-29 10:01:03 | PASS | method=UIA | strategy=UIA pattern | confidence=0.99
```

---

## Part 5 — Troubleshooting

| Problem | Cause | Fix |
|---|---|---|
| `opencv_world4d.dll not found` | DLL not copied | `copy C:\Users\VICTUS\vcpkg\installed\x64-windows\debug\bin\opencv_world4d.dll bin\Debug\` |
| `Cannot open include file: opencv2/core.hpp` | Wrong path in OpenCVConfig.props | Verify `dir $(OpenCVDir)\include\opencv2\core.hpp` exists |
| `LNK1104: cannot open opencv_core4d.lib` | Wrong lib name | Check `dir C:\Users\VICTUS\vcpkg\installed\x64-windows\debug\lib\opencv_*.lib` and match exactly |
| `[ERROR] Cannot install mouse hook` | Target app is running as Administrator | Right-click Developer Command Prompt → **Run as administrator** |
| All steps `FAIL — Window not found` | Notepad++ window title changed | Edit `windowTitle=` in the `.uir` file to match the current title |
| OpenCV fallback never triggered | UIA metadata still in script | Make sure `automationId=`, `name=`, and `xPath=` are empty (not missing — present but empty) |
| Score always < 0.75 | DPI mismatch > 160% | Check display scaling: Settings → Display → Scale. If >150%, the template rescaling may not cover it. Record and replay at the same DPI setting. |
| `FAIL — point outside window` | Window moved between record and replay | Before replaying, position Notepad++ in the same screen position as during recording |

---

## Part 6 — File locations at runtime

```
bin\Debug\
  UiControlRecorder.exe     ← the tool
  opencv_world4d.dll        ← copy here manually (see above)

scripts\
  notepad_test.uir          ← recorded script (edit to strip UIA for testing)

screenshots\
  window\
    window_step_1.bmp       ← full window capture at each step
    window_step_2.bmp
    ...
  element\
    element_step_1.bmp      ← element close-up (20px padded) — OpenCV template
    element_step_2.bmp
    ...

logs\
  playback_audit.log        ← per-attempt detail (method=UIA / OpenCV FALLBACK)
  playback_results.txt      ← per-run pass/fail summary
```
