#include "UiaContext.h"
#include "RecorderEngine.h"
#include "ScriptSerializer.h"
#include "PlaybackEngine.h"
#include "ElementResolver.h"
#include "InputExecutor.h"
#include "WinHelpers.h"

#include <iostream>
#include <fstream>
#include <iomanip>
#include <csignal>
#include <ShellScalingApi.h>
#pragma comment(lib, "Shcore.lib")

// ---------------------------------------------------------------------------
// Ctrl+C / SIGINT handling — allows recording to save cleanly on interrupt.
// ---------------------------------------------------------------------------
static volatile LONG g_stopRecording = 0;

static BOOL WINAPI CtrlHandler(DWORD dwCtrl) {
    if (dwCtrl == CTRL_C_EVENT || dwCtrl == CTRL_BREAK_EVENT ||
        dwCtrl == CTRL_CLOSE_EVENT) {
        InterlockedExchange(&g_stopRecording, 1);
        return TRUE;  // handled — don't terminate immediately
    }
    return FALSE;
}

// ---------------------------------------------------------------------------
static void SetupDpiAwareness() {
    HMODULE shcore = LoadLibraryW(L"Shcore.dll");
    if (shcore) {
        using Fn = HRESULT(WINAPI*)(PROCESS_DPI_AWARENESS);
        auto fn = reinterpret_cast<Fn>(GetProcAddress(shcore, "SetProcessDpiAwareness"));
        if (fn) fn(PROCESS_PER_MONITOR_DPI_AWARE);
        else    SetProcessDPIAware();
        FreeLibrary(shcore);
    } else {
        SetProcessDPIAware();
    }
}

static void PrintUsage() {
    std::wcout
        << L"UiControlRecorder v2.2\n\n"
        << L"Usage:\n"
        << L"  UiControlRecorder.exe record  <script>   Record left-clicks to file\n"
        << L"  UiControlRecorder.exe play    <script>   Replay a recorded script\n"
        << L"  UiControlRecorder.exe verify  <script>   Dry-run: resolve without clicking\n\n"
        << L"Recording:\n"
        << L"  Press F8 or Ctrl+C to stop and save.\n"
        << L"  Scripts are saved as UTF-8 .uir files.\n"
        << L"  Screenshots are saved to screenshots/window/ and screenshots/element/\n\n"
        << L"Playback resolution order per step:\n"
        << L"  [UIA]             1. UIA InvokePattern (buttons, menu items)\n"
        << L"  [UIA]             2. xPath tree navigation\n"
        << L"  [UIA]             3. AutomationId / Name identity search\n"
        << L"  [Geometry+UIA]    4. Window-relative geometry + UIA validation\n"
        << L"  [OpenCV FALLBACK] 5. Template matching on recorded screenshots\n"
        << L"  [LastResort]      6. Window-relative recorded click point\n\n"
        << L"  Each step log line is tagged [UIA] or [OpenCV FALLBACK] so you\n"
        << L"  can see exactly which method was used for every action.\n"
        << L"  Low-confidence and occluded clicks are rejected.\n"
        << L"  Audit log: logs/playback_audit.log\n"
        << L"\n"
        << L"Prerequisites for OpenCV fallback:\n"
        << L"  vcpkg install opencv4[core,imgcodecs,imgproc]:x64-windows\n"
        << L"  vcpkg integrate install\n"
        << L"  (USE_OPENCV_FALLBACK is defined in the project for both Debug and Release)\n";
}

// ---------------------------------------------------------------------------
static void WriteResultsToLog(const std::vector<ValidationResult>& results,
                               const std::wstring& scriptPath,
                               bool dryRun) {
    const auto logDir  = JoinPath(GetExeDirectory(), L"logs");
    CreateDirectoryRecursive(logDir);
    const auto logPath = JoinPath(logDir, L"playback_results.txt");

    std::ofstream out(logPath, std::ios::app);
    out << WstrToUtf8(
        L"=== " + std::wstring(dryRun ? L"Verify" : L"Playback") +
        L"  [" + GetTimestampString() + L"]  " + scriptPath + L" ===\n");

    int pass = 0, fail = 0;
    for (size_t i = 0; i < results.size(); ++i) {
        results[i].ok ? ++pass : ++fail;
        // Build a tidy method tag for the log
        std::wstring methodTag;
        if (!results[i].strategy.empty()) {
            if (results[i].strategy == L"OpenCV")
                methodTag = L" [method=OpenCV FALLBACK]";
            else if (results[i].strategy == L"Window-relative point")
                methodTag = L" [method=LastResort]";
            else if (results[i].strategy == L"Relative rect" ||
                     results[i].strategy == L"Relative rect + UIA")
                methodTag = L" [method=Geometry]";
            else
                methodTag = L" [method=UIA]";
            methodTag += L" [strategy=" + results[i].strategy +
                         L", confidence=" + DoubleToWstr(results[i].confidence) + L"]";
        }
        out << WstrToUtf8(
            L"  Step " + std::to_wstring(i + 1) + L": " +
            (results[i].ok ? L"PASS" : L"FAIL") +
            L" - " + results[i].message + methodTag + L"\n");
    }
    out << WstrToUtf8(
        L"  Summary: " + std::to_wstring(pass) + L" passed, " +
        std::to_wstring(fail) + L" failed\n\n");
}

// ---------------------------------------------------------------------------
// mode: record
// ---------------------------------------------------------------------------
static int ModeRecord(UiaContext& uia, const std::wstring& scriptPath) {
    SetConsoleCtrlHandler(CtrlHandler, TRUE);

    auto exeDir = GetExeDirectory();
    CreateDirectoryRecursive(JoinPath(exeDir, L"logs"));
    CreateDirectoryRecursive(JoinPath(exeDir, L"screenshots\\window"));
    CreateDirectoryRecursive(JoinPath(exeDir, L"screenshots\\element"));

    RecorderEngine recorder(uia);
    if (!recorder.Start()) {
        std::wcerr << L"[ERROR] Cannot install mouse hook.\n"
                   << L"        Run at the same or higher integrity level as the target app.\n";
        return 3;
    }

    std::wcout << L"[INFO] Warming up (1 s)...\n";
    SleepMs(1000);
    std::wcout << L"[INFO] Recording LEFT clicks. Press F8 or Ctrl+C to stop.\n\n";

    bool stopRequested = false;
    int  lastCount     = -1;

    while (recorder.IsRecording()) {
        // Latch stop on F8 or Ctrl+C.
        if ((GetAsyncKeyState(VK_F8) & 1) || InterlockedExchangeAdd(&g_stopRecording, 0))
            stopRequested = true;

        // Only call Stop() when the worker has finished processing all clicks.
        if (stopRequested && !recorder.IsProcessingClick()) {
            recorder.Stop();
            break;
        }

        const int count = static_cast<int>(recorder.Steps().size());
        if (count != lastCount) {
            std::wcout << L"\r[REC] Steps: " << count
                       << (stopRequested ? L"  (finishing...)   " : L"          ")
                       << std::flush;
            lastCount = count;
        }

        // Pump the Windows message queue so the hook stays alive.
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        SleepMs(15);
    }

    std::wcout << L"\n[INFO] Stopped. " << recorder.Steps().size() << L" step(s) captured.\n";

    if (!ScriptSerializer::Save(scriptPath, recorder.Steps())) {
        std::wcerr << L"[ERROR] Could not save script: " << scriptPath << L"\n";
        return 4;
    }
    std::wcout << L"[INFO] Saved to: " << scriptPath << L"\n";
    return 0;
}

// ---------------------------------------------------------------------------
// mode: play / mode: verify
// ---------------------------------------------------------------------------
static int ModePlay(UiaContext& uia, const std::wstring& scriptPath, bool dryRun) {
    std::vector<Step> steps;
    if (!ScriptSerializer::Load(scriptPath, steps)) {
        std::wcerr << L"[ERROR] Cannot load script: " << scriptPath << L"\n";
        return 5;
    }
    std::wcout << L"[INFO] Loaded " << steps.size() << L" step(s) from "
               << scriptPath << L"\n";
    if (dryRun) std::wcout << L"[INFO] Verify mode — no clicks will be fired.\n";
    std::wcout << L"\n";

    ElementResolver resolver(uia);
    InputExecutor   input;
    std::vector<ValidationResult> results;
    results.reserve(steps.size());

    if (dryRun) {
        for (size_t i = 0; i < steps.size(); ++i) {
            ValidationResult vr{};
            HWND hwnd{};
            if (!resolver.FindWindow(steps[i].target, hwnd)) {
                vr.message = L"Window not found: " + steps[i].target.windowTitle;
            } else {
                auto rr = resolver.ResolveClickPointDetailed(steps[i].target, hwnd);
                if (rr.ok) {
                    vr.ok         = true;
                    vr.strategy   = rr.strategy;
                    vr.confidence = rr.confidence;
                    // Tag verify output with method label, same as playback
                    const bool isOpenCv = (rr.strategy == L"OpenCV");
                    const wchar_t* tag  = isOpenCv ? L"[OpenCV FALLBACK]" : L"[UIA]";
                    vr.message = std::wstring(tag) + L" Resolved to (" +
                                 std::to_wstring(rr.point.x) + L"," +
                                 std::to_wstring(rr.point.y) + L") via " + rr.strategy;
                } else {
                    vr.message = rr.detail.empty() ? L"All resolution strategies failed" : rr.detail;
                }
            }
            std::wcout << L"  Step " << std::setw(3) << (i + 1)
                       << L": " << (vr.ok ? L"OK  " : L"FAIL")
                       << L" - " << vr.message
                       << (vr.strategy.empty() ? L"" :
                              (L" [confidence=" + DoubleToWstr(vr.confidence) + L"]"))
                       << L"\n";
            results.push_back(vr);
        }
    } else {
        std::wcout << L"[INFO] Playback started at " << GetTimestampString() << L"\n"
                   << L"[INFO] UIA is the primary method; OpenCV is the automatic fallback.\n\n";
        PlaybackEngine playback(resolver, input);
        results = playback.ExecuteAll(steps);
        for (size_t i = 0; i < results.size(); ++i) {
            // The message already contains a [UIA] / [OpenCV FALLBACK] tag from
            // PlaybackEngine::Execute — print it verbatim so the method is visible.
            std::wcout << L"  Step " << std::setw(3) << (i + 1)
                       << L": " << (results[i].ok ? L"PASS" : L"FAIL")
                       << L" - " << results[i].message
                       << (results[i].strategy.empty() ? L"" :
                              (L" [confidence=" + DoubleToWstr(results[i].confidence) + L"]"))
                       << L"\n";
        }
    }

    int pass = 0, fail = 0;
    for (auto& r : results) r.ok ? ++pass : ++fail;
    std::wcout << L"\n[SUMMARY] " << pass << L"/" << (pass + fail)
               << L" steps " << (dryRun ? L"resolved" : L"passed") << L"\n";

    WriteResultsToLog(results, scriptPath, dryRun);
    std::wcout << L"[INFO] Log: " << JoinPath(GetExeDirectory(), L"logs\\playback_results.txt") << L"\n";
    return (fail == 0) ? 0 : 6;
}

// ---------------------------------------------------------------------------
int wmain(int argc, wchar_t* argv[]) {
    SetupDpiAwareness();

    if (argc < 3) { PrintUsage(); return 1; }

    const std::wstring mode       = argv[1];
    const std::wstring scriptPath = argv[2];

    if (mode == L"help" || mode == L"--help") { PrintUsage(); return 0; }

    UiaContext uia;
    if (!uia.Init()) {
        std::wcerr << L"[ERROR] Failed to initialize COM/UIA.\n";
        return 2;
    }

    if (mode == L"record") return ModeRecord(uia, scriptPath);
    if (mode == L"play")   return ModePlay(uia, scriptPath, false);
    if (mode == L"verify") return ModePlay(uia, scriptPath, true);

    std::wcerr << L"[ERROR] Unknown mode: " << mode << L"\n\n";
    PrintUsage();
    return 1;
}
